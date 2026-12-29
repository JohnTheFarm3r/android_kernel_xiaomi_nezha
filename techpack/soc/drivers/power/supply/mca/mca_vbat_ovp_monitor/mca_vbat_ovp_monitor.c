// SPDX-License-Identifier: GPL-2.0-only
/*
 * Software battery over-voltage protection. While a charger is connected the battery voltage is
 * compared against a threshold that depends on fast charge mode and region, and the result is
 * reported to the charging strategy through the mca event chain.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_vbat_ovp_mon"

#define MCA_EVENT_TYPE_HW_MONITOR	4
#define MCA_EVENT_VBAT_OVP_CHANGE	45

#define VBAT_OVP_FAKE_TRIGGER_MV	4600
/* deci-degC: above this the fuel gauge strategy handles charging itself */
#define VBAT_OVP_MAX_TEMP		479
#define VBAT_OVP_CHECK_MS		60000
#define VBAT_OVP_TRIGGERED_CHECK_MS	10000

struct mca_hwid {
	u32 rsvd;
	u32 country_version;
};

extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;

enum vbat_ovp_attr {
	VBAT_OVP_FAKE_VBAT_FOR_DEBUG,
	VBAT_OVP_FAKE_VBAT_OVERRIDE,
};

struct mca_vbat_ovp_mon {
	struct device *dev;
	struct delayed_work monitor_work;
	u32 th_ffc;
	u32 th_normal;
	u32 th_ffc_dt;
	u32 th_normal_dt;
	u32 th_ffc_gl;
	u32 th_normal_gl;
	u32 hys;
	u32 recharge_delta;
	int fake_vbat_for_debug;
	int fake_vbat_override;
	u32 fg_type;
	int fake_vbat_ovp;
	int vbat_ovp_status;
	bool triggered;
	bool support_global_fv;
};

static bool mca_vbat_ovp_check(struct mca_vbat_ovp_mon *mon)
{
	int temp = 0, vbat = 0, usb_online = 0, wls_present = 0;
	int threshold;

	if (mon->fg_type > 0)
		return false;

	strategy_class_fg_ops_get_temperature(&temp);
	if (temp > VBAT_OVP_MAX_TEMP)
		return false;

	strategy_class_fg_ops_get_voltage(&vbat);
	if (platform_class_buckchg_ops_get_online(0, &usb_online) |
	    platform_class_wireless_is_present(0, &wls_present))
		return false;
	if (!usb_online && !wls_present)
		return false;

	threshold = strategy_class_fg_get_fastcharge() ? mon->th_ffc : mon->th_normal;
	if (mon->fake_vbat_override > 0)
		vbat = mon->fake_vbat_override;

	if (!mon->triggered) {
		if (vbat > threshold + mon->hys) {
			mon->triggered = true;
			mca_log_err("vbat ovp triggered: vbat_ovp_triggered = %d\n", 1);
		}
	} else if (vbat <= threshold - (int)mon->recharge_delta) {
		mon->triggered = false;
		mca_log_info("vbat ovp cleared: vbat_ovp_triggered = %d\n", 0);
	}

	return mon->triggered;
}

static void mca_vbat_ovp_monitor_workfunc(struct work_struct *work)
{
	struct mca_vbat_ovp_mon *mon = container_of(to_delayed_work(work),
						    struct mca_vbat_ovp_mon, monitor_work);
	int fake_ovp = mon->fake_vbat_for_debug > VBAT_OVP_FAKE_TRIGGER_MV;
	unsigned int delay = VBAT_OVP_CHECK_MS;
	int status;

	if (mon->fake_vbat_ovp != fake_ovp) {
		mon->fake_vbat_ovp = fake_ovp;
		mca_log_err("fake_vbat_ovp = %d\n", fake_ovp);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_MONITOR, MCA_EVENT_VBAT_OVP_CHANGE,
				       &mon->fake_vbat_ovp);
		goto requeue;
	}

	status = mca_vbat_ovp_check(mon);
	if (mon->vbat_ovp_status != status) {
		mon->vbat_ovp_status = status;
		mca_event_block_notify(MCA_EVENT_TYPE_HW_MONITOR, MCA_EVENT_VBAT_OVP_CHANGE,
				       &mon->vbat_ovp_status);
	}
	if (status)
		delay = VBAT_OVP_TRIGGERED_CHECK_MS;

