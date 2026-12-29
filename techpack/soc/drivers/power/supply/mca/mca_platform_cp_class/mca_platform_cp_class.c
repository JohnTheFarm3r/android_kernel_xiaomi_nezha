// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charge pump class. Charge pump ICs register their ops per role, the
 * charging strategies reach them through the exported calls below, and the
 * class exposes each charge pump and the combined bus current in sysfs.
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

#include "mca_platform_cp_class.h"

#define MCA_LOG_TAG "cp_class"

enum cp_sysfs_attr_id {
	CP_PROP_CHIP_OK,
	CP_PROP_VBUS,
	CP_PROP_VUSB,
	CP_PROP_IBUS,
	CP_PROP_BATT_PRESENT,
	CP_PROP_BATT_TEMP,
	CP_PROP_VPACK,
	CP_PROP_OVPGATE,
	CP_PROP_FSW,
	CP_PROP_TDIE,
};

enum platform_cp_sysfs_attr_id {
	PLATFORM_CP_PROP_IBUS_DELTA,
	PLATFORM_CP_PROP_IBUS_TOTAL,
	PLATFORM_CP_PROP_CP_MODE,
};

struct platform_cp_data {
	struct platform_class_cp_ops *ops;
	void *data;
};

struct platform_cp_dev {
	struct device *dev;
	int cp_num;
	const char *cp_dir_list[CP_ROLE_MAX];
	struct device *sysfs_dev[CP_ROLE_MAX];
	int role[CP_ROLE_MAX];
	/* > 0: frequency forced from sysfs, < 0: force requested, not applied yet */
	int force_fsw;
};

static_assert(offsetof(struct platform_cp_dev, cp_dir_list) == 0x10);
static_assert(offsetof(struct platform_cp_dev, sysfs_dev) == 0x28);
static_assert(offsetof(struct platform_cp_dev, role) == 0x40);
static_assert(offsetof(struct platform_cp_dev, force_fsw) == 0x4c);
static_assert(sizeof(struct platform_cp_dev) == 0x50);

extern struct device *mca_sysfs_create_group(const char *dev_name, const char *name,
					     const struct attribute_group *grp) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;

static struct platform_cp_data g_platform_cp_data[CP_ROLE_MAX];
static struct platform_cp_dev *g_platform_cp_dev;

static const char * const cp_dev_list[CP_ROLE_MAX] = { "master", "slave", "third" };

int platform_class_cp_register_ops(unsigned int role, struct platform_class_cp_ops *ops,
				   void *data)
{
	if (!ops || role >= CP_ROLE_MAX || !data)
		return -EOPNOTSUPP;

	g_platform_cp_data[role].data = data;
	g_platform_cp_data[role].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_class_cp_register_ops);

static struct platform_cp_data *platform_cp_get_data(unsigned int role)
{
	if (role >= CP_ROLE_MAX)
		return NULL;

	return &g_platform_cp_data[role];
}

int platform_class_cp_set_charging_enable(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_enable)
		return -1;

	return d->ops->cp_set_enable(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_charging_enable);

int platform_class_cp_get_charging_enabled(unsigned int role, bool *en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_enabled)
		return -1;

	return d->ops->cp_get_enabled(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_charging_enabled);

int platform_class_cp_set_present(unsigned int role, bool present)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_present)
		return -1;

	return d->ops->cp_set_present(present, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_present);

int platform_class_cp_get_vbus_present(unsigned int role, bool *present)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_vbus_present)
		return -1;

	return d->ops->cp_get_vbus_present(present, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_vbus_present);

int platform_class_cp_get_present(unsigned int role, bool *present)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_present)
		return -1;

	return d->ops->cp_get_present(present, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_present);

int platform_class_cp_get_battery_present(unsigned int role, bool *present)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_battery_present)
		return -1;

	return d->ops->cp_get_battery_present(present, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_battery_present);

int platform_class_cp_get_battery_voltage(unsigned int role, int *vbat)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_battery_voltage)
		return -1;

	return d->ops->cp_get_battery_voltage((u32 *)vbat, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_battery_voltage);

int platform_class_cp_get_battery_current(unsigned int role, int *ibat)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_battery_current)
		return -1;

	return d->ops->cp_get_battery_current((u32 *)ibat, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_battery_current);

