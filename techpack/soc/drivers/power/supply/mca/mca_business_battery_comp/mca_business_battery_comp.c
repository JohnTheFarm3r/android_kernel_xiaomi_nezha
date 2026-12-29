// SPDX-License-Identifier: GPL-2.0-only
/*
 * Battery power supply. Reports the fuel gauge strategy readings as the
 * "battery" power supply and registers the battery thermal zones.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/thermal.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_business_battery"

#define MCA_EVENT_TYPE_BATTERY		2
#define MCA_EVENT_BATTERY_STS_CHANGE	19
#define MCA_EVENT_FAKE_POWER		20

#define MCA_CHARGE_LOG_BATTERY		2

/* fixed readings reported in fake power mode */
#define FAKE_VOLTAGE_UV			3700000
#define FAKE_CURRENT_UA			(-500000)
#define FAKE_CAPACITY			15
#define FAKE_TEMP			250

/* reported when the fuel gauge returns a capacity above 100 */
#define INVALID_CAPACITY		15
#define CHARGE_CONTROL_LIMIT_MAX	16

struct mca_votable;

struct mca_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type, struct notifier_block *nb) __weak;
extern int mca_log_charge_log_register(int type, struct mca_charge_log_ops *ops,
				       void *data) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern int platform_class_buckchg_ops_get_chg_type(int role, int *type) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_thermal_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_cyclecount(int *count) __weak;
extern int strategy_class_fg_ops_get_charging_done(bool *done) __weak;
extern int strategy_class_fg_get_health(int *health) __weak;
extern int strategy_class_fg_get_dc(int *dc) __weak;
extern int strategy_class_fg_get_comp_fcc(int *fcc) __weak;
extern int strategy_class_fg_get_comp_rm(int *rm) __weak;
extern int strategy_class_fg_get_model_name(const char **name) __weak;

struct business_battery_psy {
	struct device *dev;
	struct power_supply *usb_psy;
	struct power_supply *batt_psy;
	struct power_supply *wls_psy;
	struct mca_votable *input_suspend_votable;
	int fake_power;
};

struct mca_business_battery {
	struct device *dev;
	struct notifier_block nb;
	struct business_battery_psy *bp;
};

static const enum power_supply_property batt_psy_props[] = {
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_HEALTH,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_CHARGE_TYPE,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT,
	POWER_SUPPLY_PROP_CAPACITY_LEVEL,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT,
	POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT,
	POWER_SUPPLY_PROP_CHARGE_COUNTER,
	POWER_SUPPLY_PROP_TECHNOLOGY,
	POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CYCLE_COUNT,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW,
	POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_OCV,
};

static int get_prop_batt_capacity_level(struct business_battery_psy *bp,
					union power_supply_propval *val)
{
	union power_supply_propval cap = {};
	int ret;

	ret = power_supply_get_property(bp->batt_psy, POWER_SUPPLY_PROP_CAPACITY, &cap);
	if (!cap.intval) {
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_CRITICAL;
		mca_log_err("Trigger Android shutdown for CAPACITY_LEVEL_CRITICAL\n");
	} else if (cap.intval <= 20) {
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_LOW;
	} else if (cap.intval <= 80) {
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_NORMAL;
	} else if (cap.intval < 100) {
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_HIGH;
	} else if (cap.intval == 100) {
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_FULL;
	}

	return ret;
}

static int fake_batt_psy_get_prop(struct business_battery_psy *bp,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	int type = 0;

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		if (!bp->usb_psy) {
			bp->usb_psy = power_supply_get_by_name("usb");
			if (!bp->usb_psy) {
				val->intval = 0;
				return 0;
			}
		}
		power_supply_get_property(bp->usb_psy, POWER_SUPPLY_PROP_ONLINE, val);
		val->intval = val->intval ? POWER_SUPPLY_STATUS_CHARGING :
					    POWER_SUPPLY_STATUS_DISCHARGING;
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		platform_class_buckchg_ops_get_chg_type(0, &type);
		val->intval = type;
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		val->intval = FAKE_VOLTAGE_UV;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		val->intval = FAKE_CURRENT_UA;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		val->intval = FAKE_CAPACITY;
		break;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		val->intval = POWER_SUPPLY_CAPACITY_LEVEL_LOW;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		val->intval = FAKE_TEMP;
		break;
	default:
		mca_log_info("Get prop %d is not supported in battery\n", psp);
		break;
	}

	return 0;
}

