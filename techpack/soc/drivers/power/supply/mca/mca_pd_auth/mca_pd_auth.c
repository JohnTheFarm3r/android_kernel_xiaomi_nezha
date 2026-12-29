// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB PD adapter authentication. Exposes the PD verification state and the
 * vendor defined message exchange of the PD class to user space under
 * typec/strategy_pd_auth.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "pd_auth"

#define MCA_EVENT_TYPE_CHARGER		1
#define MCA_EVENT_CHARGE_TYPE_CHANGE	5
#define MCA_EVENT_PD_VERIFY_DONE	7

#define PD_TYPE_PPS_VERIFIED		12
#define XIAOMI_USB_VID			0x2717
#define MCA_MIEVENT_PD_AUTH_FAIL	0

#define USBPD_UVDM_SS_LEN		4
#define PD_AUTH_NR_PDOS			7
#define PD_AUTH_VDM_HEX_LEN		64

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
	USBPD_UVDM_RESERVED,
	USBPD_UVDM_CONNECT = 200,
};

enum pd_data_role {
	PD_DATA_ROLE_UFP = 1,
	PD_DATA_ROLE_DFP = 2,
};

struct usbpd_vdm_data {
	int ta_version;
	int ta_temp;
	int ta_voltage;
	int reauth;
	unsigned long s_secret[USBPD_UVDM_SS_LEN];
	unsigned long digest[USBPD_UVDM_SS_LEN];
};

struct pd_pdo {
	int max_volt;
	int volt;
	int curr;
	int type;
};

extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_charge_mievent_report(unsigned int id, void *params, int num) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int protocol_class_pd_get_port_num(void) __weak;
extern int protocol_class_pd_get_adapter_id(int port, u32 *val) __weak;
extern int protocol_class_pd_get_product_vdo(int port, u32 *val) __weak;
extern int protocol_class_pd_get_adapter_svid(int port, u32 *val) __weak;
extern int protocol_class_pd_request_vdm_cmd(int port, int cmd, void *data, int len) __weak;
extern int protocol_class_pd_get_vdm_cmd(int port, int *cmd,
					 struct usbpd_vdm_data *vdm) __weak;
extern int protocol_class_pd_get_power_role(int port, u8 *role) __weak;
extern int protocol_class_pd_get_data_role(int port, u8 *role) __weak;
extern int protocol_class_pd_get_current_state(int port, char *buf, int len) __weak;
extern int protocol_class_pd_get_pdos(int port, struct pd_pdo *pdos, int nr) __weak;
extern int protocol_class_pd_set_verify_process(int port, int val) __weak;
extern int protocol_class_pd_get_verify_process(int port, int *val) __weak;
extern int protocol_class_pd_set_pd_verifed(int port, int val) __weak;
extern int protocol_class_pd_get_pd_verifed(int port, int *val) __weak;

enum pd_auth_attr {
	PD_AUTH_NAME,
	PD_AUTH_REQUEST_VDM_CMD,
	PD_AUTH_CURRENT_STATE,
	PD_AUTH_ADAPTER_ID,
	PD_AUTH_PRODUCT_VDO,
	PD_AUTH_ADAPTER_SVID,
	PD_AUTH_VERIFY_PROCESS,
	PD_AUTH_VERIFIED,
	PD_AUTH_CURRENT_PR,
	PD_AUTH_IS_PD_ADAPTER,
	PD_AUTH_DATA_ROLE,
};

struct strategy_pd_auth {
	struct device *dev;
	int charge_type;
};

static void strategy_pd_auth_fail_report_dfx(void)
{
	int port = protocol_class_pd_get_port_num();
	u32 svid = 0, adapter_id = 0;
	int online = 0;

	platform_class_buckchg_ops_get_online(0, &online);
	if (!online)
		return;

	protocol_class_pd_get_adapter_svid(port, &svid);
	if (svid != XIAOMI_USB_VID)
		return;

	protocol_class_pd_get_adapter_id(port, &adapter_id);
	mca_charge_mievent_report(MCA_MIEVENT_PD_AUTH_FAIL, &adapter_id, 1);
}

