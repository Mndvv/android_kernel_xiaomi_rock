// SPDX-License-Identifier: GPL-2.0-only
/*
 * Based on arch/arm/kernel/setup.c
 *
 * Copyright (C) 1995-2001 Russell King
 * Copyright (C) 2012 ARM Ltd.
 */

#include <linux/acpi.h>
#include <linux/export.h>
#include <linux/kernel.h>
#include <linux/stddef.h>
#include <linux/ioport.h>
#include <linux/delay.h>
#include <linux/initrd.h>
#include <linux/console.h>
#include <linux/cache.h>
#include <linux/screen_info.h>
#include <linux/init.h>
#include <linux/spinlock.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/io.h>
#include <linux/jiffies.h>
#include <linux/timer.h>
#include <linux/kexec.h>
#include <linux/root_dev.h>
#include <linux/cpu.h>
#include <linux/interrupt.h>
#include <linux/smp.h>
#include <linux/fs.h>
#include <linux/panic_notifier.h>
#include <linux/proc_fs.h>
#include <linux/memblock.h>
#include <linux/of_fdt.h>
#include <linux/efi.h>
#include <linux/psci.h>
#include <linux/sched/task.h>
#include <linux/scs.h>
#include <linux/mm.h>

#include <asm/acpi.h>
#include <asm/fixmap.h>
#include <asm/cpu.h>
#include <asm/cputype.h>
#include <asm/daifflags.h>
#include <asm/elf.h>
#include <asm/cpufeature.h>
#include <asm/cpu_ops.h>
#include <asm/hypervisor.h>
#include <asm/kasan.h>
#include <asm/numa.h>
#include <asm/scs.h>
#include <asm/sections.h>
#include <asm/setup.h>
#include <asm/smp_plat.h>
#include <linux/sched/clock.h>
#include <asm/cacheflush.h>
#include <asm/tlbflush.h>
#include <asm/traps.h>
#include <asm/efi.h>
#include <asm/hypervisor.h>
#include <asm/xen/hypervisor.h>
#include <asm/mmu_context.h>

static int num_standard_resources;
static struct resource *standard_resources;
struct hypervisor_ops hyp_ops;

phys_addr_t __fdt_pointer __initdata;
u64 mmu_enabled_at_boot __initdata;

/*
 * Standard memory resources
 */
static struct resource mem_res[] = {
	{
		.name = "Kernel code",
		.start = 0,
		.end = 0,
		.flags = IORESOURCE_SYSTEM_RAM
	},
	{
		.name = "Kernel data",
		.start = 0,
		.end = 0,
		.flags = IORESOURCE_SYSTEM_RAM
	}
};

#define kernel_code mem_res[0]
#define kernel_data mem_res[1]

/*
 * The recorded values of x0 .. x3 upon kernel entry.
 */
u64 __cacheline_aligned boot_args[4];

void __init smp_setup_processor_id(void)
{
	u64 mpidr = read_cpuid_mpidr() & MPIDR_HWID_BITMASK;
	set_cpu_logical_map(0, mpidr);

	pr_info("Booting Linux on physical CPU 0x%010lx [0x%08x]\n",
		(unsigned long)mpidr, read_cpuid_id());
}

bool arch_match_cpu_phys_id(int cpu, u64 phys_id)
{
	return phys_id == cpu_logical_map(cpu);
}

struct mpidr_hash mpidr_hash;
/**
 * smp_build_mpidr_hash - Pre-compute shifts required at each affinity
 *			  level in order to build a linear index from an
 *			  MPIDR value. Resulting algorithm is a collision
 *			  free hash carried out through shifting and ORing
 */
static void __init smp_build_mpidr_hash(void)
{
	u32 i, affinity, fs[4], bits[4], ls;
	u64 mask = 0;
	/*
	 * Pre-scan the list of MPIDRS and filter out bits that do
	 * not contribute to affinity levels, ie they never toggle.
	 */
	for_each_possible_cpu(i)
		mask |= (cpu_logical_map(i) ^ cpu_logical_map(0));
	pr_debug("mask of set bits %#llx\n", mask);
	/*
	 * Find and stash the last and first bit set at all affinity levels to
	 * check how many bits are required to represent them.
	 */
	for (i = 0; i < 4; i++) {
		affinity = MPIDR_AFFINITY_LEVEL(mask, i);
		/*
		 * Find the MSB bit and LSB bits position
		 * to determine how many bits are required
		 * to express the affinity level.
		 */
		ls = fls(affinity);
		fs[i] = affinity ? ffs(affinity) - 1 : 0;
		bits[i] = ls - fs[i];
	}
	/*
	 * An index can be created from the MPIDR_EL1 by isolating the
	 * significant bits at each affinity level and by shifting
	 * them in order to compress the 32 bits values space to a
	 * compressed set of values. This is equivalent to hashing
	 * the MPIDR_EL1 through shifting and ORing. It is a collision free
	 * hash though not minimal since some levels might contain a number
	 * of CPUs that is not an exact power of 2 and their bit
	 * representation might contain holes, eg MPIDR_EL1[7:0] = {0x2, 0x80}.
	 */
	mpidr_hash.shift_aff[0] = MPIDR_LEVEL_SHIFT(0) + fs[0];
	mpidr_hash.shift_aff[1] = MPIDR_LEVEL_SHIFT(1) + fs[1] - bits[0];
	mpidr_hash.shift_aff[2] = MPIDR_LEVEL_SHIFT(2) + fs[2] -
						(bits[1] + bits[0]);
	mpidr_hash.shift_aff[3] = MPIDR_LEVEL_SHIFT(3) +
				  fs[3] - (bits[2] + bits[1] + bits[0]);
	mpidr_hash.mask = mask;
	mpidr_hash.bits = bits[3] + bits[2] + bits[1] + bits[0];
	pr_debug("MPIDR hash: aff0[%u] aff1[%u] aff2[%u] aff3[%u] mask[%#llx] bits[%u]\n",
		mpidr_hash.shift_aff[0],
		mpidr_hash.shift_aff[1],
		mpidr_hash.shift_aff[2],
		mpidr_hash.shift_aff[3],
		mpidr_hash.mask,
		mpidr_hash.bits);
	/*
	 * 4x is an arbitrary value used to warn on a hash table much bigger
	 * than expected on most systems.
	 */
	if (mpidr_hash_size() > 4 * num_possible_cpus())
		pr_warn("Large number of MPIDR hash buckets detected\n");
}