static int batt_psy_get_status(struct business_battery_psy *bp,
			       union power_supply_propval *val)
{
	bool done = false;
	int ret;

	if (!bp->input_suspend_votable)
		bp->input_suspend_votable = mca_find_votable("input_suspend");
	if (bp->input_suspend_votable &&
	    mca_get_client_vote(bp->input_suspend_votable, "micharge")) {
		val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
		return 0;
	}

	ret = power_supply_get_property(bp->usb_psy, POWER_SUPPLY_PROP_ONLINE, val);
	strategy_class_fg_ops_get_charging_done(&done);
	if (!val->intval) {
		ret = power_supply_get_property(bp->wls_psy, POWER_SUPPLY_PROP_ONLINE, val);
		if (!val->intval) {
			val->intval = POWER_SUPPLY_STATUS_DISCHARGING;
			return ret;
		}
	}

	if (strategy_class_fg_ops_get_soc() == 100 && done)
		val->intval = POWER_SUPPLY_STATUS_FULL;
	else
		val->intval = POWER_SUPPLY_STATUS_CHARGING;

	return ret;
}

static int batt_psy_get_prop(struct power_supply *psy, enum power_supply_property psp,
			     union power_supply_propval *val)
{
	struct business_battery_psy *bp = power_supply_get_drvdata(psy);
	int ret = 0;
	int type = 0;
	int soc;

	if (!bp || !bp->batt_psy)
		return 0;

	if (bp->fake_power)
		return fake_batt_psy_get_prop(bp, psp, val);

	if (!bp->usb_psy) {
		bp->usb_psy = power_supply_get_by_name("usb");
		if (!bp->usb_psy)
			return 0;
	}
	if (!bp->wls_psy) {
		bp->wls_psy = power_supply_get_by_name("wireless");
		if (!bp->wls_psy)
			return 0;
	}

	switch (psp) {
	case POWER_SUPPLY_PROP_STATUS:
		ret = batt_psy_get_status(bp, val);
		break;
	case POWER_SUPPLY_PROP_CHARGE_TYPE:
		platform_class_buckchg_ops_get_chg_type(0, &type);
		val->intval = type;
		break;
	case POWER_SUPPLY_PROP_HEALTH:
		if (strategy_class_fg_get_health(&val->intval))
			val->intval = POWER_SUPPLY_HEALTH_GOOD;
		break;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		break;
	case POWER_SUPPLY_PROP_TECHNOLOGY:
		val->intval = POWER_SUPPLY_TECHNOLOGY_LIPO;
		break;
	case POWER_SUPPLY_PROP_CYCLE_COUNT:
		ret = strategy_class_fg_ops_get_cyclecount(&val->intval);
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		ret = power_supply_get_property(bp->usb_psy, POWER_SUPPLY_PROP_VOLTAGE_MAX, val);
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
	case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		ret = strategy_class_fg_ops_get_voltage(&val->intval);
		val->intval *= 1000;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		strategy_class_fg_ops_get_current(&val->intval);
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		ret = strategy_class_fg_get_dc(&val->intval);
		break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
		ret = strategy_class_fg_get_comp_fcc(&val->intval);
		break;
	case POWER_SUPPLY_PROP_CHARGE_COUNTER:
		ret = strategy_class_fg_get_comp_rm(&val->intval);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		ret = power_supply_get_property(bp->usb_psy, POWER_SUPPLY_PROP_CURRENT_MAX, val);
		break;
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX:
		val->intval = CHARGE_CONTROL_LIMIT_MAX;
		break;
	case POWER_SUPPLY_PROP_CAPACITY:
		soc = strategy_class_fg_ops_get_soc();
		val->intval = (soc < 0 || soc > 100) ? INVALID_CAPACITY : soc;
		break;
	case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
		get_prop_batt_capacity_level(bp, val);
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = strategy_class_fg_ops_get_temperature(&val->intval);
		break;
	case POWER_SUPPLY_PROP_MODEL_NAME:
		ret = strategy_class_fg_get_model_name(&val->strval);
		break;
	case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
	case POWER_SUPPLY_PROP_TIME_TO_FULL_NOW:
	case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
		val->intval = 0;
		break;
	default:
		mca_log_err("Get prop %d is not supported in battery\n", psp);
		ret = -EINVAL;
		break;
	}

