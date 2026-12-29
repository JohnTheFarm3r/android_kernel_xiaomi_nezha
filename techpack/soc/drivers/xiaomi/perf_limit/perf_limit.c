// SPDX-License-Identifier: GPL-2.0-only

#include <linux/cpufreq.h>
#include <linux/cpumask.h>
#include <linux/device.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/pm_opp.h>
#include <linux/pm_qos.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>

enum pl_type {
	PL_MIN,
	PL_MAX,
	PL_TYPES,
};

struct pl_policy {
	struct cpufreq_policy *policy;
	struct freq_qos_request req[PL_TYPES];
	struct list_head node;
};

static DEFINE_MUTEX(pl_lock);
static LIST_HEAD(pl_policies);
/* Wanted limit of each CPU in kHz, 0 for none. Kept while a policy is gone. */
static unsigned int pl_want[PL_TYPES][NR_CPUS];
static struct kobject *pl_kobj;

static struct device *pl_gpu;
static struct dev_pm_qos_request pl_gpu_req;
static unsigned int pl_gpu_max;

static s32 pl_qos_value(enum pl_type type, unsigned int khz)
{
	if (!khz)
		return type == PL_MIN ? FREQ_QOS_MIN_DEFAULT_VALUE : FREQ_QOS_MAX_DEFAULT_VALUE;

	return min_t(unsigned int, khz, S32_MAX);
}

static struct pl_policy *pl_find(const struct cpufreq_policy *policy)
{
	struct pl_policy *pp;

	list_for_each_entry(pp, &pl_policies, node)
		if (pp->policy == policy)
			return pp;

	return NULL;
}

static struct pl_policy *pl_find_cpu(unsigned int cpu)
{
	struct pl_policy *pp;

	list_for_each_entry(pp, &pl_policies, node)
		if (cpumask_test_cpu(cpu, pp->policy->related_cpus))
			return pp;

	return NULL;
}

static int pl_attach(struct cpufreq_policy *policy)
{
	unsigned int cpu = cpumask_first(policy->related_cpus);
	struct pl_policy *pp;
	int ret;

	if (pl_find(policy))
		return 0;

	pp = kzalloc(sizeof(*pp), GFP_KERNEL);
	if (!pp)
		return -ENOMEM;

	pp->policy = policy;
	ret = freq_qos_add_request(&policy->constraints, &pp->req[PL_MIN], FREQ_QOS_MIN,
				   pl_qos_value(PL_MIN, pl_want[PL_MIN][cpu]));
	if (ret < 0)
		goto err_free;

	ret = freq_qos_add_request(&policy->constraints, &pp->req[PL_MAX], FREQ_QOS_MAX,
				   pl_qos_value(PL_MAX, pl_want[PL_MAX][cpu]));
	if (ret < 0)
		goto err_min;

	list_add_tail(&pp->node, &pl_policies);

	return 0;

err_min:
	freq_qos_remove_request(&pp->req[PL_MIN]);
err_free:
	kfree(pp);
	return ret;
}

static void pl_detach(struct pl_policy *pp)
{
	list_del(&pp->node);
	freq_qos_remove_request(&pp->req[PL_MAX]);
	freq_qos_remove_request(&pp->req[PL_MIN]);
	kfree(pp);
}

static int pl_policy_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	struct cpufreq_policy *policy = data;
	struct pl_policy *pp;

	mutex_lock(&pl_lock);
	if (event == CPUFREQ_CREATE_POLICY) {
		if (pl_attach(policy))
			pr_err("no limits for the policy of CPU %u\n", policy->cpu);
	} else if (event == CPUFREQ_REMOVE_POLICY) {
		pp = pl_find(policy);
		if (pp)
			pl_detach(pp);
	}
	mutex_unlock(&pl_lock);

	return NOTIFY_OK;
}

static struct notifier_block pl_policy_nb = {
	.notifier_call = pl_policy_notify,
};

static ssize_t pl_cpu_show(enum pl_type type, char *buf)
{
	struct pl_policy *pp;
	ssize_t len = 0;

	mutex_lock(&pl_lock);
	list_for_each_entry(pp, &pl_policies, node) {
		unsigned int cpu = cpumask_first(pp->policy->related_cpus);

		len += sysfs_emit_at(buf, len, "%u:%u ", cpu, pl_want[type][cpu]);
	}
	mutex_unlock(&pl_lock);
	if (len)
		len--;
	len += sysfs_emit_at(buf, len, "\n");

	return len;
}

/*
 * Input: "<cpu>:<kHz>" pairs separated by spaces. The limit applies to the
 * whole policy of the CPU, 0 removes it.
 */
static ssize_t pl_cpu_store(enum pl_type type, const char *buf, size_t count)
{
	unsigned int cpu, khz, sib;
	struct pl_policy *pp;
	char *copy, *cur, *tok;
	int ret = 0;

	copy = kstrndup(buf, count, GFP_KERNEL);
	if (!copy)
		return -ENOMEM;

	mutex_lock(&pl_lock);
	cur = strim(copy);
	while ((tok = strsep(&cur, " "))) {
		if (!*tok)
			continue;
		if (sscanf(tok, "%u:%u", &cpu, &khz) != 2 || cpu >= nr_cpu_ids) {
			ret = -EINVAL;
			break;
		}

		pp = pl_find_cpu(cpu);
		if (!pp) {
			pl_want[type][cpu] = khz;
			continue;
		}

		for_each_cpu(sib, pp->policy->related_cpus)
			pl_want[type][sib] = khz;
		ret = freq_qos_update_request(&pp->req[type], pl_qos_value(type, khz));
		if (ret < 0)
			break;
		ret = 0;
	}
	mutex_unlock(&pl_lock);
	kfree(copy);

	return ret ? ret : count;
}

