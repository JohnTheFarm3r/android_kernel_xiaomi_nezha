// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/minmax.h>
#include <linux/mmzone.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/spinlock.h>
#include <linux/swap.h>
#include <linux/sysfs.h>

/*
 * Zone watermarks with an extra gap between min and low, as in the Android
 * extra_free_kbytes sysctl. The low watermark rises by each zone's share of
 * extra_free_kbytes, so kswapd starts earlier. The kernel's own
 * min_free_kbytes and watermark_scale_factor sysctls are not changed: this
 * module keeps its own copies.
 */
static int wm_min_free_kbytes = 1024;
static int wm_scale_factor = 10;
static int wm_extra_free_kbytes;
static unsigned long wm_extra_pages;
static unsigned long wm_total_pages;
static struct kobject *wm_kobj;
static DEFINE_SPINLOCK(wm_lock);

/* Pages above the high watermark in the zones a movable user allocation can use. */
static unsigned long wm_free_pagecache_pages(void)
{
	struct zoneref *z = NODE_DATA(0)->node_zonelists[ZONELIST_FALLBACK]._zonerefs;
	unsigned long sum = 0;

	for (; z->zone; z++) {
		unsigned long managed, high;

		if (z->zone_idx > ZONE_MOVABLE)
			continue;
		managed = zone_managed_pages(z->zone);
		high = high_wmark_pages(z->zone);
		if (managed > high)
			sum += managed - high;
	}

	return sum;
}

static void wm_setup_zone_wmarks(void)
{
	struct zone *zones = NODE_DATA(0)->node_zones;
	unsigned long pages_min = wm_min_free_kbytes >> (PAGE_SHIFT - 10);
	unsigned long lowmem_pages = 0;
	struct zone *zone;

	for (zone = zones; zone < zones + MAX_NR_ZONES; zone++)
		lowmem_pages += zone_managed_pages(zone);

	if (!lowmem_pages || !wm_total_pages)
		return;

	for (zone = zones; zone < zones + MAX_NR_ZONES; zone++) {
		unsigned long managed = zone_managed_pages(zone);
		unsigned long min, low, tmp, flags;

		spin_lock_irqsave(&zone->lock, flags);
		tmp = (u64)pages_min * managed / lowmem_pages;
		if (zone_idx(zone) == ZONE_MOVABLE)
			min = clamp(managed / 1024, (unsigned long)SWAP_CLUSTER_MAX, 128UL);
		else
			min = tmp;
		low = (u64)managed * wm_extra_pages / wm_total_pages;
		tmp = max(tmp >> 2, mult_frac(managed, wm_scale_factor, 10000));

		zone->watermark_boost = 0;
		zone->_watermark[WMARK_MIN] = min;
		zone->_watermark[WMARK_LOW] = min + low + tmp;
		zone->_watermark[WMARK_HIGH] = min + low + tmp * 2;
		zone->_watermark[WMARK_PROMO] = min + low + tmp * 3;
		spin_unlock_irqrestore(&zone->lock, flags);
	}
}

static ssize_t extra_free_kbytes_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf,
			  "min_free_kbytes: %d  watermark_scale_factor: %d extra_free_kbytes: %d\n",
			  wm_min_free_kbytes, wm_scale_factor, wm_extra_free_kbytes);
}

/* Input: "<min_free_kbytes> <watermark_scale_factor> <extra_free_kbytes>" or one value */
static ssize_t extra_free_kbytes_store(struct kobject *kobj, struct kobj_attribute *attr,
				       const char *buf, size_t count)
{
	int min_free = -1, scale = -1, extra = -1;

	if (sscanf(buf, "%d %d %d", &min_free, &scale, &extra) != 3) {
		min_free = -1;
		scale = -1;
		if (kstrtoint(buf, 10, &extra))
			return -EINVAL;
	}

	spin_lock(&wm_lock);
	if (extra != -1) {
		wm_extra_free_kbytes = extra;
		wm_extra_pages = extra >> (PAGE_SHIFT - 10);
	}
	if (min_free != -1)
		wm_min_free_kbytes = min_free;
	if (scale != -1)
		wm_scale_factor = scale;
	wm_setup_zone_wmarks();
	spin_unlock(&wm_lock);

	pr_info("extra_free_kbytes set by pid=%d, comm=%s\n", current->pid, current->comm);

	return count;
}

static struct kobj_attribute extra_free_kbytes_attr = __ATTR_RW_MODE(extra_free_kbytes, 0660);

static const struct attribute *wm_attrs[] = {
	&extra_free_kbytes_attr.attr,
	NULL,
};

static int __init mi_wmark_init(void)
{
	int ret;

	wm_kobj = kobject_create_and_add("mi_wmark", kernel_kobj);
	if (!wm_kobj)
		return -ENOMEM;

	ret = sysfs_create_files(wm_kobj, wm_attrs);
	if (ret) {
		kobject_put(wm_kobj);
		return ret;
	}

	wm_total_pages = wm_free_pagecache_pages();

	return 0;
}

static void __exit mi_wmark_exit(void)
{
	kobject_put(wm_kobj);
}

module_init(mi_wmark_init);
module_exit(mi_wmark_exit);

MODULE_AUTHOR("zhouwenhao");
MODULE_DESCRIPTION("Extra free memory for kswapd watermarks");
MODULE_LICENSE("GPL");
