// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "unfair_mem: " fmt

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>

#define SCENE_NR_PIDS	6
#define WRITE_BUF_LEN	128

enum {
	BOOST_NONE,
	BOOST_HIGH,
	BOOST_LOW,
};

static int boost_flag;
/* Slot 0 holds the surfaceflinger pid, slots 1 to 5 the scene threads. A zero ends the list. */
static int pid_array[SCENE_NR_PIDS];
static int msf_pid;
static struct proc_dir_entry *mimem_rootdir;

static bool is_boost_task(void)
{
	int i;

	if (boost_flag != BOOST_HIGH && boost_flag != BOOST_LOW)
		return false;

	for (i = 0; i < SCENE_NR_PIDS && pid_array[i]; i++)
		if (pid_array[i] == current->pid)
			return true;

	return false;
}

/* Boosted tasks see a lower watermark, all other allocations a higher one */
static void mi_get_page_wmark_boost(void *data, unsigned int alloc_flags,
				    unsigned long *page_wmark)
{
	if (is_boost_task())
		*page_wmark -= *page_wmark >> (boost_flag == BOOST_HIGH ? 2 : 3);
	else
		*page_wmark += *page_wmark >> 3;
}

static void try_shrink_skip(void *data, gfp_t gfp_mask, int nid, struct mem_cgroup *memcg,
			    int priority, bool *bypass)
{
	if (is_boost_task())
		*bypass = true;
}

static int mimem_scene_show(struct seq_file *m, void *v)
{
	int i;

	seq_printf(m, "BOOST_SCENE: %d\n", boost_flag);
	seq_printf(m, "%lu PID Array:\n", ARRAY_SIZE(pid_array));
	for (i = 0; i < SCENE_NR_PIDS && pid_array[i]; i++)
		seq_printf(m, "%d ", pid_array[i]);
	seq_puts(m, "\n");

	return 0;
}

static int mimem_scene_open(struct inode *inode, struct file *file)
{
	return single_open(file, mimem_scene_show, NULL);
}

/* "<mode> [tid...]": modes 1 and 2 replace the thread list */
static ssize_t mimem_scene_write(struct file *file, const char __user *ubuf, size_t count,
				 loff_t *ppos)
{
	char buf[WRITE_BUF_LEN] = {};
	int mode = 0;

	if (count >= WRITE_BUF_LEN - 1)
		return -ENOSPC;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (sscanf(buf, "%d", &mode) != 1)
		return -EINVAL;

	boost_flag = mode;
	if (msf_pid)
		pid_array[0] = msf_pid;
	if (mode != BOOST_HIGH && mode != BOOST_LOW)
		return count;

	memset(pid_array, 0, sizeof(pid_array));
	if (sscanf(buf, "%d %d %d %d %d %d", &boost_flag, &pid_array[1], &pid_array[2],
		   &pid_array[3], &pid_array[4], &pid_array[5]) < 2) {
		boost_flag = BOOST_NONE;
		pr_err("set /proc/mi_mem_engine/scene_tid  failed\n");
		return -ENOSPC;
	}

	return count;
}

static int mimem_sf_pid_show(struct seq_file *m, void *v)
{
	seq_puts(m, "surfaceflinger PID :\n");
	seq_printf(m, "%d ", msf_pid);
	seq_puts(m, "\n");

	return 0;
}

static int mimem_sf_pid_open(struct inode *inode, struct file *file)
{
	return single_open(file, mimem_sf_pid_show, NULL);
}

static ssize_t mimem_sf_pid_write(struct file *file, const char __user *ubuf, size_t count,
				  loff_t *ppos)
{
	char buf[WRITE_BUF_LEN] = {};
	int pid = 0;

	if (count >= WRITE_BUF_LEN - 1)
		return -ENOSPC;
	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';

	if (sscanf(buf, "%d ", &pid) != 1)
		return -EINVAL;

	msf_pid = pid;
	return count;
}

static const struct proc_ops scene_tid_proc_fops = {
	.proc_open = mimem_scene_open,
	.proc_read = seq_read,
	.proc_write = mimem_scene_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static const struct proc_ops sf_pid_proc_fops = {
	.proc_open = mimem_sf_pid_open,
	.proc_read = seq_read,
	.proc_write = mimem_sf_pid_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init unfair_mem_init(void)
{
	int ret;

	ret = register_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
	if (ret)
		return ret;

	ret = register_trace_android_vh_shrink_slab_bypass(try_shrink_skip, NULL);
	if (ret) {
		unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
		return ret;
	}

	boost_flag = BOOST_NONE;
	mimem_rootdir = proc_mkdir("mi_mem_engine", NULL);
	if (!mimem_rootdir) {
		pr_err("create /proc/mi_mem_engine failed\n");
		return 0;
	}

	if (!proc_create("scene_tid", 0664, mimem_rootdir, &scene_tid_proc_fops))
		pr_err("create /proc/mi_mem_engine/scene_tid failed\n");
	if (!proc_create("sf_pid", 0664, mimem_rootdir, &sf_pid_proc_fops))
		pr_err("create /proc/mi_mem_engine/sf_pid failed\n");

	return 0;
}

static void __exit unfair_mem_exit(void)
{
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_boost, NULL);
	unregister_trace_android_vh_shrink_slab_bypass(try_shrink_skip, NULL);
	proc_remove(mimem_rootdir);
}

module_init(unfair_mem_init);
module_exit(unfair_mem_exit);

MODULE_DESCRIPTION("A moudle to adjust min watermark for important task.");
MODULE_LICENSE("GPL");
