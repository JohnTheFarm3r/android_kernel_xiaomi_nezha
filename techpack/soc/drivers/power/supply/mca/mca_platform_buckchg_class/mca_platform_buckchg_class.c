// SPDX-License-Identifier: GPL-2.0-only
/*
 * Buck charger class. Charger ICs register their ops per role and the
 * charging strategies reach them through the exported calls below.
 */
#include <linux/module.h>
#include <linux/platform_device.h>

#include "mca_platform_buckchg_class.h"

struct platform_buckchg_data {
	void *data;
	struct platform_class_buckchg_ops *ops;
};

static struct platform_buckchg_data platform_buckchg_ops_data[PLATFORM_BUCKCHG_ROLE_MAX];

static struct platform_buckchg_data *platform_buckchg_get_data(unsigned int role)
{
	if (role >= PLATFORM_BUCKCHG_ROLE_MAX)
		return NULL;

	return &platform_buckchg_ops_data[role];
}

int platform_class_buckchg_ops_register(unsigned int role, void *data,
					struct platform_class_buckchg_ops *ops)
{
	if (role >= PLATFORM_BUCKCHG_ROLE_MAX)
		return -1;

	platform_buckchg_ops_data[role].data = data;
	platform_buckchg_ops_data[role].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_class_buckchg_ops_register);

int platform_class_buckchg_ops_is_init_ok(unsigned int role)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->is_init_ok)
		return -1;

	return d->ops->is_init_ok(d->data);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_is_init_ok);

int platform_class_buckchg_ops_enable_hvdcp(unsigned int role, int en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->enable_hvdcp)
		return -1;

	return d->ops->enable_hvdcp(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_enable_hvdcp);

int platform_class_buckchg_ops_get_online(unsigned int role, int *online)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_online)
		return -1;

	return d->ops->get_online(d->data, online);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_online);

int platform_class_buckchg_ops_is_charge_done(unsigned int role, bool *charge_done)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->is_charge_done)
		return -1;

	return d->ops->is_charge_done(d->data, charge_done);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_is_charge_done);

int platform_class_buckchg_ops_get_hiz_status(unsigned int role, int *hz)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_hiz_status)
		return -1;

	return d->ops->get_hiz_status(d->data, hz);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_hiz_status);

int platform_class_buckchg_ops_get_input_volt_lmt(unsigned int role, int *mV)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_input_volt_lmt)
		return -1;

	return d->ops->get_input_volt_lmt(d->data, mV);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_input_volt_lmt);

int platform_class_buckchg_ops_get_input_curr_lmt(unsigned int role, int *mA)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_input_curr_lmt)
		return -1;

	return d->ops->get_input_curr_lmt(d->data, mA);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_input_curr_lmt);

int platform_class_buckchg_ops_get_bus_curr(unsigned int role, int *bus_curr)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_bus_curr)
		return -1;

	return d->ops->get_bus_curr(d->data, bus_curr);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_bus_curr);

int platform_class_buckchg_ops_get_bus_volt(unsigned int role, int *bus_volt)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_bus_volt)
		return -1;

	return d->ops->get_bus_volt(d->data, bus_volt);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_bus_volt);

int platform_class_buckchg_ops_get_usb_sns_volt(unsigned int role, int *bus_volt)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_bus_volt ||
	    !d->ops->get_usb_sns_volt)
		return -1;

	return d->ops->get_usb_sns_volt(d->data, bus_volt);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_usb_sns_volt);

int platform_class_buckchg_ops_get_ac_volt(unsigned int role, int *mV)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_ac_volt)
		return -1;

	return d->ops->get_ac_volt(d->data, mV);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_ac_volt);

int platform_class_buckchg_ops_get_batt_volt_sns(unsigned int role, int *sns)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_batt_volt_sns)
		return -1;

	return d->ops->get_batt_volt_sns(d->data, sns);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_batt_volt_sns);

int platform_class_buckchg_ops_get_batt_volt(unsigned int role, int *mV)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_batt_volt)
		return -1;

	return d->ops->get_batt_volt(d->data, mV);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_batt_volt);

int platform_class_buckchg_ops_get_batt_curr(unsigned int role, int *mA)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_batt_curr)
		return -1;

	return d->ops->get_batt_curr(d->data, mA);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_batt_curr);

