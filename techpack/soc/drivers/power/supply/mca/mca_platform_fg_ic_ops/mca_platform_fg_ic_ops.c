// SPDX-License-Identifier: GPL-2.0-only
/*
 * Dispatches the fuel gauge requests of the mca strategies to the master
 * and slave fuel gauge IC drivers.
 */
#include <linux/errno.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include "mca_platform_fg_ic_ops.h"

struct platform_fg_ic_info {
	void *data;
	struct platform_fg_ic_ops *ops;
};

static struct platform_fg_ic_info g_fg_ic_ops[FG_IC_MAX];

static struct platform_fg_ic_info *platform_fg_ic_get(unsigned int ic_role)
{
	if (ic_role >= FG_IC_MAX)
		return NULL;

	return &g_fg_ic_ops[ic_role];
}

int platform_fg_ic_ops_register(unsigned int ic_role, void *data, struct platform_fg_ic_ops *ops)
{
	if (ic_role >= FG_IC_MAX || !data || !ops)
		return -EOPNOTSUPP;

	g_fg_ic_ops[ic_role].data = data;
	g_fg_ic_ops[ic_role].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_fg_ic_ops_register);

int platform_fg_ops_probe_ok(unsigned int ic_role, bool *ok)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->probe_ok)
		return -EOPNOTSUPP;

	return ic->ops->probe_ok(ic->data, ok);
}
EXPORT_SYMBOL(platform_fg_ops_probe_ok);

int platform_fg_ops_get_batt_info(unsigned int ic_role, void *info)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_batt_info)
		return -EOPNOTSUPP;

	return ic->ops->get_batt_info(ic->data, info);
}
EXPORT_SYMBOL(platform_fg_ops_get_batt_info);

void platform_fg_ops_get_batt_abnormal_info(unsigned int ic_role, void *info)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_batt_abnormal_info)
		return;

	ic->ops->get_batt_abnormal_info(ic->data, info);
}
EXPORT_SYMBOL(platform_fg_ops_get_batt_abnormal_info);

int platform_fg_ops_get_soc(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_soc)
		return -EOPNOTSUPP;

	return ic->ops->get_soc(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_get_soc);

int platform_fg_ops_get_rsoc(unsigned int ic_role, int *rsoc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_rsoc)
		return -EOPNOTSUPP;

	return ic->ops->get_rsoc(ic->data, rsoc);
}
EXPORT_SYMBOL(platform_fg_ops_get_rsoc);

int platform_fg_ops_get_curr(unsigned int ic_role, int *curr)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_curr)
		return -EOPNOTSUPP;

	return ic->ops->get_curr(ic->data, curr);
}
EXPORT_SYMBOL(platform_fg_ops_get_curr);

int platform_fg_ops_set_verify_digest(unsigned int ic_role, char *buf)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_verify_digest)
		return -EOPNOTSUPP;

	return ic->ops->set_verify_digest(ic->data, buf);
}
EXPORT_SYMBOL(platform_fg_ops_set_verify_digest);

int platform_fg_ops_get_verify_digest(unsigned int ic_role, char *buf)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_verify_digest)
		return -EOPNOTSUPP;

	return ic->ops->get_verify_digest(ic->data, buf);
}
EXPORT_SYMBOL(platform_fg_ops_get_verify_digest);

int platform_fg_ops_set_authentic(unsigned int ic_role, int value)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_authentic)
		return -EOPNOTSUPP;

	return ic->ops->set_authentic(ic->data, value);
}
EXPORT_SYMBOL(platform_fg_ops_set_authentic);

int platform_fg_ops_get_authentic(unsigned int ic_role, int *value)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_authentic)
		return -EOPNOTSUPP;

	return ic->ops->get_authentic(ic->data, value);
}
EXPORT_SYMBOL(platform_fg_ops_get_authentic);

int platform_fg_ops_get_error_state(unsigned int ic_role, bool *error)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_error_state)
		return -EOPNOTSUPP;

	return ic->ops->get_error_state(ic->data, error);
}
EXPORT_SYMBOL(platform_fg_ops_get_error_state);

