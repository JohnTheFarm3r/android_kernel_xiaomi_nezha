// SPDX-License-Identifier: GPL-2.0-only
/*
 * Buck charging strategy. Selects the input and charge current for the detected adapter type,
 * requests the adapter voltage, handles the fast charge switch, software CV, wireless and
 * wired reverse charging and votes the result to the buck charger.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_strategy_buckchg"

#define STRATEGY_BUCKCHG		0
#define STRATEGY_QUICKCHG		1
#define STRATEGY_QUICK_WIRELESS		3
#define STRATEGY_JEITA			7

#define MCA_EVENT_TYPE_CONNECT		0
#define MCA_EVENT_TYPE_CHG_STATUS	5
#define MCA_EVENT_TYPE_THERMAL		6
#define MCA_EVENT_TYPE_PANEL		7

#define MCA_EVENT_USB_ONLINE		1
#define MCA_EVENT_USB_SUSPEND		71
#define MCA_EVENT_USB_PSY_CHANGED	51
#define MCA_EVENT_THERMAL_BOARD_TEMP	63
#define MCA_EVENT_PANEL_STATE		65

#define QUICKCHG_EVENT_TRY_QUICK	69
#define QUICKCHG_EVENT_SOC_LIMIT	79
#define QUICKCHG_EVENT_CSD_PULSE	56
#define QUICKCHG_STATUS_STATE		2
#define QUICKCHG_STATE_RUNNING		1
#define QUICKCHG_STATE_PREPARE		2
#define JEITA_STATUS_FFC_ITERM		14
#define SMARTCHG_STATUS_VACC_IDX	20

#define MIEVENT_BATT_COLD_ABNORMAL	27
#define MIEVENT_BATT_HOT_ABNORMAL	28
#define MIEVENT_CP_I2C_ERROR		60

#define BUCK_MAIN			0
#define BUCK_AUX			1
#define PD_PORT				0
#define CP_MASTER			0

#define VOLT_5V				5000
#define VOLT_9V				9000
#define VOLT_12V			12000
#define PDO_MAX				7
#define PPS_100W_MAX_ICL		2500
/* with charging held by the SOC limit the adapter alone powers the phone */
#define PPS_100W_HOLD_ICL		3000
#define PD_9V_HOLD_ICL			2000
#define PPS_100W_DEF_ICL		1500
#define DCP_BOOST_ICL			1900
#define PTF_ICL				1000
#define PTF_ICHG			1100
#define AICL_THD_DISCHG			4100
#define AICL_THD_LOW			4400
#define AICL_THD_HIGH			4500
#define SW_AICL_MIN_ICL			300
#define SW_AICL_STEP			200
#define SW_AICL_FLOOR			500
#define IBUS_LOW_UA			150000
#define VBUS_REQ_TIMEOUT_TRIES		7
#define FFC_DEFAULT_SOC			95
#define SOC_LIMIT_FULL			90
#define SOC_LIMIT_FULL_VACC		96

#define MONITOR_FAST_MS			2000
#define MONITOR_PREPARE_MS		5000
#define MONITOR_NORMAL_MS		10000
#define SW_CV_START_MS			500
#define SW_CV_FAST_MS			2000
#define SW_CV_NORMAL_MS			5000
#define SW_CV_VACC_MS			500
#define SW_CV_MIN_VTERM			4300
#define CSD_PULSE_DELAY			18750
#define PD_AUTH_DELAY			2500
#define WLS_REVCHG_DELAY		2500
#define PDO_RERUN_DELAY			250
#define SRC_STATUS_FAST_DELAY		250
#define SRC_STATUS_SLOW_DELAY		1250
#define EU_QUICK_RETRY_NS		7001000000LL
#define PD_AUTH_BOOT_SEC		61
#define ZERO_SPEED_BOOT_SEC		60
#define ZERO_SPEED_MIN_ICL		1500
#define UEVENT_LEN			500

enum buck_chg_type {
	CHG_TYPE_UNKNOWN,
	CHG_TYPE_SDP,
	CHG_TYPE_CDP,
	CHG_TYPE_DCP,
	CHG_TYPE_FLOAT,
	CHG_TYPE_HVDCP2,
	CHG_TYPE_HVDCP3_18W,
	CHG_TYPE_HVDCP3_27W,
	CHG_TYPE_HVDCP3P5,
	CHG_TYPE_ACA,
	CHG_TYPE_PD,
	CHG_TYPE_PD_PPS,
	CHG_TYPE_PD_PPS_EX,
	CHG_TYPE_OCP = 15,
};

enum buck_chg_status {
	CHG_STATUS_DISCHARGING,
	CHG_STATUS_CHARGING,
	CHG_STATUS_FULL,
	CHG_STATUS_NOT_CHARGING,
};

enum buck_event {
	EV_USB_DISCONNECT = 0,
	EV_USB_CONNECT = 1,
	EV_WLS_DISCONNECT = 2,
	EV_WLS_CONNECT = 3,
	EV_WLS_OTHER = 4,
	EV_CHARGER_TYPE = 5,
	EV_PD_VERIFY_START = 6,
	EV_PD_VERIFY_DONE = 7,
	EV_WLS_REVCHG = 18,
	EV_CP_CBOOT_SHORT = 33,
	EV_ANTIBURN = 37,
	EV_BATT_MISS = 38,
	EV_BATT_AUTH_PASS = 39,
	EV_BATT_EMERG = 40,
	EV_LPD = 42,
	EV_PMIC_INIT_DONE = 43,
	EV_CC_SHORT_VBUS = 44,
	EV_VBAT_OVP = 45,
	EV_QUICK_REVCHG = 47,
	EV_STOP_CHARGING = 52,
	EV_RESTART_CHARGING = 53,
	EV_CSD_PULSE = 56,
	EV_PPS_PTF = 57,
	EV_EU_MODEL = 58,
	EV_PLATE_SHOCK = 59,
	EV_START_QUICK_REVCHG = 60,
	EV_REVCHG_BCL = 61,
	EV_ALLOW_CHARGE = 62,
	EV_DEBUG_MEMORY_TEST = 78,
	EV_DEBUG_SOC_LIMIT = 79,
};

enum buck_status {
	BUCK_STATUS_ONLINE = 0,
	BUCK_STATUS_INIT_DONE = 1,
	BUCK_STATUS_QC_TYPE = 4,
	BUCK_STATUS_CHG_ENABLE = 10,
	BUCK_STATUS_VBUS = 12,
	BUCK_STATUS_IBUS = 13,
	BUCK_STATUS_CHG_TYPE = 18,
	BUCK_STATUS_PPS_100W = 19,
};

enum revchg_status {
	REVCHG_NONE,
	REVCHG_BOOST,
	REVCHG_STOP,
	REVCHG_CP_1_2,
	REVCHG_CP_LOW_SOC,
	REVCHG_CP_VBAT_MID,
	REVCHG_CP_VBAT_LOW,
	REVCHG_CP_1_4,
	REVCHG_STOP_1_4,
	REVCHG_STATUS_MAX,
};

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
};

struct mca_votable;

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct adapter_pdo {
	int type;
	int max_curr;
	int max_volt;
	int min_volt;
	int rsvd;
};

struct adapter_power_cap {
	int nums;
	struct adapter_pdo pdo[PDO_MAX];
};

struct soc_para {
	int cycle;
	int soc;
};

struct mca_charge_if_ops {
	const char *type_name;
	void *data;
	int (*set_input_suspend)(const char *user, char *value, void *data);
	int (*get_input_suspend)(char *buf, void *data);
	int (*set_chg_en)(const char *user, unsigned int value, void *data);
	int (*get_chg_en)(char *buf, void *data);
	int (*set_input_cur)(const char *user, char *value, void *data);
	int (*get_input_cur)(char *buf, void *data);
	int (*set_chg_cur)(const char *user, char *value, void *data);
	int (*get_chg_cur)(char *buf, void *data);
	int (*set_power_limit)(const char *user, unsigned int value, void *data);
	int (*get_power_limit)(char *buf, void *data);
	int (*set_ship_mode)(const char *user, unsigned int value, void *data);
	int (*get_ship_mode)(char *buf, void *data);
};

struct mca_smartchg_if_ops {
	int type;
	void *data;
	void *rsvd[2];
	int (*set_fcc)(void *data, int fcc);
	int (*soc_limit_sts)(void *data, int sts);
	int (*pwr_boost_sts)(void *data, int sts);
	void *rsvd2[4];
};

struct strategy_buckchg {
	struct device *dev;
	u32 support_multi_buck;
	/* input current limit per adapter type, mA */
	u32 in_dcp;
	u32 in_pd;
	u32 in_hvdcp;
	u32 in_hvdcp3;
	u32 in_hvdcp3p5;
	u32 in_cdp;
	u32 in_sdp;
	u32 in_float;
	/* charge current limit per adapter type, mA */
	u32 chg_dcp;
	u32 chg_pd;
	u32 chg_hvdcp;
	u32 chg_hvdcp3;
	u32 chg_hvdcp3p5;
	u32 chg_cdp;
	u32 chg_sdp;
	u32 chg_float;
	u32 chg_batt_auth_failed;
	u32 ffc_temp_low;
	u32 ffc_temp_high;
	struct soc_para ffc_soc_para[4];
	int ffc_soc_para_cnt;
	u32 pmic_fv_compensation;
	u32 pmic_wls_fv_compensation;
	u32 pmic_iterm_compensation;
	int support_iterm_dynamics;
	int iterm_dynamics[4][2];
	int iterm_dynamics_cnt;
	u32 default_icl;
	int support_reverse_quick_charge;
	int support_revchg_27w;
	u32 revchg_soc_thr;
	int support_revchg_screenon;
	int support_base_flip;
	bool support_pmic_vacc;
	int need_cp_to_pmic;
	bool support_pps_status_immediate_req;
	u32 rev_req_vadp[2];
	u32 rev_vadp_valid_h[2];
	u32 rev_vadp_valid_l[2];
	u32 pmic_vacc_compensation[3];
	struct mca_votable *chg_enable_votable;
	struct mca_votable *input_suspend_votable;
	struct mca_votable *input_voltage_votable;
	struct mca_votable *input_limit_votable;
	struct mca_votable *charge_limit_votable;
	struct mca_votable *iterm_votable;
	struct mca_votable *vterm_votable;
	struct mca_votable *in_5v_votable;
	struct mca_votable *ichg_5v_votable;
	struct mca_votable *in_9v_votable;
	struct mca_votable *ichg_9v_votable;
	int in_5v;
	int ichg_5v;
	int in_9v;
	int ichg_9v;
	int input_voltage;
	int sw_cv_ov_cnt;
	int abnormal_cnt;
	int pwr_boost_sts;
	int online;
	int qc_type;
	int chg_type;
	int chg_status;
	int cur_icl;
	int cur_ichg;
	int target_volt;
	int vbus;
	int ibus;
	int vbat;
	int ibat;
	int pdo_9v_idx;
	bool wls_revchg_ok;
	bool pd_suspend_support;
	bool eoc_5v;
	bool pdo_9v;
	s64 eu_start_time;
	int cur_volt;
	int non_compliant_cnt;
	bool charge_done;
	struct adapter_power_cap pwr_cap;
	struct delayed_work monitor_work;
	struct delayed_work sw_cv_work;
	struct delayed_work wls_revchg_work;
	struct delayed_work csd_pulse_work;
	struct delayed_work source_status_work;
	struct delayed_work pdsecret_work;
	struct delayed_work pd_auth_rerun_work;
	struct notifier_block thermal_nb;
	struct notifier_block panel_nb;
	int init_done;
	int thermal_board_temp;
	int rev_status;
	int aicl_thd;
	int wls_revchg;
	int verify_process_end;
	int batt_auth_done;
	int last_pdo_nums;
	bool wls_revchg_icl;
	bool csd_pulse;
	int ptf;
	bool is_eu_model;
	bool reverse_auth;
	int otg_boost_src;
	bool sw_cv_running;
	bool non_compliant_qc;
	bool non_compliant_qc_handled;
	bool quick_revchg_started;
	bool revchg_bcl;
	bool screen_on;
	int low_ibat_cnt;
	int last_gear;
	bool wls_online;
	bool wls_other_online;
	int soc;
	int soc_limit_low;
	int soc_limit_high;
	bool soc_limit_hold;
	bool support_sw_aicl;
	bool pd_authing_default_icl;
	u32 support_pps_100w;
	int ffc_switch_state;
	u32 drop_fv_cycle;
	bool pdo_changed;
	u32 revchg_quick_temp;
	u32 revchg_quick_volt_th[2];
	int max_rev_status;
	bool is_iphone17;
	int cp_vendor;
	u32 ffc_terminated_by_cp;
};

extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern int mca_parse_dts_string_array(struct device_node *np, const char *name, u32 *val,
				      int max_rows, int cols) __weak;
extern struct mca_votable *mca_create_votable(const char *name, int type,
					      int (*cb)(struct mca_votable *votable, void *data,
							int result, const char *client),
					      int default_result, void *data) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int mca_vote_override(struct mca_votable *votable, const char *client, bool enable,
			     int val) __weak;
extern int mca_rerun_election(struct mca_votable *votable) __weak;
extern int mca_get_effective_result(struct mca_votable *votable) __weak;
extern const char *mca_get_effective_client(struct mca_votable *votable) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern bool mca_is_client_vote_enabled(struct mca_votable *votable, const char *client) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     int (*set_config)(int config, int value, void *data),
				     void *data) __weak;
