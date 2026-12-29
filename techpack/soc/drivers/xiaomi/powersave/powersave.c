// SPDX-License-Identifier: GPL-2.0-only

#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

#define PS_NR_CPUS	8
#define PS_NO_LIMIT	100
#define PS_BUF_LEN	128

enum ps_msg_type {
	PS_MSG_LIMIT = 1,
	PS_MSG_BOOST,
};

struct ps_cpu {
	unsigned int cpu;
	unsigned int max_idx;
	unsigned int cur_idx;
	unsigned int *freqs;
	struct cpufreq_policy *policy;
	struct freq_qos_request req;
	struct list_head node;
};

struct ps_msg {
	enum ps_msg_type type;
	bool boost;
	unsigned int limit[PS_NR_CPUS];
	struct work_struct work;
};

static DEFINE_MUTEX(ps_lock);
static LIST_HEAD(ps_cpus);
static struct cpumask ps_attached;
static struct workqueue_struct *ps_wq;
static struct kobject *ps_kobj;
static char limit_buf[PS_BUF_LEN];
static unsigned int boost;
static bool boosted;
static bool limit_valid;

/* Distinct frequencies of the policy table, highest first. */
static int ps_build_freqs(struct ps_cpu *pc)
{
	struct cpufreq_frequency_table *pos, *table = pc->policy->freq_table;
	unsigned int n = 0, prev = UINT_MAX, next;

	if (!table)
		return -ENODEV;

	cpufreq_for_each_valid_entry(pos, table)
		n++;
	if (!n)
		return -ENODEV;

	pc->freqs = kmalloc_array(n, sizeof(*pc->freqs), GFP_KERNEL);
	if (!pc->freqs)
		return -ENOMEM;

	for (pc->max_idx = 0; pc->max_idx < n; pc->max_idx++) {
		next = 0;
		cpufreq_for_each_valid_entry(pos, table)
			if (pos->frequency < prev && pos->frequency > next)
				next = pos->frequency;
		if (!next)
			break;
		pc->freqs[pc->max_idx] = next;
		prev = next;
	}
	if (!pc->max_idx) {
		kfree(pc->freqs);
		return -ENODEV;
	}
	pc->max_idx--;

	return 0;
}

static int ps_attach_cpu(unsigned int cpu)
{
	struct ps_cpu *pc;
	int ret;

	pc = kzalloc(sizeof(*pc), GFP_KERNEL);
	if (!pc)
		return -ENOMEM;

	pc->cpu = cpu;
	pc->policy = cpufreq_cpu_get(cpu);
	if (!pc->policy) {
		ret = -ENODEV;
		goto err_free;
	}

	ret = ps_build_freqs(pc);
	if (ret)
		goto err_put;

	pc->cur_idx = 0;
	ret = freq_qos_add_request(&pc->policy->constraints, &pc->req, FREQ_QOS_MAX,
				   pc->freqs[0]);
	if (ret < 0) {
		pr_err("failed to add frequency limit for CPU %u: %d\n", cpu, ret);
		goto err_freqs;
	}

	list_add(&pc->node, &ps_cpus);
	cpumask_set_cpu(cpu, &ps_attached);

	return 0;

err_freqs:
	kfree(pc->freqs);
err_put:
	cpufreq_cpu_put(pc->policy);
err_free:
	kfree(pc);
	return ret;
}

/*
 * The cpufreq driver can register after this module is loaded, so CPUs without
 * a policy are attached on a later update.
 */
static int ps_attach_cpus(void)
{
	unsigned int cpu;
	int ret;

	for_each_possible_cpu(cpu) {
		if (cpumask_test_cpu(cpu, &ps_attached))
			continue;
		ret = ps_attach_cpu(cpu);
		if (ret == -ENOMEM)
			return ret;
	}

	return 0;
}

static void ps_detach_cpus(void)
{
	struct ps_cpu *pc, *tmp;

	mutex_lock(&ps_lock);
	list_for_each_entry_safe(pc, tmp, &ps_cpus, node) {
		list_del(&pc->node);
		freq_qos_remove_request(&pc->req);
		cpufreq_cpu_put(pc->policy);
		kfree(pc->freqs);
		kfree(pc);
	}
	cpumask_clear(&ps_attached);
	mutex_unlock(&ps_lock);
}

static void ps_apply_limits(const unsigned int *limit)
{
	struct ps_cpu *pc;
	unsigned int pct;

	limit_valid = false;
	list_for_each_entry(pc, &ps_cpus, node) {
		if (pc->cpu >= PS_NR_CPUS)
			continue;
		pct = limit[pc->cpu];
		pc->cur_idx = pct < PS_NO_LIMIT ? (PS_NO_LIMIT - pct) * pc->max_idx / 100 : 0;
		if (pc->cur_idx)
			limit_valid = true;
		if (!boosted)
			freq_qos_update_request(&pc->req, pc->freqs[pc->cur_idx]);
	}
}

