// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB PD protocol ops for the mca PD class. The PD policy engine runs on
 * the ADSP; requests and readings go through mca_adsp_glink properties.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>

#define pd_info(fmt, ...) \
	__mca_log_info("[qcom_adsp_pd]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define pd_err(fmt, ...) \
	__mca_log_err("[qcom_adsp_pd]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

#define PROP_PD_TYPE			0x2000c
#define PROP_VERIFY_PROCESS		0x21002
#define PROP_UVDM_VERSION		0x21003
#define PROP_UVDM_VOLTAGE		0x21004
#define PROP_UVDM_TEMP			0x21005
#define PROP_UVDM_SESSION_SEED		0x21006
#define PROP_UVDM_AUTHENTICATION	0x21007
#define PROP_UVDM_VERIFIED		0x21008
#define PROP_UVDM_REMOVE_COMPENSATION	0x21009
#define PROP_UVDM_REVERSE_AUTHEN	0x2100a
#define PROP_SUPPORT_KEEP_PDO		0x2100b
#define PROP_UVDM_CMD_255		0x2100c
#define PROP_DATA_ROLE			0x2100d
#define PROP_CURRENT_STATE		0x2100e
#define PROP_ADAPTER_ID			0x2100f
#define PROP_USB_VENDOR_ID		0x21010
#define PROP_PRODUCT_VDO		0x21011
#define PROP_ADAPTER_SVID		0x21012
#define PROP_PD_VERIFIED		0x21013
#define PROP_PDOS			0x21014
#define PROP_UVDM_STATE			0x21015
#define PROP_PPS_MAX_CUR		0x21016
#define PROP_PPS_APDO_MAX		0x21017
#define PROP_TYPEC_MODE			0x21018
#define PROP_TYPEC_CC_ORIENTATION	0x21019
#define PROP_PPS_SELECT_PDO		0x2101a
#define PROP_FIXED_PD_VOLT		0x2101b
#define PROP_PPS_STATUS			0x2101c
#define PROP_PPS_MAX_POWER		0x2101e
#define PROP_HAS_DP			0x21021
#define PROP_CID_STATUS			0x21022
#define PROP_OTG_PLUGIN_STATUS		0x21023
#define PROP_CC_TOGGLE			0x21024
#define PROP_SNK_SRC_MODE		0x21025
#define PROP_CC_STATUS			0x21026
#define PROP_CC_SHORT_VBUS		0x21027
#define PROP_PPS_PTF			0x21028
#define PROP_SUSPEND_SUPPORT		0x21029
#define PROP_ZIMI_CYPRESS_FLAG		0x2102a
#define PROP_GEAR_SHIFT			0x2102b

#define PD_TYPE_PPS			11
#define PD_TYPE_PPS_VERIFIED		12

#define MCA_EVENT_TYPE_USB		0
#define MCA_EVENT_TYPE_ABNORMAL		5
#define MCA_EVENT_USB_DISCONNECT	0
#define MCA_EVENT_PD_HARD_RESET		52

#define USBPD_UVDM_SS_LEN		4

enum uvdm_state {
	USBPD_UVDM_DISCONNECT,
	USBPD_UVDM_CHARGER_VERSION,
	USBPD_UVDM_CHARGER_VOLTAGE,
	USBPD_UVDM_CHARGER_TEMP,
	USBPD_UVDM_SESSION_SEED,
	USBPD_UVDM_AUTHENTICATION,
	USBPD_UVDM_VERIFIED,
	USBPD_UVDM_REMOVE_COMPENSATION,
	USBPD_UVDM_REVERSE_AUTHEN,
	USBPD_UVDM_CONNECT = 200,
	USBPD_UVDM_KEEP_PDO = 254,
	USBPD_UVDM_CMD_255 = 255,
};

struct usbpd_vdm_data {
	int ta_version;
	int ta_temp;
	int ta_voltage;
	unsigned long s_secert[USBPD_UVDM_SS_LEN];
	unsigned long digest[USBPD_UVDM_SS_LEN];
};

struct pd_pdo {
	int max_volt;
	int volt;
	int curr;
	int type;
};

struct protocol_class_pd_ops {
	int (*get_pps_max_power)(u32 *val, void *data);
	int (*set_pps_pdo_select)(u32 vbus_mv, u32 ibus_ma, void *data);
	int (*get_pps_ptf)(int *val, void *data);
	int (*set_fixed_volt)(u32 vbus_mv, void *data);
	int (*set_gear_shift)(int val, void *data);
	int (*set_pps_max_cur)(u32 val, void *data);
	int (*get_pps_max_cur)(u32 *val, void *data);
	int (*get_pps_status)(u32 *vbus_mv, u32 *ibus_ma, void *data);
	int (*set_pd_active)(int val, void *data);
	int (*get_pd_active)(int *val, void *data);
	int (*set_pps_min_volt)(u32 val, void *data);
	int (*get_pps_min_volt)(u32 *val, void *data);
	int (*set_pps_max_volt)(u32 val, void *data);
	int (*get_pps_max_volt)(u32 *val, void *data);
	int (*set_pps_apdo_max)(u32 val, void *data);
	int (*get_pps_apdo_max)(u32 *val, void *data);
	int (*get_pd_type)(int *val, void *data);
	int (*set_typec_mode)(int val, void *data);
	int (*get_typec_mode)(int *val, void *data);
	int (*get_typec_cc_orientation)(int *val, void *data);
	int (*set_typec_cc_orientation)(int val, void *data);
	int (*set_pd_in_hard_reset)(int val, void *data);
	int (*get_pd_in_hard_reset)(int *val, void *data);
	int (*set_usb_suspend_supported)(int val, void *data);
	int (*get_usb_suspend_supported)(int *val, void *data);
	int (*set_pd_typec_accessory_mode)(int val, void *data);
	int (*get_pd_typec_accessory_mode)(int *val, void *data);
	void *get_cap;
	int (*get_adapter_id)(u32 *val, void *data);
	int (*get_usb_vendor_id)(u32 *val, void *data);
	int (*get_product_vdo)(u32 *val, void *data);
	int (*get_adapter_svid)(u32 *val, void *data);
	int (*get_has_dp)(bool *val, void *data);
	int (*request_vdm_cmd)(enum uvdm_state cmd, unsigned int *data,
			       unsigned int data_len, void *priv);
	int (*get_vdm_cmd)(int *cmd, struct usbpd_vdm_data *vdm_data,
			   void *data);
	int (*get_power_role)(bool *val, void *data);
	int (*get_data_role)(bool *val, void *data);
	int (*get_current_state)(char *buf, int len, void *data);
	int (*get_pdos)(struct pd_pdo *pdos, int nr, void *data);
	int (*set_verify_process)(int val, void *data);
	int (*get_verify_process)(int *val, void *data);
	int (*set_pd_verifed)(int val, void *data);
	int (*get_pd_verifed)(int *val, void *data);
	int (*get_cid_status)(bool *val, void *data);
	int (*get_otg_plugin_status)(bool *val, void *data);
	int (*set_cc_toggle)(bool en, void *data);
	int (*get_cc_toggle)(bool *val, void *data);
	int (*get_snk_src_mode)(int *val, void *data);
	int (*get_cc_status)(bool *val, void *data);
	int (*get_cc_short_vbus)(int *val, void *data);
	int (*get_suspend_support_status)(bool *val, void *data);
	int (*get_zimi_cypress_flag)(int *val, void *data);
	int (*get_support_keep_pdo)(int *val, void *data);
};

extern __printf(1, 2) void __mca_log_info(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_err(const char *fmt, ...) __weak;
extern int mca_adsp_glink_read_prop(u32 prop, void *buf, size_t len) __weak;
extern int mca_adsp_glink_write_prop(u32 prop, void *buf, size_t len) __weak;
extern int mca_event_block_notify_register(int type,
					   struct notifier_block *nb) __weak;
extern int protocol_class_pd_register_ops(int type,
					  struct protocol_class_pd_ops *ops,
					  void *data) __weak;

struct adsp_pd_protocol {
	struct device *dev;
	int pd_active;
	int pd_verified;
	struct notifier_block event_nb;
	struct notifier_block abnormal_nb;
	int verify_process;
	int support_keep_pdo;
};

/* The ADSP reads properties as plain u32 values: this one is sent, not read. */
static int adsp_pd_protocol_get_pps_max_power(u32 *val, void *data)
{
	return mca_adsp_glink_write_prop(PROP_PPS_MAX_POWER, val, sizeof(*val));
}

static int adsp_pd_protocol_select_pps_pdo(u32 vbus_mv, u32 ibus_ma, void *data)
{
	u32 val;

	pd_info("vbus_mv: %d, ibus_ma: %d", vbus_mv, ibus_ma);
	val = (ibus_ma / 50) | ((vbus_mv / 20) << 16);

	return mca_adsp_glink_write_prop(PROP_PPS_SELECT_PDO, &val, sizeof(val));
}

static int adsp_pd_protocol_get_pps_ptf(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_PPS_PTF, val, sizeof(*val));
}

static int adsp_pd_protocol_set_fixed_pd_volt(u32 vbus_mv, void *data)
{
	struct adsp_pd_protocol *pd = data;

	pd_info("vbus_mv: %d", vbus_mv);
	if (pd->verify_process) {
		pd_err("pd verify processing, won't set fixed pd volt\n");
		return 0;
	}

	return mca_adsp_glink_write_prop(PROP_FIXED_PD_VOLT, &vbus_mv,
					 sizeof(vbus_mv));
}

static int adsp_pd_protocol_set_gear_shift(int val, void *data)
{
	return mca_adsp_glink_write_prop(PROP_GEAR_SHIFT, &val, sizeof(val));
}

static int adsp_pd_protocol_get_pps_max_cur(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_PPS_MAX_CUR, val, sizeof(*val));
}

