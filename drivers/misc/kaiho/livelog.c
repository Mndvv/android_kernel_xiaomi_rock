// SPDX-License-Identifier: GPL-2.0
/*
 * kaiho_livelog - keep the kernel log on flash while the kernel is running.
 *
 * ramoops/pstore already records printk into RAM, but that copy only reaches
 * the expdb partition when LK dumps it on the *next* boot. A hang that ends in
 * a forced reset loses the DRAM contents, so the log of the boot that hung is
 * gone exactly when it is needed.
 *
 * This driver closes that gap: a console registered at console_initcall time
 * collects every printk line into a ring buffer (replaying the log buffer that
 * already exists, so lines printed before this driver initialises are kept
 * too), and a kernel thread copies that ring into a reserved window at the tail
 * of the expdb partition once the block device is available.
 *
 * Placement inside expdb:
 *
 *   +---------------------------------+  first LBA
 *   | preloader log (writes forward)   |
 *   | ...                              |
 *   | this driver's window (1 MiB)     |  <- end - 4 MiB - 1 MiB
 *   | LK's HLG1 dump (part_size - 4M)  |  <- written by LK at boot, 192 KiB
 *   +---------------------------------+  last LBA
 *
 * The window holds a 4 KiB header followed by the log text. The text is written
 * first and the header last, so a torn write leaves the previous, still valid
 * header describing a complete text.
 */

#include <linux/bio.h>
#include <linux/blkdev.h>
#include <linux/console.h>
#include <linux/crc32.h>
#include <linux/delay.h>
#include <linux/device/class.h>
#include <linux/fs.h>
#include <linux/genhd.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/reboot.h>
#include <linux/sched.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/vmalloc.h>

#define LL_MAGIC		"KVLOG1\0\0"
#define LL_VERSION		1u

#define LL_HDR_BYTES		4096u
#define LL_TEXT_MAX		(1024u * 1024u)
#define LL_RING_BYTES		LL_TEXT_MAX

#define LL_WINDOW_SECTORS	2048u		/* 1 MiB, header + text */
#define LL_LK_RESERVE_SECTORS	8192u		/* 4 MiB kept for LK's dump */

#define LL_GPT_PROBE_BYTES	65536u		/* header + 128 entries */

/*
 * Header layout, little endian, the rest of the 4 KiB block zeroed:
 *   0  magic "KVLOG1"
 *   8  u32 version
 *  12  u32 text_len      bytes of text at window + 4096
 *  16  u32 text_crc32    crc32 of those bytes
 *  24  u64 seq           flush counter
 *  32  u64 uptime_ms
 *  40  u64 produced      total bytes ever handed to the console
 *  48  u64 base_lba      first LBA of this window
 *  56  u64 part_first    expdb first LBA
 *  64  u64 part_last     expdb last LBA
 */

struct kaiho_livelog {
	struct block_device *bdev;
	sector_t win_start;
	sector_t part_first;
	sector_t part_last;
	void *buf;			/* header + linearised text */
	char *ring;
	u64 produced;			/* bytes ever written to the ring */
	u64 seq;
};

static struct kaiho_livelog ll;
static DEFINE_SPINLOCK(ll_lock);
static struct console ll_con;
static bool ll_console_up;

/* ---- console capture ------------------------------------------------ */

static void ll_console_write(struct console *co, const char *s, unsigned int count)
{
	unsigned long flags;
	u64 pos;

	if (!ll.ring || !count)
		return;

	spin_lock_irqsave(&ll_lock, flags);
	pos = ll.produced % LL_RING_BYTES;
	if (count >= LL_RING_BYTES) {
		/* Keep the tail: anything older is overwritten immediately. */
		s += count - LL_RING_BYTES;
		count = LL_RING_BYTES;
		pos = 0;
	} else if (pos + count > LL_RING_BYTES) {
		unsigned int first = LL_RING_BYTES - pos;

		memcpy(ll.ring + pos, s, first);
		memcpy(ll.ring, s + first, count - first);
		ll.produced += count;
		spin_unlock_irqrestore(&ll_lock, flags);
		return;
	}
	memcpy(ll.ring + pos, s, count);
	ll.produced += count;
	spin_unlock_irqrestore(&ll_lock, flags);
}

/*
 * Copy the ring into the linear text area, oldest byte first. Returns the
 * number of text bytes; at most LL_TEXT_MAX.
 */
static unsigned int ll_linearise(void)
{
	char *text = (char *)ll.buf + LL_HDR_BYTES;
	unsigned long flags;
	u64 produced;
	unsigned int len, pos, tail;

	spin_lock_irqsave(&ll_lock, flags);
	produced = ll.produced;
	if (!produced) {
		spin_unlock_irqrestore(&ll_lock, flags);
		return 0;
	}
	pos = produced % LL_RING_BYTES;
	if (produced <= LL_RING_BYTES) {
		len = produced;
		memcpy(text, ll.ring, len);
	} else {
		len = LL_RING_BYTES;
		tail = LL_RING_BYTES - pos;	/* bytes from head to the end */
		memcpy(text, ll.ring + pos, tail);
		memcpy(text + tail, ll.ring, pos);
	}
	spin_unlock_irqrestore(&ll_lock, flags);
	return len;
}

