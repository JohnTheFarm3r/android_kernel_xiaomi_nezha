// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "proc_exit: " fmt

#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <linux/string.h>
#include <trace/hooks/sched.h>

static unsigned int debug;
module_param(debug, uint, 0644);

/*
 * A task that releases its mm while its process exits runs at no worse than
 * nice 0, so the memory is freed quickly. Camera processes get nice -20.
 */
static void extend_mmput_handler(void *data, struct mm_struct *mm)
{
	struct task_struct *leader = current->group_leader;
	int old_nice;

	if (!(leader->flags & PF_EXITING))
		return;

	old_nice = task_nice(current);
	if (old_nice < 1)
		return;

	set_user_nice(current, strncmp(leader->comm, "android.camera", 15) ? 0 : MIN_NICE);
	if (debug)
		pr_info("set %d's from %d to %d\n", current->pid, old_nice, task_nice(current));
}

static int __init proc_exit_init(void)
{
	int ret;

	ret = register_trace_android_vh_mmput(extend_mmput_handler, NULL);
	if (ret)
		pr_err("register android_vh_mmput failed: %d\n", ret);
	return ret;
}

static void __exit proc_exit_exit(void)
{
	unregister_trace_android_vh_mmput(extend_mmput_handler, NULL);
}

module_init(proc_exit_init);
module_exit(proc_exit_exit);

MODULE_DESCRIPTION("Priority raise for exiting tasks that release memory");
MODULE_LICENSE("GPL");