static int adsp_pd_protocol_get_pps_status(u32 *vbus_mv, u32 *ibus_ma,
					   void *data)
{
	u32 val = 0;
	int ret;

	ret = mca_adsp_glink_read_prop(PROP_PPS_STATUS, &val, sizeof(val));
	if (!ret) {
		*ibus_ma = 50 * (val & 0xffff);
		*vbus_mv = 20 * (val >> 16);
	}

	return ret;
}

static int adsp_pd_protocol_set_pd_active(int val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	if (!pd)
		return -1;

	pd->pd_active = val;
	return 0;
}

static int adsp_pd_protocol_get_pd_active(int *val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	if (!pd)
		return -1;

	*val = pd->pd_active;
	return 0;
}

static int adsp_pd_protocol_get_pps_apdo_max(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_PPS_APDO_MAX, val, sizeof(*val));
}

static int adsp_pd_protocol_get_pd_type(int *type, void *data)
{
	struct adsp_pd_protocol *pd = data;
	int val = 0;
	int ret;

	if (!pd)
		return -1;

	ret = mca_adsp_glink_read_prop(PROP_PD_TYPE, &val, sizeof(val));
	if (ret)
		return ret;

	if (val == PD_TYPE_PPS)
		*type = pd->pd_verified ? PD_TYPE_PPS_VERIFIED : PD_TYPE_PPS;
	else
		*type = 0;

	return 0;
}

