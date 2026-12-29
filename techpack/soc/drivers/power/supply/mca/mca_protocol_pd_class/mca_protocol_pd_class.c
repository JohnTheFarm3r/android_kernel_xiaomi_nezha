// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB PD protocol class. PD drivers register their PD ops per port, the
 * charging strategies read the PD state, PDOs and PPS status and request
 * voltage and current through the exported calls. Port 0 is exposed to the
 * adapter protocol class as the PD adapter, the active port as the PPS adapter.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/platform_device.h>
#include <linux/string.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#include "../mca_protocol_class/mca_protocol_class.h"
#include "mca_protocol_pd_class.h"

#define MCA_LOG_TAG "protocol_pd_class"

#define PROTOCOL_CLASS_PD		0
#define PROTOCOL_CLASS_PPS		1

#define MCA_EVENT_TYPE_USB_CONNECT	0
#define MCA_EVENT_TYPE_TYPE_CHANGE	1
#define MCA_EVENT_TYPE_PD		8
#define MCA_EVENT_USB_DISCONNECT	0
#define MCA_EVENT_TYPE_CHANGE_PPS	6

#define PD_TYPE_PPS			11
#define PD_TYPE_PPS_VERIFIED		12

#define PD_PDO_TYPE_FIXED		0
#define PD_PDO_TYPE_APDO		3
#define PD_APDO_MIN_CURR		500
#define PD_APDO_MAX_VOLT		22000
#define PD_APDO_UNVERIFIED_CURR		1700
#define PD_APDO_LOW_POWER		22000000

#define PD_SUPPORT_MODE_LOW_VOLT	2
#define PD_APDO_LOW_VOLT_MAX		11000
#define PD_ADV_CURR_VOLT		10000

#define PD_SNK_SRC_MODE_MIN		1
#define PD_SNK_SRC_MODE_MAX		3

struct protocol_pd_data {
	void *data;
	struct protocol_class_pd_ops *ops;
};

static_assert(sizeof(struct protocol_pd_data) == 0x10);

enum pd_class_sysfs_attr {
	PD_CLASS_PROP_CC_ORIENTATION,
	PD_CLASS_PROP_APDO_MAX,
	PD_CLASS_PROP_HAS_DP,
	PD_CLASS_PROP_CID_STATUS,
	PD_CLASS_PROP_OTG_UI_SUPPORT,
	PD_CLASS_PROP_CC_TOGGLE,
	PD_CLASS_PROP_CC_SHORT_VBUS,
	PD_CLASS_PROP_PPS_PTF,
	PD_CLASS_PROP_TYPEC_MODE,
};

/* Rated power of the advertised PPS power in W. */
struct mca_power_max {
	int power;
	int max_power;
};

static const struct mca_power_max mca_power_max_map[] = {
	{ 50, 50 },
	{ 55, 55 },
	{ 60, 65 },
	{ 65, 65 },
	{ 67, 67 },
	{ 90, 90 },
	{ 96, 100 },
	{ 100, 100 },
	{ 120, 120 },
	{ 210, 210 },
};

extern int protocol_class_register_ops(unsigned int protocol,
				       struct adapter_protocol_class_ops *ops, void *data) __weak;
extern int mca_event_block_notify_register(unsigned int type, struct notifier_block *nb) __weak;
extern int mca_parse_dts_u32(const struct device_node *np, const char *name, u32 *val,
			     u32 default_val) __weak;
extern int mca_sysfs_create_files(const char *dev_name, struct mca_sysfs_attr_info *attr_info,
				  int size) __weak;
extern struct mca_sysfs_attr_info *mca_sysfs_lookup_attr(const char *name,
							 struct mca_sysfs_attr_info *attr_info,
							 int size) __weak;

static unsigned int g_cur_port;
static struct protocol_pd_data g_protocol_pd_data[PROTOCOL_PD_PORT_MAX];
static u32 support_mode;
static u32 device_max_power;
static struct notifier_block g_pd_class_ntf;
static struct notifier_block g_connect_nb;
static struct notifier_block g_type_change_nb;
static int max_apdo_max;

int protocol_class_pd_get_pps_max_power(unsigned int port_num, unsigned int *max_power)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_max_power)
		return -1;

	return pd->ops->get_pps_max_power(max_power, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_max_power);

