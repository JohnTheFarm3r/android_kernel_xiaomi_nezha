// SPDX-License-Identifier: GPL-2.0-only
/*
 * Wireless reverse charging (TX) strategy. Switches the wireless chip to
 * transmitter mode, powers it from the selected boost source (PMIC reverse
 * boost, external boost, wired adapter or charge pump reverse mode), handles
 * the TX interrupts and the stylus (pen) charging state, and drives wireless
 * chip firmware updates.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_wireless_revchg"

#define STRATEGY_BUCKCHG		0
#define STRATEGY_QUICKCHG		1
#define STRATEGY_WIRELESS		2
#define STRATEGY_WLS_REV		4

#define STRATEGY_EV_REV_CHG		18
#define STRATEGY_EV_CP_REV_EXIT		75
#define WLS_STATUS_REV_TEST		7

#define REV_BOOST_PMIC			0
#define REV_BOOST_EXT			2
#define REV_BOOST_ADAPTER		3
#define REV_BOOST_CP			4
#define REV_BOOST_SRC_MAX		5

#define REV_BOOST_MODE_FLAG		0x20000
#define REV_BOOST_START_MV		5000
#define REV_BOOST_STOP_MV		5200
#define REV_BOOST_STEP_MV		500

#define REV_STATE_START			0
#define REV_STATE_TRANSFER_TIMEOUT	1
#define REV_STATE_STOP			2
#define REV_STATE_WLS_ONLINE		3
#define REV_STATE_GET_RX		4
#define REV_STATE_PING_TIMEOUT		5

#define FW_STATE_NO_UPDATE		0
#define FW_STATE_UPDATING		2
#define FW_STATE_SUCCESS		3
#define FW_STATE_FAIL			4

#define FW_CMD_ERASE			97
#define FW_CMD_OTG_CHECK		98
#define FW_CMD_CHECK			99
#define FW_CMD_FORCE			100
#define FW_CMD_BIN			101
#define FW_CMD_MAX			102
#define FW_VERSION_OK			7
#define FW_CONFIRM_DATA			102

#define ADAPTER_PORT_USB		5
#define ADAPTER_TYPE_SDP		1
#define ADAPTER_TYPE_DCP		2
#define CP_MODE_REVERSE_BIT		BIT(2)
#define CP_MODE_REVERSE			4
#define CP_MODE_FORWARD			1
#define CP_INT_STAT_VBUS		5
#define CP_INT_VBUS_OK			1
#define WLS_ENABLE_MODE_FW		8
#define WLS_CHARGE_TYPE_PEN		4
#define EVENT_BLOCK_REV_CHG		4

#define MIEVENT_REV_FOD			42
#define MIEVENT_REV_OCP			43
#define MIEVENT_REV_OTP			44
#define MIEVENT_REV_I2C_ERR		45
#define MIEVENT_FW_UPDATE_FAIL		48

#define DFX_CODE_DEFAULT		66
#define DFX_CODE_OCP			43
#define TX_ERR_CODE_OCP			2
#define TX_ERR_CODE_OTP			4
#define PEN_SOC_FULL			100
#define PEN_SOC_FULL_CNT_MAX		18
#define PEN_SS_VOLTAGE_MIN		100
#define PEN_PLACE_ERR_SS		1
#define PEN_PLACE_ERR_HALL		2
#define PEN_HALL3_BIT			BIT(3)
#define PEN_HALL4_BIT			BIT(4)

#define QUICK_REVCHG_MIN_SOC		70
#define QUICK_REVCHG_IBAT_HIGH		10000
#define QUICK_REVCHG_LOOP_MS		1000
#define I2C_CHECK_RETRY			3
#define SHUTDOWN_WAIT_MAX		15000
#define CP_REVERSE_DELAY_MS		5000
#define UEVENT_LEN			500
#define SYSFS_ATTR_COUNT		16

enum wls_rev_event {
	WLS_REV_EV_USB_ONLINE = 0,
	WLS_REV_EV_USB_CONNECT = 1,
	WLS_REV_EV_WLS_ONLINE = 2,
	WLS_REV_EV_WLS_CONNECT = 3,
	WLS_REV_EV_RTX_INT = 8,
	WLS_REV_EV_PEN_PPE_HALL = 9,
	WLS_REV_EV_PEN_HALL = 10,
	WLS_REV_EV_CP_CBOOT_SHORT = 33,
	WLS_REV_EV_ANTIBURN = 37,
	WLS_REV_EV_BATT_MISS = 38,
	WLS_REV_EV_BATT_EMERG = 40,
	WLS_REV_EV_LPD = 42,
	WLS_REV_EV_CC_SHORT_VBUS = 44,
	WLS_REV_EV_ADSP_CRASH = 52,
	WLS_REV_EV_ADSP_RESTORE = 53,
	WLS_REV_EV_OTG_PRESENT = 74,
};

enum wls_rtx_int {
	RTX_INT_PING = 1,
	RTX_INT_GET_RX,
	RTX_INT_CEP_TIMEOUT,
	RTX_INT_EPT,
	RTX_INT_PROTECTION,
	RTX_INT_GET_TX,
	RTX_INT_REVERSE_TEST_READY,
	RTX_INT_REVERSE_TEST_DONE,
	RTX_INT_FOD,
	RTX_INT_EPT_PKT,
	RTX_INT_ERR_CODE,
	RTX_INT_ENABLE_REV_CP_MODE = 13,
	RTX_INT_TX_DET_RX = 15,
	RTX_INT_TX_CONFIG,
	RTX_INT_TX_CHS_UPDATE,
	RTX_INT_TX_BLE_CONNECT,
};

enum wls_rev_attr {
	WLS_REV_ATTR_WIRELESS_CHIP_FW,
	WLS_REV_ATTR_WLS_FW_STATE,
	WLS_REV_ATTR_REVERSE_CHG_MODE,
	WLS_REV_ATTR_REVERSE_CHG_STATE,
	WLS_REV_ATTR_PEN_SOC,
	WLS_REV_ATTR_PEN_UP_HALL_N,
	WLS_REV_ATTR_PEN_UP_HALL_S,
	WLS_REV_ATTR_PEN_DOWN_HALL_N,
	WLS_REV_ATTR_PEN_DOWN_HALL_S,
	WLS_REV_ATTR_PEN_PPE_HALL_N,
	WLS_REV_ATTR_PEN_PPE_HALL_S,
	WLS_REV_ATTR_PEN_SS_VOLTAGE,
	WLS_REV_ATTR_TX_VOUT,
	WLS_REV_ATTR_TX_IOUT,
	WLS_REV_ATTR_TX_TDIE,
	WLS_REV_ATTR_PEN_PLACE_ERR,
};

struct mca_votable;

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct mca_wireless_revchg {
	struct device *dev;
	struct mca_votable *usbin_rev_disable_votable;
	struct notifier_block shutdown_nb;
	struct delayed_work monitor_work;
	struct delayed_work charge_config_work;
	struct delayed_work tx_ping_timeout_work;
	struct delayed_work tx_transfer_timeout_work;
	struct delayed_work disable_tx_work;
	struct delayed_work enable_tx_work;
	struct delayed_work update_to_wire_work;
	struct delayed_work update_to_boost_work;
	struct delayed_work update_fw_work;
	struct delayed_work poweron_update_work;
	struct delayed_work test_start_work;
	struct delayed_work test_stop_work;
	struct delayed_work quick_revchg_monitor_work;
	struct delayed_work quick_recover_work;
	struct delayed_work pen_place_err_check_work;
	struct delayed_work pen_data_handle_work;
	struct delayed_work otg_mutex_work;
	int rev_boost_src;
	int rev_boost_default;
	int rev_boost_voltage;
	int support_quick_revchg;
	int quick_revchg_timing;
	int quick_revchg_min_temp;
	int quick_revchg_max_temp;
	int usb_present;
	int support_tx_only;
	bool otg_wls_mutex;
	u8 rsvd0[3];
	bool closing;
	bool reverse_chg_en;
	bool user_reverse_chg;
	bool bc12_reverse_chg;
	u8 rsvd1;
	bool wired_chg_ok;
	int reverse_chg_state;
	int int_index;
	bool fw_updating;
	bool fw_check_only;
	bool fw_from_bin;
	bool fw_force;
	bool fw_otg_check;
	bool fw_erase;
	bool fw_poweron;
	int fw_state;
	bool magnetic_case_flag;
	u8 rsvd2;
	bool in_config_work;
	bool q_value_checking;
	bool otg_present;
	u8 rsvd3[3];
	bool switching;
	bool rev_test;
	int force_stop;
	bool in_timeout_work;
	bool no_entry_quick_revchg;
	int pen_soc_full_cnt;
};

static_assert(offsetof(struct mca_wireless_revchg, shutdown_nb) == 16);
static_assert(offsetof(struct mca_wireless_revchg, monitor_work) == 40);
static_assert(offsetof(struct mca_wireless_revchg, charge_config_work) == 144);
static_assert(offsetof(struct mca_wireless_revchg, tx_ping_timeout_work) == 248);
static_assert(offsetof(struct mca_wireless_revchg, tx_transfer_timeout_work) == 352);
static_assert(offsetof(struct mca_wireless_revchg, disable_tx_work) == 456);
static_assert(offsetof(struct mca_wireless_revchg, enable_tx_work) == 560);
static_assert(offsetof(struct mca_wireless_revchg, update_to_wire_work) == 664);
static_assert(offsetof(struct mca_wireless_revchg, update_to_boost_work) == 768);
static_assert(offsetof(struct mca_wireless_revchg, update_fw_work) == 872);
static_assert(offsetof(struct mca_wireless_revchg, poweron_update_work) == 976);
static_assert(offsetof(struct mca_wireless_revchg, test_start_work) == 1080);
static_assert(offsetof(struct mca_wireless_revchg, test_stop_work) == 1184);
static_assert(offsetof(struct mca_wireless_revchg, quick_revchg_monitor_work) == 1288);
static_assert(offsetof(struct mca_wireless_revchg, quick_recover_work) == 1392);
static_assert(offsetof(struct mca_wireless_revchg, pen_place_err_check_work) == 1496);
static_assert(offsetof(struct mca_wireless_revchg, pen_data_handle_work) == 1600);
static_assert(offsetof(struct mca_wireless_revchg, otg_mutex_work) == 1704);
static_assert(offsetof(struct mca_wireless_revchg, rev_boost_src) == 1808);
static_assert(offsetof(struct mca_wireless_revchg, usb_present) == 1836);
static_assert(offsetof(struct mca_wireless_revchg, support_tx_only) == 1840);
static_assert(offsetof(struct mca_wireless_revchg, otg_wls_mutex) == 1844);
static_assert(offsetof(struct mca_wireless_revchg, closing) == 1848);
static_assert(offsetof(struct mca_wireless_revchg, wired_chg_ok) == 1853);
static_assert(offsetof(struct mca_wireless_revchg, reverse_chg_state) == 1856);
static_assert(offsetof(struct mca_wireless_revchg, int_index) == 1860);
static_assert(offsetof(struct mca_wireless_revchg, fw_updating) == 1864);
static_assert(offsetof(struct mca_wireless_revchg, fw_poweron) == 1870);
static_assert(offsetof(struct mca_wireless_revchg, fw_state) == 1872);
static_assert(offsetof(struct mca_wireless_revchg, magnetic_case_flag) == 1876);
static_assert(offsetof(struct mca_wireless_revchg, in_config_work) == 1878);
static_assert(offsetof(struct mca_wireless_revchg, otg_present) == 1880);
static_assert(offsetof(struct mca_wireless_revchg, switching) == 1884);
static_assert(offsetof(struct mca_wireless_revchg, rev_test) == 1885);
static_assert(offsetof(struct mca_wireless_revchg, force_stop) == 1888);
static_assert(offsetof(struct mca_wireless_revchg, in_timeout_work) == 1892);
static_assert(offsetof(struct mca_wireless_revchg, no_entry_quick_revchg) == 1893);
static_assert(offsetof(struct mca_wireless_revchg, pen_soc_full_cnt) == 1896);
static_assert(sizeof(struct mca_wireless_revchg) == 1904);

extern bool mca_bmd_is_batt_missing(void) __weak;
extern int mca_charge_mievent_report(int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int id, int state) __weak;
extern struct mca_votable *mca_create_votable(const char *name, int type,
					      int (*cb)(struct mca_votable *votable, void *data,
							int result, const char *client),
					      int default_result, void *data) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_report_multiple_uevent(struct mca_event_uevent *uevent, int num) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_strategy_func_get_status(int type, int status, void *val) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_otg_boost_enable_status(int role, int *sts) __weak;
extern int platform_class_buckchg_ops_get_otg_gate_enable_status(int role, int *sts) __weak;
extern int platform_class_buckchg_ops_get_ovp_vth(int role, int *vth) __weak;
extern int platform_class_buckchg_ops_set_boost_enable(int role, int mode) __weak;
extern int platform_class_buckchg_ops_set_boost_voltage(int role, int volt) __weak;
extern int platform_class_buckchg_ops_set_ovp_vth(int role, int vth) __weak;
extern int platform_class_cp_enable_acdrv_manual(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate_with_check(int role, bool en, bool check) __weak;
extern int platform_class_cp_get_int_stat(int role, int idx, u8 *stat) __weak;
extern int platform_class_cp_get_mode(int role, int *mode) __weak;
extern int platform_class_cp_set_adjustadble_timeout(int role, int val) __weak;
extern int platform_class_cp_set_charging_enable(int role, bool en) __weak;
extern int platform_class_cp_set_mode(int role, int mode) __weak;
extern int platform_class_cp_set_qb(int role, bool en) __weak;
extern int platform_class_cp_set_vout2out_uvp(int role, bool en) __weak;
extern int platform_class_update_tx_magnetic_case_status(int role) __weak;
extern int platform_class_wireless_check_i2c_is_ok(int role) __weak;
extern int platform_class_wireless_check_ic_fw_version(int role, u8 *result) __weak;
extern int platform_class_wireless_download_fw_from_bin(int role) __weak;
extern int platform_class_wireless_download_fw_from_image(int role) __weak;
extern int platform_class_wireless_enable_rev_fod(int role, bool en) __weak;
extern int platform_class_wireless_enable_reverse_chg(int role, bool en) __weak;
extern int platform_class_wireless_erase_fw(int role) __weak;
extern int platform_class_wireless_get_fw_upgrade_fail_info(int role, const char **info) __weak;
extern int platform_class_wireless_get_magnetic_case_flag(int role, bool *flag) __weak;
extern int platform_class_wireless_get_pen_down_hall_n(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_down_hall_s(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_full_flag(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_hall_ppe_n(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_hall_ppe_s(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_mac(int role, u64 *mac) __weak;
extern int platform_class_wireless_get_pen_place_err(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_soc(int role, int *soc) __weak;
extern int platform_class_wireless_get_pen_up_hall_n(int role, int *val) __weak;
extern int platform_class_wireless_get_pen_up_hall_s(int role, int *val) __weak;
extern int platform_class_wireless_get_poweroff_err_code(int role, u8 *code) __weak;
extern int platform_class_wireless_get_reverse_chg_en(int role, int *en) __weak;
extern int platform_class_wireless_get_saved_fw_version(int role, char *ver) __weak;
extern int platform_class_wireless_get_ss_voltage(int role, int *val) __weak;
extern int platform_class_wireless_get_temp(int role, int *temp) __weak;
extern int platform_class_wireless_get_trx_isense(int role, int *val) __weak;
extern int platform_class_wireless_get_trx_vrect(int role, int *val) __weak;
extern int platform_class_wireless_get_tx_err_code(int role, u8 *err, u8 *dfx) __weak;
extern int platform_class_wireless_get_tx_iout(int role, int *val) __weak;
extern int platform_class_wireless_get_tx_vout(int role, int *val) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_wireless_set_charge_type(int role, int type) __weak;
extern int platform_class_wireless_set_confirm_data(int role, int data) __weak;
extern int platform_class_wireless_set_enable_mode(int role, int mode, bool en) __weak;
extern int platform_class_wireless_set_external_boost_enable(int role, bool en) __weak;
extern int platform_class_wireless_set_pen_place_err(int role, int err) __weak;
extern int platform_class_wireless_set_tx_cust_operation(int role) __weak;
extern int protocol_class_get_adapter_type(int port, int *type) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_rsoc(int *rsoc) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;

static struct mca_wireless_revchg *g_wls_rev_info;
static ATOMIC_NOTIFIER_HEAD(pen_charge_state_notifier);

static int mca_wireless_rev_charge_config(int en);
static void mca_wireless_rev_set_reverse_src(int src);

static void mca_wireless_rev_report_uevent(const char *fmt, int val)
{
	struct mca_event_uevent uevent = { };
	char buf[UEVENT_LEN] = { 0 };

	uevent.len = snprintf(buf, sizeof(buf), fmt, val);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static void mca_wireless_rev_report_pen_mac(u64 mac)
{
	struct mca_event_uevent uevent = { };
	char buf[UEVENT_LEN] = { 0 };

	uevent.len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_PEN_MAC=%llx", mac);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static void mca_wireless_rev_report_state(struct mca_wireless_revchg *info, int state)
{
	info->reverse_chg_state = state;
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", state);
	if (info->support_tx_only)
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_CHG_STATE=%d", state);
}

static void mca_wireless_rev_report_fw_state(struct mca_wireless_revchg *info, int state)
{
	info->fw_state = state;
	mca_wireless_rev_report_uevent("POWER_SUPPLY_WLS_FW_STATE=%d", state);
}

int mca_wireless_rev_get_rev_boost_default(int *rev_boost_default)
{
	if (!g_wls_rev_info)
		return -1;

	*rev_boost_default = g_wls_rev_info->rev_boost_default;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_get_rev_boost_default);

int mca_wireless_rev_get_user_reverse_chg(bool *user_reverse_chg)
{
	if (!g_wls_rev_info)
		return -1;

	*user_reverse_chg = g_wls_rev_info->user_reverse_chg;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_get_user_reverse_chg);

int mca_wireless_rev_set_user_reverse_chg(bool user_reverse_chg)
{
	if (!g_wls_rev_info)
		return -1;

	g_wls_rev_info->user_reverse_chg = user_reverse_chg;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_set_user_reverse_chg);

int mca_wireless_rev_get_reverse_chg(bool *reverse_chg_en)
{
	if (!g_wls_rev_info)
		return -1;

	*reverse_chg_en = g_wls_rev_info->reverse_chg_en;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_get_reverse_chg);

int mca_wireless_rev_set_reverse_chg(bool reverse_chg_en)
{
	if (!g_wls_rev_info)
		return -1;

	g_wls_rev_info->reverse_chg_en = reverse_chg_en;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_set_reverse_chg);

int mca_wireless_rev_get_reverse_chg_state(int *state)
{
	if (!g_wls_rev_info)
		return -1;

	*state = g_wls_rev_info->reverse_chg_state;
	mca_log_info("wls_get_reverse_chg_state: %d\n", *state);
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_get_reverse_chg_state);

int mca_wireless_rev_set_firmware_state(int fw_update_state)
{
	if (!g_wls_rev_info)
		return -1;

	g_wls_rev_info->fw_state = fw_update_state;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_set_firmware_state);

int mca_wireless_rev_get_firmware_state(int *state)
{
	if (!g_wls_rev_info)
		return -1;

	*state = g_wls_rev_info->fw_state;
	mca_log_info("wls_get_firmware_update_state: %d\n", *state);
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_get_firmware_state);

int mca_wireless_rev_enable_reverse_charge(bool enable)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int present = 0, hall_up = 0, hall_down = 0, cp_mode = 0, delay;
	int ret;

	if (!info)
		return -1;

	if (info->fw_updating == 1) {
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
		mca_log_info("fw updating, don't enable reverse charge\n");
		return -1;
	}

	if (info->otg_wls_mutex == 1 && info->otg_present == 1) {
		if (enable) {
			info->reverse_chg_state = REV_STATE_STOP;
			mca_log_info("otg use PMIC_REV_BOOST and present, don't enable reverse charge\n");
			return -1;
		}
		if (info->q_value_checking == 1)
			goto q_value_check;
		goto close;
	}

	if (info->q_value_checking) {
q_value_check:
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
		mca_log_info("q value check is on going, don't enable reverse charge\n");
		return -1;
	}

	if (!enable)
		goto close;

	if (info->support_tx_only) {
		platform_class_wireless_get_pen_up_hall_n(0, &hall_up);
		platform_class_wireless_get_pen_down_hall_n(0, &hall_down);
		if (hall_up && hall_down) {
			mca_log_info("pen is not attached, don't enable reverse charge\n");
			return -1;
		}
	}

	platform_class_wireless_is_present(0, &present);
	if (present) {
		info->reverse_chg_state = REV_STATE_WLS_ONLINE;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d",
					       REV_STATE_WLS_ONLINE);
		mca_log_info("wireless charging, don't enable reverse charge\n");
		return -1;
	}

	pm_stay_awake(info->dev);
	info->reverse_chg_en = true;
	info->reverse_chg_state = REV_STATE_START;
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=%d", 1);
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_START);
	if (info->support_tx_only)
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_CHG_STATE=%d",
					       REV_STATE_START);
	mca_log_err("start reverse_charge_config_work\n");

	platform_class_cp_get_mode(0, &cp_mode);
	delay = (cp_mode & CP_MODE_REVERSE_BIT) ? CP_REVERSE_DELAY_MS : 0;
	queue_delayed_work(system_wq, &info->charge_config_work,
			   info->support_tx_only ? 0 : msecs_to_jiffies(delay + 200));
	queue_delayed_work(system_wq, &info->tx_ping_timeout_work,
			   msecs_to_jiffies(delay + 20000));
	queue_delayed_work(system_wq, &info->monitor_work, msecs_to_jiffies(300));
	if (info->support_tx_only)
		queue_delayed_work(system_wq, &info->pen_place_err_check_work,
				   msecs_to_jiffies(3000));
	mca_event_block_notify(0, EVENT_BLOCK_REV_CHG, &enable);

	return 0;

close:
	mca_log_err("close reverse charge");
	if (info->closing) {
		ret = 0;
		goto out;
	}

	if (info->support_tx_only && !info->in_config_work)
		cancel_delayed_work_sync(&info->charge_config_work);
	info->closing = true;
	mca_charge_mievent_set_state(0, 0);
	cancel_delayed_work_sync(&info->monitor_work);
	if (info->support_tx_only)
		cancel_delayed_work_sync(&info->pen_place_err_check_work);
	platform_class_wireless_enable_reverse_chg(0, false);
	mca_log_err("start reverse_charge_config\n");
	ret = mca_wireless_rev_charge_config(false);
	mca_log_err("stop reverse_charge_config\n");

	if (!info->switching) {
		info->reverse_chg_en = false;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=%d", 0);
		mca_event_block_notify(0, EVENT_BLOCK_REV_CHG, &enable);
	}

	if (!info->in_timeout_work) {
		cancel_delayed_work_sync(&info->tx_ping_timeout_work);
		cancel_delayed_work_sync(&info->tx_transfer_timeout_work);
	}

	if (!info->reverse_chg_en)
		pm_relax(info->dev);
	info->closing = false;

out:
	mca_log_err("close end");
	return ret;
}
EXPORT_SYMBOL(mca_wireless_rev_enable_reverse_charge);

int mca_wireless_rev_update_fw_version(int cmd)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	bool block = true;
	int usb_online = 0, present = 0, vcell = 0, rsoc = 0, cp_mode = 0;
	int ret;

	if (!info)
		return -1;

	if (info->fw_updating == 1) {
		mca_log_info("Firmware Update is on going!\n");
		return 0;
	}

	if (cmd < 0 || cmd >= FW_CMD_MAX) {
		mca_log_err("Firmware Update:invalid cmd\n");
		return -1;
	}

	if (info->reverse_chg_en == 1) {
		mca_wireless_rev_enable_reverse_charge(false);
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
		mca_log_info("Firmware Update is beginning, stop reverse chg\n");
	}

	platform_class_wireless_is_present(0, &present);
	if (present) {
		mca_log_info("power good on, stop fw update\n");
		return 0;
	}

	info->fw_erase = false;
	info->fw_check_only = false;
	info->fw_from_bin = false;
	info->fw_force = false;
	info->fw_otg_check = false;
	switch (cmd) {
	case FW_CMD_ERASE:
		info->fw_erase = true;
		break;
	case FW_CMD_OTG_CHECK:
		info->fw_otg_check = true;
		break;
	case FW_CMD_CHECK:
		info->fw_check_only = true;
		break;
	case FW_CMD_FORCE:
		info->fw_force = true;
		break;
	case FW_CMD_BIN:
		info->fw_from_bin = true;
		break;
	default:
		break;
	}
	info->fw_poweron = !cmd;

	platform_class_buckchg_ops_get_online(0, &usb_online);
	ret = strategy_class_fg_ops_get_voltage(&vcell);
	ret |= strategy_class_fg_ops_get_rsoc(&rsoc);
	mca_log_info("Fw update, usb_online = %d, rsoc =%d, vcell = %d", usb_online, rsoc, vcell);
	if (ret < 0) {
		mca_log_err("Fail get battery info!\n");
		return ret;
	}

	if (cmd || (vcell >= 3200 && rsoc >= 20 && !usb_online)) {
		mca_event_block_notify(0, EVENT_BLOCK_REV_CHG, &block);
		platform_class_cp_get_mode(0, &cp_mode);
		queue_delayed_work(system_wq, &info->update_fw_work,
				   msecs_to_jiffies((cp_mode & CP_MODE_REVERSE_BIT) ?
						    CP_REVERSE_DELAY_MS : 0));
	} else {
		mca_log_info("No update wls firmware: usb_online = %d, rsoc =%d, vcell = %d",
			     usb_online, rsoc, vcell);
	}

	return ret;
}
EXPORT_SYMBOL(mca_wireless_rev_update_fw_version);

int mca_wireless_rev_set_wired_chg_ok(bool ok)
{
	if (!g_wls_rev_info)
		return -1;

	g_wls_rev_info->wired_chg_ok = ok;
	return 0;
}
EXPORT_SYMBOL(mca_wireless_rev_set_wired_chg_ok);

int pen_charge_state_notifier_register_client(struct notifier_block *nb)
{
	return atomic_notifier_chain_register(&pen_charge_state_notifier, nb);
}
EXPORT_SYMBOL(pen_charge_state_notifier_register_client);

int pen_charge_state_notifier_unregister_client(struct notifier_block *nb)
{
	return atomic_notifier_chain_unregister(&pen_charge_state_notifier, nb);
}
EXPORT_SYMBOL(pen_charge_state_notifier_unregister_client);

static int mca_wireless_rev_external_boost_config(int en)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int ret, i;

	if (!info)
		return -1;

	if (en) {
		if (!info->support_tx_only) {
			ret = platform_class_cp_enable_ovpgate_with_check(0, true, false);
			mca_log_err("close ovp gate!!!,ret = %d", ret);
			msleep(100);
		}
		platform_class_wireless_set_external_boost_enable(0, true);
		msleep(20);
		for (i = 0; i < I2C_CHECK_RETRY; i++) {
			ret = platform_class_wireless_check_i2c_is_ok(0);
			if (!ret)
				break;
			msleep(20);
			mca_log_err("trx i2c check fail!");
		}
	} else {
		ret = platform_class_wireless_set_external_boost_enable(0, false);
		msleep(100);
		ret |= platform_class_cp_enable_ovpgate_with_check(0, true, true);
		mca_log_err("enable ovpgate!!!");
	}
	mca_log_err("set reverse boost done!!!,ret = %d", ret);

	return ret;
}

static int mca_wireless_rev_charger_boost_config(int en)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int present = 0;
	int mode, volt, vset, ret, i;

	if (!info)
		return -1;

	mode = en | (info->rev_boost_src << 8);
	if (en) {
		ret = platform_class_cp_enable_ovpgate_with_check(0, true, false);
		mca_log_err("close ovp gate");
		msleep(100);
		ret |= platform_class_buckchg_ops_set_boost_voltage(0, (info->rev_boost_src << 16) |
								       REV_BOOST_START_MV);
		mca_log_err("enable boost voltage ret = %d", ret);
		ret |= platform_class_buckchg_ops_set_boost_enable(0, mode | REV_BOOST_MODE_FLAG);
		mca_log_err("enable boost!!!ret = %d", ret);

		volt = REV_BOOST_START_MV;
		while (volt < info->rev_boost_voltage) {
			msleep(20);
			platform_class_wireless_is_present(0, &present);
			if (present)
				return -1;
			volt += REV_BOOST_STEP_MV;
			if (volt >= info->rev_boost_voltage) {
				vset = info->rev_boost_voltage | (info->rev_boost_src << 16);
				platform_class_buckchg_ops_set_boost_voltage(0, vset);
				mca_log_err("wireless_reverse_charger_boost_config:boost voltage end:%d\n",
					    info->rev_boost_voltage);
			} else {
				vset = volt | (info->rev_boost_src << 16);
				platform_class_buckchg_ops_set_boost_voltage(0, vset);
				mca_log_err("wireless_reverse_charger_boost_config:boost voltage:%d\n",
					    volt);
			}
		}

		msleep(20);
		for (i = 0; i < I2C_CHECK_RETRY; i++) {
			ret = platform_class_wireless_check_i2c_is_ok(0);
			if (!ret)
				break;
			msleep(20);
			mca_log_err("trx i2c check fail!");
		}
		if (ret)
			mca_charge_mievent_report(MIEVENT_REV_I2C_ERR, NULL, 0);
	} else if (info->otg_wls_mutex == 1 && info->otg_present == 1) {
		mca_log_err("otg present, not close boost\n");
		ret = 0;
	} else {
		ret = platform_class_buckchg_ops_set_boost_voltage(0, (info->rev_boost_src << 16) |
								      REV_BOOST_STOP_MV);
		ret |= platform_class_buckchg_ops_set_boost_enable(0, mode | REV_BOOST_MODE_FLAG);
		msleep(100);
		ret |= platform_class_cp_enable_ovpgate_with_check(0, true, true);
		mca_log_err("open ovpgate");
	}
	mca_log_err("revchg boost config done");

	return ret;
}

static int mca_wireless_rev_charger_cp_config(int en)
{
	static int old_ovp_vth;
	struct mca_wireless_revchg *info = g_wls_rev_info;

	if (en) {
		platform_class_buckchg_ops_get_ovp_vth(0, &old_ovp_vth);
		platform_class_buckchg_ops_set_ovp_vth(0, 0);
		mca_log_info("enable cp reverse boost");
		platform_class_cp_enable_ovpgate_with_check(0, true, false);
		platform_class_cp_enable_acdrv_manual(0, true);
		platform_class_cp_set_adjustadble_timeout(0, 0);
		platform_class_cp_set_mode(0, CP_MODE_REVERSE);
		platform_class_cp_set_qb(0, true);
		platform_class_cp_set_vout2out_uvp(0, true);
		return platform_class_cp_set_charging_enable(0, true);
	}

	if (!info)
		return -1;

	mca_log_info("disabel cp reverse boost");
	platform_class_cp_set_charging_enable(0, false);
	platform_class_cp_set_qb(0, false);
	platform_class_cp_set_mode(0, CP_MODE_FORWARD);
	platform_class_cp_set_vout2out_uvp(0, false);
	platform_class_buckchg_ops_set_ovp_vth(0, old_ovp_vth);
	platform_class_cp_enable_ovpgate_with_check(0, true, true);
	info->rev_boost_src = REV_BOOST_PMIC;
	mca_wireless_rev_charger_boost_config(false);

	return mca_strategy_func_process(STRATEGY_WIRELESS, STRATEGY_EV_CP_REV_EXIT, 0);
}

static int mca_wireless_rev_charger_adapter_config(int en)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int boost_en = 0, gate_en = 0;
	u8 vbus_stat = 0;

	if (!info)
		return -1;

	if (info->force_stop) {
		mca_log_err("hw error, return fail\n");
		return -1;
	}

	mca_strategy_func_process(STRATEGY_QUICKCHG, STRATEGY_EV_REV_CHG, en);
	mca_strategy_func_process(STRATEGY_BUCKCHG, STRATEGY_EV_REV_CHG, en);
	platform_class_cp_get_int_stat(0, CP_INT_STAT_VBUS, &vbus_stat);
	platform_class_buckchg_ops_get_otg_boost_enable_status(0, &boost_en);
	platform_class_buckchg_ops_get_otg_gate_enable_status(0, &gate_en);

	if (!en) {
		info->wired_chg_ok = false;
		mca_log_info("rev chg close\n");
		return 0;
	}

	if (vbus_stat != CP_INT_VBUS_OK || (gate_en && boost_en)) {
		mca_wireless_rev_set_reverse_src(REV_BOOST_PMIC);
		mca_log_err("should not be here, check code\n");
		return 0;
	}

	if (info->wired_chg_ok) {
		info->wired_chg_ok = false;
		return 0;
	}

	mca_log_err("wait vbus 9v fail!\n");
	return -1;
}

static int mca_wireless_rev_firmware_update_boost_config(int en)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int mode, volt, vset, ret, i;

	if (!info)
		return -1;

	if (info->otg_wls_mutex == 1 && info->otg_present == 1) {
		mca_log_err("otg present, skip fw update boost config\n");
		return 0;
	}

	mode = en | (info->rev_boost_default << 8);
	if (en) {
		platform_class_cp_enable_ovpgate_with_check(0, true, false);
		msleep(100);
		platform_class_buckchg_ops_set_boost_voltage(0, (info->rev_boost_default << 16) |
							     REV_BOOST_START_MV);
		platform_class_buckchg_ops_set_boost_enable(0, mode | REV_BOOST_MODE_FLAG);

		volt = REV_BOOST_START_MV;
		while (volt < info->rev_boost_voltage) {
			volt += REV_BOOST_STEP_MV;
			msleep(20);
			if (volt >= info->rev_boost_voltage) {
				vset = info->rev_boost_voltage | (info->rev_boost_default << 16);
				platform_class_buckchg_ops_set_boost_voltage(0, vset);
				mca_log_err("wireless_reverse_charger_boost_config:boost voltage end:%d\n",
					    info->rev_boost_voltage);
			} else {
				vset = volt | (info->rev_boost_default << 16);
				platform_class_buckchg_ops_set_boost_voltage(0, vset);
				mca_log_err("wireless_reverse_charger_boost_config:boost voltage:%d\n",
					    volt);
			}
		}

		msleep(20);
		for (i = 0; i < I2C_CHECK_RETRY; i++) {
			ret = platform_class_wireless_check_i2c_is_ok(0);
			if (!ret)
				break;
			msleep(20);
			mca_log_err("trx i2c check fail!");
		}
	} else {
		ret = platform_class_buckchg_ops_set_boost_voltage(0, (info->rev_boost_src << 16) |
								      REV_BOOST_STOP_MV);
		ret |= platform_class_buckchg_ops_set_boost_enable(0, mode | REV_BOOST_MODE_FLAG);
		msleep(100);
		ret |= platform_class_cp_enable_ovpgate_with_check(0, true, true);
		mca_log_err("open ovpgate");
	}
	mca_log_err("fw boost config done");

	return ret;
}

static int mca_wireless_rev_charge_config(int en)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int present = 0;
	int ret;

	if (!info)
		return -1;

	mca_log_err("wireless_reverse_charge_config:rev boost src:%d\n", info->rev_boost_src);
	platform_class_wireless_is_present(0, &present);
	if (en && present)
		return -1;

	if (info->fw_updating == 1) {
		if (info->rev_boost_default == REV_BOOST_EXT) {
			ret = mca_wireless_rev_external_boost_config(en);
			mca_log_err("fw update start external boost config");
			return ret;
		}
		if (info->rev_boost_default == REV_BOOST_PMIC) {
			ret = mca_wireless_rev_firmware_update_boost_config(en);
			mca_log_err("fw update start boost config");
			return ret;
		}
	}

	switch (info->rev_boost_src) {
	case REV_BOOST_PMIC:
		mca_log_err("start boost config");
		ret = mca_wireless_rev_charger_boost_config(en);
		mca_log_err("end boost config");
		return ret;
	case REV_BOOST_EXT:
		return mca_wireless_rev_external_boost_config(en);
	case REV_BOOST_ADAPTER:
		return mca_wireless_rev_charger_adapter_config(en);
	case REV_BOOST_CP:
		if (en) {
			mca_log_info("unreachable code, should not start boost config using CP_REVERSE");
		} else {
			mca_log_info("close cp reverse boost before disable cp reverse boost");
			mca_wireless_rev_charger_cp_config(false);
			cancel_delayed_work_sync(&info->quick_revchg_monitor_work);
		}
		return 0;
	default:
		return 0;
	}
}

static void mca_wireless_rev_switch_reverse_boost_src(int src)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	int type = 0;

	if (!info)
		return;

	if (info->switching == 1) {
		info->rev_boost_src = src;
		mca_log_err("mca_wireless_rev_switch_boost_src: is in switching, skip!!!,boost_src_now = %d\n",
			    src);
		return;
	}

	info->switching = true;
	mca_log_err("mca_wireless_rev_switch_boost_src: %d to %d boost_en:%d\n",
		    info->rev_boost_src, src, info->reverse_chg_en);
	mca_wireless_rev_enable_reverse_charge(false);
	info->rev_boost_src = src;
	if (src == REV_BOOST_ADAPTER) {
		mca_log_info("sleep 2000ms for hard reset completion");
		msleep(2000);
	}

	protocol_class_get_adapter_type(ADAPTER_PORT_USB, &type);
	info->bc12_reverse_chg = type == ADAPTER_TYPE_SDP || type == ADAPTER_TYPE_DCP;
	mca_log_err("xm_wireless_switch_reverse_boost_src: bc12_reverse_chg is %d",
		    info->bc12_reverse_chg);
	if (info->bc12_reverse_chg == 1) {
		info->reverse_chg_en = false;
		info->reverse_chg_state = REV_STATE_STOP;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=%d", 0);
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
	} else if (info->user_reverse_chg) {
		queue_delayed_work(system_wq, &info->enable_tx_work, 0);
	} else {
		info->reverse_chg_en = false;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=%d", 0);
		info->user_reverse_chg = true;
	}

	mca_log_info("relax dev\n");
	pm_relax(info->dev);
	info->switching = false;
}

static void mca_wireless_rev_set_reverse_src(int src)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;

	if (!info)
		return;

	if (src >= REV_BOOST_SRC_MAX) {
		mca_log_err("boost source index is out of range!!!\n");
		return;
	}

	cancel_delayed_work_sync(&info->disable_tx_work);
	mca_log_info("mca_wireless_rev_set_boost_src:%d pre:%d boost_en:%d\n",
		     src, info->rev_boost_src, info->reverse_chg_en);
	if (info->rev_boost_src == src)
		return;

	if (info->reverse_chg_en == 1)
		mca_wireless_rev_switch_reverse_boost_src(src);
	else
		info->rev_boost_src = src;
}

static bool mca_wireless_quick_revchg_pre_check(struct mca_wireless_revchg *info)
{
	int batt_temp = 0, otg_boost = 0, otg_gate = 0;
	int soc;

	if (!info->reverse_chg_en) {
		mca_log_info("reverse_chg_en is false\n");
		return false;
	}

	strategy_class_fg_ops_get_temperature(&batt_temp);
	soc = strategy_class_fg_ops_get_soc();
	platform_class_buckchg_ops_get_otg_boost_enable_status(0, &otg_boost);
	platform_class_buckchg_ops_get_otg_gate_enable_status(0, &otg_gate);
	mca_log_info("usb_present = %d, batt_temp = %d, soc = %d, otg_boost_enable = %d, otg_gate_enable = %d, no_entry_quick_rev_charge_falg = %d, magnetic_case_flag = %d\n",
		     info->usb_present, batt_temp, soc, otg_boost, otg_gate,
		     info->no_entry_quick_revchg, info->magnetic_case_flag);

	if (!info->usb_present && !otg_gate && !otg_boost &&
	    batt_temp <= info->quick_revchg_max_temp &&
	    batt_temp > info->quick_revchg_min_temp && soc >= QUICK_REVCHG_MIN_SOC &&
	    !info->no_entry_quick_revchg && info->magnetic_case_flag != 1) {
		mca_log_info("can quick revchg!\n");
		return true;
	}

	mca_log_info("can't quick revchg\n");
	return false;
}

static int mca_wireless_rev_process_usb_plug_change(struct mca_wireless_revchg *info,
						    int value)
{
	if (info->support_tx_only) {
		mca_log_info("pen revchg ignore usb plug change!\n");
		return 0;
	}

	info->usb_present = value;
	if (info->fw_updating)
		return 0;

	if (value) {
		if (info->switching == 1)
			info->rev_boost_src = REV_BOOST_ADAPTER;
		else
			queue_delayed_work(system_wq, &info->update_to_wire_work, 0);
	} else {
		if (info->switching == 1)
			info->rev_boost_src = info->rev_boost_default;
		else
			queue_delayed_work(system_wq, &info->update_to_boost_work, 0);
	}

	return 0;
}

static int mca_wireless_rev_process_online_change(struct mca_wireless_revchg *info,
						  int value)
{
	int present = 0;

	if (!value) {
		mca_strategy_func_get_status(STRATEGY_WIRELESS, WLS_STATUS_REV_TEST,
					     &info->rev_test);
		if (info->rev_test == 1)
			queue_delayed_work(system_wq, &info->test_start_work,
					   msecs_to_jiffies(2000));
		return 0;
	}

	platform_class_wireless_is_present(0, &present);
	if (present && !info->closing && info->reverse_chg_en == 1) {
		info->closing = true;
		mca_charge_mievent_set_state(0, 0);
		cancel_delayed_work_sync(&info->monitor_work);
		platform_class_wireless_enable_reverse_chg(0, false);
		mca_wireless_rev_charge_config(false);
		info->reverse_chg_en = false;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_MODE=%d", 0);
		info->reverse_chg_state = REV_STATE_STOP;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
		if (!info->in_timeout_work) {
			cancel_delayed_work_sync(&info->tx_ping_timeout_work);
			cancel_delayed_work_sync(&info->tx_transfer_timeout_work);
		}
		pm_relax(info->dev);
		info->closing = false;
		mca_log_info("power_good on: get tx!!");
	}

	return 0;
}

static int mca_wireless_reverse_chg_handler(struct mca_wireless_revchg *info, int int_index)
{
	u8 err_code = 0, dfx_code = DFX_CODE_DEFAULT;
	int ss_voltage = 0, pen_soc = 255, rev_en = 1;
	u64 pen_mac = 0;

	info->int_index = int_index;
	mca_log_info("reverse chg handler, int_index = %d\n", int_index);

	switch (info->int_index) {
	case RTX_INT_PING:
		mca_log_info("RTX_INT_PING");
		if (!info->in_timeout_work)
			cancel_delayed_work_sync(&info->tx_ping_timeout_work);
		queue_delayed_work(system_wq, &info->tx_transfer_timeout_work,
				   msecs_to_jiffies(100000));
		break;
	case RTX_INT_GET_RX:
		if (!info->support_tx_only) {
			mca_log_info("RTX_INT_GET_RX: get rx!\n");
			if (platform_class_wireless_enable_rev_fod(0, true))
				mca_log_info("RTX_INT_GET_RX: set rev fod failed in GET_RX!\n");
		}
		mca_wireless_rev_report_state(info, REV_STATE_GET_RX);
		if (!info->in_timeout_work)
			cancel_delayed_work_sync(&info->tx_transfer_timeout_work);
		platform_class_wireless_get_magnetic_case_flag(0, &info->magnetic_case_flag);
		platform_class_update_tx_magnetic_case_status(0);
		if (info->support_quick_revchg && mca_wireless_quick_revchg_pre_check(info)) {
			mca_log_info("tx enter cust operation");
			platform_class_wireless_set_tx_cust_operation(0);
		}
		break;
	case RTX_INT_CEP_TIMEOUT:
		mca_log_info("RTX_INT_CEP_TIMEOUT: tx ping timeout!\n");
		if (info->support_quick_revchg && info->rev_boost_src == REV_BOOST_CP)
			queue_delayed_work(system_wq, &info->update_to_boost_work, 0);
		mca_wireless_rev_report_state(info, REV_STATE_PING_TIMEOUT);
		queue_delayed_work(system_wq, &info->tx_ping_timeout_work,
				   msecs_to_jiffies(20000));
		mca_log_info("RTX_INT_CEP_TIMEOUT: tx ping timeout!\n");
		break;
	case RTX_INT_EPT:
		mca_log_info("RTX_INT_EPT: end power transfer!\n");
		if (info->support_quick_revchg && info->rev_boost_src == REV_BOOST_CP) {
			mca_log_info("disable cp reverse boost");
			queue_delayed_work(system_wq, &info->update_to_boost_work, 0);
		}
		cancel_delayed_work_sync(&info->pen_data_handle_work);
		queue_delayed_work(system_wq, &info->tx_ping_timeout_work,
				   msecs_to_jiffies(20000));
		break;
	case RTX_INT_PROTECTION:
		if (info->closing) {
			mca_log_info("RTX_INT_PROTECTION: invalid protection");
			break;
		}
		platform_class_wireless_get_poweroff_err_code(0, &err_code);
		if (err_code == TX_ERR_CODE_OTP) {
			queue_delayed_work(system_wq, &info->disable_tx_work,
					   msecs_to_jiffies(700));
			mca_charge_mievent_report(MIEVENT_REV_OTP, NULL, 0);
		} else if (err_code) {
			mca_wireless_rev_enable_reverse_charge(false);
			mca_wireless_rev_report_state(info, REV_STATE_STOP);
			if (err_code == TX_ERR_CODE_OCP)
				mca_charge_mievent_report(MIEVENT_REV_OCP, NULL, 0);
		}
		mca_log_info("RTX_INT_PROTECTION: protection, %d", err_code);
		break;
	case RTX_INT_GET_TX:
		if (!info->closing) {
			mca_wireless_rev_enable_reverse_charge(false);
			mca_wireless_rev_report_state(info, REV_STATE_STOP);
			mca_log_info("RTX_INT_GET_TX: get tx!!");
		}
		break;
	case RTX_INT_REVERSE_TEST_READY:
		mca_log_info("RTX_INT_REVERSE_TEST_READY: receiver reverse test ready, cancel timer");
		if (!info->in_timeout_work)
			cancel_delayed_work_sync(&info->test_stop_work);
		break;
	case RTX_INT_REVERSE_TEST_DONE:
		mca_wireless_rev_enable_reverse_charge(false);
		mca_log_info("RTX_INT_REVERSE_TEST_DONE: reverse test done");
		break;
	case RTX_INT_FOD:
		mca_wireless_rev_enable_reverse_charge(false);
		info->reverse_chg_state = REV_STATE_STOP;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
		mca_charge_mievent_report(MIEVENT_REV_FOD, NULL, 0);
		if (info->support_tx_only)
			mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_CHG_STATE=%d",
						       REV_STATE_STOP);
		mca_log_info("RTX_INT_FOD: fod!!");
		break;
	case RTX_INT_EPT_PKT:
		queue_delayed_work(system_wq, &info->tx_transfer_timeout_work,
				   msecs_to_jiffies(100000));
		mca_log_info("RTX_INT_EPT_PKT: ept receive!!");
		break;
	case RTX_INT_ERR_CODE:
		platform_class_wireless_get_tx_err_code(0, &err_code, &dfx_code);
		mca_log_err("RTX_INT_ERR_CODE, err_code:0x%02x, dfx_code:%d\n", err_code, dfx_code);
		if (dfx_code == DFX_CODE_OCP)
			mca_charge_mievent_report(MIEVENT_REV_OCP, NULL, 0);
		break;
	case RTX_INT_ENABLE_REV_CP_MODE:
		mca_log_info("RTX_INT_ENABLE_REV_CP_MODE");
		if (info->closing == 1) {
			mca_log_info("RTX_INT_ENABLE_REV_CP_MODE: wireless_reverse_closing = true\n");
		} else if (info->support_quick_revchg &&
			   mca_wireless_quick_revchg_pre_check(info)) {
			mca_log_info("enable cp reverse boost");
			info->rev_boost_src = REV_BOOST_CP;
			mca_wireless_rev_charger_cp_config(true);
			queue_delayed_work(system_wq, &info->quick_revchg_monitor_work,
					   msecs_to_jiffies(5000));
		}
		break;
	case RTX_INT_TX_DET_RX:
		mca_log_info("RTX_INT_TX_DET_RX trigger!");
		cancel_delayed_work_sync(&info->pen_place_err_check_work);
		platform_class_wireless_get_ss_voltage(0, &ss_voltage);
		if (ss_voltage < PEN_SS_VOLTAGE_MIN) {
			mca_log_info("tx get ss_reg value: %d, pen place err: ss\n", ss_voltage);
			mca_wireless_rev_enable_reverse_charge(false);
			cancel_delayed_work_sync(&info->pen_data_handle_work);
			platform_class_wireless_set_pen_place_err(0, PEN_PLACE_ERR_SS);
			mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d",
						       PEN_PLACE_ERR_SS);
			mca_wireless_rev_report_state(info, REV_STATE_STOP);
		}
		break;
	case RTX_INT_TX_CONFIG:
		mca_log_info("RTX_INT_TX_CONFIG trigger!");
		queue_delayed_work(system_wq, &info->pen_data_handle_work,
				   msecs_to_jiffies(10000));
		break;
	case RTX_INT_TX_CHS_UPDATE:
		platform_class_wireless_get_pen_soc(0, &pen_soc);
		platform_class_wireless_get_reverse_chg_en(0, &rev_en);
		mca_log_info("RTX_INT_TX_CHS_UPDATE trigger! pen_soc=%d, revchg_chg_en=%d",
			     pen_soc, rev_en);
		if (rev_en)
			mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_SOC=%d", pen_soc);
		break;
	case RTX_INT_TX_BLE_CONNECT:
		platform_class_wireless_get_pen_soc(0, &pen_soc);
		platform_class_wireless_get_pen_mac(0, &pen_mac);
		platform_class_wireless_get_reverse_chg_en(0, &rev_en);
		mca_log_info("RTX_INT_TX_BLE_CONNECT trigger! pen_soc=%d, pen_mac=%llx, revchg_chg_en=%d",
			     pen_soc, pen_mac, rev_en);
		if (rev_en) {
			mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_SOC=%d", pen_soc);
			mca_wireless_rev_report_pen_mac(pen_mac);
		}
		break;
	default:
		break;
	}

	info->int_index = 0;
	return 0;
}

static int mca_wireless_rev_process_ppe_hall_change(struct mca_wireless_revchg *info,
						    int value)
{
	mca_log_info("pen ppe hall change, place err: %d\n", value);
	if (!value) {
		mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d", 0);
		return 0;
	}

	mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d", value);
	if (info->reverse_chg_en == 1 && info->reverse_chg_state == REV_STATE_GET_RX) {
		mca_wireless_rev_enable_reverse_charge(false);
		cancel_delayed_work_sync(&info->pen_data_handle_work);
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
	}

	return 0;
}

static int mca_wireless_rev_process_hall_change(struct mca_wireless_revchg *info, int value)
{
	struct mca_event_uevent uevent[2] = { };
	char buf[UEVENT_LEN] = { 0 };
	char buf2[UEVENT_LEN] = { 0 };

	mca_log_info("pen hall change, set reverse charge: %d\n", value != 0);
	if (!info->fw_updating)
		mca_wireless_rev_enable_reverse_charge(value != 0);

	if (!value) {
		info->pen_soc_full_cnt = 0;
		cancel_delayed_work_sync(&info->pen_data_handle_work);
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
		if (info->support_tx_only)
			mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d", 0);
	}

	atomic_notifier_call_chain(&pen_charge_state_notifier, value != 0, NULL);

	uevent[0].len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_PEN_HALL3=%d",
				 !(value & PEN_HALL3_BIT));
	uevent[0].msg = buf;
	uevent[1].len = snprintf(buf2, sizeof(buf2), "POWER_SUPPLY_PEN_HALL4=%d",
				 !(value & PEN_HALL4_BIT));
	uevent[1].msg = buf2;
	mca_event_report_multiple_uevent(uevent, 2);

	return 0;
}

static int mca_wireless_rev_process_event(int event, int value, void *data)
{
	struct mca_wireless_revchg *info = data;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);

	switch (event) {
	case WLS_REV_EV_USB_ONLINE:
	case WLS_REV_EV_USB_CONNECT:
		return mca_wireless_rev_process_usb_plug_change(info, value);
	case WLS_REV_EV_WLS_ONLINE:
	case WLS_REV_EV_WLS_CONNECT:
		return mca_wireless_rev_process_online_change(info, value);
	case WLS_REV_EV_RTX_INT:
		return mca_wireless_reverse_chg_handler(info, value);
	case WLS_REV_EV_PEN_PPE_HALL:
		return mca_wireless_rev_process_ppe_hall_change(info, value);
	case WLS_REV_EV_PEN_HALL:
		return mca_wireless_rev_process_hall_change(info, value);
	case WLS_REV_EV_BATT_MISS:
		mca_log_info("batt-btb change event %d\n", value);
		mca_vote(info->usbin_rev_disable_votable, "batt_miss", true, value);
		break;
	case WLS_REV_EV_LPD:
		mca_log_info("lpd status event %d\n", value);
		mca_vote(info->usbin_rev_disable_votable, "lpd", true, value);
		break;
	case WLS_REV_EV_ANTIBURN:
		mca_log_info("anti-burn change event %d\n", value);
		mca_vote(info->usbin_rev_disable_votable, "antiburn", true, value);
		break;
	case WLS_REV_EV_CC_SHORT_VBUS:
		mca_log_info("cc short vbus event %d\n", value);
		mca_vote(info->usbin_rev_disable_votable, "antiburn", true, value);
		break;
	case WLS_REV_EV_CP_CBOOT_SHORT:
		mca_log_info("cp cboot short event %d\n", value);
		mca_vote(info->usbin_rev_disable_votable, "cp_cboot_short", true, value);
		break;
	case WLS_REV_EV_BATT_EMERG:
		mca_vote(info->usbin_rev_disable_votable, "batt_emerg", true, 1);
		break;
	case WLS_REV_EV_ADSP_CRASH:
		mca_log_info("adsp crash,stop wireless revchg");
		mca_vote(info->usbin_rev_disable_votable, "abnormal", true, 1);
		break;
	case WLS_REV_EV_ADSP_RESTORE:
		mca_log_info("adsp restore, disable vote\n");
		mca_vote(info->usbin_rev_disable_votable, "abnormal", true, 0);
		break;
	case WLS_REV_EV_OTG_PRESENT:
		if (info->otg_wls_mutex == 1) {
			info->otg_present = value != 0;
			queue_delayed_work(system_wq, &info->otg_mutex_work, 0);
		} else if (value) {
			queue_delayed_work(system_wq, &info->update_to_boost_work, 0);
		}
		break;
	default:
		break;
	}

	return 0;
}

static int mca_wireless_rev_get_status(int status, void *val, void *data)
{
	return -1;
}

static void mca_wireless_rev_monitor_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg, monitor_work);
	int isense = 0, vrect = 0, present = 0;
	int up_n = 1, up_s = 1, down_n = 1, down_s = 1, ppe_n = 1, ppe_s = 1;

	platform_class_wireless_get_trx_isense(0, &isense);
	platform_class_wireless_get_trx_vrect(0, &vrect);
	if (info->support_tx_only) {
		platform_class_wireless_get_pen_up_hall_n(0, &up_n);
		platform_class_wireless_get_pen_up_hall_s(0, &up_s);
		platform_class_wireless_get_pen_down_hall_n(0, &down_n);
		platform_class_wireless_get_pen_down_hall_s(0, &down_s);
		platform_class_wireless_get_pen_hall_ppe_n(0, &ppe_n);
		platform_class_wireless_get_pen_hall_ppe_s(0, &ppe_s);
		mca_log_info("wireless revchg: [pen_up_hall_n:%d], [pen_down_hall_n:%d], [pen_up_hall_s:%d], [pen_down_hall_s:%d], [pen_hall_ppe_n:%d], [pen_hall_ppe_s:%d]\n",
			     up_n, down_n, up_s, down_s, ppe_n, ppe_s);
	}
	mca_log_info("wireless revchg: [isense:%d], [vrect:%d]\n", isense, vrect);

	platform_class_wireless_is_present(0, &present);
	if (!present)
		queue_delayed_work(system_wq, &info->monitor_work, msecs_to_jiffies(1000));
}

static void mca_wireless_rev_charge_config_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							charge_config_work);
	int type = 0;
	int ret;

	if (!info->reverse_chg_en) {
		mca_log_info("reverse_chg_en has been close, return");
		return;
	}

	if (!info->support_tx_only) {
		protocol_class_get_adapter_type(ADAPTER_PORT_USB, &type);
		if (type == ADAPTER_TYPE_SDP || type == ADAPTER_TYPE_DCP) {
			info->bc12_reverse_chg = true;
			mca_log_err("bc12 cannot reverse charge");
			mca_wireless_rev_enable_reverse_charge(false);
			info->reverse_chg_state = REV_STATE_STOP;
			mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d",
						       REV_STATE_STOP);
			return;
		}
		info->bc12_reverse_chg = false;
	}

	mca_log_err("start reverse_chg_config!!!\n");
	ret = mca_wireless_rev_charge_config(true);
	mca_log_err("reverse_chg_config!!!ret = %d", ret);

	if (!info->user_reverse_chg) {
		mca_log_err("user close reverse chg");
		info->in_config_work = true;
		mca_wireless_rev_enable_reverse_charge(false);
		info->in_config_work = false;
		return;
	}

	if (ret) {
		mca_log_err("reverse charge fail");
		info->in_config_work = true;
		mca_wireless_rev_enable_reverse_charge(false);
		mca_log_err("reverse charge end");
		mca_wireless_rev_report_state(info, REV_STATE_STOP);
		info->in_config_work = false;
		return;
	}

	ret = platform_class_wireless_enable_reverse_chg(0, true);
	mca_log_err("reverse charge success = %d", ret);
	if (info->support_tx_only) {
		ret = platform_class_wireless_set_charge_type(0, WLS_CHARGE_TYPE_PEN);
		mca_log_info("set wls pen charge type, ret = %d", ret);
	}
}

static void mca_wireless_rev_tx_ping_timeout_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							tx_ping_timeout_work);

	info->in_timeout_work = true;
	mca_wireless_rev_enable_reverse_charge(false);
	info->reverse_chg_state = REV_STATE_STOP;
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
	if (info->support_tx_only)
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_CHG_STATE=%d",
					       REV_STATE_TRANSFER_TIMEOUT);
	mca_log_info("reverse chg ping timeout");
	info->in_timeout_work = false;
}

static void mca_wireless_rev_tx_transfer_timeout_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							tx_transfer_timeout_work);

	info->in_timeout_work = true;
	mca_wireless_rev_enable_reverse_charge(false);
	mca_wireless_rev_report_state(info, REV_STATE_TRANSFER_TIMEOUT);
	mca_log_info("reverse chg transfer timeout");
	info->in_timeout_work = false;
}

static void mca_wireless_disable_tx_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							disable_tx_work);

	mca_wireless_rev_enable_reverse_charge(false);
	mca_wireless_rev_report_state(info, REV_STATE_STOP);
	mca_log_err("reverse chg disable tx");
}

static void mca_wireless_enable_tx_work(struct work_struct *work)
{
	mca_wireless_rev_enable_reverse_charge(true);
	mca_log_err("reverse chg enbale tx");
}

static void mca_wireless_rev_update_to_wire_work(struct work_struct *work)
{
	mca_wireless_rev_set_reverse_src(REV_BOOST_ADAPTER);
	mca_log_err("rev_update_to_wire_work");
}

static void mca_wireless_rev_update_to_boost_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							update_to_boost_work);

	mca_wireless_rev_set_reverse_src(info->rev_boost_default);
	mca_log_info("rev_update_to_boost_work");
}

static void mca_wireless_rev_otg_mutex_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							otg_mutex_work);

	mca_wireless_rev_set_reverse_src(info->rev_boost_default);
	if (info->otg_present == 1)
		mca_wireless_rev_enable_reverse_charge(false);
	else
		info->reverse_chg_state = REV_STATE_START;
	mca_log_info("rev_otg_mutex_work");
}

static int mca_wireless_rev_download_firmware(void)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	const char *fail_info = NULL;
	u8 result = 0;
	int ret;

	if (!info)
		return -1;

	platform_class_wireless_check_ic_fw_version(0, &result);
	if (result == FW_VERSION_OK && !info->fw_force) {
		mca_log_err("wireless_download_firmware no need update");
		mca_wireless_rev_report_fw_state(info, FW_STATE_NO_UPDATE);
		return 0;
	}

	mca_wireless_rev_report_fw_state(info, FW_STATE_UPDATING);
	ret = platform_class_wireless_download_fw_from_image(0);
	if (ret && platform_class_wireless_get_fw_upgrade_fail_info(0, &fail_info) != -EOPNOTSUPP) {
		if (!fail_info)
			fail_info = "Unknown";
		mca_charge_mievent_report(MIEVENT_FW_UPDATE_FAIL, &fail_info, 1);
	}

	return ret;
}

static void mca_wireless_rev_onekey_download_firmware(void)
{
	struct mca_wireless_revchg *info = g_wls_rev_info;
	u8 result = 0;
	int ret;

	if (!info)
		return;

	if (mca_wireless_rev_charge_config(true) < 0)
		goto out;

	msleep(200);
	mca_log_err("enter onekey download firmware");
	if (!info->fw_check_only) {
		if (info->fw_from_bin == 1)
			ret = platform_class_wireless_download_fw_from_bin(0);
		else if (info->fw_erase == 1)
			ret = platform_class_wireless_erase_fw(0);
		else
			ret = mca_wireless_rev_download_firmware();

		if (ret < 0) {
			mca_wireless_rev_report_fw_state(info, FW_STATE_FAIL);
			mca_log_err("wireless_download_firmware fail");
			goto out;
		}

		msleep(100);
		/* power cycle the chip so it boots the new firmware */
		mca_wireless_rev_charge_config(false);
		msleep(1000);
		mca_wireless_rev_charge_config(true);
		msleep(300);
	}

	platform_class_wireless_check_ic_fw_version(0, &result);
	if (result == FW_VERSION_OK) {
		platform_class_wireless_set_confirm_data(0, FW_CONFIRM_DATA);
		mca_log_err("wireless_download_firmware success");
		mca_wireless_rev_report_fw_state(info, FW_STATE_SUCCESS);
	} else {
		mca_wireless_rev_report_fw_state(info, FW_STATE_FAIL);
		mca_log_err("wireless_check_firmware fail");
	}

