// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charging path gate control. Each path condition (a bit mask of the active
 * USB, wireless and OTG paths) selects, by the current boost sources, a set of
 * gate states that are applied through a GPIO or the charge pump OVP gate.
 */
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_path_control"

#define PATH_CTRL_MAX_SWITCH		5
#define PATH_CTRL_MAX_CONDITION		16
#define PATH_CTRL_SCHEME_COLS		3
#define PATH_CTRL_CONDITION_COLS	2
#define PATH_CTRL_COMBO_COLS		5
#define PATH_CTRL_GATE_COLS		2
#define PATH_CTRL_NR_BOOST		2
#define PATH_CTRL_ANY_BOOST		(-1)
#define PATH_CTRL_STATUS_DELAY_MS	10000

#define PATH_CTRL_USB_IN		BIT(0)
#define PATH_CTRL_WLS_IN		BIT(1)
#define PATH_CTRL_WLS_REV		BIT(2)
#define PATH_CTRL_OTG_IN		BIT(3)
#define PATH_CTRL_WLS_VDD		BIT(4)
#define PATH_CTRL_PATH_MASK		GENMASK(4, 0)

/* charge pump switches: only the OVP gate can be driven */
#define PATH_CTRL_SWITCH_OVPGATE	0
#define PATH_CTRL_SWITCH_WPCGATE	1

enum path_ctrl_scheme_type {
	PATH_CTRL_SCHEME_GPIO,
	PATH_CTRL_SCHEME_PMIC_REG,
	PATH_CTRL_SCHEME_CP_CHIP,
};

enum path_ctrl_attr {
	PATH_CTRL_ATTR_USB_IN,
	PATH_CTRL_ATTR_WLS_IN,
	PATH_CTRL_ATTR_WLS_REV,
	PATH_CTRL_ATTR_OTG_IN,
	PATH_CTRL_ATTR_WLS_VDD,
	PATH_CTRL_ATTR_CONTROL_VALUE,
};

struct mca_path_control;

struct path_ctrl_scheme {
	int switch_id;
	int type;
	int gpio;
	u32 cp_role;
	int (*set)(struct mca_path_control *info, struct path_ctrl_scheme *scheme, bool en);
};

struct path_ctrl_gate {
	int id;
	int enable;
};

/* boost[0]: OTG boost source, boost[1]: wireless reverse boost source */
struct path_ctrl_combo {
	int boost[PATH_CTRL_NR_BOOST];
	int num_gates;
	struct path_ctrl_gate *gates;
};

struct path_ctrl_condition {
	int value;
	int num_combos;
	struct path_ctrl_combo *combos;
};

struct mca_path_control {
	struct device *dev;
	/* serializes path value updates and gate switching */
	struct mutex lock;
	struct delayed_work status_work;
	int value;
	int otg_boost_src;
	int wls_rev_boost_default;
	int otg_boost_sts;
	int usb_online;
	int wls_online;
	bool wls_rev_en;
	int gate_status[PATH_CTRL_MAX_SWITCH];
	struct path_ctrl_scheme scheme[PATH_CTRL_MAX_SWITCH];
	struct path_ctrl_condition cond[PATH_CTRL_MAX_CONDITION];
};

extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int row_len) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **out) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_otg_boost_src(int role, int *src) __weak;
extern int platform_class_buckchg_ops_get_otg_boost_enable_status(int role, int *sts) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_cp_enable_ovpgate(int role, bool en) __weak;
extern int mca_wireless_rev_get_rev_boost_default(int *src) __weak;
extern int mca_wireless_rev_get_reverse_chg(bool *en) __weak;

static int mca_path_control_gpio_set(struct mca_path_control *info,
				     struct path_ctrl_scheme *scheme, bool en)
{
	int ret;

	ret = gpio_direction_output(scheme->gpio, en);
	if (ret)
		mca_log_err("set direction for enable-gate-gpio[%d] failed\n", scheme->gpio);

	mca_log_info("enable-gate-gpio[%d] val is :%d\n", scheme->gpio,
		     gpio_get_value(scheme->gpio));