static void *early_fdt_ptr __initdata;

void __init *get_early_fdt_ptr(void)
{
	return early_fdt_ptr;
}

asmlinkage void __init early_fdt_map(u64 dt_phys)
{
	int fdt_size;

	early_fixmap_init();
	early_fdt_ptr = fixmap_remap_fdt(dt_phys, &fdt_size, PAGE_KERNEL);
}

static void __init setup_machine_fdt(phys_addr_t dt_phys)
{
	int size;
	void *dt_virt = fixmap_remap_fdt(dt_phys, &size, PAGE_KERNEL);
	const char *name;

	if (dt_virt)
		memblock_reserve(dt_phys, size);

	/*
	 * dt_virt is a fixmap address, hence __pa(dt_virt) can't be used.
	 * Pass dt_phys directly.
	 */
	if (!early_init_dt_scan(dt_virt, dt_phys)) {
		pr_crit("\n"
			"Error: invalid device tree blob at physical address %pa (virtual address 0x%px)\n"
			"The dtb must be 8-byte aligned and must not exceed 2 MB in size\n"
			"\nPlease check your bootloader.",
			&dt_phys, dt_virt);

		/*
		 * Note that in this _really_ early stage we cannot even BUG()
		 * or oops, so the least terrible thing to do is cpu_relax(),
		 * or else we could end-up printing non-initialized data, etc.
		 */
		while (true)
			cpu_relax();
	}

	/* Early fixups are done, map the FDT as read-only now */
	fixmap_remap_fdt(dt_phys, &size, PAGE_KERNEL_RO);

	name = of_flat_dt_get_machine_name();
	if (!name)
		return;

	pr_info("Machine model: %s\n", name);
	dump_stack_set_arch_desc("%s (DT)", name);
}

static void __init request_standard_resources(void)
{
	struct memblock_region *region;
	struct resource *res;
	unsigned long i = 0;
	size_t res_size;

	kernel_code.start   = __pa_symbol(_stext);
	kernel_code.end     = __pa_symbol(__init_begin - 1);
	kernel_data.start   = __pa_symbol(_sdata);
	kernel_data.end     = __pa_symbol(_end - 1);
	insert_resource(&iomem_resource, &kernel_code);
	insert_resource(&iomem_resource, &kernel_data);

	num_standard_resources = memblock.memory.cnt;
	res_size = num_standard_resources * sizeof(*standard_resources);
	standard_resources = memblock_alloc(res_size, SMP_CACHE_BYTES);
	if (!standard_resources)
		panic("%s: Failed to allocate %zu bytes\n", __func__, res_size);

	for_each_mem_region(region) {
		res = &standard_resources[i++];
		if (memblock_is_nomap(region)) {
			res->name  = "reserved";
			res->flags = IORESOURCE_MEM;
			res->start = __pfn_to_phys(memblock_region_reserved_base_pfn(region));
			res->end = __pfn_to_phys(memblock_region_reserved_end_pfn(region)) - 1;
		} else {
			res->name  = "System RAM";
			res->flags = IORESOURCE_SYSTEM_RAM | IORESOURCE_BUSY;
			res->start = __pfn_to_phys(memblock_region_memory_base_pfn(region));
			res->end = __pfn_to_phys(memblock_region_memory_end_pfn(region)) - 1;
		}

		insert_resource(&iomem_resource, res);
	}
}

static int __init reserve_memblock_reserved_regions(void)
{
	u64 i, j;

	for (i = 0; i < num_standard_resources; ++i) {
		struct resource *mem = &standard_resources[i];
		phys_addr_t r_start, r_end, mem_size = resource_size(mem);

		if (!memblock_is_region_reserved(mem->start, mem_size))
			continue;

		for_each_reserved_mem_range(j, &r_start, &r_end) {
			resource_size_t start, end;

			start = max(PFN_PHYS(PFN_DOWN(r_start)), mem->start);
			end = min(PFN_PHYS(PFN_UP(r_end)) - 1, mem->end);

			if (start > mem->end || end < mem->start)
				continue;

			reserve_region_with_split(mem, start, end, "reserved");
		}
	}

	return 0;
}
arch_initcall(reserve_memblock_reserved_regions);