out:
	mca_wireless_rev_charge_config(false);
}

static void mca_wireless_update_fw_mainthread_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							update_fw_work);

	if (info->fw_updating == 1) {
		mca_log_info("Firmware Update is on going!\n");
		return;
	}

	if (info->q_value_checking == 1) {
		mca_log_info("Q value check is on going, skip firmware update!\n");
		return;
	}

	if (info->otg_wls_mutex == 1 && info->otg_present == 1) {
		mca_log_err("otg present, skip firmware update!\n");
		return;
	}

	info->fw_updating = true;
	platform_class_wireless_set_enable_mode(0, WLS_ENABLE_MODE_FW, false);
	pm_stay_awake(info->dev);
	mca_wireless_rev_onekey_download_firmware();
	pm_relax(info->dev);
	info->fw_updating = false;
	mca_event_block_notify(0, EVENT_BLOCK_REV_CHG, &info->fw_updating);
	platform_class_wireless_set_enable_mode(0, WLS_ENABLE_MODE_FW, true);
	if (info->support_tx_only)
		mca_wireless_rev_enable_reverse_charge(true);
}

static void mca_wireless_poweron_update_work(struct work_struct *work)
{
	mca_wireless_rev_update_fw_version(0);
}

static void mca_wireless_rev_test_start_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							test_start_work);

	info->user_reverse_chg = true;
	mca_wireless_rev_enable_reverse_charge(true);
	info->rev_test = false;
	mca_log_info("[factory reverse test] start reverse charging test\n");
	queue_delayed_work(system_wq, &info->test_stop_work, msecs_to_jiffies(12000));
}