extern int mca_strategy_func_get_status(int type, int status, void *val) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern bool mca_strategy_is_support_pps_100w(void) __weak;
extern int mca_charge_if_ops_register(struct mca_charge_if_ops *ops) __weak;
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type, struct notifier_block *nb) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern int mca_charge_mievent_report(unsigned int id, void *params, int num) __weak;
extern int mca_log_get_charge_boot_mode(void) __weak;
extern bool mca_queue_delayed_work(struct delayed_work *dwork, unsigned long delay) __weak;
extern bool mca_bmd_is_batt_missing(void) __weak;
extern int mca_qcom_smem_is_zero_speed(void) __weak;
extern int mca_wireless_rev_set_wired_chg_ok(int ok) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_cyclecount(int *count) __weak;
extern int strategy_class_fg_ops_get_charging_done(bool *done) __weak;
extern int strategy_class_fg_ops_is_vacc_ok(void) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int strategy_class_fg_set_fastcharge(int en) __weak;
extern int strategy_class_fg_get_first_termination(int *val) __weak;
extern int strategy_class_fg_get_vacc(int *val) __weak;
extern int platform_fg_ops_get_error_state(int role, bool *err) __weak;
extern int platform_class_loadsw_set_lowpower_mode(int role, bool en) __weak;
extern int platform_class_buckchg_ops_adc_enable(int role, bool en) __weak;
extern int platform_class_buckchg_ops_get_bus_curr(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_bus_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_chg_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_icl_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_input_curr_lmt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_otg_boost_src(int role, int *src) __weak;
extern int platform_class_buckchg_ops_get_ship_mode(int role, char *mode) __weak;
extern int platform_class_buckchg_ops_get_term_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_usb_aicl_cont_thd(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_usb_input_swap(int role, bool *val) __weak;
extern int platform_class_buckchg_ops_get_usbin_collapse_rt_sts(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_wls_input_swap(int role, bool *val) __weak;
extern int platform_class_buckchg_ops_set_boost_enable(int role, int val) __weak;
extern int platform_class_buckchg_ops_set_chg(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_en_batt_diffsense(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_eu_model(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_ichg(int role, int ma) __weak;
extern int platform_class_buckchg_ops_set_input_curr_lmt(int role, int ma) __weak;
extern int platform_class_buckchg_ops_set_input_volt_lmt(int role, int mv) __weak;
extern int platform_class_buckchg_ops_set_opt_fws(int role, int mv) __weak;
extern int platform_class_buckchg_ops_set_qc_volt(int role, int mv) __weak;
extern int platform_class_buckchg_ops_set_rerun_aicl(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_restart_aicl(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_ship_mode(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_term_curr(int role, int ma) __weak;
extern int platform_class_buckchg_ops_set_term_volt(int role, int mv) __weak;
extern int platform_class_buckchg_ops_set_usb_aicl_cont_thd(int role, int mv) __weak;
extern int platform_class_cp_dump_register(int role) __weak;
extern int platform_class_cp_enable_acdrv_manual(int role, bool en) __weak;
extern int platform_class_cp_enable_adc(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate_with_check(int role, bool en, bool check) __weak;
extern int platform_class_cp_enable_wpcgate(int role, bool en) __weak;
extern int platform_class_cp_get_bus_current(int role, int *val) __weak;
extern int platform_class_cp_get_chip_vendor(int role, int *vendor) __weak;
extern int platform_class_cp_get_present(int role, bool *present) __weak;
extern int platform_class_cp_set_adjustadble_timeout(int role, int val) __weak;
extern int platform_class_cp_set_charging_enable(int role, bool en) __weak;
extern int platform_class_cp_set_manual_revchg_mode(int role, bool en) __weak;
extern int platform_class_cp_set_mode(int role, int mode) __weak;
extern int platform_class_cp_set_qb(int role, bool en) __weak;
extern int platform_class_cp_set_rcp(int role, bool en) __weak;
extern int platform_class_cp_set_vout2out_uvp(int role, bool en) __weak;
extern int protocol_class_get_adapter_power_cap(int port, struct adapter_power_cap *cap) __weak;
extern int protocol_class_pd_get_otg_plugin_status(int port, u8 *val) __weak;
extern int protocol_class_pd_get_suspend_support_status(int port, bool *val) __weak;
extern int protocol_class_pd_set_fixed_volt(int port, int mv) __weak;
extern int protocol_class_pd_set_gear_shift(int port, int gear) __weak;
extern int protocol_class_set_adapter_volt_and_curr(int port, int mv, int ma) __weak;

static struct strategy_buckchg *g_buckchg_info;

/* pmic charge status to battery charge status */
static const int pmic_chg_status_map[] = {
	CHG_STATUS_CHARGING, CHG_STATUS_CHARGING, CHG_STATUS_CHARGING, CHG_STATUS_CHARGING,
	CHG_STATUS_CHARGING, CHG_STATUS_FULL, CHG_STATUS_DISCHARGING, CHG_STATUS_DISCHARGING,
	CHG_STATUS_CHARGING,
};

static const int status_gear_map[REVCHG_STATUS_MAX] = { 0, 1, 2, 3, 4, 2, 5, 6, 7 };

bool strategy_buckchg_is_support_pps_100w(void)
{
	struct strategy_buckchg *info = g_buckchg_info;
	struct mca_hwid *hwid;

	if (!info)
		return false;

	if (info->is_eu_model || info->support_pps_100w == 3)
		return true;

	hwid = mca_get_hwid_info();
	if (!hwid)
		return false;

	/* 1: only on the CN variant, 2: only on the global variant */
	if (info->support_pps_100w == 2)
		return hwid->country_version != 0;
	if (info->support_pps_100w == 1)
		return hwid->country_version == 0;

	return false;
}
EXPORT_SYMBOL(strategy_buckchg_is_support_pps_100w);

static void strategy_buckchg_report_revchg(int val)
{
	struct mca_event_uevent uevent;
	char msg[UEVENT_LEN] = "";

	uevent.len = snprintf(msg, sizeof(msg), "POWER_SUPPLY_REVERSE_QUICK_CHARGE=%d", val);
	uevent.msg = msg;
	mca_event_report_uevent(&uevent);
}

static void strategy_buckchg_set_chg_all(struct strategy_buckchg *info, bool en)
{
	platform_class_buckchg_ops_set_chg(BUCK_MAIN, en);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_set_chg(BUCK_AUX, en);
}

static int strategy_buckchg_enable(struct mca_votable *votable, void *data, int result,
				   const char *client)
{
	struct strategy_buckchg *info = data;
	int ret;

	if (!info)
		return -1;

	mca_log_err("enable: %d\n", result);
	ret = platform_class_buckchg_ops_set_chg(BUCK_MAIN, !!result);
	if (info->support_multi_buck)
		ret |= platform_class_buckchg_ops_set_chg(BUCK_AUX, !!result);

	return ret;
}

static int strategy_buckchg_input_suspend(struct mca_votable *votable, void *data, int result,
					  const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	mca_log_err("%d\n", result);
	mca_vote(info->input_limit_votable, "input_suspend", !!result, 0);

	return 0;
}

static int strategy_buckchg_input_limit(struct mca_votable *votable, void *data, int result,
					const char *client)
{
	struct strategy_buckchg *info = data;
	struct timespec64 ts;
	int icl;

	if (!info)
		return -1;

	/* a zero speed boot keeps enough input current to boot without a battery */
	ts = ns_to_timespec64(ktime_get_boottime_ns());
	if (result && ts.tv_sec < ZERO_SPEED_BOOT_SEC && mca_qcom_smem_is_zero_speed()) {
		icl = max(result, ZERO_SPEED_MIN_ICL);
		mca_log_err("is_zero_speed, result = %d, effective_result = %d\n", icl, result);
		result = icl;
	}

	mca_log_err("set input current %d\n", result);
	if (info->support_multi_buck)
		return 0;

	return platform_class_buckchg_ops_set_input_curr_lmt(BUCK_MAIN, result);
}

static int strategy_buckchg_charge_limit(struct mca_votable *votable, void *data, int result,
					 const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	/* the current is lowered by hand while waiting for the fast charge switch */
	if (info->ffc_switch_state == 1)
		return 0;

	mca_log_err("set chg current %d\n", result);
	if (info->support_multi_buck)
		return 0;

	return platform_class_buckchg_ops_set_ichg(BUCK_MAIN, result);
}

static int strategy_buckchg_set_iterm(struct mca_votable *votable, void *data, int result,
				      const char *client)
{
	struct strategy_buckchg *info = data;
	int comp, val, i;

	if (!info)
		return -1;

	if (info->support_base_flip)
		comp = strategy_class_fg_get_fastcharge() ? 40 : 0;
	else
		comp = info->pmic_iterm_compensation;

	if (info->support_iterm_dynamics && info->iterm_dynamics_cnt >= 1 &&
	    info->iterm_dynamics[0][0] <= result) {
		val = info->iterm_dynamics[0][1];
		for (i = 1; i < info->iterm_dynamics_cnt; i++) {
			if (info->iterm_dynamics[i][0] > result)
				break;
			val = info->iterm_dynamics[i][1];
		}
		if (val >= 0)
			comp = val;
	}

	if (info->support_multi_buck)
		return 0;

	return platform_class_buckchg_ops_set_term_curr(BUCK_MAIN, comp + result);
}

static int strategy_buckchg_set_vterm(struct mca_votable *votable, void *data, int result,
				      const char *client)
{
	struct strategy_buckchg *info = data;
	int vacc = 0, idx = 0, temp = 0;
	int vterm;

	if (!info)
		return -1;

	if (info->support_base_flip) {
		if (!strategy_class_fg_get_fastcharge())
			info->pmic_fv_compensation = 10;
		else if (info->wls_online)
			info->pmic_fv_compensation = info->pmic_wls_fv_compensation;
		else
			info->pmic_fv_compensation = 40;
	}
	vterm = info->pmic_fv_compensation + result;

	if (info->support_pmic_vacc && strategy_class_fg_ops_is_vacc_ok() >= 1) {
		if (info->online)
			mca_strategy_func_get_status(STRATEGY_QUICKCHG, SMARTCHG_STATUS_VACC_IDX, &idx);
		else if (info->wls_online)
			mca_strategy_func_get_status(STRATEGY_QUICK_WIRELESS, SMARTCHG_STATUS_VACC_IDX,
						     &idx);
		strategy_class_fg_get_vacc(&vacc);
		strategy_class_fg_ops_get_temperature(&temp);
		if (idx < 0 || idx > 2)
			return -EINVAL;
		vterm = info->pmic_fv_compensation + result + vacc -
			info->pmic_vacc_compensation[idx];
		/* below 16 degrees the cell takes 5 mV less */
		if (temp <= 159)
			vterm -= 5;
	}

	if (info->support_multi_buck)
		return 0;

	return platform_class_buckchg_ops_set_term_volt(BUCK_MAIN, vterm);
}

static int strategy_buckchg_input_voltage(struct mca_votable *votable, void *data, int result,
					  const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->input_voltage = result;
	info->target_volt = result ? VOLT_9V : VOLT_5V;

	return 0;
}

static int strategy_buckchg_set_5v_input(struct mca_votable *votable, void *data, int result,
					 const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->in_5v = result;
	if (info->target_volt == VOLT_5V)
		mca_vote(info->input_limit_votable, "volt_limit", !!result, result);

	return 0;
}

static int strategy_buckchg_set_5v_ichg(struct mca_votable *votable, void *data, int result,
					const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->ichg_5v = result;
	if (info->target_volt == VOLT_5V)
		mca_vote(info->charge_limit_votable, "volt_thermal_limit", !!result, result);

	return 0;
}

static int strategy_buckchg_set_9v_input(struct mca_votable *votable, void *data, int result,
					 const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->in_9v = result;
	if (info->target_volt == VOLT_9V)
		mca_vote(info->input_limit_votable, "volt_limit", !!result, result);

	return 0;
}

static int strategy_buckchg_set_9v_ichg(struct mca_votable *votable, void *data, int result,
					const char *client)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->ichg_9v = result;
	if (info->target_volt == VOLT_9V)
		mca_vote(info->charge_limit_votable, "volt_thermal_limit", !!result, result);

	return 0;
}

static void strategy_buckchg_set_charge_volt(struct strategy_buckchg *info, int mv)
{
	if (!mv) {
		mca_log_info("target_volt = 0v is invalid\n");
		return;
	}

	switch (info->chg_type) {
	case CHG_TYPE_HVDCP2:
	case CHG_TYPE_HVDCP3_18W:
	case CHG_TYPE_HVDCP3_27W:
	case CHG_TYPE_HVDCP3P5:
		platform_class_buckchg_ops_set_qc_volt(BUCK_MAIN, mv);
		break;
	case CHG_TYPE_PD:
		if (!info->pwr_cap.nums) {
			mca_log_info("pwr_cap nums is null\n");
			return;
		}
		protocol_class_pd_set_fixed_volt(PD_PORT, mv);
		break;
	case CHG_TYPE_PD_PPS:
	case CHG_TYPE_PD_PPS_EX:
		if (!info->pwr_cap.nums) {
			mca_log_info("pwr_cap nums is null\n");
			return;
		}
		if (mv != VOLT_5V && mv != VOLT_12V && mv != VOLT_9V) {
			mca_log_info("set no fix pdo\n");
			protocol_class_set_adapter_volt_and_curr(1, mv, 3000);
			return;
		}
		protocol_class_pd_set_fixed_volt(PD_PORT, mv);
		break;
	default:
		break;
	}
}

static void strategy_buckchg_exit_wireless_revchg(struct strategy_buckchg *info)
{
	strategy_buckchg_set_charge_volt(info, info->target_volt);
	mca_vote(info->input_limit_votable, "wireless_revchg", false, 0);
	info->wls_revchg_ok = false;
	info->wls_revchg_icl = false;
}

static void strategy_buckchg_check_reverse_quick_charge(struct strategy_buckchg *info,
							int *status)
{
	int temp = 0;
	u8 otg_present = 0;
	int allow = 0;

	strategy_class_fg_ops_get_temperature(&temp);
	info->soc = strategy_class_fg_ops_get_soc();
	temp /= 10;
	protocol_class_pd_get_otg_plugin_status(PD_PORT, &otg_present);
	platform_class_cp_get_chip_vendor(CP_MASTER, &info->cp_vendor);
	mca_log_info("otg_present = %d, batt_temp = %d, thermal_board_temp = %d, cp_vendor = %d\n",
		     otg_present, temp, info->thermal_board_temp, info->cp_vendor);

	if (otg_present == 1 && !info->wls_online && !info->wls_other_online &&
	    temp >= (int)info->revchg_quick_temp && info->thermal_board_temp <= 400) {
		if (info->reverse_auth)
			allow = info->soc >= 30;
		else
			allow = info->soc >= (int)info->revchg_soc_thr;
	}

	*status = allow;
}

static void strategy_buckchg_sw_cv_stop(struct strategy_buckchg *info)
{
	mca_log_err("chg_status: %d, stop sw_cv_work\n", info->chg_status);
	cancel_delayed_work(&info->sw_cv_work);
	mca_vote(info->charge_limit_votable, "sw_cv", false, 0);
}

static void strategy_buckchg_stop_charging(struct strategy_buckchg *info)
{
	mca_log_info("stop charging\n");
	cancel_delayed_work_sync(&info->monitor_work);
	cancel_delayed_work_sync(&info->wls_revchg_work);
	cancel_delayed_work_sync(&info->pdsecret_work);
	cancel_delayed_work_sync(&info->pd_auth_rerun_work);
	strategy_buckchg_sw_cv_stop(info);

	info->cur_icl = 0;
	info->cur_ichg = 0;
	info->target_volt = VOLT_5V;
	info->cur_volt = VOLT_5V;
	info->non_compliant_cnt = 0;
	info->sw_cv_running = false;
	info->sw_cv_ov_cnt = 0;
	info->online = 0;
	info->qc_type = 0;
	info->chg_type = 0;
	info->chg_status = 0;
	info->vbus = 0;
	info->ibus = 0;
	info->vbat = 0;
	info->ibat = 0;
	info->pdo_9v_idx = 0;
	info->wls_revchg_ok = false;
	info->pd_suspend_support = false;
	info->eoc_5v = false;
	info->pdo_9v = false;
	info->eu_start_time = 0;
	info->charge_done = false;
	memset(&info->pwr_cap, 0, sizeof(info->pwr_cap));
	info->non_compliant_qc = false;
	info->non_compliant_qc_handled = false;

	mca_vote(info->input_voltage_votable, "non_compliant_qc", false, 0);
	mca_vote(info->input_limit_votable, "non_compliant_qc", false, 0);
	mca_vote(info->chg_enable_votable, "online", true, 0);
	mca_vote(info->in_5v_votable, "wire_chg_type", true, info->default_icl);
	mca_vote(info->in_9v_votable, "wire_chg_type", true, info->default_icl);
	mca_vote(info->input_limit_votable, "pd_auth", false, 0);
	mca_vote(info->input_voltage_votable, "pd_auth", false, 0);
	mca_vote(info->in_9v_votable, "pmic_inductor", false, 0);
	mca_vote(info->in_5v_votable, "pmic_inductor", false, 0);
	mca_vote(info->ichg_5v_votable, "wire_chg_type", true, 100);
	mca_vote(info->ichg_9v_votable, "wire_chg_type", true, 4000);
	mca_vote(info->input_voltage_votable, "real_type", true, 0);
	mca_vote(info->input_voltage_votable, "eoc_5v", false, 0);
	mca_vote(info->chg_enable_votable, "vbat_ovp", false, 1);
	mca_vote(info->input_voltage_votable, "lpd", false, 0);
	cancel_delayed_work_sync(&info->csd_pulse_work);
	mca_vote(info->charge_limit_votable, "csd_pulse", false, 0);
	mca_vote(info->chg_enable_votable, "csd_pulse", false, 0);
	mca_vote(info->input_voltage_votable, "recover_force_5v", false, 0);
	mca_vote(info->input_limit_votable, "sw_aicl", false, 0);
	mca_vote(info->vterm_votable, "cp_to_pmic", false, 4400);
	mca_vote(info->input_voltage_votable, "ptf", false, 0);
	info->csd_pulse = false;

	platform_class_buckchg_ops_set_input_volt_lmt(BUCK_MAIN, 4600);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_set_input_volt_lmt(BUCK_AUX, 4600);
	platform_class_buckchg_ops_adc_enable(BUCK_MAIN, false);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_adc_enable(BUCK_AUX, false);
	platform_class_buckchg_ops_set_opt_fws(BUCK_MAIN, VOLT_5V);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_set_opt_fws(BUCK_AUX, VOLT_5V);
	platform_class_buckchg_ops_set_usb_aicl_cont_thd(BUCK_MAIN, AICL_THD_DISCHG);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_set_usb_aicl_cont_thd(BUCK_AUX, AICL_THD_DISCHG);

	info->aicl_thd = 0;
	info->last_pdo_nums = 0;
	info->pdo_changed = false;
}

static void strategy_buck_update_req_volt(struct strategy_buckchg *info);

static void strategy_buckchg_start_charging(struct strategy_buckchg *info)
{
	mca_log_info("start charging\n");
	strategy_buck_update_req_volt(info);
	cancel_delayed_work_sync(&info->monitor_work);
	platform_class_buckchg_ops_adc_enable(BUCK_MAIN, true);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_adc_enable(BUCK_AUX, true);
	queue_delayed_work(system_wq, &info->monitor_work, 0);
}

static void strategy_buckchg_cp_revert_handler(unsigned int val, struct strategy_buckchg *info)
{
	static int last_pos = REVCHG_BOOST;
	static int last_source_boost_status;
	static int rev_cp_enable_flag;
	struct mca_event_uevent uevent;
	char msg[UEVENT_LEN] = "";
	u8 otg_present = 0;
	int pos = val & 0xff;
	int auth_done = (val >> 16) & 0xff;
	int otg_boost_disable = (val >> 24) & 0xf;
	int mode, status = 0;

	info->reverse_auth = (val & 0xff00) != 0;
	if (!otg_boost_disable)
		protocol_class_pd_get_otg_plugin_status(PD_PORT, &otg_present);

	mca_log_err("otg_present: %d, otg_boost_disable: %d, reverse_auth_sts: %d, pos: %d, last_pos: %d, auth_done: %d, source_boost_status: %d, is_iphone17: %d\n",
		    otg_present, otg_boost_disable, info->reverse_auth, pos, last_pos, auth_done,
		    info->rev_status, info->is_iphone17);

	if (auth_done && otg_present) {
		info->is_iphone17 = (val & 0xf0000000) != 0;
		strategy_buckchg_check_reverse_quick_charge(info, &status);
		uevent.len = snprintf(msg, sizeof(msg), "POWER_SUPPLY_REVERSE_QUICK_CHARGE=%d",
				      status);
		uevent.msg = msg;
		mca_event_report_uevent(&uevent);
		mca_log_err("status: %d\n", status);
		return;
	}

	if (otg_present && last_pos == pos && info->rev_status == last_source_boost_status) {
		mca_log_err("same handler, ignore...");
		goto dump;
	}

	last_source_boost_status = info->rev_status;
	if (!otg_present)
		cancel_delayed_work_sync(&info->source_status_work);

	platform_class_buckchg_ops_get_otg_boost_src(BUCK_MAIN, &info->otg_boost_src);
	platform_class_cp_get_chip_vendor(CP_MASTER, &info->cp_vendor);

	if (otg_present != 1) {
		mca_log_err("end revert 1_2 cp");
		if (info->otg_boost_src) {
			if (last_pos == 2 || info->rev_status > 0 || rev_cp_enable_flag) {
				platform_class_cp_set_charging_enable(CP_MASTER, false);
				platform_class_cp_enable_ovpgate_with_check(CP_MASTER, false, true);
				platform_class_cp_enable_wpcgate(CP_MASTER, false);
				platform_class_cp_set_vout2out_uvp(CP_MASTER, false);
				platform_class_cp_set_qb(CP_MASTER, false);
				platform_class_cp_set_rcp(CP_MASTER, false);
				platform_class_cp_set_mode(CP_MASTER, 1);
				rev_cp_enable_flag = 0;
			}
		} else {
			platform_class_cp_set_adjustadble_timeout(CP_MASTER, 40);
			if (!info->cp_vendor) {
				mca_log_err("exit sc8531 1_2 cp manual mode");
				platform_class_cp_set_manual_revchg_mode(CP_MASTER, false);
			}
		}

		last_pos = REVCHG_BOOST;
		info->quick_revchg_started = false;
		info->revchg_bcl = false;
		info->rev_status = 0;
		info->low_ibat_cnt = 0;
		info->last_gear = 0;
		info->max_rev_status = 0;
		last_source_boost_status = 0;
		info->is_iphone17 = false;
		strategy_buckchg_report_revchg(0);
		goto dump;
	}

	if (pos == 2) {
		rev_cp_enable_flag = 1;
		if (info->support_revchg_27w && info->is_iphone17) {
			mca_log_err("start revert 1_4 cp");
			mode = 4;
		} else {
			mca_log_err("start revert 1_2 cp");
			mode = 5;
		}

		if (info->cp_vendor) {
			platform_class_cp_set_rcp(CP_MASTER, true);
			platform_class_cp_enable_acdrv_manual(CP_MASTER, true);
			platform_class_cp_set_adjustadble_timeout(CP_MASTER, 0);
			platform_class_cp_set_mode(CP_MASTER, mode);
			platform_class_cp_set_vout2out_uvp(CP_MASTER, true);
			platform_class_cp_enable_wpcgate(CP_MASTER, false);
			platform_class_cp_enable_ovpgate_with_check(CP_MASTER, false, true);
			platform_class_cp_set_qb(CP_MASTER, true);
		} else {
			mca_log_err("entry sc8531 1_2 cp manual mode");
			platform_class_cp_enable_acdrv_manual(CP_MASTER, true);
			platform_class_cp_set_mode(CP_MASTER, mode);
			platform_class_cp_enable_ovpgate_with_check(CP_MASTER, false, true);
			platform_class_cp_set_manual_revchg_mode(CP_MASTER, true);
		}
		platform_class_cp_set_charging_enable(CP_MASTER, true);

		/* the external boost goes off only once the charge pump has taken over */
		if (info->otg_boost_src) {
			msleep(400);
			platform_class_buckchg_ops_set_boost_enable(BUCK_MAIN, info->otg_boost_src << 8);
		}
	} else if (pos == 1 && info->otg_boost_src && !info->rev_status) {
		mca_log_err("start external boost");
		platform_class_buckchg_ops_set_boost_enable(BUCK_MAIN, (info->otg_boost_src << 8) | 1);
		if (last_pos == 2) {
			msleep(400);
			platform_class_cp_set_charging_enable(CP_MASTER, false);
			platform_class_cp_enable_ovpgate_with_check(CP_MASTER, false, false);
			platform_class_cp_set_vout2out_uvp(CP_MASTER, false);
			platform_class_cp_enable_wpcgate(CP_MASTER, false);
			platform_class_cp_set_qb(CP_MASTER, false);
			platform_class_cp_set_rcp(CP_MASTER, false);
			platform_class_cp_set_mode(CP_MASTER, 1);
			rev_cp_enable_flag = 0;
		}
	}
	last_pos = pos;

dump:
	platform_class_cp_dump_register(CP_MASTER);
}

static void strategy_buckchg_check_charger_change(struct strategy_buckchg *info)
{
	static bool sdp_vote_completed;
	int mode = mca_log_get_charge_boot_mode();

	if (info->chg_type == CHG_TYPE_UNKNOWN) {
		mca_vote(info->input_limit_votable, "usbicl", false, 0);
		mca_vote(info->input_limit_votable, "sdpicl", false, 0);
		sdp_vote_completed = false;
		mca_log_info("charger have been removed reset vote");
		return;
	}

	if (mode || !info->is_eu_model) {
		mca_log_info(" charge_boot_mode[%d] cancel sdp enumerated process", mode);
		return;
	}

	/* an SDP draws 100 mA until the host has enumerated it */
	if (info->chg_type == CHG_TYPE_SDP) {
		if (sdp_vote_completed)
			return;
		mca_vote(info->input_limit_votable, "sdpicl", true, 100);
		sdp_vote_completed = true;
		mca_log_info("sdp charger unenumerated");
		if (info->chg_type == CHG_TYPE_SDP)
			return;
	}

	if (sdp_vote_completed) {
		mca_vote(info->input_limit_votable, "sdpicl", false, 0);
		mca_vote(info->input_limit_votable, "usbicl", false, 0);
		sdp_vote_completed = false;
		mca_log_info("sdp charger error detected reset vote%d\n", info->chg_type);
	}
}

static void stategy_buckchg_is_pdo_9v(struct strategy_buckchg *info)
{
	int nums, i;

	if (info->chg_type < CHG_TYPE_PD || info->chg_type > CHG_TYPE_PD_PPS_EX)
		return;

	/* a source that first offered only 5 V and now offers more needs pd auth again */
	if (info->last_pdo_nums == 1 && info->pwr_cap.nums >= 2)
		queue_delayed_work(system_wq, &info->pd_auth_rerun_work, PDO_RERUN_DELAY);

	nums = info->pwr_cap.nums;
	info->last_pdo_nums = nums;
	if (!nums) {
		mca_log_info(" pwr_cap.nums is null\n");
		return;
	}

	for (i = 0; i < nums && i < PDO_MAX; i++) {
		if (info->pwr_cap.pdo[i].min_volt == VOLT_9V &&
		    info->pwr_cap.pdo[i].max_volt == VOLT_9V) {
			info->pdo_9v_idx = i;
			info->pdo_9v = true;
			mca_log_info("pdo[%d] can support 9v: %d\n", i, 1);
			return;
		}
	}

	info->pdo_9v = false;
	info->pdo_9v_idx = 0;
}

static void strategy_buck_update_req_volt(struct strategy_buckchg *info)
{
	bool hv;

	switch (info->chg_type) {
	case CHG_TYPE_HVDCP2:
	case CHG_TYPE_HVDCP3_18W:
	case CHG_TYPE_HVDCP3_27W:
	case CHG_TYPE_HVDCP3P5:
		hv = true;
		break;
	case CHG_TYPE_PD_PPS:
		hv = !mca_strategy_is_support_pps_100w() && info->pdo_9v;
		break;
	case CHG_TYPE_PD:
	case CHG_TYPE_PD_PPS_EX:
		hv = info->pdo_9v;
		break;
	default:
		hv = false;
		break;
	}
	mca_vote(info->input_voltage_votable, "real_type", true, hv);

	mca_log_info("real_type = %d, input_voltage_voter effective_result: %d\n", info->chg_type,
		     mca_get_effective_result(info->input_voltage_votable));
}

static int stategy_buckchg_set_usb_icl(struct strategy_buckchg *info, int icl_ua)
{
	static int usb_suspend;
	int mode = mca_log_get_charge_boot_mode();
	int icl_ma = icl_ua / 1000;

	if (mode || !info->is_eu_model) {
		mca_log_info("charge_boot_mode[%d] is_eu_model[%d] exit usb_icl", mode,
			     info->is_eu_model);
		return 0;
	}

	mca_log_info("usb type[%d]icl_ma[%d]", info->chg_type, icl_ma);

	/* the host requests 2 mA for suspend and 100, 500 or 900 mA otherwise */
	if (info->chg_type == CHG_TYPE_PD || info->chg_type == CHG_TYPE_PD_PPS) {
		if (!info->pd_suspend_support) {
			mca_log_info("USB suspend is not supported");
		} else if (icl_ua >= 2000 && icl_ua < 3000) {
			mca_vote(info->input_limit_votable, "usbicl", true, 0);
			mca_log_info("USB suspend for pd");
		} else if ((icl_ua >= 100000 && icl_ua < 101000) ||
			   (icl_ua >= 900000 && icl_ua < 901000) ||
			   (icl_ua >= 500000 && icl_ua < 501000)) {
			mca_vote(info->input_limit_votable, "usbicl", false, 0);
			mca_log_info("USB Unsuspend for pd");
		} else {
			mca_log_info("invalid ICL value for pd %d", icl_ma);
		}
		return 0;
	}

	if (info->chg_type != CHG_TYPE_SDP) {
		mca_log_info("ICL setting is not allowed for usb type[%d]", info->chg_type);
		return 0;
	}

	if (icl_ua >= 2000 && icl_ua < 3000) {
		mca_log_info("USB Input Suspended");
		mca_vote(info->input_limit_votable, "usbicl", true, 0);
		usb_suspend = 1;
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_SUSPEND, &usb_suspend);
		return 0;
	}

	if (icl_ua > -2000 && icl_ua <= -1000) {
		mca_log_info("USB Input UnSuspended");
		mca_vote(info->input_limit_votable, "usbicl", false, 0);
	} else if ((icl_ua >= 900000 && icl_ua < 901000) ||
		   (icl_ua >= 500000 && icl_ua < 501000)) {
		mca_vote(info->input_limit_votable, "sdpicl", true, icl_ma);
		mca_vote(info->input_limit_votable, "usbicl", true, icl_ma);
		mca_log_info("ICL for SDP set by HLOS is %d mA", icl_ma);
	} else {
		mca_log_info("Invalid ICL for SDP set by HLOS is %d mA", icl_ma);
	}

	if (usb_suspend == 1) {
		usb_suspend = 0;
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_SUSPEND, &usb_suspend);
	}

	return 0;
}

static int strategy_buckchg_set_config(int config, int value, void *data)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	if (config)
		return 0;

	return stategy_buckchg_set_usb_icl(info, value);
}

static void strategy_buckchg_process_soc_limit_change(int limit, struct strategy_buckchg *info)
{
	info->soc_limit_hold = !!limit;
	if (limit) {
		mca_vote(info->chg_enable_votable, "soc_limit", true, 0);
		mca_log_info("SOC limit triggered, stopping charge\n");
		mca_vote(info->charge_limit_votable, "csd_pulse", false, 0);
		if (info->online)
			mod_delayed_work(system_wq, &info->monitor_work, 0);
		return;
	}

	mca_vote(info->chg_enable_votable, "soc_limit", false, 1);
	mca_log_info("SOC limit released, starting charge\n");
	if (info->online)
		mod_delayed_work(system_wq, &info->monitor_work, 0);
}

static void strategy_buckchg_process_type_change(struct strategy_buckchg *info, int value)
{
	struct timespec64 ts;

	if (info->chg_type == value) {
		if (!value)
			strategy_buckchg_check_charger_change(info);
		return;
	}

	info->chg_type = value;
	strategy_buckchg_check_charger_change(info);
	if (!value)
		return;

	if (info->chg_type >= CHG_TYPE_PD && info->chg_type <= CHG_TYPE_PD_PPS_EX) {
		protocol_class_get_adapter_power_cap(PD_PORT, &info->pwr_cap);
		protocol_class_pd_get_suspend_support_status(PD_PORT, &info->pd_suspend_support);
	}

	if (info->is_eu_model && info->chg_type == CHG_TYPE_PD_PPS) {
		info->eu_start_time = ktime_get_boottime_ns();
		mca_log_info("is_eu_model for PPS eu_start_time = %lld\n", info->eu_start_time);
	}

	stategy_buckchg_is_pdo_9v(info);
	strategy_buck_update_req_volt(info);
	mod_delayed_work(system_wq, &info->monitor_work, 0);

	ts = ns_to_timespec64(ktime_get_boottime_ns());
	mca_log_info("verify_process_end: %d\n", info->verify_process_end);

	if (info->chg_type != CHG_TYPE_PD) {
		mca_vote(info->input_limit_votable, "pd_auth", false, 0);
		mca_vote(info->input_voltage_votable, "pd_auth", false, 0);
		return;
	}

	/* hold a PD adapter at a low current at 5 V until authentication is done */
	if (!info->verify_process_end && ts.tv_sec >= PD_AUTH_BOOT_SEC) {
		mca_vote(info->input_limit_votable, "pd_auth", true,
			 info->pd_authing_default_icl ? info->default_icl : 1000);
		mca_vote(info->input_voltage_votable, "pd_auth", true, 0);
		queue_delayed_work(system_wq, &info->pdsecret_work, PD_AUTH_DELAY);
	}
}

static void strategy_buckchg_process_csd_pulse(struct strategy_buckchg *info, int value)
{
	int ffc = strategy_class_fg_get_fastcharge();

	mca_log_info("value: %d, ffc_sts: %d\n", value, ffc);
	if (value >= 1 && ffc == 1)
		strategy_class_fg_set_fastcharge(0);

	if (value == 1 || value == 2) {
		mca_vote(info->charge_limit_votable, "csd_pulse", true, 1500);
		info->csd_pulse = true;
		queue_delayed_work(system_wq, &info->csd_pulse_work, CSD_PULSE_DELAY);
	} else if (value == 3) {
		mca_vote(info->charge_limit_votable, "csd_pulse", true, 1500);
	} else if (!value) {
		cancel_delayed_work_sync(&info->csd_pulse_work);
		mca_vote(info->charge_limit_votable, "csd_pulse", false, 0);
		mca_vote(info->chg_enable_votable, "csd_pulse", false, 0);
		info->csd_pulse = false;
	}
}

static void strategy_buckchg_process_wls_online(struct strategy_buckchg *info)
{
	u8 otg_present = 0;

	protocol_class_pd_get_otg_plugin_status(PD_PORT, &otg_present);
	if (info->support_reverse_quick_charge && otg_present == 1 && info->quick_revchg_started) {
		cancel_delayed_work_sync(&info->source_status_work);
		queue_delayed_work(system_wq, &info->source_status_work, 0);
	}
}

static void strategy_wls_revchg_monitor_workfunc(struct work_struct *work);

static int strategy_buckchg_process_event(int event, int value, void *data)
{
	struct strategy_buckchg *info = data;
	bool err_main = false, err_aux = false;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);

	switch (event) {
	case EV_USB_DISCONNECT:
	case EV_USB_CONNECT:
		if (info->support_pmic_vacc)
			platform_class_buckchg_ops_set_en_batt_diffsense(BUCK_MAIN, !!value);
		if (info->online == value)
			break;
		info->online = value;
		if (!value) {
			platform_class_loadsw_set_lowpower_mode(0, true);
			info->ptf = 0;
			strategy_buckchg_stop_charging(info);
			info->verify_process_end = 0;
			info->eoc_5v = false;
			info->abnormal_cnt = 0;
			break;
		}
		if (info->support_base_flip) {
			platform_fg_ops_get_error_state(0, &err_main);
			platform_fg_ops_get_error_state(1, &err_aux);
			if (!err_main || err_aux)
				platform_class_loadsw_set_lowpower_mode(0, false);
		}
		platform_class_loadsw_set_lowpower_mode(0, false);
		strategy_buckchg_start_charging(info);
		break;
	case EV_WLS_DISCONNECT:
	case EV_WLS_CONNECT:
		info->wls_online = !!value;
		strategy_buckchg_process_wls_online(info);
		break;
	case EV_WLS_OTHER:
		info->wls_other_online = !!value;
		strategy_buckchg_process_wls_online(info);
		break;
	case EV_CHARGER_TYPE:
		strategy_buckchg_process_type_change(info, value);
		break;
	case EV_PD_VERIFY_START:
		if (info->chg_type < CHG_TYPE_PD || info->chg_type > CHG_TYPE_PD_PPS_EX)
			break;
		protocol_class_get_adapter_power_cap(PD_PORT, &info->pwr_cap);
		protocol_class_pd_get_suspend_support_status(PD_PORT, &info->pd_suspend_support);
		info->pdo_changed = true;
		stategy_buckchg_is_pdo_9v(info);
		strategy_buck_update_req_volt(info);
		mod_delayed_work(system_wq, &info->monitor_work, 0);
		break;
	case EV_PD_VERIFY_DONE:
		mca_log_info("receive pd verify process end event, value %d\n", value);
		info->verify_process_end = value;
		if (value) {
			mca_vote(info->input_limit_votable, "pd_auth", false, 0);
			mca_vote(info->input_voltage_votable, "pd_auth", false, 0);
		}
		break;
	case EV_WLS_REVCHG:
		mca_log_info("wireless revchg event %d\n", value);
		info->wls_revchg = value;
		if (value) {
			strategy_wls_revchg_monitor_workfunc(&info->wls_revchg_work.work);
		} else {
			cancel_delayed_work_sync(&info->wls_revchg_work);
			strategy_buckchg_exit_wireless_revchg(info);
		}
		break;
	case EV_CP_CBOOT_SHORT:
		if (!value) {
			mca_vote(info->input_voltage_votable, "cp_cboot_short", false, 1);
			break;
		}
		mca_vote(info->input_voltage_votable, "cp_cboot_short", true, 0);
		platform_class_buckchg_ops_get_online(BUCK_MAIN, &info->online);
		if (info->online)
			strategy_buckchg_start_charging(info);
		break;
	case EV_ANTIBURN:
		mca_log_info("value: %d\n", value);
		strategy_buckchg_set_charge_volt(info, VOLT_5V);
		if (value) {
			mca_vote(info->input_limit_votable, "antiburn", true, 0);
			strategy_buckchg_stop_charging(info);
		} else {
			mca_vote(info->input_limit_votable, "antiburn", false, 0);
			if (info->online)
				strategy_buckchg_start_charging(info);
		}
		break;
	case EV_BATT_MISS:
		if (value) {
			mca_vote(info->input_voltage_votable, "batt_miss", true, 0);
			mca_vote(info->input_limit_votable, "batt_miss", true, 500);
			mca_vote(info->vterm_votable, "batt_miss", true, 4200);
		} else {
			mca_vote(info->input_voltage_votable, "batt_miss", false, 0);
			mca_vote(info->input_limit_votable, "batt_miss", false, 0);
			mca_vote(info->vterm_votable, "batt_miss", false, 0);
		}
		break;
	case EV_BATT_AUTH_PASS:
		mca_log_err("receive batt_auth event, value %d", value);
		info->batt_auth_done = 1;
		mca_vote(info->input_voltage_votable, "batt_auth", false, 0);
		mca_vote(info->charge_limit_votable, "batt_auth", false, info->chg_batt_auth_failed);
		if (info->online)
			mod_delayed_work(system_wq, &info->monitor_work, 0);
		break;
	case EV_BATT_EMERG:
		mca_vote(info->input_voltage_votable, "batt_emerg", true, 0);
		mca_vote(info->input_limit_votable, "batt_emerg", true, 500);
		break;
	case EV_LPD:
		mca_vote(info->input_voltage_votable, "lpd", !!value, 0);
		break;
	case EV_PMIC_INIT_DONE:
		mca_log_info("deal with pmic_init_done\n");
		mca_rerun_election(info->chg_enable_votable);
		mca_rerun_election(info->input_limit_votable);
		mca_rerun_election(info->charge_limit_votable);
		mca_rerun_election(info->iterm_votable);
		mca_rerun_election(info->vterm_votable);
		break;
	case EV_CC_SHORT_VBUS:
		if (value)
			mca_vote(info->input_voltage_votable, "cc_short_vbus", true, 0);
		else
			mca_vote(info->input_voltage_votable, "cc_short_vbus", false, 1);
		break;
	case EV_VBAT_OVP:
		if (value)
			mca_vote(info->chg_enable_votable, "vbat_ovp", true, 0);
		else
			mca_vote(info->chg_enable_votable, "vbat_ovp", false, 1);
		break;
	case EV_QUICK_REVCHG:
		if (info->support_reverse_quick_charge)
			strategy_buckchg_cp_revert_handler(value, info);
		break;
	case EV_STOP_CHARGING:
		strategy_buckchg_stop_charging(info);
		break;
	case EV_RESTART_CHARGING:
		platform_class_buckchg_ops_get_online(BUCK_MAIN, &info->online);
		if (!info->online)
			break;
		mca_rerun_election(info->vterm_votable);
		mca_rerun_election(info->iterm_votable);
		mca_rerun_election(info->charge_limit_votable);
		mca_rerun_election(info->input_limit_votable);
		strategy_buckchg_start_charging(info);
		break;
	case EV_CSD_PULSE:
		strategy_buckchg_process_csd_pulse(info, value);
		break;
	case EV_PPS_PTF:
		info->ptf = value;
		mca_log_info("set PPS_PTF %d\n", value);
		if ((info->ptf & ~1) == 2)
			mca_vote(info->input_voltage_votable, "ptf", true, 1);
		else
			mca_vote(info->input_voltage_votable, "ptf", false, 0);
		if (info->support_pps_status_immediate_req)
			mod_delayed_work(system_wq, &info->monitor_work, 0);
		break;
	case EV_EU_MODEL:
		info->is_eu_model = !!value;
		mca_log_err("set buck is_eu_model %d\n", value);
		platform_class_buckchg_ops_set_eu_model(BUCK_MAIN, !!value);
		break;
	case EV_PLATE_SHOCK:
		if (value)
			mca_vote(info->input_limit_votable, "plate_shock", true, 600);
		else
			mca_vote(info->input_limit_votable, "plate_shock", false, 0);
		break;
	case EV_START_QUICK_REVCHG:
		info->quick_revchg_started = true;
		if (info->support_reverse_quick_charge)
			queue_delayed_work(system_wq, &info->source_status_work, 0);
		break;
	case EV_REVCHG_BCL:
		info->revchg_bcl = !!value;
		break;
	case EV_ALLOW_CHARGE:
		mca_log_info("handle_allow_charge: %d\n", value);
		if (value) {
			mca_vote(info->input_limit_votable, "handle", false, 0);
			mca_vote(info->chg_enable_votable, "handle", false, 0);
		} else {
			mca_vote(info->input_limit_votable, "handle", true, 0);
			mca_vote(info->chg_enable_votable, "handle", true, 0);
		}
		break;
	case EV_DEBUG_MEMORY_TEST:
		mca_log_info("memory_test enable soc_limit: %d\n", value);
		if (value) {
			info->soc_limit_low = 1;
			info->soc_limit_high = 3;
		} else {
			info->soc_limit_low = 0;
			info->soc_limit_high = 0;
		}
		break;
	case EV_DEBUG_SOC_LIMIT:
		info->soc_limit_low = value >> 8;
		info->soc_limit_high = value & 0xff;
		mca_log_info("debug_ctrl set soc_limit: %d %d\n", value >> 8, value & 0xff);
		break;
	default:
		break;
	}

	return 0;
}

static int strategy_buckchg_get_status(int status, void *val, void *data)
{
	struct strategy_buckchg *info = data;
	int *value = val;

	if (!value || !info)
		return -1;

	switch (status) {
	case BUCK_STATUS_ONLINE:
		platform_class_buckchg_ops_get_online(BUCK_MAIN, value);
		break;
	case BUCK_STATUS_INIT_DONE:
		*value = info->init_done;
		break;
	case BUCK_STATUS_QC_TYPE:
		*value = info->qc_type;
		break;
	case BUCK_STATUS_CHG_ENABLE:
		*value = mca_get_effective_result(info->chg_enable_votable);
		break;
	case BUCK_STATUS_VBUS:
		*value = info->vbus;
		break;
	case BUCK_STATUS_IBUS:
		*value = info->ibus;
		break;
	case BUCK_STATUS_CHG_TYPE:
		*value = info->chg_type;
		break;
	case BUCK_STATUS_PPS_100W:
		*value = strategy_buckchg_is_support_pps_100w();
		break;
	default:
		return -1;
	}

	return 0;
}

static int strategy_buckchg_thermal_notifier_cb(struct notifier_block *nb, unsigned long event,
						void *data)
{
	struct strategy_buckchg *info = container_of(nb, struct strategy_buckchg, thermal_nb);

	if (event == MCA_EVENT_THERMAL_BOARD_TEMP)
		info->thermal_board_temp = *(int *)data / 100;

	return 0;
}

static int strategy_buckchg_panel_notifier_cb(struct notifier_block *nb, unsigned long event,
					      void *data)
{
	struct strategy_buckchg *info = container_of(nb, struct strategy_buckchg, panel_nb);

	if (event == MCA_EVENT_PANEL_STATE)
		info->screen_on = *(int *)data != 0;

	return 0;
}

static void strategy_buckchg_try_quick_charge(struct strategy_buckchg *info)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int chg_en = mca_get_effective_result(info->chg_enable_votable);
	int soc_max = info->support_pmic_vacc ? SOC_LIMIT_FULL_VACC : SOC_LIMIT_FULL;
	s64 now;

	if (info->soc > soc_max || !chg_en)
		return;

	switch (info->chg_type) {
	case CHG_TYPE_HVDCP3P5:
		if (!info->support_pmic_vacc && hwid && !hwid->country_version)
			mca_strategy_func_process(STRATEGY_QUICKCHG, QUICKCHG_EVENT_TRY_QUICK, 0);
		break;
	case CHG_TYPE_PD_PPS:
		if (!info->is_eu_model) {
			if (info->verify_process_end)
				mca_strategy_func_process(STRATEGY_QUICKCHG,
							  QUICKCHG_EVENT_TRY_QUICK, 0);
			break;
		}
		now = ktime_get_boottime_ns();
		mca_log_info("eu_start_time %lld, time_now %lld, delta = %lld\n",
			     info->eu_start_time, now, (now - info->eu_start_time) / 1000000);
		if (now - info->eu_start_time >= EU_QUICK_RETRY_NS) {
			mca_strategy_func_process(STRATEGY_QUICKCHG, QUICKCHG_EVENT_TRY_QUICK, 0);
			info->eu_start_time = now;
		}
		break;
	case CHG_TYPE_PD_PPS_EX:
		mca_strategy_func_process(STRATEGY_QUICKCHG, QUICKCHG_EVENT_TRY_QUICK, 0);
		break;
	default:
		break;
	}
}

static void strategy_buckchg_check_cp_i2c_err(struct strategy_buckchg *info)
{
	static int retry;
	static bool cp_i2c_error;
	int params[2] = { 0 };
	bool present = false;

	platform_class_cp_get_present(CP_MASTER, &present);
	if (present || cp_i2c_error) {
		retry = 0;
		return;
	}

	if (retry++ >= 6) {
		cp_i2c_error = true;
		mca_vote(info->input_voltage_votable, "cp_i2c_error", true, 0);
		mca_charge_mievent_report(MIEVENT_CP_I2C_ERROR, params, 2);
	}
}

static void strategy_buckchg_restart_chg(struct strategy_buckchg *info)
{
	strategy_buckchg_set_chg_all(info, false);
	strategy_buckchg_set_chg_all(info, true);
}

static void strategy_buckchg_check_charge_volt(struct strategy_buckchg *info)
{
	int target = info->target_volt;
	int vbus = 0;

	if (info->wls_revchg) {
		mca_log_info("wireless reverse is charging, do not request volt\n");
		return;
	}

	if (info->chg_type >= CHG_TYPE_PD && info->chg_type <= CHG_TYPE_PD_PPS_EX &&
	    !info->pwr_cap.nums) {
		mca_log_info("pd pwr_cap nums is null\n");
		return;
	}

	platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &vbus);
	if ((target == VOLT_9V && vbus < 7600000) || (target == VOLT_5V && vbus > 6000999) ||
	    info->pdo_changed) {
		mca_log_info("target_volt: %d, vbus: %d\n", target, vbus / 1000);
		strategy_buckchg_set_charge_volt(info, target);
	}

	/* limit the input current while vbus is above what the inductor is rated for */
	platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &vbus);
	if (target == VOLT_9V && vbus >= 10000000) {
		mca_vote(info->in_9v_votable, "pmic_inductor", true, 1000);
		mca_log_err("hvdcp_9v vbus_ovp decrease input current limit\n");
		mca_vote(info->in_5v_votable, "pmic_inductor", false, 0);
	} else {
		mca_vote(info->in_9v_votable, "pmic_inductor", false, 0);
		if (target == VOLT_5V && vbus / 1000 >= 7501) {
			mca_vote(info->in_5v_votable, "pmic_inductor", true, 1000);
			mca_log_err("lvdcp_5v vbus_ovp decrease input current limit\n");
		} else {
			mca_vote(info->in_5v_votable, "pmic_inductor", false, 0);
		}
	}

	if (!info->non_compliant_qc || info->non_compliant_qc_handled)
		return;

	mca_log_err("non_compliant_qc: target_volt: %d\n", target);
	strategy_buckchg_set_charge_volt(info, target);
	mca_vote(info->input_limit_votable, "non_compliant_qc", true, 1500);
	strategy_buckchg_restart_chg(info);
	mca_log_err("restart aicl and recover buck charging\n");
	platform_class_buckchg_ops_set_rerun_aicl(BUCK_MAIN, true);
	info->non_compliant_qc_handled = true;
}

static void strategy_buckchg_select_charg_para(struct strategy_buckchg *info)
{
	int type = info->chg_type;
	int target = info->target_volt;
	int icl, ichg, idx, curr, pps_max, pd_max;
	bool changed = false;

	/* a QC adapter left at 5 V is treated as a DCP */
	if (type >= CHG_TYPE_HVDCP2 && type <= CHG_TYPE_HVDCP3P5 && target != VOLT_9V)
		type = CHG_TYPE_DCP;

	switch (type) {
	case CHG_TYPE_UNKNOWN:
		icl = info->default_icl;
		ichg = info->default_icl;
		break;
	case CHG_TYPE_SDP:
		icl = info->is_eu_model ? info->in_sdp - 50 : info->in_sdp;
		ichg = info->chg_sdp;
		break;
	case CHG_TYPE_CDP:
		icl = info->in_cdp;
		ichg = info->chg_cdp;
		break;
	case CHG_TYPE_DCP:
		icl = info->pwr_boost_sts ? DCP_BOOST_ICL : info->in_dcp;
		ichg = info->chg_dcp;
		break;
	case CHG_TYPE_FLOAT:
	case CHG_TYPE_OCP:
		icl = info->in_float;
		ichg = info->chg_float;
		break;
	case CHG_TYPE_HVDCP2:
		icl = info->in_hvdcp;
		ichg = info->chg_hvdcp;
		break;
	case CHG_TYPE_HVDCP3_18W:
	case CHG_TYPE_HVDCP3_27W:
		icl = info->in_hvdcp3;
		ichg = info->chg_hvdcp3;
		break;
	case CHG_TYPE_HVDCP3P5:
		icl = info->in_hvdcp3p5;
		ichg = info->chg_hvdcp3p5;
		break;
	case CHG_TYPE_ACA:
		icl = info->in_dcp;
		ichg = info->chg_dcp;
		break;
	case CHG_TYPE_PD:
	case CHG_TYPE_PD_PPS:
	case CHG_TYPE_PD_PPS_EX:
		if ((info->ptf & ~1) == 2) {
			icl = PTF_ICL;
			ichg = PTF_ICHG;
		} else if (type == CHG_TYPE_PD_PPS && mca_strategy_is_support_pps_100w()) {
			ichg = info->chg_pd;
			curr = info->pwr_cap.pdo[0].max_curr;
			pps_max = info->soc_limit_hold ? PPS_100W_HOLD_ICL : PPS_100W_MAX_ICL;
			icl = curr ? min(curr, pps_max) : PPS_100W_DEF_ICL;
		} else {
			idx = info->pdo_9v_idx;
			if (idx < 0 || idx >= PDO_MAX)
				return;
			ichg = info->chg_pd;
			curr = info->pwr_cap.pdo[idx].max_curr;
			pd_max = info->in_pd;
			if (info->soc_limit_hold && target == VOLT_9V)
				pd_max = PD_9V_HOLD_ICL;
			icl = min(pd_max, curr);
			if (!curr) {
				mca_log_info("pdo broadcast abnormal %d\n", idx);
				icl = info->in_pd;
			}
		}
		break;
	default:
		icl = info->in_sdp;
		ichg = info->chg_sdp;
		break;
	}

	if (icl != info->cur_icl || target != info->cur_volt) {
		mca_vote(target == VOLT_5V ? info->in_5v_votable : info->in_9v_votable,
			 "wire_chg_type", true, icl);
		info->cur_icl = icl;
		changed = true;
	}

	if (ichg != info->cur_ichg || target != info->cur_volt) {
		if (target == VOLT_5V) {
			mca_vote(info->ichg_5v_votable, "wire_chg_type", true, ichg);
			info->cur_ichg = ichg;
			if (info->cur_volt != VOLT_5V) {
				mca_rerun_election(info->in_5v_votable);
				mca_rerun_election(info->ichg_5v_votable);
				info->cur_volt = target;
			}
		} else {
			mca_vote(info->ichg_9v_votable, "wire_chg_type", true, ichg);
			info->cur_ichg = ichg;
			if (info->cur_volt != target) {
				mca_rerun_election(info->in_9v_votable);
				mca_rerun_election(info->ichg_9v_votable);
				info->cur_volt = target;
			}
		}
		changed = true;
	}

	if (changed) {
		mca_log_info("ibus_limit = %d, ibat_limit = %d\n", icl, ichg);
		platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
	}
}

static void strategy_buckchg_update_charge_status(struct strategy_buckchg *info)
{
	int sts_main = 0, sts_aux = 0, adsp_icl = 0;
	int icl_status[4] = { 0 };
	int ap_icl, ichg, suspend;
	bool done = false;

	platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &sts_main);
	platform_class_buckchg_ops_get_chg_status(BUCK_AUX, &sts_aux);
	platform_class_buckchg_ops_get_bus_curr(BUCK_MAIN, &info->ibus);
	platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &info->vbus);
	strategy_class_fg_ops_get_voltage(&info->vbat);
	platform_class_buckchg_ops_get_input_curr_lmt(BUCK_MAIN, &adsp_icl);
	platform_class_buckchg_ops_get_icl_status(BUCK_MAIN, icl_status);
	ap_icl = mca_get_effective_result(info->input_limit_votable);
	ichg = mca_get_effective_result(info->charge_limit_votable);
	suspend = mca_get_effective_result(info->input_suspend_votable);

	if (sts_main < 0 || sts_main >= ARRAY_SIZE(pmic_chg_status_map))
		info->chg_status = CHG_STATUS_NOT_CHARGING;
	else
		info->chg_status = pmic_chg_status_map[sts_main];

	strategy_class_fg_ops_get_charging_done(&done);
	if (done) {
		info->chg_status = CHG_STATUS_FULL;
		info->charge_done = true;
	}

	mca_log_err("pmic_sts: %d, chg_sts: %d, chg_en: [%d][%s], chg_type: %d, vbat: %d, vbus: %d, ibus: %d\n",
		    sts_main, info->chg_status,
		    mca_get_effective_result(info->chg_enable_votable),
		    mca_get_effective_client(info->chg_enable_votable), info->chg_type, info->vbat,
		    info->vbus, info->ibus);
	mca_log_info("ap_icl:[%s][%d], adsp_icl[%d], ichg:[%s][%d], input_suspend:[%s][%d]\n",
		     mca_get_effective_client(info->input_limit_votable), ap_icl, adsp_icl,
		     mca_get_effective_client(info->charge_limit_votable), ichg,
		     mca_get_effective_client(info->input_suspend_votable), suspend);
	mca_log_info("max_icl: %d, aicl_icl: %d, thm_icl: %d, icl_status: %d\n", icl_status[0],
		     icl_status[1], icl_status[2], icl_status[3]);
}

