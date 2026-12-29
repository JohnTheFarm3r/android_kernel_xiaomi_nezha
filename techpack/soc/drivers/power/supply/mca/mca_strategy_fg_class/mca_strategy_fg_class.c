// SPDX-License-Identifier: GPL-2.0-only
/*
 * Forwards the battery readings of the fuel gauge strategy to the other
 * mca modules.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include "mca_strategy_fg_class.h"

struct strategy_fg_class_info {
	void *data;
	struct strategy_fg_class_ops *ops;
};

static struct strategy_fg_class_info g_stg_fg_class_info;

int strategy_class_fg_ops_register(void *data, struct strategy_fg_class_ops *ops)
{
	if (!ops)
		return -1;

	g_stg_fg_class_info.data = data;
	g_stg_fg_class_info.ops = ops;

	return 0;
}
EXPORT_SYMBOL(strategy_class_fg_ops_register);

int strategy_class_fg_ops_is_init_ok(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->is_init_ok)
		return -1;

	return ops->is_init_ok(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_ops_is_init_ok);

int strategy_class_fg_ops_get_rsoc(int *rsoc)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_rsoc)
		return -1;

	return ops->get_rsoc(g_stg_fg_class_info.data, rsoc);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_rsoc);

int strategy_class_fg_ops_get_soc(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_soc)
		return -1;

	return ops->get_soc(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_soc);

int strategy_class_fg_ops_get_temperature(int *temp)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_temp)
		return -1;

	return ops->get_temp(g_stg_fg_class_info.data, temp);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_temperature);

int strategy_class_fg_ops_get_thermal_temperature(int *temp)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_thermal_temp)
		return -1;

	return ops->get_thermal_temp(g_stg_fg_class_info.data, temp);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_thermal_temperature);

int strategy_class_fg_ops_get_current(int *curr)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_curr)
		return -1;

	return ops->get_curr(g_stg_fg_class_info.data, curr);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_current);

int strategy_class_fg_ops_get_voltage(int *volt)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_volt)
		return -1;

	return ops->get_volt(g_stg_fg_class_info.data, volt);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_voltage);

int strategy_class_fg_ops_get_cyclecount(int *cycle)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_cycle)
		return -1;

	return ops->get_cycle(g_stg_fg_class_info.data, cycle);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_cyclecount);

int strategy_class_fg_get_voltage_mean(int *vol_mean)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_volt_mean)
		return -1;

	return ops->get_volt_mean(g_stg_fg_class_info.data, vol_mean);
}
EXPORT_SYMBOL(strategy_class_fg_get_voltage_mean);

int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_soc_decimal)
		return -1;

	return ops->get_soc_decimal(g_stg_fg_class_info.data, soc_decimal, rate);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_soc_decimal);

int strategy_class_fg_ops_get_real_soc_decimal(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_real_soc_decimal)
		return -1;

	return ops->get_real_soc_decimal(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_real_soc_decimal);

int strategy_class_fg_ops_get_charging_done(bool *charging_done)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_charging_done)
		return -1;

	return ops->get_charging_done(g_stg_fg_class_info.data, charging_done);
}
EXPORT_SYMBOL(strategy_class_fg_ops_get_charging_done);

int strategy_class_fg_ops_set_charging_done(bool charging_done)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->set_charging_done)
		return -1;

	return ops->set_charging_done(g_stg_fg_class_info.data, charging_done);
}
EXPORT_SYMBOL(strategy_class_fg_ops_set_charging_done);

int strategy_class_fg_get_model_name(const char **model_name)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_model_name)
		return -1;

	return ops->get_model_name(g_stg_fg_class_info.data, model_name);
}
EXPORT_SYMBOL(strategy_class_fg_get_model_name);

int strategy_class_fg_set_fastcharge(bool en)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->set_fastcharge)
		return -1;

	return ops->set_fastcharge(g_stg_fg_class_info.data, en);
}
EXPORT_SYMBOL(strategy_class_fg_set_fastcharge);

int strategy_class_fg_get_fastcharge(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_fastcharge)
		return -1;

	return ops->get_fastcharge(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_get_fastcharge);

int strategy_class_fg_get_authentic(bool *authentic)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_authentic)
		return -1;

	return ops->get_authentic(g_stg_fg_class_info.data, authentic);
}
EXPORT_SYMBOL(strategy_class_fg_get_authentic);

int strategy_class_fg_get_dc(int *dc)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_dc)
		return -1;

	return ops->get_dc(g_stg_fg_class_info.data, dc);
}
EXPORT_SYMBOL(strategy_class_fg_get_dc);

int strategy_class_fg_get_rm(int *rm)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_rm)
		return -1;

	return ops->get_rm(g_stg_fg_class_info.data, rm);
}
EXPORT_SYMBOL(strategy_class_fg_get_rm);

int strategy_class_fg_get_comp_rm(int *rm)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_comp_rm)
		return -1;

	return ops->get_comp_rm(g_stg_fg_class_info.data, rm);
}
EXPORT_SYMBOL(strategy_class_fg_get_comp_rm);

int strategy_class_fg_get_fcc(int *fcc)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_fcc)
		return -1;

	return ops->get_fcc(g_stg_fg_class_info.data, fcc);
}
EXPORT_SYMBOL(strategy_class_fg_get_fcc);

int strategy_class_fg_get_comp_fcc(int *fcc)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_comp_fcc)
		return -1;

	return ops->get_comp_fcc(g_stg_fg_class_info.data, fcc);
}
EXPORT_SYMBOL(strategy_class_fg_get_comp_fcc);

int strategy_class_fg_is_chip_ok(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->is_chip_ok)
		return -1;

	return ops->is_chip_ok(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_is_chip_ok);

int strategy_class_fg_dual_is_chip_ok(int index)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->dual_ops_is_chip_ok)
		return -1;

	return ops->dual_ops_is_chip_ok(g_stg_fg_class_info.data, index);
}
EXPORT_SYMBOL(strategy_class_fg_dual_is_chip_ok);

int strategy_class_fg_get_health(int *health)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_health)
		return -1;

	return ops->get_health(g_stg_fg_class_info.data, health);
}
EXPORT_SYMBOL(strategy_class_fg_get_health);

int strategy_class_fg_get_soh(int *soh)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_soh)
		return -1;

	return ops->get_soh(g_stg_fg_class_info.data, soh);
}
EXPORT_SYMBOL(strategy_class_fg_get_soh);

int strategy_class_fg_get_first_termination(int *flag)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_first_termination)
		return -1;

	return ops->get_first_termination(g_stg_fg_class_info.data, flag);
}
EXPORT_SYMBOL(strategy_class_fg_get_first_termination);

int strategy_class_fg_get_pack_vendor_id(int *pack_vendor_id)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_pack_vendor_id)
		return -1;

	return ops->get_pack_vendor_id(g_stg_fg_class_info.data, pack_vendor_id);
}
EXPORT_SYMBOL(strategy_class_fg_get_pack_vendor_id);

int strategy_class_fg_get_is_support_fast_mode(bool *support)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_is_support_fast_mode)
		return -1;

	return ops->get_is_support_fast_mode(g_stg_fg_class_info.data, support);
}
EXPORT_SYMBOL(strategy_class_fg_get_is_support_fast_mode);

int strategy_class_fg_ops_is_vacc_ok(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->is_vacc_ok)
		return -1;

	return ops->is_vacc_ok(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_ops_is_vacc_ok);

int strategy_class_fg_ops_is_vacc2_ok(void)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->is_vacc2_ok)
		return -1;

	return ops->is_vacc2_ok(g_stg_fg_class_info.data);
}
EXPORT_SYMBOL(strategy_class_fg_ops_is_vacc2_ok);

int strategy_class_fg_get_vacc(int *vacc)
{
	struct strategy_fg_class_ops *ops = g_stg_fg_class_info.ops;

	if (!ops || !ops->get_vacc)
		return -1;

	return ops->get_vacc(g_stg_fg_class_info.data, vacc);
}
EXPORT_SYMBOL(strategy_class_fg_get_vacc);

static struct platform_driver strategy_fg_class_driver = {
	.driver = {
		.name = "strategy_fg_class",
	},
};
module_platform_driver(strategy_fg_class_driver);

MODULE_DESCRIPTION("platform fg class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