static void mca_wireless_rev_test_stop_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							test_stop_work);

	info->in_timeout_work = true;
	mca_wireless_rev_enable_reverse_charge(false);
	info->reverse_chg_state = REV_STATE_STOP;
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
	mca_log_info("[factory reverse test], ready timer trigger, stop reverse charging test\n");
	info->in_timeout_work = false;
}

static void mca_wireless_rev_quick_revchg_monitor_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							quick_revchg_monitor_work);
	static int ibat_high_cnt;
	static int timing_num;
	int ibat = 0;

	if (info->reverse_chg_en != 1)
		return;

	strategy_class_fg_ops_get_current(&ibat);
	ibat /= 1000;
	if (ibat > QUICK_REVCHG_IBAT_HIGH)
		ibat_high_cnt++;

	if (mca_wireless_quick_revchg_pre_check(info) && ibat_high_cnt <= 1 &&
	    timing_num++ < info->quick_revchg_timing * 1000 / QUICK_REVCHG_LOOP_MS) {
		mca_log_info("loop wireless rev quick charge every 1s timing_num = %d\n",
			     timing_num);
		queue_delayed_work(system_wq, &info->quick_revchg_monitor_work,
				   msecs_to_jiffies(QUICK_REVCHG_LOOP_MS));
		return;
	}

	mca_log_info("switch to normal revchg\n");
	ibat_high_cnt = 0;
	timing_num = 0;
	info->no_entry_quick_revchg = true;
	queue_delayed_work(system_wq, &info->quick_recover_work, msecs_to_jiffies(2500));
	queue_delayed_work(system_wq, &info->update_to_boost_work, 0);
}