int platform_class_cp_get_battery_temperature(unsigned int role, int *tbat)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_battery_temperature)
		return -1;

	return d->ops->cp_get_battery_temperature((u32 *)tbat, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_battery_temperature);

int platform_class_cp_get_bus_voltage(unsigned int role, int *vbus)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_bus_voltage)
		return -1;

	return d->ops->cp_get_bus_voltage((u32 *)vbus, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_bus_voltage);

int platform_class_cp_get_bus_current(unsigned int role, int *ibus)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_bus_current)
		return -1;

	return d->ops->cp_get_bus_current((u32 *)ibus, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_bus_current);

int platform_class_cp_get_bus_temperature(unsigned int role, int *tbus)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_bus_temperature)
		return -1;

	return d->ops->cp_get_bus_temperature(tbus, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_bus_temperature);

int platform_class_cp_get_die_temperature(unsigned int role, int *tdie)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_die_temperature)
		return -1;

	return d->ops->cp_get_die_temperature(tdie, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_die_temperature);

int platform_class_cp_get_alarm_status(unsigned int role, int *alarm_status)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_alarm_status)
		return -1;

	return d->ops->cp_get_alarm_status(alarm_status, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_alarm_status);

int platform_class_cp_get_fault_status(unsigned int role, int *fault_status)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_fault_status)
		return -1;

	return d->ops->cp_get_fault_status(fault_status, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_fault_status);

int platform_class_cp_get_bus_error_status(unsigned int role, int *error_status)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_bus_error_status)
		return -1;

	return d->ops->cp_get_bus_error_status(error_status, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_bus_error_status);

int platform_class_cp_get_reg_status(unsigned int role, int *reg_status)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_reg_status)
		return -1;

	return d->ops->cp_get_reg_status(reg_status, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_reg_status);

int platform_class_cp_set_mode(unsigned int role, int mode)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_mode)
		return -1;

	return d->ops->cp_set_mode(mode, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_mode);

int platform_class_cp_get_mode(unsigned int role, int *mode)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_mode)
		return -1;

	return d->ops->cp_get_mode(mode, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_mode);

int platform_class_cp_device_init(unsigned int role, int value)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_device_init)
		return -1;

	return d->ops->cp_device_init(value, d->data);
}
EXPORT_SYMBOL(platform_class_cp_device_init);

int platform_class_cp_enable_adc(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_adc)
		return -1;

	return d->ops->cp_enable_adc(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_adc);

int platform_class_cp_get_bypass_support(unsigned int role, bool *status)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_bypass_support)
		return -1;

	return d->ops->cp_get_bypass_support(status, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_bypass_support);

int platform_class_cp_dump_register(unsigned int role)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_dump_register)
		return -1;

	return d->ops->cp_dump_register(d->data);
}
EXPORT_SYMBOL(platform_class_cp_dump_register);

int platform_class_cp_get_chip_vendor(unsigned int role, int *chip_vendor)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_chip_vendor)
		return -1;

	return d->ops->cp_get_chip_vendor(chip_vendor, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_chip_vendor);

int platform_class_cp_get_int_stat(unsigned int role, int channel, bool *result)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_int_stat)
		return -1;

	return d->ops->cp_get_int_stat(channel, result, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_int_stat);

int platform_class_cp_enable_acdrv_manual(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_acdrv_manual)
		return -1;

	return d->ops->cp_enable_acdrv_manual(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_acdrv_manual);

int platform_class_cp_set_adjustadble_timeout(unsigned int role, int value)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_adjustadble_timeout)
		return -1;

	return d->ops->cp_set_adjustadble_timeout(value, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_adjustadble_timeout);

int platform_class_cp_enable_wpcgate(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_wpcgate)
		return -1;

	return d->ops->cp_enable_wpcgate(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_wpcgate);

int platform_class_cp_enable_ovpgate(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_ovpgate)
		return -1;

	return d->ops->cp_enable_ovpgate(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_ovpgate);

int platform_class_cp_enable_ovpgate_with_check(unsigned int role, int type_temp, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_ovpgate_with_check)
		return -1;

	return d->ops->cp_enable_ovpgate_with_check(type_temp, en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_ovpgate_with_check);

int platform_class_cp_get_ovpgate_status(unsigned int role, bool *en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_ovpgate_status)
		return -1;

	return d->ops->cp_get_ovpgate_status(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_ovpgate_status);

int platform_class_cp_get_probe_ok(unsigned int role)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_probe_status)
		return -1;

	return d->ops->cp_get_probe_status(d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_probe_ok);

