// SPDX-License-Identifier: GPL-2.0+
/*
 * Mediatek Watchdog Driver
 *
 * Copyright (C) 2014 Matthias Brugger
 *
 * Matthias Brugger <matthias.bgg@gmail.com>
 *
 * Based on sunxi_wdt.c
 */

#include <dt-bindings/reset/mt2712-resets.h>
#include <dt-bindings/reset/mediatek,mt6735-wdt.h>
#include <dt-bindings/reset/mediatek,mt6795-resets.h>
#include <dt-bindings/reset/mt7986-resets.h>
#include <dt-bindings/reset/mt8183-resets.h>
#include <dt-bindings/reset/mt8186-resets.h>
#include <dt-bindings/reset/mt8188-resets.h>
#include <dt-bindings/reset/mt8192-resets.h>
#include <dt-bindings/reset/mt8195-resets.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/kmsg_dump.h>
#include <linux/minmax.h>
#include <linux/string.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reset-controller.h>
#include <linux/types.h>
#include <linux/watchdog.h>
#include <linux/interrupt.h>
#include <linux/panic_notifier.h>
#include <linux/jiffies.h>
#include <linux/rcupdate.h>
#include <linux/sched/debug.h>
#include <linux/sched/signal.h>
#include <linux/workqueue.h>

#define WDT_MAX_TIMEOUT		31
#define WDT_MIN_TIMEOUT		2
#define WDT_LENGTH_TIMEOUT(n)	((n) << 5)

#define WDT_LENGTH		0x04
#define WDT_LENGTH_KEY		0x8

#define WDT_RST			0x08
#define WDT_RST_RELOAD		0x1971

#define WDT_MODE		0x00
#define WDT_MODE_EN		(1 << 0)
#define WDT_MODE_EXT_POL_LOW	(0 << 1)
#define WDT_MODE_EXT_POL_HIGH	(1 << 1)
#define WDT_MODE_EXRST_EN	(1 << 2)
#define WDT_MODE_IRQ_EN		(1 << 3)
#define WDT_MODE_AUTO_START	(1 << 4)
#define WDT_MODE_DUAL_EN	(1 << 6)
#define WDT_MODE_CNT_SEL	(1 << 8)
#define WDT_MODE_KEY		0x22000000

#define WDT_SWRST		0x14
#define WDT_SWRST_KEY		0x1209

#define WDT_SWSYSRST		0x18U
#define WDT_SWSYS_RST_KEY	0x88000000

#define DRV_NAME		"mtk-wdt"
#define DRV_VERSION		"1.0"

static bool nowayout = WATCHDOG_NOWAYOUT;
static unsigned int timeout;

struct mtk_wdt_dev {
	struct watchdog_device wdt_dev;
	void __iomem *wdt_base;
	spinlock_t lock; /* protects WDT_SWSYSRST reg */
	struct reset_controller_dev rcdev;
	bool disable_wdt_extrst;
	bool reset_by_toprgu;
};

struct mtk_wdt_data {
	int toprgu_sw_rst_num;
};

