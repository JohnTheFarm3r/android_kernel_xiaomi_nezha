// SPDX-License-Identifier: GPL-2.0-only
/*
 * Battery missing detection: checks the two battery connectors (BTB) through
 * an ADC channel, a GPIO or the fuel gauge while a charger is present, and
 * reports a missing battery and a fake battery to the mca charging stack.
 */
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/iio/consumer.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_bmd"

#define BTB_NUM				2

#define BMD_SCHEME_ADC			0
#define BMD_SCHEME_GPIO			1
#define BMD_SCHEME_NONE			2
#define BMD_SCHEME_FG			3

/* a connected BTB pulls the ADC voltage outside this window, mV */
#define BTB_ADC_MISSING_MIN		1700
#define BTB_ADC_MISSING_MAX		1900

#define FG_TYPE_DUAL			1

#define HARDWARE_PROJECT_Q200		3

#define BMD_STRATEGY_TYPE		9

#define BMD_EVENT_USB_DISCONNECT	0
#define BMD_EVENT_USB_CONNECT		1
#define BMD_EVENT_WLS_DISCONNECT	2
#define BMD_EVENT_WLS_CONNECT		3

#define MCA_EVENT_TYPE_CHARGE		2
#define MCA_EVENT_CHARGE_FAKE_BATT	20
#define MCA_EVENT_TYPE_BATTERY		4
#define MCA_EVENT_BATT_MISSING		38

#define MIEVENT_BATT_MISSING		24
#define MIEVENT_DUAL_BATT_MISSING	29

#define BMD_MONITOR_INTERVAL_MS		2000
#define BMD_HW_RETRY_INTERVAL_MS	100
#define BMD_HW_RETRY_MAX		3
/* fuel gauge and connector state settle within the first five minutes */
#define BMD_BOOT_REPORT_DELAY_NS	(300 * NSEC_PER_SEC)

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
	u32 major_version;
	u32 minor_version;
	u32 build_version;
};

struct mca_bmd_btb {
	int scheme;
	struct iio_channel *chan;
	int gpio;
	bool cfg_failed;
};

struct mca_bmd_dev {
	struct device *dev;
	struct mca_bmd_btb btb[BTB_NUM];
	struct delayed_work monitor_work;
	struct delayed_work hw_resource_work;
	bool btb_online[BTB_NUM];
	bool batt_missing;
	int fake_batt;
	int fg_type;
	int monitor_en;
	int usb_online;
	int wls_online;
	bool force_notify;
	u32 missing_time;
	u32 missing_count;
	int missing_history_set;
};

static_assert(offsetof(struct mca_bmd_dev, btb[1].cfg_failed) == 0x34);
static_assert(offsetof(struct mca_bmd_dev, monitor_work) == 0x38);
static_assert(offsetof(struct mca_bmd_dev, hw_resource_work) == 0xa0);
static_assert(offsetof(struct mca_bmd_dev, btb_online) == 0x108);
static_assert(offsetof(struct mca_bmd_dev, batt_missing) == 0x10a);
static_assert(offsetof(struct mca_bmd_dev, fake_batt) == 0x10c);
static_assert(offsetof(struct mca_bmd_dev, fg_type) == 0x110);
static_assert(offsetof(struct mca_bmd_dev, monitor_en) == 0x114);
static_assert(offsetof(struct mca_bmd_dev, wls_online) == 0x11c);
static_assert(offsetof(struct mca_bmd_dev, force_notify) == 0x120);
static_assert(offsetof(struct mca_bmd_dev, missing_time) == 0x124);
static_assert(offsetof(struct mca_bmd_dev, missing_history_set) == 0x12c);
static_assert(sizeof(struct mca_bmd_dev) == 0x130);

enum btb_sysfs_attr {
	BTB_MASTER_STATUS,
	BTB_SLAVE_STATUS,
	BTB_MISSING_STATUS,
	BATT_MISSING_HISTORY,
};

extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_strategy_ops_register(int type,
				     int (*process_event)(int event, int value, void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_charge_mievent_report(int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int state, int id) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int strategy_class_fg_is_chip_ok(void) __weak;
extern int strategy_class_fg_dual_is_chip_ok(int idx) __weak;
extern int charger_partition_write_batt_missing_time(u32 time) __weak;
extern int charger_partition_write_batt_missing_count(u32 count) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;

static struct mca_bmd_dev *g_bmd_dev;

static bool mca_bmd_is_q200_slave(struct mca_hwid *hwid)
{
	return hwid && hwid->platform_version == HARDWARE_PROJECT_Q200 && !hwid->build_version;
}

static bool mca_bmd_get_btb_status(struct mca_bmd_dev *info, u32 idx)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	struct mca_bmd_btb *btb;
	int val = 0;

	if (!info) {
		mca_log_err("null pointer\n");
		return true;
	}

	btb = &info->btb[idx];
	if (btb->cfg_failed) {
		mca_log_info("cfg failed\n");
		return false;
	}

	switch (btb->scheme) {
	case BMD_SCHEME_ADC:
		if (IS_ERR_OR_NULL(btb->chan) || iio_read_channel_processed(btb->chan, &val) < 0) {
			mca_log_err("Error in reading btb_adc_voltage channel\n");
			return false;
		}
		return !(val > BTB_ADC_MISSING_MIN && val < BTB_ADC_MISSING_MAX);
	case BMD_SCHEME_GPIO:
		if (mca_bmd_is_q200_slave(hwid)) {
			mca_log_info("Q200 slave btb bypass\n");
			return true;
		}
		return !gpiod_get_raw_value(gpio_to_desc(btb->gpio));
	case BMD_SCHEME_FG:
		if (info->fg_type == FG_TYPE_DUAL)
			return strategy_class_fg_dual_is_chip_ok(idx) > 0;
		return strategy_class_fg_is_chip_ok() > 0;
	default:
		return false;
	}
}

bool mca_bmd_is_batt_missing(void)
{
	if (!g_bmd_dev)
		return false;

	return g_bmd_dev->batt_missing;
}
EXPORT_SYMBOL(mca_bmd_is_batt_missing);

void mca_bmd_force_detection(void)
{
	struct mca_bmd_dev *info = g_bmd_dev;

	if (!info)
		return;

	info->force_notify = true;
	cancel_delayed_work_sync(&info->monitor_work);
	queue_delayed_work(system_wq, &info->monitor_work, 0);
}
EXPORT_SYMBOL(mca_bmd_force_detection);

static void mca_bmd_report_missing(struct mca_bmd_dev *info)
{
	int val;

	if (info->fg_type == FG_TYPE_DUAL) {
		val = info->btb_online[0];
		mca_charge_mievent_report(MIEVENT_DUAL_BATT_MISSING, &val, 1);
	} else {
		mca_charge_mievent_report(MIEVENT_BATT_MISSING, NULL, 0);
	}
}

static void mca_bmd_monitor_workfunc(struct work_struct *work)
{
	static bool checked;
	struct mca_bmd_dev *info = container_of(to_delayed_work(work), struct mca_bmd_dev,
						monitor_work);
	struct mca_hwid *hwid = mca_get_hwid_info();
	bool boot_done = true, first_report = false;
	bool missing, changed;
	int fake;

	if (!checked) {
		if (ktime_get_coarse_boottime() >= BMD_BOOT_REPORT_DELAY_NS) {
			first_report = true;
			checked = true;
		} else {
			boot_done = false;
		}
	}

	info->btb_online[0] = mca_bmd_get_btb_status(info, 0);
	info->btb_online[1] = mca_bmd_get_btb_status(info, 1);
	mca_log_info("btb_online[0]: %d, btb_online[1]: %d\n",
		     info->btb_online[0], info->btb_online[1]);

	missing = !(info->btb_online[0] && info->btb_online[1]);
	changed = info->batt_missing != missing;
	if (changed) {
		info->batt_missing = missing;
		if (boot_done && missing)
			mca_bmd_report_missing(info);
		else
			mca_charge_mievent_set_state(1, info->fg_type == FG_TYPE_DUAL ?
						     MIEVENT_DUAL_BATT_MISSING :
						     MIEVENT_BATT_MISSING);
	} else if (first_report && missing) {
		mca_bmd_report_missing(info);
	}

	if (changed || info->force_notify) {
		info->force_notify = false;
		mca_log_err("batt_missing_changed: %d, force_notify: %d\n",
			    changed, info->force_notify);
		mca_event_block_notify(MCA_EVENT_TYPE_BATTERY, MCA_EVENT_BATT_MISSING,
				       &info->batt_missing);
	}

	if (info->fg_type == FG_TYPE_DUAL)
		fake = !(info->btb_online[0] && info->btb_online[1]);
	else if (mca_bmd_is_q200_slave(hwid) && !info->btb_online[0])
		fake = 1;
	else
		fake = !(info->btb_online[0] || info->btb_online[1]);

	if (info->fake_batt != fake) {
		info->fake_batt = fake;
		mca_log_err("fake_batt = %d\n", fake);
		mca_event_block_notify(MCA_EVENT_TYPE_CHARGE, MCA_EVENT_CHARGE_FAKE_BATT,
				       &info->fake_batt);
	}

	if (info->monitor_en)
		queue_delayed_work(system_wq, &info->monitor_work,
				   msecs_to_jiffies(BMD_MONITOR_INTERVAL_MS));
}

static int mca_bmd_process_event(int event, int value, void *data)
{
	struct mca_bmd_dev *info = data;
	int enable;

	if (!info) {
		mca_log_err("%s: info is null", __func__);
		return -1;
	}

	switch (event) {
	case BMD_EVENT_USB_DISCONNECT:
		info->usb_online = 0;
		break;
	case BMD_EVENT_USB_CONNECT:
		info->usb_online = 1;
		break;
	case BMD_EVENT_WLS_DISCONNECT:
		info->wls_online = 0;
		break;
	case BMD_EVENT_WLS_CONNECT:
		info->wls_online = 1;
		break;
	default:
		break;
	}

	enable = info->usb_online || info->wls_online;
	if (info->monitor_en == enable)
		return 0;

	info->monitor_en = enable;
	cancel_delayed_work_sync(&info->monitor_work);
	if (enable)
		queue_delayed_work(system_wq, &info->monitor_work, 0);

	return 0;
}

static ssize_t btb_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t btb_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count);

