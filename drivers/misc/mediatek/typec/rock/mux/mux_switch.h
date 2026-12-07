/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020 MediaTek Inc.
 */
#ifndef MTK_TYPEC_MUX_SWITCH_H
#define MTK_TYPEC_MUX_SWITCH_H

struct typec_switch_dev *mtk_typec_switch_register(struct device *dev,
			const struct typec_switch_desc *desc);
void mtk_typec_switch_unregister(struct typec_switch_dev *sw);
struct typec_mux_dev *mtk_typec_mux_register(struct device *dev,
			const struct typec_mux_desc *desc);
void mtk_typec_mux_unregister(struct typec_mux_dev *mux);

/* Drive a registered mux/switch device (6.6 core keeps set() out of the
 * class device, so callers go through the mtk hook that owns it).
 */
int mtk_typec_mux_set(struct typec_mux_dev *mux, struct typec_mux_state *state);
int mtk_typec_switch_set(struct typec_switch_dev *sw,
			 enum typec_orientation orientation);

extern void mtk_dp_SWInterruptSet(int bstatus);
extern void mtk_dp_aux_swap_enable(bool enable);

#endif	/* MTK_TYPEC_MUX_SWITCH_H */
