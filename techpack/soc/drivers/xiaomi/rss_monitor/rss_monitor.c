// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "rss_monitor: " fmt

#include <linux/atomic.h>
#include <linux/cred.h>
#include <linux/hash.h>
#include <linux/jiffies.h>
#include <linux/jump_label.h>
#include <linux/kstrtox.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/rculist.h>
#include <linux/sched.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/tracepoint.h>
#include <linux/workqueue.h>
#include <net/genetlink.h>

#define RSS_HASH_BITS		10
#define RSS_RATE_WINDOW		HZ
#define RSS_EVENT_TYPE		50004

enum {
	RSS_ATTR_UNSPEC,
	RSS_ATTR_TYPE,
	RSS_ATTR_TGID,
	RSS_ATTR_PPID,
	RSS_ATTR_UID,
	RSS_ATTR_COMM,
	RSS_ATTR_RSS_NEW,
	RSS_ATTR_RSS_OLD,
	__RSS_ATTR_MAX,
};
#define RSS_ATTR_MAX		(__RSS_ATTR_MAX - 1)

/* One entry per tracked process, keyed by tgid */
struct rss_track_entry {
	struct hlist_node node;
	pid_t tgid;
	int rss[NR_MM_COUNTERS];
	unsigned long last_report;
	struct rcu_head rcu;
};

struct rss_nl_work {
	struct work_struct work;
	pid_t tgid;
	pid_t ppid;
	u32 uid;
	char comm[TASK_COMM_LEN];
	int rss_new[NR_MM_COUNTERS];
	int rss_old[NR_MM_COUNTERS];
};

struct rss_interest {
	const char *name;
	void *probe;
	struct tracepoint *tp;
};

static unsigned long rss_threshold_kb = 3072;
static unsigned long rss_threshold_pages;
static unsigned long time_threshold_ms = 2500;
static unsigned long time_threshold_jiffies;
static unsigned long event_threshold = 10;
static unsigned long max_pending_works = 256;
static int rss_enabled;
static int rss_debug;

static DEFINE_STATIC_KEY_FALSE(rss_debug_key);
static DEFINE_MUTEX(rss_enable_mutex);
static DEFINE_SPINLOCK(rss_ht_lock);
static struct hlist_head rss_ht[1 << RSS_HASH_BITS];

static struct kmem_cache *rss_entry_cache;
static struct kmem_cache *rss_work_cache;
static struct workqueue_struct *rss_wq;
static struct proc_dir_entry *rss_proc_dir;

static atomic_t entry_count;
static atomic_t events_this_sec;
static atomic_t dropped_events;
static atomic_t pending_works;
static unsigned long rate_window_start;
static atomic64_t probe_total_ns;
static atomic64_t probe_count;