static struct mca_sysfs_attr_info btb_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(btb_sysfs, 0440, BTB_MASTER_STATUS, btb_master_status),
	mca_sysfs_attr_ro(btb_sysfs, 0440, BTB_SLAVE_STATUS, btb_slave_status),
	mca_sysfs_attr_ro(btb_sysfs, 0440, BTB_MISSING_STATUS, btb_missing_status),
	mca_sysfs_attr_rw(btb_sysfs, 0664, BATT_MISSING_HISTORY, batt_missing_history),
};

static struct attribute *btb_sysfs_attrs[ARRAY_SIZE(btb_sysfs_field_tbl) + 1];

static const struct attribute_group btb_sysfs_attr_group = {
	.attrs = btb_sysfs_attrs,
};

static ssize_t btb_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_bmd_dev *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, btb_sysfs_field_tbl,
					  ARRAY_SIZE(btb_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case BTB_MASTER_STATUS:
		return scnprintf(buf, PAGE_SIZE, "%d\n", mca_bmd_get_btb_status(info, 0));
	case BTB_SLAVE_STATUS:
		return scnprintf(buf, PAGE_SIZE, "%d\n", mca_bmd_get_btb_status(info, 1));
	case BTB_MISSING_STATUS:
		return scnprintf(buf, PAGE_SIZE, "%d\n", info->batt_missing);
	case BATT_MISSING_HISTORY:
		return scnprintf(buf, PAGE_SIZE, "time=%02d-%02d-%02d %02d:%02d:%02d, count=%u\n",
				 0, 0, 0, 0, 0, 0, info->missing_count);
	default:
		return 0;
	}
}

static ssize_t btb_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct mca_bmd_dev *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, btb_sysfs_field_tbl,
					  ARRAY_SIZE(btb_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	if (attr_info->sysfs_attr_name != BATT_MISSING_HISTORY)
		return count;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	if (val == 1) {
		info->missing_history_set = 1;
	} else if (!val) {
		info->missing_time = 0;
		info->missing_count = 0;
		charger_partition_write_batt_missing_time(0);
		charger_partition_write_batt_missing_count(info->missing_count);
	}

	return count;
}

static void mca_bmd_request_hw_resource_work(struct work_struct *work)
{
	static int retry_count;
	struct mca_bmd_dev *info = container_of(to_delayed_work(work), struct mca_bmd_dev,
						hw_resource_work);
	struct device_node *np = info->dev->of_node;
	struct mca_bmd_btb *btb;
	bool retry = false;
	int i;

	for (i = 0; i < BTB_NUM; i++) {
		btb = &info->btb[i];
		if (!btb->cfg_failed || btb->scheme != BMD_SCHEME_GPIO)
			continue;

		btb->gpio = of_get_named_gpio(np, "btb_gpio", 0);
		if (btb->gpio < 0) {
			mca_log_err("failed to gpio is invalid %d\n", btb->gpio);
			btb->cfg_failed = true;
			retry = true;
			continue;
		}

		if (gpio_request(btb->gpio, "btb_gpio")) {
			btb->cfg_failed = true;
			retry = true;
			mca_log_err("unable to request btb_gpio gpio [%d]\n", btb->gpio);
			continue;
		}

		btb->cfg_failed = false;
		if (gpiod_direction_input(gpio_to_desc(btb->gpio)))
			mca_log_err("unable to set direction btb_gpio [%d]\n", btb->gpio);
	}

	if (retry && retry_count < BMD_HW_RETRY_MAX) {
		retry_count++;
		queue_delayed_work(system_wq, &info->hw_resource_work,
				   msecs_to_jiffies(BMD_HW_RETRY_INTERVAL_MS));
	}

	mca_log_err("retry bmd resource request %d\n", retry_count);
}

