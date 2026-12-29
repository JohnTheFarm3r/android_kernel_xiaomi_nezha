// SPDX-License-Identifier: GPL-2.0-only
#include <linux/gfp.h>
#include <linux/gunyah/gh_rm_drv.h>
#include <linux/mm.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include "mitee.h"

#define MITEE_MAX_ORDER	9

/* Allocates page aligned memory in as few physical ranges as possible */
struct sg_table *mitee_sgt_alloc(size_t size)
{
	unsigned int order = MITEE_MAX_ORDER;
	struct page *page, *tmp;
	struct scatterlist *sg;
	struct sg_table *sgt;
	unsigned int nents = 0;
	LIST_HEAD(pages);
	gfp_t gfp;

	size = PAGE_ALIGN(size);
	if (!size)
		return NULL;

	while (size) {
		if (size < PAGE_SIZE << order) {
			order--;
			continue;
		}

		gfp = GFP_KERNEL | __GFP_COMP;
		if (order)
			gfp |= __GFP_NOWARN | __GFP_NORETRY;
		page = alloc_pages(gfp, order);
		if (!page) {
			if (!order)
				goto err_pages;
			order--;
			continue;
		}

		list_add_tail(&page->lru, &pages);
		size -= PAGE_SIZE << order;
		nents++;
	}

	sgt = kzalloc(sizeof(*sgt), GFP_KERNEL);
	if (!sgt)
		goto err_pages;
	if (sg_alloc_table(sgt, nents, GFP_KERNEL))
		goto err_sgt;

	sg = sgt->sgl;
	list_for_each_entry_safe(page, tmp, &pages, lru) {
		list_del(&page->lru);
		sg_set_page(sg, page, page_size(page), 0);
		sg = sg_next(sg);
	}

	return sgt;

err_sgt:
	kfree(sgt);
err_pages:
	list_for_each_entry_safe(page, tmp, &pages, lru) {
		list_del(&page->lru);
		__free_pages(page, compound_order(page));
	}
	return NULL;
}

void mitee_sgt_free(struct sg_table *sgt)
{
	struct scatterlist *sg;
	int i;

	for_each_sgtable_sg(sgt, sg, i)
		__free_pages(sg_page(sg), compound_order(sg_page(sg)));

	sg_free_table(sgt);
	kfree(sgt);
}

struct gh_sgl_desc *mitee_sgt_to_sgl_desc(struct sg_table *sgt)
{
	struct gh_sgl_desc *desc;
	struct scatterlist *sg;
	int i;

	desc = kzalloc(struct_size(desc, sgl_entries, sgt->orig_nents),
		       GFP_KERNEL);
	if (!desc)
		return NULL;

	desc->n_sgl_entries = sgt->orig_nents;
	for_each_sgtable_sg(sgt, sg, i) {
		desc->sgl_entries[i].ipa_base = sg_phys(sg);
		desc->sgl_entries[i].size = sg->length;
	}

	return desc;
}
