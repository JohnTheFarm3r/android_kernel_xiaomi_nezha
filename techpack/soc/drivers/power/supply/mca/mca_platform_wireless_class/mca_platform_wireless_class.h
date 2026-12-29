/* SPDX-License-Identifier: GPL-2.0-only */
/* Wireless class: wireless charger ICs register their ops per role. */
#ifndef __MCA_PLATFORM_WIRELESS_CLASS_H__
#define __MCA_PLATFORM_WIRELESS_CLASS_H__

#include <linux/stddef.h>
#include <linux/types.h>

#define WIRELESS_ROLE_MASTER	0
#define WIRELESS_ROLE_SLAVE	1
#define WIRELESS_ROLE_MAX	2

/* Each caller holds one bit of the receiver disable vote. */
enum enable_wireless_type {
	/* Name keeps the symbol version of prebuilt nuvolta_1671. */
	WLS_ENABLE_MODE_KOLJHILHOKJ = 1,
	WLS_ENABLE_MODE_USB = 2,
	WLS_ENABLE_MODE_SLEEP = 4,
	WLS_ENABLE_MODE_FW = 8,
};

enum wls_debug_set_fod_type {
	WLS_DEBUG_SET_FOD_NONE,
	WLS_DEBUG_SET_ONE_EPP_FOD,
	WLS_DEBUG_SET_ALL_EPP_FOD,
	WLS_DEBUG_SET_ALL_FOD,
};

struct platform_class_wireless_ops {
	int (*enable_reverse_chg)(bool enable, void *data);
	int (*is_present)(int *present, void *data);
	int (*set_vout)(int vout, void *data);
	int (*get_vout)(int *vout, void *data);
	int (*get_iout)(int *iout, void *data);
	int (*get_vrect)(int *vrect, void *data);
	int (*get_temp)(int *temp, void *data);
	int (*get_tx_adapter)(int *adapter, void *data);
	int (*get_tx_type)(int *tx_type, void *data);
	int (*get_tx_adapter_by_i2c)(int *adapter, void *data);
	int (*set_enable_mode)(enum enable_wireless_type mode, bool en, void *data);
	int (*is_car_adapter)(bool *enable, void *data);
	int (*set_fw_bin)(const u8 *buf, int len, void *data);
	int (*get_rx_rtx_mode)(int *mode, void *data);
	int (*get_rx_int_flag)(int *int_flag, void *data);
	int (*get_rx_power_mode)(u8 *power_mode, void *data);
	int (*get_tx_max_power)(u8 *max_power, void *data);
	int (*get_detected_freq)(int *freq, void *data);
	int (*get_auth_value)(int *value, void *data);
	int (*set_adapter_voltage)(int voltage, void *data);
	int (*get_tx_uuid)(u8 *uuid, void *data);
	int (*set_fod_params)(int value, void *data);
	int (*get_rx_fastcharge_status)(u8 *fc_flag, void *data);
	int (*receive_transparent_data)(u8 *buf, int len, int *rcv_len, void *data);
	int (*send_transparent_data)(u8 *buf, u8 len, void *data);
	int (*get_ss_voltage)(int *ss_voltage, void *data);
	int (*do_renego)(u8 max_power, void *data);
	int (*set_parallel_charge)(bool parallel, void *data);
	int (*get_vout_setted)(int *vout_setted, void *data);
	int (*get_poweroff_err_code)(u8 *err_code, void *data);
	int (*get_rx_err_code)(u8 *err_code, u8 *err_type, void *data);
	int (*get_tx_err_code)(u8 *err_code, u8 *err_type, void *data);
	int (*get_project_vendor)(int *project_vendor, void *data);
	int (*get_saved_fw_version)(char *buf, void *data);
	int (*check_i2c_is_ok)(void *data);
	int (*enable_rev_fod)(bool enable, void *data);
	int (*send_tx_q_value)(u8 value, void *data);
	int (*download_fw_from_bin)(void *data);
	int (*erase_fw)(void *data);
	int (*check_ic_fw_version)(u8 *check_result, void *data);
	int (*download_fw_from_image)(void *data);
	int (*set_confirm_data)(void *data, u8 confirm_data);
	int (*receive_test_cmd)(u8 *buf, int *len, void *data);
	int (*process_factory_cmd)(u8 cmd, void *data);
	int (*get_hall_n_gpio_status)(bool *status, void *data);
	int (*get_hall_s_gpio_status)(bool *status, void *data);
	int (*get_magnetic_case_flag)(bool *status, void *data);
	int (*check_fw_update)(bool *update, void *data);
	int (*set_debug_fod)(int *args, int count, void *data);
	int (*get_debug_fod_type)(enum wls_debug_set_fod_type *type, void *data);
	int (*set_debug_fod_params)(void *data);
	int (*set_tx_cust_operation)(void *data);
	int (*set_tx_fan_speed)(int value, void *data);
	int (*get_tx_fan_speed)(int *value, void *data);
	int (*get_rx_offset)(int *rx_offset, void *data);
	int (*set_rx_offset)(int rx_offset, void *data);
	int (*set_rx_sleep_mode)(int mode, void *data);
	int (*set_rx_standby_mode)(int standby_enable, void *data);
	int (*enable_vsys_ctrl)(bool enable, void *data);
	int (*get_trx_isense)(int *isense, void *data);
	int (*get_trx_vrect)(int *vrect, void *data);
	int (*get_phone_case_category)(int *status, void *data);
	int (*set_phone_case_category)(int status, void *data);
	int (*get_fw_upgrade_fail_info)(const char **fail_info, void *data);
	int (*get_rsv_eppmode_fail)(int *fail_info, void *data);
	int (*switch_bridge)(u8 mode, void *data);
	int (*get_rx_brg_status)(u8 *brg_status, void *data);
	int (*update_tx_magnetic_case_status)(void *data);
	int (*set_cp_mode)(int cp_mode, void *data);
	int (*set_external_boost_enable)(bool enable, void *data);
	int (*get_tx_vout)(int *value, void *data);
	int (*get_tx_iout)(int *value, void *data);
	int (*get_pen_mac)(u64 *mac, void *data);
	int (*get_pen_soc)(int *soc, void *data);
	int (*get_pen_full_flag)(int *pen_full, void *data);
	int (*get_pen_up_hall_n)(int *value, void *data);
	int (*get_pen_down_hall_n)(int *value, void *data);
	int (*get_pen_up_hall_s)(int *value, void *data);
	int (*get_pen_down_hall_s)(int *value, void *data);
	int (*get_pen_hall_ppe_n)(int *value, void *data);
	int (*get_pen_hall_ppe_s)(int *value, void *data);
	int (*get_pen_place_err)(int *err_code, void *data);
	int (*set_pen_place_err)(int err, void *data);
	int (*set_hboost_enable)(int enable, void *data);
	int (*set_charge_type)(u8 type, void *data);
	int (*get_reverse_chg_en)(int *value, void *data);
};