#define rss_dbg(fmt, ...)						\
	do {								\
		if (static_branch_unlikely(&rss_debug_key))		\
			pr_info(fmt, ##__VA_ARGS__);			\
	} while (0)

static const struct genl_multicast_group rss_mon_mcgrps[] = {
	{ .name = "events" },
};

static struct genl_family rss_mon_genl_family __ro_after_init = {
	.name = "RSS_MONITOR",
	.version = 1,
	.maxattr = RSS_ATTR_MAX,
	.module = THIS_MODULE,
	.mcgrps = rss_mon_mcgrps,
	.n_mcgrps = ARRAY_SIZE(rss_mon_mcgrps),
};

static void rss_stat_probe(void *data, struct mm_struct *mm, int member);
static void process_exit_probe(void *data, struct task_struct *p);

static struct rss_interest interests[] = {
	{ .name = "rss_stat", .probe = rss_stat_probe },
	{ .name = "sched_process_exit", .probe = process_exit_probe },
};

static struct hlist_head *rss_bucket(pid_t tgid)
{
	return &rss_ht[hash_32(tgid, RSS_HASH_BITS)];
}

static void rss_ht_clear(void)
{
	struct rss_track_entry *e;
	struct hlist_node *tmp;
	int i;

	spin_lock(&rss_ht_lock);
	for (i = 0; i < ARRAY_SIZE(rss_ht); i++) {
		hlist_for_each_entry_safe(e, tmp, &rss_ht[i], node) {
			hlist_del_init(&e->node);
			kmem_cache_free(rss_entry_cache, e);
		}
	}
	atomic_set(&entry_count, 0);
	spin_unlock(&rss_ht_lock);
}

static void rss_stats_reset(void)
{
	atomic_set(&dropped_events, 0);
	atomic_set(&events_this_sec, 0);
	atomic64_set(&probe_total_ns, 0);
	atomic64_set(&probe_count, 0);
}

static void rss_nl_send_work(struct work_struct *work)
{
	struct rss_nl_work *w = container_of(work, struct rss_nl_work, work);
	u64 rss_new[NR_MM_COUNTERS], rss_old[NR_MM_COUNTERS];
	struct sk_buff *skb;
	void *hdr;
	int i, ret;

	for (i = 0; i < NR_MM_COUNTERS; i++) {
		rss_new[i] = (u64)w->rss_new[i] << PAGE_SHIFT;
		rss_old[i] = (u64)w->rss_old[i] << PAGE_SHIFT;
	}

	skb = genlmsg_new(4 * nla_total_size(sizeof(u32)) + nla_total_size(TASK_COMM_LEN) +
			  2 * nla_total_size(sizeof(rss_new)), GFP_KERNEL);
	if (!skb) {
		rss_dbg("send failed tgid=%d ret=-ENOMEM\n", w->tgid);
		goto out;
	}

	hdr = genlmsg_put(skb, 0, 0, &rss_mon_genl_family, 0, 0);
	if (!hdr || nla_put_u32(skb, RSS_ATTR_TYPE, RSS_EVENT_TYPE) ||
	    nla_put_u32(skb, RSS_ATTR_TGID, w->tgid) ||
	    nla_put_u32(skb, RSS_ATTR_PPID, w->ppid) ||
	    nla_put_u32(skb, RSS_ATTR_UID, w->uid) ||
	    nla_put(skb, RSS_ATTR_COMM, TASK_COMM_LEN, w->comm) ||
	    nla_put(skb, RSS_ATTR_RSS_NEW, sizeof(rss_new), rss_new) ||
	    nla_put(skb, RSS_ATTR_RSS_OLD, sizeof(rss_old), rss_old)) {
		rss_dbg("send failed tgid=%d ret=-EMSGSIZE\n", w->tgid);
		nlmsg_free(skb);
		goto out;
	}

	genlmsg_end(skb, hdr);
	ret = genlmsg_multicast(&rss_mon_genl_family, skb, 0, 0, GFP_KERNEL);
	if (!ret)
		rss_dbg("sent tgid=%d\n", w->tgid);
	else if (ret == -ESRCH)
		rss_dbg("no listener, skip send\n");
	else
		rss_dbg("send failed tgid=%d ret=%d\n", w->tgid, ret);

out:
	atomic_dec(&pending_works);
	kmem_cache_free(rss_work_cache, w);
}

/* At most event_threshold reports per second */
static bool rss_rate_allow(void)
{
	int events;

	if (time_after(jiffies, rate_window_start + RSS_RATE_WINDOW)) {
		atomic_set(&events_this_sec, 0);
		rate_window_start = jiffies;
	}

	events = atomic_inc_return(&events_this_sec);
	if (events > event_threshold) {
		atomic_inc(&dropped_events);
		rss_dbg("rate limited, dropped=%d\n", atomic_read(&dropped_events));
		return false;
	}

	return true;
}

static bool rss_check_and_report(struct rss_track_entry *e, struct task_struct *task,
				 int member, int old, int cur)
{
	unsigned long now = jiffies;
	struct rss_nl_work *w;

	if (e->last_report && time_before(now, e->last_report + time_threshold_jiffies)) {
		rss_dbg("throttled tgid=%d\n", e->tgid);
		return false;
	}

	if (!rss_rate_allow())
		return false;

	if (atomic_read(&pending_works) >= max_pending_works) {
		atomic_inc(&dropped_events);
		return false;
	}

	w = kmem_cache_alloc(rss_work_cache, GFP_ATOMIC);
	if (!w) {
		atomic_inc(&dropped_events);
		return false;
	}

	w->tgid = e->tgid;
	w->ppid = task->real_parent ? task->real_parent->tgid : 0;
	w->uid = __kuid_val(task_uid(task));
	memcpy(w->comm, task->comm, TASK_COMM_LEN);
	memcpy(w->rss_new, e->rss, sizeof(w->rss_new));
	memcpy(w->rss_old, e->rss, sizeof(w->rss_old));
	w->rss_old[member] = old;
	w->rss_new[member] = cur;
	INIT_WORK(&w->work, rss_nl_send_work);

	atomic_inc(&pending_works);
	queue_work(rss_wq, &w->work);
	e->last_report = now;
	rss_dbg("report tgid=%d comm=%s member=%d delta=%d pages\n", e->tgid, task->comm,
		member, cur - old);

	return true;
}

/* Shell and dumpsys processes are short-lived tools, not worth tracking */
static bool rss_comm_filtered(const char *comm)
{
	return !strcmp(comm, "sh") || !strcmp(comm, "dumpsys");
}

static void rss_ht_try_insert(pid_t tgid, struct task_struct *task, struct mm_struct *mm)
{
	struct rss_track_entry *e, *pos;
	struct hlist_head *head;
	int i;

	if (rss_comm_filtered(task->comm)) {
		rss_dbg("filtered tgid=%d comm=%s\n", tgid, task->comm);
		return;
	}

	e = kmem_cache_alloc(rss_entry_cache, GFP_ATOMIC);
	if (!e)
		return;

	e->tgid = tgid;
	for (i = 0; i < NR_MM_COUNTERS; i++)
		e->rss[i] = get_mm_counter(mm, i);
	e->last_report = 0;

	head = rss_bucket(tgid);
	spin_lock(&rss_ht_lock);
	hlist_for_each_entry(pos, head, node) {
		if (pos->tgid == tgid) {
			spin_unlock(&rss_ht_lock);
			kmem_cache_free(rss_entry_cache, e);
			rss_dbg("dup tgid=%d, skip insert\n", tgid);
			return;
		}
	}
	hlist_add_head_rcu(&e->node, head);
	atomic_inc(&entry_count);
	spin_unlock(&rss_ht_lock);
	rss_dbg("insert tgid=%d comm=%s\n", tgid, task->comm);
}

/* rss_stat: report when a counter of a process moved by rss_threshold since the last report */
static void rss_stat_probe(void *data, struct mm_struct *mm, int member)
{
	struct rss_track_entry *e;
	struct task_struct *task;
	ktime_t start = 0;
	int cur, delta;

	if (static_branch_unlikely(&rss_debug_key))
		start = ktime_get();

	rcu_read_lock();
	task = current;
	if (task->mm != mm)
		task = rcu_dereference(mm->owner);
	if (!task || (task->flags & PF_KTHREAD) || task->pid != task->tgid)
		goto out;

	hlist_for_each_entry_rcu(e, rss_bucket(task->tgid), node) {
		if (e->tgid != task->tgid)
			continue;

		cur = get_mm_counter(mm, member);
		delta = abs(cur - e->rss[member]);
		if (delta >= rss_threshold_pages &&
		    rss_check_and_report(e, task, member, e->rss[member], cur))
			e->rss[member] = cur;
		goto out;
	}
	rss_ht_try_insert(task->tgid, task, mm);

out:
	rcu_read_unlock();
	if (static_branch_unlikely(&rss_debug_key) && start) {
		atomic64_add(ktime_get() - start, &probe_total_ns);
		atomic64_inc(&probe_count);
	}
}

static void rss_track_entry_free_rcu(struct rcu_head *rcu)
{
	kmem_cache_free(rss_entry_cache, container_of(rcu, struct rss_track_entry, rcu));
}

static void process_exit_probe(void *data, struct task_struct *p)
{
	struct rss_track_entry *e;
	pid_t tgid = p->pid;

	if (tgid != p->tgid)
		return;

	spin_lock(&rss_ht_lock);
	hlist_for_each_entry(e, rss_bucket(tgid), node) {
		if (e->tgid == tgid) {
			hlist_del_init_rcu(&e->node);
			atomic_dec(&entry_count);
			spin_unlock(&rss_ht_lock);
			rss_dbg("exit tgid=%d\n", tgid);
			call_rcu(&e->rcu, rss_track_entry_free_rcu);
			return;
		}
	}
	spin_unlock(&rss_ht_lock);
}

static int proc_enable_show(struct seq_file *m, void *v)
{
	seq_printf(m, "%d\n", rss_enabled);
	return 0;
}

static ssize_t proc_enable_write(struct file *file, const char __user *ubuf, size_t count,
				 loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 0 && val != 1)
		return -EINVAL;

	mutex_lock(&rss_enable_mutex);
	if (val && !rss_enabled) {
		atomic_set(&dropped_events, 0);
		atomic_set(&events_this_sec, 0);
		ret = tracepoint_probe_register(interests[0].tp, interests[0].probe, NULL);
		if (ret) {
			mutex_unlock(&rss_enable_mutex);
			return ret;
		}
		rss_enabled = 1;
		pr_info("enabled\n");
	} else if (!val && rss_enabled) {
		rss_enabled = 0;
		tracepoint_probe_unregister(interests[0].tp, interests[0].probe, NULL);
		tracepoint_synchronize_unregister();
		rcu_barrier();
		flush_workqueue(rss_wq);
		rss_ht_clear();
		rss_stats_reset();
		pr_info("disabled\n");
	}
	mutex_unlock(&rss_enable_mutex);

	return count;
}

