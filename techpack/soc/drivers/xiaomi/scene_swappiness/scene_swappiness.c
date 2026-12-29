// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "scene_swappiness: " fmt

#include <linux/fs.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/proc_fs.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/string.h>
#include <linux/swap.h>
#include <linux/uaccess.h>
#include <linux/vmstat.h>
#include <trace/hooks/vmscan.h>

#define PARA_BUF_LEN		128
#define SWAPPINESS_MAX		200
/* free_swap_threshold is written in units of 10 MiB */
#define SWAP_THRESHOLD_UNIT	2560
#define LOW_INACTIVE_FILE	51200

static int h_anon_swappiness = 160;
module_param_named(kswapd_vm_swappiness, h_anon_swappiness, int, 0644);
static int s_anon_swappiness = 60;
module_param_named(vm_swappiness, s_anon_swappiness, int, 0644);
static int free_swap_threshold = 10 * SWAP_THRESHOLD_UNIT;

static struct proc_dir_entry *swappiness_dir;
static struct proc_dir_entry *swappiness_entry;

/*
 * kswapd reclaims anon pages eagerly. Direct reclaim from a foreground task
 * other than the launcher keeps anon pages while enough inactive file pages
 * are left. Without free swap space no anon pages are reclaimed.
 */
static void to_set_swappiness(void *data, int *swappiness)
{
	struct task_struct *leader;

	if (get_nr_swap_pages() < free_swap_threshold) {
		*swappiness = 0;
		return;
	}

	if (current_is_kswapd()) {
		*swappiness = h_anon_swappiness;
		return;
	}

	leader = current->group_leader;
	if (!strcmp(current->comm, "swapon01") ||
	    (leader->signal->oom_score_adj && strcmp(leader->comm, "com.miui.home")) ||
	    global_node_page_state(NR_INACTIVE_FILE) <= LOW_INACTIVE_FILE)
		*swappiness = s_anon_swappiness;
	else
		*swappiness = 0;
}

static ssize_t swappiness_read(struct file *file, char __user *ubuf, size_t count, loff_t *ppos)
{
	char buf[PARA_BUF_LEN];
	int len;

	len = scnprintf(buf, sizeof(buf), "Tend to recycle file pages,s_anon_swappiness: %d\n",
			s_anon_swappiness);
	len += scnprintf(buf + len, sizeof(buf) - len, "h_anon_swappiness: %d\n",
			 h_anon_swappiness);
	len += scnprintf(buf + len, sizeof(buf) - len, "free_swap_threshold: %d\n",
			 free_swap_threshold);

	return simple_read_from_buffer(ubuf, count, ppos, buf, len);
}

static bool check_val(const char *buf, const char *key, unsigned long long *val)
{
	const char *p = strstr(buf, key);

	if (!p || kstrtoull(p + strlen(key), 0, val))
		return false;

	if (*val > SWAPPINESS_MAX) {
		pr_err("%llu is invalid\n", *val);
		return false;
	}

	return true;
}

/* One of "h_anon_swappiness=", "s_anon_swappiness=" or "free_swap_threshold=" and a value */
static ssize_t swappiness_write(struct file *file, const char __user *ubuf, size_t count,
				loff_t *ppos)
{
	char buf[PARA_BUF_LEN] = {};
	unsigned long long val = 0;
	char *para;

	if (count >= sizeof(buf)) {
		pr_err("len %zu is too long\n", count);
		return -EINVAL;
	}

	if (copy_from_user(buf, ubuf, count))
		return -EFAULT;
	buf[count] = '\0';
	para = strim(buf);

	if (check_val(para, "h_anon_swappiness=", &val))
		h_anon_swappiness = val;
	else if (check_val(para, "s_anon_swappiness=", &val))
		s_anon_swappiness = val;
	else if (check_val(para, "free_swap_threshold=", &val))
		free_swap_threshold = val * SWAP_THRESHOLD_UNIT;
	else
		return -EINVAL;

	return count;
}

static const struct proc_ops proc_swappiness_ops = {
	.proc_read = swappiness_read,
	.proc_write = swappiness_write,
	.proc_lseek = default_llseek,
};

static int __init scene_swappiness_init(void)
{
	int ret;

	/* The directory can be left over from an earlier load */
	swappiness_dir = proc_mkdir("mi_mem_swappiness", NULL);
	if (swappiness_dir)
		swappiness_entry = proc_create("swappiness_para", 0666, swappiness_dir,
					       &proc_swappiness_ops);
	else
		swappiness_entry = proc_create("mi_mem_swappiness/swappiness_para", 0666, NULL,
					       &proc_swappiness_ops);
	if (!swappiness_entry) {
		pr_err("Register swappiness interface failed TVT.\n");
		ret = -ENOMEM;
		goto err_dir;
	}

	ret = register_trace_android_vh_tune_swappiness(to_set_swappiness, NULL);
	if (ret) {
		pr_err("register_trace_android_vh_set_swappiness failed! ret=%d\n", ret);
		goto err_dir;
	}

	return 0;

err_dir:
	proc_remove(swappiness_entry);
	proc_remove(swappiness_dir);
	return ret;
}

static void __exit scene_swappiness_exit(void)
{
	unregister_trace_android_vh_tune_swappiness(to_set_swappiness, NULL);
	proc_remove(swappiness_entry);
	proc_remove(swappiness_dir);
}

module_init(scene_swappiness_init);
module_exit(scene_swappiness_exit);

MODULE_DESCRIPTION("Reclaim swappiness by task and memory state");
MODULE_LICENSE("GPL v2");
