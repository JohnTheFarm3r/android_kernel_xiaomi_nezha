/* SPDX-License-Identifier: GPL-2.0-only */
/* USB PD protocol class: PD drivers register PD ops per port. */
#ifndef __MCA_PROTOCOL_PD_CLASS_H__
#define __MCA_PROTOCOL_PD_CLASS_H__

#include <linux/stddef.h>
#include <linux/types.h>

#define PROTOCOL_PD_PORT_MAX	2
#define PD_PDO_MAX		7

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

#define USBPD_UVDM_SS_LEN	4

struct usbpd_vdm_data {
	int ta_version;
	int ta_temp;
	int ta_voltage;
	unsigned long s_secert[USBPD_UVDM_SS_LEN];
	unsigned long digest[USBPD_UVDM_SS_LEN];
};

/* type 0 is a fixed PDO, type 3 an augmented (PPS) PDO */
struct pd_pdo {
	int min_volt;
	int max_volt;
	int max_current;
	int type;
};

static_assert(sizeof(struct pd_pdo) == 0x10);

struct adapter_pdo {
	int type;
	int max_curr;
	int min_volt;
	int max_volt;
	int max_power;
};

struct adapter_power_cap_info {
	int nums;
	struct adapter_pdo pdo[PD_PDO_MAX];
};

static_assert(sizeof(struct adapter_power_cap_info) == 0x90);

struct adapter_power_cap;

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
	int (*get_cap)(int type, struct adapter_power_cap *cap, void *data);
	int (*get_adapter_id)(u32 *val, void *data);
	int (*get_usb_vendor_id)(u32 *val, void *data);
	int (*get_product_vdo)(u32 *val, void *data);
	int (*get_adapter_svid)(u32 *val, void *data);
	int (*get_has_dp)(bool *val, void *data);
	int (*request_vdm_cmd)(enum uvdm_state cmd, unsigned int *data, unsigned int data_len,
			       void *priv);
	int (*get_vdm_cmd)(int *cmd, struct usbpd_vdm_data *vdm_data, void *data);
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

static_assert(offsetof(struct protocol_class_pd_ops, get_pd_type) == 0x80);
static_assert(offsetof(struct protocol_class_pd_ops, get_typec_cc_orientation) == 0x98);
static_assert(offsetof(struct protocol_class_pd_ops, get_cap) == 0xd8);
static_assert(offsetof(struct protocol_class_pd_ops, get_pdos) == 0x130);
static_assert(offsetof(struct protocol_class_pd_ops, set_cc_toggle) == 0x168);
static_assert(sizeof(struct protocol_class_pd_ops) == 0x1a8);

int protocol_class_pd_register_ops(unsigned int port_num, struct protocol_class_pd_ops *ops,
				   void *data);
