// SPDX-License-Identifier: GPL-2.0-only
/*
 * Event hub of the mca charging modules: one blocking notifier chain per
 * event type, and uevents on the xm_power/mca_event device.
 */
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/mca/common/mca_event.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_EVENT_UEVENT_LEN		500
#define MCA_EVENT_TRIGGER_MAX_LEN	128

enum mca_event_sysfs_type {
	MCA_EVENT_SYSFS_TRIGGER,
};

struct mca_event_dev {
	struct device *dev;
	struct kobject *sysfs_ne;
	/* serializes the notifier chain calls of all event types */
	struct mutex block_notify_mutex;
};

static_assert(offsetof(struct mca_event_dev, block_notify_mutex) == 0x10);
static_assert(sizeof(struct mca_event_dev) == 0x40);

extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern struct device *mca_sysfs_create_group(const char *dev_name, const char *group_name,
					     const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_group(const char *dev_name, struct device *dev,
				   const struct attribute_group *grp) __weak;

static struct mca_event_dev *g_mca_event_dev;
static struct blocking_notifier_head g_mca_event_bnh[MCA_EVENT_TYPE_MAX];

int mca_event_block_notify_register(unsigned int type, struct notifier_block *nb)
{
	if (!g_mca_event_dev)
		return -1;

	if (type >= MCA_EVENT_TYPE_MAX || !nb)
		return 0;

	return blocking_notifier_chain_register(&g_mca_event_bnh[type], nb);
}
EXPORT_SYMBOL(mca_event_block_notify_register);

int mca_event_block_notify_unregister(unsigned int type, struct notifier_block *nb)
{
	if (!g_mca_event_dev)
		return -1;

	if (type >= MCA_EVENT_TYPE_MAX || !nb)
		return 0;

	return blocking_notifier_chain_unregister(&g_mca_event_bnh[type], nb);
}
EXPORT_SYMBOL(mca_event_block_notify_unregister);

void mca_event_block_notify(unsigned int type, unsigned long event, void *data)
{
	struct mca_event_dev *l_dev = g_mca_event_dev;

	if (type >= MCA_EVENT_TYPE_MAX || !l_dev)
		return;

	mutex_lock(&l_dev->block_notify_mutex);
	pr_info("receive blocking event type=%u event=%lu\n", type, event);
	blocking_notifier_call_chain(&g_mca_event_bnh[type], event, data);
	mutex_unlock(&l_dev->block_notify_mutex);
}
EXPORT_SYMBOL(mca_event_block_notify);

void mca_event_report_uevent(struct mca_event_uevent *uevent)
{
	struct mca_event_dev *l_dev = g_mca_event_dev;
	char uevent_buf[MCA_EVENT_UEVENT_LEN] = { 0 };
	char *envp[] = { uevent_buf, NULL };
	int ret;

	if (!l_dev || !l_dev->sysfs_ne) {
		pr_err("l_dev or sysfs_ne is null\n");
		return;
	}

	if (!uevent || !uevent->msg) {
		pr_err("n_data or event is null\n");
		return;
	}

	if (uevent->len >= MCA_EVENT_UEVENT_LEN) {
		pr_err("event_len is invalid\n");
		return;
	}

	memcpy(uevent_buf, uevent->msg, uevent->len);
	pr_info("receive uevent_buf %d,%s\n", uevent->len, uevent_buf);

	ret = kobject_uevent_env(l_dev->sysfs_ne, KOBJ_CHANGE, envp);
	if (ret < 0)
		pr_err("notify uevent fail, ret=%d\n", ret);
}
EXPORT_SYMBOL(mca_event_report_uevent);

void mca_event_report_multiple_uevent(struct mca_event_uevent *uevent, int num)
{
	struct mca_event_dev *l_dev = g_mca_event_dev;
	char *uevent_bufs;
	char **envp;
	int ret;
	int i;

	if (!l_dev || !l_dev->sysfs_ne) {
		pr_err("l_dev or sysfs_ne is null\n");
		return;
	}

	if (!uevent || num <= 0) {
		pr_err("Invalid params\n");
		return;
	}

	uevent_bufs = kcalloc(num, MCA_EVENT_UEVENT_LEN, GFP_KERNEL);
	if (!uevent_bufs)
		return;

	envp = kcalloc(num + 1, sizeof(*envp), GFP_KERNEL);
	if (!envp) {
		kfree(uevent_bufs);
		return;
	}

	for (i = 0; i < num; i++) {
		char *buf = uevent_bufs + i * MCA_EVENT_UEVENT_LEN;

		if (!uevent[i].msg) {
			pr_err("n_data[%d] event is null\n", i);
			goto out;
		}

		if (uevent[i].len >= MCA_EVENT_UEVENT_LEN) {
			pr_err("n_data[%d] event_len is invalid\n", i);
			goto out;
		}

		memcpy(buf, uevent[i].msg, uevent[i].len);
		pr_info("receive uevent_bufs[%d] %d, %s\n", i, uevent[i].len, buf);
		envp[i] = buf;
	}
	envp[num] = NULL;

	ret = kobject_uevent_env(l_dev->sysfs_ne, KOBJ_CHANGE, envp);
	if (ret < 0)
		pr_err("notify uevent fail, ret=%d\n", ret);

out:
	kfree(uevent_bufs);
	kfree(envp);
}
EXPORT_SYMBOL(mca_event_report_multiple_uevent);

static ssize_t mca_event_sysfs_store(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count);

static struct mca_sysfs_attr_info mca_event_sysfs_field_tbl[] = {
	{
		.attr = __ATTR(trigger, 0220, NULL, mca_event_sysfs_store),
		.sysfs_attr_name = MCA_EVENT_SYSFS_TRIGGER,
	},
};

#define MCA_EVENT_SYSFS_ATTRS_SIZE	ARRAY_SIZE(mca_event_sysfs_field_tbl)

static struct attribute *mca_event_sysfs_attrs[MCA_EVENT_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group mca_event_sysfs_attr_group = {
	.attrs = mca_event_sysfs_attrs,
};

static ssize_t mca_event_sysfs_store(struct device *dev, struct device_attribute *attr,
				     const char *buf, size_t count)
{
	struct mca_event_uevent uevent = { 0 };
	struct mca_sysfs_attr_info *attr_info;

	if (!g_mca_event_dev)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, mca_event_sysfs_field_tbl,
					  MCA_EVENT_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case MCA_EVENT_SYSFS_TRIGGER:
		if (count >= MCA_EVENT_TRIGGER_MAX_LEN)
			return -1;
		uevent.msg = (char *)buf;
		uevent.len = count;
		mca_event_report_uevent(&uevent);
		break;
	default:
		break;
	}

	return count;
}

static void mca_event_block_notify_init(void)
{
	int i;

	for (i = 0; i < MCA_EVENT_TYPE_MAX; i++)
		BLOCKING_INIT_NOTIFIER_HEAD(&g_mca_event_bnh[i]);
}

static int __init mca_event_init(void)
{
	struct mca_event_dev *l_dev;

	l_dev = kzalloc(sizeof(*l_dev), GFP_KERNEL);
	if (!l_dev)
		return -ENOMEM;

	mca_event_block_notify_init();
	mutex_init(&l_dev->block_notify_mutex);

	mca_sysfs_init_attrs(mca_event_sysfs_attrs, mca_event_sysfs_field_tbl,
			     MCA_EVENT_SYSFS_ATTRS_SIZE);
	l_dev->dev = mca_sysfs_create_group("xm_power", "mca_event", &mca_event_sysfs_attr_group);
	if (l_dev->dev)
		l_dev->sysfs_ne = &l_dev->dev->kobj;

	g_mca_event_dev = l_dev;

	return 0;
}

static void __exit mca_event_exit(void)
{
	struct mca_event_dev *l_dev = g_mca_event_dev;

	if (!l_dev)
		return;

	mca_sysfs_remove_group("xm_power", l_dev->dev, &mca_event_sysfs_attr_group);
	kfree(l_dev);
	g_mca_event_dev = NULL;
}

module_init(mca_event_init);
module_exit(mca_event_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("mca event driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
