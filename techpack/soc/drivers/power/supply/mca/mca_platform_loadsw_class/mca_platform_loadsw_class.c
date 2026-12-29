// SPDX-License-Identifier: GPL-2.0-only
/*
 * Load switch class. Load switch ICs register their ops per role, the
 * charging strategies reach them through the exported calls below, and the
 * class exposes each load switch in sysfs.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_parse_dts.h>
#include <linux/mca/common/mca_sysfs.h>

#include "mca_platform_loadsw_class.h"

#define MCA_LOG_TAG "loadsw_class"

enum loadsw_sysfs_attr_id {
	LOADSW_PROP_CHIP_OK,
	LOADSW_PROP_IBAT_LIMIT,
	LOADSW_PROP_LOW_POWER,
};

struct platform_class_loadsw_data {
	struct platform_class_loadsw_ops *ops;
	void *data;
};

struct platform_loadsw_dev {
	struct device *dev;
	u32 loadsw_num;
	const char *loadsw_dir_list[LOADSW_ROLE_MAX];
	struct device *sysfs_dev[LOADSW_ROLE_MAX];
	int role[LOADSW_ROLE_MAX];
};

static_assert(offsetof(struct platform_loadsw_dev, loadsw_dir_list) == 0x10);
static_assert(offsetof(struct platform_loadsw_dev, sysfs_dev) == 0x20);
static_assert(offsetof(struct platform_loadsw_dev, role) == 0x30);

static struct platform_class_loadsw_data g_platform_cp_data[LOADSW_ROLE_MAX];
static struct platform_loadsw_dev *g_platform_loadsw_dev;

int platform_class_loadsw_register_ops(unsigned int role, struct platform_class_loadsw_ops *ops,
				       void *data)
{
	if (!ops || role >= LOADSW_ROLE_MAX || !data)
		return -EOPNOTSUPP;

	g_platform_cp_data[role].data = data;
	g_platform_cp_data[role].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_class_loadsw_register_ops);

int platform_class_loadsw_get_present(unsigned int role, bool *present)
{
	struct platform_class_loadsw_data *temp;

	if (role >= LOADSW_ROLE_MAX)
		return -1;

	temp = &g_platform_cp_data[role];
	if (!temp || !temp->ops || !temp->ops->loadsw_get_present)
		return -1;

	return temp->ops->loadsw_get_present(present, temp->data);
}
EXPORT_SYMBOL(platform_class_loadsw_get_present);

int platform_class_loadsw_get_ibat_limit(unsigned int role, int *ibat_limit)
{
	struct platform_class_loadsw_data *temp;

	if (role >= LOADSW_ROLE_MAX)
		return -1;

	temp = &g_platform_cp_data[role];
	if (!temp || !temp->ops || !temp->ops->loadsw_get_ibat_limit)
		return -1;

	return temp->ops->loadsw_get_ibat_limit(ibat_limit, temp->data);
}
EXPORT_SYMBOL(platform_class_loadsw_get_ibat_limit);

int platform_class_loadsw_set_ibat_limit(unsigned int role, int val)
{
	struct platform_class_loadsw_data *temp;

	if (role >= LOADSW_ROLE_MAX)
		return -1;

	temp = &g_platform_cp_data[role];
	if (!temp || !temp->ops || !temp->ops->loadsw_set_ibat_limit)
		return -1;

	return temp->ops->loadsw_set_ibat_limit(val, temp->data);
}
EXPORT_SYMBOL(platform_class_loadsw_set_ibat_limit);

int platform_class_loadsw_set_lowpower_mode(unsigned int role, bool mode)
{
	struct platform_class_loadsw_data *temp;

	if (role >= LOADSW_ROLE_MAX)
		return -1;

	temp = &g_platform_cp_data[role];
	if (!temp || !temp->ops || !temp->ops->loadsw_set_lowpower_mode)
		return -1;

	return temp->ops->loadsw_set_lowpower_mode(mode, temp->data);
}
EXPORT_SYMBOL(platform_class_loadsw_set_lowpower_mode);

int platform_class_loadsw_get_lowpower_mode(unsigned int role, bool *mode)
{
	struct platform_class_loadsw_data *temp;

	if (role >= LOADSW_ROLE_MAX)
		return -1;

	temp = &g_platform_cp_data[role];
	if (!temp || !temp->ops || !temp->ops->loadsw_get_lowpower_mode)
		return -1;

	return temp->ops->loadsw_get_lowpower_mode(mode, temp->data);
}
EXPORT_SYMBOL(platform_class_loadsw_get_lowpower_mode);

static ssize_t loadsw_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t loadsw_sysfs_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count);

struct mca_sysfs_attr_info loadsw_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(loadsw_sysfs, 0440, LOADSW_PROP_CHIP_OK, chip_ok),
	mca_sysfs_attr_rw(loadsw_sysfs, 0664, LOADSW_PROP_IBAT_LIMIT, ibat_limit),
	mca_sysfs_attr_rw(loadsw_sysfs, 0664, LOADSW_PROP_LOW_POWER, low_power),
};

#define LOADSW_SYSFS_ATTRS_SIZE ARRAY_SIZE(loadsw_sysfs_field_tbl)

static struct attribute *loadsw_sysfs_attrs[LOADSW_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group loadsw_sysfs_attr_group = {
	.attrs = loadsw_sysfs_attrs,
};

static ssize_t loadsw_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	int *role;
	bool present = false;
	bool mode = false;
	int ibat_limit = 0;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, loadsw_sysfs_field_tbl,
					  LOADSW_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	mca_log_info("%s dev_driverdata is %d\n", __func__, *role);

	switch (attr_info->sysfs_attr_name) {
	case LOADSW_PROP_CHIP_OK:
		platform_class_loadsw_get_present(*role, &present);
		val = present;
		break;
	case LOADSW_PROP_IBAT_LIMIT:
		platform_class_loadsw_get_ibat_limit(*role, &ibat_limit);
		val = ibat_limit;
		break;
	case LOADSW_PROP_LOW_POWER:
		platform_class_loadsw_get_lowpower_mode(*role, &mode);
		val = mode;
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t loadsw_sysfs_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	int *role;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, loadsw_sysfs_field_tbl,
					  LOADSW_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("dev_driverdata is null\n");
		return -1;
	}

	mca_log_info("dev_driverdata is: %d, attr: %d, buf: %s\n", *role,
		     attr_info->sysfs_attr_name, buf);

	switch (attr_info->sysfs_attr_name) {
	case LOADSW_PROP_IBAT_LIMIT:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_loadsw_set_ibat_limit(*role, val);
		mca_log_info("set ibat limit: %d\n", val);
		break;
	case LOADSW_PROP_LOW_POWER:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_loadsw_set_lowpower_mode(*role, !!val);
		mca_log_info("set low power %d\n", val);
		break;
	default:
		break;
	}

	return count;
}

static void loadsw_sysfs_create_group(struct platform_loadsw_dev *l_dev)
{
	int num = min_t(u32, l_dev->loadsw_num, LOADSW_ROLE_MAX);
	const char *name, *role_name;
	int role, i;

	mca_sysfs_init_attrs(loadsw_sysfs_attrs, loadsw_sysfs_field_tbl, LOADSW_SYSFS_ATTRS_SIZE);

	for (i = 0; i < num; i++) {
		l_dev->sysfs_dev[i] = mca_sysfs_create_group("xm_power", l_dev->loadsw_dir_list[i],
							     &loadsw_sysfs_attr_group);
		if (!l_dev->sysfs_dev[i])
			mca_log_err("creat loadsw[%d] sysfs fail\n", i);
	}

	for (i = 0; i < num; i++) {
		if (!l_dev->sysfs_dev[i])
			continue;

		name = dev_name(l_dev->sysfs_dev[i]);
		if (strstr(name, "master")) {
			role = LOADSW_ROLE_MASTER;
			role_name = "master";
		} else if (strstr(name, "slave")) {
			role = LOADSW_ROLE_SLAVE;
			role_name = "slave";
		} else {
			continue;
		}

		l_dev->role[role] = role;
		dev_set_drvdata(l_dev->sysfs_dev[i], &l_dev->role[role]);
		mca_log_err("success match loadsw_dev_name = %s, loadsw_dev_list[%d]=%s\n",
			    name, role, role_name);
	}
}

static int platform_loadsw_dev_parse_dt(struct platform_loadsw_dev *l_dev)
{
	struct device_node *node = l_dev->dev->of_node;
	int ret, count, i;

	if (!node) {
		mca_log_err("device tree info missing\n");
		return -1;
	}

	ret = mca_parse_dts_u32(node, "loadsw-num", &l_dev->loadsw_num, 1);
	if (ret) {
		mca_log_err("get loadsw-num fail\n");
		return ret;
	}

	count = mca_parse_dts_count_strings(node, "loadsw-dir-list", LOADSW_ROLE_MAX, 1);
	mca_log_info("loadsw dir list max count: %d, %d\n", count, l_dev->loadsw_num);
	if (count != l_dev->loadsw_num)
		mca_log_err("loadsw_num can't match loadsw_dir_list count\n");

	for (i = 0; i < count; i++) {
		ret = mca_parse_dts_string_index(node, "loadsw-dir-list", i,
						 &l_dev->loadsw_dir_list[i]);
		if (ret < 0) {
			mca_log_err("Unable to read loadsw-dir-list strings[%d]\n", i);
			return ret;
		}
	}

	mca_log_info("%s success\n", __func__);

	return 0;
}

static int platform_loadsw_class_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct platform_loadsw_dev *l_dev;
	int ret;

	mca_log_err("%s begin cnt %d\n", __func__, ++probe_cnt);

	l_dev = devm_kzalloc(&pdev->dev, sizeof(*l_dev), GFP_KERNEL);
	if (!l_dev)
		return -ENOMEM;

	l_dev->dev = &pdev->dev;
	platform_set_drvdata(pdev, l_dev);

	ret = platform_loadsw_dev_parse_dt(l_dev);
	if (ret < 0) {
		mca_log_err("%s Couldn't parse device tree rc=%d\n", __func__, ret);
		return ret;
	}

	g_platform_loadsw_dev = l_dev;
	loadsw_sysfs_create_group(l_dev);

	mca_log_err("%s success %d\n", __func__, ++probe_cnt);

	return 0;
}

static void platform_loadsw_class_remove(struct platform_device *pdev)
{
}

static void platform_loadsw_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,platform_loadsw" },
	{ },
};

static struct platform_driver platform_loadsw_class_driver = {
	.driver = {
		.name = "platform_loadsw_class",
		.of_match_table = match_table,
	},
	.probe = platform_loadsw_class_probe,
	.remove = platform_loadsw_class_remove,
	.shutdown = platform_loadsw_class_shutdown,
};
module_platform_driver(platform_loadsw_class_driver);

MODULE_DESCRIPTION("platform loadsw class");
MODULE_AUTHOR("yinshunan@xiaomi.com");
MODULE_LICENSE("GPL v2");