static ssize_t strategy_pd_auth_get_vdm_cmd(int port, char *buf)
{
	struct usbpd_vdm_data vdm = {};
	char digest[128] = "";
	char word[16];
	int cmd = 0;
	int i;

	protocol_class_pd_get_vdm_cmd(port, &cmd, &vdm);

	switch (cmd) {
	case USBPD_UVDM_CHARGER_VERSION:
		return sysfs_emit(buf, "%d,%x\n", cmd, vdm.ta_version);
	case USBPD_UVDM_CHARGER_VOLTAGE:
		return sysfs_emit(buf, "%d,%d\n", cmd, vdm.ta_voltage);
	case USBPD_UVDM_CHARGER_TEMP:
		return sysfs_emit(buf, "%d,%d\n", cmd, vdm.ta_temp);
	case USBPD_UVDM_AUTHENTICATION:
		for (i = 0; i < USBPD_UVDM_SS_LEN; i++) {
			snprintf(word, sizeof(word), "%08lx", vdm.digest[i]);
			strlcat(digest, word, sizeof(digest));
		}
		break;
	case USBPD_UVDM_REVERSE_AUTHEN:
		return sysfs_emit(buf, "%d,%d", cmd, vdm.reauth);
	case USBPD_UVDM_DISCONNECT:
	case USBPD_UVDM_SESSION_SEED:
	case USBPD_UVDM_VERIFIED:
	case USBPD_UVDM_REMOVE_COMPENSATION:
	case USBPD_UVDM_RESERVED:
		return sysfs_emit(buf, "%d,Null\n", cmd);
	default:
		/* feedback commands without payload */
		if ((cmd >= 50 && cmd < 60) || (cmd >= 100 && cmd < 110))
			return sysfs_emit(buf, "%d,Null\n", cmd);
		mca_log_err("feedback cmd:%d is not support\n", cmd);
		break;
	}

	return sysfs_emit(buf, "%d,%s\n", cmd, digest);
}

/* Upper and lower case hex digits, other characters are not rejected. */
static u8 strategy_pd_auth_hex_nibble(char c)
{
	return (c + (c >= ':' && c < 'g' ? 9 : 0)) & 0xf;
}

static ssize_t strategy_pd_auth_set_vdm_cmd(int port, const char *buf, size_t count)
{
	u32 data[10] = {};
	u8 *bytes = (u8 *)data;
	char str[PD_AUTH_VDM_HEX_LEN + 1] = "";
	int cmd = 0;
	int len, i;

	if (sscanf(buf, "%d,%64s", &cmd, str) < 1)
		return count;

	mca_log_info("buf:%s cmd:%d, buffer:%s\n", buf, cmd, str);

	len = strlen(str);
	for (i = 0; i + 1 < len; i += 2)
		bytes[i / 2] = strategy_pd_auth_hex_nibble(str[i]) << 4 |
			       strategy_pd_auth_hex_nibble(str[i + 1]);
	if (len & 1)
		bytes[len / 2] = strategy_pd_auth_hex_nibble(str[len - 1]);

	protocol_class_pd_request_vdm_cmd(port, cmd, data, DIV_ROUND_UP(len, 2));

	return count;
}

static ssize_t strategy_pd_auth_sysfs_show(struct device *dev, struct device_attribute *attr,
					   char *buf);
static ssize_t strategy_pd_auth_sysfs_store(struct device *dev, struct device_attribute *attr,
					    const char *buf, size_t count);