static void mca_wireless_rev_charge_to_quick_recover_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							quick_recover_work);

	info->no_entry_quick_revchg = false;
	mca_log_info("to quick recover work\n");
}

static void mca_wireless_rev_pen_place_err_check_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							pen_place_err_check_work);
	int ss_voltage = 0;

	platform_class_wireless_get_ss_voltage(0, &ss_voltage);
	if (!ss_voltage) {
		mca_log_err("pen place err check timeout, pen place err: hall\n");
		platform_class_wireless_set_pen_place_err(0, PEN_PLACE_ERR_HALL);
		mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d", PEN_PLACE_ERR_HALL);
	}
	mca_log_info("reverse charge status: %d\n", info->reverse_chg_state);
}

static void mca_wireless_rev_pen_data_handle_work(struct work_struct *work)
{
	struct mca_wireless_revchg *info = container_of(to_delayed_work(work),
							struct mca_wireless_revchg,
							pen_data_handle_work);
	int pen_soc = 255, tx_vout = 0, tx_iout = 0, tx_temp = 0, full = 0, rev_en = 1;
	u64 pen_mac = 0;

	platform_class_wireless_get_pen_soc(0, &pen_soc);
	platform_class_wireless_get_tx_vout(0, &tx_vout);
	platform_class_wireless_get_tx_iout(0, &tx_iout);
	platform_class_wireless_get_temp(0, &tx_temp);
	platform_class_wireless_get_pen_full_flag(0, &full);
	platform_class_wireless_get_pen_mac(0, &pen_mac);
	platform_class_wireless_get_reverse_chg_en(0, &rev_en);
	if (!rev_en)
		return;

	mca_wireless_rev_report_uevent("POWER_SUPPLY_PEN_PLACE_ERR=%d", 0);
	mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_SOC=%d", pen_soc);
	mca_wireless_rev_report_pen_mac(pen_mac);

	if (full) {
		mca_log_info("pens battery is full, disable reverse chg\n");
		mca_wireless_rev_enable_reverse_charge(false);
	} else if (pen_soc == PEN_SOC_FULL && info->pen_soc_full_cnt < PEN_SOC_FULL_CNT_MAX) {
		info->pen_soc_full_cnt++;
		mca_log_info("pens soc is 100 count: %d\n", info->pen_soc_full_cnt);
	} else {
		info->pen_soc_full_cnt = 0;
	}

	if (info->pen_soc_full_cnt == PEN_SOC_FULL_CNT_MAX) {
		mca_log_info("pens soc is 100 exceed 18 ,disable reverse chg\n");
		info->pen_soc_full_cnt = 0;
		full = 1;
		mca_wireless_rev_enable_reverse_charge(false);
	}

	if (full) {
		info->reverse_chg_state = REV_STATE_STOP;
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_CHG_STATE=%d", REV_STATE_STOP);
		mca_wireless_rev_report_uevent("POWER_SUPPLY_REVERSE_PEN_CHG_STATE=%d",
					       REV_STATE_STOP);
	}

	if (info->reverse_chg_state == REV_STATE_GET_RX)
		queue_delayed_work(system_wq, &info->pen_data_handle_work,
				   msecs_to_jiffies(10000));
	mca_log_info("loop pen data handle work\n");
}