int protocol_class_pd_set_pps_pdo_select(unsigned int port_num, int volt, int curr)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pps_pdo_select)
		return -1;

	return pd->ops->set_pps_pdo_select(volt, curr, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pps_pdo_select);

int protocol_class_pd_get_pps_ptf(unsigned int port_num, int *pps_ptf)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_ptf)
		return -1;

	return pd->ops->get_pps_ptf(pps_ptf, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_ptf);

int protocol_class_pd_set_fixed_volt(unsigned int port_num, int volt)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_fixed_volt)
		return -1;

	return pd->ops->set_fixed_volt(volt, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_fixed_volt);

int protocol_class_pd_set_gear_shift(unsigned int port_num, int gear_shift)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_gear_shift)
		return -1;

	return pd->ops->set_gear_shift(gear_shift, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_gear_shift);

int protocol_class_pd_set_pps_max_cur(unsigned int port_num, unsigned int curr)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pps_max_cur)
		return -1;

	return pd->ops->set_pps_max_cur(curr, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pps_max_cur);

int protocol_class_pd_get_pps_max_cur(unsigned int port_num, unsigned int *curr)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_max_cur)
		return -1;

	return pd->ops->get_pps_max_cur(curr, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_max_cur);

int protocol_class_pd_get_pps_status(unsigned int port_num, int *volt, int *curr)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_status)
		return -1;

	return pd->ops->get_pps_status((u32 *)volt, (u32 *)curr, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_status);

int protocol_class_pd_set_pd_active(unsigned int port_num, int pd_active)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pd_active)
		return -1;

	return pd->ops->set_pd_active(pd_active, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pd_active);

int protocol_class_pd_get_pd_active(unsigned int port_num, int *pd_active)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pd_active)
		return -1;

	return pd->ops->get_pd_active(pd_active, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_active);

int protocol_class_pd_set_pps_min_volt(unsigned int port_num, unsigned int volt)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pps_min_volt)
		return -1;

	return pd->ops->set_pps_min_volt(volt, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pps_min_volt);

int protocol_class_pd_get_pps_min_volt(unsigned int port_num, unsigned int *volt)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_min_volt)
		return -1;

	return pd->ops->get_pps_min_volt(volt, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_min_volt);

int protocol_class_pd_set_pps_max_volt(unsigned int port_num, unsigned int volt)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pps_max_volt)
		return -1;

	return pd->ops->set_pps_max_volt(volt, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pps_max_volt);

int protocol_class_pd_get_pps_max_volt(unsigned int port_num, unsigned int *volt)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_max_volt)
		return -1;

	return pd->ops->get_pps_max_volt(volt, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_max_volt);

int protocol_class_pd_set_pps_apdo_max(unsigned int port_num, unsigned int apdo_max)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pps_apdo_max)
		return -1;

	return pd->ops->set_pps_apdo_max(apdo_max, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pps_apdo_max);

int protocol_class_pd_get_pps_apdo_max(unsigned int port_num, unsigned int *apdo_max)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pps_apdo_max)
		return -1;

	return pd->ops->get_pps_apdo_max(apdo_max, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pps_apdo_max);

int protocol_class_pd_get_pd_type(unsigned int port_num, int *type)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pd_type)
		return -1;

	return pd->ops->get_pd_type(type, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_type);

int protocol_class_pd_set_typec_mode(unsigned int port_num, int typec_mode)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_typec_mode)
		return -1;

	return pd->ops->set_typec_mode(typec_mode, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_typec_mode);

int protocol_class_pd_get_typec_mode(unsigned int port_num, int *typec_mode)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_typec_mode)
		return -1;

	return pd->ops->get_typec_mode(typec_mode, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_typec_mode);

int protocol_class_pd_set_typec_cc_orientation(unsigned int port_num, int cc_orientation)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_typec_cc_orientation)
		return -1;

	return pd->ops->set_typec_cc_orientation(cc_orientation, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_typec_cc_orientation);

int protocol_class_pd_get_typec_cc_orientation(unsigned int port_num, int *cc_orientation)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_typec_cc_orientation)
		return -1;

	return pd->ops->get_typec_cc_orientation(cc_orientation, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_typec_cc_orientation);