static ssize_t proc_rss_threshold_write(struct file *file, const char __user *ubuf,
					size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;

	rss_threshold_kb = val;
	rss_threshold_pages = val >> (PAGE_SHIFT - 10);
	return count;
}

static ssize_t proc_time_threshold_write(struct file *file, const char __user *ubuf,
					 size_t count, loff_t *ppos)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;

	time_threshold_ms = val;
	time_threshold_jiffies = msecs_to_jiffies(val);
	return count;
}

static ssize_t proc_debug_write(struct file *file, const char __user *ubuf, size_t count,
				loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 0 && val != 1)
		return -EINVAL;

	if (val && !rss_debug) {
		static_branch_enable(&rss_debug_key);
		rss_debug = 1;
	} else if (!val && rss_debug) {
		static_branch_disable(&rss_debug_key);
		rss_debug = 0;
	}

	return count;
}

static ssize_t rss_write_nonzero(const char __user *ubuf, size_t count, unsigned long *dst)
{
	unsigned long val = 0;
	int ret;

	ret = kstrtoul_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;
	if (!val)
		return -EINVAL;

	*dst = val;
	return count;
}

static ssize_t proc_event_threshold_write(struct file *file, const char __user *ubuf,
					  size_t count, loff_t *ppos)
{
	return rss_write_nonzero(ubuf, count, &event_threshold);
}