int platform_fg_ops_get_volt(unsigned int ic_role, int *volt)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_volt)
		return -EOPNOTSUPP;

	return ic->ops->get_volt(ic->data, volt);
}
EXPORT_SYMBOL(platform_fg_ops_get_volt);

int platform_fg_ops_set_temp(unsigned int ic_role, int temp)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_temp)
		return -EOPNOTSUPP;

	return ic->ops->set_temp(ic->data, temp);
}
EXPORT_SYMBOL(platform_fg_ops_set_temp);

int platform_fg_ops_get_temp(unsigned int ic_role, int *temp)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_temp)
		return -EOPNOTSUPP;

	return ic->ops->get_temp(ic->data, temp);
}
EXPORT_SYMBOL(platform_fg_ops_get_temp);

int platform_fg_ops_get_original_temp(unsigned int ic_role, int *temp)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_original_temp)
		return -EOPNOTSUPP;

	return ic->ops->get_original_temp(ic->data, temp);
}
EXPORT_SYMBOL(platform_fg_ops_get_original_temp);

int platform_fg_ops_set_iterm(unsigned int ic_role, int curr)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_iterm)
		return -EOPNOTSUPP;

	return ic->ops->set_iterm(ic->data, curr);
}
EXPORT_SYMBOL(platform_fg_ops_set_iterm);

int platform_fg_ops_get_charge_status(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_charge_status)
		return -EOPNOTSUPP;

	return ic->ops->get_charge_status(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_get_charge_status);

int platform_fg_ops_get_rm(unsigned int ic_role, int *rm)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_rm)
		return -EOPNOTSUPP;

	return ic->ops->get_rm(ic->data, rm);
}
EXPORT_SYMBOL(platform_fg_ops_get_rm);

int platform_fg_ops_get_isc_alert_level(unsigned int ic_role, int *level)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_isc_alert_level)
		return -EOPNOTSUPP;

	return ic->ops->get_isc_alert_level(ic->data, level);
}
EXPORT_SYMBOL(platform_fg_ops_get_isc_alert_level);

int platform_fg_ops_get_soa_alert_level(unsigned int ic_role, int *level)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_soa_alert_level)
		return -EOPNOTSUPP;

	return ic->ops->get_soa_alert_level(ic->data, level);
}
EXPORT_SYMBOL(platform_fg_ops_get_soa_alert_level);

int platform_fg_ops_get_fastcharge(unsigned int ic_role, int *ffc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fastcharge)
		return -EOPNOTSUPP;

	return ic->ops->get_fastcharge(ic->data, ffc);
}
EXPORT_SYMBOL(platform_fg_ops_get_fastcharge);

int platform_fg_ops_set_fastcharge(unsigned int ic_role, bool en)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_fastcharge)
		return -EOPNOTSUPP;

	return ic->ops->set_fastcharge(ic->data, en);
}
EXPORT_SYMBOL(platform_fg_ops_set_fastcharge);

int platform_fg_ops_get_chg_vol(unsigned int ic_role, int *volt)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_chg_vol)
		return -EOPNOTSUPP;

	return ic->ops->get_chg_vol(ic->data, volt);
}
EXPORT_SYMBOL(platform_fg_ops_get_chg_vol);

int platform_fg_ops_get_chip_ok(unsigned int ic_role, int *ok)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_chip_ok)
		return -EOPNOTSUPP;

	return ic->ops->get_chip_ok(ic->data, ok);
}
EXPORT_SYMBOL(platform_fg_ops_get_chip_ok);

int platform_fg_ops_get_cyclecount(unsigned int ic_role, int *cc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_cyclecount)
		return -EOPNOTSUPP;

	return ic->ops->get_cyclecount(ic->data, cc);
}
EXPORT_SYMBOL(platform_fg_ops_get_cyclecount);

int platform_fg_ops_get_tte(unsigned int ic_role, int *tte)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_tte)
		return -EOPNOTSUPP;

	return ic->ops->get_tte(ic->data, tte);
}
EXPORT_SYMBOL(platform_fg_ops_get_tte);

int platform_fg_ops_get_ttf(unsigned int ic_role, int *ttf)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_ttf)
		return -EOPNOTSUPP;

	return ic->ops->get_ttf(ic->data, ttf);
}
EXPORT_SYMBOL(platform_fg_ops_get_ttf);