int protocol_class_pd_set_pd_in_hard_reset(unsigned int port_num, int in_hard_reset)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pd_in_hard_reset)
		return -1;

	return pd->ops->set_pd_in_hard_reset(in_hard_reset, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pd_in_hard_reset);

int protocol_class_pd_get_pd_in_hard_reset(unsigned int port_num, int *in_hard_reset)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pd_in_hard_reset)
		return -1;

	return pd->ops->get_pd_in_hard_reset(in_hard_reset, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_in_hard_reset);

int protocol_class_pd_set_usb_suspend_supported(unsigned int port_num, int supported)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_usb_suspend_supported)
		return -1;

	return pd->ops->set_usb_suspend_supported(supported, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_usb_suspend_supported);

int protocol_class_pd_get_usb_suspend_supported(unsigned int port_num, int *supported)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_usb_suspend_supported)
		return -1;

	return pd->ops->get_usb_suspend_supported(supported, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_usb_suspend_supported);

int protocol_class_pd_set_pd_typec_accessory_mode(unsigned int port_num, int typec_accessory_mode)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pd_typec_accessory_mode)
		return -1;

	return pd->ops->set_pd_typec_accessory_mode(typec_accessory_mode, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pd_typec_accessory_mode);

int protocol_class_pd_get_pd_typec_accessory_mode(unsigned int port_num, int *typec_accessory_mode)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pd_typec_accessory_mode)
		return -1;

	return pd->ops->get_pd_typec_accessory_mode(typec_accessory_mode, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_typec_accessory_mode);

int protocol_class_pd_get_cap(unsigned int port_num, int type, struct adapter_power_cap *cap)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_cap)
		return -1;

	return pd->ops->get_cap(type, cap, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_cap);

int protocol_class_pd_get_adapter_id(unsigned int port_num, unsigned int *adapter_id)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_adapter_id)
		return -1;

	return pd->ops->get_adapter_id(adapter_id, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_adapter_id);

int protocol_class_pd_get_usb_vendor_id(unsigned int port_num, unsigned int *usb_vendor_id)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_usb_vendor_id)
		return -1;

	return pd->ops->get_usb_vendor_id(usb_vendor_id, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_usb_vendor_id);

int protocol_class_pd_get_product_vdo(unsigned int port_num, unsigned int *product_vdo)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_product_vdo)
		return -1;

	return pd->ops->get_product_vdo(product_vdo, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_product_vdo);

int protocol_class_pd_get_adapter_svid(unsigned int port_num, unsigned int *adapter_svid)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_adapter_svid)
		return -1;

	return pd->ops->get_adapter_svid(adapter_svid, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_adapter_svid);

int protocol_class_pd_request_vdm_cmd(unsigned int port_num, enum uvdm_state cmd,
				      unsigned int *data, unsigned int data_len)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->request_vdm_cmd)
		return -1;

	return pd->ops->request_vdm_cmd(cmd, data, data_len, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_request_vdm_cmd);

int protocol_class_pd_get_vdm_cmd(unsigned int port_num, int *cmd, struct usbpd_vdm_data *vdm_data)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_vdm_cmd)
		return -1;

	return pd->ops->get_vdm_cmd(cmd, vdm_data, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_vdm_cmd);

int protocol_class_pd_get_power_role(unsigned int port_num, bool *val)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_power_role)
		return -1;

	return pd->ops->get_power_role(val, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_power_role);

int protocol_class_pd_get_data_role(unsigned int port_num, bool *val)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_data_role)
		return -1;

	return pd->ops->get_data_role(val, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_data_role);

int protocol_class_pd_get_current_state(unsigned int port_num, char *current_state, int len)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_current_state)
		return -1;

	/* get_current_state() is also a macro in linux/sched.h */
	return (pd->ops->get_current_state)(current_state, len, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_current_state);

