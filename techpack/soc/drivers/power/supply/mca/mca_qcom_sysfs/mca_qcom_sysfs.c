// SPDX-License-Identifier: GPL-2.0-only
/*
 * qcom-battery class: charger, adapter, wireless and fuel gauge state for userspace, read from
 * the mca charging stack.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_qcom_sysfs"

#define MCA_STRATEGY_BUCKCHG		0
#define MCA_STRATEGY_QUICKCHG		1
#define MCA_STRATEGY_WIRELESS		2
#define MCA_STRATEGY_STATUS_ONLINE	0
#define MCA_STRATEGY_STATUS_QC_TYPE	4
#define MCA_STRATEGY_STATUS_POWER_MAX	9
#define MCA_ADAPTER_PORT		5

struct mca_qcom_sysfs {
	struct device *dev;
	struct class qcom_class;
};

extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int protocol_class_get_adapter_type(int port, int *type) __weak;
extern int protocol_class_get_adapter_verified(int port, int *val) __weak;
extern int protocol_class_set_adapter_verified(int port, int val) __weak;
extern int protocol_class_pd_get_cid_status(int port, u8 *val) __weak;
extern int protocol_class_pd_get_cc_toggle(int port, u8 *val) __weak;
extern int protocol_class_pd_set_cc_toggle(int port, bool en) __weak;
extern int protocol_class_pd_get_has_dp(int port, u8 *val) __weak;
extern int strategy_class_wireless_ops_get_wls_type(int *type) __weak;
extern int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate) __weak;
extern int strategy_class_fg_get_soh(int *soh) __weak;
extern int platform_class_buckchg_ops_is_support_cid(int role, bool *support) __weak;
extern int platform_class_buckchg_ops_get_pack_ibat(int role, int *ibat) __weak;
extern int platform_class_buckchg_ops_get_ship_mode(int role, u8 *mode) __weak;
extern int platform_class_buckchg_ops_set_ship_mode(int role, bool en) __weak;
extern int platform_class_cp_get_ovpgate_status(int role, bool *en) __weak;
extern int platform_class_cp_enable_ovpgate(int role, bool en) __weak;
extern int platform_class_wireless_get_saved_fw_version(int role, char *ver) __weak;
extern int platform_class_wireless_get_hall_n_gpio_status(int role, bool *val) __weak;
extern int platform_class_wireless_get_hall_s_gpio_status(int role, bool *val) __weak;
extern int platform_class_wireless_get_tx_adapter(int role, int *val) __weak;
extern int platform_class_wireless_get_vout(int role, int *val) __weak;
extern int platform_class_wireless_get_vrect(int role, int *val) __weak;
extern int platform_class_wireless_get_iout(int role, int *val) __weak;
extern int platform_class_wireless_get_ss_voltage(int role, int *val) __weak;
extern int platform_class_wireless_get_phone_case_category(int role, int *val) __weak;
extern int platform_class_wireless_set_phone_case_category(int role, int val) __weak;
extern int mca_wireless_rev_update_fw_version(int val) __weak;
extern int mca_wireless_rev_get_reverse_chg(bool *en) __weak;
extern int mca_wireless_rev_enable_reverse_charge(bool en) __weak;
extern int mca_wireless_rev_set_user_reverse_chg(bool en) __weak;
extern int mca_wireless_rev_get_reverse_chg_state(int *state) __weak;
extern int mca_get_wls_charger_thermal_remove(bool *en) __weak;
extern int mca_set_wls_charger_thermal_remove(bool en) __weak;

static const char * const power_supply_usb_type_text[] = {
	"Unknown", "SDP", "CDP", "DCP", "USB_FLOAT", "HVDCP", "HVDCP_3", "HVDCP_3_B",
	"HVDCP_3P5", "C", "PD", "PD_PPS", "PD_PPS", "Unknown", "ACA", "DCP",
};

static const char * const power_supply_wls_type_text[] = {
	"Unknown", "BPP", "EPP", "HPP",
};

static const char *usb_type_name(unsigned int type)
{
	return type < ARRAY_SIZE(power_supply_usb_type_text) ?
	       power_supply_usb_type_text[type] : "Unknown";
}

static ssize_t wireless_type_show(const struct class *c, const struct class_attribute *attr,
				  char *buf)
{
	const char *name;
	int type = 0, ret;

	ret = strategy_class_wireless_ops_get_wls_type(&type);
	if (ret < 0)
		return ret;

	name = (unsigned int)type < ARRAY_SIZE(power_supply_wls_type_text) ?
	       power_supply_wls_type_text[type] : "Unknown";
	mca_log_info("wireless type = %s\n", name);

	return sysfs_emit(buf, "%s\n", name);
}
static CLASS_ATTR_RO(wireless_type);

static ssize_t real_type_show(const struct class *c, const struct class_attribute *attr,
			      char *buf)
{
	int type = 0, ret;

	ret = protocol_class_get_adapter_type(MCA_ADAPTER_PORT, &type);
	if (ret < 0)
		return ret;

	mca_log_info("real type = %s\n", usb_type_name(type));

	return sysfs_emit(buf, "%s\n", usb_type_name(type));
}
static CLASS_ATTR_RO(real_type);

/* adapter authentication is done elsewhere, the class always reports an authentic battery */
static ssize_t authentic_show(const struct class *c, const struct class_attribute *attr,
			      char *buf)
{
	return sysfs_emit(buf, "%d\n", 1);
}

