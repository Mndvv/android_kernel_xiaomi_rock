// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (c) 2020 MediaTek Inc.
 *
 * MTK interconnect extension.
 *
 * The 5.10 vendor tree carried a private fork of drivers/interconnect/core.c
 * because that tree had no upstream interconnect core. 6.6 ships both
 * include/linux/interconnect-provider.h and drivers/interconnect/core.c, so
 * this file keeps only the MediaTek surface: the mtk_* wrappers the vendor
 * drivers call, plus the MTK DT binding (#mtk-interconnect-cells, two
 * phandles per path). Node and provider management, path caching and
 * aggregation are delegated to the core, so MTK nodes live in the single
 * upstream registry and icc_get()/of_icc_get() from any consumer resolve them.
 */

#include <linux/device.h>
#include <linux/err.h>
#include <linux/export.h>
#include <linux/interconnect-provider.h>
#include <linux/interconnect.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/slab.h>

#include "mtk-interconnect.h"
#include "mtk-interconnect-provider.h"

struct icc_node *of_mtk_icc_xlate_onecell(struct of_phandle_args *spec,
					  void *data)
{
	return of_icc_xlate_onecell(spec, data);
}
EXPORT_SYMBOL_GPL(of_mtk_icc_xlate_onecell);

struct icc_path *of_mtk_icc_get(struct device *dev, const char *name)
{
	struct icc_node *src_node, *dst_node;
	struct icc_node_data *src, *dst;
	struct of_phandle_args src_args, dst_args;
	int idx = 0;
	int ret;

	if (!dev || !dev->of_node)
		return ERR_PTR(-ENODEV);

	/*
	 * When the consumer DT node does not have "interconnects" property
	 * return a NULL path to skip setting constraints.
	 */
	if (!of_find_property(dev->of_node, "interconnects", NULL))
		return NULL;

	/*
	 * We use a combination of phandle and specifier for endpoint. For now
	 * lets support only global ids and extend this in the future if needed
	 * without breaking DT compatibility.
	 */
	if (name) {
		idx = of_property_match_string(dev->of_node,
					       "interconnect-names", name);
		if (idx < 0)
			return ERR_PTR(idx);
	}

	ret = of_parse_phandle_with_args(dev->of_node, "interconnects",
					 "#mtk-interconnect-cells", idx * 2,
					 &src_args);
	if (ret)
		return ERR_PTR(ret);

	of_node_put(src_args.np);

	ret = of_parse_phandle_with_args(dev->of_node, "interconnects",
					 "#mtk-interconnect-cells", idx * 2 + 1,
					 &dst_args);
	if (ret)
		return ERR_PTR(ret);

	of_node_put(dst_args.np);

	src = of_icc_get_from_provider(&src_args);
	if (IS_ERR(src)) {
		if (PTR_ERR(src) != -EPROBE_DEFER)
			dev_err(dev, "error finding src node: %ld\n",
				PTR_ERR(src));
		return ERR_CAST(src);
	}
	src_node = src->node;

	dst = of_icc_get_from_provider(&dst_args);
	if (IS_ERR(dst)) {
		if (PTR_ERR(dst) != -EPROBE_DEFER)
			dev_err(dev, "error finding dst node: %ld\n",
				PTR_ERR(dst));
		return ERR_CAST(dst);
	}
	dst_node = dst->node;

	return icc_get_by_id(dev, src_node->id, dst_node->id);
}
EXPORT_SYMBOL_GPL(of_mtk_icc_get);

struct icc_path *mtk_icc_get(struct device *dev, const int src_id,
			     const int dst_id)
{
	return icc_get_by_id(dev, src_id, dst_id);
}
EXPORT_SYMBOL_GPL(mtk_icc_get);

void mtk_icc_put(struct icc_path *path)
{
	icc_put(path);
}
EXPORT_SYMBOL_GPL(mtk_icc_put);

int mtk_icc_set_bw(struct icc_path *path, u32 avg_bw, u32 peak_bw)
{
	return icc_set_bw(path, avg_bw, peak_bw);
}
EXPORT_SYMBOL_GPL(mtk_icc_set_bw);

/*
 * The 5.10 vendor core recorded the request without applying it; the core
 * applies on set. Callers only need the request to land on the nodes.
 */
int mtk_icc_set_bw_not_update(struct icc_path *path, u32 avg_bw, u32 peak_bw)
{
	return icc_set_bw(path, avg_bw, peak_bw);
}
EXPORT_SYMBOL_GPL(mtk_icc_set_bw_not_update);

void mtk_icc_set_tag(struct icc_path *path, u32 tag)
{
	icc_set_tag(path, tag);
}
EXPORT_SYMBOL_GPL(mtk_icc_set_tag);

struct icc_node *mtk_icc_node_create(int id)
{
	return icc_node_create(id);
}
EXPORT_SYMBOL_GPL(mtk_icc_node_create);

void mtk_icc_node_destroy(int id)
{
	icc_node_destroy(id);
}
EXPORT_SYMBOL_GPL(mtk_icc_node_destroy);

int mtk_icc_link_create(struct icc_node *node, const int dst_id)
{
	return icc_link_create(node, dst_id);
}
EXPORT_SYMBOL_GPL(mtk_icc_link_create);

void mtk_icc_node_add(struct icc_node *node, struct icc_provider *provider)
{
	icc_node_add(node, provider);
}
EXPORT_SYMBOL_GPL(mtk_icc_node_add);

void mtk_icc_node_del(struct icc_node *node)
{
	icc_node_del(node);
}
EXPORT_SYMBOL_GPL(mtk_icc_node_del);

int mtk_icc_provider_add(struct icc_provider *provider)
{
	return icc_provider_register(provider);
}
EXPORT_SYMBOL_GPL(mtk_icc_provider_add);

int mtk_icc_provider_del(struct icc_provider *provider)
{
	icc_provider_deregister(provider);
	return 0;
}
EXPORT_SYMBOL_GPL(mtk_icc_provider_del);

static int __init mtk_icc_init(void)
{
	return 0;
}

static void __exit mtk_icc_exit(void)
{
}

module_init(mtk_icc_init);
module_exit(mtk_icc_exit);

MODULE_DESCRIPTION("MTK Interconnect Driver Core");
MODULE_LICENSE("GPL v2");