int protocol_class_pd_get_pdos(unsigned int port_num, struct pd_pdo *pdos, int nr)
{
	static struct pd_pdo last_raw_pdos[PD_PDO_MAX];
	struct pd_pdo raw_pdos[PD_PDO_MAX] = { 0 };
	struct protocol_pd_data *pd;
	int verified = 0;
	int ret, i;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pdos)
		return -1;

	ret = pd->ops->get_pdos(raw_pdos, nr, pd->data);
	if (ret)
		return ret;

	for (i = 0; i < nr; i++) {
		if (raw_pdos[i].type != PD_PDO_TYPE_FIXED) {
			if (raw_pdos[i].type != PD_PDO_TYPE_APDO ||
			    raw_pdos[i].max_current < PD_APDO_MIN_CURR ||
			    raw_pdos[i].max_volt > PD_APDO_MAX_VOLT)
				continue;
			if (raw_pdos[i].max_current > PD_APDO_UNVERIFIED_CURR &&
			    raw_pdos[i].max_volt * raw_pdos[i].max_current <= PD_APDO_LOW_POWER) {
				if (pd->ops && pd->ops->get_pd_verifed)
					pd->ops->get_pd_verifed(&verified, pd->data);
				if (!verified)
					pdos[i].max_current = PD_APDO_UNVERIFIED_CURR;
			}
		}
		pdos[i] = raw_pdos[i];
	}

	if (!memcmp(raw_pdos, last_raw_pdos, sizeof(raw_pdos)))
		return 0;

	memcpy(last_raw_pdos, raw_pdos, sizeof(raw_pdos));
	for (i = 0; i < nr; i++)
		mca_log_info("raw_pdos[%d] min_volt: %5d, max_volt: %5d, max_current: %5d\n", i,
			     raw_pdos[i].min_volt, raw_pdos[i].max_volt, raw_pdos[i].max_current);
	for (i = 0; i < nr; i++)
		mca_log_info("pdos[%d] min_volt: %5d, max_volt: %5d, max_current: %5d\n", i,
			     pdos[i].min_volt, pdos[i].max_volt, pdos[i].max_current);

	return 0;
}
EXPORT_SYMBOL(protocol_class_pd_get_pdos);

int protocol_class_pd_get_pd_verifed(unsigned int port_num, int *pd_verifed)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_pd_verifed)
		return -1;

	return pd->ops->get_pd_verifed(pd_verifed, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_pd_verifed);

int protocol_class_pd_set_verify_process(unsigned int port_num, int verify_process)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_verify_process)
		return -1;

	return pd->ops->set_verify_process(verify_process, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_verify_process);

int protocol_class_pd_get_verify_process(unsigned int port_num, int *verify_process)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_verify_process)
		return -1;

	return pd->ops->get_verify_process(verify_process, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_verify_process);

int protocol_class_pd_set_pd_verifed(unsigned int port_num, int pd_verifed)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_pd_verifed)
		return -1;

	return pd->ops->set_pd_verifed(pd_verifed, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_pd_verifed);

int protocol_class_pd_get_has_dp(unsigned int port_num, bool *has_dp)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_has_dp)
		return -1;

	return pd->ops->get_has_dp(has_dp, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_has_dp);

int protocol_class_pd_get_cid_status(unsigned int port_num, bool *status)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_cid_status)
		return -1;

	return pd->ops->get_cid_status(status, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_cid_status);

int protocol_class_pd_get_otg_plugin_status(unsigned int port_num, bool *status)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_otg_plugin_status)
		return -1;

	return pd->ops->get_otg_plugin_status(status, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_otg_plugin_status);

int protocol_class_pd_set_cc_toggle(unsigned int port_num, bool en)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->set_cc_toggle)
		return -1;

	return pd->ops->set_cc_toggle(en, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_set_cc_toggle);

int protocol_class_pd_get_cc_toggle(unsigned int port_num, bool *en)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_cc_toggle)
		return -1;

	return pd->ops->get_cc_toggle(en, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_cc_toggle);

int protocol_class_pd_get_snk_src_mode(unsigned int port_num, int *snk_src_mode)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_snk_src_mode)
		return -1;

	return pd->ops->get_snk_src_mode(snk_src_mode, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_snk_src_mode);

int protocol_class_pd_get_cc_status(unsigned int port_num, bool *status)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_cc_status)
		return -1;

	return pd->ops->get_cc_status(status, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_cc_status);

int protocol_class_pd_get_cc_short_vbus(unsigned int port_num, int *cc_short_vbus)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_cc_short_vbus)
		return -1;

	return pd->ops->get_cc_short_vbus(cc_short_vbus, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_cc_short_vbus);

int protocol_class_pd_get_suspend_support_status(unsigned int port_num, bool *val)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_suspend_support_status)
		return -1;

	return pd->ops->get_suspend_support_status(val, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_suspend_support_status);