	return ret;
}

static int mca_path_control_cp_chip_set(struct mca_path_control *info,
					struct path_ctrl_scheme *scheme, bool en)
{
	switch (scheme->switch_id) {
	case PATH_CTRL_SWITCH_OVPGATE:
		mca_log_info("set ovpgate: %d\n", en);
		platform_class_cp_enable_ovpgate(scheme->cp_role, en);
		break;
	case PATH_CTRL_SWITCH_WPCGATE:
		mca_log_info("set wpcgate: %d\n", en);
		break;
	default:
		mca_log_err("this switch cp cannot control, exit\n");
		break;
	}

	return 0;
}

static int mca_path_control_handle(struct mca_path_control *info, int value)
{
	struct path_ctrl_condition *cond = NULL;
	struct path_ctrl_combo *combo = NULL;
	int i;

	for (i = 0; i < PATH_CTRL_MAX_CONDITION; i++) {
		if (info->cond[i].value == value) {
			cond = &info->cond[i];
			break;
		}
	}
	if (!cond) {
		mca_log_err("condition %d does not exist\n", value);
		return -EINVAL;
	}

	mca_log_info("condition is %d\n", value);

	for (i = 0; i < cond->num_combos; i++) {
		struct path_ctrl_combo *c = &cond->combos[i];

		if ((c->boost[0] == PATH_CTRL_ANY_BOOST || c->boost[0] == info->otg_boost_src) &&
		    (c->boost[1] == PATH_CTRL_ANY_BOOST ||
		     c->boost[1] == info->wls_rev_boost_default)) {
			combo = c;
			break;
		}
	}
	if (!combo) {
		mca_log_err("this boost combination does not exist\n");
		return -EINVAL;
	}

	mca_log_info("boost combination index is %d\n", i);

	for (i = 0; i < combo->num_gates; i++) {
		struct path_ctrl_gate *gate = &combo->gates[i];
		struct path_ctrl_scheme *scheme;

		mca_log_info("gate[%d] ready to enable[%d]\n", gate->id, gate->enable);

		if (gate->id < 0 || gate->id >= PATH_CTRL_MAX_SWITCH ||
		    info->gate_status[gate->id] == gate->enable)
			continue;

		scheme = &info->scheme[gate->id];
		if (!scheme->set)
			continue;

		scheme->set(info, scheme, gate->enable);
		info->gate_status[gate->id] = gate->enable;
	}

	return 0;
}

static int mca_path_control_enable_gate(struct mca_path_control *info, int src, bool en)
{
	int ret;

	mca_log_info("src: %d, enable: %d\n", src, en);

	mutex_lock(&info->lock);
	if (en)
		info->value |= src;
	else
		info->value &= ~src;
	mca_log_info("path's value is %d\n", info->value);
	ret = mca_path_control_handle(info, info->value);
	mutex_unlock(&info->lock);

	return ret;
}

static void mca_path_control_update_status_work(struct work_struct *work)
{
	struct mca_path_control *info = container_of(to_delayed_work(work),
						     struct mca_path_control, status_work);
	int value;

	mca_log_info("update condition status work\n");

	platform_class_buckchg_ops_get_otg_boost_src(0, &info->otg_boost_src);
	mca_wireless_rev_get_rev_boost_default(&info->wls_rev_boost_default);
	mca_log_info("otg_boost_src is %d, wls_rev_boost_default is %d\n",
		     info->otg_boost_src, info->wls_rev_boost_default);

	platform_class_buckchg_ops_get_online(0, &info->usb_online);
	platform_class_buckchg_ops_get_otg_boost_enable_status(0, &info->otg_boost_sts);
	platform_class_wireless_is_present(0, &info->wls_online);
	mca_wireless_rev_get_reverse_chg(&info->wls_rev_en);
	mca_log_info("usb_online: %d, wireless_online: %d, otg_boost_enable_sts: %d, wireless_rev_en: %d\n",
		     info->usb_online, info->wls_online, info->otg_boost_sts, info->wls_rev_en);

	value = 0;
	if (info->usb_online)
		value |= PATH_CTRL_USB_IN;
	if (info->wls_online)
		value |= PATH_CTRL_WLS_IN;
	if (info->wls_rev_en)
		value |= PATH_CTRL_WLS_REV;
	/* boost enable status 1 and 2: OTG boost on */
	if (info->otg_boost_sts == 1 || info->otg_boost_sts == 2)
		value |= PATH_CTRL_OTG_IN;

	mutex_lock(&info->lock);
	info->value = (info->value & ~PATH_CTRL_PATH_MASK) | value;
	mutex_unlock(&info->lock);
}