requeue:
	schedule_delayed_work(&mon->monitor_work, msecs_to_jiffies(delay));
}

static ssize_t vbat_ovp_sysfs_show(struct device *dev, struct device_attribute *attr,
				   char *buf);
static ssize_t vbat_ovp_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count);

static struct mca_sysfs_attr_info vbat_ovp_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(vbat_ovp_sysfs, 0664, VBAT_OVP_FAKE_VBAT_FOR_DEBUG, fake_vbat_for_debug),
	mca_sysfs_attr_rw(vbat_ovp_sysfs, 0664, VBAT_OVP_FAKE_VBAT_OVERRIDE, fake_vbat_override),
};

static struct attribute *vbat_ovp_sysfs_attrs[ARRAY_SIZE(vbat_ovp_sysfs_field_tbl) + 1];

static const struct attribute_group vbat_ovp_sysfs_attr_group = {
	.attrs = vbat_ovp_sysfs_attrs,
};

static ssize_t vbat_ovp_sysfs_show(struct device *dev, struct device_attribute *attr,
				   char *buf)
{
	struct mca_vbat_ovp_mon *mon = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;

	info = mca_sysfs_lookup_attr(attr->attr.name, vbat_ovp_sysfs_field_tbl,
				     ARRAY_SIZE(vbat_ovp_sysfs_field_tbl));
	if (!info)
		return -EINVAL;
	if (!mon) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -EINVAL;
	}

	switch (info->sysfs_attr_name) {
	case VBAT_OVP_FAKE_VBAT_FOR_DEBUG:
		return sysfs_emit(buf, "%d\n", mon->fake_vbat_for_debug);
	case VBAT_OVP_FAKE_VBAT_OVERRIDE:
		return sysfs_emit(buf, "%d\n", mon->fake_vbat_override);
	default:
		return 0;
	}
}

static ssize_t vbat_ovp_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mca_vbat_ovp_mon *mon = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int val;

	info = mca_sysfs_lookup_attr(attr->attr.name, vbat_ovp_sysfs_field_tbl,
				     ARRAY_SIZE(vbat_ovp_sysfs_field_tbl));
	if (!info)
		return -EINVAL;
	if (!mon) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -EINVAL;
	}
	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case VBAT_OVP_FAKE_VBAT_FOR_DEBUG:
		mon->fake_vbat_for_debug = val;
		mca_log_err("set the %d fake vbat for debug = %d\n", info->sysfs_attr_name, val);
		break;
	case VBAT_OVP_FAKE_VBAT_OVERRIDE:
		mon->fake_vbat_override = val;
		mca_log_err("set the %d fake vbat override = %d\n", info->sysfs_attr_name, val);
		break;
	default:
		return count;
	}
	mod_delayed_work(system_wq, &mon->monitor_work, 0);

	return count;
}