int platform_fg_ops_get_fcc(unsigned int ic_role, int *fcc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fcc)
		return -EOPNOTSUPP;

	return ic->ops->get_fcc(ic->data, fcc);
}
EXPORT_SYMBOL(platform_fg_ops_get_fcc);

int platform_fg_ops_get_full_design(unsigned int ic_role, int *dc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_full_design)
		return -EOPNOTSUPP;

	return ic->ops->get_full_design(ic->data, dc);
}
EXPORT_SYMBOL(platform_fg_ops_get_full_design);

int platform_fg_ops_get_soh(unsigned int ic_role, int *soh)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_soh)
		return -EOPNOTSUPP;

	return ic->ops->get_soh(ic->data, soh);
}
EXPORT_SYMBOL(platform_fg_ops_get_soh);

int platform_fg_ops_get_temp_max(unsigned int ic_role, int *temp_max)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_temp_max)
		return -EOPNOTSUPP;

	return ic->ops->get_temp_max(ic->data, temp_max);
}
EXPORT_SYMBOL(platform_fg_ops_get_temp_max);

int platform_fg_ops_get_time_ot(unsigned int ic_role, int *time_ot)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_time_ot)
		return -EOPNOTSUPP;

	return ic->ops->get_time_ot(ic->data, time_ot);
}
EXPORT_SYMBOL(platform_fg_ops_get_time_ot);

int platform_fg_ops_get_batt_cell_info(unsigned int ic_role, const char **name)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_batt_cell_info)
		return -EOPNOTSUPP;

	return ic->ops->get_batt_cell_info(ic->data, name);
}
EXPORT_SYMBOL(platform_fg_ops_get_batt_cell_info);

int platform_fg_ops_get_cutoff_voltage(unsigned int ic_role, int *volt)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_cutoff_voltage)
		return -EOPNOTSUPP;

	return ic->ops->get_cutoff_voltage(ic->data, volt);
}
EXPORT_SYMBOL(platform_fg_ops_get_cutoff_voltage);

int platform_fg_ops_set_cutoff_voltage(unsigned int ic_role, int value)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_cutoff_voltage)
		return -EOPNOTSUPP;

	return ic->ops->set_cutoff_voltage(ic->data, value);
}
EXPORT_SYMBOL(platform_fg_ops_set_cutoff_voltage);

int platform_fg_ops_get_dod_count(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_dod_count)
		return -EOPNOTSUPP;

	return ic->ops->get_dod_count(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_get_dod_count);

int platform_fg_ops_get_count_level1(unsigned int ic_role, int *count)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_count_level1)
		return -EOPNOTSUPP;

	return ic->ops->get_count_level1(ic->data, count);
}
EXPORT_SYMBOL(platform_fg_ops_get_count_level1);

int platform_fg_ops_get_count_level2(unsigned int ic_role, int *count)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_count_level2)
		return -EOPNOTSUPP;

	return ic->ops->get_count_level2(ic->data, count);
}
EXPORT_SYMBOL(platform_fg_ops_get_count_level2);

int platform_fg_ops_get_count_level3(unsigned int ic_role, int *count)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_count_level3)
		return -EOPNOTSUPP;

	return ic->ops->get_count_level3(ic->data, count);
}
EXPORT_SYMBOL(platform_fg_ops_get_count_level3);

int platform_fg_ops_get_vsiloss(unsigned int ic_role, int *vsiloss)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_vsiloss)
		return -EOPNOTSUPP;

	return ic->ops->get_vsiloss(ic->data, vsiloss);
}
EXPORT_SYMBOL(platform_fg_ops_get_vsiloss);

int platform_fg_ops_get_iaver(unsigned int ic_role, int *iaver)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_iaver)
		return -EOPNOTSUPP;

	return ic->ops->get_iaver(ic->data, iaver);
}
EXPORT_SYMBOL(platform_fg_ops_get_iaver);

int platform_fg_ops_get_count_lowtemp(unsigned int ic_role, int *count)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_count_lowtemp)
		return -EOPNOTSUPP;

	return ic->ops->get_count_lowtemp(ic->data, count);
}
EXPORT_SYMBOL(platform_fg_ops_get_count_lowtemp);