u64 __cpu_logical_map[NR_CPUS] = { [0 ... NR_CPUS-1] = INVALID_HWID };

u64 cpu_logical_map(unsigned int cpu)
{
	return __cpu_logical_map[cpu];
}

#ifdef CONFIG_MTK_DRAM_LOG_STORE
/*
 * LSBC: publish printk buffer pointers, live breadcrumbs, crash stash, and
 * ring text into LK's SRAM log header (0x11DF00) and DRAM log_store buffer.
 * Mirrors drivers/misc/mediatek/log_store/log_store_kernel.h.
 */
#include <asm/early_ioremap.h>

extern int suppress_printk;

#define LSBC_SRAM_PHYS		0x11df00UL
#define LSBC_SRAM_MAP_SIZE	0x100U
#define LSBC_SRAMSIG		0xabcd1234U
#define LSBC_DRAMSIG		0x5678ef90U
#define LSBC_EARLY_PRINTK	0x400U

/* Byte offsets into struct sram_log_header (0x100 bytes) */
#define LSBC_OFF_SIG		0x00U
#define LSBC_OFF_DSIG		0x0cU
#define LSBC_OFF_DFLAG		0x10U
#define LSBC_OFF_DBUF_ADDR	0x14U
#define LSBC_OFF_DBUF_SIZE	0x18U
#define LSBC_OFF_KLOG_ADDR	0x24U
#define LSBC_OFF_KLOG_SIZE	0x28U
#define LSBC_OFF_LK_OFF_PL	0x3cU
#define LSBC_OFF_LK_SZ_PL	0x40U
#define LSBC_OFF_LK_SZ_LK	0x4cU
#define LSBC_OFF_TRACE_STEP	0x6cU /* reserve[4] */

/* Unused reserve[5..40] (0x70..0xff) in sram_log_header: crash stash */
#define LSBC_CRASH_OFF_MAGIC	0x70U
#define LSBC_CRASH_OFF_VAL	0x78U
#define LSBC_CRASH_OFF_CNT	0x7cU
#define LSBC_CRASH_OFF_PC	0x80U
#define LSBC_CRASH_OFF_LR	0x88U
#define LSBC_CRASH_OFF_ESR	0x90U
#define LSBC_CRASH_OFF_FAR	0x98U
#define LSBC_CRASH_OFF_SP	0xa0U
#define LSBC_CRASH_OFF_STR	0xa8U
#define LSBC_CRASH_STR_LEN	88U
#define LSBC_CRASH_MAGIC	0x444945314342534cULL /* "LSBC1EID" */

#define LSBC_TRACE_MAX		256U
#define LSBC_HDR_MAX		128U
#define LSBC_BODY_MAX		0x8000U

static DEFINE_RAW_SPINLOCK(lsbc_lock);
static char lsbc_text[LSBC_HDR_MAX + LSBC_BODY_MAX];
static void __iomem *lsbc_hdr_va;	/* persistent ioremap_wc of SRAM hdr */
static void *lsbc_dst_va;		/* linear-map VA (or vmap fallback) */
static u32 lsbc_dst_room;
static bool lsbc_dst_cached;
static u32 lsbc_used0;
static u32 lsbc_c_base, lsbc_c_size, lsbc_c_off_pl, lsbc_c_sz_pl;
static struct timer_list lsbc_refresh_timer;
static bool lsbc_maps_inited;
static bool lsbc_armed;
static u32 lsbc_crash_cnt;
static int lsbc_last_pr;
static u32 lsbc_last_pre;
static u32 lsbc_last_post;
static unsigned long lsbc_last_val;
static u64 lsbc_last_pc, lsbc_last_lr, lsbc_last_esr, lsbc_last_far;
static char lsbc_last_note[48];

static inline void lsbc_sram_write64(void __iomem *base, u32 off, u64 v)
{
	writel((u32)v, base + off);
	writel((u32)(v >> 32), base + off + 4);
}

/* the ATF/GZ log forwarder floods the ring; drop its lines so kernel text
 * survives in the copied window
 */
static bool lsbc_spam(const char *p, u32 n)
{
	static const char *const pat[] = {
		"NOTICE:", "RUNTIME_LOG", "[CC]", "[KTEE", "[SYST]",
		"[previous line repeated", "mmap ram_console", "====> GZ",
		"[GZ",
	};
	u32 i, j;

	for (i = 0; i < ARRAY_SIZE(pat); i++) {
		u32 pl = strlen(pat[i]);

		if (n >= pl && !memcmp(p, pat[i], pl))
			return true;
	}
	for (i = 0; i + 6 < n; i++) {
		static const char tag[] = "VLPCFG";

		for (j = 0; j < 6; j++)
			if (p[i + j] != tag[j])
				break;
		if (j == 6)
			return true;
	}
	return false;
}

static bool lsbc_chunk_all_zero(const char *p, u32 n)
{
	u32 i;

	if (!IS_ALIGNED((unsigned long)p, sizeof(u64)) || (n & 7))
		return false;
	for (i = 0; i < n; i += sizeof(u64)) {
		if (*(const u64 *)(p + i))
			return false;
	}
	return true;
}

/* printable runs from the ring; skip/len are counted in output bytes so a
 * second pass can keep only the newest text
 */