static_assert(sizeof(struct platform_class_wireless_ops) == 0x2b0);

int platform_class_wireless_register_ops(unsigned int role, void *data,
					 struct platform_class_wireless_ops *ops);
int platform_class_wireless_enable_reverse_chg(unsigned int role, bool enable);
int platform_class_wireless_is_present(unsigned int role, int *present);
int platform_class_wireless_set_vout(unsigned int role, int vout);
int platform_class_wireless_get_vout(unsigned int role, int *vout);
int platform_class_wireless_get_iout(unsigned int role, int *iout);
int platform_class_wireless_get_vrect(unsigned int role, int *vrect);
int platform_class_wireless_get_temp(unsigned int role, int *temp);
int platform_class_wireless_get_tx_adapter(unsigned int role, int *adapter);
int platform_class_wireless_get_tx_type(unsigned int role, int *tx_type);
int platform_class_wireless_get_tx_adapter_by_i2c(unsigned int role, int *adapter);
int platform_class_wireless_set_enable_mode(unsigned int role, enum enable_wireless_type mode,
					    bool en);
int platform_class_wireless_is_car_adapter(unsigned int role, bool *enable);
int platform_class_wireless_set_fw_bin(unsigned int role, const u8 *buf, int len);
int platform_class_wireless_get_rx_rtx_mode(unsigned int role, int *mode);
int platform_class_wireless_get_rx_int_flag(unsigned int role, int *int_flag);
int platform_class_wireless_get_rx_power_mode(unsigned int role, u8 *power_mode);
int platform_class_wireless_get_tx_max_power(unsigned int role, u8 *max_power);
int platform_class_wireless_get_detected_freq(unsigned int role, int *freq);
int platform_class_wireless_get_auth_value(unsigned int role, int *value);
int platform_class_wireless_set_adapter_voltage(unsigned int role, int voltage);
int platform_class_wireless_get_tx_uuid(unsigned int role, u8 *uuid);
int platform_class_wireless_set_fod_params(unsigned int role, int value);
int platform_class_wireless_get_rx_fastcharge_status(unsigned int role, u8 *fc_flag);
int platform_class_wireless_receive_transparent_data(unsigned int role, u8 *buf, int len,
						     int *rcv_len);
