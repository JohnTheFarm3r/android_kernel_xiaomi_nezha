// SPDX-License-Identifier: GPL-2.0-only
/*
 * Shared unbound workqueue for the mca charging modules.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_workqueue"

static struct workqueue_struct *mca_wq;

int mca_queue_delayed_work(struct delayed_work *dwork, unsigned long delay)
{
	return queue_delayed_work(mca_wq, dwork, delay);
}
EXPORT_SYMBOL(mca_queue_delayed_work);

int mca_mod_delayed_work(struct delayed_work *dwork, unsigned long delay)
{
	return mod_delayed_work(mca_wq, dwork, delay);
}
EXPORT_SYMBOL(mca_mod_delayed_work);

int mca_queue_work(struct work_struct *work)
{
	return queue_work(mca_wq, work);
}
EXPORT_SYMBOL(mca_queue_work);

int mca_cancel_work(struct work_struct *work)
{
	return cancel_work(work);
}
EXPORT_SYMBOL(mca_cancel_work);

int mca_cancel_delayed_work(struct delayed_work *dwork)
{
	return cancel_delayed_work(dwork);
}
EXPORT_SYMBOL(mca_cancel_delayed_work);

static int __init mca_workqueue_init(void)
{
	mca_wq = alloc_workqueue("mca_wq", WQ_UNBOUND, 0);
	if (!mca_wq) {
		mca_log_err("alloc_workqueue failed\n");
		return -ENOMEM;
	}

	mca_log_info("mca workqueue init done\n");

	return 0;
}

static void __exit mca_workqueue_exit(void)
{
	destroy_workqueue(mca_wq);
}

module_init(mca_workqueue_init);
module_exit(mca_workqueue_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("mca workqueue driver");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