/* ---- raw block I/O -------------------------------------------------- */

static int ll_bio_io(struct block_device *bdev, sector_t sector, void *buf,
		     size_t len, unsigned int opf)
{
	unsigned int nr = DIV_ROUND_UP(offset_in_page(buf) + len, PAGE_SIZE);
	struct bio *bio;
	int ret;

	if (!bdev || !len || (sector & ((bdev_logical_block_size(bdev) >> 9) - 1)))
		return -EINVAL;

	bio = bio_alloc(GFP_NOIO, nr);
	if (!bio)
		return -ENOMEM;

	bio_set_dev(bio, bdev);
	bio->bi_iter.bi_sector = sector;
	bio->bi_opf = opf;

	while (len) {
		unsigned int off = offset_in_page(buf);
		unsigned int chunk = min_t(size_t, len, PAGE_SIZE - off);

		if (bio_add_page(bio, vmalloc_to_page(buf), chunk, off) != chunk) {
			bio_put(bio);
			return -EINVAL;
		}
		buf += chunk;
		len -= chunk;
	}

	ret = blk_status_to_errno(submit_bio_wait(bio));
	bio_put(bio);
	return ret;
}

/* ---- finding expdb -------------------------------------------------- */

static u64 ll_le64(const u8 *p)
{
	return (u64)p[0] | ((u64)p[1] << 8) | ((u64)p[2] << 16) |
	       ((u64)p[3] << 24) | ((u64)p[4] << 32) | ((u64)p[5] << 40) |
	       ((u64)p[6] << 48) | ((u64)p[7] << 56);
}

static bool ll_gpt_entry_named(const u8 *e, const char *name)
{
	int i, n = strlen(name);

	/* GPT names are UTF-16LE; ASCII stays one 16-bit code unit per byte. */
	for (i = 0; i < n; i++) {
		if (e[56 + i * 2] != name[i] || e[56 + i * 2 + 1] != 0)
			return false;
	}
	return e[56 + n * 2] == 0 && e[56 + n * 2 + 1] == 0;
}

/* Returns 0 and fills part_first/part_last when @dev holds a GPT with expdb. */
static int ll_probe_dev(struct device *dev, void *data)
{
	struct kaiho_livelog *ll = data;
	struct block_device *bdev;
	const u8 *hdr, *ent;
	u32 nent, esz;
	u64 entry_lba, first = 0, last = 0;
	unsigned long long i;
	int ret;

	if (!dev->devt)
		return 0;

	bdev = blkdev_get_by_dev(dev->devt, FMODE_READ | FMODE_WRITE, ll);
	if (IS_ERR(bdev))
		return 0;

	ret = ll_bio_io(bdev, 0, ll->buf, LL_GPT_PROBE_BYTES, REQ_OP_READ);
	if (ret)
		goto out;

	hdr = (const u8 *)ll->buf + 512;
	if (memcmp(hdr, "EFI PART", 8))
		goto out;

	entry_lba = ll_le64(hdr + 72);
	nent = (u32)ll_le64(hdr + 80);
	esz = (u32)ll_le64(hdr + 84);
	if (esz < 128 || esz > 1024 || !nent || nent > 128)
		goto out;
	if (entry_lba * 512 + (u64)nent * esz > LL_GPT_PROBE_BYTES)
		goto out;

	ent = (const u8 *)ll->buf + entry_lba * 512;
	for (i = 0; i < nent; i++, ent += esz) {
		bool zero = true;
		int k;

		for (k = 0; k < 16; k++)
			if (ent[k]) {
				zero = false;
				break;
			}
		if (zero)
			continue;
		if (!ll_gpt_entry_named(ent, "expdb"))
			continue;
		first = ll_le64(ent + 32);
		last = ll_le64(ent + 40);
		break;
	}
	if (!first || last <= first)
		goto out;

	if (last + 1 - first < 32768) {	/* need at least 16 MiB */
		pr_info("kaiho_livelog: expdb too small (%llu sectors)\n",
			last + 1 - first);
		goto out;
	}

	ll->win_start = round_down(last + 1 - LL_LK_RESERVE_SECTORS -
				   LL_WINDOW_SECTORS,
				   bdev_logical_block_size(bdev) >> 9);
	if (ll->win_start < first)
		goto out;

	ll->bdev = bdev;
	ll->part_first = first;
	ll->part_last = last;
	/* Non-zero stops class_for_each_device, which is what "found it" means. */
	return 1;

out:
	blkdev_put(bdev, FMODE_READ | FMODE_WRITE);
	/* Keep scanning: most block devices are not the one holding expdb, and a
	 * read error on one of them must not end the search. */
	return 0;
}

