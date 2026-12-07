/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Copyright (c) 2015-2016 MediaTek Inc.
 * Author: Yong Wu <yong.wu@mediatek.com>
 */
#ifndef MTK_IOMMU_SMI_H
#define MTK_IOMMU_SMI_H

#include <linux/bitops.h>
#include <linux/device.h>

#if IS_ENABLED(CONFIG_MTK_SMI)

/* ATF command ids, shared with the secure monitor (mtk_iommu ABI) */
enum iommu_atf_cmd {
	IOMMU_ATF_CMD_CONFIG_SMI_LARB,		/* For mm master to en/disable iommu */
	IOMMU_ATF_CMD_CONFIG_INFRA_IOMMU,	/* For infra master through iommu */
	IOMMU_ATF_CMD_MAX,
};
#define MTK_SMI_MMU_EN(port)	BIT(port)

struct mtk_smi_larb_iommu {
	struct device *dev;
	unsigned int   mmu;
	unsigned char  bank[32];
};

#endif

#if IS_ENABLED(CONFIG_MTK_SMI)
int mtk_smi_larb_get(struct device *larbdev);
s32 smi_sysram_enable(struct device *larbdev, const u32 master_id,
		      const bool enable, const char *user);
void mtk_smi_larb_put(struct device *larbdev);
#else
static inline int mtk_smi_larb_get(struct device *larbdev) { return 0; }
static inline void mtk_smi_larb_put(struct device *larbdev) { }
#endif
void mtk_smi_init_power_off(void);
s32 mtk_smi_dbg_hang_detect(const char *user);

void mtk_smi_common_bw_set(struct device *dev, const u32 port, const u32 val);
void mtk_smi_larb_bw_set(struct device *dev, const u32 port, const u32 val);
s32 mtk_smi_dbg_cg_status(void);

int mtk_smi_driver_register_notifier(struct notifier_block *nb);
void mtk_smi_dump_last_pd(const char *user);

int mtk_smi_check_comm_ref_cnt(int id);
int mtk_smi_check_larb_ref_cnt(int id);

#endif
