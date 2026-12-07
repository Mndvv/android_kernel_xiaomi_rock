/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Copyright (c) 2020 MediaTek Inc.
 *
 * MediaTek interconnect provider surface.
 *
 * This header used to carry a private copy of the interconnect core structs
 * (struct icc_node / icc_provider / icc_onecell_data) because the 5.10 vendor
 * tree forked drivers/interconnect/core.c. 6.6 ships the real thing, so the
 * types now come from the core header and only the MTK wrappers are declared
 * here. The vendor core kept its per-node reverse links and direct request
 * list for its own aggregation; the 6.6 core does the equivalent walking
 * internally, so no consumer depends on those fields.
 */

#ifndef __MTK_INTERCONNECT_PROVIDER_H
#define __MTK_INTERCONNECT_PROVIDER_H

#include <linux/interconnect-provider.h>
#include <linux/of.h>

#include "mtk-interconnect.h"

struct of_phandle_args;

struct icc_node *of_mtk_icc_xlate_onecell(struct of_phandle_args *spec,
					  void *data);

#if IS_ENABLED(CONFIG_INTERCONNECT_MTK_EXTENSION)

struct icc_node *mtk_icc_node_create(int id);
void mtk_icc_node_destroy(int id);
int mtk_icc_link_create(struct icc_node *node, const int dst_id);
void mtk_icc_node_add(struct icc_node *node, struct icc_provider *provider);
void mtk_icc_node_del(struct icc_node *node);
int mtk_icc_provider_add(struct icc_provider *provider);
int mtk_icc_provider_del(struct icc_provider *provider);

#else

static inline struct icc_node *mtk_icc_node_create(int id)
{
	return ERR_PTR(-ENOTSUPP);
}

static inline void mtk_icc_node_destroy(int id)
{
}

static inline int mtk_icc_link_create(struct icc_node *node, const int dst_id)
{
	return -ENOTSUPP;
}

static inline void mtk_icc_node_add(struct icc_node *node,
				    struct icc_provider *provider)
{
}

static inline void mtk_icc_node_del(struct icc_node *node)
{
}

static inline int mtk_icc_provider_add(struct icc_provider *provider)
{
	return -ENOTSUPP;
}

static inline int mtk_icc_provider_del(struct icc_provider *provider)
{
	return -ENOTSUPP;
}

#endif /* CONFIG_INTERCONNECT_MTK_EXTENSION */

#endif /* __MTK_INTERCONNECT_PROVIDER_H */