static void mca_wireless_rev_notify_not_support_upgrade_fw(struct mca_wireless_revchg *info)
{
	mca_wireless_rev_report_fw_state(info, FW_STATE_FAIL);
	usleep_range(19000, 21000);
	mca_wireless_rev_report_fw_state(info, FW_STATE_NO_UPDATE);
}

static ssize_t strategy_wireless_rev_sysfs_show(struct device *dev,
						struct device_attribute *attr, char *buf);
static ssize_t strategy_wireless_rev_sysfs_store(struct device *dev,
						 struct device_attribute *attr,
						 const char *buf, size_t count);

static struct mca_sysfs_attr_info strategy_wireless_rev_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_WIRELESS_CHIP_FW,
			  wireless_chip_fw),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_WLS_FW_STATE,
			  wls_fw_state),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_REVERSE_CHG_MODE,
			  reverse_chg_mode),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_REVERSE_CHG_STATE,
			  reverse_chg_state),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_SOC, pen_soc),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_UP_HALL_N,
			  pen_up_hall_n),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_UP_HALL_S,
			  pen_up_hall_s),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_DOWN_HALL_N,
			  pen_down_hall_n),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_DOWN_HALL_S,
			  pen_down_hall_s),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_PPE_HALL_N,
			  pen_ppe_hall_n),
	mca_sysfs_attr_ro(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_PPE_HALL_S,
			  pen_ppe_hall_s),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_SS_VOLTAGE,
			  pen_ss_voltage),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_TX_VOUT, tx_vout),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_TX_IOUT, tx_iout),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_TX_TDIE, tx_tdie),
	mca_sysfs_attr_rw(strategy_wireless_rev_sysfs, 0664, WLS_REV_ATTR_PEN_PLACE_ERR,
			  pen_place_err),
};