int platform_class_wireless_send_transparent_data(unsigned int role, u8 *buf, u8 len);
int platform_class_wireless_get_ss_voltage(unsigned int role, int *ss_voltage);
int platform_class_wireless_do_renego(unsigned int role, u8 max_power);
int platform_class_wireless_set_parallel_charge(unsigned int role, bool parallel);
int platform_class_wireless_get_vout_setted(unsigned int role, int *vout_setted);
int platform_class_wireless_get_poweroff_err_code(unsigned int role, u8 *err_code);
int platform_class_wireless_get_rx_err_code(unsigned int role, u8 *err_code, u8 *err_type);
int platform_class_wireless_get_tx_err_code(unsigned int role, u8 *err_code, u8 *err_type);
int platform_class_wireless_get_project_vendor(unsigned int role, int *project_vendor);
int platform_class_wireless_get_saved_fw_version(unsigned int role, char *buf);
int platform_class_wireless_check_i2c_is_ok(unsigned int role);
int platform_class_wireless_enable_rev_fod(unsigned int role, bool enable);
int platform_class_wireless_send_tx_q_value(unsigned int role, u8 value);
int platform_class_wireless_download_fw_from_bin(unsigned int role);
int platform_class_wireless_erase_fw(unsigned int role);
int platform_class_wireless_check_ic_fw_version(unsigned int role, u8 *check_result);
int platform_class_wireless_download_fw_from_image(unsigned int role);
int platform_class_wireless_set_confirm_data(unsigned int role, u8 confirm_data);
int platform_class_wireless_receive_test_cmd(unsigned int role, u8 *buf, int *len);
int platform_class_wireless_process_factory_cmd(unsigned int role, u8 cmd);
int platform_class_wireless_get_hall_n_gpio_status(unsigned int role, bool *status);
int platform_class_wireless_get_hall_s_gpio_status(unsigned int role, bool *status);
int platform_class_wireless_get_magnetic_case_flag(unsigned int role, bool *status);
int platform_class_wireless_check_fw_update(unsigned int role, bool *update);
int platform_class_wireless_set_debug_fod(unsigned int role, int *args, int count);
int platform_class_wireless_get_debug_fod_type(unsigned int role,
					       enum wls_debug_set_fod_type *type);
int platform_class_wireless_set_debug_fod_params(unsigned int role);
int platform_class_wireless_set_tx_cust_operation(unsigned int role);
int platform_class_wireless_set_tx_fan_speed(unsigned int role, int value);
int platform_class_wireless_get_tx_fan_speed(unsigned int role, int *value);
int platform_class_wireless_get_rx_offset(unsigned int role, int *rx_offset);
int platform_class_wireless_set_rx_offset(unsigned int role, int rx_offset);
int platform_class_wireless_set_rx_sleep_mode(unsigned int role, int mode);
int platform_class_wireless_set_rx_standby_mode(unsigned int role, int standby_enable);
int platform_class_wireless_enable_vsys_ctrl(unsigned int role, bool enable);
int platform_class_wireless_get_trx_isense(unsigned int role, int *isense);
int platform_class_wireless_get_trx_vrect(unsigned int role, int *vrect);
int platform_class_wireless_get_phone_case_category(unsigned int role, int *status);
int platform_class_wireless_set_phone_case_category(unsigned int role, int status);
int platform_class_wireless_get_fw_upgrade_fail_info(unsigned int role, const char **fail_info);
int platform_class_wireless_get_rsv_eppmode_fail(unsigned int role, int *fail_info);
int platform_class_wireless_switch_bridge(unsigned int role, u8 mode);
int platform_class_wireless_get_rx_brg_status(unsigned int role, u8 *brg_status);
int platform_class_update_tx_magnetic_case_status(unsigned int role);
int platform_class_wireless_set_cp_mode(unsigned int role, int cp_mode);
int platform_class_wireless_set_external_boost_enable(unsigned int role, bool enable);
int platform_class_wireless_get_tx_vout(unsigned int role, int *value);
int platform_class_wireless_get_tx_iout(unsigned int role, int *value);
int platform_class_wireless_get_pen_mac(unsigned int role, u64 *mac);
int platform_class_wireless_get_pen_soc(unsigned int role, int *soc);
int platform_class_wireless_get_pen_full_flag(unsigned int role, int *pen_full);
int platform_class_wireless_get_pen_up_hall_n(unsigned int role, int *value);
int platform_class_wireless_get_pen_down_hall_n(unsigned int role, int *value);
int platform_class_wireless_get_pen_up_hall_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_down_hall_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall_ppe_n(unsigned int role, int *value);
int platform_class_wireless_get_pen_hall_ppe_s(unsigned int role, int *value);
int platform_class_wireless_get_pen_place_err(unsigned int role, int *err_code);
int platform_class_wireless_set_pen_place_err(unsigned int role, int err);
int platform_class_wireless_set_hboost_enable(unsigned int role, int enable);
int platform_class_wireless_set_charge_type(unsigned int role, u8 type);
int platform_class_wireless_get_reverse_chg_en(unsigned int role, int *value);

#endif