int platform_class_buckchg_ops_get_sys_volt(unsigned int role, int *mV)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_sys_volt)
		return -1;

	return d->ops->get_sys_volt(d->data, mV);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_sys_volt);

int platform_class_buckchg_ops_get_bus_tsns(unsigned int role, int *sns)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_bus_tsns)
		return -1;

	return d->ops->get_bus_tsns(d->data, sns);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_bus_tsns);

int platform_class_buckchg_ops_get_batt_tsns(unsigned int role, int *sns)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_batt_tsns)
		return -1;

	return d->ops->get_batt_tsns(d->data, sns);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_batt_tsns);

int platform_class_buckchg_ops_get_die_temp(unsigned int role, int *temp)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_die_temp)
		return -1;

	return d->ops->get_die_temp(d->data, temp);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_die_temp);

int platform_class_buckchg_ops_get_batt_id(unsigned int role, int *id)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_batt_id)
		return -1;

	return d->ops->get_batt_id(d->data, id);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_batt_id);

int platform_class_buckchg_ops_get_chg_status(unsigned int role, int *chg_status)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_chg_status)
		return -1;

	return d->ops->get_chg_status(d->data, chg_status);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_chg_status);

int platform_class_buckchg_ops_get_chg_type(unsigned int role, int *chg_type)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_chg_type)
		return -1;

	return d->ops->get_chg_type(d->data, chg_type);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_chg_type);

int platform_class_buckchg_ops_get_term_curr(unsigned int role, int *term_curr)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_term_curr)
		return -1;

	return d->ops->get_term_curr(d->data, term_curr);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_term_curr);

int platform_class_buckchg_ops_get_term_volt(unsigned int role, int *term_volt)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_term_volt)
		return -1;

	return d->ops->get_term_volt(d->data, term_volt);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_term_volt);

int platform_class_buckchg_ops_get_wls_curr(unsigned int role, int *wls_curr)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_wls_curr)
		return -1;

	return d->ops->get_wls_curr(d->data, wls_curr);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_wls_curr);

int platform_class_buckchg_ops_set_hiz(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_hiz)
		return -1;

	return d->ops->set_hiz(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_hiz);

int platform_class_buckchg_ops_set_wls_hiz(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_wls_hiz)
		return -1;

	return d->ops->set_wls_hiz(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_wls_hiz);

int platform_class_buckchg_ops_set_input_curr_lmt(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_input_curr_lmt)
		return -1;

	return d->ops->set_input_curr_lmt(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_input_curr_lmt);

int platform_class_buckchg_ops_set_ovp_vth(unsigned int role, int ovp_idx)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_ovp_vth)
		return -1;

	return d->ops->set_ovp_vth(d->data, ovp_idx);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_ovp_vth);

int platform_class_buckchg_ops_get_ovp_vth(unsigned int role, int *ovp_idx)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_ovp_vth)
		return -1;

	return d->ops->get_ovp_vth(d->data, ovp_idx);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_ovp_vth);

int platform_class_buckchg_ops_set_wls_input_curr_lmt(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_wls_input_curr_lmt)
		return -1;

	return d->ops->set_wls_input_curr_lmt(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_wls_input_curr_lmt);

int platform_class_buckchg_ops_get_wls_input_curr_lmt(unsigned int role, int *ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_wls_input_curr_lmt)
		return -1;

	return d->ops->get_wls_input_curr_lmt(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_wls_input_curr_lmt);

int platform_class_buckchg_ops_set_input_volt_lmt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_input_volt_lmt)
		return -1;

	return d->ops->set_input_volt_lmt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_input_volt_lmt);

int platform_class_buckchg_ops_set_ichg(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_ichg)
		return -1;

	return d->ops->set_ichg(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_ichg);

int platform_class_buckchg_ops_set_chg(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_chg)
		return -1;

	return d->ops->set_chg(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_chg);

int platform_class_buckchg_ops_set_buck_fsw(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_buck_fsw)
		return -1;

	return d->ops->set_buck_fsw(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_buck_fsw);

int platform_class_buckchg_ops_set_otg(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_otg)
		return -1;

	return d->ops->set_otg(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_otg);

int platform_class_buckchg_ops_set_otg_curr(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_otg_curr)
		return -1;

	return d->ops->set_otg_curr(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_otg_curr);