int platform_fg_ops_set_clear_count_data(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_clear_count_data)
		return -EOPNOTSUPP;

	return ic->ops->set_clear_count_data(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_set_clear_count_data);

int platform_fg_ops_get_adapt_power(unsigned int ic_role, int *adapt_power)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_adapt_power)
		return -EOPNOTSUPP;

	return ic->ops->get_adapt_power(ic->data, adapt_power);
}
EXPORT_SYMBOL(platform_fg_ops_get_adapt_power);

int platform_fg_ops_get_aged_flag(unsigned int ic_role, int *flag)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_aged_flag)
		return -EOPNOTSUPP;

	return ic->ops->get_aged_flag(ic->data, flag);
}
EXPORT_SYMBOL(platform_fg_ops_get_aged_flag);

int platform_fg_ops_get_raw_soc(unsigned int ic_role, int *raw_soc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_raw_soc)
		return -EOPNOTSUPP;

	return ic->ops->get_raw_soc(ic->data, raw_soc);
}
EXPORT_SYMBOL(platform_fg_ops_get_raw_soc);

int platform_fg_ops_get_real_supplement_energy(unsigned int ic_role, int *supplement_energy)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_real_supplement_energy)
		return -EOPNOTSUPP;

	return ic->ops->get_real_supplement_energy(ic->data, supplement_energy);
}
EXPORT_SYMBOL(platform_fg_ops_get_real_supplement_energy);

int platform_fg_ops_get_calibration_ffc_iterm(unsigned int ic_role, int *iterm)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_calibration_ffc_iterm)
		return -EOPNOTSUPP;

	return ic->ops->get_calibration_ffc_iterm(ic->data, iterm);
}
EXPORT_SYMBOL(platform_fg_ops_get_calibration_ffc_iterm);

int platform_fg_ops_get_calibration_charge_energy(unsigned int ic_role, int *charge_energy)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_calibration_charge_energy)
		return -EOPNOTSUPP;

	return ic->ops->get_calibration_charge_energy(ic->data, charge_energy);
}
EXPORT_SYMBOL(platform_fg_ops_get_calibration_charge_energy);

void platform_fg_ops_fl4p0_enable_check(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->fl4p0_enable_check)
		return;

	ic->ops->fl4p0_enable_check(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_fl4p0_enable_check);

void platform_fg_ops_update_fw(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->update_fw)
		return;

	ic->ops->update_fw(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_update_fw);

int platform_fg_ops_get_device_name(unsigned int ic_role, const char **name)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_device_name)
		return -EOPNOTSUPP;

	return ic->ops->get_device_name(ic->data, name);
}
EXPORT_SYMBOL(platform_fg_ops_get_device_name);

int platform_fg_ops_get_temp_min(unsigned int ic_role, int *temp_min)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_temp_min)
		return -EOPNOTSUPP;

	return ic->ops->get_temp_min(ic->data, temp_min);
}
EXPORT_SYMBOL(platform_fg_ops_get_temp_min);

void platform_fg_ops_set_force_report_full(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_force_report_full)
		return;

	ic->ops->set_force_report_full(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_set_force_report_full);

int platform_fg_ops_get_fc(unsigned int ic_role, bool *fc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fc)
		return -EOPNOTSUPP;

	return ic->ops->get_fc(ic->data, fc);
}
EXPORT_SYMBOL(platform_fg_ops_get_fc);

int platform_fg_ops_set_co(unsigned int ic_role, bool value)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_co)
		return -EOPNOTSUPP;

	return ic->ops->set_co(ic->data, value);
}
EXPORT_SYMBOL(platform_fg_ops_set_co);

void platform_fg_ops_get_ui_soh(unsigned int ic_role, int *ui_soh)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_ui_soh)
		return;

	ic->ops->get_ui_soh(ic->data, ui_soh);
}
EXPORT_SYMBOL(platform_fg_ops_get_ui_soh);

void platform_fg_ops_get_pack_vendor(unsigned int ic_role, int *pack_vendor_id)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_pack_vendor)
		return;

	ic->ops->get_pack_vendor(ic->data, pack_vendor_id);
}
EXPORT_SYMBOL(platform_fg_ops_get_pack_vendor);