static void strategy_buckchg_enable_fast_charge_mode(struct strategy_buckchg *info)
{
	int iterm = mca_get_effective_result(info->iterm_votable);
	int fcc = mca_get_effective_result(info->charge_limit_votable);
	int cycle = 0, temp = 0, ffc_iterm = 0;
	int soc_thr = FFC_DEFAULT_SOC;
	int ffc, i;

	if (info->charge_done)
		return;

	strategy_class_fg_ops_get_cyclecount(&cycle);
	if (cycle >= (int)info->drop_fv_cycle) {
		mca_log_info("cyclecount over %d, no need to recover fcc\n", info->drop_fv_cycle);
		return;
	}

	for (i = 0; i < info->ffc_soc_para_cnt && i < ARRAY_SIZE(info->ffc_soc_para); i++) {
		if (cycle < info->ffc_soc_para[i].cycle) {
			soc_thr = info->ffc_soc_para[i].soc;
			break;
		}
	}

	if (info->chg_type != CHG_TYPE_PD_PPS_EX || info->chg_status != CHG_STATUS_CHARGING)
		return;

	strategy_class_fg_ops_get_temperature(&temp);
	temp /= 10;
	ffc = strategy_class_fg_get_fastcharge();
	mca_log_info("ffc: %d, batt_temp: %d, soc: %d, ffc_switch_state: %d, allow_start_ffc_soc_thr: %d\n",
		     ffc, temp, info->soc, info->ffc_switch_state, soc_thr);

	if (info->ffc_switch_state == 1) {
		info->ffc_switch_state = 2;
		mca_rerun_election(info->charge_limit_votable);
		mca_log_info("rerun vote to recover fcc\n");
	}

	if (ffc) {
		if (temp < (int)info->ffc_temp_low || temp >= (int)info->ffc_temp_high) {
			strategy_class_fg_set_fastcharge(0);
			mca_log_info("buck charger disable fast charge mode\n");
		} else if (fcc < iterm && info->soc >= soc_thr) {
			/* drop to 500 mA first so vbat falls before the termination voltage drops */
			if (info->ffc_switch_state == 1)
				return;
			if (info->ffc_switch_state == 2) {
				info->ffc_switch_state = 0;
				strategy_class_fg_set_fastcharge(0);
				mca_rerun_election(info->charge_limit_votable);
				mca_log_info("disable fast charge mode\n");
			} else {
				info->ffc_switch_state = 1;
				platform_class_buckchg_ops_set_ichg(BUCK_MAIN, 500);
				mca_log_info("disable fast charge mode, wait vbat decrease\n");
			}
		}
	} else if (temp >= (int)info->ffc_temp_low && temp <= (int)info->ffc_temp_high &&
		   info->soc < soc_thr && info->batt_auth_done) {
		if (info->ffc_terminated_by_cp) {
			mca_strategy_func_get_status(STRATEGY_JEITA, JEITA_STATUS_FFC_ITERM, &ffc_iterm);
			mca_log_info("check ffc_iterm = %d\n", ffc_iterm);
			if (fcc >= ffc_iterm) {
				strategy_class_fg_set_fastcharge(1);
				mca_log_info("buck charger enable fast charge mode\n");
			} else {
				mca_log_info("fcc < ffc_iterm, no need to switch\n");
			}
		} else {
			strategy_class_fg_set_fastcharge(1);
			mca_log_info("buck charger enable fast charge mode\n");
		}
	}

	if (info->ffc_switch_state == 2) {
		info->ffc_switch_state = 0;
		mca_log_info("no need to switch any more, reset switch state\n");
	}
}

