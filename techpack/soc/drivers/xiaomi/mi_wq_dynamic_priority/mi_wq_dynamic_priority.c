// SPDX-License-Identifier: GPL-2.0-only

#include <linux/blk-mq.h>
#include <linux/blkdev.h>
#include <linux/kprobes.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>
#include <trace/hooks/blk.h>
#include <trace/hooks/wqlockup.h>

/* Workqueue flag, unused by the core, that gives a workqueue real-time workers */
#define WQ_MI_SFI		BIT(14)
/* workqueue_attrs nice value that marks the pools of such a workqueue */
#define SFI_NICE_MARK		-1000

#define KVERITYD_WQ_FLAGS	(WQ_MI_SFI | WQ_HIGHPRI | WQ_MEM_RECLAIM | WQ_UNBOUND)
#define LOOP_WQ_FLAGS		(WQ_MI_SFI | WQ_FREEZABLE | WQ_UNBOUND)
#define MIKBLOCKD_WQ_FLAGS	(WQ_MI_SFI | WQ_HIGHPRI | WQ_MEM_RECLAIM | WQ_UNBOUND)

static bool mikblockd_disabled;
static struct workqueue_struct *mi_kblockd_workqueue;
static DEFINE_XARRAY(sfi_wqs);

/* Undelayed block queue runs from real-time tasks go to the real-time workqueue */
static bool sfi_queue(struct work_struct *work, unsigned long delay)
{
	if (delay || mikblockd_disabled || !mi_kblockd_workqueue)
		return false;
	if (!in_task() || !rt_prio(current->prio))
		return false;

	return queue_work(mi_kblockd_workqueue, work);
}

static void sfi_delay_run_hw_queue(void *data, int cpu, struct blk_mq_hw_ctx *hctx,
				   unsigned long delay, bool *skip)
{
	*skip = sfi_queue(&hctx->run_work.work, delay);
}

static void sfi_kick_requeue_list(void *data, struct request_queue *q, unsigned long delay,
				  bool *skip)
{
	*skip = sfi_queue(&q->requeue_work.work, delay);
}

static void sfi_alloc_workqueue(void *data, struct workqueue_struct *wq, unsigned int *flags,
				int *max_active)
{
	if (*flags & WQ_MI_SFI)
		xa_store(&sfi_wqs, (unsigned long)wq, xa_mk_value(1), GFP_KERNEL);
	else
		xa_erase(&sfi_wqs, (unsigned long)wq);
}

static void sfi_alloc_and_link_pwqs(void *data, struct workqueue_struct *wq, int *ret, bool *skip)
{
	struct workqueue_attrs *attrs;

	*skip = false;
	if (!wq || !xa_erase(&sfi_wqs, (unsigned long)wq))
		return;

	attrs = alloc_workqueue_attrs();
	if (!attrs) {
		pr_err("sfi_v3: alloc_workqueue_attrs failed.\n");
		return;
	}

	attrs->nice = SFI_NICE_MARK;
	*ret = apply_workqueue_attrs_locked(wq, attrs);
	*skip = true;
	free_workqueue_attrs(attrs);
}

static void sfi_create_worker(void *data, struct task_struct *p, struct workqueue_attrs *attrs)
{
	if (attrs->nice != SFI_NICE_MARK)
		return;

	sched_set_fifo_low(p);
	set_user_nice(p, MIN_NICE);
}

/* alloc_workqueue(fmt, flags, max_active): kverityd and loop workqueues get real-time workers */
static int handler_alloc_workqueue_pre(struct kprobe *p, struct pt_regs *regs)
{
	const char *name = (const char *)regs->regs[0];
	unsigned long flags;

	if (!name)
		return 0;

	if (!strncmp(name, "kverityd", 8))
		flags = KVERITYD_WQ_FLAGS;
	else if (!strncmp(name, "loop", 4))
		flags = LOOP_WQ_FLAGS;
	else
		return 0;

	if ((unsigned int)regs->regs[1] != flags)
		regs->regs[1] = flags;

	return 0;
}

static struct kprobe mi_alloc_workqueue_kp = {
	.symbol_name = "alloc_workqueue",
	.pre_handler = handler_alloc_workqueue_pre,
};