static int adsp_pd_protocol_get_typec_mode(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_TYPEC_MODE, val, sizeof(*val));
}

static int adsp_pd_protocol_get_typec_cc_orientation(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_TYPEC_CC_ORIENTATION, val,
					sizeof(*val));
}

static int adsp_pd_protocol_get_adapter_id(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_ADAPTER_ID, val, sizeof(*val));
}

static int adsp_pd_protocol_get_usb_vendor_id(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_USB_VENDOR_ID, val, sizeof(*val));
}

static int adsp_pd_protocol_get_product_vdo(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_PRODUCT_VDO, val, sizeof(*val));
}

static int adsp_pd_protocol_get_adapter_svid(u32 *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_ADAPTER_SVID, val, sizeof(*val));
}

static int adsp_pd_protocol_get_has_dp(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_HAS_DP, val, 1);
}

/* Authentication payloads are big endian on the wire. */
static void adsp_pd_swab_payload(unsigned int *data)
{
	int i;

	for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
		data[i] = swab32(data[i]);
}

static int adsp_pd_protocol_request_vdm_cmd(enum uvdm_state cmd,
					    unsigned int *data,
					    unsigned int data_len, void *priv)
{
	u32 prop = PROP_UVDM_VERSION;
	int i;

	if (!data)
		return -1;

	pd_info("data_len=%d, cmd=%d, data=%d\n", data_len, cmd, *data);

	switch (cmd) {
	case USBPD_UVDM_CHARGER_VERSION:
		prop = PROP_UVDM_VERSION;
		break;
	case USBPD_UVDM_CHARGER_VOLTAGE:
		prop = PROP_UVDM_VOLTAGE;
		break;
	case USBPD_UVDM_CHARGER_TEMP:
		prop = PROP_UVDM_TEMP;
		break;
	case USBPD_UVDM_SESSION_SEED:
		if (data_len < USBPD_UVDM_SS_LEN) {
			prop = 0;
			break;
		}
		adsp_pd_swab_payload(data);
		pd_info("SESSION_SEED:data = 0x%x 0x%x 0x%x 0x%x\n", data[0],
			data[1], data[2], data[3]);
		prop = PROP_UVDM_SESSION_SEED;
		break;
	case USBPD_UVDM_AUTHENTICATION:
		if (data_len < USBPD_UVDM_SS_LEN)
			return -1;
		adsp_pd_swab_payload(data);
		pd_info("AUTHENTICATION:data =  0x%x 0x%x 0x%x 0x%x\n", data[0],
			data[1], data[2], data[3]);
		prop = PROP_UVDM_AUTHENTICATION;
		break;
	case USBPD_UVDM_VERIFIED:
		prop = PROP_UVDM_VERIFIED;
		break;
	case USBPD_UVDM_REMOVE_COMPENSATION:
		prop = PROP_UVDM_REMOVE_COMPENSATION;
		break;
	case USBPD_UVDM_REVERSE_AUTHEN:
		if (data_len < USBPD_UVDM_SS_LEN)
			return -1;
		adsp_pd_swab_payload(data);
		for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
			pd_info("REVERSE_AUTHEN:data = %d\n", data[i]);
		prop = PROP_UVDM_REVERSE_AUTHEN;
		break;
	case USBPD_UVDM_CONNECT:
		prop = PROP_DATA_ROLE;
		break;
	case USBPD_UVDM_KEEP_PDO:
		prop = PROP_SUPPORT_KEEP_PDO;
		break;
	case USBPD_UVDM_CMD_255:
		prop = PROP_UVDM_CMD_255;
		break;
	default:
		pr_info("cmd:%d is not support", cmd);
		break;
	}

	return mca_adsp_glink_write_prop(prop, data, data_len);
}