int platform_class_cp_get_usb_voltage(unsigned int role, int *vusb)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_usb_voltage)
		return -1;

	return d->ops->cp_get_usb_voltage((u32 *)vusb, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_usb_voltage);

int platform_class_cp_get_ibus_delta(int *val)
{
	int master = 0, slave = 0;
	int ret;

	ret = platform_class_cp_get_bus_current(CP_ROLE_MASTER, &master);
	if (ret)
		master = 0;

	ret = platform_class_cp_get_bus_current(CP_ROLE_SLAVE, &slave);
	if (ret)
		slave = 0;

	*val = abs(master - slave);

	return ret;
}
EXPORT_SYMBOL(platform_class_cp_get_ibus_delta);

int platform_class_cp_get_ibus_total(int *val)
{
	int master = 0, slave = 0;
	int ret;

	ret = platform_class_cp_get_bus_current(CP_ROLE_MASTER, &master);
	if (ret)
		master = 0;

	ret = platform_class_cp_get_bus_current(CP_ROLE_SLAVE, &slave);
	if (ret)
		slave = 0;

	*val = master + slave;

	return ret;
}
EXPORT_SYMBOL(platform_class_cp_get_ibus_total);

int platform_class_cp_get_errorhl_stat(unsigned int role, int *stat)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_errorhl_stat)
		return -1;

	return d->ops->cp_get_errorhl_stat(stat, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_errorhl_stat);

int platform_class_cp_enable_busucp(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_enable_busucp)
		return -1;

	return d->ops->cp_enable_busucp(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_enable_busucp);

int platform_class_cp_set_fsw(unsigned int role, int fsw)
{
	struct platform_cp_data *d = platform_cp_get_data(role);
	struct platform_cp_dev *info = g_platform_cp_dev;

	if (info) {
		if (info->force_fsw > 0) {
			mca_log_info("force_fsw has set: %d\n", info->force_fsw);
			return 0;
		}
		if (info->force_fsw < 0)
			info->force_fsw = -info->force_fsw;
	}

	if (!d || !d->ops || !d->ops->cp_set_fsw)
		return -1;

	return d->ops->cp_set_fsw(fsw, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_fsw);

int platform_class_cp_set_default_fsw(unsigned int role)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_default_fsw)
		return -1;

	return d->ops->cp_set_default_fsw(d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_default_fsw);

int platform_class_cp_get_fsw(unsigned int role, int *fsw)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_fsw)
		return -1;

	return d->ops->cp_get_fsw(fsw, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_fsw);

int platform_class_cp_get_fsw_step(unsigned int role, int *fsw_step)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_fsw_step)
		return -1;

	return d->ops->cp_get_fsw_step(fsw_step, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_fsw_step);

int platform_class_cp_get_tdie(unsigned int role, int *tdie)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_tdie)
		return -1;

	return d->ops->cp_get_tdie(tdie, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_tdie);

int platform_class_cp_set_qb(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_qb)
		return -1;

	return d->ops->cp_set_qb(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_qb);

int platform_class_cp_set_rcp(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_rcp)
		return -1;

	return d->ops->cp_set_rcp(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_rcp);

int platform_class_cp_set_pmid2outuvp_th(unsigned int role, int cp_mode)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_pmid2outuvp_th)
		return -1;

	return d->ops->cp_set_pmid2outuvp_th(cp_mode, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_pmid2outuvp_th);

int platform_class_cp_set_vout2out_uvp(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_vout2out_uvp)
		return -1;

	return d->ops->cp_set_vout2out_uvp(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_vout2out_uvp);

int platform_class_cp_set_revchg(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_revchg)
		return -1;

	return d->ops->cp_set_revchg(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_revchg);

int platform_class_cp_set_batovp_th(unsigned int role, int value)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_batovp_th)
		return -1;

	return d->ops->cp_set_batovp_th(value, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_batovp_th);

int platform_class_cp_get_batovp_th(unsigned int role, int *value)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_get_batovp_th)
		return -1;

	return d->ops->cp_get_batovp_th(value, d->data);
}
EXPORT_SYMBOL(platform_class_cp_get_batovp_th);