static void strategy_buckchg_check_non_compliant_qc_charger(struct strategy_buckchg *info)
{
	int target = info->target_volt;
	int vbus = 0;

	if (target == VOLT_5V || info->non_compliant_qc || info->chg_status == CHG_STATUS_FULL)
		return;

	if (info->chg_type != CHG_TYPE_HVDCP2 && info->chg_type != CHG_TYPE_HVDCP3_18W)
		return;

	/* an adapter that cannot hold 9 V under load is moved back to 5 V */
	platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &vbus);
	vbus /= 1000;
	platform_class_buckchg_ops_get_bus_curr(BUCK_MAIN, &info->ibus);
	if (target == VOLT_9V && vbus <= 7199 && info->ibus <= 199999) {
		mca_log_info("target_volt: %d, vbus: %d, ibus: %d, check_count: %d\n", VOLT_9V, vbus,
			     info->ibus / 1000, info->non_compliant_cnt);
		if (++info->non_compliant_cnt >= 3) {
			info->non_compliant_qc = true;
			mca_log_err("qc is non-compliant, set request vol to 5V\n");
			mca_vote(info->input_voltage_votable, "non_compliant_qc", true, 0);
		}
	}
}

static void strategy_buckchg_update_aicl_cfg(struct strategy_buckchg *info)
{
	int reg = 0;
	int thd;

	if (info->chg_status == CHG_STATUS_DISCHARGING || info->chg_status == CHG_STATUS_FULL) {
		mca_log_info("discharging or done, should set aicl vth to 4.1V\n");
		thd = AICL_THD_DISCHG;
	} else if (info->chg_type >= CHG_TYPE_HVDCP3_18W && info->chg_type <= CHG_TYPE_HVDCP3P5) {
		return;
	} else {
		thd = info->vbat <= 4099 ? AICL_THD_LOW : AICL_THD_HIGH;
	}

	platform_class_buckchg_ops_get_usb_aicl_cont_thd(BUCK_MAIN, &reg);
	if (thd == info->aicl_thd && thd == reg)
		return;

	mca_log_info("vbat: %d, aicl_thd: %d, reg_aicl_thd: %d\n", info->vbat, thd, reg);
	info->aicl_thd = thd;
	platform_class_buckchg_ops_set_usb_aicl_cont_thd(BUCK_MAIN, thd);
	if (info->support_multi_buck)
		platform_class_buckchg_ops_set_usb_aicl_cont_thd(BUCK_AUX, thd);
}