static int mca_vbat_ovp_mon_parse_dt(struct mca_vbat_ovp_mon *mon, struct device_node *np)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int ret;

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -EINVAL;
	}

	mon->support_global_fv = of_property_read_bool(np, "support_global_fv");
	ret = mca_parse_dts_u32(np, "vbat_ovp_threshold_ffc", &mon->th_ffc_dt, 4580);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_threshold_normal", &mon->th_normal_dt, 4530);
	mca_parse_dts_u32(np, "vbat_ovp_threshold_ffc_gl", &mon->th_ffc_gl, 4530);
	mca_parse_dts_u32(np, "vbat_ovp_threshold_normal_gl", &mon->th_normal_gl, 4480);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_threshold_hys", &mon->hys, 15);
	ret |= mca_parse_dts_u32(np, "vbat_ovp_recharge_delta", &mon->recharge_delta, 50);
	ret |= mca_parse_dts_u32(np, "fg_type", &mon->fg_type, 0);

	if (hwid && mon->support_global_fv && hwid->country_version) {
		mon->th_ffc = mon->th_ffc_gl;
		mon->th_normal = mon->th_normal_gl;
	} else {
		mon->th_ffc = mon->th_ffc_dt;
		mon->th_normal = mon->th_normal_dt;
	}

	return ret ? -EINVAL : 0;
}

static int mca_vbat_ovp_mon_probe(struct platform_device *pdev)
{
	struct mca_vbat_ovp_mon *mon;
	int ret;

	mon = devm_kzalloc(&pdev->dev, sizeof(*mon), GFP_KERNEL);
	if (!mon)
		return -ENOMEM;

	mon->dev = &pdev->dev;
	platform_set_drvdata(pdev, mon);

	ret = mca_vbat_ovp_mon_parse_dt(mon, pdev->dev.of_node);
	if (ret) {
		mca_log_err("parse dt fail\n");
		return ret;
	}

	mon->fake_vbat_for_debug = -EINVAL;
	mon->fake_vbat_override = -EINVAL;
	INIT_DELAYED_WORK(&mon->monitor_work, mca_vbat_ovp_monitor_workfunc);
	schedule_delayed_work(&mon->monitor_work, msecs_to_jiffies(VBAT_OVP_CHECK_MS));

	mca_sysfs_init_attrs(vbat_ovp_sysfs_attrs, vbat_ovp_sysfs_field_tbl,
			     ARRAY_SIZE(vbat_ovp_sysfs_field_tbl));
	mca_sysfs_create_link_group("hw_monitor", "vbat_ovp", mon->dev,
				    &vbat_ovp_sysfs_attr_group);
	mca_log_err("probe success\n");

	return 0;
}

static void mca_vbat_ovp_mon_remove(struct platform_device *pdev)
{
	struct mca_vbat_ovp_mon *mon = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&mon->monitor_work);
	mca_sysfs_remove_link_group("hw_monitor", "vbat_ovp", mon->dev,
				    &vbat_ovp_sysfs_attr_group);
}

static int mca_vbat_ovp_mon_suspend(struct device *dev)
{
	struct mca_vbat_ovp_mon *mon = dev_get_drvdata(dev);
	bool ret = cancel_delayed_work_sync(&mon->monitor_work);

	mca_log_info("%s end, ret  =%d\n", __func__, ret);

	return 0;
}

static int mca_vbat_ovp_mon_resume(struct device *dev)
{
	struct mca_vbat_ovp_mon *mon = dev_get_drvdata(dev);

	mca_log_info("resume\n");
	schedule_delayed_work(&mon->monitor_work, msecs_to_jiffies(VBAT_OVP_CHECK_MS));

	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(mca_vbat_ovp_mon_pm_ops, mca_vbat_ovp_mon_suspend,
				mca_vbat_ovp_mon_resume);

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,vbat_ovp_monitor" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver mca_vbat_ovp_mon_driver = {
	.driver = {
		.name = "mca_vbat_ovp_monitor",
		.of_match_table = match_table,
		.pm = pm_sleep_ptr(&mca_vbat_ovp_mon_pm_ops),
	},
	.probe = mca_vbat_ovp_mon_probe,
	.remove = mca_vbat_ovp_mon_remove,
};
module_platform_driver(mca_vbat_ovp_mon_driver);

MODULE_DESCRIPTION("battery ovp software protection");
MODULE_AUTHOR("jiangfei1@xiaomi.com");
MODULE_LICENSE("GPL v2");