int platform_class_buckchg_ops_set_otg_volt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_otg_volt)
		return -1;

	return d->ops->set_otg_volt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_otg_volt);

int platform_class_buckchg_ops_set_term(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_term)
		return -1;

	return d->ops->set_term(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_term);

int platform_class_buckchg_ops_set_term_curr(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_term_curr)
		return -1;

	return d->ops->set_term_curr(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_term_curr);

int platform_class_buckchg_ops_set_term_volt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_term_volt)
		return -1;

	return d->ops->set_term_volt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_term_volt);

int platform_class_buckchg_ops_adc_enable(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->adc_enable)
		return -1;

	return d->ops->adc_enable(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_adc_enable);

int platform_class_buckchg_ops_set_prechg_volt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_prechg_volt)
		return -1;

	return d->ops->set_prechg_volt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_prechg_volt);

int platform_class_buckchg_ops_set_prechg_curr(unsigned int role, int ma)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_prechg_curr)
		return -1;

	return d->ops->set_prechg_curr(d->data, ma);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_prechg_curr);

int platform_class_buckchg_ops_force_dpdm(unsigned int role, int en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->force_dpdm)
		return -1;

	return d->ops->force_dpdm(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_force_dpdm);

int platform_class_buckchg_ops_request_dpdm(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->request_dpdm)
		return -1;

	return d->ops->request_dpdm(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_request_dpdm);

int platform_class_buckchg_ops_set_wd_timeout(unsigned int role, int ms)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_wd_timeout)
		return -1;

	return d->ops->set_wd_timeout(d->data, ms);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_wd_timeout);

int platform_class_buckchg_ops_kick_wd(unsigned int role)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->kick_wd)
		return -1;

	return d->ops->kick_wd(d->data);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_kick_wd);

int platform_class_buckchg_ops_set_qc_volt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_qc_volt)
		return -1;

	return d->ops->set_qc_volt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_qc_volt);

int platform_class_buckchg_ops_set_usb_aicl_cont_thd(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_usb_aicl_cont_thd)
		return -1;

	return d->ops->set_usb_aicl_cont_thd(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_usb_aicl_cont_thd);

int platform_class_buckchg_ops_get_usb_aicl_cont_thd(unsigned int role, int *mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_usb_aicl_cont_thd)
		return -1;

	return d->ops->get_usb_aicl_cont_thd(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_usb_aicl_cont_thd);

int platform_class_buckchg_ops_set_usb_aicl_start_at_max(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_usb_aicl_start_at_max)
		return -1;

	return d->ops->set_usb_aicl_start_at_max(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_usb_aicl_start_at_max);

int platform_class_buckchg_ops_set_opt_fws(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_opt_fws)
		return -1;

	return d->ops->set_opt_fws(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_opt_fws);

int platform_class_buckchg_ops_usb_adapter_allow_override(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->usb_adapter_allow_override)
		return -1;

	return d->ops->usb_adapter_allow_override(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_usb_adapter_allow_override);

int platform_class_buckchg_ops_set_qc3_volt(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_qc3_volt)
		return -1;

	return d->ops->set_qc3_volt(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_qc3_volt);

int platform_class_buckchg_ops_get_otg_boost_src(unsigned int role, int *otg_boost_src)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_otg_boost_src)
		return -1;

	return d->ops->get_otg_boost_src(d->data, otg_boost_src);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_otg_boost_src);

int platform_class_buckchg_ops_get_otg_boost_enable_status(unsigned int role,
							 int *otg_boost_enable_sts)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_otg_boost_enable_status)
		return -1;

	return d->ops->get_otg_boost_enable_status(d->data, otg_boost_enable_sts);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_otg_boost_enable_status);

int platform_class_buckchg_ops_get_otg_gate_enable_status(unsigned int role,
							 int *otg_gate_enable_sts)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_otg_gate_enable_status)
		return -1;

	return d->ops->get_otg_gate_enable_status(d->data, otg_gate_enable_sts);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_otg_gate_enable_status);

int platform_class_buckchg_ops_set_boost_enable(unsigned int role, int src_enable)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_boost_enable)
		return -1;

	return d->ops->set_boost_enable(d->data, src_enable);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_boost_enable);

