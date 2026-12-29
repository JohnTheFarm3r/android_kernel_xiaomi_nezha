// SPDX-License-Identifier: GPL-2.0-only
/*
 * Common sysfs control of the charging strategies: each strategy registers
 * its getters and setters under a type name, and writes to
 * charger/charge_interface reach one type or all of them.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#include "mca_charge_interface.h"

#define MCA_LOG_TAG "mca_charge_if"

#define MCA_EVENT_TYPE_CHARGE		2
#define MCA_EVENT_CHARGE_INPUT_SUSPEND	19

#define MCA_CHARGE_IF_BUF_LEN		256
#define MCA_CHARGE_IF_VAL_LEN		128

enum mca_charge_if_type {
	MCA_CHARGE_IF_TYPE_BUCK,
	MCA_CHARGE_IF_TYPE_MAIN_BUCK,
	MCA_CHARGE_IF_TYPE_AUX_BUCK,
	MCA_CHARGE_IF_TYPE_QUICK,
	MCA_CHARGE_IF_TYPE_QUICK_MAIN,
	MCA_CHARGE_IF_TYPE_QUICK_AUX,
	MCA_CHARGE_IF_TYPE_DIV1,
	MCA_CHARGE_IF_TYPE_DIV2,
	MCA_CHARGE_IF_TYPE_DIV4,
	MCA_CHARGE_IF_TYPE_WL_BUCK,
	MCA_CHARGE_IF_TYPE_WL_MAIN_BUCK,
	MCA_CHARGE_IF_TYPE_WL_AUX_BUCK,
	MCA_CHARGE_IF_TYPE_WL_QUICK,
	MCA_CHARGE_IF_TYPE_WL_QUICK_MAIN,
	MCA_CHARGE_IF_TYPE_WL_QUICK_AUX,
	MCA_CHARGE_IF_TYPE_WL_DIV1,
	MCA_CHARGE_IF_TYPE_WL_DIV2,
	MCA_CHARGE_IF_TYPE_WL_DIV4,
	MCA_CHARGE_IF_TYPE_ALL,
	MCA_CHARGE_IF_TYPE_MAX,
};

static const char * const g_mca_charge_if_op_type_table[] = {
	"buck", "main_buck", "aux_buck",
	"quick", "quick_main", "quick_aux",
	"div1", "div2", "div4",
	"wl_buck", "wl_main_buck", "wl_aux_buck",
	"wl_quick", "wl_quick_main", "wl_quick_aux",
	"wl_div1", "wl_div2", "wl_div4",
	"all",
};

static_assert(ARRAY_SIZE(g_mca_charge_if_op_type_table) == MCA_CHARGE_IF_TYPE_MAX);

enum mca_charge_if_attr {
	MCA_CHARGE_IF_INPUT_SUSPEND,
	MCA_CHARGE_IF_CHARGE_ENABLE,
	MCA_CHARGE_IF_IIN_LIMIT,
	MCA_CHARGE_IF_ICHG_LIMIT,
	MCA_CHARGE_IF_POWER_LIMIT,
	MCA_CHARGE_IF_SUSPEND_STATUS,
	MCA_CHARGE_IF_SHIPMODE_COUNT_RESET,
};

struct mca_charge_if_dev {
	struct device *dev;
	int rsvd;
};

static_assert(sizeof(struct mca_charge_if_dev) == 16);

extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;

static struct mca_charge_if_ops *g_mca_charge_if_ops[MCA_CHARGE_IF_TYPE_MAX];

static int mca_charge_if_get_op_type(const char *type_name)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(g_mca_charge_if_op_type_table); i++) {
		if (!strcmp(type_name, g_mca_charge_if_op_type_table[i]))
			return i;
	}

	mca_log_err("fail to find type_name %s\n", type_name);

	return -1;
}

/* an unparsable value is passed on as 0 */
static unsigned int mca_charge_if_parse_uint(const char *value, unsigned int base)
{
	unsigned int val;

	if (kstrtouint(value, base, &val))
		return 0;

	return val;
}

static void mca_charge_if_op_set(char *user, int node, struct mca_charge_if_ops *ops,
				 char *value)
{
	if (!ops)
		return;

	switch (node) {
	case MCA_CHARGE_IF_INPUT_SUSPEND:
		mca_log_err("set_input_suspend user: %s, value: %s\n", user, value);
		if (ops->set_input_suspend)
			ops->set_input_suspend(user, value, ops->data);
		break;
	case MCA_CHARGE_IF_CHARGE_ENABLE:
		if (ops->set_chg_en)
			ops->set_chg_en(user, mca_charge_if_parse_uint(value, 0), ops->data);
		break;
	case MCA_CHARGE_IF_IIN_LIMIT:
		if (ops->set_input_cur)
			ops->set_input_cur(user, value, ops->data);
		break;
	case MCA_CHARGE_IF_ICHG_LIMIT:
		if (ops->set_chg_cur)
			ops->set_chg_cur(user, value, ops->data);
		break;
	case MCA_CHARGE_IF_POWER_LIMIT:
		if (ops->set_power_limit)
			ops->set_power_limit(user, mca_charge_if_parse_uint(value, 0), ops->data);
		break;
	case MCA_CHARGE_IF_SHIPMODE_COUNT_RESET:
		if (ops->set_ship_mode)
			ops->set_ship_mode(user, mca_charge_if_parse_uint(value, 10), ops->data);
		break;
	default:
		break;
	}
}