int protocol_class_pd_get_zimi_cypress_flag(unsigned int port_num, int *zimi_cypress_flag)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_zimi_cypress_flag)
		return -1;

	return pd->ops->get_zimi_cypress_flag(zimi_cypress_flag, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_zimi_cypress_flag);

int protocol_class_pd_get_support_keep_pdo(unsigned int port_num, int *value)
{
	struct protocol_pd_data *pd;

	if (port_num >= PROTOCOL_PD_PORT_MAX)
		return -1;

	pd = &g_protocol_pd_data[port_num];
	if (!pd || !pd->ops || !pd->ops->get_support_keep_pdo)
		return -1;

	return pd->ops->get_support_keep_pdo(value, pd->data);
}
EXPORT_SYMBOL(protocol_class_pd_get_support_keep_pdo);

int protocol_class_pd_get_port_num(void)
{
	return g_cur_port;
}
EXPORT_SYMBOL(protocol_class_pd_get_port_num);

int protocol_class_pd_register_ops(unsigned int port_num, struct protocol_class_pd_ops *ops,
				   void *data)
{
	if (port_num >= PROTOCOL_PD_PORT_MAX || !ops)
		return -1;

	g_protocol_pd_data[port_num].ops = ops;
	g_protocol_pd_data[port_num].data = data;

	return 0;
}
EXPORT_SYMBOL(protocol_class_pd_register_ops);

static int protocol_class_pd_set_adapter_verified(void *data, int verified)
{
	return protocol_class_pd_set_pd_verifed(g_cur_port, verified);
}

static int protocol_class_pd_get_adapter_verified(void *data, int *verified)
{
	return protocol_class_pd_get_pd_verifed(g_cur_port, verified);
}

static int protocol_class_pd_get_adapter_type(void *data, int *type)
{
	return protocol_class_pd_get_pd_type(g_cur_port, type);
}

static int protocol_class_pd_get_max_power(void *data, unsigned int *max_power)
{
	return 0;
}

/* Fixed PDOs only: an augmented PDO has different minimum and maximum voltages. */
static int protocol_class_pd_get_pwr_cap(void *data, struct adapter_power_cap_info *cap)
{
	struct pd_pdo pdos[PD_PDO_MAX] = { 0 };
	int i;

	if (protocol_class_pd_get_pdos(g_cur_port, pdos, PD_PDO_MAX))
		return -1;

	cap->nums = 0;
	for (i = 0; i < PD_PDO_MAX; i++) {
		if (!pdos[i].max_volt || pdos[i].max_volt != pdos[i].min_volt)
			continue;
		cap->pdo[cap->nums].max_curr = pdos[i].max_current;
		cap->pdo[cap->nums].min_volt = pdos[i].max_volt;
		cap->pdo[cap->nums].max_volt = pdos[i].max_volt;
		cap->pdo[cap->nums].max_power = pdos[i].max_current * pdos[i].max_volt / 1000;
		cap->nums++;
	}

	return cap->nums ? 0 : -1;
}

static int protocol_class_pps_set_volt_and_curr(void *data, int volt, int curr)
{
	return protocol_class_pd_set_pps_pdo_select(g_cur_port, volt, curr);
}

static int protocol_class_pps_get_pps_ptf(void *data, int *pps_ptf)
{
	return protocol_class_pd_get_pps_ptf(g_cur_port, pps_ptf);
}

static int protocol_class_pd_get_adapter_info(void *data, struct adapter_vendor_info *info)
{
	return 0;
}

/* Augmented PDOs only. */
static int protocol_class_pps_get_pwr_cap(void *data, struct adapter_power_cap_info *cap)
{
	struct pd_pdo pdos[PD_PDO_MAX] = { 0 };
	int i;

	if (protocol_class_pd_get_pdos(g_cur_port, pdos, PD_PDO_MAX))
		return -1;

	cap->nums = 0;
	for (i = 0; i < PD_PDO_MAX; i++) {
		if (pdos[i].max_volt == pdos[i].min_volt)
			continue;
		cap->pdo[cap->nums].max_curr = pdos[i].max_current;
		cap->pdo[cap->nums].min_volt = pdos[i].min_volt;
		cap->pdo[cap->nums].max_volt = pdos[i].max_volt;
		cap->pdo[cap->nums].max_power = pdos[i].max_current * pdos[i].max_volt / 1000;
		cap->nums++;
	}

	return cap->nums ? 0 : -1;
}