static void ps_apply_boost(bool on)
{
	struct ps_cpu *pc;

	boosted = on;
	if (!limit_valid)
		return;

	list_for_each_entry(pc, &ps_cpus, node)
		freq_qos_update_request(&pc->req, pc->freqs[on ? 0 : pc->cur_idx]);
}

static void on_policy_update(struct work_struct *work)
{
	struct ps_msg *msg = container_of(work, struct ps_msg, work);

	if (msg->type == PS_MSG_BOOST && msg->boost == boosted)
		goto out;

	mutex_lock(&ps_lock);
	ps_attach_cpus();
	if (msg->type == PS_MSG_LIMIT)
		ps_apply_limits(msg->limit);
	else
		ps_apply_boost(msg->boost);
	mutex_unlock(&ps_lock);
out:
	kfree(msg);
}

/*
 * Input: "cpu<N> <percent>" pairs, N from 0 to 7. CPUs that are not named keep
 * no limit, unless another CPU of the same policy is named.
 */
static void parse_limit_buf(unsigned int *limit, const char *buf)
{
	struct cpufreq_policy *policy;
	unsigned int cpu, first, sib, val;
	const char *p;

	for (cpu = 0; cpu < PS_NR_CPUS; cpu++)
		limit[cpu] = PS_NO_LIMIT;

	for (p = strstr(buf, "cpu"); p; p = strstr(p, "cpu")) {
		p += 3;
		if (*p < '0' || *p > '0' + PS_NR_CPUS - 1)
			continue;
		cpu = *p++ - '0';
		while (*p == ' ')
			p++;
		for (val = 0; *p >= '0' && *p <= '9'; p++)
			val = val * 10 + *p - '0';
		limit[cpu] = val;
	}

	for (cpu = 0; cpu < PS_NR_CPUS; cpu++) {
		policy = cpufreq_cpu_get(cpu);
		if (!policy)
			continue;
		first = cpumask_first(policy->related_cpus);
		for_each_cpu(sib, policy->related_cpus) {
			if (sib != first && sib < PS_NR_CPUS && limit[sib] == PS_NO_LIMIT)
				limit[sib] = limit[first];
			cpu = max(cpu, sib);
		}
		cpufreq_cpu_put(policy);
	}
}

static void ps_queue(struct ps_msg *msg)
{
	INIT_WORK(&msg->work, on_policy_update);
	queue_work(ps_wq, &msg->work);
}

static ssize_t limit_buf_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%s", limit_buf);
}

static ssize_t limit_buf_store(struct kobject *kobj, struct kobj_attribute *attr,
			       const char *buf, size_t count)
{
	struct ps_msg *msg;

	strscpy(limit_buf, buf, sizeof(limit_buf));

	msg = kmalloc(sizeof(*msg), GFP_ATOMIC);
	if (!msg)
		return -ENOMEM;
	msg->type = PS_MSG_LIMIT;
	parse_limit_buf(msg->limit, buf);
	ps_queue(msg);

	return count;
}

static ssize_t boost_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", boost);
}

static ssize_t boost_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	struct ps_msg *msg;
	unsigned int val;

	if (kstrtouint(buf, 10, &val))
		return -EINVAL;

	boost = val;
	msg = kmalloc(sizeof(*msg), GFP_ATOMIC);
	if (!msg)
		return -ENOMEM;
	msg->type = PS_MSG_BOOST;
	msg->boost = val == 1;
	ps_queue(msg);

	return count;
}

static struct kobj_attribute boost_attr = __ATTR_RW_MODE(boost, 0664);
static struct kobj_attribute limit_buf_attr = __ATTR_RW_MODE(limit_buf, 0664);

static struct attribute *ps_attrs[] = {
	&boost_attr.attr,
	&limit_buf_attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(ps);

static int __init powersave_init(void)
{
	int ret;

	ps_wq = alloc_ordered_workqueue("powersave_wq", WQ_HIGHPRI | WQ_MEM_RECLAIM);
	if (!ps_wq)
		return -ENOMEM;

	mutex_lock(&ps_lock);
	ret = ps_attach_cpus();
	mutex_unlock(&ps_lock);
	if (ret)
		goto err_cpus;

	ps_kobj = kobject_create_and_add("powersave", NULL);
	if (!ps_kobj) {
		ret = -ENOMEM;
		goto err_cpus;
	}

	ret = sysfs_create_groups(ps_kobj, ps_groups);
	if (ret) {
		pr_err("sysfs_create_groups failed: %d\n", ret);
		goto err_kobj;
	}

	return 0;

err_kobj:
	kobject_put(ps_kobj);
err_cpus:
	destroy_workqueue(ps_wq);
	ps_detach_cpus();
	return ret;
}

static void __exit powersave_exit(void)
{
	sysfs_remove_groups(ps_kobj, ps_groups);
	kobject_put(ps_kobj);
	destroy_workqueue(ps_wq);
	ps_detach_cpus();
}

module_init(powersave_init);
module_exit(powersave_exit);

MODULE_DESCRIPTION("CPU frequency ceilings set from userspace");
MODULE_LICENSE("GPL");