static void strategy_buckchg_check_sw_aicl(struct strategy_buckchg *info)
{
	int sts = 0;
	int icl, step;

	if (info->support_sw_aicl && info->chg_type == CHG_TYPE_DCP) {
		icl = mca_get_effective_result(info->input_limit_votable);
		while (icl > SW_AICL_MIN_ICL) {
			platform_class_buckchg_ops_get_usbin_collapse_rt_sts(BUCK_MAIN, &sts);
			platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &info->vbus);
			if (!sts && info->vbus / 1000 >= info->aicl_thd)
				break;
			step = max(icl, SW_AICL_FLOOR) - SW_AICL_STEP;
			mca_vote(info->input_limit_votable, "sw_aicl", true, step);
			mca_log_info("usbin_collapse_rt_sts: %d, vbus: %d, aicl_thd: %d, input_limit: %d\n",
				     sts, info->vbus, info->aicl_thd, step);
			msleep(100);
			icl = mca_get_effective_result(info->input_limit_votable);
		}
	}

	platform_class_buckchg_ops_get_bus_curr(BUCK_MAIN, &info->ibus);
	if (info->ibus < IBUS_LOW_UA) {
		mca_log_info("ibus abnormally low: %d, restart aicl\n", info->ibus);
		platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
	}
}