static int protocol_class_pps_get_volt_and_curr(void *data, int *volt, int *curr)
{
	return protocol_class_pd_get_pps_status(g_cur_port, volt, curr);
}

/*
 * Highest APDO power in W. With support_mode 2 a verified adapter only counts
 * its APDOs up to 11 V.
 */
static int protocol_class_pps_get_apdo_power(struct adapter_power_cap_info *cap, int pd_type)
{
	int power = 0;
	int i;

	for (i = 0; i < cap->nums; i++) {
		if (support_mode == PD_SUPPORT_MODE_LOW_VOLT &&
		    cap->pdo[i].max_volt > PD_APDO_LOW_VOLT_MAX && pd_type == PD_TYPE_PPS_VERIFIED)
			continue;
		power = max(power, cap->pdo[i].max_power / 1000);
	}

	return power;
}

static int protocol_class_pps_map_power(int power)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(mca_power_max_map); i++) {
		if (power == mca_power_max_map[i].power)
			return mca_power_max_map[i].max_power;
	}

	if (power >= 210)
		return 210;
	if (power >= 120)
		return 120;
	if (power >= 100)
		return 100;
	if (power >= 90)
		return 90;
	if (power >= 67)
		return 67;
	if (power >= 65)
		return 65;
	if (power >= 55)
		return 55;
	if (power >= 50)
		return 50;

	return power;
}

/*
 * A verified PPS adapter reports the rated power of its highest APDO, a 5 A
 * cable at 96 W or more counts as 100 W. Both are capped by the DT max_power.
 */
static int protocol_class_pps_adapter_get_max_power(void *data, unsigned int *max_power)
{
	struct adapter_power_cap_info cap = { 0 };
	int pd_type = 0;
	int power, adv_curr = 0;
	int i;

	*max_power = 0;
	protocol_class_pd_get_pd_type(g_cur_port, &pd_type);
	if (pd_type != PD_TYPE_PPS && pd_type != PD_TYPE_PPS_VERIFIED)
		return 0;

	protocol_class_pps_get_pwr_cap(data, &cap);
	power = protocol_class_pps_get_apdo_power(&cap, pd_type);
	for (i = 0; i < PD_PDO_MAX; i++) {
		if (cap.pdo[i].min_volt <= PD_ADV_CURR_VOLT &&
		    cap.pdo[i].max_volt >= PD_ADV_CURR_VOLT) {
			adv_curr = cap.pdo[i].max_curr;
			break;
		}
	}

	mca_log_info("type: %d, device_max_power: %d, power: %d, adv_curr: %d\n", pd_type,
		     device_max_power, power, adv_curr);

	if (pd_type != PD_TYPE_PPS) {
		if (power >= 96 && (adv_curr == 4800 || adv_curr == 5000))
			power = 100;
		else
			power = protocol_class_pps_map_power(power);
	}

	*max_power = min_t(int, power, device_max_power);

	return 0;
}

static int protocol_class_pps_adapter_get_pwr_max_power(void *data, unsigned int *max_power)
{
	struct adapter_power_cap_info cap = { 0 };
	int pd_type = 0;
	int power = 0;

	*max_power = 0;
	protocol_class_pd_get_pd_type(g_cur_port, &pd_type);
	if (pd_type != PD_TYPE_PPS && pd_type != PD_TYPE_PPS_VERIFIED)
		return 0;

	if (!protocol_class_pps_get_pwr_cap(data, &cap))
		power = protocol_class_pps_get_apdo_power(&cap, pd_type);

	*max_power = power;
	mca_log_info("get_pwr_max_power %d\n", power);

	return 0;
}

static struct adapter_protocol_class_ops g_protocol_pd_ops = {
	.set_adapter_verified = protocol_class_pd_set_adapter_verified,
	.get_adapter_verified = protocol_class_pd_get_adapter_verified,
	.get_adapter_type = protocol_class_pd_get_adapter_type,
	.get_adapter_max_power = protocol_class_pd_get_max_power,
	.get_adapter_power_cap = protocol_class_pd_get_pwr_cap,
	.set_adapter_volt_and_curr = protocol_class_pps_set_volt_and_curr,
	.get_adapter_pps_ptf = protocol_class_pps_get_pps_ptf,
	.get_adapter_info = protocol_class_pd_get_adapter_info,
};