static ssize_t authentic_store(const struct class *c, const struct class_attribute *attr,
			       const char *buf, size_t count)
{
	return count;
}
static CLASS_ATTR_RW(authentic);

static ssize_t slave_authentic_show(const struct class *c, const struct class_attribute *attr,
				    char *buf)
{
	return sysfs_emit(buf, "%d\n", 1);
}

static ssize_t slave_authentic_store(const struct class *c, const struct class_attribute *attr,
				     const char *buf, size_t count)
{
	return count;
}
static CLASS_ATTR_RW(slave_authentic);

static ssize_t pd_verifed_show(const struct class *c, const struct class_attribute *attr,
			       char *buf)
{
	int val = 0, ret;

	ret = protocol_class_get_adapter_verified(0, &val);
	if (ret < 0)
		return ret;

	mca_log_info("show pd_verifed = %d\n", val);

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t pd_verifed_store(const struct class *c, const struct class_attribute *attr,
				const char *buf, size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	mca_log_info("store pd_verifed = %d\n", val);
	ret = protocol_class_set_adapter_verified(0, val);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(pd_verifed);

static ssize_t quick_charge_type_show(const struct class *c, const struct class_attribute *attr,
				      char *buf)
{
	int type = 0, wls_online = 0;

	mca_strategy_func_get_status(MCA_STRATEGY_QUICKCHG, MCA_STRATEGY_STATUS_QC_TYPE, &type);
	if (!type)
		mca_strategy_func_get_status(MCA_STRATEGY_BUCKCHG, MCA_STRATEGY_STATUS_QC_TYPE,
					     &type);
	mca_strategy_func_get_status(MCA_STRATEGY_WIRELESS, MCA_STRATEGY_STATUS_ONLINE,
				     &wls_online);
	if (wls_online)
		mca_strategy_func_get_status(MCA_STRATEGY_WIRELESS, MCA_STRATEGY_STATUS_QC_TYPE,
					     &type);

	return sysfs_emit(buf, "%d\n", type);
}
static CLASS_ATTR_RO(quick_charge_type);

static ssize_t power_max_show(const struct class *c, const struct class_attribute *attr,
			      char *buf)
{
	int wls_online = 0, power = 0;

	mca_strategy_func_get_status(MCA_STRATEGY_WIRELESS, MCA_STRATEGY_STATUS_ONLINE,
				     &wls_online);
	if (wls_online)
		mca_strategy_func_get_status(MCA_STRATEGY_WIRELESS,
					     MCA_STRATEGY_STATUS_POWER_MAX, &power);

	return sysfs_emit(buf, "%d\n", power);
}
static CLASS_ATTR_RO(power_max);

static ssize_t soc_decimal_show(const struct class *c, const struct class_attribute *attr,
				char *buf)
{
	int soc_decimal = 0, rate = 0;

	strategy_class_fg_ops_get_soc_decimal(&soc_decimal, &rate);

	return sysfs_emit(buf, "%d\n", soc_decimal);
}
static CLASS_ATTR_RO(soc_decimal);

static ssize_t soc_decimal_rate_show(const struct class *c, const struct class_attribute *attr,
				     char *buf)
{
	int soc_decimal = 0, rate = 0;

	strategy_class_fg_ops_get_soc_decimal(&soc_decimal, &rate);

	return sysfs_emit(buf, "%d\n", rate);
}
static CLASS_ATTR_RO(soc_decimal_rate);

static ssize_t usb_real_type_show(const struct class *c, const struct class_attribute *attr,
				  char *buf)
{
	int type = 0, ret;

	ret = protocol_class_get_adapter_type(MCA_ADAPTER_PORT, &type);
	if (ret < 0)
		return ret;

	mca_log_info("usb real type = %s\n", usb_type_name(type));

	return sysfs_emit(buf, "%s\n", usb_type_name(type));
}
static CLASS_ATTR_RO(usb_real_type);

static ssize_t otg_ui_support_show(const struct class *c, const struct class_attribute *attr,
				   char *buf)
{
	bool support = false;

	platform_class_buckchg_ops_is_support_cid(0, &support);

	return sysfs_emit(buf, "%d\n", support);
}
static CLASS_ATTR_RO(otg_ui_support);

static ssize_t cid_status_show(const struct class *c, const struct class_attribute *attr,
			       char *buf)
{
	u8 val = 0;
	int ret;

	ret = protocol_class_pd_get_cid_status(0, &val);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", val);
}
static CLASS_ATTR_RO(cid_status);

static ssize_t cc_toggle_show(const struct class *c, const struct class_attribute *attr,
			      char *buf)
{
	u8 val = 0;
	int ret;

	ret = protocol_class_pd_get_cc_toggle(0, &val);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t cc_toggle_store(const struct class *c, const struct class_attribute *attr,
			       const char *buf, size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	ret = protocol_class_pd_set_cc_toggle(0, val != 0);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(cc_toggle);

static ssize_t has_dp_show(const struct class *c, const struct class_attribute *attr, char *buf)
{
	u8 val = 0;
	int ret;

	ret = protocol_class_pd_get_has_dp(0, &val);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", val);
}
static CLASS_ATTR_RO(has_dp);

static ssize_t dam_ovpgate_show(const struct class *c, const struct class_attribute *attr,
				char *buf)
{
	bool en = false;
	int ret;

	ret = platform_class_cp_get_ovpgate_status(0, &en);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", en);
}

static ssize_t dam_ovpgate_store(const struct class *c, const struct class_attribute *attr,
				 const char *buf, size_t count)
{
	bool en = false;
	int ret;

	if (kstrtobool(buf, &en))
		return -EINVAL;

	ret = platform_class_cp_enable_ovpgate(0, en);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(dam_ovpgate);

static ssize_t pmic_ibat_show(const struct class *c, const struct class_attribute *attr,
			      char *buf)
{
	int ibat = 0, ret;

	ret = platform_class_buckchg_ops_get_pack_ibat(0, &ibat);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", ibat);
}
static CLASS_ATTR_RO(pmic_ibat);

static ssize_t wireless_chip_fw_show(const struct class *c, const struct class_attribute *attr,
				     char *buf)
{
	char ver[16] = { 0 };
	int ret;

	ret = platform_class_wireless_get_saved_fw_version(0, ver);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%s\n", ver);
}

static ssize_t wireless_chip_fw_store(const struct class *c, const struct class_attribute *attr,
				      const char *buf, size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	ret = mca_wireless_rev_update_fw_version(val);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(wireless_chip_fw);

static ssize_t reverse_chg_mode_show(const struct class *c, const struct class_attribute *attr,
				     char *buf)
{
	bool en = false;
	int ret;

	ret = mca_wireless_rev_get_reverse_chg(&en);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", en);
}

static ssize_t reverse_chg_mode_store(const struct class *c, const struct class_attribute *attr,
				      const char *buf, size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	mca_wireless_rev_enable_reverse_charge(val != 0);
	mca_log_err("store reverse_chg_mode = %d\n", val);
	ret = mca_wireless_rev_set_user_reverse_chg(val != 0);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(reverse_chg_mode);

static ssize_t reverse_chg_state_show(const struct class *c, const struct class_attribute *attr,
				      char *buf)
{
	int state = 0, ret;

	ret = mca_wireless_rev_get_reverse_chg_state(&state);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", state);
}
static CLASS_ATTR_RO(reverse_chg_state);

static ssize_t magnetic_case_flag_n_show(const struct class *c,
					 const struct class_attribute *attr, char *buf)
{
	bool val = false;
	int ret;

	ret = platform_class_wireless_get_hall_n_gpio_status(0, &val);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", val);
}
static CLASS_ATTR_RO(magnetic_case_flag_n);

static ssize_t magnetic_case_flag_s_show(const struct class *c,
					 const struct class_attribute *attr, char *buf)
{
	bool val = false;
	int ret;

	ret = platform_class_wireless_get_hall_s_gpio_status(0, &val);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", val);
}
static CLASS_ATTR_RO(magnetic_case_flag_s);

#define WLS_INT_ATTR(_name, _get)							\
static ssize_t _name##_show(const struct class *c, const struct class_attribute *attr,	\
			    char *buf)							\
{											\
	int val = 0, ret;								\
											\
	ret = _get(0, &val);								\
	if (ret < 0)									\
		return ret;								\
											\
	return sysfs_emit(buf, "%d\n", val);						\
}											\
static CLASS_ATTR_RO(_name)

WLS_INT_ATTR(tx_adapter, platform_class_wireless_get_tx_adapter);
WLS_INT_ATTR(rx_vout, platform_class_wireless_get_vout);
WLS_INT_ATTR(rx_vrect, platform_class_wireless_get_vrect);
WLS_INT_ATTR(rx_iout, platform_class_wireless_get_iout);
WLS_INT_ATTR(rx_ss, platform_class_wireless_get_ss_voltage);

static ssize_t shipmode_count_reset_show(const struct class *c,
					 const struct class_attribute *attr, char *buf)
{
	u8 mode = 0;
	int ret;

	ret = platform_class_buckchg_ops_get_ship_mode(0, &mode);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%u\n", mode);
}

static ssize_t shipmode_count_reset_store(const struct class *c,
					  const struct class_attribute *attr, const char *buf,
					  size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	ret = platform_class_buckchg_ops_set_ship_mode(0, val != 0);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(shipmode_count_reset);

static ssize_t wls_thermal_remove_show(const struct class *c,
				       const struct class_attribute *attr, char *buf)
{
	bool en = false;
	int ret;

	ret = mca_get_wls_charger_thermal_remove(&en);
	if (ret < 0)
		return ret;

	return sysfs_emit(buf, "%d\n", en);
}

static ssize_t wls_thermal_remove_store(const struct class *c,
					const struct class_attribute *attr, const char *buf,
					size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	ret = mca_set_wls_charger_thermal_remove(val != 0);
	mca_log_err("store wls_thermal_remove = %d\n", val);

	return ret < 0 ? ret : count;
}
static CLASS_ATTR_RW(wls_thermal_remove);

static ssize_t hall_phone_case_show(const struct class *c, const struct class_attribute *attr,
				    char *buf)
{
	int val = 0;

	platform_class_wireless_get_phone_case_category(0, &val);

	return sysfs_emit(buf, "%d\n", val);
}

static ssize_t hall_phone_case_store(const struct class *c, const struct class_attribute *attr,
				     const char *buf, size_t count)
{
	int val = 0, ret;

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	ret = platform_class_wireless_set_phone_case_category(0, val);
	if (ret < 0)
		return ret;

	mca_log_err("store hall_phone_case = %d\n", val);

	return count;
}
static CLASS_ATTR_RW(hall_phone_case);

static ssize_t soh_show(const struct class *c, const struct class_attribute *attr, char *buf)
{
	int soh = 0;

	strategy_class_fg_get_soh(&soh);

	return sysfs_emit(buf, "%d\n", soh);
}
static CLASS_ATTR_RO(soh);

static struct attribute *mca_qcom_sysfs_attrs[] = {
	&class_attr_real_type.attr,
	&class_attr_wireless_type.attr,
	&class_attr_authentic.attr,
	&class_attr_slave_authentic.attr,
	&class_attr_pd_verifed.attr,
	&class_attr_quick_charge_type.attr,
	&class_attr_power_max.attr,
	&class_attr_soc_decimal.attr,
	&class_attr_soc_decimal_rate.attr,
	&class_attr_usb_real_type.attr,
	&class_attr_otg_ui_support.attr,
	&class_attr_cid_status.attr,
	&class_attr_cc_toggle.attr,
	&class_attr_has_dp.attr,
	&class_attr_dam_ovpgate.attr,
	&class_attr_pmic_ibat.attr,
	&class_attr_wireless_chip_fw.attr,
	&class_attr_reverse_chg_mode.attr,
	&class_attr_reverse_chg_state.attr,
	&class_attr_magnetic_case_flag_n.attr,
	&class_attr_magnetic_case_flag_s.attr,
	&class_attr_tx_adapter.attr,
	&class_attr_rx_vout.attr,
	&class_attr_rx_vrect.attr,
	&class_attr_rx_iout.attr,
	&class_attr_rx_ss.attr,
	&class_attr_shipmode_count_reset.attr,
	&class_attr_wls_thermal_remove.attr,
	&class_attr_hall_phone_case.attr,
	&class_attr_soh.attr,
	NULL,
};
ATTRIBUTE_GROUPS(mca_qcom_sysfs);

static int mca_qcom_sysfs_probe(struct platform_device *pdev)
{
	struct mca_qcom_sysfs *info;
	int ret;

	mca_log_info("probe begin\n");
	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	info->qcom_class.name = "qcom-battery";
	info->qcom_class.class_groups = mca_qcom_sysfs_groups;
	platform_set_drvdata(pdev, info);

	ret = class_register(&info->qcom_class);
	if (ret < 0) {
		mca_log_err("class reg failed %d\n", ret);
		return ret;
	}

	mca_log_err("probe ok\n");

	return 0;
}

static void mca_qcom_sysfs_remove(struct platform_device *pdev)
{
	struct mca_qcom_sysfs *info = platform_get_drvdata(pdev);

	class_unregister(&info->qcom_class);
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,qcom_sysfs" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver mca_qcom_sysfs_driver = {
	.driver = {
		.name = "mca_qcom_sysfs",
		.of_match_table = match_table,
	},
	.probe = mca_qcom_sysfs_probe,
	.remove = mca_qcom_sysfs_remove,
};
module_platform_driver(mca_qcom_sysfs_driver);

MODULE_DESCRIPTION("mca qcom sysfs");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