	if (ret < 0) {
		mca_log_err("Couldn't get prop %d rc = %d\n", psp, ret);
		return -ENODATA;
	}

	return 0;
}

static int batt_psy_prop_is_writeable(struct power_supply *psy,
				      enum power_supply_property psp)
{
	switch (psp) {
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT:
	case POWER_SUPPLY_PROP_CAPACITY:
	case POWER_SUPPLY_PROP_TEMP:
		return 1;
	default:
		return 0;
	}
}

/* Writable for user space compatibility, the values are not used. */
static int batt_psy_set_prop(struct power_supply *psy, enum power_supply_property psp,
			     const union power_supply_propval *val)
{
	struct business_battery_psy *bp = power_supply_get_drvdata(psy);

	if (!bp->usb_psy) {
		bp->usb_psy = power_supply_get_by_name("usb");
		if (!bp->usb_psy) {
			mca_log_err("get usb psy fail\n");
			return 0;
		}
	}

	if (batt_psy_prop_is_writeable(psy, psp))
		return 0;

	mca_log_err("set prop %d is not supported in battery\n", psp);
	return -EINVAL;
}

static const struct power_supply_desc batt_psy_desc = {
	.name = "battery",
	.type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = batt_psy_props,
	.num_properties = ARRAY_SIZE(batt_psy_props),
	.get_property = batt_psy_get_prop,
	.set_property = batt_psy_set_prop,
	.property_is_writeable = batt_psy_prop_is_writeable,
	/* the thermal zones are registered by this driver */
	.no_thermal = true,
};

static int power_supply_read_temp(struct thermal_zone_device *tzd, int *temp)
{
	int val = 0;

	strategy_class_fg_ops_get_thermal_temperature(&val);
	*temp = val * 100;

	return 0;
}

static int power_supply_read_batt_temp(struct thermal_zone_device *tzd, int *temp)
{
	int val = 0;

	strategy_class_fg_ops_get_temperature(&val);
	*temp = val * 100;

	return 0;
}

static struct thermal_zone_device_ops psy_tzd_ops = {
	.get_temp = power_supply_read_temp,
};

static struct thermal_zone_device_ops psy_tzd_ops2 = {
	.get_temp = power_supply_read_batt_temp,
};

static int business_battery_dump_log_head(void *data, char *buf, int size)
{
	return snprintf(buf, size, "ChargeStatus uiSoc uiSoh F_Volt F_Curr  F_temp ");
}

static int business_battery_dump_log_context(void *data, char *buf, int size)
{
	struct business_battery_psy *bp = data;
	union power_supply_propval status = {}, cap = {}, volt = {}, curr = {}, temp = {};

	if (!bp)
		return snprintf(buf, size, "%-13d%-6d%-6d%-7d%-8d%-7d", -1, -1, -1, -1, -1, -1);

	batt_psy_get_prop(bp->batt_psy, POWER_SUPPLY_PROP_STATUS, &status);
	batt_psy_get_prop(bp->batt_psy, POWER_SUPPLY_PROP_CAPACITY, &cap);
	batt_psy_get_prop(bp->batt_psy, POWER_SUPPLY_PROP_VOLTAGE_NOW, &volt);
	batt_psy_get_prop(bp->batt_psy, POWER_SUPPLY_PROP_CURRENT_NOW, &curr);
	batt_psy_get_prop(bp->batt_psy, POWER_SUPPLY_PROP_TEMP, &temp);

	return snprintf(buf, size, "%-13d%-6d%-6d%-7d%-8d%-7d", status.intval, cap.intval, 0,
			volt.intval / 1000, curr.intval / 1000, temp.intval);
}