int protocol_class_pd_get_port_num(void);
int protocol_class_pd_get_pdos(unsigned int port_num, struct pd_pdo *pdos, int nr);
int protocol_class_pd_get_pps_max_power(unsigned int port_num, unsigned int *max_power);
int protocol_class_pd_set_pps_pdo_select(unsigned int port_num, int volt, int curr);
int protocol_class_pd_get_pps_ptf(unsigned int port_num, int *pps_ptf);
int protocol_class_pd_set_fixed_volt(unsigned int port_num, int volt);
int protocol_class_pd_set_gear_shift(unsigned int port_num, int gear_shift);
int protocol_class_pd_set_pps_max_cur(unsigned int port_num, unsigned int curr);
int protocol_class_pd_get_pps_max_cur(unsigned int port_num, unsigned int *curr);
int protocol_class_pd_get_pps_status(unsigned int port_num, int *volt, int *curr);
int protocol_class_pd_set_pd_active(unsigned int port_num, int pd_active);
int protocol_class_pd_get_pd_active(unsigned int port_num, int *pd_active);
int protocol_class_pd_set_pps_min_volt(unsigned int port_num, unsigned int volt);
int protocol_class_pd_get_pps_min_volt(unsigned int port_num, unsigned int *volt);
int protocol_class_pd_set_pps_max_volt(unsigned int port_num, unsigned int volt);
int protocol_class_pd_get_pps_max_volt(unsigned int port_num, unsigned int *volt);
int protocol_class_pd_set_pps_apdo_max(unsigned int port_num, unsigned int apdo_max);
int protocol_class_pd_get_pps_apdo_max(unsigned int port_num, unsigned int *apdo_max);
int protocol_class_pd_get_pd_type(unsigned int port_num, int *type);
int protocol_class_pd_set_typec_mode(unsigned int port_num, int typec_mode);
int protocol_class_pd_get_typec_mode(unsigned int port_num, int *typec_mode);
int protocol_class_pd_set_typec_cc_orientation(unsigned int port_num, int cc_orientation);
int protocol_class_pd_get_typec_cc_orientation(unsigned int port_num, int *cc_orientation);
int protocol_class_pd_set_pd_in_hard_reset(unsigned int port_num, int in_hard_reset);
int protocol_class_pd_get_pd_in_hard_reset(unsigned int port_num, int *in_hard_reset);
int protocol_class_pd_set_usb_suspend_supported(unsigned int port_num, int supported);
int protocol_class_pd_get_usb_suspend_supported(unsigned int port_num, int *supported);
int protocol_class_pd_set_pd_typec_accessory_mode(unsigned int port_num, int typec_accessory_mode);
int protocol_class_pd_get_pd_typec_accessory_mode(unsigned int port_num, int *typec_accessory_mode);
int protocol_class_pd_get_cap(unsigned int port_num, int type, struct adapter_power_cap *cap);
int protocol_class_pd_get_adapter_id(unsigned int port_num, unsigned int *adapter_id);
int protocol_class_pd_get_usb_vendor_id(unsigned int port_num, unsigned int *usb_vendor_id);
int protocol_class_pd_get_product_vdo(unsigned int port_num, unsigned int *product_vdo);
int protocol_class_pd_get_adapter_svid(unsigned int port_num, unsigned int *adapter_svid);
int protocol_class_pd_request_vdm_cmd(unsigned int port_num, enum uvdm_state cmd,
				      unsigned int *data, unsigned int data_len);
int protocol_class_pd_get_vdm_cmd(unsigned int port_num, int *cmd, struct usbpd_vdm_data *vdm_data);
int protocol_class_pd_get_power_role(unsigned int port_num, bool *val);
int protocol_class_pd_get_data_role(unsigned int port_num, bool *val);
int protocol_class_pd_get_current_state(unsigned int port_num, char *current_state, int len);
int protocol_class_pd_get_pd_verifed(unsigned int port_num, int *pd_verifed);
int protocol_class_pd_set_verify_process(unsigned int port_num, int verify_process);
int protocol_class_pd_get_verify_process(unsigned int port_num, int *verify_process);
int protocol_class_pd_set_pd_verifed(unsigned int port_num, int pd_verifed);
int protocol_class_pd_get_has_dp(unsigned int port_num, bool *has_dp);
int protocol_class_pd_get_cid_status(unsigned int port_num, bool *status);
int protocol_class_pd_get_otg_plugin_status(unsigned int port_num, bool *status);
int protocol_class_pd_set_cc_toggle(unsigned int port_num, bool en);
int protocol_class_pd_get_cc_toggle(unsigned int port_num, bool *en);
int protocol_class_pd_get_snk_src_mode(unsigned int port_num, int *snk_src_mode);
int protocol_class_pd_get_cc_status(unsigned int port_num, bool *status);
int protocol_class_pd_get_cc_short_vbus(unsigned int port_num, int *cc_short_vbus);
int protocol_class_pd_get_suspend_support_status(unsigned int port_num, bool *val);
int protocol_class_pd_get_zimi_cypress_flag(unsigned int port_num, int *zimi_cypress_flag);
int protocol_class_pd_get_support_keep_pdo(unsigned int port_num, int *value);

#endif