static int ll_discover(void)
{
	class_for_each_device(&block_class, NULL, &ll, ll_probe_dev);
	if (!ll.bdev)
		return -ENOENT;

	pr_info("kaiho_livelog: expdb lba %llu..%llu, log window at lba %llu\n",
		(unsigned long long)ll.part_first,
		(unsigned long long)ll.part_last,
		(unsigned long long)ll.win_start);
	return 0;
}

/* ---- flushing ------------------------------------------------------- */

static void ll_put32(u8 *p, u32 v)
{
	p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}

static void ll_put64(u8 *p, u64 v)
{
	ll_put32(p, (u32)v);
	ll_put32(p + 4, (u32)(v >> 32));
}

static int ll_flush(void)
{
	u8 *hdr = ll.buf;
	unsigned int len, padded;
	int ret;

	len = ll_linearise();
	if (!len)
		return 0;

	padded = round_up(len, 4096);
	memset((char *)ll.buf + LL_HDR_BYTES + len, 0, padded - len);

	ret = ll_bio_io(ll.bdev, ll.win_start + LL_HDR_BYTES / 512,
			(char *)ll.buf + LL_HDR_BYTES, padded,
			REQ_OP_WRITE | REQ_SYNC);
	if (ret)
		return ret;

	ll.seq++;
	memset(hdr, 0, LL_HDR_BYTES);
	memcpy(hdr, LL_MAGIC, 8);
	ll_put32(hdr + 8, LL_VERSION);
	ll_put32(hdr + 12, len);
	ll_put32(hdr + 16, crc32_le(~0, (u8 *)ll.buf + LL_HDR_BYTES, len) ^ ~0);
	ll_put64(hdr + 24, ll.seq);
	ll_put64(hdr + 32, ktime_to_ms(ktime_get()));
	ll_put64(hdr + 40, ll.produced);
	ll_put64(hdr + 48, ll.win_start);
	ll_put64(hdr + 56, ll.part_first);
	ll_put64(hdr + 64, ll.part_last);

	return ll_bio_io(ll.bdev, ll.win_start, hdr, LL_HDR_BYTES,
			 REQ_OP_WRITE | REQ_SYNC);
}

static int ll_thread(void *data)
{
	u64 deadline = (u64)CONFIG_KAIHO_LIVELOG_SECONDS * 1000ULL;
	unsigned int wait_ms = 0;

	while (!kthread_should_stop()) {
		if (!ll.bdev) {
			if (ll_discover()) {
				wait_ms += 500;
				if (wait_ms % 5000 == 0)
					pr_info("kaiho_livelog: no expdb yet (%ums)\n",
						wait_ms);
				msleep(500);
				continue;
			}
			wait_ms = 0;
			continue;
		}
		if (ktime_to_ms(ktime_get()) > deadline)
			break;
		if (ll_flush())
			pr_info("kaiho_livelog: flush failed\n");
		msleep(CONFIG_KAIHO_LIVELOG_INTERVAL_MS);
	}

	pr_info("kaiho_livelog: stopped after %llu ms\n", (unsigned long long)deadline);
	return 0;
}

/* ---- restart trace --------------------------------------------------- */

/*
 * A restart is logged by the kernel as its command string and nothing else, so
 * a phone that reboots itself tells us what it asked for but never who asked.
 * This notifier runs first thing in the restart path, so the ring (and the
 * expdb copy of it) carries the calling task and the stack that reached it.
 */
static int ll_reboot_notifier(struct notifier_block *nb, unsigned long code,
			      void *data)
{
	const char *cmd = data;

	if (code != SYS_RESTART)
		return NOTIFY_DONE;

	pr_info("kaiho_restart: command='%s' pid=%d comm=%s\n",
		cmd ? cmd : "(none)", task_pid_nr(current), current->comm);
	dump_stack();
	return NOTIFY_DONE;
}

static struct notifier_block ll_reboot_nb = {
	.notifier_call = ll_reboot_notifier,
};

/* ---- init ----------------------------------------------------------- */

static int __init ll_console_init(void)
{
	ll.ring = vzalloc(LL_RING_BYTES);
	ll.buf = vzalloc(LL_HDR_BYTES + LL_TEXT_MAX);
	if (!ll.ring || !ll.buf)
		return 0;

	strscpy(ll_con.name, "kaiho_livelog", sizeof(ll_con.name));
	ll_con.write = ll_console_write;
	ll_con.flags = CON_PRINTBUFFER | CON_ENABLED | CON_ANYTIME;
	register_console(&ll_con);
	ll_console_up = true;
	register_reboot_notifier(&ll_reboot_nb);
	return 0;
}
console_initcall(ll_console_init);

static int __init ll_init(void)
{
	struct task_struct *t;

	if (!ll_console_up) {
		pr_info("kaiho_livelog: disabled (no memory)\n");
		return 0;
	}

	t = kthread_run(ll_thread, NULL, "kaiho_livelog");
	if (IS_ERR(t)) {
		pr_info("kaiho_livelog: no thread\n");
		return 0;
	}
	pr_info("kaiho_livelog: capturing into %u KiB ring\n",
		LL_RING_BYTES / 1024);
	return 0;
}
late_initcall(ll_init);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Persist the kernel log to the expdb partition while running");