static int mca_path_control_parse_switch(struct mca_path_control *info, struct device_node *np,
					 struct path_ctrl_scheme *scheme, const char *prop)
{
	switch (scheme->type) {
	case PATH_CTRL_SCHEME_CP_CHIP:
		mca_parse_dts_u32(np, prop, &scheme->cp_role, 0);
		scheme->set = mca_path_control_cp_chip_set;
		return 0;
	case PATH_CTRL_SCHEME_GPIO:
		scheme->gpio = of_get_named_gpio(np, prop, 0);
		if (scheme->gpio < 0) {
			mca_log_err("failed to parse gpio_scheme\n");
			return -EINVAL;
		}
		if (devm_gpio_request_one(info->dev, scheme->gpio, GPIOF_OUT_INIT_LOW,
					  "path_control_gate")) {
			mca_log_err("request enable-gate-gpio[%d] failed\n", scheme->gpio);
			return -EINVAL;
		}
		scheme->set = mca_path_control_gpio_set;
		return 0;
	default:
		/* register controlled gates are not driven */
		return 0;
	}
}

static int mca_path_control_parse_scheme(struct mca_path_control *info, struct device_node *np)
{
	struct path_ctrl_scheme *scheme;
	const char *str;
	int count, i, ret = 0;

	count = mca_parse_dts_count_strings(np, "control_scheme", PATH_CTRL_MAX_SWITCH,
					    PATH_CTRL_SCHEME_COLS);
	if (count < 0 || count > PATH_CTRL_MAX_SWITCH * PATH_CTRL_SCHEME_COLS) {
		mca_log_err("parse control_scheme failed\n");
		return -EINVAL;
	}

	for (i = 0; i < count; i++) {
		scheme = &info->scheme[i / PATH_CTRL_SCHEME_COLS];
		if (mca_parse_dts_string_index(np, "control_scheme", i, &str))
			return -EINVAL;

		mca_log_debug("[%d]control scheme %s\n", i, str);

		switch (i % PATH_CTRL_SCHEME_COLS) {
		case 0:
			if (kstrtoint(str, 10, &scheme->switch_id))
				return -EINVAL;
			break;
		case 1:
			if (kstrtoint(str, 10, &scheme->type))
				return -EINVAL;
			break;
		default:
			if (!strcmp(str, "null"))
				break;
			if (mca_path_control_parse_switch(info, np, scheme, str))
				ret = -EINVAL;
			break;
		}
	}

	return ret;
}

static int mca_path_control_parse_gates(struct mca_path_control *info, struct device_node *np,
					struct path_ctrl_combo *combo, const char *prop)
{
	struct path_ctrl_gate *gate;
	const char *str;
	int count, i;

	if (!strcmp(prop, "null")) {
		mca_log_info("no need parse process_action para\n");
		return 0;
	}

	count = mca_parse_dts_count_strings(np, prop, PATH_CTRL_MAX_SWITCH, PATH_CTRL_GATE_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed\n", prop);
		return -EINVAL;
	}

	combo->num_gates = count / PATH_CTRL_GATE_COLS;
	combo->gates = devm_kcalloc(info->dev, combo->num_gates, sizeof(*combo->gates),
				    GFP_KERNEL);
	if (!combo->gates)
		return -ENOMEM;