static void mca_charge_if_common_sysfs_set(char *user, int node, int type, char *value)
{
	int start = type, end = type + 1;
	int i;

	mca_log_info("user %s set node %d type %d value %s\n", user, node, type, value);

	if (type == MCA_CHARGE_IF_TYPE_ALL) {
		start = 0;
		end = MCA_CHARGE_IF_TYPE_ALL;
	}

	for (i = start; i < end; i++)
		mca_charge_if_op_set(user, node, g_mca_charge_if_ops[i], value);

	if (node == MCA_CHARGE_IF_INPUT_SUSPEND)
		mca_event_block_notify(MCA_EVENT_TYPE_CHARGE, MCA_EVENT_CHARGE_INPUT_SUSPEND, NULL);
}

static ssize_t mca_charge_suspend_state_show(char *buf)
{
	char sts[MCA_CHARGE_IF_TYPE_ALL] = { 0 };
	char line[MCA_CHARGE_IF_BUF_LEN] = { 0 };
	char val[MCA_CHARGE_IF_VAL_LEN];
	struct mca_charge_if_ops *ops;
	bool suspend = false;
	size_t len;
	int i;

	for (i = 0; i < MCA_CHARGE_IF_TYPE_ALL; i++) {
		ops = g_mca_charge_if_ops[i];
		memset(val, 0, sizeof(val));
		sts[i] = '0';
		if (!ops || !ops->get_input_suspend || ops->get_input_suspend(val, ops->data))
			continue;

		scnprintf(line, sizeof(line), "%s %s\n", g_mca_charge_if_op_type_table[i], val);
		len = strlen(line);
		/* the last character before the newline is the suspend state */
		if (len >= 2)
			sts[i] = line[len - 2];
		memset(line, 0, sizeof(line));
	}

	for (i = 0; i < MCA_CHARGE_IF_TYPE_ALL; i++) {
		if (sts[i] != '0') {
			suspend = true;
			break;
		}
	}

	mca_log_info("suspend sts = %d", suspend);

	return snprintf(buf, PAGE_SIZE, "%d\n", suspend);
}

static ssize_t mca_charge_if_sysfs_show(struct device *dev, struct device_attribute *attr,
					char *buf);
static ssize_t mca_charge_if_sysfs_store(struct device *dev, struct device_attribute *attr,
					 const char *buf, size_t count);

static struct mca_sysfs_attr_info mca_charge_if_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_INPUT_SUSPEND, input_suspend),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_CHARGE_ENABLE, charge_enable),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_IIN_LIMIT, iin_limit),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_ICHG_LIMIT, ichg_limit),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_POWER_LIMIT, power_limit),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_SUSPEND_STATUS, suspend_status),
	mca_sysfs_attr_rw(mca_charge_if_sysfs, 0640, MCA_CHARGE_IF_SHIPMODE_COUNT_RESET,
			  shipmode_count_reset),
};

static struct attribute *mca_charge_if_sysfs_attrs[ARRAY_SIZE(mca_charge_if_sysfs_field_tbl) + 1];

static const struct attribute_group mca_charge_if_sysfs_attr_group = {
	.attrs = mca_charge_if_sysfs_attrs,
};