static u32 lsbc_scan_ring(bool store, u32 skip)
{
	char *buf = log_buf_addr_get();
	char *out = lsbc_text + LSBC_HDR_MAX;
	u32 blen, off, len = 0, seen = 0;

	if (!buf)
		return 0;
	blen = log_buf_len_get();
	if (blen < 0x1000)
		return 0;
	for (off = 0; off < blen; off += 0x4000) {
		u32 n = blen - off, i, run = 0;

		if (n > 0x4000)
			n = 0x4000;
		if (lsbc_chunk_all_zero(buf + off, n))
			continue;
		for (i = 0; i < n; i++) {
			char c = buf[off + i];

			if (c >= 0x20 && c < 0x7f) {
				run++;
				continue;
			}
			if (run >= 8 && !lsbc_spam(buf + off + i - run,
						   run > 240 ? 240 : run)) {
				u32 take = run > 240 ? 240 : run;
				u32 st = i - run;

				if (seen >= skip) {
					if (store) {
						if (len + take + 1 > LSBC_BODY_MAX)
							return len;
						memcpy(out + len, buf + off + st,
						       take);
						len += take;
						out[len++] = '\n';
					} else {
						len += take + 1;
					}
				}
				seen += take + 1;
			}
			run = 0;
		}
	}
	return len;
}

static u32 lsbc_ring_text(void)
{
	u32 total = lsbc_scan_ring(false, 0);
	u32 skip = total > LSBC_BODY_MAX ? total - LSBC_BODY_MAX : 0;

	return lsbc_scan_ring(true, skip);
}

/* __init-only helper for stages 1..4 before slab/vmalloc are ready */
static void __init lsbc_early_write_phys(phys_addr_t pa, const char *src, u32 len)
{
	u32 done = 0;

	while (done < len) {
		phys_addr_t cur = pa + done;
		u32 inpg = cur & 0xfff;
		u32 chunk = len - done;
		void *m;

		if (chunk > 4096 - inpg)
			chunk = 4096 - inpg;
		m = early_memremap(cur & ~0xfffUL, 4096);
		if (!m)
			return;
		memcpy((char *)m + inpg, src + done, chunk);
		dcache_clean_poc((unsigned long)m + inpg,
				 (unsigned long)m + inpg + chunk);
		early_memunmap(m, 4096);
		done += chunk;
	}
}

static void lsbc_format_trace(char tr[LSBC_TRACE_MAX], u32 stage, u32 sub,
			      const char *note)
{
	int n;
	u32 i;
	phys_addr_t kb_pa = 0;
	char *kb = log_buf_addr_get();

	if (kb)
		kb_pa = __pa(kb);
	memset(tr, ' ', LSBC_TRACE_MAX);
	n = snprintf(tr, LSBC_TRACE_MAX - 1,
		     "\nLSBC55 st=%u sub=%u t=%llx sup=%d kb=%x kl=%u pre=%u/%u pr=%d cr=%u/%lu pc=%llx lr=%llx esr=%llx far=%llx n=%s",
		     stage, sub, read_sysreg(cntpct_el0), suppress_printk,
		     (u32)kb_pa, log_buf_len_get(),
		     lsbc_last_pre, lsbc_last_post, lsbc_last_pr,
		     lsbc_crash_cnt, lsbc_last_val,
		     lsbc_last_pc, lsbc_last_lr, lsbc_last_esr, lsbc_last_far,
		     note ? note : (lsbc_last_note[0] ? lsbc_last_note : "-"));
	if (n < 0)
		n = 0;
	for (i = 0; i < LSBC_TRACE_MAX - 1; i++) {
		if (tr[i] == '\0')
			tr[i] = ' ';
	}
	tr[LSBC_TRACE_MAX - 1] = '\n';
}

static void lsbc_dram_sync(u32 off, u32 len)
{
	if (!lsbc_dst_va || off + len > lsbc_dst_room)
		return;
	if (lsbc_dst_cached)
		dcache_clean_poc((unsigned long)lsbc_dst_va + off,
				 (unsigned long)lsbc_dst_va + off + len);
	wmb();
}

static void lsbc_trace_step(u32 stage, u32 sub, const char *note)
{
	char tr[LSBC_TRACE_MAX];
	u32 dst, min_sz;

	if (lsbc_hdr_va) {
		writel((stage << 16) | (sub & 0xffffU),
		       lsbc_hdr_va + LSBC_OFF_TRACE_STEP);
	}
	if (!lsbc_dst_va || lsbc_dst_room < LSBC_TRACE_MAX)
		return;

	lsbc_format_trace(tr, stage, sub, note);
	memcpy(lsbc_dst_va, tr, LSBC_TRACE_MAX);
	lsbc_dram_sync(0, LSBC_TRACE_MAX);

	if (lsbc_hdr_va && lsbc_c_size > 0x4000 &&
	    lsbc_c_off_pl + lsbc_c_sz_pl < lsbc_c_size) {
		dst = (lsbc_used0 + 0xfff) & ~0xfffUL;
		if (dst > lsbc_c_off_pl + lsbc_c_sz_pl && dst < lsbc_c_size) {
			min_sz = (dst - (lsbc_c_off_pl + lsbc_c_sz_pl)) +
				 LSBC_TRACE_MAX;
			if (readl(lsbc_hdr_va + LSBC_OFF_LK_SZ_LK) < min_sz)
				writel(min_sz, lsbc_hdr_va + LSBC_OFF_LK_SZ_LK);
		}
	}
}