static_assert(ARRAY_SIZE(strategy_wireless_rev_sysfs_field_tbl) == SYSFS_ATTR_COUNT);

static struct attribute *strategy_wireless_rev_sysfs_attrs[SYSFS_ATTR_COUNT + 1];

static const struct attribute_group strategy_wireless_rev_sysfs_attr_group = {
	.attrs = strategy_wireless_rev_sysfs_attrs,
};

static ssize_t strategy_wireless_rev_sysfs_show(struct device *dev,
						struct device_attribute *attr, char *buf)
{
	struct mca_wireless_revchg *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	char fw_ver[10] = { 0 };
	int val = 0;
	int ret;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_wireless_rev_sysfs_field_tbl,
					  SYSFS_ATTR_COUNT);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case WLS_REV_ATTR_WIRELESS_CHIP_FW:
		ret = platform_class_wireless_get_saved_fw_version(0, fw_ver);
		if (ret >= 0)
			ret = snprintf(buf, PAGE_SIZE, "%s\n", fw_ver);
		return ret;
	case WLS_REV_ATTR_WLS_FW_STATE:
		val = info->fw_state;
		break;
	case WLS_REV_ATTR_REVERSE_CHG_MODE:
		val = info->reverse_chg_en;
		break;
	case WLS_REV_ATTR_REVERSE_CHG_STATE:
		val = info->reverse_chg_state;
		break;
	case WLS_REV_ATTR_PEN_SOC:
		platform_class_wireless_get_pen_soc(0, &val);
		break;
	case WLS_REV_ATTR_PEN_UP_HALL_N:
		platform_class_wireless_get_pen_up_hall_n(0, &val);
		break;
	case WLS_REV_ATTR_PEN_UP_HALL_S:
		platform_class_wireless_get_pen_up_hall_s(0, &val);
		break;
	case WLS_REV_ATTR_PEN_DOWN_HALL_N:
		platform_class_wireless_get_pen_down_hall_n(0, &val);
		break;
	case WLS_REV_ATTR_PEN_DOWN_HALL_S:
		platform_class_wireless_get_pen_down_hall_s(0, &val);
		break;
	case WLS_REV_ATTR_PEN_PPE_HALL_N:
		platform_class_wireless_get_pen_hall_ppe_n(0, &val);
		break;
	case WLS_REV_ATTR_PEN_PPE_HALL_S:
		platform_class_wireless_get_pen_hall_ppe_s(0, &val);
		break;
	case WLS_REV_ATTR_PEN_SS_VOLTAGE:
		platform_class_wireless_get_ss_voltage(0, &val);
		break;
	case WLS_REV_ATTR_TX_VOUT:
		platform_class_wireless_get_tx_vout(0, &val);
		break;
	case WLS_REV_ATTR_TX_IOUT:
		platform_class_wireless_get_tx_iout(0, &val);
		break;
	case WLS_REV_ATTR_TX_TDIE:
		platform_class_wireless_get_temp(0, &val);
		break;
	case WLS_REV_ATTR_PEN_PLACE_ERR:
		platform_class_wireless_get_pen_place_err(0, &val);
		break;
	default:
		return 0;
	}

	return snprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t strategy_wireless_rev_sysfs_store(struct device *dev,
						 struct device_attribute *attr,
						 const char *buf, size_t count)
{
	struct mca_wireless_revchg *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;
	int ret;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_wireless_rev_sysfs_field_tbl,
					  SYSFS_ATTR_COUNT);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case WLS_REV_ATTR_WIRELESS_CHIP_FW:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		if (val == FW_CMD_OTG_CHECK && info->otg_wls_mutex == 1 && info->otg_present == 1) {
			mca_log_info("not support update fw when otg present\n");
			mca_wireless_rev_notify_not_support_upgrade_fw(info);
		}
		ret = mca_wireless_rev_update_fw_version(val);
		if (ret < 0)
			return ret;
		break;
	case WLS_REV_ATTR_REVERSE_CHG_MODE:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_info("store reverse_chg_mode = %d\n", val);
		if (val && info->reverse_chg_state == REV_STATE_GET_RX) {
			mca_log_info("store reverse_chg_mode no operation\n");
		} else {
			ret = mca_wireless_rev_enable_reverse_charge(val != 0);
			if (ret < 0)
				return ret;
			if (!val)
				info->reverse_chg_state = REV_STATE_STOP;
		}
		if (!info->support_tx_only && mca_wireless_rev_set_user_reverse_chg(val != 0))
			return -1;
		break;
	default:
		break;
	}

	return count;
}

