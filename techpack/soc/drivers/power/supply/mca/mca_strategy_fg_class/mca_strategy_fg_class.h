/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Fuel gauge strategy operations registered with mca_strategy_fg_class.
 */
#ifndef __MCA_STRATEGY_FG_CLASS_H__
#define __MCA_STRATEGY_FG_CLASS_H__

#include <linux/types.h>

struct strategy_fg_class_ops {
	int (*is_init_ok)(void *data);
	int (*is_chip_ok)(void *data);
	int (*dual_ops_is_chip_ok)(void *data, int role);
	int (*is_vacc_ok)(void *data);
	int (*is_vacc2_ok)(void *data);
	int (*get_rsoc)(void *data, int *val);
	int (*get_soc)(void *data);
	int (*get_temp)(void *data, int *val);
	int (*get_thermal_temp)(void *data, int *val);
	int (*get_curr)(void *data, int *val);
	int (*get_volt)(void *data, int *val);
	int (*get_cycle)(void *data, int *val);
	int (*get_rm)(void *data, int *val);
	int (*get_comp_rm)(void *data, int *val);
	int (*get_volt_mean)(void *data, int *val);
	int (*get_soc_decimal)(void *data, int *soc_decimal, int *rate);
	int (*get_real_soc_decimal)(void *data);
	int (*get_charging_done)(void *data, bool *done);
	int (*set_charging_done)(void *data, bool done);
	int (*get_model_name)(void *data, const char **name);
	int (*set_fastcharge)(void *data, bool en);
	int (*get_fastcharge)(void *data);
	int (*get_authentic)(void *data, bool *auth);
	int (*get_dc)(void *data, int *val);
	int (*get_fcc)(void *data, int *val);
	int (*get_comp_fcc)(void *data, int *val);
	int (*get_health)(void *data, int *val);
	int (*get_soh)(void *data, int *val);
	int (*get_first_termination)(void *data, int *val);
	int (*get_pack_vendor_id)(void *data, int *val);
	int (*get_is_support_fast_mode)(void *data, bool *val);
	int (*get_vacc)(void *data, int *val);
};

int strategy_class_fg_ops_register(void *data, struct strategy_fg_class_ops *ops);
int strategy_class_fg_ops_is_init_ok(void);
int strategy_class_fg_ops_get_rsoc(int *rsoc);
int strategy_class_fg_ops_get_soc(void);
int strategy_class_fg_ops_get_temperature(int *temp);
int strategy_class_fg_ops_get_thermal_temperature(int *temp);
int strategy_class_fg_ops_get_current(int *curr);
int strategy_class_fg_ops_get_voltage(int *volt);
int strategy_class_fg_ops_get_cyclecount(int *cycle);
int strategy_class_fg_get_voltage_mean(int *vol_mean);
int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate);
int strategy_class_fg_ops_get_real_soc_decimal(void);
int strategy_class_fg_ops_get_charging_done(bool *charging_done);
int strategy_class_fg_ops_set_charging_done(bool charging_done);
int strategy_class_fg_get_model_name(const char **model_name);
int strategy_class_fg_set_fastcharge(bool en);
int strategy_class_fg_get_fastcharge(void);
int strategy_class_fg_get_authentic(bool *authentic);
int strategy_class_fg_get_dc(int *dc);
int strategy_class_fg_get_rm(int *rm);
int strategy_class_fg_get_comp_rm(int *rm);
int strategy_class_fg_get_fcc(int *fcc);
int strategy_class_fg_get_comp_fcc(int *fcc);
int strategy_class_fg_is_chip_ok(void);
int strategy_class_fg_dual_is_chip_ok(int index);
int strategy_class_fg_get_health(int *health);
int strategy_class_fg_get_soh(int *soh);
int strategy_class_fg_get_first_termination(int *flag);
int strategy_class_fg_get_pack_vendor_id(int *pack_vendor_id);
int strategy_class_fg_get_is_support_fast_mode(bool *support);
int strategy_class_fg_ops_is_vacc_ok(void);
int strategy_class_fg_ops_is_vacc2_ok(void);
int strategy_class_fg_get_vacc(int *vacc);

#endif /* __MCA_STRATEGY_FG_CLASS_H__ */