static ssize_t cpu_min_freq_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return pl_cpu_show(PL_MIN, buf);
}

static ssize_t cpu_min_freq_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	return pl_cpu_store(PL_MIN, buf, count);
}

static ssize_t cpu_max_freq_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return pl_cpu_show(PL_MAX, buf);
}

static ssize_t cpu_max_freq_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	return pl_cpu_store(PL_MAX, buf, count);
}

/* The GPU driver adds its request notifier when it binds. */
static int pl_gpu_get(void)
{
	struct platform_device *pdev;
	struct device_node *np;
	int ret;

	if (pl_gpu)
		return 0;

	np = of_find_compatible_node(NULL, NULL, "qcom,kgsl-3d0");
	if (!np)
		return -ENODEV;

	pdev = of_find_device_by_node(np);
	of_node_put(np);
	if (!pdev)
		return -ENODEV;

	if (!device_is_bound(&pdev->dev)) {
		ret = -EAGAIN;
		goto err_put;
	}

	ret = dev_pm_qos_add_request(&pdev->dev, &pl_gpu_req, DEV_PM_QOS_MAX_FREQUENCY,
				     PM_QOS_MAX_FREQUENCY_DEFAULT_VALUE);
	if (ret < 0)
		goto err_put;

	pl_gpu = &pdev->dev;

	return 0;

err_put:
	put_device(&pdev->dev);
	return ret;
}

/*
 * The GPU driver ignores a maximum that is not one of its frequencies, also
 * the default value, so no limit is the highest frequency of its table.
 */
static int pl_gpu_set(unsigned int khz)
{
	unsigned long hz = khz ? (unsigned long)khz * 1000 : ULONG_MAX;
	struct dev_pm_opp *opp;
	int ret;

	ret = pl_gpu_get();
	if (ret)
		return ret;

	opp = dev_pm_opp_find_freq_floor(pl_gpu, &hz);
	if (IS_ERR(opp))
		return PTR_ERR(opp);
	dev_pm_opp_put(opp);

	ret = dev_pm_qos_update_request(&pl_gpu_req, hz / 1000);
	if (ret < 0)
		return ret;

	pl_gpu_max = khz ? hz / 1000 : 0;

	return 0;
}

static ssize_t gpu_max_freq_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(pl_gpu_max));
}

/* Input: kHz, rounded down to a frequency of the GPU. 0 removes the limit. */
static ssize_t gpu_max_freq_store(struct kobject *kobj, struct kobj_attribute *attr,
				  const char *buf, size_t count)
{
	unsigned int khz;
	int ret;

	if (kstrtouint(buf, 10, &khz))
		return -EINVAL;

	mutex_lock(&pl_lock);
	ret = pl_gpu_set(khz);
	mutex_unlock(&pl_lock);

	return ret ? ret : count;
}

static struct kobj_attribute cpu_min_freq_attr = __ATTR_RW(cpu_min_freq);
static struct kobj_attribute cpu_max_freq_attr = __ATTR_RW(cpu_max_freq);
static struct kobj_attribute gpu_max_freq_attr = __ATTR_RW(gpu_max_freq);

static struct attribute *pl_attrs[] = {
	&cpu_min_freq_attr.attr,
	&cpu_max_freq_attr.attr,
	&gpu_max_freq_attr.attr,
	NULL,
};
ATTRIBUTE_GROUPS(pl);

static void pl_detach_all(void)
{
	struct pl_policy *pp, *tmp;

	mutex_lock(&pl_lock);
	list_for_each_entry_safe(pp, tmp, &pl_policies, node)
		pl_detach(pp);
	mutex_unlock(&pl_lock);
}

static int __init perf_limit_init(void)
{
	struct cpufreq_policy *policy;
	unsigned int cpu;
	int ret;

	/* Policies that exist are attached here, later ones by the notifier. */
	mutex_lock(&pl_lock);
	ret = cpufreq_register_notifier(&pl_policy_nb, CPUFREQ_POLICY_NOTIFIER);
	if (ret) {
		mutex_unlock(&pl_lock);
		return ret;
	}

	for_each_possible_cpu(cpu) {
		policy = cpufreq_cpu_get(cpu);
		if (!policy)
			continue;
		ret = pl_attach(policy);
		cpufreq_cpu_put(policy);
		if (ret)
			break;
	}
	mutex_unlock(&pl_lock);
	if (ret)
		goto err_notifier;

	pl_kobj = kobject_create_and_add("perf_limit", kernel_kobj);
	if (!pl_kobj) {
		ret = -ENOMEM;
		goto err_notifier;
	}

	ret = sysfs_create_groups(pl_kobj, pl_groups);
	if (ret)
		goto err_kobj;

	return 0;

err_kobj:
	kobject_put(pl_kobj);
err_notifier:
	cpufreq_unregister_notifier(&pl_policy_nb, CPUFREQ_POLICY_NOTIFIER);
	pl_detach_all();
	return ret;
}
module_init(perf_limit_init);

static void __exit perf_limit_exit(void)
{
	sysfs_remove_groups(pl_kobj, pl_groups);
	kobject_put(pl_kobj);
	cpufreq_unregister_notifier(&pl_policy_nb, CPUFREQ_POLICY_NOTIFIER);
	pl_detach_all();
	if (pl_gpu) {
		dev_pm_qos_remove_request(&pl_gpu_req);
		put_device(pl_gpu);
	}
}
module_exit(perf_limit_exit);

MODULE_DESCRIPTION("Frequency limits for the CPU clusters and the GPU");
MODULE_LICENSE("GPL");