static struct adapter_protocol_class_ops g_protocol_pps_ops = {
	.get_adapter_max_power = protocol_class_pps_adapter_get_max_power,
	.get_adapter_power_cap = protocol_class_pps_get_pwr_cap,
	.set_adapter_volt_and_curr = protocol_class_pps_set_volt_and_curr,
	.get_adapter_volt_and_curr = protocol_class_pps_get_volt_and_curr,
	.get_adapter_pps_ptf = protocol_class_pps_get_pps_ptf,
	.get_adapter_info = protocol_class_pd_get_adapter_info,
	.get_adapter_pwr_max_power = protocol_class_pps_adapter_get_pwr_max_power,
};

/* The first port in sink or source mode becomes the active port. */
static int protocol_pd_notify_cb(struct notifier_block *nb, unsigned long event, void *data)
{
	struct protocol_pd_data *pd;
	int mode = 0;
	int port = 0;
	int i;

	for (i = 0; i < PROTOCOL_PD_PORT_MAX; i++) {
		pd = &g_protocol_pd_data[i];
		if (!pd->ops || !pd->ops->get_snk_src_mode)
			continue;
		pd->ops->get_snk_src_mode(&mode, pd->data);
		if (mode >= PD_SNK_SRC_MODE_MIN && mode <= PD_SNK_SRC_MODE_MAX) {
			port = i;
			break;
		}
	}

	g_cur_port = port;
	mca_log_info("cur active port %d\n", port);

	return NOTIFY_OK;
}

static int protocol_pd_connect_cb(struct notifier_block *nb, unsigned long event, void *data)
{
	if (event == MCA_EVENT_USB_DISCONNECT)
		max_apdo_max = 0;

	return 0;
}

static int protocol_type_change_cb(struct notifier_block *nb, unsigned long event, void *data)
{
	unsigned int power = 0;

	if (event == MCA_EVENT_TYPE_CHANGE_PPS) {
		protocol_class_pps_adapter_get_max_power(NULL, &power);
		max_apdo_max = max_t(int, power, max_apdo_max);
	}

	return 0;
}

static ssize_t pd_class_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t pd_class_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count);

static struct mca_sysfs_attr_info pd_class_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_CC_ORIENTATION, cc_orientation),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_APDO_MAX, apdo_max),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_HAS_DP, has_dp),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_CID_STATUS, cid_status),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_OTG_UI_SUPPORT, otg_ui_support),
	mca_sysfs_attr_rw(pd_class_sysfs, 0640, PD_CLASS_PROP_CC_TOGGLE, cc_toggle),
	mca_sysfs_attr_rw(pd_class_sysfs, 0640, PD_CLASS_PROP_PPS_PTF, pps_ptf),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_CC_SHORT_VBUS, cc_short_vbus),
	mca_sysfs_attr_ro(pd_class_sysfs, 0440, PD_CLASS_PROP_TYPEC_MODE, typec_mode),
};

#define PD_CLASS_SYSFS_ATTRS_SIZE	ARRAY_SIZE(pd_class_sysfs_field_tbl)