static struct mca_sysfs_attr_info strategy_pd_auth_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_NAME, name),
	mca_sysfs_attr_rw(strategy_pd_auth_sysfs, 0664, PD_AUTH_REQUEST_VDM_CMD, request_vdm_cmd),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_CURRENT_STATE, current_state),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_ADAPTER_ID, adapter_id),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_PRODUCT_VDO, product_vdo),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_ADAPTER_SVID, adapter_svid),
	mca_sysfs_attr_rw(strategy_pd_auth_sysfs, 0664, PD_AUTH_VERIFY_PROCESS, verify_process),
	mca_sysfs_attr_rw(strategy_pd_auth_sysfs, 0664, PD_AUTH_VERIFIED, verified),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_CURRENT_PR, current_pr),
	mca_sysfs_attr_ro(strategy_pd_auth_sysfs, 0440, PD_AUTH_IS_PD_ADAPTER, is_pd_adapter),
	mca_sysfs_attr_rw(strategy_pd_auth_sysfs, 0664, PD_AUTH_DATA_ROLE, data_role),
};

static struct attribute *
strategy_pd_auth_sysfs_attrs[ARRAY_SIZE(strategy_pd_auth_sysfs_field_tbl) + 1];

static const struct attribute_group strategy_pd_auth_sysfs_attr_group = {
	.attrs = strategy_pd_auth_sysfs_attrs,
};

static ssize_t strategy_pd_auth_sysfs_show(struct device *dev, struct device_attribute *attr,
					   char *buf)
{
	struct strategy_pd_auth *auth = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	struct pd_pdo pdos[PD_AUTH_NR_PDOS] = {};
	char state[64] = "";
	int port = protocol_class_pd_get_port_num();
	u32 val = 0;
	int ival = 0;
	u8 role = 0;
	int ret;

	info = mca_sysfs_lookup_attr(attr->attr.name, strategy_pd_auth_sysfs_field_tbl,
				     ARRAY_SIZE(strategy_pd_auth_sysfs_field_tbl));
	if (!auth || !info)
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case PD_AUTH_REQUEST_VDM_CMD:
		return strategy_pd_auth_get_vdm_cmd(port, buf);
	case PD_AUTH_CURRENT_STATE:
		protocol_class_pd_get_current_state(port, state, sizeof(state));
		return sysfs_emit(buf, "%s\n", state);
	case PD_AUTH_ADAPTER_ID:
		protocol_class_pd_get_adapter_id(port, &val);
		return sysfs_emit(buf, "%08x\n", val);
	case PD_AUTH_PRODUCT_VDO:
		protocol_class_pd_get_product_vdo(port, &val);
		return sysfs_emit(buf, "%08X\n", val);
	case PD_AUTH_ADAPTER_SVID:
		protocol_class_pd_get_adapter_svid(port, &val);
		return sysfs_emit(buf, "%04x\n", val);
	case PD_AUTH_VERIFY_PROCESS:
		protocol_class_pd_get_verify_process(port, &ival);
		return sysfs_emit(buf, "%d\n", ival);
	case PD_AUTH_VERIFIED:
		protocol_class_pd_get_pd_verifed(port, &ival);
		return sysfs_emit(buf, "%d\n", ival);
	case PD_AUTH_CURRENT_PR:
		ret = protocol_class_pd_get_power_role(port, &role);
		if (role == 1)
			return sysfs_emit(buf, "source\n");
		if (role == 0)
			return sysfs_emit(buf, "sink\n");
		return ret ? sysfs_emit(buf, "none\n") : 0;
	case PD_AUTH_IS_PD_ADAPTER:
		protocol_class_pd_get_pdos(port, pdos, PD_AUTH_NR_PDOS);
		return sysfs_emit(buf, pdos[1].volt ? "true\n" : "false\n");
	case PD_AUTH_DATA_ROLE:
		protocol_class_pd_get_data_role(port, &role);
		if (role == PD_DATA_ROLE_DFP)
			return sysfs_emit(buf, "dfp\n");
		if (role == PD_DATA_ROLE_UFP)
			return sysfs_emit(buf, "ufp\n");
		return sysfs_emit(buf, "unknown\n");
	default:
		return 0;
	}
}