noinline void __init lsbc_early_sram_mark(u32 stage)
{
	char tr[LSBC_TRACE_MAX];
	void *m;
	u32 dflag, dst, room, n, hlen, total;
	int hl;

	lsbc_last_pr = pr_notice("LSBC:stage %u enter @%llu ms\n", stage,
				 sched_clock() / 1000000ULL);

	m = early_memremap(LSBC_SRAM_PHYS, LSBC_SRAM_MAP_SIZE);
	if (!m)
		return;
	*(u32 *)((char *)m + LSBC_OFF_SIG) = LSBC_SRAMSIG;
	*(u32 *)((char *)m + LSBC_OFF_DSIG) = LSBC_DRAMSIG;
	*(u32 *)((char *)m + LSBC_OFF_KLOG_ADDR) = (u32)__pa(log_buf_addr_get());
	*(u32 *)((char *)m + LSBC_OFF_KLOG_SIZE) = log_buf_len_get();
	dflag = *(u32 *)((char *)m + LSBC_OFF_DFLAG);
	*(u32 *)((char *)m + LSBC_OFF_DFLAG) = dflag | LSBC_EARLY_PRINTK;
	*(u32 *)((char *)m + LSBC_OFF_TRACE_STEP) = (stage << 16);

	lsbc_c_base = *(u32 *)((char *)m + LSBC_OFF_DBUF_ADDR);
	lsbc_c_size = *(u32 *)((char *)m + LSBC_OFF_DBUF_SIZE);
	lsbc_c_off_pl = *(u32 *)((char *)m + LSBC_OFF_LK_OFF_PL);
	lsbc_c_sz_pl = *(u32 *)((char *)m + LSBC_OFF_LK_SZ_PL);
	if (!lsbc_used0)
		lsbc_used0 = lsbc_c_off_pl + lsbc_c_sz_pl +
			     *(u32 *)((char *)m + LSBC_OFF_LK_SZ_LK);
	early_memunmap(m, LSBC_SRAM_MAP_SIZE);

	if (!lsbc_c_base || lsbc_c_size <= 0x4000 ||
	    lsbc_c_off_pl + lsbc_c_sz_pl >= lsbc_c_size)
		return;

	dst = (lsbc_used0 + 0xfff) & ~0xfffUL;
	if (dst >= lsbc_c_size)
		return;
	room = lsbc_c_size - dst;
	if (room < LSBC_TRACE_MAX + 0x800)
		return;

	lsbc_format_trace(tr, stage, 0, "early");
	lsbc_early_write_phys(lsbc_c_base + dst, tr, LSBC_TRACE_MAX);

	hl = snprintf(lsbc_text, LSBC_HDR_MAX,
		      "\n==== LSBC ring stage %u t=%llx ====\n",
		      stage, read_sysreg(cntpct_el0));
	if (hl < 0)
		return;
	hlen = hl < LSBC_HDR_MAX ? hl : LSBC_HDR_MAX - 1;
	n = lsbc_ring_text();
	if (n + hlen > room - LSBC_TRACE_MAX)
		n = room - LSBC_TRACE_MAX - hlen;
	memmove(lsbc_text + hlen, lsbc_text + LSBC_HDR_MAX, n);
	total = hlen + n;

	lsbc_early_write_phys(lsbc_c_base + dst + LSBC_TRACE_MAX,
			      lsbc_text, total);

	m = early_memremap(LSBC_SRAM_PHYS, LSBC_SRAM_MAP_SIZE);
	if (m) {
		*(u32 *)((char *)m + LSBC_OFF_LK_SZ_LK) =
			(dst - (lsbc_c_off_pl + lsbc_c_sz_pl)) +
			LSBC_TRACE_MAX + total;
		early_memunmap(m, LSBC_SRAM_MAP_SIZE);
	}
}

static bool lsbc_range_is_linear_ram(phys_addr_t start, size_t size)
{
	phys_addr_t p;

	for (p = PAGE_ALIGN_DOWN(start); p < PAGE_ALIGN(start + size);
	     p += PAGE_SIZE) {
		unsigned long pfn = __phys_to_pfn(p);

		if (!pfn_valid(pfn) || !memblock_is_map_memory(p))
			return false;
	}
	return true;
}

static void *lsbc_vmap_noncached(phys_addr_t start, size_t size)
{
	struct page **pages;
	phys_addr_t page_start = start - offset_in_page(start);
	unsigned int page_count = DIV_ROUND_UP(size + offset_in_page(start),
					       PAGE_SIZE);
	unsigned int i;
	void *vaddr;

	if (!page_count)
		return NULL;
	pages = kmalloc_array(page_count, sizeof(struct page *), GFP_KERNEL);
	if (!pages)
		return NULL;
	for (i = 0; i < page_count; i++) {
		phys_addr_t addr = page_start + (phys_addr_t)i * PAGE_SIZE;
		unsigned long pfn = __phys_to_pfn(addr);

		if (!pfn_valid(pfn)) {
			kfree(pages);
			return NULL;
		}
		pages[i] = pfn_to_page(pfn);
	}
	vaddr = vmap(pages, page_count, VM_MAP,
		     pgprot_noncached(PAGE_KERNEL));
	kfree(pages);
	if (!vaddr)
		return NULL;
	return vaddr + offset_in_page(start);
}

