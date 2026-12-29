// SPDX-License-Identifier: GPL-2.0-only
/*
 * Wireless class. Wireless charger ICs register their ops per role, the
 * charging strategies reach them through the exported calls below, and the
 * class exposes the receiver state in sysfs.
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

#include "mca_platform_wireless_class.h"

#define MCA_LOG_TAG "wireless_class"

#define WLS_TX_FAN_SPEED_IGNORED	4

enum wireless_sysfs_attr_id {
	WLS_PROP_RX_VOUT,
	WLS_PROP_RX_VRECT,
	WLS_PROP_RX_IOUT,
	WLS_PROP_FW_VERSION,
	WLS_PROP_WLS_BIN,
	WLS_PROP_SLEEP_RX,
	WLS_PROP_TX_ADAPTER,
	WLS_PROP_BT_STATE,
	WLS_PROP_RX_CEP,
	WLS_PROP_RX_CR,
	WLS_PROP_TX_MAC,
	WLS_PROP_WLS_DIE_TEMP,
	WLS_PROP_WLS_TX_SPEED,
	WLS_PROP_RX_SS,
	WLS_PROP_RX_OFFSET,
	WLS_PROP_RX_SLEEP_MODE,
	WLS_PROP_TX_UUID,
};

struct platform_class_wireless_data {
	struct platform_class_wireless_ops *ops;
	void *data;
};

struct platform_wireless_dev {
	struct device *dev;
	u32 wireless_num;
	const char *wireless_dir_list[WIRELESS_ROLE_MAX];
	struct device *sysfs_dev[WIRELESS_ROLE_MAX];
	int role[WIRELESS_ROLE_MAX];
};

static_assert(offsetof(struct platform_wireless_dev, wireless_dir_list) == 0x10);
static_assert(offsetof(struct platform_wireless_dev, sysfs_dev) == 0x20);
static_assert(offsetof(struct platform_wireless_dev, role) == 0x30);

static struct platform_class_wireless_data platform_wireless_data[WIRELESS_ROLE_MAX];
static struct platform_wireless_dev *g_platform_wireless_dev;

int platform_class_wireless_register_ops(unsigned int role, void *data,
					 struct platform_class_wireless_ops *ops)
{
	if (role >= WIRELESS_ROLE_MAX || !data || !ops)
		return -EOPNOTSUPP;

	platform_wireless_data[role].data = data;
	platform_wireless_data[role].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_class_wireless_register_ops);

int platform_class_wireless_enable_reverse_chg(unsigned int role, bool enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->enable_reverse_chg)
		return -EOPNOTSUPP;

	return wls->ops->enable_reverse_chg(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_enable_reverse_chg);

int platform_class_wireless_is_present(unsigned int role, int *present)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->is_present)
		return -EOPNOTSUPP;

	return wls->ops->is_present(present, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_is_present);

int platform_class_wireless_set_vout(unsigned int role, int vout)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_vout)
		return -EOPNOTSUPP;

	return wls->ops->set_vout(vout, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_vout);

int platform_class_wireless_get_vout(unsigned int role, int *vout)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_vout)
		return -EOPNOTSUPP;

	return wls->ops->get_vout(vout, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_vout);

int platform_class_wireless_get_iout(unsigned int role, int *iout)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_iout)
		return -EOPNOTSUPP;

	return wls->ops->get_iout(iout, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_iout);

int platform_class_wireless_get_vrect(unsigned int role, int *vrect)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_vrect)
		return -EOPNOTSUPP;

	return wls->ops->get_vrect(vrect, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_vrect);

int platform_class_wireless_get_temp(unsigned int role, int *temp)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_temp)
		return -EOPNOTSUPP;

	return wls->ops->get_temp(temp, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_temp);

int platform_class_wireless_get_tx_adapter(unsigned int role, int *adapter)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_adapter)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_adapter(adapter, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_adapter);

int platform_class_wireless_get_tx_type(unsigned int role, int *tx_type)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_type)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_type(tx_type, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_type);

int platform_class_wireless_get_tx_adapter_by_i2c(unsigned int role, int *adapter)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_adapter_by_i2c)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_adapter_by_i2c(adapter, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_adapter_by_i2c);

int platform_class_wireless_set_enable_mode(unsigned int role, enum enable_wireless_type mode,
					    bool en)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_enable_mode)
		return -EOPNOTSUPP;

	return wls->ops->set_enable_mode(mode, en, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_enable_mode);

int platform_class_wireless_is_car_adapter(unsigned int role, bool *enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->is_car_adapter)
		return -EOPNOTSUPP;

	return wls->ops->is_car_adapter(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_is_car_adapter);

int platform_class_wireless_set_fw_bin(unsigned int role, const u8 *buf, int len)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_fw_bin)
		return -EOPNOTSUPP;

	return wls->ops->set_fw_bin(buf, len, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_fw_bin);

int platform_class_wireless_get_rx_rtx_mode(unsigned int role, int *mode)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_rtx_mode)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_rtx_mode(mode, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_rtx_mode);

int platform_class_wireless_get_rx_int_flag(unsigned int role, int *int_flag)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_int_flag)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_int_flag(int_flag, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_int_flag);

int platform_class_wireless_get_rx_power_mode(unsigned int role, u8 *power_mode)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_power_mode)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_power_mode(power_mode, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_power_mode);

int platform_class_wireless_get_tx_max_power(unsigned int role, u8 *max_power)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_max_power)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_max_power(max_power, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_max_power);

int platform_class_wireless_get_detected_freq(unsigned int role, int *freq)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_detected_freq)
		return -EOPNOTSUPP;

	return wls->ops->get_detected_freq(freq, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_detected_freq);

int platform_class_wireless_get_auth_value(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_auth_value)
		return -EOPNOTSUPP;

	return wls->ops->get_auth_value(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_auth_value);

int platform_class_wireless_set_adapter_voltage(unsigned int role, int voltage)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_adapter_voltage)
		return -EOPNOTSUPP;

	return wls->ops->set_adapter_voltage(voltage, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_adapter_voltage);

int platform_class_wireless_get_tx_uuid(unsigned int role, u8 *uuid)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_uuid)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_uuid(uuid, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_uuid);

int platform_class_wireless_set_fod_params(unsigned int role, int value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_fod_params)
		return -EOPNOTSUPP;

	return wls->ops->set_fod_params(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_fod_params);

int platform_class_wireless_get_rx_fastcharge_status(unsigned int role, u8 *fc_flag)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_fastcharge_status)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_fastcharge_status(fc_flag, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_fastcharge_status);

int platform_class_wireless_receive_transparent_data(unsigned int role, u8 *buf, int len,
						     int *rcv_len)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->receive_transparent_data)
		return -EOPNOTSUPP;

	return wls->ops->receive_transparent_data(buf, len, rcv_len, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_receive_transparent_data);

int platform_class_wireless_send_transparent_data(unsigned int role, u8 *buf, u8 len)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->send_transparent_data)
		return -EOPNOTSUPP;

	return wls->ops->send_transparent_data(buf, len, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_send_transparent_data);

int platform_class_wireless_get_ss_voltage(unsigned int role, int *ss_voltage)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_ss_voltage)
		return -EOPNOTSUPP;

	return wls->ops->get_ss_voltage(ss_voltage, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_ss_voltage);

int platform_class_wireless_do_renego(unsigned int role, u8 max_power)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->do_renego)
		return -EOPNOTSUPP;

	return wls->ops->do_renego(max_power, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_do_renego);

int platform_class_wireless_set_parallel_charge(unsigned int role, bool parallel)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_parallel_charge)
		return -EOPNOTSUPP;

	return wls->ops->set_parallel_charge(parallel, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_parallel_charge);

int platform_class_wireless_get_vout_setted(unsigned int role, int *vout_setted)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_vout_setted)
		return -EOPNOTSUPP;

	return wls->ops->get_vout_setted(vout_setted, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_vout_setted);

int platform_class_wireless_get_poweroff_err_code(unsigned int role, u8 *err_code)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_poweroff_err_code)
		return -EOPNOTSUPP;

	return wls->ops->get_poweroff_err_code(err_code, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_poweroff_err_code);

int platform_class_wireless_get_rx_err_code(unsigned int role, u8 *err_code, u8 *err_type)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_err_code)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_err_code(err_code, err_type, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_err_code);

int platform_class_wireless_get_tx_err_code(unsigned int role, u8 *err_code, u8 *err_type)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_err_code)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_err_code(err_code, err_type, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_err_code);

int platform_class_wireless_get_project_vendor(unsigned int role, int *project_vendor)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_project_vendor)
		return -EOPNOTSUPP;

	return wls->ops->get_project_vendor(project_vendor, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_project_vendor);

int platform_class_wireless_get_saved_fw_version(unsigned int role, char *buf)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_saved_fw_version)
		return -EOPNOTSUPP;

	return wls->ops->get_saved_fw_version(buf, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_saved_fw_version);

int platform_class_wireless_check_i2c_is_ok(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->check_i2c_is_ok)
		return -EOPNOTSUPP;

	return wls->ops->check_i2c_is_ok(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_check_i2c_is_ok);

int platform_class_wireless_enable_rev_fod(unsigned int role, bool enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->enable_rev_fod)
		return -EOPNOTSUPP;

	return wls->ops->enable_rev_fod(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_enable_rev_fod);

int platform_class_wireless_send_tx_q_value(unsigned int role, u8 value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->send_tx_q_value)
		return -EOPNOTSUPP;

	return wls->ops->send_tx_q_value(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_send_tx_q_value);

int platform_class_wireless_download_fw_from_bin(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->download_fw_from_bin)
		return -EOPNOTSUPP;

	return wls->ops->download_fw_from_bin(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_download_fw_from_bin);

int platform_class_wireless_erase_fw(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->erase_fw)
		return -EOPNOTSUPP;

	return wls->ops->erase_fw(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_erase_fw);

int platform_class_wireless_check_ic_fw_version(unsigned int role, u8 *check_result)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->check_ic_fw_version)
		return -EOPNOTSUPP;

	return wls->ops->check_ic_fw_version(check_result, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_check_ic_fw_version);

int platform_class_wireless_download_fw_from_image(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->download_fw_from_image)
		return -EOPNOTSUPP;

	return wls->ops->download_fw_from_image(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_download_fw_from_image);

int platform_class_wireless_set_confirm_data(unsigned int role, u8 confirm_data)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_confirm_data)
		return -EOPNOTSUPP;

	return wls->ops->set_confirm_data(wls->data, confirm_data);
}
EXPORT_SYMBOL(platform_class_wireless_set_confirm_data);

int platform_class_wireless_receive_test_cmd(unsigned int role, u8 *buf, int *len)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->receive_test_cmd)
		return -EOPNOTSUPP;

	return wls->ops->receive_test_cmd(buf, len, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_receive_test_cmd);

int platform_class_wireless_process_factory_cmd(unsigned int role, u8 cmd)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->process_factory_cmd)
		return -EOPNOTSUPP;

	return wls->ops->process_factory_cmd(cmd, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_process_factory_cmd);

int platform_class_wireless_get_hall_n_gpio_status(unsigned int role, bool *status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_hall_n_gpio_status)
		return -EOPNOTSUPP;

	return wls->ops->get_hall_n_gpio_status(status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_hall_n_gpio_status);

int platform_class_wireless_get_hall_s_gpio_status(unsigned int role, bool *status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_hall_s_gpio_status)
		return -EOPNOTSUPP;

	return wls->ops->get_hall_s_gpio_status(status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_hall_s_gpio_status);

int platform_class_wireless_get_magnetic_case_flag(unsigned int role, bool *status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_magnetic_case_flag)
		return -EOPNOTSUPP;

	return wls->ops->get_magnetic_case_flag(status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_magnetic_case_flag);

int platform_class_wireless_check_fw_update(unsigned int role, bool *update)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->check_fw_update)
		return -EOPNOTSUPP;

	return wls->ops->check_fw_update(update, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_check_fw_update);

int platform_class_wireless_set_debug_fod(unsigned int role, int *args, int count)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_debug_fod)
		return -EOPNOTSUPP;

	return wls->ops->set_debug_fod(args, count, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_debug_fod);

int platform_class_wireless_get_debug_fod_type(unsigned int role, enum wls_debug_set_fod_type *type)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_debug_fod_type)
		return -EOPNOTSUPP;

	return wls->ops->get_debug_fod_type(type, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_debug_fod_type);

int platform_class_wireless_set_debug_fod_params(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_debug_fod_params)
		return -EOPNOTSUPP;

	return wls->ops->set_debug_fod_params(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_debug_fod_params);

int platform_class_wireless_set_tx_cust_operation(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_tx_cust_operation)
		return -EOPNOTSUPP;

	return wls->ops->set_tx_cust_operation(wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_tx_cust_operation);

int platform_class_wireless_set_tx_fan_speed(unsigned int role, int value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_tx_fan_speed)
		return -EOPNOTSUPP;

	return wls->ops->set_tx_fan_speed(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_tx_fan_speed);

int platform_class_wireless_get_tx_fan_speed(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_fan_speed)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_fan_speed(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_fan_speed);

int platform_class_wireless_get_rx_offset(unsigned int role, int *rx_offset)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_offset)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_offset(rx_offset, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_offset);

int platform_class_wireless_set_rx_offset(unsigned int role, int rx_offset)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_rx_offset)
		return -EOPNOTSUPP;

	return wls->ops->set_rx_offset(rx_offset, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_rx_offset);

int platform_class_wireless_set_rx_sleep_mode(unsigned int role, int mode)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_rx_sleep_mode)
		return -EOPNOTSUPP;

	return wls->ops->set_rx_sleep_mode(mode, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_rx_sleep_mode);

int platform_class_wireless_set_rx_standby_mode(unsigned int role, int standby_enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_rx_standby_mode)
		return -EOPNOTSUPP;

	return wls->ops->set_rx_standby_mode(standby_enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_rx_standby_mode);

int platform_class_wireless_enable_vsys_ctrl(unsigned int role, bool enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->enable_vsys_ctrl)
		return -EOPNOTSUPP;

	return wls->ops->enable_vsys_ctrl(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_enable_vsys_ctrl);

int platform_class_wireless_get_trx_isense(unsigned int role, int *isense)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_trx_isense)
		return -EOPNOTSUPP;

	return wls->ops->get_trx_isense(isense, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_trx_isense);

int platform_class_wireless_get_trx_vrect(unsigned int role, int *vrect)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_trx_vrect)
		return -EOPNOTSUPP;

	return wls->ops->get_trx_vrect(vrect, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_trx_vrect);

int platform_class_wireless_get_phone_case_category(unsigned int role, int *status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_phone_case_category)
		return -EOPNOTSUPP;

	return wls->ops->get_phone_case_category(status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_phone_case_category);

int platform_class_wireless_set_phone_case_category(unsigned int role, int status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_phone_case_category)
		return -EOPNOTSUPP;

	return wls->ops->set_phone_case_category(status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_phone_case_category);

int platform_class_wireless_get_fw_upgrade_fail_info(unsigned int role, const char **fail_info)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_fw_upgrade_fail_info)
		return -EOPNOTSUPP;

	return wls->ops->get_fw_upgrade_fail_info(fail_info, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_fw_upgrade_fail_info);

int platform_class_wireless_get_rsv_eppmode_fail(unsigned int role, int *fail_info)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rsv_eppmode_fail)
		return -EOPNOTSUPP;

	return wls->ops->get_rsv_eppmode_fail(fail_info, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rsv_eppmode_fail);

int platform_class_wireless_switch_bridge(unsigned int role, u8 mode)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->switch_bridge)
		return -EOPNOTSUPP;

	return wls->ops->switch_bridge(mode, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_switch_bridge);

int platform_class_wireless_get_rx_brg_status(unsigned int role, u8 *brg_status)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_rx_brg_status)
		return -EOPNOTSUPP;

	return wls->ops->get_rx_brg_status(brg_status, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_rx_brg_status);

int platform_class_update_tx_magnetic_case_status(unsigned int role)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->update_tx_magnetic_case_status)
		return -EOPNOTSUPP;

	return wls->ops->update_tx_magnetic_case_status(wls->data);
}
EXPORT_SYMBOL(platform_class_update_tx_magnetic_case_status);

int platform_class_wireless_set_cp_mode(unsigned int role, int cp_mode)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_cp_mode)
		return -EOPNOTSUPP;

	return wls->ops->set_cp_mode(cp_mode, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_cp_mode);

int platform_class_wireless_set_external_boost_enable(unsigned int role, bool enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_external_boost_enable)
		return -EOPNOTSUPP;

	return wls->ops->set_external_boost_enable(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_external_boost_enable);

int platform_class_wireless_get_tx_vout(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_vout)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_vout(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_vout);

int platform_class_wireless_get_tx_iout(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_tx_iout)
		return -EOPNOTSUPP;

	return wls->ops->get_tx_iout(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_tx_iout);

int platform_class_wireless_get_pen_mac(unsigned int role, u64 *mac)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_mac)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_mac(mac, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_mac);

int platform_class_wireless_get_pen_soc(unsigned int role, int *soc)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_soc)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_soc(soc, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_soc);

int platform_class_wireless_get_pen_full_flag(unsigned int role, int *pen_full)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_full_flag)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_full_flag(pen_full, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_full_flag);

int platform_class_wireless_get_pen_up_hall_n(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_up_hall_n)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_up_hall_n(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_up_hall_n);

int platform_class_wireless_get_pen_down_hall_n(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_down_hall_n)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_down_hall_n(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_down_hall_n);

int platform_class_wireless_get_pen_up_hall_s(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_up_hall_s)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_up_hall_s(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_up_hall_s);

int platform_class_wireless_get_pen_down_hall_s(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_down_hall_s)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_down_hall_s(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_down_hall_s);

int platform_class_wireless_get_pen_hall_ppe_n(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_hall_ppe_n)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_hall_ppe_n(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_hall_ppe_n);

int platform_class_wireless_get_pen_hall_ppe_s(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_hall_ppe_s)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_hall_ppe_s(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_hall_ppe_s);

int platform_class_wireless_get_pen_place_err(unsigned int role, int *err_code)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_pen_place_err)
		return -EOPNOTSUPP;

	return wls->ops->get_pen_place_err(err_code, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_pen_place_err);

int platform_class_wireless_set_pen_place_err(unsigned int role, int err)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_pen_place_err)
		return -EOPNOTSUPP;

	return wls->ops->set_pen_place_err(err, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_pen_place_err);

int platform_class_wireless_set_hboost_enable(unsigned int role, int enable)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_hboost_enable)
		return -EOPNOTSUPP;

	return wls->ops->set_hboost_enable(enable, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_hboost_enable);

int platform_class_wireless_set_charge_type(unsigned int role, u8 type)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->set_charge_type)
		return -EOPNOTSUPP;

	return wls->ops->set_charge_type(type, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_set_charge_type);

int platform_class_wireless_get_reverse_chg_en(unsigned int role, int *value)
{
	struct platform_class_wireless_data *wls;

	if (role >= WIRELESS_ROLE_MAX)
		return -EOPNOTSUPP;

	wls = &platform_wireless_data[role];
	if (!wls || !wls->ops || !wls->ops->get_reverse_chg_en)
		return -EOPNOTSUPP;

	return wls->ops->get_reverse_chg_en(value, wls->data);
}
EXPORT_SYMBOL(platform_class_wireless_get_reverse_chg_en);

static ssize_t wireless_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t wireless_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count);

#define wireless_sysfs_attr_wo(_mode, _type, _name) \
{ \
	.attr = __ATTR(_name, _mode, NULL, wireless_sysfs_store), \
	.sysfs_attr_name = _type, \
}

static struct mca_sysfs_attr_info wireless_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(wireless_sysfs, 0440, WLS_PROP_RX_VOUT, rx_vout),
	mca_sysfs_attr_ro(wireless_sysfs, 0440, WLS_PROP_RX_VRECT, rx_vrect),
	mca_sysfs_attr_ro(wireless_sysfs, 0440, WLS_PROP_RX_IOUT, rx_iout),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_FW_VERSION, fw_version),
	wireless_sysfs_attr_wo(0220, WLS_PROP_WLS_BIN, wls_bin),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_SLEEP_RX, sleep_rx),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_TX_ADAPTER, tx_adapter),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_BT_STATE, bt_state),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_RX_CEP, rx_cep),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_RX_CR, rx_cr),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_TX_MAC, tx_mac),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_WLS_DIE_TEMP, wls_die_temp),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_WLS_TX_SPEED, wls_tx_speed),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_RX_SS, rx_ss),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_RX_OFFSET, rx_offset),
	mca_sysfs_attr_rw(wireless_sysfs, 0660, WLS_PROP_RX_SLEEP_MODE, rx_sleep_mode),
	mca_sysfs_attr_ro(wireless_sysfs, 0440, WLS_PROP_TX_UUID, tx_uuid),
};

#define WIRELESS_SYSFS_ATTRS_SIZE ARRAY_SIZE(wireless_sysfs_field_tbl)

static struct attribute *wireless_sysfs_attrs[WIRELESS_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group wireless_sysfs_attr_group = {
	.attrs = wireless_sysfs_attrs,
};

static ssize_t wireless_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	char fw_version[200] = { 0 };
	u8 uuid[4] = { 0 };
	int *role;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, wireless_sysfs_field_tbl,
					  WIRELESS_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("dev_driverdata is null\n");
		return -1;
	}

	mca_log_debug("dev_driverdata is %d\n", *role);

	switch (attr_info->sysfs_attr_name) {
	case WLS_PROP_RX_VOUT:
		platform_class_wireless_get_vout(*role, &val);
		break;
	case WLS_PROP_RX_VRECT:
		platform_class_wireless_get_vrect(*role, &val);
		break;
	case WLS_PROP_RX_IOUT:
		platform_class_wireless_get_iout(*role, &val);
		break;
	case WLS_PROP_FW_VERSION:
		platform_class_wireless_get_saved_fw_version(*role, fw_version);
		return scnprintf(buf, PAGE_SIZE, "%s\n", fw_version);
	case WLS_PROP_TX_ADAPTER:
		platform_class_wireless_get_tx_adapter(*role, &val);
		break;
	case WLS_PROP_WLS_DIE_TEMP:
		platform_class_wireless_get_temp(*role, &val);
		break;
	case WLS_PROP_WLS_TX_SPEED:
		platform_class_wireless_get_tx_fan_speed(*role, &val);
		break;
	case WLS_PROP_RX_SS:
		platform_class_wireless_get_ss_voltage(*role, &val);
		break;
	case WLS_PROP_RX_OFFSET:
		platform_class_wireless_get_rx_offset(*role, &val);
		break;
	case WLS_PROP_TX_UUID:
		platform_class_wireless_get_tx_uuid(*role, uuid);
		return scnprintf(buf, PAGE_SIZE, "%02x.%02x.%02x.%02x\n",
				 uuid[0], uuid[1], uuid[2], uuid[3]);
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t wireless_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	int *role;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, wireless_sysfs_field_tbl,
					  WIRELESS_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	role = dev_get_drvdata(dev);
	if (!role) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	mca_log_err("%s dev_driverdata is %d\n", __func__, *role);

	switch (attr_info->sysfs_attr_name) {
	case WLS_PROP_WLS_BIN:
		platform_class_wireless_set_fw_bin(*role, buf, count);
		break;
	case WLS_PROP_SLEEP_RX:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_wireless_set_enable_mode(*role, WLS_ENABLE_MODE_SLEEP, !!val);
		break;
	case WLS_PROP_WLS_TX_SPEED:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		if (val == WLS_TX_FAN_SPEED_IGNORED)
			mca_log_err("temporary WA for tx fan speed, not setting speed 4\n");
		else
			platform_class_wireless_set_tx_fan_speed(*role, val);
		break;
	case WLS_PROP_RX_OFFSET:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_wireless_set_rx_offset(*role, val);
		break;
	case WLS_PROP_RX_SLEEP_MODE:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_class_wireless_set_rx_sleep_mode(*role, val);
		break;
	default:
		break;
	}

	return count;
}

static void wireless_sysfs_create_group(struct platform_wireless_dev *w_dev)
{
	int num = min_t(u32, w_dev->wireless_num, WIRELESS_ROLE_MAX);
	const char *name, *role_name;
	int role, i;

	mca_sysfs_init_attrs(wireless_sysfs_attrs, wireless_sysfs_field_tbl,
			     WIRELESS_SYSFS_ATTRS_SIZE);

	for (i = 0; i < num; i++) {
		w_dev->sysfs_dev[i] = mca_sysfs_create_group("xm_power",
							     w_dev->wireless_dir_list[i],
							     &wireless_sysfs_attr_group);
		if (!w_dev->sysfs_dev[i])
			mca_log_err("creat wireless[%d] sysfs fail\n", i);
	}

	for (i = 0; i < num; i++) {
		if (!w_dev->sysfs_dev[i])
			continue;

		name = dev_name(w_dev->sysfs_dev[i]);
		if (strstr(name, "master")) {
			role = WIRELESS_ROLE_MASTER;
			role_name = "master";
		} else if (strstr(name, "slave")) {
			role = WIRELESS_ROLE_SLAVE;
			role_name = "slave";
		} else {
			continue;
		}

		w_dev->role[role] = role;
		dev_set_drvdata(w_dev->sysfs_dev[i], &w_dev->role[role]);
		mca_log_err("success match wireless_dev_name = %s, wireless_dev_list[%d]=%s\n",
			    name, role, role_name);
	}
}

static int platform_wireless_dev_parse_dt(struct platform_wireless_dev *w_dev)
{
	struct device_node *node = w_dev->dev->of_node;
	int ret, count, i;

	if (!node) {
		mca_log_err("device tree info missing\n");
		return -1;
	}

	ret = mca_parse_dts_u32(node, "wireless-num", &w_dev->wireless_num, 1);
	if (ret) {
		mca_log_err("get wireless-num fail\n");
		return ret;
	}

	count = mca_parse_dts_count_strings(node, "wireless-dir-list", WIRELESS_ROLE_MAX, 1);
	mca_log_err("wireless dir list max count: %d, %d\n", count, w_dev->wireless_num);
	if (count != w_dev->wireless_num)
		mca_log_err("wireless_num can't match wireless_dir_list count\n");

	for (i = 0; i < count; i++) {
		ret = mca_parse_dts_string_index(node, "wireless-dir-list", i,
						 &w_dev->wireless_dir_list[i]);
		if (ret < 0) {
			mca_log_err("Unable to read wireless-dir-list strings[%d]\n", i);
			return ret;
		}
	}

	mca_log_info("%s success\n", __func__);

	return 0;
}

static int platform_wireless_class_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct platform_wireless_dev *w_dev;
	int ret;

	mca_log_err("begin cnt %d\n", ++probe_cnt);

	w_dev = devm_kzalloc(&pdev->dev, sizeof(*w_dev), GFP_KERNEL);
	if (!w_dev)
		return -ENOMEM;

	w_dev->dev = &pdev->dev;
	platform_set_drvdata(pdev, w_dev);

	ret = platform_wireless_dev_parse_dt(w_dev);
	if (ret < 0) {
		mca_log_err("%s Couldn't parse device tree rc=%d\n", __func__, ret);
		return ret;
	}

	g_platform_wireless_dev = w_dev;
	wireless_sysfs_create_group(w_dev);

	mca_log_err("success %d\n", ++probe_cnt);

	return 0;
}

static void platform_wireless_class_remove(struct platform_device *pdev)
{
}

static void platform_wireless_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,platform_wireless" },
	{ },
};

static struct platform_driver platform_wireless_class_driver = {
	.driver = {
		.name = "platform_wireless_class",
		.of_match_table = match_table,
	},
	.probe = platform_wireless_class_probe,
	.remove = platform_wireless_class_remove,
	.shutdown = platform_wireless_class_shutdown,
};
module_platform_driver(platform_wireless_class_driver);

MODULE_DESCRIPTION("platform wireless charge class");
MODULE_AUTHOR("wuliyang@xiaomi.com");
MODULE_LICENSE("GPL v2");