unsigned long platform_fg_ops_get_calc_rvalue(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_calc_rvalue)
		return -EOPNOTSUPP;

	return ic->ops->get_calc_rvalue(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_get_calc_rvalue);

int platform_fg_ops_get_batt_sn(unsigned int ic_role, char *batt_sn)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_batt_sn)
		return -EOPNOTSUPP;

	return ic->ops->get_batt_sn(ic->data, batt_sn);
}
EXPORT_SYMBOL(platform_fg_ops_get_batt_sn);

int platform_fg_ops_get_csd_flag(unsigned int ic_role, int *csd_flag)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_csd_flag)
		return -EOPNOTSUPP;

	return ic->ops->get_csd_flag(ic->data, csd_flag);
}
EXPORT_SYMBOL(platform_fg_ops_get_csd_flag);

int platform_fg_ops_get_batt_qmax(unsigned int ic_role, int *qmax)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_batt_qmax)
		return -EOPNOTSUPP;

	return ic->ops->get_batt_qmax(ic->data, qmax);
}
EXPORT_SYMBOL(platform_fg_ops_get_batt_qmax);

int platform_fg_ops_get_fg_vendor(unsigned int ic_role, int *fg_vendor)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fg_vendor)
		return -EOPNOTSUPP;

	return ic->ops->get_fg_vendor(ic->data, fg_vendor);
}
EXPORT_SYMBOL(platform_fg_ops_get_fg_vendor);

int platform_fg_ops_set_reboot_vol_thr(unsigned int ic_role, char value)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_reboot_vol_thr)
		return -EOPNOTSUPP;

	return ic->ops->set_reboot_vol_thr(ic->data, value);
}
EXPORT_SYMBOL(platform_fg_ops_set_reboot_vol_thr);

int platform_fg_ops_get_fast_mode_times(unsigned int ic_role, int *fast_mode_times)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fast_mode_times)
		return -EOPNOTSUPP;

	return ic->ops->get_fast_mode_times(ic->data, fast_mode_times);
}
EXPORT_SYMBOL(platform_fg_ops_get_fast_mode_times);

int platform_fg_ops_set_fast_mode_times(unsigned int ic_role, int fast_mode_times)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_fast_mode_times)
		return -EOPNOTSUPP;

	return ic->ops->set_fast_mode_times(ic->data, fast_mode_times);
}
EXPORT_SYMBOL(platform_fg_ops_set_fast_mode_times);

int platform_fg_ops_get_cc_coulomb_integral(unsigned int ic_role, int *cc)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_cc_coulomb_integral)
		return -EOPNOTSUPP;

	return ic->ops->get_cc_coulomb_integral(ic->data, cc);
}
EXPORT_SYMBOL(platform_fg_ops_get_cc_coulomb_integral);

int platform_fg_ops_set_clear_cycle(unsigned int ic_role)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->set_clear_cycle)
		return -EOPNOTSUPP;

	return ic->ops->set_clear_cycle(ic->data);
}
EXPORT_SYMBOL(platform_fg_ops_set_clear_cycle);

int platform_fg_ops_get_clear_cycle_flag(unsigned int ic_role, int *flag)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_clear_cycle_flag)
		return -EOPNOTSUPP;

	return ic->ops->get_clear_cycle_flag(ic->data, flag);
}
EXPORT_SYMBOL(platform_fg_ops_get_clear_cycle_flag);

int platform_fg_ops_get_fcc_default(unsigned int ic_role, bool *fcc_default)
{
	struct platform_fg_ic_info *ic = platform_fg_ic_get(ic_role);

	if (!ic || !ic->ops || !ic->ops->get_fcc_default)
		return -EOPNOTSUPP;

	return ic->ops->get_fcc_default(ic->data, fcc_default);
}
EXPORT_SYMBOL(platform_fg_ops_get_fcc_default);

static struct platform_driver platform_fg_ops_driver = {
	.driver = {
		.name = "platform_fg_ops",
	},
};
module_platform_driver(platform_fg_ops_driver);

MODULE_DESCRIPTION("platform fg ops");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