static void __lsbc_mark_locked(u32 stage)
{
	u32 dflag, dst, room, n, hlen, total;
	int hl;

	if (!lsbc_hdr_va)
		return;

	writel(LSBC_SRAMSIG, lsbc_hdr_va + LSBC_OFF_SIG);
	writel(LSBC_DRAMSIG, lsbc_hdr_va + LSBC_OFF_DSIG);
	writel((u32)__pa(log_buf_addr_get()), lsbc_hdr_va + LSBC_OFF_KLOG_ADDR);
	writel(log_buf_len_get(), lsbc_hdr_va + LSBC_OFF_KLOG_SIZE);
	dflag = readl(lsbc_hdr_va + LSBC_OFF_DFLAG);
	writel(dflag | LSBC_EARLY_PRINTK, lsbc_hdr_va + LSBC_OFF_DFLAG);

	if (!lsbc_dst_va || !lsbc_c_base || !lsbc_c_size) {
		wmb();
		return;
	}

	dst = (lsbc_used0 + 0xfff) & ~0xfffUL;
	if (dst >= lsbc_c_size)
		return;
	room = lsbc_c_size - dst;
	if (room < LSBC_TRACE_MAX + 0x800 || lsbc_dst_room < room)
		return;

	hl = snprintf(lsbc_text, LSBC_HDR_MAX,
		      "\n==== LSBC ring stage %u t=%llx ====\n",
		      stage, read_sysreg(cntpct_el0));
	if (hl < 0)
		return;
	hlen = hl < LSBC_HDR_MAX ? hl : LSBC_HDR_MAX - 1;
	if (lsbc_dst_room >= LSBC_TRACE_MAX + hlen)
		memcpy((char *)lsbc_dst_va + LSBC_TRACE_MAX, lsbc_text, hlen);

	n = lsbc_ring_text();
	if (n + hlen > room - LSBC_TRACE_MAX)
		n = room - LSBC_TRACE_MAX - hlen;
	memmove(lsbc_text + hlen, lsbc_text + LSBC_HDR_MAX, n);
	total = hlen + n;

	if (n && lsbc_dst_room >= LSBC_TRACE_MAX + total)
		memcpy((char *)lsbc_dst_va + LSBC_TRACE_MAX + hlen,
		       lsbc_text + hlen, n);

	lsbc_dram_sync(LSBC_TRACE_MAX, total);
	writel((dst - (lsbc_c_off_pl + lsbc_c_sz_pl)) + LSBC_TRACE_MAX + total,
	       lsbc_hdr_va + LSBC_OFF_LK_SZ_LK);
	wmb();
}

static void lsbc_refresh_fn(struct timer_list *t)
{
	static u32 tick;
	unsigned long flags;
	u32 st = 0x60 + (tick++ & 0xf);

	lsbc_trace_step(st, 1, "tmr");
	if (raw_spin_trylock_irqsave(&lsbc_lock, flags)) {
		__lsbc_mark_locked(st);
		raw_spin_unlock_irqrestore(&lsbc_lock, flags);
	}
	lsbc_trace_step(st, 2, "tmr_end");
	mod_timer(t, jiffies + HZ / 5);
}

noinline void lsbc_arm_refresh(void)
{
	if (!lsbc_maps_inited || lsbc_armed)
		return;
	lsbc_armed = true;
	timer_setup(&lsbc_refresh_timer, lsbc_refresh_fn, 0);
	mod_timer(&lsbc_refresh_timer, jiffies + HZ / 5);
	lsbc_trace_step(26, 9, "refresh_armed");
}