int platform_class_cp_set_manual_revchg_mode(unsigned int role, bool en)
{
	struct platform_cp_data *d;

	if (role >= CP_ROLE_MAX)
		return -1;

	d = &g_platform_cp_data[role];
	if (!d || !d->ops || !d->ops->cp_set_manual_revchg_mode)
		return -1;

	return d->ops->cp_set_manual_revchg_mode(en, d->data);
}
EXPORT_SYMBOL(platform_class_cp_set_manual_revchg_mode);

static ssize_t cp_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t cp_sysfs_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count);

static struct mca_sysfs_attr_info cp_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_CHIP_OK, chip_ok),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_VBUS, vbus),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_VUSB, vusb),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_IBUS, ibus),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_BATT_PRESENT, batt_present),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_BATT_TEMP, batt_temp),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_VPACK, vpack),
	mca_sysfs_attr_rw(cp_sysfs, 0664, CP_PROP_OVPGATE, ovpgate),
	mca_sysfs_attr_rw(cp_sysfs, 0664, CP_PROP_FSW, fsw),
	mca_sysfs_attr_ro(cp_sysfs, 0440, CP_PROP_TDIE, tdie),
};

#define CP_SYSFS_ATTRS_SIZE	ARRAY_SIZE(cp_sysfs_field_tbl)

static struct attribute *cp_sysfs_attrs[CP_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group cp_sysfs_attr_group = {
	.attrs = cp_sysfs_attrs,
};

static ssize_t cp_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	int *role;
	bool status = false;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, cp_sysfs_field_tbl, CP_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	mca_log_err("%s dev_driverdata is %d\n", __func__, *role);

	switch (attr_info->sysfs_attr_name) {
	case CP_PROP_CHIP_OK:
		platform_class_cp_get_present(*role, &status);
		val = status;
		break;
	case CP_PROP_VBUS:
		platform_class_cp_enable_adc(*role, true);
		platform_class_cp_get_bus_voltage(*role, &val);
		break;
	case CP_PROP_VUSB:
		platform_class_cp_enable_adc(*role, true);
		platform_class_cp_get_usb_voltage(*role, &val);
		break;
	case CP_PROP_IBUS:
		platform_class_cp_enable_adc(*role, true);
		platform_class_cp_get_bus_current(*role, &val);
		break;
	case CP_PROP_BATT_PRESENT:
		platform_class_cp_get_battery_present(*role, &status);
		val = status;
		break;
	case CP_PROP_BATT_TEMP:
		platform_class_cp_get_battery_temperature(*role, &val);
		break;
	case CP_PROP_VPACK:
		platform_class_cp_enable_adc(*role, true);
		platform_class_cp_get_battery_voltage(*role, &val);
		break;
	case CP_PROP_OVPGATE:
		platform_class_cp_get_ovpgate_status(*role, &status);
		val = status;
		break;
	case CP_PROP_FSW:
		platform_class_cp_get_fsw(*role, &val);
		break;
	case CP_PROP_TDIE:
		platform_class_cp_get_tdie(*role, &val);
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t cp_sysfs_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	int *role;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, cp_sysfs_field_tbl, CP_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("dev_driverdata is null\n");
		return -1;
	}

	mca_log_err("dev_driverdata is: %d, attr: %d, buf: %s\n", *role,
		    attr_info->sysfs_attr_name, buf);

	switch (attr_info->sysfs_attr_name) {
	case CP_PROP_OVPGATE:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_cp_enable_ovpgate(*role, val);
		break;
	case CP_PROP_FSW:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		if (g_platform_cp_dev && val >= 0) {
			g_platform_cp_dev->force_fsw = -val;
			platform_class_cp_set_fsw(*role, val);
		}
		break;
	default:
		break;
	}

	return count;
}

static ssize_t platform_cp_sysfs_show(struct device *dev, struct device_attribute *attr,
				      char *buf);
static ssize_t platform_cp_sysfs_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count);

static struct mca_sysfs_attr_info platform_cp_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(platform_cp_sysfs, 0440, PLATFORM_CP_PROP_IBUS_DELTA, ibus_delta),
	mca_sysfs_attr_ro(platform_cp_sysfs, 0440, PLATFORM_CP_PROP_IBUS_TOTAL, ibus_total),
	mca_sysfs_attr_rw(platform_cp_sysfs, 0664, PLATFORM_CP_PROP_CP_MODE, cp_mode),
};

#define PLATFORM_CP_SYSFS_ATTRS_SIZE	ARRAY_SIZE(platform_cp_sysfs_field_tbl)