static void strategy_buckchg_charge_abnormal_cold_or_hot_zone(struct strategy_buckchg *info)
{
	int temp = 0;
	int icl, chg_en, vterm;
	bool cold, hot;

	if (info->chg_status != CHG_STATUS_DISCHARGING)
		goto reset;

	strategy_class_fg_ops_get_temperature(&temp);
	cold = temp >= -100 && temp <= 50;
	hot = temp >= 480 && temp <= 550;
	if (!cold && !hot)
		goto reset;

	icl = mca_get_effective_result(info->input_limit_votable);
	chg_en = mca_get_effective_result(info->chg_enable_votable);
	vterm = mca_get_effective_result(info->vterm_votable);
	if (!icl || !chg_en || info->vbat >= vterm)
		goto reset;

	mca_log_info("charging abnormal, temp: %d, icl: %d, chg_en: %d, vterm: %d, vbat: %d, count: %d\n",
		     temp, icl, chg_en, vterm, info->vbat, info->abnormal_cnt);
	if (info->abnormal_cnt++ == 5)
		mca_charge_mievent_report(cold ? MIEVENT_BATT_COLD_ABNORMAL :
					  MIEVENT_BATT_HOT_ABNORMAL, &temp, 1);
	return;

reset:
	info->abnormal_cnt = 0;
}

static void strategy_buckchg_monitor_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     monitor_work.work);
	bool usb_swap = false, wls_swap = false;
	int qc_state = 3, online = 0;
	int vterm, suspend, chg_en, limit = -1;
	unsigned int delay_ms;

	info->soc = strategy_class_fg_ops_get_soc();
	if (info->soc_limit_low < 1 || info->soc_limit_low >= info->soc_limit_high) {
		if (mca_is_client_vote_enabled(info->chg_enable_votable, "debug_soc_limit"))
			limit = 0;
	} else if (info->soc >= info->soc_limit_high) {
		limit = 1;
	} else if (info->soc <= info->soc_limit_low) {
		limit = 0;
	}
	if (limit >= 0) {
		mca_vote(info->chg_enable_votable, "debug_soc_limit", limit, 0);
		mca_vote(info->input_limit_votable, "debug_soc_limit", limit, 0);
		mca_strategy_func_process(STRATEGY_QUICKCHG, QUICKCHG_EVENT_SOC_LIMIT, limit);
	}

	strategy_buckchg_try_quick_charge(info);

	mca_strategy_func_get_status(STRATEGY_QUICKCHG, QUICKCHG_STATUS_STATE, &qc_state);
	if (qc_state == QUICKCHG_STATE_RUNNING) {
		info->ffc_switch_state = 0;
		info->abnormal_cnt = 0;
		delay_ms = MONITOR_NORMAL_MS;
		goto out;
	}

	strategy_buckchg_check_cp_i2c_err(info);
	strategy_buckchg_check_charge_volt(info);
	strategy_buckchg_select_charg_para(info);
	strategy_buckchg_update_charge_status(info);
	strategy_buckchg_enable_fast_charge_mode(info);
	strategy_buckchg_check_non_compliant_qc_charger(info);
	strategy_buckchg_update_aicl_cfg(info);

	if (info->chg_status == CHG_STATUS_CHARGING) {
		strategy_buckchg_check_sw_aicl(info);
		if (info->chg_status == CHG_STATUS_CHARGING && info->eoc_5v) {
			info->eoc_5v = false;
			mca_vote(info->input_voltage_votable, "eoc_5v", false, 0);
		}
	}

	/* hold 5 V while the battery is full */
	if (info->chg_status == CHG_STATUS_FULL && !info->eoc_5v) {
		strategy_buckchg_sw_cv_stop(info);
		info->sw_cv_running = false;
		info->sw_cv_ov_cnt = 0;
		mca_vote(info->input_voltage_votable, "eoc_5v", true, 0);
		info->eoc_5v = true;
	}

	platform_class_buckchg_ops_get_online(BUCK_MAIN, &online);
	if (online)
		mca_vote(info->chg_enable_votable, "online", true, 1);

	if (mca_is_client_vote_enabled(info->input_voltage_votable, "recover_force_5v") &&
	    info->chg_status == CHG_STATUS_CHARGING)
		mca_vote(info->input_voltage_votable, "recover_force_5v", false, 0);

	if (info->support_base_flip || info->support_pmic_vacc)
		vterm = mca_get_client_vote(info->vterm_votable, "jeita");
	else
		vterm = mca_get_effective_result(info->vterm_votable);
	suspend = mca_get_effective_result(info->input_suspend_votable);
	chg_en = mca_get_effective_result(info->chg_enable_votable);

	/* enabled but not charging: toggle the charger and the ovp gate to recover */
	if ((!info->support_pmic_vacc || strategy_class_fg_ops_is_vacc_ok() >= 1) && !suspend &&
	    chg_en && info->chg_status == CHG_STATUS_DISCHARGING) {
		if (info->vbus > 6000000)
			mca_vote(info->input_voltage_votable, "recover_force_5v", true, 0);
		strategy_buckchg_restart_chg(info);
		platform_class_buckchg_ops_get_usb_input_swap(BUCK_MAIN, &usb_swap);
		platform_class_buckchg_ops_get_wls_input_swap(BUCK_MAIN, &wls_swap);
		if (usb_swap && wls_swap) {
			platform_class_cp_enable_ovpgate(CP_MASTER, false);
			platform_class_cp_enable_ovpgate(CP_MASTER, true);
		}
	}

	strategy_buckchg_charge_abnormal_cold_or_hot_zone(info);

	if (info->chg_status == CHG_STATUS_CHARGING && !info->sw_cv_running &&
	    vterm >= SW_CV_MIN_VTERM && info->vbat >= vterm - 10) {
		mca_log_err("vbat: %d, vterm: %d, start sw_cv_work\n", info->vbat, vterm);
		info->sw_cv_running = true;
		mca_vote(info->charge_limit_votable, "sw_cv", false, 0);
		mca_queue_delayed_work(&info->sw_cv_work, SW_CV_START_MS);
	} else if (info->sw_cv_running && (!chg_en || info->vbat <= vterm - 20)) {
		mca_log_err("vbat: %d, vterm: %d, chg_en: %d, stop sw_cv_work\n", info->vbat, vterm,
			    chg_en);
		strategy_buckchg_sw_cv_stop(info);
		info->sw_cv_running = false;
		info->sw_cv_ov_cnt = 0;
	}

	delay_ms = qc_state == QUICKCHG_STATE_PREPARE ? MONITOR_PREPARE_MS : MONITOR_NORMAL_MS;
	if (info->pdo_changed) {
		delay_ms = MONITOR_FAST_MS;
		info->pdo_changed = false;
	}

out:
	queue_delayed_work(system_wq, &info->monitor_work, msecs_to_jiffies(delay_ms));
}