	for (i = 0; i < combo->num_gates * PATH_CTRL_GATE_COLS; i++) {
		gate = &combo->gates[i / PATH_CTRL_GATE_COLS];
		if (mca_parse_dts_string_index(np, prop, i, &str))
			return -EINVAL;

		mca_log_debug("[%d]control_gate_para %s\n", i, str);

		if (kstrtoint(str, 10, (i & 1) ? &gate->enable : &gate->id))
			return -EINVAL;
	}

	return 0;
}

/* A combination row: boost index, boost source, boost index, boost source, gate list. */
static int mca_path_control_parse_combos(struct mca_path_control *info, struct device_node *np,
					 struct path_ctrl_condition *cond, const char *prop)
{
	struct path_ctrl_combo *combo;
	const char *str;
	int count, i, idx = 0, ret;

	if (!strcmp(prop, "null")) {
		mca_log_info("no need parse process para\n");
		return 0;
	}

	count = mca_parse_dts_count_strings(np, prop, PATH_CTRL_MAX_CONDITION,
					    PATH_CTRL_COMBO_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed\n", prop);
		return -EINVAL;
	}

	cond->num_combos = count / PATH_CTRL_COMBO_COLS;
	cond->combos = devm_kcalloc(info->dev, cond->num_combos, sizeof(*cond->combos),
				    GFP_KERNEL);
	if (!cond->combos)
		return -ENOMEM;

	for (i = 0; i < cond->num_combos * PATH_CTRL_COMBO_COLS; i++) {
		combo = &cond->combos[i / PATH_CTRL_COMBO_COLS];
		if (mca_parse_dts_string_index(np, prop, i, &str))
			return -EINVAL;

		mca_log_debug("[%d]process para %s\n", i, str);

		switch (i % PATH_CTRL_COMBO_COLS) {
		case 0:
		case 2:
			if (kstrtoint(str, 10, &idx) || idx < 0 || idx >= PATH_CTRL_NR_BOOST)
				return -EINVAL;
			break;
		case 1:
		case 3:
			if (kstrtoint(str, 10, &combo->boost[idx]))
				return -EINVAL;
			break;
		default:
			ret = mca_path_control_parse_gates(info, np, combo, str);
			if (ret)
				return ret;
			break;
		}
	}

	return 0;
}

static int mca_path_control_parse_condition(struct mca_path_control *info,
					    struct device_node *np)
{
	struct path_ctrl_condition *cond;
	const char *str;
	int count, i, ret;

	count = mca_parse_dts_count_strings(np, "path_condition", PATH_CTRL_MAX_CONDITION,
					    PATH_CTRL_CONDITION_COLS);
	if (count < 0 || count > PATH_CTRL_MAX_CONDITION * PATH_CTRL_CONDITION_COLS) {
		mca_log_err("parse path_condition failed\n");
		return -EINVAL;
	}

	for (i = 0; i < count; i++) {
		cond = &info->cond[i / PATH_CTRL_CONDITION_COLS];
		if (mca_parse_dts_string_index(np, "path_condition", i, &str))
			return -EINVAL;

		mca_log_debug("[%d]path condition %s\n", i, str);

		if (i & 1) {
			ret = mca_path_control_parse_combos(info, np, cond, str);
			if (ret)
				return ret;
		} else if (kstrtoint(str, 10, &cond->value)) {
			return -EINVAL;
		}
	}

	return 0;
}

static ssize_t path_control_sysfs_show(struct device *dev, struct device_attribute *attr,
				       char *buf);
static ssize_t path_control_sysfs_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count);

static struct mca_sysfs_attr_info path_control_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_USB_IN, usb_in),
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_WLS_IN, wls_in),
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_WLS_REV, wls_rev),
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_OTG_IN, otg_in),
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_WLS_VDD, wls_vdd),
	mca_sysfs_attr_rw(path_control_sysfs, 0664, PATH_CTRL_ATTR_CONTROL_VALUE, control_value),
};

static struct attribute *path_control_sysfs_attrs[ARRAY_SIZE(path_control_sysfs_field_tbl) + 1];