static ssize_t mca_charge_if_sysfs_show(struct device *dev, struct device_attribute *attr,
					char *buf)
{
	char line[MCA_CHARGE_IF_BUF_LEN] = { 0 };
	char val[MCA_CHARGE_IF_VAL_LEN];
	struct mca_sysfs_attr_info *info;
	struct mca_charge_if_ops *ops;
	int (*get)(char *buf, void *data);
	char ship_mode[4] = { 0 };
	int i;

	info = mca_sysfs_lookup_attr(attr->attr.name, mca_charge_if_sysfs_field_tbl,
				     ARRAY_SIZE(mca_charge_if_sysfs_field_tbl));
	if (!info)
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case MCA_CHARGE_IF_SUSPEND_STATUS:
		return mca_charge_suspend_state_show(buf);
	case MCA_CHARGE_IF_SHIPMODE_COUNT_RESET:
		ops = g_mca_charge_if_ops[MCA_CHARGE_IF_TYPE_BUCK];
		if (ops && ops->get_ship_mode)
			ops->get_ship_mode(ship_mode, ops->data);
		return snprintf(buf, PAGE_SIZE, "%d\n", ship_mode[0]);
	default:
		break;
	}

	for (i = 0; i < MCA_CHARGE_IF_TYPE_ALL; i++) {
		ops = g_mca_charge_if_ops[i];
		memset(val, 0, sizeof(val));
		if (!ops)
			continue;

		switch (info->sysfs_attr_name) {
		case MCA_CHARGE_IF_INPUT_SUSPEND:
			get = ops->get_input_suspend;
			break;
		case MCA_CHARGE_IF_CHARGE_ENABLE:
			get = ops->get_chg_en;
			break;
		case MCA_CHARGE_IF_IIN_LIMIT:
			get = ops->get_input_cur;
			break;
		case MCA_CHARGE_IF_ICHG_LIMIT:
			get = ops->get_chg_cur;
			break;
		case MCA_CHARGE_IF_POWER_LIMIT:
			get = ops->get_power_limit;
			break;
		default:
			get = NULL;
			break;
		}

		if (!get || get(val, ops->data))
			continue;

		scnprintf(line, sizeof(line), "%s %s\n", g_mca_charge_if_op_type_table[i], val);
		strlcat(buf, line, PAGE_SIZE);
		memset(line, 0, sizeof(line));
	}

	return strlen(buf);
}

static ssize_t mca_charge_if_sysfs_store(struct device *dev, struct device_attribute *attr,
					 const char *buf, size_t count)
{
	char user[MCA_CHARGE_IF_BUF_LEN] = { 0 };
	char type_name[MCA_CHARGE_IF_BUF_LEN] = { 0 };
	char value[MCA_CHARGE_IF_BUF_LEN] = { 0 };
	struct mca_sysfs_attr_info *info;
	int type;

	info = mca_sysfs_lookup_attr(attr->attr.name, mca_charge_if_sysfs_field_tbl,
				     ARRAY_SIZE(mca_charge_if_sysfs_field_tbl));
	if (!info)
		return -EINVAL;

	if (info->sysfs_attr_name == MCA_CHARGE_IF_SHIPMODE_COUNT_RESET) {
		strscpy(value, buf, sizeof(value));
		strscpy(type_name, "buck", sizeof(type_name));
		strscpy(user, "micharger", sizeof(user));
	} else {
		if (count >= MCA_CHARGE_IF_BUF_LEN - 2) {
			mca_log_err("input too long\n");
			return -EINVAL;
		}

		if (sscanf(buf, "%s %s %s", user, type_name, value) != 3) {
			mca_log_err("unable to parse input:%s\n", buf);
			return -EINVAL;
		}
	}

	type = mca_charge_if_get_op_type(type_name);
	if (type < 0)
		return -EINVAL;

	mca_charge_if_common_sysfs_set(user, info->sysfs_attr_name, type, value);

	return count;
}

int mca_charge_if_ops_register(struct mca_charge_if_ops *ops)
{
	int type;

	if (!ops || !ops->type_name)
		return -1;

	type = mca_charge_if_get_op_type(ops->type_name);
	if (type < 0) {
		mca_log_err("type is invalid %s\n", ops->type_name);
		return -1;
	}

	g_mca_charge_if_ops[type] = ops;

	return 0;
}
EXPORT_SYMBOL(mca_charge_if_ops_register);

static int mca_charge_if_probe(struct platform_device *pdev)
{
	struct mca_charge_if_dev *info;
	int ret;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	mca_sysfs_init_attrs(mca_charge_if_sysfs_attrs, mca_charge_if_sysfs_field_tbl,
			     ARRAY_SIZE(mca_charge_if_sysfs_field_tbl));
	ret = mca_sysfs_create_link_group("charger", "charge_interface", info->dev,
					  &mca_charge_if_sysfs_attr_group);
	if (ret) {
		mca_log_err("create sysfs failed\n");
		return -1;
	}

	return 0;
}

static void mca_charge_if_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group("charger", "charge_interface", &pdev->dev,
				    &mca_charge_if_sysfs_attr_group);
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,charge_interface" },
	{ }
};

static struct platform_driver charge_interface_driver = {
	.driver = {
		.name = "mca_charge_interface",
		.of_match_table = match_table,
	},
	.probe = mca_charge_if_probe,
	.remove = mca_charge_if_remove,
};
module_platform_driver(charge_interface_driver);

MODULE_DESCRIPTION("xiaomi charge interface driver");
MODULE_AUTHOR("lipeng43@xiaomi.com");
MODULE_LICENSE("GPL v2");