int platform_class_buckchg_ops_set_boost_voltage(unsigned int role, int src_value)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_boost_voltage)
		return -1;

	return d->ops->set_boost_voltage(d->data, src_value);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_boost_voltage);

int platform_class_buckchg_ops_set_aicl_enable(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_aicl_enable)
		return -1;

	return d->ops->set_aicl_enable(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_aicl_enable);

int platform_class_buckchg_ops_set_rerun_aicl(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_rerun_aicl)
		return -1;

	return d->ops->set_rerun_aicl(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_rerun_aicl);

int platform_class_buckchg_ops_set_restart_aicl(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_restart_aicl)
		return -1;

	return d->ops->set_restart_aicl(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_restart_aicl);

int platform_class_buckchg_ops_is_support_cid(unsigned int role, bool *en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->is_support_cid)
		return -1;

	return d->ops->is_support_cid(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_is_support_cid);

int platform_class_buckchg_ops_set_ship_mode(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_ship_mode)
		return -1;

	return d->ops->set_ship_mode(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_ship_mode);

int platform_class_buckchg_ops_get_ship_mode(unsigned int role, bool *en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_ship_mode)
		return -1;

	return d->ops->get_ship_mode(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_ship_mode);

int platform_class_buckchg_ops_set_wls_vdd_flag(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_wls_vdd_flag)
		return -1;

	return d->ops->set_wls_vdd_flag(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_wls_vdd_flag);

int platform_class_buckchg_ops_get_lpd_enable(unsigned int role, int *lpd_en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_enable)
		return -1;

	return d->ops->get_lpd_enable(d->data, lpd_en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_enable);

int platform_class_buckchg_ops_get_lpd_status(unsigned int role, int *lpd_status)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_status)
		return -1;

	return d->ops->get_lpd_status(d->data, lpd_status);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_status);

int platform_class_buckchg_ops_get_lpd_sbu1(unsigned int role, int *lpd_sbu1)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_sbu1)
		return -1;

	return d->ops->get_lpd_sbu1(d->data, lpd_sbu1);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_sbu1);

int platform_class_buckchg_ops_get_lpd_sbu2(unsigned int role, int *lpd_sbu2)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_sbu2)
		return -1;

	return d->ops->get_lpd_sbu2(d->data, lpd_sbu2);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_sbu2);

int platform_class_buckchg_ops_get_lpd_cc1(unsigned int role, int *lpd_cc1)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_cc1)
		return -1;

	return d->ops->get_lpd_cc1(d->data, lpd_cc1);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_cc1);

int platform_class_buckchg_ops_get_lpd_cc2(unsigned int role, int *lpd_cc2)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_cc2)
		return -1;

	return d->ops->get_lpd_cc2(d->data, lpd_cc2);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_cc2);

int platform_class_buckchg_ops_get_lpd_dp(unsigned int role, int *lpd_dp)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_dp)
		return -1;

	return d->ops->get_lpd_dp(d->data, lpd_dp);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_dp);

int platform_class_buckchg_ops_get_lpd_dm(unsigned int role, int *lpd_dm)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_dm)
		return -1;

	return d->ops->get_lpd_dm(d->data, lpd_dm);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_dm);

int platform_class_buckchg_ops_set_lpd_sbu1(unsigned int role, int lpd_sbu1)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_lpd_sbu1)
		return -1;

	return d->ops->set_lpd_sbu1(d->data, lpd_sbu1);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_lpd_sbu1);

int platform_class_buckchg_ops_set_lpd_control(unsigned int role, int lpd_control)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_lpd_control)
		return -1;

	return d->ops->set_lpd_control(d->data, lpd_control);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_lpd_control);

int platform_class_buckchg_ops_get_lpd_control(unsigned int role, int *lpd_control)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_control)
		return -1;

	return d->ops->get_lpd_control(d->data, lpd_control);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_control);

int platform_class_buckchg_ops_set_lpd_uart_control(unsigned int role, int lpd_uart_control)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_lpd_uart_control)
		return -1;

	return d->ops->set_lpd_uart_control(d->data, lpd_uart_control);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_lpd_uart_control);