static int adsp_pd_protocol_get_vdm_cmd(int *cmd,
					struct usbpd_vdm_data *vdm_data,
					void *data)
{
	u32 digest[USBPD_UVDM_SS_LEN] = { 0 };
	int ret, i;

	if (!vdm_data)
		return -1;

	ret = mca_adsp_glink_read_prop(PROP_UVDM_STATE, cmd, sizeof(*cmd));
	if (ret)
		return ret;

	pd_info("current uvdm_state: %d\n", *cmd);
	switch (*cmd) {
	case USBPD_UVDM_CHARGER_VERSION:
		return mca_adsp_glink_read_prop(PROP_UVDM_VERSION,
						&vdm_data->ta_version, 4);
	case USBPD_UVDM_CHARGER_VOLTAGE:
		return mca_adsp_glink_read_prop(PROP_UVDM_VOLTAGE,
						&vdm_data->ta_voltage, 4);
	case USBPD_UVDM_CHARGER_TEMP:
		return mca_adsp_glink_read_prop(PROP_UVDM_TEMP,
						&vdm_data->ta_temp, 4);
	case USBPD_UVDM_AUTHENTICATION:
		ret = mca_adsp_glink_read_prop(PROP_UVDM_AUTHENTICATION, digest,
					       sizeof(digest));
		for (i = 0; i < USBPD_UVDM_SS_LEN; i++)
			vdm_data->digest[i] = digest[i];
		pd_info("get auth data[0]=%u, data[1]=%u, data[2]=%u, data[3]=%u",
			digest[0], digest[1], digest[2], digest[3]);
		return ret;
	default:
		return 0;
	}
}

static int adsp_pd_protocol_get_data_role(bool *role, void *data)
{
	int val = 1;
	int ret;

	ret = mca_adsp_glink_read_prop(PROP_DATA_ROLE, &val, sizeof(val));
	/* the role is 1 (ufp) or 2 (dfp), not a boolean */
	*(u8 *)role = val;
	pd_info("get data_role: %d\n", (u8)val);

	return ret;
}