static ssize_t proc_max_pending_works_write(struct file *file, const char __user *ubuf,
					    size_t count, loff_t *ppos)
{
	return rss_write_nonzero(ubuf, count, &max_pending_works);
}

static int proc_stats_show(struct seq_file *m, void *v)
{
	int entries = atomic_read(&entry_count);
	s64 n;

	seq_printf(m, "entry_count: %d\n", entries);
	seq_printf(m, "memory_bytes: %zu\n", entries * sizeof(struct rss_track_entry));
	seq_printf(m, "events_this_sec: %d\n", atomic_read(&events_this_sec));
	seq_printf(m, "dropped_events: %d\n", atomic_read(&dropped_events));
	seq_printf(m, "pending_works: %d\n", atomic_read(&pending_works));
	if (rss_debug) {
		n = atomic64_read(&probe_count);
		seq_printf(m, "probe_avg_ns: %lld\n",
			   n > 0 ? atomic64_read(&probe_total_ns) / n : 0);
	}

	return 0;
}

/* Writing 1 resets the counters */
static ssize_t proc_stats_write(struct file *file, const char __user *ubuf, size_t count,
				loff_t *ppos)
{
	int val = 0;
	int ret;

	ret = kstrtoint_from_user(ubuf, count, 10, &val);
	if (ret)
		return ret;
	if (val != 1)
		return -EINVAL;

	rss_stats_reset();
	return count;
}

#define RSS_SHOW(_name, _fmt, _var)					\
static int proc_##_name##_show(struct seq_file *m, void *v)		\
{									\
	seq_printf(m, _fmt, _var);					\
	return 0;							\
}

RSS_SHOW(rss_threshold, "%lu\n", rss_threshold_kb)
RSS_SHOW(time_threshold, "%lu\n", time_threshold_ms)
RSS_SHOW(debug, "%d\n", rss_debug)
RSS_SHOW(event_threshold, "%lu\n", event_threshold)
RSS_SHOW(max_pending_works, "%lu\n", max_pending_works)