noinline void lsbc_init_maps(void)
{
	unsigned long flags;
	u32 dst = 0, room = 0;

	if (lsbc_maps_inited)
		return;
	lsbc_maps_inited = true;

	lsbc_hdr_va = ioremap_wc(LSBC_SRAM_PHYS, LSBC_SRAM_MAP_SIZE);
	if (!lsbc_hdr_va) {
		pr_warn("LSBC: ioremap_wc(0x%lx) failed\n", LSBC_SRAM_PHYS);
		return;
	}

	lsbc_c_base = readl(lsbc_hdr_va + LSBC_OFF_DBUF_ADDR);
	lsbc_c_size = readl(lsbc_hdr_va + LSBC_OFF_DBUF_SIZE);
	lsbc_c_off_pl = readl(lsbc_hdr_va + LSBC_OFF_LK_OFF_PL);
	lsbc_c_sz_pl = readl(lsbc_hdr_va + LSBC_OFF_LK_SZ_PL);
	if (!lsbc_used0)
		lsbc_used0 = lsbc_c_off_pl + lsbc_c_sz_pl +
			     readl(lsbc_hdr_va + LSBC_OFF_LK_SZ_LK);

	if (lsbc_c_base && lsbc_c_size > 0x4000 &&
	    lsbc_c_off_pl + lsbc_c_sz_pl < lsbc_c_size) {
		dst = (lsbc_used0 + 0xfff) & ~0xfffUL;
		if (dst < lsbc_c_size) {
			room = lsbc_c_size - dst;
			if (room >= LSBC_TRACE_MAX + 0x800) {
				phys_addr_t pa = (phys_addr_t)lsbc_c_base + dst;

				if (lsbc_range_is_linear_ram(pa, room)) {
					lsbc_dst_va = phys_to_virt(pa);
					lsbc_dst_cached = true;
				} else {
					lsbc_dst_va = lsbc_vmap_noncached(
						pa, (room + 0xfff) & ~0xfffUL);
					lsbc_dst_cached = false;
				}
				if (lsbc_dst_va)
					lsbc_dst_room = room;
			}
		}
	}

	lsbc_last_pre = lsbc_ring_text();
	lsbc_last_pr = pr_notice(
		"LSBC:maps ready hdr=%d dst=%d cached=%d base=0x%x size=0x%x used0=0x%x room=0x%x pre=%u sup=%d\n",
		lsbc_hdr_va != NULL, lsbc_dst_va != NULL, lsbc_dst_cached,
		lsbc_c_base, lsbc_c_size, lsbc_used0, lsbc_dst_room,
		lsbc_last_pre, suppress_printk);
	lsbc_last_post = lsbc_ring_text();

	lsbc_trace_step(238, 1, "maps_ready");

	raw_spin_lock_irqsave(&lsbc_lock, flags);
	__lsbc_mark_locked(lsbc_dst_va ? 0xee : 0xef);
	raw_spin_unlock_irqrestore(&lsbc_lock, flags);

	lsbc_trace_step(238, 2, "maps_done");
}

noinline void lsbc_stash_crash(unsigned long val, u64 pc, u64 lr,
			       u64 esr, u64 far, u64 sp, const char *tag)
{
	char msg[LSBC_CRASH_STR_LEN];
	u32 cnt;

	memset(msg, 0, sizeof(msg));
	if (tag)
		snprintf(msg, sizeof(msg), "%s pc=%pS lr=%pS",
			 tag, (void *)pc, (void *)lr);
	else
		snprintf(msg, sizeof(msg), "v=%lu pc=%pS lr=%pS",
			 val, (void *)pc, (void *)lr);

	cnt = ++lsbc_crash_cnt;
	lsbc_last_val = val;
	lsbc_last_pc = pc;
	lsbc_last_lr = lr;
	lsbc_last_esr = esr;
	lsbc_last_far = far;
	strscpy(lsbc_last_note, msg, sizeof(lsbc_last_note));

	if (lsbc_hdr_va) {
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_MAGIC,
				  LSBC_CRASH_MAGIC);
		writel((u32)val, lsbc_hdr_va + LSBC_CRASH_OFF_VAL);
		writel(cnt, lsbc_hdr_va + LSBC_CRASH_OFF_CNT);
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_PC, pc);
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_LR, lr);
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_ESR, esr);
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_FAR, far);
		lsbc_sram_write64(lsbc_hdr_va, LSBC_CRASH_OFF_SP, sp);
		memcpy_toio(lsbc_hdr_va + LSBC_CRASH_OFF_STR, msg, sizeof(msg));
		wmb();
	}

	lsbc_trace_step(0xdeadU, cnt, lsbc_last_note);
}

noinline void lsbc_publish_klog_tail(void)
{
	unsigned long flags;

	lsbc_trace_step(0x50, 1, "pub");
	raw_spin_lock_irqsave(&lsbc_lock, flags);
	__lsbc_mark_locked(0x50);
	raw_spin_unlock_irqrestore(&lsbc_lock, flags);
	lsbc_trace_step(0x50, 2, "pub_done");
}

noinline void lsbc_sram_mark(u32 stage)
{
	unsigned long flags;

	lsbc_trace_step(stage, 1, "enter");
	if (stage != 44 && (stage < 0x90 || stage > 0x9f))
		lsbc_last_pr = pr_notice("LSBC:stage %u enter @%llu ms\n", stage,
					 sched_clock() / 1000000ULL);
	lsbc_trace_step(stage, 2, "printed");

	raw_spin_lock_irqsave(&lsbc_lock, flags);
	lsbc_trace_step(stage, 3, "locked");
	__lsbc_mark_locked(stage);
	raw_spin_unlock_irqrestore(&lsbc_lock, flags);
	lsbc_trace_step(stage, 4, "exit");
}

noinline void lsbc_sram_mark_trylock(u32 stage)
{
	unsigned long flags;

	lsbc_trace_step(stage, 1, "try_enter");
	if (stage != 44 && (stage < 0x90 || stage > 0x9f))
		lsbc_last_pr = pr_notice("LSBC:stage %u enter @%llu ms\n", stage,
					 sched_clock() / 1000000ULL);
	lsbc_trace_step(stage, 2, "try_prt");

	if (raw_spin_trylock_irqsave(&lsbc_lock, flags)) {
		__lsbc_mark_locked(stage);
		raw_spin_unlock_irqrestore(&lsbc_lock, flags);
		lsbc_trace_step(stage, 4, "try_done");
	}
}

#else
noinline void __init lsbc_early_sram_mark(u32 stage) { }
noinline void lsbc_init_maps(void) { }
noinline void lsbc_arm_refresh(void) { }
noinline void lsbc_publish_klog_tail(void) { }
noinline void lsbc_sram_mark(u32 stage) { }
noinline void lsbc_sram_mark_trylock(u32 stage) { }
noinline void lsbc_stash_crash(unsigned long val, u64 pc, u64 lr,
			       u64 esr, u64 far, u64 sp, const char *tag) { }