static void strategy_buckchg_sw_cv_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     sw_cv_work.work);
	int vterm = mca_get_effective_result(info->vterm_votable);
	int iterm = mca_get_effective_result(info->iterm_votable);
	int fcc = mca_get_effective_result(info->charge_limit_votable);
	int vterm_set = 0, first_term = 0;
	int ffc, ibat_ua, ibat_ma, delta, cnt;
	unsigned int delay_ms;

	strategy_class_fg_ops_get_voltage(&info->vbat);
	strategy_class_fg_ops_get_current(&info->ibat);
	ffc = strategy_class_fg_get_fastcharge();
	ibat_ua = -info->ibat;
	ibat_ma = ibat_ua / 1000;

	if (info->support_base_flip) {
		vterm = mca_get_client_vote(info->vterm_votable, "jeita");
		strategy_class_fg_get_first_termination(&first_term);
		mca_log_info("first_termination_flag:%d", first_term);
		if (first_term)
			iterm = mca_get_effective_result(info->iterm_votable);
		else
			iterm = mca_get_client_vote(info->iterm_votable, "jeita");
	}

	if (info->support_pmic_vacc) {
		vterm = mca_get_client_vote(info->vterm_votable, "jeita");
		delay_ms = SW_CV_VACC_MS;
	} else {
		delay_ms = SW_CV_NORMAL_MS;
	}

	mca_log_info("vbat: %d, ibat: %d, vterm: %d, iterm: %d, fcc: %d, fast_charge: %d\n",
		     info->vbat, ibat_ma, vterm, iterm, fcc, ffc != 0);

	/* allowed distance to vterm before the current is cut, by charge current */
	if (ibat_ma > 1000)
		delta = 4;
	else if (ibat_ma > 0)
		delta = 2;
	else
		delta = 4;

	if (!info->support_pmic_vacc && (!info->support_base_flip || ffc)) {
		if (info->vbat >= vterm - delta) {
			if (ibat_ma - 50 > iterm) {
				if (fcc - ibat_ma < 100)
					mca_vote(info->charge_limit_votable, "sw_cv", true, fcc - 50);
				else
					mca_vote(info->charge_limit_votable, "sw_cv", true,
						 50 * (ibat_ua / 50000));
			}
			delay_ms = SW_CV_FAST_MS;
		} else {
			delay_ms = SW_CV_NORMAL_MS;
		}
	}

	if (info->vbat >= vterm - 1) {
		if (info->support_pmic_vacc) {
			platform_class_buckchg_ops_get_term_volt(BUCK_MAIN, &vterm_set);
			vterm = vterm_set;
		} else {
			vterm_set = vterm;
		}
		mca_log_err("WARNING: batt ov, reduce fv. set_vterm_val:%d\n", vterm);
		cnt = info->sw_cv_ov_cnt++;
		platform_class_buckchg_ops_set_term_volt(BUCK_MAIN, vterm_set +
							 info->pmic_fv_compensation -
							 (cnt ? 10 : 5));
	}

	mca_queue_delayed_work(&info->sw_cv_work, msecs_to_jiffies(delay_ms));
}

/* wait up to tries * 10 ms while the charger and wireless reverse charging stay on */
static bool strategy_buckchg_revchg_wait(struct strategy_buckchg *info, int tries)
{
	while (tries--) {
		if (!info->online || !info->wls_revchg)
			return false;
		usleep_range(9900, 11000);
	}

	return true;
}

static void strategy_wls_revchg_monitor_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     wls_revchg_work.work);
	int type, req, valid_h, valid_l, vbus = 0, i;
	bool pps;

	if (info->wls_revchg_ok)
		goto running;

	type = info->chg_type;
	if (type < CHG_TYPE_DCP || type > CHG_TYPE_PD_PPS_EX)
		goto exit;

	/* give the adapter detection time to settle before raising vbus */
	if ((type == CHG_TYPE_DCP && strategy_buckchg_revchg_wait(info, 600) == false) ||
	    (type == CHG_TYPE_HVDCP3_18W && strategy_buckchg_revchg_wait(info, 300) == false) ||
	    (type == CHG_TYPE_PD && strategy_buckchg_revchg_wait(info, 400) == false))
		goto exit;

	type = info->chg_type;
	if (type == CHG_TYPE_DCP) {
		mca_log_info("still DCP after sleeping, abort wls revchg\n");
		goto exit;
	}

	mca_vote(info->input_limit_votable, "wireless_revchg", true, 1000);
	pps = type == CHG_TYPE_PD_PPS || type == CHG_TYPE_PD_PPS_EX;
	valid_h = 1000 * info->rev_vadp_valid_h[pps ? 0 : 1];
	valid_l = 1000 * info->rev_vadp_valid_l[pps ? 0 : 1];
	req = info->rev_req_vadp[pps ? 0 : 1];
	strategy_buckchg_set_charge_volt(info, req);

	for (i = 0; i < VBUS_REQ_TIMEOUT_TRIES; i++) {
		if (!strategy_buckchg_revchg_wait(info, 30))
			goto exit;
		platform_class_buckchg_ops_get_bus_volt(BUCK_MAIN, &vbus);
		if (!i)
			mca_log_info("chg_type: %d, req_vadp: %d, vbus: %d, rev_vadp_valid_h: %d, rev_vadp_valid_l: %d\n",
				     type, req, vbus, valid_h, valid_l);
		/* the last try only reads vbus for the log */
		if (i < VBUS_REQ_TIMEOUT_TRIES - 1 && vbus >= valid_l && vbus <= valid_h)
			break;
	}
	if (i == VBUS_REQ_TIMEOUT_TRIES) {
		mca_log_err("request 9V vbus fail\n");
		goto exit;
	}

	info->wls_revchg_ok = true;
	if (mca_wireless_rev_set_wired_chg_ok(1))
		goto exit;

running:
	if (!info->wls_revchg)
		goto exit;

	if (info->chg_type == CHG_TYPE_HVDCP2 && !info->wls_revchg_icl) {
		mca_vote(info->input_limit_votable, "wireless_revchg", true, 500);
		info->wls_revchg_icl = true;
	}
	queue_delayed_work(system_wq, &info->wls_revchg_work, WLS_REVCHG_DELAY);
	return;

exit:
	strategy_buckchg_exit_wireless_revchg(info);
}

static void strategy_csd_pulse_process_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     csd_pulse_work.work);

	if (info->csd_pulse) {
		mca_vote(info->charge_limit_votable, "csd_pulse", false, 0);
		mca_vote(info->chg_enable_votable, "csd_pulse", true, 0);
		info->csd_pulse = false;
		queue_delayed_work(system_wq, &info->csd_pulse_work, CSD_PULSE_DELAY);
		mca_log_info("vote fcc and discharge logic\n");
	} else {
		mca_vote(info->chg_enable_votable, "csd_pulse", false, 0);
		mca_strategy_func_process(STRATEGY_QUICKCHG, QUICKCHG_EVENT_CSD_PULSE, 0);
		mca_log_info("resume charging logic\n");
	}
}

static void strategy_source_status_set_gear(int status)
{
	if (status < 0 || status >= REVCHG_STATUS_MAX)
		return;

	protocol_class_pd_set_gear_shift(PD_PORT, status_gear_map[status]);
}

static void strategy_source_status_monitor_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     source_status_work.work);
	int status = 0, level, ibus = 0, limit, ret, i;

	strategy_buckchg_check_reverse_quick_charge(info, &status);

	if (info->support_revchg_screenon) {
		level = status;
		if (status == 1) {
			if (info->screen_on || info->low_ibat_cnt <= 1)
				level = status = REVCHG_STOP;
		}
		if (level != 1 || info->screen_on) {
			/* with the screen off a low battery current means the sink is full */
			if (!info->screen_on) {
				strategy_class_fg_ops_get_current(&info->ibat);
				mca_log_info("source_status_monitor ibat: %d\n", info->ibat);
				if (info->ibat > 2999999)
					info->low_ibat_cnt = 0;
				else
					info->low_ibat_cnt++;
			}
		}
		if (info->screen_on)
			info->low_ibat_cnt = 0;
		if (level == 1 && !info->revchg_bcl) {
			strategy_buckchg_report_revchg(3);
			mca_log_err("revchg request bcl\n");
			status = REVCHG_STOP;
		}
	}

	if (!info->reverse_auth && !info->support_revchg_27w) {
		strategy_class_fg_ops_get_voltage(&info->vbat);
		level = status;
		if (status >= REVCHG_CP_LOW_SOC && status <= REVCHG_CP_1_4) {
			level = status;
		} else if (status == REVCHG_BOOST) {
			if (info->vbat < (int)info->revchg_quick_volt_th[1])
				level = REVCHG_CP_VBAT_MID;
			else if (info->vbat < (int)info->revchg_quick_volt_th[0])
				level = REVCHG_CP_LOW_SOC;
			else
				level = REVCHG_BOOST;
		} else {
			goto apply;
		}
		/* the level only rises until the sink is unplugged */
		if (info->max_rev_status < level)
			info->max_rev_status = level;
		level = info->max_rev_status;
	} else {
		level = status;
		if (!info->support_revchg_27w || status < 1)
			goto apply;
		if (info->screen_on || !info->revchg_bcl) {
			level = info->is_iphone17 ? REVCHG_STOP_1_4 : REVCHG_STOP;
		} else {
			level = info->is_iphone17 ? REVCHG_CP_1_4 : REVCHG_CP_VBAT_LOW;
			if (!info->is_iphone17 && !info->reverse_auth) {
				if (info->soc > 85)
					level = REVCHG_CP_VBAT_LOW;
				else
					level = info->soc >= (int)info->revchg_soc_thr ?
						REVCHG_CP_LOW_SOC : REVCHG_NONE;
			}
		}
	}

apply:
	if (level == info->rev_status)
		goto requeue;

	if (!info->support_revchg_screenon) {
		info->rev_status = level;
		mca_log_err("set gear shift: %d\n", level);
		strategy_source_status_set_gear(level);
		goto requeue;
	}

	if (info->last_gear != level) {
		mca_log_err("set gear shift: %d\n", level);
		strategy_source_status_set_gear(level);
		info->last_gear = level;
	}

	if ((level == REVCHG_STOP_1_4 || level == REVCHG_STOP) &&
	    ((info->rev_status >= REVCHG_CP_LOW_SOC && info->rev_status <= REVCHG_CP_1_4) ||
	     info->rev_status == REVCHG_BOOST)) {
		/* stop only once the sink has really dropped its current */
		limit = 1500;
		info->revchg_bcl = false;
		if (info->support_revchg_27w)
			limit = info->is_iphone17 ? 500 : 1500;
		for (i = 0; i < 5; i++) {
			platform_class_cp_enable_adc(CP_MASTER, true);
			mdelay(20);
			ret = platform_class_cp_get_bus_current(CP_MASTER, &ibus);
			mca_log_err("ret: %d, ibus: %d\n", ret, ibus);
			if (ret || ibus > limit)
				goto requeue;
		}
		strategy_buckchg_report_revchg(2);
	}
	info->rev_status = level;

requeue:
	queue_delayed_work(system_wq, &info->source_status_work,
			   info->support_revchg_screenon && level ? SRC_STATUS_FAST_DELAY :
			   SRC_STATUS_SLOW_DELAY);
}

static void strategy_buckchg_check_pdsecret_workfunc(struct work_struct *work)
{
	struct strategy_buckchg *info = container_of(work, struct strategy_buckchg,
						     pdsecret_work.work);

	mca_vote(info->input_limit_votable, "pd_auth", false, 0);
	mca_vote(info->input_voltage_votable, "pd_auth", false, 0);
	mca_log_info("cancel pd_auth vote when using pd charger\n");
}

static void strategy_rerun_handle_pd_auth_workfunc(struct work_struct *work)
{
	mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, MCA_EVENT_USB_PSY_CHANGED, NULL);
	mca_log_info("send usb power_supply trigger handle pd auth\n");
}

static int strategy_buckchg_if_show(struct mca_votable *votable, char *buf)
{
	const char *client = mca_get_effective_client(votable);

	if (!client)
		return -1;

	scnprintf(buf, 128, "eff_client:%s %d", client, mca_get_effective_result(votable));

	return 0;
}

static int strategy_buckchg_if_set_input_suspend(const char *user, char *value, void *data)
{
	struct strategy_buckchg *info = data;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	mca_log_err("set_input_suspend: %d\n", val);
	mca_vote(info->input_suspend_votable, user, true, val != 0);

	return 0;
}

static int strategy_buckchg_if_get_input_suspend(char *buf, void *data)
{
	struct strategy_buckchg *info = data;

	if (!buf || !info)
		return -1;

	return strategy_buckchg_if_show(info->input_suspend_votable, buf);
}

static int strategy_buckchg_if_set_chg_en(const char *user, unsigned int value, void *data)
{
	struct strategy_buckchg *info = data;

	if (!user || !info)
		return -1;

	mca_vote(info->chg_enable_votable, user, true, value ? 1 : 0);

	return 0;
}

static int strategy_buckchg_if_get_chg_en(char *buf, void *data)
{
	struct strategy_buckchg *info = data;

	if (!buf || !info)
		return -1;

	return strategy_buckchg_if_show(info->chg_enable_votable, buf);
}

static int strategy_buckchg_if_set_input_cur(const char *user, char *value, void *data)
{
	struct strategy_buckchg *info = data;
	bool mtbf;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	/* the stability test clients override every other input limit */
	mtbf = strstr(user, "MTBF") || strstr(user, "mtbf");
	if (mtbf)
		mca_vote_override(info->input_limit_votable, user, val != 0, val);
	else
		mca_vote(info->input_limit_votable, user, val != 0, val);

	return 0;
}

static int strategy_buckchg_if_get_input_cur(char *buf, void *data)
{
	struct strategy_buckchg *info = data;

	if (!buf || !info)
		return -1;

	return strategy_buckchg_if_show(info->input_limit_votable, buf);
}

static int strategy_buckchg_if_set_chg_cur(const char *user, char *value, void *data)
{
	struct strategy_buckchg *info = data;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	mca_vote(info->charge_limit_votable, user, val != 0, val);

	return 0;
}

static int strategy_buckchg_if_get_chg_cur(char *buf, void *data)
{
	struct strategy_buckchg *info = data;

	if (!buf || !info)
		return -1;

	return strategy_buckchg_if_show(info->charge_limit_votable, buf);
}

static int strategy_buckchg_if_set_ship_mode(const char *user, unsigned int value, void *data)
{
	int ret = platform_class_buckchg_ops_set_ship_mode(BUCK_MAIN, value != 0);

	return ret < 0 ? ret : 0;
}

static int strategy_buckchg_if_get_ship_mode(char *buf, void *data)
{
	int ret = platform_class_buckchg_ops_get_ship_mode(BUCK_MAIN, buf);

	return ret < 0 ? ret : 0;
}

static struct mca_charge_if_ops g_strategy_buckchg_if_ops = {
	.type_name = "buck",
	.set_input_suspend = strategy_buckchg_if_set_input_suspend,
	.get_input_suspend = strategy_buckchg_if_get_input_suspend,
	.set_chg_en = strategy_buckchg_if_set_chg_en,
	.get_chg_en = strategy_buckchg_if_get_chg_en,
	.set_input_cur = strategy_buckchg_if_set_input_cur,
	.get_input_cur = strategy_buckchg_if_get_input_cur,
	.set_chg_cur = strategy_buckchg_if_set_chg_cur,
	.get_chg_cur = strategy_buckchg_if_get_chg_cur,
	.set_ship_mode = strategy_buckchg_if_set_ship_mode,
	.get_ship_mode = strategy_buckchg_if_get_ship_mode,
};

static int strategy_buckchg_smartchg_set_fcc_callback(void *data, int fcc)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	mca_vote(info->charge_limit_votable, "smartchg", fcc != 0, fcc);

	return 0;
}