static int mca_wireless_rev_shutdown_cb(struct notifier_block *nb, unsigned long event,
					void *data)
{
	struct mca_wireless_revchg *info = container_of(nb, struct mca_wireless_revchg,
							shutdown_nb);
	int cnt = 0;

	if (event != SYS_RESTART && event != SYS_POWER_OFF)
		return NOTIFY_DONE;

	mca_log_err("start shutdown\n");
	/* keep the firmware download from being cut by the power off */
	while (info->fw_updating == 1 && cnt++ < SHUTDOWN_WAIT_MAX) {
		msleep(1000);
		mca_log_err("fw is updating: %d\n", info->fw_updating);
	}

	return NOTIFY_DONE;
}

static int mca_wireless_usbin_rev_disable_voter_cb(struct mca_votable *votable, void *data,
						   int result, const char *client)
{
	struct mca_wireless_revchg *info = data;

	if (!info)
		return -1;

	info->force_stop = result;
	mca_log_info("force_stop: %d\n", result);
	if (info->rev_boost_src == REV_BOOST_ADAPTER && info->force_stop)
		mca_wireless_rev_enable_reverse_charge(false);

	return 0;
}

static int mca_wireless_rev_parse_dt(struct mca_wireless_revchg *info)
{
	struct device_node *np = info->dev->of_node;

	if (!np) {
		mca_log_err("device tree node missing\n");
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "rev_boost_src", (u32 *)&info->rev_boost_default, REV_BOOST_PMIC);
	mca_parse_dts_u32(np, "rev_boost_voltage", (u32 *)&info->rev_boost_voltage, 9000);
	mca_parse_dts_u32(np, "support_reverse_quick_charge", (u32 *)&info->support_quick_revchg,
			  0);
	mca_parse_dts_u32(np, "support_reverse_quick_timeing", (u32 *)&info->quick_revchg_timing,
			  240);
	mca_parse_dts_u32(np, "quick_revchg_min_batt_temp", (u32 *)&info->quick_revchg_min_temp,
			  0);
	mca_parse_dts_u32(np, "quick_revchg_max_batt_temp", (u32 *)&info->quick_revchg_max_temp,
			  400);
	mca_parse_dts_u32(np, "support-tx-only", (u32 *)&info->support_tx_only, 0);
	info->otg_wls_mutex = of_property_read_bool(np, "otg-wls-mutex");

	return 0;
}