static int mikblockd_enable_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", !mikblockd_disabled);
	return 0;
}

static int mikblockd_enable_open(struct inode *inode, struct file *file)
{
	return single_open(file, mikblockd_enable_show, NULL);
}

static ssize_t mikblockd_enable_write(struct file *file, const char __user *ubuf, size_t count,
				      loff_t *ppos)
{
	char buf[64] = {};
	unsigned long long val = 0;
	int ret;

	if (count >= sizeof(buf))
		return -EINVAL;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;

	ret = kstrtoull(buf, 10, &val);
	if (ret)
		return ret;

	mikblockd_disabled = val != 1;
	pr_info("mikblockd_enabled is %s.\n", mikblockd_disabled ? "false" : " true");

	return count;
}

static const struct proc_ops mikblockd_enable_fops = {
	.proc_open = mikblockd_enable_open,
	.proc_read = seq_read,
	.proc_write = mikblockd_enable_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static void unregister_blk_hooks(void)
{
	unregister_trace_android_vh_blk_mq_delay_run_hw_queue(sfi_delay_run_hw_queue, NULL);
	unregister_trace_android_vh_blk_mq_kick_requeue_list(sfi_kick_requeue_list, NULL);
}

/*
 * The restricted hooks cannot be unregistered, so there is no module exit.
 * Failures leave the module loaded with the block hooks off.
 */
static int __init mi_wq_dynprio_init(void)
{
	int ret;

	ret = register_trace_android_vh_blk_mq_delay_run_hw_queue(sfi_delay_run_hw_queue, NULL);
	if (ret) {
		pr_err("register_trace_android_vh_blk_mq_delay_run_hw_queue failed! ret=%d\n", ret);
		goto err;
	}

	ret = register_trace_android_vh_blk_mq_kick_requeue_list(sfi_kick_requeue_list, NULL);
	if (ret) {
		pr_err("register_trace_android_vh_blk_mq_kick_requeue_list failed! ret=%d\n", ret);
		unregister_trace_android_vh_blk_mq_delay_run_hw_queue(sfi_delay_run_hw_queue, NULL);
		goto err;
	}

	ret = register_trace_android_rvh_create_worker(sfi_create_worker, NULL);
	if (ret) {
		pr_err("register_trace_android_rvh_create_worker failed! ret=%d\n", ret);
		goto err_blk;
	}

	ret = register_trace_android_rvh_alloc_workqueue(sfi_alloc_workqueue, NULL);
	if (ret) {
		pr_err("register_trace_android_rvh_alloc_workqueue failed! ret=%d\n", ret);
		goto err_blk;
	}

	ret = register_trace_android_rvh_alloc_and_link_pwqs(sfi_alloc_and_link_pwqs, NULL);
	if (ret) {
		pr_err("register_trace_android_rvh_alloc_and_link_pwqs failed! ret=%d\n", ret);
		goto err_blk;
	}

	if (!proc_create("mikblockd_enable", 0664, NULL, &mikblockd_enable_fops)) {
		pr_err("fail to create file node\n");
		goto err_off;
	}

	mi_kblockd_workqueue = alloc_workqueue("mikblockd", MIKBLOCKD_WQ_FLAGS, 0);
	if (!mi_kblockd_workqueue) {
		pr_err("alloc  mi_kblockd_workqueue fail!\n");
		goto err_proc;
	}

	ret = register_kprobe(&mi_alloc_workqueue_kp);
	if (ret < 0) {
		pr_err("register_kprobe alloc_workqueue failed, returned %d\n", ret);
		goto err_wq;
	}

	return 0;

err_wq:
	destroy_workqueue(mi_kblockd_workqueue);
	mi_kblockd_workqueue = NULL;
err_proc:
	remove_proc_entry("mikblockd_enable", NULL);
err_off:
	mikblockd_disabled = true;
	unregister_blk_hooks();
	return 0;
err_blk:
	unregister_blk_hooks();
err:
	mikblockd_disabled = true;
	pr_err("register_mi_wq_dynprio_vendor_hooks failed.\n");
	return 0;
}

module_init(mi_wq_dynprio_init);

MODULE_DESCRIPTION("Real-time workers for block and dm-verity workqueues");
MODULE_LICENSE("GPL");