static int strategy_buckchg_soc_limit_sts_callback(void *data, int sts)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	strategy_buckchg_process_soc_limit_change(info->online ? sts : 0, info);
	mca_log_info("effective_result: %d\n", sts);

	return 0;
}

static int mca_charger_buckchg_pwr_boost_sts_callback(void *data, int sts)
{
	struct strategy_buckchg *info = data;

	if (!info)
		return -1;

	info->pwr_boost_sts = sts;

	return 0;
}

static struct mca_smartchg_if_ops g_buck_smartchg_if_ops = {
	.type = STRATEGY_BUCKCHG,
	.set_fcc = strategy_buckchg_smartchg_set_fcc_callback,
	.soc_limit_sts = strategy_buckchg_soc_limit_sts_callback,
	.pwr_boost_sts = mca_charger_buckchg_pwr_boost_sts_callback,
};

static void strategy_buckchg_parse_iterm_dynamics(struct strategy_buckchg *info,
						  struct device_node *np)
{
	int n, i;

	info->iterm_dynamics_cnt = 0;
	n = mca_parse_dts_u32_count(np, "pmic_iterm_dynamics_adjust_config", 4, 2);
	if (n < 0)
		goto fail;

	if (mca_parse_dts_u32_array(np, "pmic_iterm_dynamics_adjust_config",
				    (u32 *)info->iterm_dynamics, n) < 0)
		goto fail;

	info->iterm_dynamics_cnt = n / 2;
	for (i = 0; i < info->iterm_dynamics_cnt; i++) {
		if (info->iterm_dynamics[i][0] < 0 || info->iterm_dynamics[i][1] < 0 ||
		    (i && info->iterm_dynamics[i][0] <= info->iterm_dynamics[i - 1][0])) {
			info->iterm_dynamics_cnt = 0;
			goto fail;
		}
	}

	return;

fail:
	mca_log_info("parse pmic iterm dynamics adjust config failed, disable support\n");
	info->support_iterm_dynamics = 0;
}

static void strategy_buckchg_parse_pair(struct device_node *np, const char *name, u32 *val,
					u32 def)
{
	if (mca_parse_dts_u32_array(np, name, val, 2)) {
		val[0] = def;
		val[1] = def;
	}
	mca_log_debug("%s %d %d\n", name, val[0], val[1]);
}

static void strategy_buckchg_parse_dt(struct strategy_buckchg *info)
{
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid = mca_get_hwid_info();
	int ret;

	mca_parse_dts_u32(np, "support_multi_buck", &info->support_multi_buck, 0);
	mca_parse_dts_u32(np, "in_dcp", &info->in_dcp, 1500);
	mca_parse_dts_u32(np, "in_pd", &info->in_pd, 1500);
	mca_parse_dts_u32(np, "in_hvdcp", &info->in_hvdcp, 1500);
	mca_parse_dts_u32(np, "in_hvdcp3", &info->in_hvdcp3, 1500);
	mca_parse_dts_u32(np, "in_hvdcp3p5", &info->in_hvdcp3p5, 1500);
	mca_parse_dts_u32(np, "in_cdp", &info->in_cdp, 1500);
	mca_parse_dts_u32(np, "in_sdp", &info->in_sdp, 500);
	mca_parse_dts_u32(np, "in_float", &info->in_float, 1000);
	mca_parse_dts_u32(np, "chg_dcp", &info->chg_dcp, 2000);
	mca_parse_dts_u32(np, "chg_pd", &info->chg_pd, 2000);
	mca_parse_dts_u32(np, "chg_hvdcp", &info->chg_hvdcp, 2000);
	mca_parse_dts_u32(np, "chg_hvdcp3", &info->chg_hvdcp3, 2000);
	mca_parse_dts_u32(np, "chg_hvdcp3p5", &info->chg_hvdcp3p5, 2000);
	mca_parse_dts_u32(np, "chg_cdp", &info->chg_cdp, 1500);
	mca_parse_dts_u32(np, "chg_sdp", &info->chg_sdp, 500);
	mca_parse_dts_u32(np, "chg_float", &info->chg_float, 500);
	mca_parse_dts_u32(np, "chg_batt_auth_failed", &info->chg_batt_auth_failed, 2000);
	mca_parse_dts_u32(np, "ffc_temp_low", &info->ffc_temp_low, 20);
	mca_parse_dts_u32(np, "ffc_temp_high", &info->ffc_temp_high, 48);
	mca_parse_dts_u32(np, "ffc_terminated_by_cp", &info->ffc_terminated_by_cp, 0);

	ret = mca_parse_dts_string_array(np, "allow_start_ffc_batt_soc_para",
					 (u32 *)info->ffc_soc_para, 4, 2);
	if (ret < 1) {
		info->ffc_soc_para[0].cycle = 0xffff;
		info->ffc_soc_para[0].soc = FFC_DEFAULT_SOC;
		info->ffc_soc_para_cnt = 1;
	} else {
		info->ffc_soc_para_cnt = ret / 2;
	}

	mca_parse_dts_u32(np, "pmic_fv_compensation", &info->pmic_fv_compensation, 0);
	mca_parse_dts_u32(np, "pmic_wls_fv_compensation", &info->pmic_wls_fv_compensation, 0);
	mca_parse_dts_u32(np, "pmic_iterm_compensation", &info->pmic_iterm_compensation, 30);

	info->support_iterm_dynamics = !!of_find_property(np, "support_pmic_iterm_dynamics_adjust",
							  NULL);
	if (info->support_iterm_dynamics)
		strategy_buckchg_parse_iterm_dynamics(info, np);

	mca_parse_dts_u32(np, "default_icl", &info->default_icl, 100);
	mca_parse_dts_u32(np, "support_pps_100w", &info->support_pps_100w, 0);
	mca_parse_dts_u32(np, "drop_fv_cycle", &info->drop_fv_cycle, 0);
	mca_parse_dts_u32(np, "revchg_quick_temp", &info->revchg_quick_temp, 0);
	if (mca_parse_dts_u32_array(np, "revchg_quick_volt_th", info->revchg_quick_volt_th, 2))
		memset(info->revchg_quick_volt_th, 0, sizeof(info->revchg_quick_volt_th));

	info->pd_authing_default_icl = !!of_find_property(np, "pd_authing_default_icl", NULL);
	info->support_sw_aicl = !!of_find_property(np, "support_sw_aicl", NULL);
	info->support_reverse_quick_charge = !!of_find_property(np, "support_reverse_quick_charge",
								NULL);
	info->support_revchg_27w = !!of_find_property(np, "support_revchg_27w", NULL);
	info->support_revchg_screenon = !!of_find_property(np, "support_revchg_screenon", NULL);
	info->support_base_flip = !!of_find_property(np, "support-base-flip", NULL);
	info->need_cp_to_pmic = !!of_find_property(np, "need-cp-to-pmic", NULL);
	info->support_pps_status_immediate_req =
		!!of_find_property(np, "support-pps-status-immediate-req", NULL);
	mca_parse_dts_u32(np, "revchg_soc_thr", &info->revchg_soc_thr, 70);

	strategy_buckchg_parse_pair(np, "rev_req_vadp", info->rev_req_vadp, 9000);
	strategy_buckchg_parse_pair(np, "rev_vadp_valid_h", info->rev_vadp_valid_h, 9200);
	strategy_buckchg_parse_pair(np, "rev_vadp_valid_l", info->rev_vadp_valid_l, 8400);

	info->support_pmic_vacc = !!of_find_property(np, "support_pmic_vacc", NULL);
	if (!hwid || hwid->country_version)
		info->support_pmic_vacc = !!of_find_property(np, "support_pmic_vacc_gl", NULL);
	if (info->support_pmic_vacc) {
		if (mca_parse_dts_u32_array(np, "pmic_vacc_compensation",
					    info->pmic_vacc_compensation, 3)) {
			info->pmic_vacc_compensation[0] = 5;
			info->pmic_vacc_compensation[1] = 5;
			info->pmic_vacc_compensation[2] = 5;
		}
		mca_log_debug("pmic_vacc_compensation %d %d %d\n", info->pmic_vacc_compensation[0],
			      info->pmic_vacc_compensation[1], info->pmic_vacc_compensation[2]);
	}
}

static int strategy_buckchg_init_voter(struct strategy_buckchg *info)
{
	info->chg_enable_votable = mca_create_votable("chg_enable", 3, strategy_buckchg_enable, 0,
						      info);
	if (IS_ERR(info->chg_enable_votable))
		return -1;
	info->input_suspend_votable = mca_create_votable("input_suspend", 2,
							 strategy_buckchg_input_suspend, 0, info);
	if (IS_ERR(info->input_suspend_votable))
		return -1;
	info->input_limit_votable = mca_create_votable("buck_input", 0, strategy_buckchg_input_limit,
						       info->default_icl, info);
	if (IS_ERR(info->input_limit_votable))
		return -1;
	info->charge_limit_votable = mca_create_votable("buck_charge_curr", 0,
							strategy_buckchg_charge_limit, 4000, info);
	if (IS_ERR(info->charge_limit_votable))
		return -1;
	info->iterm_votable = mca_create_votable("term_curr", 1, strategy_buckchg_set_iterm, 500,
						 info);
	if (IS_ERR(info->iterm_votable))
		return -1;
	info->vterm_votable = mca_create_votable("term_volt", 0, strategy_buckchg_set_vterm, 4400,
						 info);
	if (IS_ERR(info->vterm_votable))
		return -1;
	info->input_voltage_votable = mca_create_votable("input_voltage", 3,
							 strategy_buckchg_input_voltage, 1, info);
	if (IS_ERR(info->input_voltage_votable))
		return -1;
	info->in_5v_votable = mca_create_votable("buck_5v_in", 0, strategy_buckchg_set_5v_input,
						 2000, info);
	if (IS_ERR(info->in_5v_votable))
		return -1;
	info->ichg_5v_votable = mca_create_votable("buck_5v_ich", 0, strategy_buckchg_set_5v_ichg,
						   4000, info);
	if (IS_ERR(info->ichg_5v_votable))
		return -1;
	info->in_9v_votable = mca_create_votable("buck_9v_in", 0, strategy_buckchg_set_9v_input,
						 1600, info);
	if (IS_ERR(info->in_9v_votable))
		return -1;
	info->ichg_9v_votable = mca_create_votable("buck_9v_ich", 0, strategy_buckchg_set_9v_ichg,
						   4000, info);
	if (IS_ERR(info->ichg_9v_votable))
		return -1;

	return 0;
}

static int strategy_buckchg_class_probe(struct platform_device *pdev)
{
	struct strategy_buckchg *info;
	int online = 0;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	strategy_buckchg_parse_dt(info);

	if (strategy_buckchg_init_voter(info)) {
		mca_log_err("init voter err\n");
		return -1;
	}

	mca_vote(info->input_voltage_votable, "batt_auth", true, 0);
	mca_vote(info->charge_limit_votable, "batt_auth", true, info->chg_batt_auth_failed);
	mca_vote(info->in_5v_votable, "wire_chg_type", true, info->default_icl);
	mca_vote(info->in_9v_votable, "wire_chg_type", true, info->default_icl);
	if (mca_bmd_is_batt_missing()) {
		mca_vote(info->input_voltage_votable, "batt_miss", true, 0);
		mca_vote(info->input_limit_votable, "batt_miss", true, 500);
		mca_vote(info->vterm_votable, "batt_miss", true, 4200);
	}

	info->target_volt = VOLT_5V;
	info->cur_volt = VOLT_5V;

	INIT_DELAYED_WORK(&info->monitor_work, strategy_buckchg_monitor_workfunc);
	INIT_DELAYED_WORK(&info->sw_cv_work, strategy_buckchg_sw_cv_workfunc);
	INIT_DELAYED_WORK(&info->wls_revchg_work, strategy_wls_revchg_monitor_workfunc);
	INIT_DELAYED_WORK(&info->csd_pulse_work, strategy_csd_pulse_process_workfunc);
	INIT_DELAYED_WORK(&info->source_status_work, strategy_source_status_monitor_workfunc);
	INIT_DELAYED_WORK(&info->pdsecret_work, strategy_buckchg_check_pdsecret_workfunc);
	INIT_DELAYED_WORK(&info->pd_auth_rerun_work, strategy_rerun_handle_pd_auth_workfunc);

	mca_strategy_ops_register(STRATEGY_BUCKCHG, strategy_buckchg_process_event,
				  strategy_buckchg_get_status, strategy_buckchg_set_config, info);
	g_strategy_buckchg_if_ops.data = info;
	mca_charge_if_ops_register(&g_strategy_buckchg_if_ops);
	g_buck_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&g_buck_smartchg_if_ops);

	info->thermal_nb.notifier_call = strategy_buckchg_thermal_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_THERMAL, &info->thermal_nb);
	info->panel_nb.notifier_call = strategy_buckchg_panel_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, &info->panel_nb);

	platform_class_buckchg_ops_get_online(BUCK_MAIN, &online);
	if (online) {
		mca_log_info("avoid missing first usb connect event\n");
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_ONLINE, NULL);
	}

	info->init_done = 1;
	g_buckchg_info = info;
	mca_log_err("probe success, androidboot.mode=%d\n", mca_log_get_charge_boot_mode());

	return 0;
}

static void strategy_buckchg_class_remove(struct platform_device *pdev)
{
	struct strategy_buckchg *info = platform_get_drvdata(pdev);

	mca_event_block_notify_unregister(MCA_EVENT_TYPE_THERMAL, &info->thermal_nb);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_PANEL, &info->panel_nb);
	cancel_delayed_work_sync(&info->monitor_work);
	cancel_delayed_work_sync(&info->sw_cv_work);
	cancel_delayed_work_sync(&info->wls_revchg_work);
	cancel_delayed_work_sync(&info->csd_pulse_work);
	cancel_delayed_work_sync(&info->source_status_work);
	cancel_delayed_work_sync(&info->pdsecret_work);
	cancel_delayed_work_sync(&info->pd_auth_rerun_work);
	g_buckchg_info = NULL;
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,strategy_buckchg" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver strategy_buckchg_class_driver = {
	.driver = {
		.name = "strategy_buckchg_class",
		.of_match_table = match_table,
	},
	.probe = strategy_buckchg_class_probe,
	.remove = strategy_buckchg_class_remove,
};
module_platform_driver(strategy_buckchg_class_driver);

MODULE_DESCRIPTION("strategy buckchg class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