#endif

void __init __no_sanitize_address setup_arch(char **cmdline_p)
{
	setup_initial_init_mm(_stext, _etext, _edata, _end);

	*cmdline_p = boot_command_line;

	kaslr_init();

	/*
	 * If know now we are going to need KPTI then use non-global
	 * mappings from the start, avoiding the cost of rewriting
	 * everything later.
	 */
	arm64_use_ng_mappings = kaslr_requires_kpti();

	early_fixmap_init();
	early_ioremap_init();
	lsbc_early_sram_mark(1);

	setup_machine_fdt(__fdt_pointer);

	/*
	 * Initialise the static keys early as they may be enabled by the
	 * cpufeature code and early parameters.
	 */
	jump_label_init();
	parse_early_param();

	dynamic_scs_init();

	/*
	 * Unmask asynchronous aborts and fiq after bringing up possible
	 * earlycon. (Report possible System Errors once we can report this
	 * occurred).
	 */
	local_daif_restore(DAIF_PROCCTX_NOIRQ);

	/*
	 * TTBR0 is only used for the identity mapping at this stage. Make it
	 * point to zero page to avoid speculatively fetching new entries.
	 */
	cpu_uninstall_idmap();

	xen_early_init();
	efi_init();

	if (!efi_enabled(EFI_BOOT)) {
		if ((u64)_text % MIN_KIMG_ALIGN)
			pr_warn(FW_BUG "Kernel image misaligned at boot, please fix your bootloader!");
		WARN_TAINT(mmu_enabled_at_boot, TAINT_FIRMWARE_WORKAROUND,
			   FW_BUG "Booted with MMU enabled!");
	}

	arm64_memblock_init();

	paging_init();

	acpi_table_upgrade();

	/* Parse the ACPI tables for possible boot-time configuration */
	acpi_boot_table_init();

	if (acpi_disabled)
		unflatten_device_tree();

	bootmem_init();

	kasan_init();

	request_standard_resources();

	early_ioremap_reset();

	if (acpi_disabled)
		psci_dt_init();
	else
		psci_acpi_init();

	init_bootcpu_ops();
	smp_init_cpus();
	smp_build_mpidr_hash();

#ifdef CONFIG_ARM64_SW_TTBR0_PAN
	/*
	 * Make sure init_thread_info.ttbr0 always generates translation
	 * faults in case uaccess_enable() is inadvertently called by the init
	 * thread.
	 */
	init_task.thread_info.ttbr0 = phys_to_ttbr(__pa_symbol(reserved_pg_dir));
#endif

	if (boot_args[1] || boot_args[2] || boot_args[3]) {
		pr_err("WARNING: x1-x3 nonzero in violation of boot protocol:\n"
			"\tx1: %016llx\n\tx2: %016llx\n\tx3: %016llx\n"
			"This indicates a broken bootloader or old kernel\n",
			boot_args[1], boot_args[2], boot_args[3]);
	}
}

static inline bool cpu_can_disable(unsigned int cpu)
{
#ifdef CONFIG_HOTPLUG_CPU
	const struct cpu_operations *ops = get_cpu_ops(cpu);

	if (ops && ops->cpu_can_disable)
		return ops->cpu_can_disable(cpu);
#endif
	return false;
}

static int __init topology_init(void)
{
	int i;

	for_each_possible_cpu(i) {
		struct cpu *cpu = &per_cpu(cpu_data.cpu, i);
		cpu->hotpluggable = cpu_can_disable(i);
		register_cpu(cpu, i);
	}

	return 0;
}
subsys_initcall(topology_init);

static void dump_kernel_offset(void)
{
	const unsigned long offset = kaslr_offset();

	if (IS_ENABLED(CONFIG_RANDOMIZE_BASE) && offset > 0) {
		pr_emerg("Kernel Offset: 0x%lx from 0x%lx\n",
			 offset, KIMAGE_VADDR);
		pr_emerg("PHYS_OFFSET: 0x%llx\n", PHYS_OFFSET);
	} else {
		pr_emerg("Kernel Offset: disabled\n");
	}
}

static int arm64_panic_block_dump(struct notifier_block *self,
				  unsigned long v, void *p)
{
	dump_kernel_offset();
	dump_cpu_features();
	dump_mem_limit();
	return 0;
}

static struct notifier_block arm64_panic_block = {
	.notifier_call = arm64_panic_block_dump
};

static int __init register_arm64_panic_block(void)
{
	atomic_notifier_chain_register(&panic_notifier_list,
				       &arm64_panic_block);
	return 0;
}
device_initcall(register_arm64_panic_block);

static int __init check_mmu_enabled_at_boot(void)
{
	if (!efi_enabled(EFI_BOOT) && mmu_enabled_at_boot)
		panic("Non-EFI boot detected with MMU and caches enabled");
	return 0;
}
device_initcall_sync(check_mmu_enabled_at_boot);

void kvm_arm_init_hyp_services(void)
{
	kvm_init_ioremap_services();
	kvm_init_memshare_services();
	kvm_init_memrelinquish_services();
}