int platform_class_buckchg_ops_get_lpd_uart_control(unsigned int role, int *lpd_uart_control)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_lpd_uart_control)
		return -1;

	return d->ops->get_lpd_uart_control(d->data, lpd_uart_control);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_lpd_uart_control);

int platform_class_buckchg_ops_get_pack_vbat(unsigned int role, int *pvbat)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_pack_vbat)
		return -1;

	return d->ops->get_pack_vbat(d->data, pvbat);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_pack_vbat);

int platform_class_buckchg_ops_get_pack_ibat(unsigned int role, int *pibat)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_pack_ibat)
		return -1;

	return d->ops->get_pack_ibat(d->data, pibat);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_pack_ibat);

int platform_class_buckchg_ops_get_pack_tbat(unsigned int role, int *ptbat)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_pack_tbat)
		return -1;

	return d->ops->get_pack_tbat(d->data, ptbat);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_pack_tbat);

int platform_class_buckchg_ops_set_eu_model(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_eu_model)
		return -1;

	return d->ops->set_eu_model(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_eu_model);

int platform_class_buckchg_ops_get_icl_status(unsigned int role, int *icl_status)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_icl_status)
		return -1;

	return d->ops->get_icl_status(d->data, icl_status);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_icl_status);

int platform_class_buckchg_ops_set_too_hot_limit(unsigned int role, int enable)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_too_hot_limit)
		return -1;

	return d->ops->set_too_hot_limit(d->data, enable);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_too_hot_limit);

int platform_class_buckchg_ops_get_usbin_collapse_rt_sts(unsigned int role, int *sts)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_usbin_collapse_rt_sts)
		return -1;

	return d->ops->get_usbin_collapse_rt_sts(d->data, sts);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_usbin_collapse_rt_sts);

int platform_class_buckchg_ops_set_screen_status(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_screen_status)
		return -1;

	return d->ops->set_screen_status(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_screen_status);

int platform_class_buckchg_ops_set_audio_status(unsigned int role, int sts)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_audio_status)
		return -1;

	return d->ops->set_audio_status(d->data, sts);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_audio_status);

int platform_class_buckchg_ops_get_usb_input_swap(unsigned int role, bool *input_swap)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_usb_input_swap)
		return -1;

	return d->ops->get_usb_input_swap(d->data, input_swap);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_usb_input_swap);

int platform_class_buckchg_ops_get_wls_input_swap(unsigned int role, bool *input_swap)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_wls_input_swap)
		return -1;

	return d->ops->get_wls_input_swap(d->data, input_swap);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_wls_input_swap);

int platform_class_buckchg_ops_get_otg_wls_mutex(unsigned int role, bool *otg_wls_mutex)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_otg_wls_mutex)
		return -1;

	return d->ops->get_otg_wls_mutex(d->data, otg_wls_mutex);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_otg_wls_mutex);

int platform_class_buckchg_ops_set_en_batt_diffsense(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_en_batt_diffsense)
		return -1;

	return d->ops->set_en_batt_diffsense(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_en_batt_diffsense);

int platform_class_buckchg_ops_set_hw_rechg_threshold(unsigned int role, int mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_hw_rechg_threshold)
		return -1;

	return d->ops->set_hw_rechg_threshold(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_hw_rechg_threshold);

int platform_class_buckchg_ops_get_hw_rechg_threshold(unsigned int role, int *mv)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->get_hw_rechg_threshold)
		return -1;

	return d->ops->get_hw_rechg_threshold(d->data, mv);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_get_hw_rechg_threshold);

int platform_class_buckchg_ops_set_iterm_enable(unsigned int role, bool en)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_iterm_enable)
		return -1;

	return d->ops->set_iterm_enable(d->data, en);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_iterm_enable);

int platform_class_buckchg_ops_set_rerun_pmic(unsigned int role)
{
	struct platform_buckchg_data *d = platform_buckchg_get_data(role);

	if (!d || !d->ops || !d->ops->set_rerun_pmic)
		return -1;

	return d->ops->set_rerun_pmic(d->data);
}
EXPORT_SYMBOL(platform_class_buckchg_ops_set_rerun_pmic);

static struct platform_driver platform_class_buckchg_driver = {
	.driver = {
		.name = "platform_class_buckchg",
	},
};

module_platform_driver(platform_class_buckchg_driver);

MODULE_DESCRIPTION("platform buckchg class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
