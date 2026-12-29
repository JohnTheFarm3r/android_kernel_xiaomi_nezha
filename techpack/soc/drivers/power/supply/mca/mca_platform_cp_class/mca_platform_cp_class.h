/* SPDX-License-Identifier: GPL-2.0-only */
/* Charge pump class: charge pump ICs register their ops per role. */
#ifndef __MCA_PLATFORM_CP_CLASS_H__
#define __MCA_PLATFORM_CP_CLASS_H__

#include <linux/stddef.h>
#include <linux/types.h>

#define CP_ROLE_MASTER	0
#define CP_ROLE_SLAVE	1
#define CP_ROLE_MAX	3

struct platform_class_cp_ops {
	int (*cp_set_enable)(bool en, void *data);
	int (*cp_get_enabled)(bool *en, void *data);
	int (*cp_set_present)(bool en, void *data);
	int (*cp_get_present)(bool *en, void *data);
	int (*cp_get_vbus_present)(bool *en, void *data);
	int (*cp_get_battery_voltage)(u32 *val, void *data);
	int (*cp_get_battery_current)(u32 *val, void *data);
	int (*cp_get_battery_temperature)(u32 *val, void *data);
	int (*cp_get_battery_present)(bool *en, void *data);
	int (*cp_get_bus_voltage)(u32 *val, void *data);
	int (*cp_get_bus_current)(u32 *val, void *data);
	int (*cp_get_bus_temperature)(int *val, void *data);
	int (*cp_get_die_temperature)(int *val, void *data);
	int (*cp_get_alarm_status)(int *val, void *data);
	int (*cp_get_fault_status)(int *val, void *data);
	int (*cp_get_bus_error_status)(int *val, void *data);
	int (*cp_get_reg_status)(int *val, void *data);
	int (*cp_enable_wpcgate)(bool en, void *data);
	int (*cp_enable_ovpgate)(bool en, void *data);
	int (*cp_enable_ovpgate_with_check)(int type, bool en, void *data);
	int (*cp_get_ovpgate_status)(bool *en, void *data);
	int (*cp_get_usb_voltage)(u32 *val, void *data);
	int (*cp_set_mode)(int val, void *data);
	int (*cp_get_mode)(int *val, void *data);
	int (*cp_device_init)(int val, void *data);
	int (*cp_enable_adc)(bool en, void *data);
	int (*cp_get_bypass_support)(bool *en, void *data);
	int (*cp_dump_register)(void *data);
	int (*cp_get_chip_vendor)(int *val, void *data);
	int (*cp_enable_acdrv_manual)(bool en, void *data);
	int (*cp_set_adjustadble_timeout)(int val, void *data);
	int (*cp_get_int_stat)(int type, bool *stat, void *data);
	int (*cp_get_errorhl_stat)(int *val, void *data);
	int (*cp_enable_busucp)(bool en, void *data);
	int (*cp_set_fsw)(int val, void *data);
	int (*cp_set_default_fsw)(void *data);
	int (*cp_get_fsw)(int *val, void *data);
	int (*cp_get_fsw_step)(int *val, void *data);
	int (*cp_get_tdie)(int *val, void *data);
	int (*cp_set_qb)(bool en, void *data);
	int (*cp_set_pmid2outuvp_th)(int val, void *data);
	int (*cp_set_vout2out_uvp)(bool en, void *data);
	int (*cp_set_rcp)(bool en, void *data);
	int (*cp_set_revchg)(bool en, void *data);
	int (*cp_get_probe_status)(void *data);
	int (*cp_set_manual_revchg_mode)(bool en, void *data);
	int (*cp_set_batovp_th)(int val, void *data);
	int (*cp_get_batovp_th)(int *val, void *data);
};

static_assert(offsetof(struct platform_class_cp_ops, cp_get_batovp_th) == 0x178);
static_assert(sizeof(struct platform_class_cp_ops) == 0x180);