static struct attribute *platform_cp_sysfs_attrs[PLATFORM_CP_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group platform_cp_sysfs_attr_group = {
	.attrs = platform_cp_sysfs_attrs,
};

static ssize_t platform_cp_sysfs_show(struct device *dev, struct device_attribute *attr,
				      char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, platform_cp_sysfs_field_tbl,
					  PLATFORM_CP_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case PLATFORM_CP_PROP_IBUS_DELTA:
		platform_class_cp_get_ibus_delta(&val);
		break;
	case PLATFORM_CP_PROP_IBUS_TOTAL:
		platform_class_cp_get_ibus_total(&val);
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t platform_cp_sysfs_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count)
{
	return 0;
}

static int platform_cp_dev_parse_dt(struct platform_cp_dev *info)
{
	struct device_node *np = info->dev->of_node;
	int count, ret, i;

	if (!np) {
		mca_log_err("device tree info missing\n");
		return -1;
	}

	ret = mca_parse_dts_u32(np, "cp-num", (u32 *)&info->cp_num, 1);
	if (ret) {
		mca_log_err("get cp-num fail\n");
		return ret;
	}

	count = mca_parse_dts_count_strings(np, "cp-dir-list", CP_ROLE_MAX, 1);
	mca_log_err("cp dir list max count: %d, %d\n", count, info->cp_num);
	if (count != info->cp_num)
		mca_log_err("cp_num can't match cp_dir_list count\n");

	for (i = 0; i < count; i++) {
		ret = mca_parse_dts_string_index(np, "cp-dir-list", i, &info->cp_dir_list[i]);
		if (ret < 0) {
			mca_log_err("Unable to read cp-dir-list strings[%d]\n", i);
			return ret;
		}
	}

	mca_log_info("%s success\n", __func__);

	return 0;
}

static void cp_sysfs_create_group(struct platform_cp_dev *info)
{
	int num = min(info->cp_num, CP_ROLE_MAX);
	const char *name;
	int i, j;

	mca_sysfs_init_attrs(cp_sysfs_attrs, cp_sysfs_field_tbl, CP_SYSFS_ATTRS_SIZE);

	for (i = 0; i < num; i++) {
		info->sysfs_dev[i] = mca_sysfs_create_group("xm_power", info->cp_dir_list[i],
							    &cp_sysfs_attr_group);
		if (!info->sysfs_dev[i])
			mca_log_err("creat cp[%d] sysfs fail\n", i);
	}

	for (i = 0; i < num; i++) {
		if (!info->sysfs_dev[i])
			continue;

		name = dev_name(info->sysfs_dev[i]);
		for (j = 0; j < CP_ROLE_MAX; j++) {
			if (strstr(name, cp_dev_list[j]))
				break;
		}
		if (j == CP_ROLE_MAX)
			continue;

		info->role[j] = j;
		dev_set_drvdata(info->sysfs_dev[i], &info->role[j]);
		mca_log_err("success match cp_dev_name = %s, cp_dev_list[%d]=%s\n", name, j,
			    cp_dev_list[j]);
	}
}

static int platform_cp_class_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct platform_cp_dev *info;
	int ret;

	mca_log_err("%s begin cnt %d\n", __func__, ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	ret = platform_cp_dev_parse_dt(info);
	if (ret < 0) {
		mca_log_err("%s Couldn't parse device tree rc=%d\n", __func__, ret);
		return ret;
	}

	g_platform_cp_dev = info;
	cp_sysfs_create_group(info);

	mca_sysfs_init_attrs(platform_cp_sysfs_attrs, platform_cp_sysfs_field_tbl,
			     PLATFORM_CP_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("charger", "chargerpump", info->dev,
				    &platform_cp_sysfs_attr_group);

	mca_log_err("%s success %d\n", __func__, ++probe_cnt);

	return 0;
}

static void platform_cp_class_remove(struct platform_device *pdev)
{
}

static void platform_cp_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,platform_cp" },
	{ },
};

static struct platform_driver platform_cp_class_driver = {
	.driver = {
		.name = "platform_cp_class",
		.of_match_table = match_table,
	},
	.probe = platform_cp_class_probe,
	.remove = platform_cp_class_remove,
	.shutdown = platform_cp_class_shutdown,
};

module_platform_driver(platform_cp_class_driver);

MODULE_DESCRIPTION("platform cp class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