#define RSS_PROC_OPS(_name)						\
static int proc_##_name##_open(struct inode *inode, struct file *file)	\
{									\
	return single_open(file, proc_##_name##_show, NULL);		\
}									\
static const struct proc_ops proc_##_name##_ops = {			\
	.proc_open = proc_##_name##_open,				\
	.proc_read = seq_read,						\
	.proc_write = proc_##_name##_write,				\
	.proc_lseek = seq_lseek,					\
	.proc_release = single_release,					\
}

RSS_PROC_OPS(enable);
RSS_PROC_OPS(rss_threshold);
RSS_PROC_OPS(time_threshold);
RSS_PROC_OPS(debug);
RSS_PROC_OPS(event_threshold);
RSS_PROC_OPS(max_pending_works);
RSS_PROC_OPS(stats);

/* rss_stat and sched_process_exit are not exported to modules */
static void lookup_tracepoints(struct tracepoint *tp, void *priv)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(interests); i++)
		if (!strcmp(interests[i].name, tp->name))
			interests[i].tp = tp;
}

static int __init rss_monitor_init(void)
{
	static const struct {
		const char *name;
		const struct proc_ops *ops;
	} files[] = {
		{ "enable", &proc_enable_ops },
		{ "rss_threshold", &proc_rss_threshold_ops },
		{ "time_threshold", &proc_time_threshold_ops },
		{ "debug", &proc_debug_ops },
		{ "event_threshold", &proc_event_threshold_ops },
		{ "max_pending_works", &proc_max_pending_works_ops },
		{ "stats", &proc_stats_ops },
	};
	int i, ret;

	rss_threshold_pages = rss_threshold_kb >> (PAGE_SHIFT - 10);
	time_threshold_jiffies = msecs_to_jiffies(time_threshold_ms);
	rate_window_start = jiffies;

	rss_entry_cache = KMEM_CACHE(rss_track_entry, 0);
	if (!rss_entry_cache)
		return -ENOMEM;

	rss_work_cache = KMEM_CACHE(rss_nl_work, 0);
	if (!rss_work_cache) {
		ret = -ENOMEM;
		goto err_entry_cache;
	}

	rss_wq = alloc_workqueue("rss_mon_wq", WQ_UNBOUND | WQ_MEM_RECLAIM, 0);
	if (!rss_wq) {
		ret = -ENOMEM;
		goto err_work_cache;
	}

	ret = genl_register_family(&rss_mon_genl_family);
	if (ret)
		goto err_wq;

	rss_proc_dir = proc_mkdir("rss_monitor", NULL);
	if (!rss_proc_dir) {
		ret = -ENOMEM;
		goto err_genl;
	}

	for (i = 0; i < ARRAY_SIZE(files); i++) {
		if (!proc_create(files[i].name, 0644, rss_proc_dir, files[i].ops)) {
			ret = -ENOMEM;
			goto err_proc;
		}
	}

	for_each_kernel_tracepoint(lookup_tracepoints, NULL);
	for (i = 0; i < ARRAY_SIZE(interests); i++) {
		if (!interests[i].tp) {
			pr_err("tracepoint %s not found\n", interests[i].name);
			ret = -ENOENT;
			goto err_proc;
		}
	}

	ret = tracepoint_probe_register(interests[1].tp, interests[1].probe, NULL);
	if (ret)
		goto err_proc;

	return 0;

err_proc:
	proc_remove(rss_proc_dir);
err_genl:
	genl_unregister_family(&rss_mon_genl_family);
err_wq:
	destroy_workqueue(rss_wq);
err_work_cache:
	kmem_cache_destroy(rss_work_cache);
err_entry_cache:
	kmem_cache_destroy(rss_entry_cache);
	return ret;
}

static void __exit rss_monitor_exit(void)
{
	if (rss_enabled)
		tracepoint_probe_unregister(interests[0].tp, interests[0].probe, NULL);
	tracepoint_probe_unregister(interests[1].tp, interests[1].probe, NULL);
	tracepoint_synchronize_unregister();
	rcu_barrier();
	destroy_workqueue(rss_wq);
	proc_remove(rss_proc_dir);
	genl_unregister_family(&rss_mon_genl_family);
	rss_ht_clear();
	kmem_cache_destroy(rss_entry_cache);
	kmem_cache_destroy(rss_work_cache);
}

module_init(rss_monitor_init);
module_exit(rss_monitor_exit);

MODULE_DESCRIPTION("Per-process RSS memory change tracking via tracepoints");
MODULE_LICENSE("GPL");