int platform_class_cp_register_ops(unsigned int role, struct platform_class_cp_ops *ops,
				   void *data);
int platform_class_cp_set_charging_enable(unsigned int role, bool en);
int platform_class_cp_get_charging_enabled(unsigned int role, bool *en);
int platform_class_cp_set_present(unsigned int role, bool present);
int platform_class_cp_get_vbus_present(unsigned int role, bool *present);
int platform_class_cp_get_present(unsigned int role, bool *present);
int platform_class_cp_get_battery_present(unsigned int role, bool *present);
int platform_class_cp_get_battery_voltage(unsigned int role, int *vbat);
int platform_class_cp_get_battery_current(unsigned int role, int *ibat);
int platform_class_cp_get_battery_temperature(unsigned int role, int *tbat);
int platform_class_cp_get_bus_voltage(unsigned int role, int *vbus);
int platform_class_cp_get_bus_current(unsigned int role, int *ibus);
int platform_class_cp_get_bus_temperature(unsigned int role, int *tbus);
int platform_class_cp_get_die_temperature(unsigned int role, int *tdie);
int platform_class_cp_get_alarm_status(unsigned int role, int *alarm_status);
int platform_class_cp_get_fault_status(unsigned int role, int *fault_status);
int platform_class_cp_get_bus_error_status(unsigned int role, int *error_status);
int platform_class_cp_get_reg_status(unsigned int role, int *reg_status);
int platform_class_cp_set_mode(unsigned int role, int mode);
int platform_class_cp_get_mode(unsigned int role, int *mode);
int platform_class_cp_device_init(unsigned int role, int value);
int platform_class_cp_enable_adc(unsigned int role, bool en);
int platform_class_cp_get_bypass_support(unsigned int role, bool *status);
int platform_class_cp_dump_register(unsigned int role);
int platform_class_cp_get_chip_vendor(unsigned int role, int *chip_vendor);
int platform_class_cp_get_int_stat(unsigned int role, int channel, bool *result);
int platform_class_cp_enable_acdrv_manual(unsigned int role, bool en);
int platform_class_cp_set_adjustadble_timeout(unsigned int role, int value);
int platform_class_cp_enable_wpcgate(unsigned int role, bool en);
int platform_class_cp_enable_ovpgate(unsigned int role, bool en);
int platform_class_cp_enable_ovpgate_with_check(unsigned int role, int type_temp, bool en);
int platform_class_cp_get_ovpgate_status(unsigned int role, bool *en);
int platform_class_cp_get_probe_ok(unsigned int role);
int platform_class_cp_get_usb_voltage(unsigned int role, int *vusb);
int platform_class_cp_get_ibus_delta(int *val);
int platform_class_cp_get_ibus_total(int *val);
int platform_class_cp_get_errorhl_stat(unsigned int role, int *stat);
int platform_class_cp_enable_busucp(unsigned int role, bool en);
int platform_class_cp_set_fsw(unsigned int role, int fsw);
int platform_class_cp_set_default_fsw(unsigned int role);
int platform_class_cp_get_fsw(unsigned int role, int *fsw);
int platform_class_cp_get_fsw_step(unsigned int role, int *fsw_step);
int platform_class_cp_get_tdie(unsigned int role, int *tdie);
int platform_class_cp_set_qb(unsigned int role, bool en);
int platform_class_cp_set_rcp(unsigned int role, bool en);
int platform_class_cp_set_pmid2outuvp_th(unsigned int role, int cp_mode);
int platform_class_cp_set_vout2out_uvp(unsigned int role, bool en);
int platform_class_cp_set_revchg(unsigned int role, bool en);
int platform_class_cp_set_batovp_th(unsigned int role, int value);
int platform_class_cp_get_batovp_th(unsigned int role, int *value);
int platform_class_cp_set_manual_revchg_mode(unsigned int role, bool en);

#endif