static const struct mtk_wdt_data mt2712_data = {
	.toprgu_sw_rst_num = MT2712_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt6735_data = {
	.toprgu_sw_rst_num = MT6735_TOPRGU_RST_NUM,
};

static const struct mtk_wdt_data mt6795_data = {
	.toprgu_sw_rst_num = MT6795_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt7986_data = {
	.toprgu_sw_rst_num = MT7986_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt8183_data = {
	.toprgu_sw_rst_num = MT8183_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt8186_data = {
	.toprgu_sw_rst_num = MT8186_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt8188_data = {
	.toprgu_sw_rst_num = MT8188_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt8192_data = {
	.toprgu_sw_rst_num = MT8192_TOPRGU_SW_RST_NUM,
};

static const struct mtk_wdt_data mt8195_data = {
	.toprgu_sw_rst_num = MT8195_TOPRGU_SW_RST_NUM,
};

static int toprgu_reset_update(struct reset_controller_dev *rcdev,
			       unsigned long id, bool assert)
{
	unsigned int tmp;
	unsigned long flags;
	struct mtk_wdt_dev *data =
		 container_of(rcdev, struct mtk_wdt_dev, rcdev);

	spin_lock_irqsave(&data->lock, flags);

	tmp = readl(data->wdt_base + WDT_SWSYSRST);
	if (assert)
		tmp |= BIT(id);
	else
		tmp &= ~BIT(id);
	tmp |= WDT_SWSYS_RST_KEY;
	writel(tmp, data->wdt_base + WDT_SWSYSRST);

	spin_unlock_irqrestore(&data->lock, flags);

	return 0;
}

static int toprgu_reset_assert(struct reset_controller_dev *rcdev,
			       unsigned long id)
{
	return toprgu_reset_update(rcdev, id, true);
}

static int toprgu_reset_deassert(struct reset_controller_dev *rcdev,
				 unsigned long id)
{
	return toprgu_reset_update(rcdev, id, false);
}

static int toprgu_reset(struct reset_controller_dev *rcdev,
			unsigned long id)
{
	int ret;

	ret = toprgu_reset_assert(rcdev, id);
	if (ret)
		return ret;

	return toprgu_reset_deassert(rcdev, id);
}

static const struct reset_control_ops toprgu_reset_ops = {
	.assert = toprgu_reset_assert,
	.deassert = toprgu_reset_deassert,
	.reset = toprgu_reset,
};

static int toprgu_register_reset_controller(struct platform_device *pdev,
					    int rst_num)
{
	int ret;
	struct mtk_wdt_dev *mtk_wdt = platform_get_drvdata(pdev);

	spin_lock_init(&mtk_wdt->lock);

	mtk_wdt->rcdev.owner = THIS_MODULE;
	mtk_wdt->rcdev.nr_resets = rst_num;
	mtk_wdt->rcdev.ops = &toprgu_reset_ops;
	mtk_wdt->rcdev.of_node = pdev->dev.of_node;
	ret = devm_reset_controller_register(&pdev->dev, &mtk_wdt->rcdev);
	if (ret != 0)
		dev_err(&pdev->dev,
			"couldn't register wdt reset controller: %d\n", ret);
	return ret;
}

static int mtk_wdt_restart(struct watchdog_device *wdt_dev,
			   unsigned long action, void *data)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base;
	u32 reg;

	wdt_base = mtk_wdt->wdt_base;

	/* Enable reset in order to issue a system reset instead of an IRQ */
	reg = readl(wdt_base + WDT_MODE);
	reg &= ~WDT_MODE_IRQ_EN;
	writel(reg | WDT_MODE_KEY, wdt_base + WDT_MODE);

	while (1) {
		writel(WDT_SWRST_KEY, wdt_base + WDT_SWRST);
		mdelay(5);
	}

	return 0;
}

static unsigned long mtk_wdt_boot_deadline;
static bool mtk_wdt_deadline_armed;
static int mtk_wdt_open_cnt;

/*
 * LSBC bring-up capture switch (s87).
 *
 * The 60 s hang capture (mtk_wdt_hang_fn -> expdb ring dump -> panic) and
 * the 60 s boot deadline are bring-up instrumentation: they are kept in
 * the tree for future captures, but they are no longer armed by default so
 * a full Android boot can finish. Re-arm them per boot with
 *   insmod mtk_wdt.ko lsbc_capture=1      (or mtk_wdt.lsbc_capture=1)
 * mtk_wdt_panic_cb stays registered either way, so real panics still
 * preserve expdb.
 */
static bool lsbc_capture;
module_param(lsbc_capture, bool, 0644);
MODULE_PARM_DESC(lsbc_capture, "arm the 60s LSBC hang capture and boot deadline");

static int mtk_wdt_ping(struct watchdog_device *wdt_dev)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base = mtk_wdt->wdt_base;

	if (mtk_wdt_deadline_armed && time_after_eq(jiffies, mtk_wdt_boot_deadline)) {
		pr_emerg_once("LSBC: boot_deadline reached, stopping WDT reload (open_cnt=%d)\n",
			      mtk_wdt_open_cnt);
		return 0;
	}

	iowrite32(WDT_RST_RELOAD, wdt_base + WDT_RST);

	return 0;
}

static int mtk_wdt_set_timeout(struct watchdog_device *wdt_dev,
				unsigned int timeout)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base = mtk_wdt->wdt_base;
	u32 reg;

	wdt_dev->timeout = timeout;
	/*
	 * In dual mode, irq will be triggered at timeout / 2
	 * the real timeout occurs at timeout
	 */
	if (wdt_dev->pretimeout)
		wdt_dev->pretimeout = timeout / 2;

	/*
	 * One bit is the value of 512 ticks
	 * The clock has 32 KHz
	 */
	reg = WDT_LENGTH_TIMEOUT((timeout - wdt_dev->pretimeout) << 6)
			| WDT_LENGTH_KEY;
	iowrite32(reg, wdt_base + WDT_LENGTH);

	mtk_wdt_ping(wdt_dev);

	return 0;
}

static void mtk_wdt_init(struct watchdog_device *wdt_dev)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base;

	wdt_base = mtk_wdt->wdt_base;

	if (readl(wdt_base + WDT_MODE) & WDT_MODE_EN) {
		u32 reg = readl(wdt_base + WDT_MODE);

		if (wdt_dev->pretimeout)
			reg |= (WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
		reg |= WDT_MODE_KEY;
		iowrite32(reg, wdt_base + WDT_MODE);
		set_bit(WDOG_HW_RUNNING, &wdt_dev->status);
		mtk_wdt_set_timeout(wdt_dev, wdt_dev->timeout);
	}
}

static int mtk_wdt_stop(struct watchdog_device *wdt_dev)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base = mtk_wdt->wdt_base;
	u32 reg;

	reg = readl(wdt_base + WDT_MODE);
	reg &= ~WDT_MODE_EN;
	reg |= WDT_MODE_KEY;
	iowrite32(reg, wdt_base + WDT_MODE);

	return 0;
}

static int mtk_wdt_start(struct watchdog_device *wdt_dev)
{
	u32 reg;

	if (watchdog_active(wdt_dev)) {
		mtk_wdt_open_cnt++;
		pr_info_once("LSBC: userspace watchdog0 started (cnt=%d)\n",
			     mtk_wdt_open_cnt);
	}
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdt_dev);
	void __iomem *wdt_base = mtk_wdt->wdt_base;
	int ret;

	ret = mtk_wdt_set_timeout(wdt_dev, wdt_dev->timeout);
	if (ret < 0)
		return ret;

	reg = ioread32(wdt_base + WDT_MODE);
	if (wdt_dev->pretimeout)
		reg |= (WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	else
		reg &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	if (mtk_wdt->disable_wdt_extrst)
		reg &= ~WDT_MODE_EXRST_EN;
	if (mtk_wdt->reset_by_toprgu)
		reg |= WDT_MODE_CNT_SEL;
	reg |= (WDT_MODE_EN | WDT_MODE_KEY);
	iowrite32(reg, wdt_base + WDT_MODE);

	return 0;
}

static int mtk_wdt_set_pretimeout(struct watchdog_device *wdd,
				  unsigned int timeout)
{
	struct mtk_wdt_dev *mtk_wdt = watchdog_get_drvdata(wdd);
	void __iomem *wdt_base = mtk_wdt->wdt_base;
	u32 reg = ioread32(wdt_base + WDT_MODE);

	if (timeout && !wdd->pretimeout) {
		wdd->pretimeout = wdd->timeout / 2;
		reg |= (WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	} else if (!timeout && wdd->pretimeout) {
		wdd->pretimeout = 0;
		reg &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	} else {
		return 0;
	}

	reg |= WDT_MODE_KEY;
	iowrite32(reg, wdt_base + WDT_MODE);

	return mtk_wdt_set_timeout(wdd, wdd->timeout);
}

static irqreturn_t mtk_wdt_isr(int irq, void *arg)
{
	struct watchdog_device *wdd = arg;

	pr_emerg("mtk_wdt: WDT bark pretimeout IRQ (timeout=%u pretimeout=%u), panicking for log dump\n",
		 wdd->timeout, wdd->pretimeout);
	panic("mtk_wdt: WDT bark pretimeout");
	watchdog_notify_pretimeout(wdd);

	return IRQ_HANDLED;
}

static const struct watchdog_info mtk_wdt_info = {
	.identity	= DRV_NAME,
	.options	= WDIOF_SETTIMEOUT |
			  WDIOF_KEEPALIVEPING |
			  WDIOF_MAGICCLOSE,
};

static const struct watchdog_info mtk_wdt_pt_info = {
	.identity	= DRV_NAME,
	.options	= WDIOF_SETTIMEOUT |
			  WDIOF_PRETIMEOUT |
			  WDIOF_KEEPALIVEPING |
			  WDIOF_MAGICCLOSE,
};

static const struct watchdog_ops mtk_wdt_ops = {
	.owner		= THIS_MODULE,
	.start		= mtk_wdt_start,
	.stop		= mtk_wdt_stop,
	.ping		= mtk_wdt_ping,
	.set_timeout	= mtk_wdt_set_timeout,
	.set_pretimeout	= mtk_wdt_set_pretimeout,
	.restart	= mtk_wdt_restart,
};

static struct mtk_wdt_dev *g_mtk_wdt;

static int mtk_wdt_panic_cb(struct notifier_block *nb, unsigned long val, void *v)
{
	struct mtk_wdt_dev *mtk_wdt = g_mtk_wdt;
	u32 reg;

	if (!mtk_wdt || !mtk_wdt->wdt_base)
		return NOTIFY_DONE;

	reg = readl(mtk_wdt->wdt_base + WDT_MODE);
	reg &= ~(WDT_MODE_IRQ_EN | WDT_MODE_DUAL_EN);
	reg |= (WDT_MODE_EN | WDT_MODE_EXRST_EN | WDT_MODE_KEY);
	iowrite32(reg, mtk_wdt->wdt_base + WDT_MODE);
	iowrite32(WDT_LENGTH_TIMEOUT(5U << 6) | WDT_LENGTH_KEY,
		  mtk_wdt->wdt_base + WDT_LENGTH);
	iowrite32(WDT_RST_RELOAD, mtk_wdt->wdt_base + WDT_RST);

	return NOTIFY_OK;
}

static struct notifier_block mtk_wdt_panic_nb = {
	.notifier_call = mtk_wdt_panic_cb,
	.priority = -100,
};

#define MTK_WDT_HANG_LINE	400U
#define MTK_WDT_HANG_USB	(4U * 1024U)
#define MTK_WDT_HANG_MID	(17U * 1024U)
/* first part of the mid window stays unfiltered, rest is key filtered */
#define MTK_WDT_HANG_MID_RAW	(6U * 1024U)
#define MTK_WDT_HANG_TAIL	(4U * 1024U)

/* keyword set for the newest-lines tail (failure summary) */
static const char *const mtk_wdt_hang_keys[] = {
	"[drm", "mediatek-drm", "mtk_drm", "mtk-dsi", "mtk_dsi", "panel",
	"lcm", "cmdq", "GCE", "DISP", "MMSYS", "iommu", "tphy", "musb",
	"extcon", "mt_usb", "usb_role", "Failed",
};

/* the CMDQ timeout pre-dump repeats ~10 KB four times; already decoded */
static const char *const mtk_wdt_hang_drop[] = {
	"[DISP]<0>", "SW timeout Pre-dump", "cmdq_dump_vcp_reg",
};

static const char *const mtk_wdt_hang_usb_keys[] = {
	"mt_usb", "musb", "tphy", "devinfo", "of_phy", "usb-phy", "usb0",
	"nvmem", "efuse",
};

/* our own output plus the noisiest userspace spam */
static bool mtk_wdt_hang_noise(const char *line)
{
	if (strstr(line, "HANG") || strstr(line, "LSBC") ||
	    strstr(line, "audit:") ||
	    strstr(line, "Dump trigger loop") ||
	    strstr(line, "Fixed dependency cycle") ||
	    strstr(line, "returned 517") || strstr(line, "returned -517") ||
	    strstr(line, "failed to get usb role") ||
	    strstr(line, "sys.usb.config=") || strstr(line, "config/usb_gadget"))
		return true;
	return false;
}

static bool mtk_wdt_hang_key(const char *line)
{
	unsigned int i;

	if (!line[0] || mtk_wdt_hang_noise(line))
		return false;
	for (i = 0; i < ARRAY_SIZE(mtk_wdt_hang_drop); i++) {
		if (strstr(line, mtk_wdt_hang_drop[i]))
			return false;
	}
	for (i = 0; i < ARRAY_SIZE(mtk_wdt_hang_keys); i++) {
		if (strstr(line, mtk_wdt_hang_keys[i]))
			return true;
	}
	return false;
}

static bool mtk_wdt_hang_usb(const char *line)
{
	unsigned int i;

	/* init: Loading/Loaded kernel module ... eats the slice; the probe
	 * prints that follow still match the usb keys.
	 */
	if (!line[0] || mtk_wdt_hang_noise(line) || strstr(line, "init: Load"))
		return false;
	for (i = 0; i < ARRAY_SIZE(mtk_wdt_hang_usb_keys); i++) {
		if (strstr(line, mtk_wdt_hang_usb_keys[i]))
			return true;
	}
	return false;
}

/* failure wording that must survive the filtered part of the mid window */
static const char *const mtk_wdt_hang_fail_keys[] = {
	"err", "fail", "timeout", "hang", "not found",
	"WARN", "Call trace", "Unable", "BUG", "esr=",
};

static bool mtk_wdt_hang_fail(const char *line)
{
	unsigned int i;

	if (!line[0] || mtk_wdt_hang_noise(line))
		return false;
	for (i = 0; i < ARRAY_SIZE(mtk_wdt_hang_fail_keys); i++) {
		if (strstr(line, mtk_wdt_hang_fail_keys[i]))
			return true;
	}
	return false;
}

/*
 * Everything printed before panic() is buried by later userspace spam and LSBC
 * keeps only the newest 0x8000 bytes, so the dump must be the last thing before
 * panic(). Three slices share that window:
 *   HANGU - usb/tphy/devinfo lines before the DRM anchor (ADB check)
 *   HANGM - ring text from CRTC0 first_enable on (~8.8 s). The first 6 KB is
 *           unfiltered, the rest keeps display/DRM/cmdq lines plus failure
 *           wording: 8.8 s -> 15 s is ~37 KB/s of raw text, more than the
 *           32 KB window holds, so an unfiltered run would stop at ~9 s.
 *   HANGT - newest keyword lines (the cmdq timeout summary)
 */
static void mtk_wdt_hang_dump_ring(void)
{
	struct kmsg_dump_iter iter;
	char line[MTK_WDT_HANG_LINE];
	size_t len, cost, kpos = 0, total = 0, cut, mid = 0, usb = 0;
	unsigned int nkey = 0, nrec = 0, nmid = 0, nusb = 0, ntail = 0;
	bool anchored = false;

	kmsg_dump_rewind(&iter);
	while (kmsg_dump_get_line(&iter, false, line, sizeof(line), &len)) {
		nrec++;
		line[min_t(size_t, len, sizeof(line) - 1)] = '\0';
		if (mtk_wdt_hang_key(line)) {
			nkey++;
			total += strlen(line) + 28;
		}
	}
	cut = total > MTK_WDT_HANG_TAIL ? total - MTK_WDT_HANG_TAIL : 0;

	kmsg_dump_rewind(&iter);
	while (kmsg_dump_get_line(&iter, false, line, sizeof(line), &len)) {
		line[min_t(size_t, len, sizeof(line) - 1)] = '\0';
		if (mtk_wdt_hang_noise(line))
			continue;
		cost = strlen(line) + 28;
		/*
		 * Test the anchor before the tail cut: on a short boot the
		 * anchor line can already be inside the tail window, and the
		 * "continue" below used to skip it, leaving anchored=0 for
		 * the whole capture.
		 */
		if (!anchored && strstr(line,
					"CRTC0 hold wakelock mtk_drm_crtc_first_enable")) {
			anchored = true;
			pr_emerg("HANGM anchor:%s\n", line);
			mid += cost;
			if (mtk_wdt_hang_key(line) && kpos >= cut) {
				pr_emerg("HANGT%04u:%s\n", ntail++, line);
				kpos += cost;
			}
			continue;
		}
		if (mtk_wdt_hang_key(line)) {
			if (kpos >= cut) {
				pr_emerg("HANGT%04u:%s\n", ntail++, line);
				kpos += cost;
				continue;
			}
			kpos += cost;
		}
		if (!anchored) {
			if (usb + cost <= MTK_WDT_HANG_USB &&
				   mtk_wdt_hang_usb(line)) {
				pr_emerg("HANGU%04u:%s\n", nusb++, line);
				usb += cost;
			}
			continue;
		}
		if (mid + cost <= MTK_WDT_HANG_MID &&
		    (mid < MTK_WDT_HANG_MID_RAW ||
		     mtk_wdt_hang_key(line) || mtk_wdt_hang_fail(line))) {
			pr_emerg("HANGM%04u:%s\n", nmid++, line);
			mid += cost;
		}
	}
	pr_emerg("HANG end: tail=%u/usb=%u/mid=%u anchored=%d key=%u/records=%u total=%zu\n",
		 ntail, nusb, nmid, anchored, nkey, nrec, total);
}

static void mtk_wdt_hang_fn(struct work_struct *work);
static DECLARE_DELAYED_WORK(mtk_wdt_hang_work, mtk_wdt_hang_fn);

static void mtk_wdt_hang_fn(struct work_struct *work)
{
	pr_emerg("LSBC: 60s bringup hang capture (open_cnt=%d)\n", mtk_wdt_open_cnt);
	mtk_wdt_hang_dump_ring();
	panic("LSBC: 60s bringup hang capture");
}

static void mtk_wdt_unreg_panic(void *data)
{
	mtk_wdt_deadline_armed = false;
	cancel_delayed_work_sync(&mtk_wdt_hang_work);
	atomic_notifier_chain_unregister(&panic_notifier_list, &mtk_wdt_panic_nb);
	g_mtk_wdt = NULL;
}

static int mtk_wdt_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mtk_wdt_dev *mtk_wdt;
	const struct mtk_wdt_data *wdt_data;
	int err, irq;

	mtk_wdt = devm_kzalloc(dev, sizeof(*mtk_wdt), GFP_KERNEL);
	if (!mtk_wdt)
		return -ENOMEM;

	platform_set_drvdata(pdev, mtk_wdt);

	mtk_wdt->wdt_base = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(mtk_wdt->wdt_base))
		return PTR_ERR(mtk_wdt->wdt_base);

	irq = platform_get_irq_optional(pdev, 0);
	if (irq > 0) {
		err = devm_request_irq(&pdev->dev, irq, mtk_wdt_isr, 0, "wdt_bark",
				       &mtk_wdt->wdt_dev);
		if (err)
			return err;

		mtk_wdt->wdt_dev.info = &mtk_wdt_pt_info;
		mtk_wdt->wdt_dev.pretimeout = WDT_MAX_TIMEOUT / 2;
	} else {
		if (irq == -EPROBE_DEFER)
			return -EPROBE_DEFER;

		mtk_wdt->wdt_dev.info = &mtk_wdt_info;
	}

	mtk_wdt->wdt_dev.ops = &mtk_wdt_ops;
	mtk_wdt->wdt_dev.timeout = WDT_MAX_TIMEOUT;
	mtk_wdt->wdt_dev.max_hw_heartbeat_ms = WDT_MAX_TIMEOUT * 1000;
	mtk_wdt->wdt_dev.min_timeout = WDT_MIN_TIMEOUT;
	mtk_wdt->wdt_dev.parent = dev;

	watchdog_init_timeout(&mtk_wdt->wdt_dev, timeout, dev);
	watchdog_set_nowayout(&mtk_wdt->wdt_dev, nowayout);
	watchdog_set_restart_priority(&mtk_wdt->wdt_dev, 128);

	watchdog_set_drvdata(&mtk_wdt->wdt_dev, mtk_wdt);

	mtk_wdt->disable_wdt_extrst =
		of_property_read_bool(dev->of_node, "mediatek,disable-extrst");

	mtk_wdt->reset_by_toprgu =
		of_property_read_bool(dev->of_node, "mediatek,reset-by-toprgu");

	if (lsbc_capture) {
		mtk_wdt_boot_deadline = jiffies + msecs_to_jiffies(60000);
		mtk_wdt_deadline_armed = true;
	}
	mtk_wdt_start(&mtk_wdt->wdt_dev);
	set_bit(WDOG_HW_RUNNING, &mtk_wdt->wdt_dev.status);

	watchdog_stop_on_reboot(&mtk_wdt->wdt_dev);
	err = devm_watchdog_register_device(dev, &mtk_wdt->wdt_dev);
	if (unlikely(err))
		return err;

	dev_info(dev, "Watchdog enabled (timeout=%d sec, nowayout=%d)\n",
		 mtk_wdt->wdt_dev.timeout, nowayout);

	wdt_data = of_device_get_match_data(dev);
	if (wdt_data) {
		err = toprgu_register_reset_controller(pdev,
						       wdt_data->toprgu_sw_rst_num);
		if (err)
			return err;
	}

	g_mtk_wdt = mtk_wdt;
	atomic_notifier_chain_register(&panic_notifier_list, &mtk_wdt_panic_nb);
	devm_add_action_or_reset(dev, mtk_wdt_unreg_panic, NULL);
	if (lsbc_capture)
		schedule_delayed_work(&mtk_wdt_hang_work,
				      msecs_to_jiffies(60000));

	return 0;
}

static int mtk_wdt_suspend(struct device *dev)
{
	struct mtk_wdt_dev *mtk_wdt = dev_get_drvdata(dev);

	if (watchdog_active(&mtk_wdt->wdt_dev))
		mtk_wdt_stop(&mtk_wdt->wdt_dev);

	return 0;
}

static int mtk_wdt_resume(struct device *dev)
{
	struct mtk_wdt_dev *mtk_wdt = dev_get_drvdata(dev);

	if (watchdog_active(&mtk_wdt->wdt_dev)) {
		mtk_wdt_start(&mtk_wdt->wdt_dev);
		mtk_wdt_ping(&mtk_wdt->wdt_dev);
	}

	return 0;
}

static const struct of_device_id mtk_wdt_dt_ids[] = {
	{ .compatible = "mediatek,mt2712-wdt", .data = &mt2712_data },
	{ .compatible = "mediatek,mt6589-wdt" },
	{ .compatible = "mediatek,mt6735-wdt", .data = &mt6735_data },
	{ .compatible = "mediatek,mt6795-wdt", .data = &mt6795_data },
	{ .compatible = "mediatek,mt7986-wdt", .data = &mt7986_data },
	{ .compatible = "mediatek,mt8183-wdt", .data = &mt8183_data },
	{ .compatible = "mediatek,mt8186-wdt", .data = &mt8186_data },
	{ .compatible = "mediatek,mt8188-wdt", .data = &mt8188_data },
	{ .compatible = "mediatek,mt8192-wdt", .data = &mt8192_data },
	{ .compatible = "mediatek,mt8195-wdt", .data = &mt8195_data },
	{ /* sentinel */ }
};
MODULE_DEVICE_TABLE(of, mtk_wdt_dt_ids);

static DEFINE_SIMPLE_DEV_PM_OPS(mtk_wdt_pm_ops,
				mtk_wdt_suspend, mtk_wdt_resume);

static struct platform_driver mtk_wdt_driver = {
	.probe		= mtk_wdt_probe,
	.driver		= {
		.name		= DRV_NAME,
		.pm		= pm_sleep_ptr(&mtk_wdt_pm_ops),
		.of_match_table	= mtk_wdt_dt_ids,
	},
};

module_platform_driver(mtk_wdt_driver);

module_param(timeout, uint, 0);
MODULE_PARM_DESC(timeout, "Watchdog heartbeat in seconds");

module_param(nowayout, bool, 0);
MODULE_PARM_DESC(nowayout, "Watchdog cannot be stopped once started (default="
			__MODULE_STRING(WATCHDOG_NOWAYOUT) ")");

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Matthias Brugger <matthias.bgg@gmail.com>");
MODULE_DESCRIPTION("Mediatek WatchDog Timer Driver");
MODULE_VERSION(DRV_VERSION);
