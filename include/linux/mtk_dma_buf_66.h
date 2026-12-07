/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _LINUX_MTK_DMA_BUF_66_H
#define _LINUX_MTK_DMA_BUF_66_H
/*
 * 6.6 dma_buf_vmap()/dma_buf_vunmap() take a struct iosys_map.
 * These wrappers keep the 5.10 single-pointer calling convention.
 */
#include <linux/dma-buf.h>
#include <linux/iosys-map.h>

static inline void *mtk_dma_buf_vmap(struct dma_buf *dbuf)
{
	struct iosys_map map;

	if (dma_buf_vmap(dbuf, &map))
		return NULL;

	return map.vaddr;
}

static inline void mtk_dma_buf_vunmap(struct dma_buf *dbuf, void *vaddr)
{
	struct iosys_map map;

	iosys_map_set_vaddr(&map, vaddr);
	dma_buf_vunmap(dbuf, &map);
}
#endif /* _LINUX_MTK_DMA_BUF_66_H */