static ssize_t pd_class_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_sysfs_attr_info *attr_info;
	unsigned int power = 0;
	int pd_type = 0;
	bool flag = false;
	int val = 0;
	int len;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, pd_class_sysfs_field_tbl,
					  PD_CLASS_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case PD_CLASS_PROP_CC_ORIENTATION:
		protocol_class_pd_get_typec_cc_orientation(g_cur_port, &val);
		len = scnprintf(buf, PAGE_SIZE, "%d\n", val);
		protocol_class_pd_get_typec_cc_orientation(g_cur_port, &val);
		mca_log_err("read cc_orientation: cur_port %d %d\n", g_cur_port, val);
		return len;
	case PD_CLASS_PROP_APDO_MAX:
		protocol_class_pps_adapter_get_max_power(NULL, &power);
		max_apdo_max = max_t(int, power, max_apdo_max);
		len = scnprintf(buf, PAGE_SIZE, "%d\n", max_apdo_max);
		mca_log_err("read apdo_max: %d\n", max_apdo_max);
		return len;
	case PD_CLASS_PROP_HAS_DP:
		protocol_class_pd_get_has_dp(g_cur_port, &flag);
		len = scnprintf(buf, PAGE_SIZE, "%d\n", flag);
		mca_log_err("read has_dp: %d\n", flag);
		return len;
	case PD_CLASS_PROP_CID_STATUS:
		protocol_class_pd_get_cid_status(g_cur_port, &flag);
		return scnprintf(buf, PAGE_SIZE, "%d\n", flag);
	case PD_CLASS_PROP_OTG_UI_SUPPORT:
		return scnprintf(buf, PAGE_SIZE, "%d\n", 1);
	case PD_CLASS_PROP_CC_TOGGLE:
		protocol_class_pd_get_cc_toggle(g_cur_port, &flag);
		return scnprintf(buf, PAGE_SIZE, "%d\n", flag);
	case PD_CLASS_PROP_CC_SHORT_VBUS:
		protocol_class_pd_get_cc_short_vbus(g_cur_port, &val);
		return scnprintf(buf, PAGE_SIZE, "%d\n", val);
	case PD_CLASS_PROP_PPS_PTF:
		protocol_class_pd_get_pd_type(g_cur_port, &pd_type);
		if (pd_type == PD_TYPE_PPS || pd_type == PD_TYPE_PPS_VERIFIED)
			protocol_class_pd_get_pps_ptf(g_cur_port, &val);
		len = scnprintf(buf, PAGE_SIZE, "%d\n", val);
		mca_log_err("read buf: %d\n", (int)(uintptr_t)buf);
		return len;
	case PD_CLASS_PROP_TYPEC_MODE:
		protocol_class_pd_get_typec_mode(g_cur_port, &val);
		return scnprintf(buf, PAGE_SIZE, "%d\n", val);
	default:
		return 0;
	}
}

static ssize_t pd_class_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, pd_class_sysfs_field_tbl,
					  PD_CLASS_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	if (attr_info->sysfs_attr_name == PD_CLASS_PROP_CC_TOGGLE) {
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		protocol_class_pd_set_cc_toggle(g_cur_port, !!val);
	}

	return count;
}

static int protocol_pd_class_probe(struct platform_device *pdev)
{
	int ret;

	ret = protocol_class_register_ops(PROTOCOL_CLASS_PD, &g_protocol_pd_ops, NULL);
	if (ret)
		return ret;

	ret = protocol_class_register_ops(PROTOCOL_CLASS_PPS, &g_protocol_pps_ops, NULL);
	if (ret)
		return ret;

	mca_parse_dts_u32(pdev->dev.of_node, "max_power", &device_max_power, 0);
	mca_parse_dts_u32(pdev->dev.of_node, "support_mode", &support_mode, 0);

	g_pd_class_ntf.notifier_call = protocol_pd_notify_cb;
	ret = mca_event_block_notify_register(MCA_EVENT_TYPE_PD, &g_pd_class_ntf);
	g_connect_nb.notifier_call = protocol_pd_connect_cb;
	ret |= mca_event_block_notify_register(MCA_EVENT_TYPE_USB_CONNECT, &g_connect_nb);
	g_type_change_nb.notifier_call = protocol_type_change_cb;
	ret |= mca_event_block_notify_register(MCA_EVENT_TYPE_TYPE_CHANGE, &g_type_change_nb);
	if (ret)
		return -EPROBE_DEFER;

	g_cur_port = 0;
	mca_sysfs_create_files(SYSFS_DEV_3, pd_class_sysfs_field_tbl, PD_CLASS_SYSFS_ATTRS_SIZE);
	mca_log_err("probe ok\n");

	return 0;
}

static void protocol_pd_class_remove(struct platform_device *pdev)
{
}

static void protocol_pd_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,protocol_pd" },
	{ },
};

static struct platform_driver protocol_pd_class_driver = {
	.driver = {
		.name = "protocol_pd_class",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = protocol_pd_class_probe,
	.remove = protocol_pd_class_remove,
	.shutdown = protocol_pd_class_shutdown,
};

module_platform_driver(protocol_pd_class_driver);

MODULE_DESCRIPTION("protocol pd class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