static struct mca_charge_log_ops g_business_battery_log_ops = {
	.dump_log_head = business_battery_dump_log_head,
	.dump_log_context = business_battery_dump_log_context,
};

static void business_battery_unregister_tzd(void *tzd)
{
	thermal_zone_device_unregister(tzd);
}

static struct business_battery_psy *business_battery_psy_init(struct device *dev)
{
	struct power_supply_config psy_cfg = {};
	struct thermal_zone_params tzp = {};
	struct business_battery_psy *bp;
	struct thermal_zone_device *tzd;

	bp = devm_kzalloc(dev, sizeof(*bp), GFP_KERNEL);
	if (!bp)
		return NULL;

	bp->dev = dev;
	psy_cfg.of_node = dev->of_node;
	psy_cfg.drv_data = bp;

	bp->batt_psy = devm_power_supply_register(dev, &batt_psy_desc, &psy_cfg);
	if (IS_ERR(bp->batt_psy)) {
		mca_log_err("Couldn't init battery psy rc=%ld\n", PTR_ERR(bp->batt_psy));
		return NULL;
	}

	bp->batt_psy->tzd = thermal_tripless_zone_device_register(batt_psy_desc.name,
								  bp->batt_psy,
								  &psy_tzd_ops, &tzp);
	tzd = thermal_tripless_zone_device_register("batt_temp", bp->batt_psy,
						    &psy_tzd_ops2, NULL);
	if (!IS_ERR(tzd))
		devm_add_action_or_reset(dev, business_battery_unregister_tzd, tzd);

	bp->usb_psy = power_supply_get_by_name("usb");
	if (!bp->usb_psy)
		mca_log_err("get usb psy fail\n");

	bp->wls_psy = power_supply_get_by_name("wireless");
	if (!bp->wls_psy)
		mca_log_err("get wls psy fail\n");

	mca_log_charge_log_register(MCA_CHARGE_LOG_BATTERY, &g_business_battery_log_ops, bp);

	return bp;
}

static int business_battery_event_process(struct notifier_block *nb, unsigned long event,
					  void *data)
{
	struct mca_business_battery *info = container_of(nb, struct mca_business_battery, nb);
	struct business_battery_psy *bp = info->bp;

	switch (event) {
	case MCA_EVENT_FAKE_POWER:
		bp->fake_power = *(int *)data;
		mca_log_err("received fake_power event %d\n", bp->fake_power);
		break;
	case MCA_EVENT_BATTERY_STS_CHANGE:
		if (bp->batt_psy)
			power_supply_changed(bp->batt_psy);
		break;
	default:
		break;
	}

	return NOTIFY_DONE;
}

static int business_battery_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct mca_business_battery *info;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	info->bp = business_battery_psy_init(info->dev);
	if (!info->bp) {
		mca_log_err("Couldn't init battery psy\n");
		return -EPERM;
	}

	info->nb.notifier_call = business_battery_event_process;
	if (mca_event_block_notify_register(MCA_EVENT_TYPE_BATTERY, &info->nb)) {
		mca_log_err("register notify failed\n");
		return -EPROBE_DEFER;
	}

	mca_log_err("probe ok\n");

	return 0;
}

static void business_battery_remove(struct platform_device *pdev)
{
	struct mca_business_battery *info = platform_get_drvdata(pdev);

	mca_event_block_notify_unregister(MCA_EVENT_TYPE_BATTERY, &info->nb);
}

static const struct of_device_id business_battery_match_table[] = {
	{ .compatible = "mca,business_battery" },
	{ }
};
MODULE_DEVICE_TABLE(of, business_battery_match_table);

static struct platform_driver business_battery_driver = {
	.driver = {
		.name = "business_battery",
		.of_match_table = business_battery_match_table,
	},
	.probe = business_battery_probe,
	.remove = business_battery_remove,
};
module_platform_driver(business_battery_driver);

MODULE_DESCRIPTION("Xiaomi battery power supply");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL");