static int mca_wireless_revchg_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct mca_wireless_revchg *info;
	int ret;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	device_init_wakeup(info->dev, true);

	ret = mca_wireless_rev_parse_dt(info);
	if (ret)
		return ret;

	info->rev_boost_src = info->rev_boost_default;
	INIT_DELAYED_WORK(&info->monitor_work, mca_wireless_rev_monitor_work);
	INIT_DELAYED_WORK(&info->charge_config_work, mca_wireless_rev_charge_config_work);
	INIT_DELAYED_WORK(&info->tx_ping_timeout_work, mca_wireless_rev_tx_ping_timeout_work);
	INIT_DELAYED_WORK(&info->tx_transfer_timeout_work,
			  mca_wireless_rev_tx_transfer_timeout_work);
	INIT_DELAYED_WORK(&info->disable_tx_work, mca_wireless_disable_tx_work);
	INIT_DELAYED_WORK(&info->enable_tx_work, mca_wireless_enable_tx_work);
	INIT_DELAYED_WORK(&info->update_to_wire_work, mca_wireless_rev_update_to_wire_work);
	INIT_DELAYED_WORK(&info->update_to_boost_work, mca_wireless_rev_update_to_boost_work);
	INIT_DELAYED_WORK(&info->update_fw_work, mca_wireless_update_fw_mainthread_work);
	INIT_DELAYED_WORK(&info->poweron_update_work, mca_wireless_poweron_update_work);
	INIT_DELAYED_WORK(&info->test_start_work, mca_wireless_rev_test_start_work);
	INIT_DELAYED_WORK(&info->test_stop_work, mca_wireless_rev_test_stop_work);
	INIT_DELAYED_WORK(&info->quick_revchg_monitor_work,
			  mca_wireless_rev_quick_revchg_monitor_work);
	INIT_DELAYED_WORK(&info->quick_recover_work,
			  mca_wireless_rev_charge_to_quick_recover_work);
	INIT_DELAYED_WORK(&info->pen_place_err_check_work,
			  mca_wireless_rev_pen_place_err_check_work);
	INIT_DELAYED_WORK(&info->pen_data_handle_work, mca_wireless_rev_pen_data_handle_work);
	INIT_DELAYED_WORK(&info->otg_mutex_work, mca_wireless_rev_otg_mutex_work);

	info->usbin_rev_disable_votable =
		mca_create_votable("usbin_rev_disable", 2, mca_wireless_usbin_rev_disable_voter_cb,
				   0, info);
	if (IS_ERR(info->usbin_rev_disable_votable))
		return -1;

	if (mca_bmd_is_batt_missing())
		mca_vote(info->usbin_rev_disable_votable, "batt_miss", true, 1);

	info->shutdown_nb.notifier_call = mca_wireless_rev_shutdown_cb;
	info->shutdown_nb.priority = 255;
	register_reboot_notifier(&info->shutdown_nb);
	mca_strategy_ops_register(STRATEGY_WLS_REV, mca_wireless_rev_process_event,
				  mca_wireless_rev_get_status, NULL, info);

	info->user_reverse_chg = true;
	info->in_config_work = false;
	info->pen_soc_full_cnt = 0;
	g_wls_rev_info = info;
	queue_delayed_work(system_wq, &info->poweron_update_work, msecs_to_jiffies(10000));

	mca_sysfs_init_attrs(strategy_wireless_rev_sysfs_attrs,
			     strategy_wireless_rev_sysfs_field_tbl, SYSFS_ATTR_COUNT);
	mca_sysfs_create_link_group("charger", "wls_rev_charge", info->dev,
				    &strategy_wireless_rev_sysfs_attr_group);
	mca_log_err("probe %s\n", "OK");

	return 0;
}

static void mca_wireless_revchg_remove(struct platform_device *pdev)
{
	struct mca_wireless_revchg *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->pen_place_err_check_work);
	cancel_delayed_work_sync(&info->pen_data_handle_work);
	mca_sysfs_remove_link_group("charger", "wls_rev_charge", &pdev->dev,
				    &strategy_wireless_rev_sysfs_attr_group);
}

static void mca_wireless_revchg_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,wireless_revchg" },
	{ }
};

static struct platform_driver mca_wireless_revchg_driver = {
	.driver = {
		.name = "mca_wireless_revchg",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = mca_wireless_revchg_probe,
	.remove = mca_wireless_revchg_remove,
	.shutdown = mca_wireless_revchg_shutdown,
};
module_platform_driver(mca_wireless_revchg_driver);

MODULE_DESCRIPTION("MCA Wireless Reverse Charge");
MODULE_AUTHOR("wuliyang@xiaomi.com");
MODULE_LICENSE("GPL v2");
