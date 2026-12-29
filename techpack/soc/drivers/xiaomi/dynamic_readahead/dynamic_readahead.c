// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "dynamic_readahead: " fmt

#include <linux/bitmap.h>
#include <linux/cgroup.h>
#include <linux/cred.h>
#include <linux/fs.h>
#include <linux/kernfs.h>
#include <linux/kstrtox.h>
#include <linux/magic.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/pagemap.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/uidgid.h>
#include <linux/vmstat.h>
#include <trace/hooks/mm.h>

#define FA_UID_BASE	10000
#define FA_NR_APPIDS	512

static bool enable = true;
module_param(enable, bool, 0600);
MODULE_PARM_DESC(enable, "dynamic_readahead.enable=1 to indicate supporting dynamic readahead or not ");

static bool ra_close_large_folio_enable = true;
module_param(ra_close_large_folio_enable, bool, 0600);
MODULE_PARM_DESC(ra_close_large_folio_enable,
		 "ra_close_large_folio_enable = 1 to indicate supporting ra_close_large_folio");

static unsigned long high_wm;
static bool dynamic_fault_around_inited;
static DECLARE_BITMAP(fault_around_bitmap, FA_NR_APPIDS);

/* Background tasks that are not real time, while free memory is below the high watermarks */
static bool ra_should_shrink(void)
{
	bool background;

	rcu_read_lock();
	background = !strncmp(task_css(current, cpuset_cgrp_id)->cgroup->kn->name, "background",
			      sizeof("background"));
	rcu_read_unlock();

	return background && current->prio >= MAX_RT_PRIO &&
	       global_zone_page_state(NR_FREE_PAGES) < high_wm;
}

static void adjust_readahead(void *data, struct readahead_control *ractl,
			     unsigned long *max_page)
{
	if (!enable || !ra_should_shrink())
		return;

	*max_page = min_t(long, *max_page, ractl->ra->ra_pages / 2);
}

static void adjust_readaround(void *data, unsigned int ra_pages, pgoff_t pgoff, pgoff_t *start,
			      unsigned int *size, unsigned int *async_size)
{
	if (!enable || !ra_should_shrink())
		return;

	*start = max_t(long, 0, pgoff - ra_pages / 4);
	*size = ra_pages / 2;
	*async_size = ra_pages / 8;
}

static void ra_close_lf_page_cache_ra_order_bypass(void *data, struct readahead_control *ractl,
						   struct file_ra_state *ra, int new_order,
						   gfp_t *gfp, bool *bypass)
{
	DEFINE_RA_MMAP_MISS(ra);
	struct inode *host;
	unsigned long magic;

	if (!ractl || !ra_close_large_folio_enable || !ractl->mapping)
		return;

	host = ractl->mapping->host;
	if (!host || !host->i_sb)
		return;

	magic = host->i_sb->s_magic;
	if (magic != EXT4_SUPER_MAGIC && magic != F2FS_SUPER_MAGIC && magic != EROFS_SUPER_MAGIC_V1)
		return;

	ra_mmap_miss->order = 0;
	*bypass = true;
}

/* No fault-around for system uids and for apps listed in fault_around */
static void should_fault_around(void *data, struct vm_fault *vmf, bool *should_around)
{
	unsigned int uid = from_kuid(&init_user_ns, current_uid());
	unsigned int appid;

	if (uid < FA_UID_BASE) {
		*should_around = false;
		return;
	}

	appid = uid % FA_UID_BASE;
	*should_around = appid >= FA_NR_APPIDS || !test_bit(appid, fault_around_bitmap);
}

static int fault_around_set(const char *val, const struct kernel_param *kp)
{
	unsigned int uid, appid;
	int ret;

	ret = kstrtouint(val, 10, &uid);
	if (ret)
		return ret;

	if (!uid) {
		for (appid = 0; appid < FA_NR_APPIDS; appid++)
			clear_bit(appid, fault_around_bitmap);
		return 0;
	}

	if (uid < FA_UID_BASE)
		return -EINVAL;

	appid = uid % FA_UID_BASE;
	if (appid >= FA_NR_APPIDS)
		return -ENOSPC;

	set_bit(appid, fault_around_bitmap);
	return 0;
}

static int fault_around_get(char *buffer, const struct kernel_param *kp)
{
	unsigned int appid;
	int len = 0;

	for (appid = 0; appid < FA_NR_APPIDS; appid++)
		if (test_bit(appid, fault_around_bitmap))
			len += scnprintf(buffer + len, PAGE_SIZE - len, "%u\n",
					 appid + FA_UID_BASE);

	return len;
}

static const struct kernel_param_ops param_ops_fault_around = {
	.set = fault_around_set,
	.get = fault_around_get,
};
module_param_cb(fault_around, &param_ops_fault_around, NULL, 0660);
MODULE_PARM_DESC(fault_around,
		 "write uid to disable fault_around for that app, write 0 to clear all, tracked appid range: [0,512)");

static int __init dynamic_readahead_init(void)
{
	struct pglist_data *pgdat = NODE_DATA(0);
	struct zone *zone;
	int ret;

	ret = register_trace_android_vh_ra_tuning_max_page(adjust_readahead, NULL);
	if (ret) {
		pr_err("register_trace_android_vh_ra_tuning_max_page failed! ret=%d\n", ret);
		return ret;
	}

	ret = register_trace_android_vh_tune_mmap_readaround(adjust_readaround, NULL);
	if (ret) {
		pr_err("register_trace_android_vh_tune_mmap_readaround failed! ret=%d\n", ret);
		goto err_readahead;
	}

	ret = register_trace_android_vh_page_cache_ra_order_bypass(
		ra_close_lf_page_cache_ra_order_bypass, NULL);
	if (ret) {
		pr_err("register hook trace_android_vh_page_cache_ra_order_bypass failed! ret=%d\n",
		       ret);
		goto err_readaround;
	}

	ret = register_trace_android_vh_should_fault_around(should_fault_around, NULL);
	if (ret)
		pr_err("register_trace_android_vh_should_fault_around failed: %d\n", ret);
	else
		dynamic_fault_around_inited = true;

	for (zone = pgdat->node_zones; zone < pgdat->node_zones + MAX_NR_ZONES; zone++)
		high_wm += high_wmark_pages(zone);
	pr_info("%s high_wm: %lu\n", __func__, high_wm);

	return 0;

err_readaround:
	unregister_trace_android_vh_tune_mmap_readaround(adjust_readaround, NULL);
err_readahead:
	unregister_trace_android_vh_ra_tuning_max_page(adjust_readahead, NULL);
	return ret;
}

static void __exit dynamic_readahead_exit(void)
{
	if (dynamic_fault_around_inited)
		unregister_trace_android_vh_should_fault_around(should_fault_around, NULL);
	unregister_trace_android_vh_ra_tuning_max_page(adjust_readahead, NULL);
	unregister_trace_android_vh_tune_mmap_readaround(adjust_readaround, NULL);
	unregister_trace_android_vh_page_cache_ra_order_bypass(
		ra_close_lf_page_cache_ra_order_bypass, NULL);
}

module_init(dynamic_readahead_init);
module_exit(dynamic_readahead_exit);

MODULE_DESCRIPTION("Readahead and fault-around limits for background tasks under memory pressure");
MODULE_LICENSE("GPL v2");