static int adsp_pd_protocol_get_current_state(char *buf, int len, void *data)
{
	const char *name;
	u32 state = 0;
	int ret;

	if (len < 64)
		return -1;

	ret = mca_adsp_glink_read_prop(PROP_CURRENT_STATE, &state,
				       sizeof(state));
	if (ret)
		return ret;

	switch (state) {
	case 0:
		name = "SRC_Ready";
		break;
	case 1:
		name = "SNK_STARTUP";
		break;
	case 2:
		name = "SNK_Ready";
		break;
	default:
		name = "UNKNOWN";
		break;
	}
	strscpy(buf, name, len);
	pd_info("get current_state: %u => %s\n", state, buf);

	return 0;
}

static int adsp_pd_protocol_get_pdos(struct pd_pdo *pdos, int nr, void *data)
{
	return mca_adsp_glink_read_prop(PROP_PDOS, pdos, sizeof(*pdos) * nr);
}

static int adsp_pd_protocol_set_verify_process(int val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	pd->verify_process = val;
	pd_err("verify_process: %d", val);

	return mca_adsp_glink_write_prop(PROP_VERIFY_PROCESS, &val, sizeof(val));
}

static int adsp_pd_protocol_get_verify_process(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_VERIFY_PROCESS, val, sizeof(*val));
}

static int adsp_pd_protocol_set_pd_verifed(int val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	pd->pd_verified = val;
	mca_adsp_glink_write_prop(PROP_PD_VERIFIED, &val, sizeof(val));
	mca_adsp_glink_read_prop(PROP_SUPPORT_KEEP_PDO, &pd->support_keep_pdo,
				 sizeof(pd->support_keep_pdo));
	pd_err("set pd_verifed: %d, support_keep_pdo: %d\n", val,
	       pd->support_keep_pdo);

	return 0;
}

static int adsp_pd_protocol_get_pd_verifed(int *val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	pd_info("get verifed %d\n", pd->pd_verified);
	*val = pd->pd_verified;

	return 0;
}

static int adsp_pd_protocol_get_cid_status(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_CID_STATUS, val, 1);
}

static int adsp_pd_protocol_get_otg_plugin_status(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_OTG_PLUGIN_STATUS, val, 1);
}

static int adsp_protocol_set_cc_toggle(bool en, void *data)
{
	u8 val = en;

	pd_info("set cc toggle: 0x%2x\n", en);

	return mca_adsp_glink_write_prop(PROP_CC_TOGGLE, &val, 1);
}

static int adsp_protocol_get_cc_toggle(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_CC_TOGGLE, val, 1);
}

static int adsp_pd_protocol_get_snk_src_mode(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_SNK_SRC_MODE, val, sizeof(*val));
}

static int adsp_protocol_get_cc_status(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_CC_STATUS, val, 1);
}

static int adsp_protocol_get_cc_short_vbus(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_CC_SHORT_VBUS, val, sizeof(*val));
}

static int adsp_pd_protocol_get_suspend_support_status(bool *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_SUSPEND_SUPPORT, val, 1);
}

static int adsp_pd_protocol_get_zimi_cypress_flag(int *val, void *data)
{
	return mca_adsp_glink_read_prop(PROP_ZIMI_CYPRESS_FLAG, val,
					sizeof(*val));
}

static int adsp_pd_protocol_get_support_keep_pdo(int *val, void *data)
{
	struct adsp_pd_protocol *pd = data;

	*val = pd->support_keep_pdo;
	return 0;
}