static ssize_t strategy_pd_auth_sysfs_store(struct device *dev, struct device_attribute *attr,
					    const char *buf, size_t count)
{
	struct strategy_pd_auth *auth = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int port = protocol_class_pd_get_port_num();
	int val, done;

	info = mca_sysfs_lookup_attr(attr->attr.name, strategy_pd_auth_sysfs_field_tbl,
				     ARRAY_SIZE(strategy_pd_auth_sysfs_field_tbl));
	if (!auth || !info)
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case PD_AUTH_REQUEST_VDM_CMD:
		return strategy_pd_auth_set_vdm_cmd(port, buf, count);
	case PD_AUTH_VERIFY_PROCESS:
		if (kstrtoint(buf, 10, &val)) {
			mca_log_err("verify process value invalid %s\n", buf);
			return -EINVAL;
		}
		protocol_class_pd_set_verify_process(port, val);
		if (!val) {
			done = 1;
			mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_PD_VERIFY_DONE,
					       &done);
		}
		break;
	case PD_AUTH_VERIFIED:
		if (kstrtoint(buf, 10, &val)) {
			mca_log_err("verified value invalid %s\n", buf);
			return -EINVAL;
		}
		mca_log_info("set pd verified %d\n", val);
		protocol_class_pd_set_pd_verifed(port, val);
		if (val) {
			auth->charge_type = PD_TYPE_PPS_VERIFIED;
			mca_event_block_notify(MCA_EVENT_TYPE_CHARGER,
					       MCA_EVENT_CHARGE_TYPE_CHANGE, &auth->charge_type);
		} else {
			strategy_pd_auth_fail_report_dfx();
		}
		break;
	case PD_AUTH_DATA_ROLE:
		mca_log_info("set data_role: %s\n", buf);
		if (!strncmp(buf, "dfp", 3))
			val = PD_DATA_ROLE_DFP;
		else if (!strncmp(buf, "ufp", 3))
			val = PD_DATA_ROLE_UFP;
		else
			return -EINVAL;
		protocol_class_pd_request_vdm_cmd(port, USBPD_UVDM_CONNECT, &val, sizeof(val));
		break;
	default:
		break;
	}

	return count;
}

static int strategy_pd_auth_probe(struct platform_device *pdev)
{
	struct strategy_pd_auth *auth;

	mca_log_info("probe begin\n");

	auth = devm_kzalloc(&pdev->dev, sizeof(*auth), GFP_KERNEL);
	if (!auth)
		return -ENOMEM;

	auth->dev = &pdev->dev;
	platform_set_drvdata(pdev, auth);

	mca_sysfs_init_attrs(strategy_pd_auth_sysfs_attrs, strategy_pd_auth_sysfs_field_tbl,
			     ARRAY_SIZE(strategy_pd_auth_sysfs_field_tbl));
	mca_sysfs_create_link_group(SYSFS_DEV_3, "strategy_pd_auth", auth->dev,
				    &strategy_pd_auth_sysfs_attr_group);

	mca_log_err("probe end\n");

	return 0;
}

static void strategy_pd_auth_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group(SYSFS_DEV_3, "strategy_pd_auth", &pdev->dev,
				    &strategy_pd_auth_sysfs_attr_group);
}

static const struct of_device_id strategy_pd_auth_match_table[] = {
	{ .compatible = "mca,strategy_pd_auth" },
	{ }
};
MODULE_DEVICE_TABLE(of, strategy_pd_auth_match_table);

static struct platform_driver strategy_pd_auth_driver = {
	.driver = {
		.name = "strategy_pd_auth",
		.of_match_table = strategy_pd_auth_match_table,
	},
	.probe = strategy_pd_auth_probe,
	.remove = strategy_pd_auth_remove,
};
module_platform_driver(strategy_pd_auth_driver);

MODULE_DESCRIPTION("Xiaomi PD adapter authentication");
MODULE_AUTHOR("yinshunan@xiaomi.com");
MODULE_LICENSE("GPL");