static int mca_bmd_parse_dt(struct mca_bmd_dev *info)
{
	struct device_node *np = info->dev->of_node;
	u32 scheme[BTB_NUM] = { 0 };
	struct mca_bmd_btb *btb;
	bool retry = false;
	int ret, i;

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -1;
	}

	ret = mca_parse_dts_u32_array(np, "btb_bmd_scheme", scheme, BTB_NUM);
	if (ret < 0) {
		mca_log_err("parse btb_bmd_scheme failed\n");
		return ret;
	}

	for (i = 0; i < BTB_NUM; i++) {
		btb = &info->btb[i];
		btb->scheme = scheme[i];
		switch (btb->scheme) {
		case BMD_SCHEME_ADC:
			btb->chan = devm_iio_channel_get(info->dev, "btb_adc");
			btb->cfg_failed = false;
			break;
		case BMD_SCHEME_GPIO:
			btb->gpio = of_get_named_gpio(np, "btb_gpio", 0);
			if (btb->gpio < 0) {
				mca_log_err("failed to gpio is invalid %d\n", btb->gpio);
				btb->cfg_failed = true;
				retry = true;
				break;
			}

			if (gpio_request(btb->gpio, "btb_gpio")) {
				btb->cfg_failed = true;
				retry = true;
				mca_log_err("unable to request btb_gpio gpio [%d]\n", btb->gpio);
				break;
			}

			btb->cfg_failed = false;
			if (gpiod_direction_input(gpio_to_desc(btb->gpio)))
				mca_log_err("unable to set direction btb_gpio [%d]\n", btb->gpio);
			break;
		case BMD_SCHEME_NONE:
		case BMD_SCHEME_FG:
			btb->cfg_failed = false;
			break;
		default:
			break;
		}
	}

	mca_parse_dts_u32(np, "fg_type", &info->fg_type, 0);

	if (retry)
		queue_delayed_work(system_wq, &info->hw_resource_work,
				   msecs_to_jiffies(BMD_HW_RETRY_INTERVAL_MS));

	return 0;
}

static int mca_bmd_probe(struct platform_device *pdev)
{
	struct mca_bmd_dev *info;
	int online = 0, present = 0;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	platform_set_drvdata(pdev, info);
	info->dev = &pdev->dev;
	INIT_DELAYED_WORK(&info->hw_resource_work, mca_bmd_request_hw_resource_work);

	if (mca_bmd_parse_dt(info)) {
		mca_log_err("parse dt faile\n");
		return -1;
	}

	mca_strategy_ops_register(BMD_STRATEGY_TYPE, mca_bmd_process_event, NULL, NULL, info);
	INIT_DELAYED_WORK(&info->monitor_work, mca_bmd_monitor_workfunc);
	info->batt_missing = false;

	mca_sysfs_init_attrs(btb_sysfs_attrs, btb_sysfs_field_tbl, ARRAY_SIZE(btb_sysfs_field_tbl));
	mca_sysfs_create_link_group("hw_monitor", "bmd", info->dev, &btb_sysfs_attr_group);

	platform_class_buckchg_ops_get_online(0, &online);
	platform_class_wireless_is_present(0, &present);
	if (online || present)
		queue_delayed_work(system_wq, &info->monitor_work,
				   msecs_to_jiffies(BMD_MONITOR_INTERVAL_MS));

	g_bmd_dev = info;
	mca_log_err("%s success\n", __func__);

	return 0;
}

static void mca_bmd_remove(struct platform_device *pdev)
{
}

static void mca_bmd_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,bmd" },
	{ }
};

static struct platform_driver mca_bmd_driver = {
	.driver = {
		.name = "mca_bmd",
		.of_match_table = match_table,
	},
	.probe = mca_bmd_probe,
	.remove = mca_bmd_remove,
	.shutdown = mca_bmd_shutdown,
};
module_platform_driver(mca_bmd_driver);

MODULE_DESCRIPTION("battery missing detection");
MODULE_AUTHOR("lvxiaofeng@xiaomi.com");
MODULE_LICENSE("GPL v2");