static struct protocol_class_pd_ops g_adsp_pd_ops = {
	.get_pps_max_power = adsp_pd_protocol_get_pps_max_power,
	.set_pps_pdo_select = adsp_pd_protocol_select_pps_pdo,
	.get_pps_ptf = adsp_pd_protocol_get_pps_ptf,
	.set_fixed_volt = adsp_pd_protocol_set_fixed_pd_volt,
	.set_gear_shift = adsp_pd_protocol_set_gear_shift,
	.get_pps_max_cur = adsp_pd_protocol_get_pps_max_cur,
	.get_pps_status = adsp_pd_protocol_get_pps_status,
	.set_pd_active = adsp_pd_protocol_set_pd_active,
	.get_pd_active = adsp_pd_protocol_get_pd_active,
	.get_pps_apdo_max = adsp_pd_protocol_get_pps_apdo_max,
	.get_pd_type = adsp_pd_protocol_get_pd_type,
	.get_typec_mode = adsp_pd_protocol_get_typec_mode,
	.get_typec_cc_orientation = adsp_pd_protocol_get_typec_cc_orientation,
	.get_adapter_id = adsp_pd_protocol_get_adapter_id,
	.get_usb_vendor_id = adsp_pd_protocol_get_usb_vendor_id,
	.get_product_vdo = adsp_pd_protocol_get_product_vdo,
	.get_adapter_svid = adsp_pd_protocol_get_adapter_svid,
	.get_has_dp = adsp_pd_protocol_get_has_dp,
	.request_vdm_cmd = adsp_pd_protocol_request_vdm_cmd,
	.get_vdm_cmd = adsp_pd_protocol_get_vdm_cmd,
	.get_data_role = adsp_pd_protocol_get_data_role,
	.get_current_state = adsp_pd_protocol_get_current_state,
	.get_pdos = adsp_pd_protocol_get_pdos,
	.set_verify_process = adsp_pd_protocol_set_verify_process,
	.get_verify_process = adsp_pd_protocol_get_verify_process,
	.set_pd_verifed = adsp_pd_protocol_set_pd_verifed,
	.get_pd_verifed = adsp_pd_protocol_get_pd_verifed,
	.get_cid_status = adsp_pd_protocol_get_cid_status,
	.get_otg_plugin_status = adsp_pd_protocol_get_otg_plugin_status,
	.set_cc_toggle = adsp_protocol_set_cc_toggle,
	.get_cc_toggle = adsp_protocol_get_cc_toggle,
	.get_snk_src_mode = adsp_pd_protocol_get_snk_src_mode,
	.get_cc_status = adsp_protocol_get_cc_status,
	.get_cc_short_vbus = adsp_protocol_get_cc_short_vbus,
	.get_suspend_support_status = adsp_pd_protocol_get_suspend_support_status,
	.get_zimi_cypress_flag = adsp_pd_protocol_get_zimi_cypress_flag,
	.get_support_keep_pdo = adsp_pd_protocol_get_support_keep_pdo,
};

static int adsp_pd_protocol_event_cb(struct notifier_block *nb,
				     unsigned long event, void *data)
{
	struct adsp_pd_protocol *pd = container_of(nb, struct adsp_pd_protocol,
						   event_nb);

	if (event == MCA_EVENT_USB_DISCONNECT) {
		pd->pd_verified = 0;
		pd->verify_process = 0;
		pd->support_keep_pdo = 0;
	}

	return 0;
}

static int adsp_pd_protocol_abnormal_cb(struct notifier_block *nb,
					unsigned long event, void *data)
{
	struct adsp_pd_protocol *pd = container_of(nb, struct adsp_pd_protocol,
						   abnormal_nb);

	if (event == MCA_EVENT_PD_HARD_RESET)
		pd->pd_verified = 0;

	return 0;
}

static int adsp_pd_protocol_probe(struct platform_device *pdev)
{
	struct adsp_pd_protocol *pd;
	int ret;

	pd = devm_kzalloc(&pdev->dev, sizeof(*pd), GFP_KERNEL);
	if (!pd)
		return -ENOMEM;

	pd->dev = &pdev->dev;
	ret = protocol_class_pd_register_ops(0, &g_adsp_pd_ops, pd);
	if (ret) {
		pd_err("register ops fail\n");
		return ret;
	}

	pd->event_nb.notifier_call = adsp_pd_protocol_event_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_USB, &pd->event_nb);
	pd->abnormal_nb.notifier_call = adsp_pd_protocol_abnormal_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_ABNORMAL,
					&pd->abnormal_nb);
	pd_err("probe ok\n");

	return 0;
}

static void adsp_pd_protocol_remove(struct platform_device *pdev)
{
}

static void adsp_pd_protocol_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,adsp_pd_protocol" },
	{ }
};

static struct platform_driver adsp_pd_protocol_driver = {
	.driver = {
		.name = "adsp_pd_protocol",
		.of_match_table = match_table,
	},
	.probe = adsp_pd_protocol_probe,
	.remove = adsp_pd_protocol_remove,
	.shutdown = adsp_pd_protocol_shutdown,
};
module_platform_driver(adsp_pd_protocol_driver);

MODULE_DESCRIPTION("qcom pd protocol");
MODULE_LICENSE("GPL v2");