static const struct attribute_group path_control_sysfs_attr_group = {
	.attrs = path_control_sysfs_attrs,
};

static ssize_t path_control_sysfs_show(struct device *dev, struct device_attribute *attr,
				       char *buf)
{
	struct mca_path_control *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, path_control_sysfs_field_tbl,
					  ARRAY_SIZE(path_control_sysfs_field_tbl));
	if (!attr_info || !info)
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case PATH_CTRL_ATTR_USB_IN:
	case PATH_CTRL_ATTR_WLS_IN:
	case PATH_CTRL_ATTR_WLS_REV:
	case PATH_CTRL_ATTR_OTG_IN:
	case PATH_CTRL_ATTR_WLS_VDD:
		return sysfs_emit(buf, "%d\n", info->value & (1 << attr_info->sysfs_attr_name));
	case PATH_CTRL_ATTR_CONTROL_VALUE:
		return sysfs_emit(buf, "%d\n", info->value);
	default:
		return 0;
	}
}

static ssize_t path_control_sysfs_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct mca_path_control *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, path_control_sysfs_field_tbl,
					  ARRAY_SIZE(path_control_sysfs_field_tbl));
	if (!attr_info || !info)
		return -EINVAL;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case PATH_CTRL_ATTR_USB_IN:
	case PATH_CTRL_ATTR_WLS_IN:
	case PATH_CTRL_ATTR_WLS_REV:
	case PATH_CTRL_ATTR_OTG_IN:
	case PATH_CTRL_ATTR_WLS_VDD:
		mca_path_control_enable_gate(info, BIT(attr_info->sysfs_attr_name), val);
		break;
	case PATH_CTRL_ATTR_CONTROL_VALUE:
		mutex_lock(&info->lock);
		mca_path_control_handle(info, val);
		mutex_unlock(&info->lock);
		break;
	default:
		break;
	}

	mca_log_info("set %d, enable = %d\n", attr_info->sysfs_attr_name, val);

	return count;
}

static int mca_path_control_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct mca_path_control *info;
	struct device_node *np = pdev->dev.of_node;
	int ret;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	mutex_init(&info->lock);

	ret = mca_path_control_parse_scheme(info, np);
	if (!ret)
		ret = mca_path_control_parse_condition(info, np);
	if (ret) {
		mca_log_err("parse dts failed\n");
		return ret;
	}

	INIT_DELAYED_WORK(&info->status_work, mca_path_control_update_status_work);
	schedule_delayed_work(&info->status_work, msecs_to_jiffies(PATH_CTRL_STATUS_DELAY_MS));

	mca_sysfs_init_attrs(path_control_sysfs_attrs, path_control_sysfs_field_tbl,
			     ARRAY_SIZE(path_control_sysfs_field_tbl));
	ret = mca_sysfs_create_link_group("hw_monitor", "path_control", info->dev,
					  &path_control_sysfs_attr_group);
	mca_log_err("probe %s\n", ret == -EPROBE_DEFER ? "Over probe cnt max" : "OK");
	if (ret)
		cancel_delayed_work_sync(&info->status_work);

	return ret;
}

static void mca_path_control_remove(struct platform_device *pdev)
{
	struct mca_path_control *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->status_work);
	mca_sysfs_remove_link_group("hw_monitor", "path_control", info->dev,
				    &path_control_sysfs_attr_group);
}

static const struct of_device_id mca_path_control_match_table[] = {
	{ .compatible = "mca,path_control" },
	{ }
};
MODULE_DEVICE_TABLE(of, mca_path_control_match_table);

static struct platform_driver mca_path_control_driver = {
	.driver = {
		.name = "mca_path_control",
		.of_match_table = mca_path_control_match_table,
	},
	.probe = mca_path_control_probe,
	.remove = mca_path_control_remove,
};
module_platform_driver(mca_path_control_driver);

MODULE_DESCRIPTION("MCA Path Control");
MODULE_AUTHOR("wuliyang@xiaomi.com");
MODULE_LICENSE("GPL");
