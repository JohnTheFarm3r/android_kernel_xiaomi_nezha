// SPDX-License-Identifier: GPL-2.0-only
/*
 * Wireless quick charge strategy. Raises the wireless receiver output to the charge pump
 * divider voltage, opens the charge pump path and regulates the receiver output voltage
 * to hold the battery current of the selected stage.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_quick_wireless"

#define STRATEGY_WLS_QUICK		3
#define SMARTCHG_TYPE_WLS_QUICK		3

#define CP_MASTER			0
#define CP_SLAVE			1
#define CP_BOTH				2

#define QW_VSTEP_MAX			16
#define QW_CP_OVP_SPEC_MAX		10
#define QW_PDC_ENTER_MAX		4
#define QW_BAA_VOLT_MAX			8
#define QW_DIV_NUM			3

#define QW_SOC_MAX			90
#define QW_SOC_MAX_PDC			96
#define QW_TOTAL_ERR_MAX		11
#define QW_IBUS_ERR_MAX			5
#define QW_SW_ICHG_DEFAULT		15600
#define QW_BRIDGE_VOUT_FULL		10000
#define QW_BRIDGE_VOUT_HALF		6000
#define QW_STOP_VOUT			11000
#define QW_TUNE_RETRY_MAX		100
#define QW_OPEN_IBUS_TRIES		35
#define QW_OPEN_IBUS_OK_CNT		4
#define QW_OPEN_IBUS_MIN		250
#define QW_OPEN_VOUT_STEP		24
#define CP_MODE_BYPASS			1
#define BUCK_STS_TAPER			4
#define BUCK_STS_TERMINATION		5

enum qw_charge_flag {
	QW_FLAG_IDLE,
	QW_FLAG_RUNNING,
	QW_FLAG_DONE,
	QW_FLAG_ERR,
};

enum qw_temp_dir {
	QW_TEMP_DIR_NONE,
	QW_TEMP_DIR_UP,
	QW_TEMP_DIR_DOWN,
};

enum qw_pdc_state {
	QW_PDC_NONE,
	QW_PDC_ENTRY,
	QW_PDC_STEP_ADJUST_FCC,
	QW_PDC_PARALLEL,
	QW_PDC_NORMAL_EXIT,
	QW_PDC_EXIT,
};

enum qw_tune_status {
	QW_TUNE_WAIT,
	QW_TUNE_VBUS_LOW,
	QW_TUNE_READY_UP,
	QW_TUNE_READY_DOWN,
	QW_TUNE_OK,
	QW_TUNE_FAIL,
};

enum qw_event {
	QW_EV_WLS_ONLINE = 2,
	QW_EV_WLS_CONNECT = 3,
	QW_EV_SW_QC_ICHG = 11,
	QW_EV_SW_THERMAL_ICHG = 12,
	QW_EV_DEBUG_FCC = 13,
	QW_EV_AUDIO_PHONE = 15,
	QW_EV_CAMERA = 16,
	QW_EV_THERMAL_PHONE = 17,
	QW_EV_CP_VBAT_OVP = 25,
	QW_EV_BATT_MISS = 38,
	QW_EV_BATT_AUTH = 39,
	QW_EV_BATT_EMERG = 40,
	QW_EV_VBAT_OVP = 45,
	QW_EV_ADSP_CRASH = 52,
	QW_EV_ADSP_RESTORE = 53,
	QW_EV_55 = 55,
	QW_EV_TRY_QUICK = 69,
	QW_EV_DYNAMIC_CP_SWITCH = 73,
	QW_EV_OTG_PRESENT = 74,
};

enum qw_status {
	QW_STATUS_STATE = 2,
	QW_STATUS_CURR_MAX = 5,
	QW_STATUS_RUNNING = 6,
	QW_STATUS_CHG_EN = 10,
	QW_STATUS_CP_MODE = 11,
	QW_STATUS_VBUS = 12,
	QW_STATUS_IBUS = 13,
	QW_STATUS_ITERM = 14,
	QW_STATUS_PDC_STATE = 20,
	QW_STATUS_PDC_ACTIVE = 21,
};

struct mca_votable;

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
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
	int (*set_delta_fv)(void *data, int fv);
	int (*set_delta_ichg)(void *data, int ichg);
	int (*set_fcc)(void *data, int fcc);
	int (*soc_limit_sts)(void *data, int sts);
	int (*pwr_boost_sts)(void *data, int sts);
	void *rsvd[2];
	int (*update_baa_para)(void *data, u8 *para, int wired_cnt, int wls_cnt);
	void *rsvd2;
};

extern bool mca_bmd_is_batt_missing(void) __weak;
extern int mca_charge_if_ops_register(struct mca_charge_if_ops *ops) __weak;
extern struct mca_votable *mca_create_votable(const char *name, int type,
					      int (*cb)(struct mca_votable *votable, void *data,
							int result, const char *client),
					      int default_result, void *data) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern const char *mca_get_effective_client(struct mca_votable *votable) __weak;
extern int mca_get_effective_result(struct mca_votable *votable) __weak;
extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int cols) __weak;
extern int mca_parse_dts_string_array(struct device_node *np, const char *name, u32 *val,
				      int max_rows, int cols) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **str) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int mca_vote_override(struct mca_votable *votable, const char *client, bool enable,
			     int val) __weak;
extern int platform_class_buckchg_ops_get_bus_curr(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_chg_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_otg_wls_mutex(int role, bool *val) __weak;
extern int platform_class_buckchg_ops_set_iterm_enable(int role, bool en) __weak;
extern int platform_class_cp_dump_register(int role) __weak;
extern int platform_class_cp_enable_adc(int role, bool en) __weak;
extern int platform_class_cp_enable_busucp(int role, bool en) __weak;
extern int platform_class_cp_get_battery_voltage(int role, int *val) __weak;
extern int platform_class_cp_get_bus_current(int role, int *val) __weak;
extern int platform_class_cp_get_bus_voltage(int role, int *volt) __weak;
extern int platform_class_cp_get_charging_enabled(int role, bool *en) __weak;
extern int platform_class_cp_get_chip_vendor(int role, int *vendor) __weak;
extern int platform_class_cp_get_errorhl_stat(int role, int *stat) __weak;
extern int platform_class_cp_get_mode(int role, int *mode) __weak;
extern int platform_class_cp_get_probe_ok(int role) __weak;
extern int platform_class_cp_set_adjustadble_timeout(int role, int val) __weak;
extern int platform_class_cp_set_batovp_th(int role, int volt) __weak;
extern int platform_class_cp_set_charging_enable(int role, bool en) __weak;
extern int platform_class_cp_set_mode(int role, int mode) __weak;
extern int platform_class_loadsw_set_ibat_limit(int idx, int curr) __weak;
extern int platform_class_wireless_get_iout(int role, int *val) __weak;
extern int platform_class_wireless_get_rx_brg_status(int role, u8 *status) __weak;
extern int platform_class_wireless_get_temp(int role, int *temp) __weak;
extern int platform_class_wireless_get_vout(int role, int *val) __weak;
extern int platform_class_wireless_get_vout_setted(int role, int *val) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_wireless_set_cp_mode(int role, int mode) __weak;
extern int platform_class_wireless_set_fod_params(int role, int params) __weak;
extern int platform_class_wireless_set_vout(int role, int mv) __weak;
extern int platform_class_wireless_switch_bridge(int role, int mode) __weak;
extern int platform_fg_ops_get_batt_cell_info(int role, const char **name) __weak;
extern int platform_fg_ops_get_curr(int idx, int *curr) __weak;
extern int platform_fg_ops_get_device_name(int role, const char **name) __weak;
extern int platform_fg_ops_get_temp(int idx, int *temp) __weak;
extern int platform_fg_ops_get_volt(int idx, int *volt) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_cyclecount(int *count) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_is_init_ok(void) __weak;
extern int strategy_class_fg_ops_is_vacc2_ok(void) __weak;
extern int strategy_class_fg_ops_is_vacc_ok(void) __weak;
extern int strategy_class_fg_set_fastcharge(int en) __weak;
extern int strategy_class_wireless_op_get_rx_iout_limit(int *val) __weak;
extern int strategy_class_wireless_ops_get_adapter_charger_mode(int *mode) __weak;
extern int strategy_class_wireless_ops_get_adapter_power(int *power) __weak;
extern int strategy_class_wireless_ops_set_parallel_charge(bool en) __weak;

struct qw_vstep {
	int ratio;
	int ibat_gap;
	int step;
};

struct qw_cp_ovp_spec {
	int min_cc;
	int max_cc;
	int vterm_diff;
	int soc_limit;
};

struct qw_cp_ovp_spec_pdc {
	int min_cc;
	int max_cc;
	int vterm_diff_limit;
	int soc_limit_l;
	int soc_limit_h;
};

struct qw_pair {
	int first;
	int second;
};

struct qw_volt_ent {
	int volt;
	int cur_max;
	int cur_min;
};

struct qw_volt_para {
	int cnt;
	int *skip;
	struct qw_volt_ent *ent;
};

struct qw_temp_para {
	int temp_low;
	int temp_high;
	int hys_low;
	int hys_high;
	int max_cur;
	struct qw_volt_para volt;
	struct qw_volt_para ffc_volt;
};

struct qw_temp_tbl {
	int cnt;
	struct qw_temp_para *para;
};

struct qw_baa_hdr {
	int type;
	int ffc;
	int idx;
	int temp_low;
	int temp_high;
	int size;
	struct qw_volt_ent ent[];
};

struct wireless_quick_charge_info {
	struct device *dev;
	struct mca_votable *input_votable;
	struct mca_votable *chg_en_votable;
	struct mca_votable *fcc_votable;
	struct mca_votable *chg_disable_votable;
	struct mca_votable *single_chg_cur_votable;
	struct mca_votable *multi_chg_cur_votable;
	union {
		struct delayed_work monitor_work;
		u8 monitor_work_space[104];
	};
	union {
		struct delayed_work ovp_monitor_work;
		u8 ovp_monitor_work_space[104];
	};
	struct mca_votable *vterm_votable;
	struct mca_votable *iterm_votable;
	struct mca_votable *input_suspend_votable;
	struct mca_votable *div1_single_votable;
	struct mca_votable *div1_multi_votable;
	struct mca_votable *div2_single_votable;
	struct mca_votable *div2_multi_votable;
	struct mca_votable *div4_single_votable;
	struct mca_votable *div4_multi_votable;
	int batt_type;
	int cp_type;
	int min_vbat;
	int max_vbat;
	int exit_fcc[QW_DIV_NUM];
	int recharge_vbat;
	int die_temp_max;
	int adp_temp_max;
	int div_delta_ibat[QW_DIV_NUM];
	int div_single_curr[QW_DIV_NUM];
	int div_max_curr[QW_DIV_NUM];
	int multi_ibus_th[QW_DIV_NUM];
	int ibus_inc_hys[QW_DIV_NUM];
	int ibus_dec_hys[QW_DIV_NUM];
	int support_cp_num_switch;
	int single_cp;
	int try_single_cp_fcc;
	int support_mode;
	int has_global_batt_para;
	int rx_die_temp_thre;
	int rx_high_die_temp_fcc;
	int support_hall;
	int max_rx_vout;
	bool support_base_flip;
	struct qw_vstep vstep[QW_VSTEP_MAX];
	struct qw_cp_ovp_spec cp_ovp_spec[QW_CP_OVP_SPEC_MAX];
	struct qw_cp_ovp_spec_pdc cp_ovp_spec_pdc[QW_CP_OVP_SPEC_MAX];
	struct qw_temp_tbl batt_para[2][2];
	int smartchg_delta_fv;
	int smartchg_delta_ichg;
	bool support_pdc;
	int need_trans_div2;
	int pre_enable_pmic;
	int ucp_enabled;
	int pdc_icl[QW_DIV_NUM];
	int pdc_fcc_h_hys;
	int pdc_fcc_l_hys;
	int pdc_exit_th;
	int pdc_cp_ibus_min;
	int pdc_state;
	int pdc_enter_cnt;
	struct qw_pair pdc_enter[QW_PDC_ENTER_MAX];
	int online;

	struct_group(run,
		int charge_flag;
		int temp_dir;
		int total_err;
		int ibus_err[3];
		int work_mode;
		int cp_mode;
		int cp_role;
		int adapter_mode;
		int div_ratio;
		int delta_ibat;
		int single_curr;
		int max_curr;
		int req_volt;
		int req_curr;
		int multi_ibus_th_cur;
		int ibus_inc_hys_cur;
		int ibus_dec_hys_cur;
		int temp_max_cur;
		u8 pad_1280[4];
		int vbat[2];
		int vcell[2];
		int ibat[2];
		int cell_ibat[2];
		int ibat_ma;
		int vbus;
		int total_ibus;
		int cp_total_ibus;
		int temp_idx;
		u8 pad_1336[4];
		int cur_stage[2];
		int parall_stage[2];
		int ffc_flag;
		int qc_enable;
		int soc;
		int sw_qc_ichg;
		int sw_thermal_ichg;
		int running;
		bool otg_present;
		int debug_fcc;
		int sw_cv_cur;
		int pmic_dynamic_cur;
		int normal_vterm;
		int ovp_cnt;
		int decrease_sum;
		int icl_limit;
		int delta_volt;
		int icl_target;
		int icl;
		int rx_iout_limit;
		int magnet_limit;
		int monitor_interval;
		int cp_vendor;
		int need_div2;
		int pdc_entry_icl;
		int pdc_vbat_diff;
		int pdc_temp_fcc;
		int pdc_temp_cur_max;
		int bat_ovp_count;
		u8 pad_1464[4];
		int reduce_cp_vol;
		int pdc_reduce_fcc_cnt;
		int pmic_taper;
		bool pdc_vbat_over;
		int exit_fcc_cur;
		int adapter_power;
		u8 pad_1492[4];
		struct qw_volt_para *volt_para[2];
		struct qw_volt_para *parall_volt_para[2];
	);
	int force_stop;
	int batt_auth;
	int ev55;
	int tune_retry;
	bool charge_abnormal;
	bool soc_limit;
	int audio_phone_sts;
	int camera_sts;
	int thermal_phone_flag;
	bool otg_wls_mutex;
};

static_assert(sizeof(struct wireless_quick_charge_info) == 1568);
static_assert(offsetof(struct wireless_quick_charge_info, input_votable) == 8);
static_assert(offsetof(struct wireless_quick_charge_info, chg_disable_votable) == 32);
static_assert(offsetof(struct wireless_quick_charge_info, multi_chg_cur_votable) == 48);
static_assert(offsetof(struct wireless_quick_charge_info, monitor_work) == 56);
static_assert(offsetof(struct wireless_quick_charge_info, ovp_monitor_work) == 160);
static_assert(offsetof(struct wireless_quick_charge_info, vterm_votable) == 264);
static_assert(offsetof(struct wireless_quick_charge_info, input_suspend_votable) == 280);
static_assert(offsetof(struct wireless_quick_charge_info, div1_single_votable) == 288);
static_assert(offsetof(struct wireless_quick_charge_info, div4_multi_votable) == 328);
static_assert(offsetof(struct wireless_quick_charge_info, batt_type) == 336);
static_assert(offsetof(struct wireless_quick_charge_info, exit_fcc) == 352);
static_assert(offsetof(struct wireless_quick_charge_info, recharge_vbat) == 364);
static_assert(offsetof(struct wireless_quick_charge_info, div_delta_ibat) == 376);
static_assert(offsetof(struct wireless_quick_charge_info, div_max_curr) == 400);
static_assert(offsetof(struct wireless_quick_charge_info, ibus_dec_hys) == 436);
static_assert(offsetof(struct wireless_quick_charge_info, support_cp_num_switch) == 448);
static_assert(offsetof(struct wireless_quick_charge_info, support_mode) == 460);
static_assert(offsetof(struct wireless_quick_charge_info, support_hall) == 476);
static_assert(offsetof(struct wireless_quick_charge_info, support_base_flip) == 484);
static_assert(offsetof(struct wireless_quick_charge_info, vstep) == 488);
static_assert(offsetof(struct wireless_quick_charge_info, cp_ovp_spec) == 680);
static_assert(offsetof(struct wireless_quick_charge_info, cp_ovp_spec_pdc) == 840);
static_assert(offsetof(struct wireless_quick_charge_info, batt_para) == 1040);
static_assert(offsetof(struct wireless_quick_charge_info, smartchg_delta_fv) == 1104);
static_assert(offsetof(struct wireless_quick_charge_info, support_pdc) == 1112);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_icl) == 1128);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_exit_th) == 1148);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_state) == 1156);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_enter) == 1164);
static_assert(offsetof(struct wireless_quick_charge_info, online) == 1196);
static_assert(offsetof(struct wireless_quick_charge_info, charge_flag) == 1200);
static_assert(offsetof(struct wireless_quick_charge_info, ibus_err) == 1212);
static_assert(offsetof(struct wireless_quick_charge_info, work_mode) == 1224);
static_assert(offsetof(struct wireless_quick_charge_info, cp_role) == 1232);
static_assert(offsetof(struct wireless_quick_charge_info, div_ratio) == 1240);
static_assert(offsetof(struct wireless_quick_charge_info, req_volt) == 1256);
static_assert(offsetof(struct wireless_quick_charge_info, multi_ibus_th_cur) == 1264);
static_assert(offsetof(struct wireless_quick_charge_info, temp_max_cur) == 1276);
static_assert(offsetof(struct wireless_quick_charge_info, vbat) == 1284);
static_assert(offsetof(struct wireless_quick_charge_info, vcell) == 1292);
static_assert(offsetof(struct wireless_quick_charge_info, ibat) == 1300);
static_assert(offsetof(struct wireless_quick_charge_info, cell_ibat) == 1308);
static_assert(offsetof(struct wireless_quick_charge_info, ibat_ma) == 1316);
static_assert(offsetof(struct wireless_quick_charge_info, cp_total_ibus) == 1328);
static_assert(offsetof(struct wireless_quick_charge_info, temp_idx) == 1332);
static_assert(offsetof(struct wireless_quick_charge_info, cur_stage) == 1340);
static_assert(offsetof(struct wireless_quick_charge_info, parall_stage) == 1348);
static_assert(offsetof(struct wireless_quick_charge_info, ffc_flag) == 1356);
static_assert(offsetof(struct wireless_quick_charge_info, sw_qc_ichg) == 1368);
static_assert(offsetof(struct wireless_quick_charge_info, running) == 1376);
static_assert(offsetof(struct wireless_quick_charge_info, otg_present) == 1380);
static_assert(offsetof(struct wireless_quick_charge_info, sw_cv_cur) == 1388);
static_assert(offsetof(struct wireless_quick_charge_info, normal_vterm) == 1396);
static_assert(offsetof(struct wireless_quick_charge_info, decrease_sum) == 1404);
static_assert(offsetof(struct wireless_quick_charge_info, icl_limit) == 1408);
static_assert(offsetof(struct wireless_quick_charge_info, icl) == 1420);
static_assert(offsetof(struct wireless_quick_charge_info, magnet_limit) == 1428);
static_assert(offsetof(struct wireless_quick_charge_info, cp_vendor) == 1436);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_entry_icl) == 1444);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_temp_fcc) == 1452);
static_assert(offsetof(struct wireless_quick_charge_info, bat_ovp_count) == 1460);
static_assert(offsetof(struct wireless_quick_charge_info, reduce_cp_vol) == 1468);
static_assert(offsetof(struct wireless_quick_charge_info, pmic_taper) == 1476);
static_assert(offsetof(struct wireless_quick_charge_info, pdc_vbat_over) == 1480);
static_assert(offsetof(struct wireless_quick_charge_info, exit_fcc_cur) == 1484);
static_assert(offsetof(struct wireless_quick_charge_info, adapter_power) == 1488);
static_assert(offsetof(struct wireless_quick_charge_info, volt_para) == 1496);
static_assert(offsetof(struct wireless_quick_charge_info, parall_volt_para) == 1512);
static_assert(offsetof(struct wireless_quick_charge_info, force_stop) == 1528);
static_assert(offsetof(struct wireless_quick_charge_info, ev55) == 1536);
static_assert(offsetof(struct wireless_quick_charge_info, tune_retry) == 1540);
static_assert(offsetof(struct wireless_quick_charge_info, charge_abnormal) == 1544);
static_assert(offsetof(struct wireless_quick_charge_info, soc_limit) == 1545);
static_assert(offsetof(struct wireless_quick_charge_info, audio_phone_sts) == 1548);
static_assert(offsetof(struct wireless_quick_charge_info, thermal_phone_flag) == 1556);
static_assert(offsetof(struct wireless_quick_charge_info, otg_wls_mutex) == 1560);

static int mca_wireless_quick_charge_vout_setting(struct wireless_quick_charge_info *info,
						  int vout)
{
	if (info->magnet_limit && info->audio_phone_sts && info->support_hall) {
		mca_log_info("magnet tx work around, not set vout, magnet limit = %d, audio_phone_sts = %d",
			     info->magnet_limit, info->audio_phone_sts);
		return 0;
	}

	return platform_class_wireless_set_vout(0, vout);
}

static void mca_wireless_quick_charge_icl_setting(struct wireless_quick_charge_info *info, bool en,
						  int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	if (info->magnet_limit && info->audio_phone_sts && info->support_hall)
		mca_log_info("magnet tx work around, not set icl, magnet limit = %d, audio_phone_sts = %d",
			     info->magnet_limit, info->audio_phone_sts);
	else
		mca_vote(info->input_votable, "wireless_qc", en, ma);
}

static void
mca_wireless_quick_charge_switch_bridge_icl_setting(struct wireless_quick_charge_info *info,
						    bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->input_votable, "qc_sw_bridge", en, ma);
}

/* sleeps in 10 ms slices and gives up as soon as quick charging may no longer run */
static int mca_wireless_quick_charge_msleep(unsigned int ms,
					    struct wireless_quick_charge_info *info)
{
	unsigned int i;

	for (i = 0; i < ms / 10; i++) {
		if (!info->online || info->force_stop ||
		    (info->magnet_limit && info->audio_phone_sts && info->support_hall))
			return -1;
		usleep_range(9900, 11000);
	}

	return 0;
}

static void mca_wireless_quick_change_bridge(struct wireless_quick_charge_info *info, int mode)
{
	int vout = 0, iout = 0, i;
	u8 brg_status = 0;

	mca_log_err("bridge_sw mode %d\n", mode);
	if (!info->support_base_flip)
		return;

	platform_class_wireless_get_rx_brg_status(0, &brg_status);
	if (brg_status != mode) {
		mca_log_err("bridge_sw no need switch, mode %d,  brg_status %d\n", mode,
			    brg_status);
		return;
	}

	mca_log_err("bridge_sw brg_status %d\n", mode);
	mca_wireless_quick_charge_vout_setting(info,
					       mode ? QW_BRIDGE_VOUT_FULL : QW_BRIDGE_VOUT_HALF);
	mca_wireless_quick_charge_switch_bridge_icl_setting(info, true, 300);
	for (i = 0; i < 15; i++) {
		msleep(200);
		platform_class_wireless_get_vout(0, &vout);
		platform_class_wireless_get_iout(0, &iout);
		mca_log_err("bridge_sw is waiting, rx_vout %d, rx_iout %d \n", vout, iout);
		if ((mode && vout >= 9500 && iout <= 400) ||
		    (!mode && vout <= 6500 && iout <= 400)) {
			platform_class_wireless_switch_bridge(0, mode);
			msleep(20);
			platform_class_wireless_get_rx_brg_status(0, &brg_status);
			break;
		}
	}
	mca_wireless_quick_charge_switch_bridge_icl_setting(info, false, 0);
	mca_log_err("bridge_sw switch_bridge end, brg_status is %d\n", brg_status);
}

static int mca_wireless_quick_charge_jump_stage(int stage, struct qw_volt_para *vp)
{
	if (!vp->skip)
		return stage;
	if (stage >= 2 * vp->cnt)
		return stage - 1;
	if (vp->skip[stage])
		return mca_wireless_quick_charge_jump_stage(stage + 1, vp);

	return stage;
}

static void mca_wireless_quick_charge_update_vbat(struct wireless_quick_charge_info *info)
{
	if (strategy_class_fg_ops_get_voltage(&info->vbat[0]))
		return;
	if (platform_fg_ops_get_volt(0, &info->vcell[0]))
		return;
	if (info->batt_type >= 1)
		platform_fg_ops_get_volt(1, &info->vcell[1]);
}

static void mca_wireless_quick_charge_update_ibat(struct wireless_quick_charge_info *info)
{
	if (strategy_class_fg_ops_get_current(&info->ibat[0]))
		return;
	if (platform_fg_ops_get_curr(0, &info->cell_ibat[0]))
		return;
	if (info->batt_type >= 1 && platform_fg_ops_get_curr(1, &info->cell_ibat[1]))
		return;

	info->ibat[0] = -info->ibat[0] / 1000;
	info->cell_ibat[0] = -info->cell_ibat[0] / 1000;
	info->cell_ibat[1] = -info->cell_ibat[1] / 1000;
	info->ibat_ma = info->ibat[0];
}

static int mca_wireless_quick_charge_update_ibus(struct wireless_quick_charge_info *info)
{
	int ibus[3] = { 0 }, buck_ibus = 0, role = info->cp_role;

	if (role == CP_BOTH) {
		if (platform_class_cp_get_bus_current(CP_MASTER, &ibus[0])) {
			info->ibus_err[CP_MASTER]++;
			return -1;
		}
		if (platform_class_cp_get_bus_current(CP_SLAVE, &ibus[1])) {
			info->ibus_err[CP_SLAVE]++;
			return -1;
		}
	} else if (platform_class_cp_get_bus_current(role, &ibus[role])) {
		info->ibus_err[role]++;
		return -1;
	}

	info->cp_total_ibus = ibus[0] + ibus[1];
	info->total_ibus = info->cp_total_ibus;
	if (info->support_pdc) {
		if (platform_class_buckchg_ops_get_bus_curr(0, &buck_ibus)) {
			mca_log_err("get buck ibus failed!\n");
			return -1;
		}
		info->total_ibus += buck_ibus / 1000;
	}
	mca_log_info("ibus:%d %d, ibus_buck:%d\n", ibus[0], ibus[1], buck_ibus);

	return 0;
}

static void mca_wireless_quick_charge_update_vbus(struct wireless_quick_charge_info *info)
{
	int vbus = 0;

	if (platform_class_cp_get_bus_voltage(CP_MASTER, &vbus)) {
		info->ibus_err[CP_MASTER]++;
		return;
	}
	mca_log_info("vbus %d\n", vbus);
	info->vbus = vbus;
}

static void mca_wireless_quick_charge_update_vbat_diff(struct wireless_quick_charge_info *info)
{
	int cycle = 0, i;

	strategy_class_fg_ops_get_cyclecount(&cycle);
	for (i = 0; i < info->pdc_enter_cnt; i++) {
		if (cycle <= info->pdc_enter[i].first) {
			info->pdc_vbat_diff = info->pdc_enter[i].second;
			mca_log_info("pdc_vbat_diff: %d\n", info->pdc_vbat_diff);
			break;
		}
	}
}

static int mca_wireless_quick_get_parallel_volt_para(struct wireless_quick_charge_info *info,
						     int cell)
{
	struct qw_temp_tbl *tbl = &info->batt_para[1][cell];
	struct qw_temp_para *para;
	int temp = 0, ret, i;

	ret = platform_fg_ops_get_temp(cell, &temp);
	if (ret)
		mca_log_err("get flip batt temp fail\n");
	temp /= 10;
	mca_log_info("fg[%d]_temp = %d\n", cell, temp);

	for (i = 0; i < tbl->cnt; i++) {
		if (temp >= tbl->para[i].temp_low && temp < tbl->para[i].temp_high)
			break;
	}
	if (i >= tbl->cnt) {
		mca_log_err("no volt para\n");
		return -1;
	}

	para = &tbl->para[i];
	if (para->ffc_volt.cnt) {
		mca_log_info("select ffc volt para\n");
		info->parall_volt_para[cell] = &para->ffc_volt;
	} else if (para->volt.cnt) {
		mca_log_info("select normal volt para\n");
		info->parall_volt_para[cell] = &para->volt;
	} else {
		mca_log_err("no volt para\n");
		return -1;
	}

	return ret;
}

static int mca_wireless_quick_charge_find_stage(struct wireless_quick_charge_info *info,
						struct qw_volt_para *vp, int vbat, int ibat,
						int delta_fv, int prev_stage)
{
	int k = vp->cnt, s = 2 * vp->cnt, max_volt, min_curr;

	while (k >= 1) {
		max_volt = vp->ent[k - 1].volt;
		if (k == vp->cnt)
			max_volt -= delta_fv;
		min_curr = vp->ent[k - 1].cur_min;
		if (vbat >= max_volt)
			return ibat <= min_curr ? s : s - 1;
		mca_log_info("cc_max_volatge %d cv_min_current %d stage %d", max_volt, min_curr,
			     prev_stage);
		k--;
		s -= 2;
	}

	return 0;
}

static void mca_wireless_quick_charge_select_stage(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp;
	int i, stage = 0, fc;

	for (i = 0; i < 2; i++) {
		vp = info->volt_para[i];
		if (!vp)
			break;
		stage = mca_wireless_quick_charge_find_stage(info, vp, info->vbat[i], info->ibat[i],
							     info->smartchg_delta_fv +
							     info->reduce_cp_vol, stage);
		stage = mca_wireless_quick_charge_jump_stage(stage, vp);
		fc = strategy_class_fg_get_fastcharge();
		if (stage > info->cur_stage[i] || fc != info->ffc_flag)
			info->cur_stage[i] = stage;
	}

	if (!info->support_base_flip)
		return;

	mca_log_info("get base and flip stage for ocp");
	for (i = 0; i < 2; i++) {
		vp = info->parall_volt_para[i];
		stage = mca_wireless_quick_charge_find_stage(info, vp, info->vcell[i],
							     info->cell_ibat[i],
							     info->smartchg_delta_fv, stage);
		stage = mca_wireless_quick_charge_jump_stage(stage, vp);
		fc = strategy_class_fg_get_fastcharge();
		if (stage > info->parall_stage[i] || fc != info->ffc_flag)
			info->parall_stage[i] = stage;
		mca_log_err("parall_cur_stage[%d] %d", i, info->parall_stage[i]);
	}
}

static int mca_wireless_quick_charge_can_tbat_do_charge(struct wireless_quick_charge_info *info,
							bool start)
{
	struct qw_temp_tbl *tbl = &info->batt_para[0][0];
	struct qw_temp_para *para;
	struct qw_volt_para *vp;
	int temp = 0, ret, i, old;

	ret = strategy_class_fg_ops_get_temperature(&temp);
	if (ret) {
		mca_log_err("get %d batt temp fail\n", 0);
		return ret;
	}

	temp /= 10;
	mca_log_info("temp=%d\n", temp);
	for (i = 0; i < tbl->cnt; i++) {
		if (temp >= tbl->para[i].temp_low && temp < tbl->para[i].temp_high)
			break;
	}
	if (i >= tbl->cnt) {
		mca_log_err("%d can not find temp_para\n", 0);
		return -1;
	}

	para = &tbl->para[i];
	mca_log_info("temp_para_index new %d, old %d\n", i, info->temp_idx);
	if (!para->max_cur) {
		mca_log_info("%d temp is out of range\n", 0);
		if (!start) {
			old = info->temp_idx;
			if (old < i)
				info->temp_dir = QW_TEMP_DIR_UP;
			if (old > i)
				info->temp_dir = QW_TEMP_DIR_DOWN;
		}
		return -1;
	}

	if (start) {
		if (info->temp_dir == QW_TEMP_DIR_UP) {
			if (temp > para->temp_high - para->hys_high) {
				mca_log_info("hys high not satisfied\n");
				return -1;
			}
		} else if (info->temp_dir == QW_TEMP_DIR_DOWN) {
			if (temp < para->hys_low + para->temp_low) {
				mca_log_info("hys high not satisfied\n");
				return -1;
			}
		}
		info->temp_dir = QW_TEMP_DIR_NONE;
	} else {
		old = info->temp_idx;
		if (old == i || !info->temp_max_cur ||
		    (old < i && temp < para->hys_low + para->temp_low))
			return 0;
	}

	info->temp_idx = i;
	info->temp_max_cur = para->max_cur;
	mca_log_info("temp_para_index=%d, max_cur=%d\n", i, para->max_cur);
	if (para->ffc_volt.cnt) {
		mca_log_info("select ffc volt para\n");
		info->ffc_flag = 1;
		vp = &para->ffc_volt;
	} else if (para->volt.cnt) {
		mca_log_info("select normal volt para\n");
		info->ffc_flag = 0;
		vp = &para->volt;
	} else {
		mca_log_info("no volt para\n");
		info->ffc_flag = 0;
		return -1;
	}

	info->volt_para[0] = vp;
	mca_strategy_func_get_status(7, 15, &info->normal_vterm);
	mca_log_info("temp_para_index=%d, max_cur=%d, normal_vterm=%d\n", i, para->max_cur,
		     info->normal_vterm);

	return 0;
}

static int mca_wireless_quick_charger_get_base_limit_cur(struct wireless_quick_charge_info *info,
							 int cur_max)
{
	static int over_curr_count;
	static bool run_sw_ocp;
	struct qw_volt_para *vp = info->parall_volt_para[0];
	int stage = info->parall_stage[0], base_ibat = info->cell_ibat[0];
	int base_cur_max = vp->ent[stage / 2].cur_max, final_cur;

	if (base_ibat >= base_cur_max)
		over_curr_count++;

	if (cur_max && over_curr_count > 3) {
		over_curr_count = 0;
		final_cur = cur_max - 100;
		run_sw_ocp = true;
	} else if (base_ibat < base_cur_max - 500 && run_sw_ocp) {
		final_cur = 0;
		run_sw_ocp = false;
	} else {
		final_cur = cur_max;
	}

	mca_log_err("runSwOcp:%d cur_base_stage:%d base_ibat:%d base_cur_max:%d over_curr_count:%d cur_max:%d final_cur:%d\n",
		    run_sw_ocp, stage, base_ibat, base_cur_max, over_curr_count, cur_max,
		    final_cur);

	return final_cur;
}

static void mca_wireless_quick_charger_set_flip_cur(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp = info->parall_volt_para[1];
	int stage = info->parall_stage[1], flip_curr_max;

	if (!vp->ent)
		return;

	flip_curr_max = vp->ent[stage / 2].cur_max;
	platform_class_loadsw_set_ibat_limit(0, flip_curr_max);
	mca_log_err("flip_curr_max %d, cur_stage %d, ibat_slave %d\n", flip_curr_max, stage,
		    info->cell_ibat[1]);
}

static int mca_wireless_quick_charge_select_max_ibat(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int delta_cur = info->smartchg_delta_ichg, tx_max = info->adapter_power;
	int stage_max = vp->ent[info->cur_stage[0] / 2].cur_max;
	int cur_max, channel_cur, base_cur, die_temp = 0;

	mca_log_err("cur_max:[a] %d delta_cur %d\n", 0, delta_cur);
	if (info->debug_fcc >= 1 && info->debug_fcc <= tx_max) {
		mca_log_err("wls debug fcc = %d\n", info->debug_fcc);
		return info->debug_fcc;
	}

	if (stage_max - info->decrease_sum >= info->exit_fcc_cur)
		cur_max = stage_max - info->decrease_sum;
	else
		cur_max = info->exit_fcc_cur + 100;

	if (info->work_mode == 2) {
		platform_class_wireless_get_temp(0, &die_temp);
		if (die_temp >= info->rx_die_temp_thre && info->rx_high_die_temp_fcc) {
			mca_log_err("die temp too high(%d >= %d), limit to %dmA\n", die_temp,
				    info->rx_die_temp_thre, info->rx_high_die_temp_fcc);
			info->single_curr = min(info->single_curr, info->rx_high_die_temp_fcc);
			info->max_curr = min(info->max_curr, info->rx_high_die_temp_fcc);
		}
	}

	if (info->ev55)
		cur_max = 8 * cur_max / 10;
	else
		cur_max -= delta_cur;
	channel_cur = info->cp_role == CP_BOTH ? info->max_curr : info->single_curr;
	mca_log_info("cur_max:[b]: %d\n", cur_max);

	if (info->sw_cv_cur)
		cur_max = min(cur_max, info->sw_cv_cur);
	if (info->sw_thermal_ichg)
		cur_max = min(cur_max, info->sw_thermal_ichg);
	if (info->pmic_dynamic_cur)
		cur_max = min(cur_max, info->pmic_dynamic_cur);
	mca_log_info("cur_max:[c]: %d\n", cur_max);

	cur_max = min(cur_max, channel_cur);
	cur_max = min(cur_max, info->temp_max_cur);
	cur_max = min(cur_max, tx_max);
	cur_max = min(cur_max, info->sw_qc_ichg);

	if (info->support_base_flip) {
		if (info->parall_volt_para[0]->ent) {
			base_cur = mca_wireless_quick_charger_get_base_limit_cur(info, cur_max);
			if (base_cur)
				cur_max = min(cur_max, base_cur);
		}
		mca_wireless_quick_charger_set_flip_cur(info);
		mca_log_info("support_base_flip:[]: %d\n", info->support_base_flip);
	}

	mca_log_err("[channel_cur:%d], [temp_max_cur:%d], [tx_adapter_max:%d], [sw_qc_ichg:%d],[sw_thermal_ichg:%d]\n",
		    channel_cur, info->temp_max_cur, tx_max, info->sw_qc_ichg,
		    info->sw_thermal_ichg);
	mca_log_err("cur_max:[Final]: %d\n", cur_max);

	return cur_max;
}

static int mca_wireless_quick_charge_check_condition(struct wireless_quick_charge_info *info)
{
	mca_strategy_func_get_status(2, 8, &info->magnet_limit);
	if (!info->force_stop && !info->charge_abnormal && info->online && info->batt_auth &&
	    info->qc_enable && info->support_mode &&
	    !(info->magnet_limit && info->audio_phone_sts && info->support_hall))
		return 0;

	mca_log_info("[online:%d],[force_stop:%d],[phone_flag:%d],[batt_auth:%d],[qc_enable:%d],[support_mode:%d],[charge_abnormal:%d]\n",
		     info->online, info->force_stop, info->thermal_phone_flag, info->batt_auth,
		     info->qc_enable, info->support_mode, info->charge_abnormal);

	return -1;
}

static void
mca_wireless_quick_disable_pmic_dynamic_charging(struct wireless_quick_charge_info *info)
{
	mca_log_info("disable pmic dynamic charging! cp_total_ibus: %d\n", info->cp_total_ibus);
	platform_class_cp_enable_busucp(CP_MASTER, true);
	platform_class_cp_enable_busucp(CP_SLAVE, true);
	info->pdc_temp_fcc = 0;
	info->pdc_temp_cur_max = 0;
	info->pdc_state = QW_PDC_NONE;
	info->pre_enable_pmic = 0;
	info->ucp_enabled = 0;
	info->pmic_dynamic_cur = 0;
	info->reduce_cp_vol = 0;
	info->pdc_reduce_fcc_cnt = 0;
	info->pmic_taper = 0;
	info->pdc_vbat_over = false;
	mca_vote_override(info->vterm_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->iterm_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->input_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->fcc_votable, "pmic_dynamic", false, 0);
}

static void mca_wireless_quick_charge_stop_charging(struct wireless_quick_charge_info *info)
{
	int present = 0, chg_status = 7, temp = 0, cp_vbat = 0, cp_mode = 0, fastcharge;
	int power, icl, ma;

	fastcharge = strategy_class_fg_get_fastcharge();
	info->running = 0;
	info->sw_cv_cur = 0;
	info->ffc_flag = 0;
	info->single_cp = 0;
	if (info->support_pdc) {
		platform_class_buckchg_ops_set_iterm_enable(0, true);
		platform_class_cp_set_adjustadble_timeout(CP_MASTER, 40);
		platform_class_cp_set_adjustadble_timeout(CP_SLAVE, 40);
	}

	platform_class_cp_get_battery_voltage(info->cp_role, &cp_vbat);
	platform_class_cp_get_mode(CP_MASTER, &cp_mode);
	if (!(cp_mode & 4)) {
		platform_class_cp_set_charging_enable(CP_MASTER, false);
		platform_class_cp_set_charging_enable(CP_SLAVE, false);
	}
	strategy_class_wireless_ops_set_parallel_charge(false);

	platform_class_wireless_is_present(0, &present);
	if (present) {
		mca_wireless_quick_change_bridge(info, 0);
		mca_wireless_quick_charge_vout_setting(info, QW_STOP_VOUT);
		msleep(200);
		if (info->thermal_phone_flag && cp_vbat) {
			/* step the input limit up to the power the charge pump drew at 11 V */
			power = (mca_get_effective_result(info->fcc_votable) + 500) * cp_vbat;
			icl = power / 11000;
			if (power >= 4411000) {
				for (ma = 400; ma < icl; ma += 100) {
					mca_vote(info->input_votable, "thermal_phone", true, ma);
					msleep(100);
				}
			}
			mca_vote(info->input_votable, "thermal_phone", true, icl);
		}
	}

	if (info->otg_wls_mutex && info->otg_present) {
		mca_log_info("otg present, skip set cp mode\n");
	} else {
		platform_class_cp_set_mode(CP_MASTER, CP_MODE_BYPASS);
		platform_class_cp_set_batovp_th(CP_MASTER, 0);
		if (info->cp_type == 1) {
			platform_class_cp_set_mode(CP_SLAVE, CP_MODE_BYPASS);
			platform_class_cp_set_batovp_th(CP_SLAVE, 0);
		}
	}

	if (info->support_pdc)
		mca_wireless_quick_disable_pmic_dynamic_charging(info);

	mca_vote(info->input_votable, "wireless_qc", false, 0);
	platform_class_cp_enable_adc(CP_MASTER, false);
	platform_class_cp_enable_adc(CP_SLAVE, false);
	info->cur_stage[0] = 0;
	info->cur_stage[1] = 0;

	strategy_class_fg_ops_get_temperature(&temp);
	platform_class_buckchg_ops_get_chg_status(0, &chg_status);
	if (present && (chg_status & ~2) == BUCK_STS_TERMINATION) {
		mca_log_info("chgr_stat: %d, disable/enable pmic\n", chg_status);
		mca_vote(info->chg_en_votable, "quickchg", true, 0);
		msleep(200);
		mca_vote(info->chg_en_votable, "quickchg", true, 1);
	}

	if (info->charge_flag != QW_FLAG_DONE)
		info->charge_flag = QW_FLAG_IDLE;

	if (present && fastcharge) {
		mca_log_info("stop quick charge with vbat=%d, normal_vterm=%d, delta_fv=%d\n",
			     info->vbat[0], info->normal_vterm, info->smartchg_delta_fv);
		if (info->vbat[0] >= info->normal_vterm - info->smartchg_delta_fv)
			mca_vote(info->chg_en_votable, "wls_qc_done", true, 0);
	}
	mca_log_info("stop quick charge\n");
}

static void mca_wireless_quick_charge_exit_charging(struct wireless_quick_charge_info *info)
{
	cancel_delayed_work_sync(&info->monitor_work);
	mca_wireless_quick_charge_stop_charging(info);
	memset(&info->run, 0, sizeof(info->run));
}

static void mca_wireless_quick_charge_try2_single_path(struct wireless_quick_charge_info *info)
{
	int fcc, role;

	fcc = mca_get_effective_result(info->fcc_votable);
	if (mca_wireless_quick_charge_update_ibus(info))
		return;

	if (info->support_cp_num_switch) {
		mca_log_err("cgx curr_fcc %d, sw_single_cp_fcc %d\n", fcc, info->try_single_cp_fcc);
		if (fcc > info->try_single_cp_fcc)
			return;
		role = CP_MASTER;
		info->single_cp = 1;
	} else {
		if (info->total_ibus > info->multi_ibus_th_cur - info->ibus_dec_hys_cur)
			return;
		role = CP_SLAVE;
	}

	platform_class_cp_set_charging_enable(role, false);
	platform_class_cp_enable_adc(role, false);
	info->cp_role = info->support_cp_num_switch ? CP_SLAVE : CP_MASTER;
}

static void mca_wireless_quick_charge_change_path(struct wireless_quick_charge_info *info)
{
	int role, ibus;

	if (info->cp_type != 1 || info->single_cp)
		return;

	if (info->cp_role == CP_BOTH) {
		mca_wireless_quick_charge_try2_single_path(info);
		return;
	}

	if (mca_wireless_quick_charge_update_ibus(info))
		return;

	ibus = info->total_ibus;
	if (ibus < info->multi_ibus_th_cur + info->ibus_inc_hys_cur)
		return;

	role = info->cp_role == CP_MASTER;
	if (info->ibus_err[role] >= QW_IBUS_ERR_MAX)
		return;

	platform_class_cp_enable_adc(role, true);
	platform_class_cp_set_charging_enable(role, true);
	if (mca_wireless_quick_charge_msleep(500, info))
		return;

	if (platform_class_cp_get_bus_current(role, &ibus)) {
		info->ibus_err[role]++;
		platform_class_cp_set_charging_enable(role, false);
	} else if (ibus >= 250) {
		info->cp_role = CP_BOTH;
	}
}

static int mca_wireless_quick_charge_get_vstep(struct wireless_quick_charge_info *info, int delta)
{
	int i, step;

	for (i = 0; i < QW_VSTEP_MAX; i++) {
		if (!info->vstep[i].ratio)
			break;
		if (info->vstep[i].ratio == info->div_ratio && info->vstep[i].ibat_gap <= delta) {
			step = 8 * info->vstep[i].step;
			if (step)
				return step;
			break;
		}
	}

	return 8;
}

static int mca_wireless_quick_charge_get_rising_vstep(struct wireless_quick_charge_info *info,
						      int delta)
{
	int vbat = 0, cycle = 0;

	if (strategy_class_fg_ops_get_voltage(&vbat) |
	    strategy_class_fg_ops_get_cyclecount(&cycle)) {
		mca_log_err("fail to get vbat/cycle count\n");
		return 0;
	}

	if (cycle >= 800 || (!info->support_pdc && vbat > info->normal_vterm - 100)) {
		mca_log_info("wls ovp_check: use 8mV vstep\n");
		return 8;
	}

	if (cycle < 300)
		return mca_wireless_quick_charge_get_vstep(info, delta);
	if (delta > 4000)
		return 50;
	if (delta > 3000)
		return 30;
	if (delta > 2000)
		return 20;

	return 8;
}

static void
mca_wireless_quick_charge_update_decrease_current(struct wireless_quick_charge_info *info)
{
	int vbat = 0, cycle = 0, step;

	if (strategy_class_fg_ops_get_voltage(&vbat) |
	    strategy_class_fg_ops_get_cyclecount(&cycle)) {
		mca_log_info("get vbat and cyclecount failed\n");
		return;
	}

	if (vbat <= info->normal_vterm - 20)
		return;

	if (cycle < 300)
		step = 0;
	else if (cycle < 800)
		step = 500;
	else
		step = 1000;
	info->decrease_sum += step;
	mca_log_info("ovp_check:vbat = %d, cycle_count= %d, voltage_diff = %d, decrease_sum = %d, current_step = %d\n",
		     vbat, cycle, info->normal_vterm - vbat, info->decrease_sum, step);
}

static int mca_wireless_quick_charge_select_min_vbatt_th(struct wireless_quick_charge_info *info,
							 int cur_max)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int stage = info->cur_stage[0] / 2, vbat_th = vp->ent[stage].volt, delta;

	if (stage == vp->cnt - 1) {
		mca_log_err("vbatt_th %d delta_fv %d\n", vbat_th, info->smartchg_delta_fv);
		vbat_th -= info->smartchg_delta_fv + info->reduce_cp_vol;
	}

	delta = info->ibat_ma - cur_max;
	if (delta > 1500) {
		vbat_th -= 5;
		mca_log_err("vbatt_th decline 5mv, vbat_th=%d\n", vbat_th);
	} else if (delta > 500) {
		vbat_th -= 2;
		mca_log_err("vbatt_th decline 2mv, vbat_th=%d\n", vbat_th);
	}

	return vbat_th;
}

static int mca_wireless_quick_charge_is_stage_over_voltage(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int ibat = info->ibat_ma, vbat = info->vbat[0], i;

	for (i = 0; i < vp->cnt - 1; i++) {
		if (ibat >= vp->ent[i].cur_min && ibat <= vp->ent[i].cur_max)
			break;
	}
	if (i >= vp->cnt - 1 || vbat <= vp->ent[i].volt)
		return 0;

	mca_log_err("stage charge voltage exceeded: %d > %d\n", vbat, vp->ent[i].volt);

	return vbat - vp->ent[i].volt;
}

static int ovp_th_round(int volt)
{
	return volt % 25 ? volt - volt % 25 + 25 : volt;
}

static void
mca_wireless_quick_charge_check_pmic_dynamic_chg(struct wireless_quick_charge_info *info,
						 int cur_max)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int vbat = info->vbat[0], ibat = info->ibat_ma, reduce = info->reduce_cp_vol;
	int last_volt = vp->ent[vp->cnt - 1].volt, jeita, exit_th, chg_status, cnt;

	jeita = mca_get_client_vote(info->vterm_votable, "jeita");
	exit_th = info->pdc_exit_th;
	chg_status = 0;
	mca_log_info("check pmic dynamic charging, curr_state:%d!\n", info->pdc_state);

	switch (info->pdc_state) {
	case QW_PDC_NONE:
		if (vbat <= jeita - info->pdc_vbat_diff)
			return;
		if (ibat <= info->pdc_fcc_h_hys) {
			mca_log_info("CP enter CV_mode, quit quickchg\n");
			info->pdc_state = QW_PDC_NORMAL_EXIT;
			mca_log_info("pmic dynamic charging exit!\n");
			return;
		}
		if (info->need_trans_div2 && info->div_ratio == 4) {
			mca_log_info("CP need trans to 2:1 mode, quit quickchg\n");
			info->need_div2 = 1;
			info->pdc_state = QW_PDC_EXIT;
			return;
		}
		platform_class_cp_enable_busucp(info->cp_role, false);
		mca_log_info("pmic dynamic charging NONE -> ENTRY!\n");
		mca_vote_override(info->vterm_votable, "pmic_dynamic", true, jeita);
		mca_vote_override(info->iterm_votable, "pmic_dynamic", true, 200);
		info->pdc_temp_fcc = 500;
		mca_vote_override(info->fcc_votable, "pmic_dynamic", true, 500);
		mca_vote_override(info->input_suspend_votable, "pmic_dynamic", true, 1);
		msleep(500);
		mca_vote_override(info->input_suspend_votable, "pmic_dynamic", false, 0);
		info->pdc_state = QW_PDC_ENTRY;
		info->pmic_dynamic_cur = ibat - info->pdc_fcc_h_hys;
		return;
	case QW_PDC_ENTRY:
		if (cur_max < ibat)
			return;
		mca_log_info("pmic dynamic charging ENTRY -> STEP_ADJUST_FCC!\n");
		mca_vote_override(info->input_votable, "pmic_dynamic", true, info->pdc_entry_icl);
		info->pdc_state = QW_PDC_STEP_ADJUST_FCC;
		break;
	case QW_PDC_STEP_ADJUST_FCC:
		if (info->pdc_temp_fcc < info->pdc_fcc_h_hys) {
			info->pdc_temp_fcc += 50;
			mca_log_info("pmic dynamic charging pdc_temp_fcc: %d\n",
				     info->pdc_temp_fcc);
			mca_vote_override(info->fcc_votable, "pmic_dynamic", true,
					  info->pdc_temp_fcc);
		} else if (info->pdc_temp_cur_max >= info->pdc_fcc_h_hys) {
			mca_log_info("pmic dynamic charging STEP_ADJUST_FCC -> PARALLEL!\n");
			mca_vote_override(info->fcc_votable, "pmic_dynamic", true,
					  info->pdc_fcc_h_hys);
			info->pmic_dynamic_cur = 0;
			info->pdc_state = QW_PDC_PARALLEL;
			break;
		}
		if (info->pdc_temp_cur_max < info->pdc_fcc_h_hys) {
			info->pdc_temp_cur_max += 200;
			mca_log_info("pmic dynamic charging pdc_temp_cur_max: %d\n",
				     info->pdc_temp_cur_max);
			info->pmic_dynamic_cur += info->pdc_temp_cur_max;
		}
		break;
	case QW_PDC_PARALLEL:
		mca_wireless_quick_charge_update_ibus(info);
		if (vbat < last_volt - reduce)
			break;
		if (ibat <= exit_th + 300 ? info->total_ibus <= info->pdc_cp_ibus_min :
		    info->cp_total_ibus > info->pdc_cp_ibus_min)
			break;
		mca_log_info("pmic dynamic charging PARALLEL -> NORMAL_EXIT!\n");
		info->pdc_state = QW_PDC_NORMAL_EXIT;
		break;
	case QW_PDC_NORMAL_EXIT:
	case QW_PDC_EXIT:
		mca_log_info("pmic dynamic charging exit!\n");
		return;
	default:
		break;
	}

	info->monitor_interval = 500;
	if (!info->ucp_enabled && info->cp_total_ibus > 300) {
		mca_log_info("enable ucp\n");
		platform_class_cp_enable_busucp(info->cp_role, true);
		info->ucp_enabled = 1;
	}

	platform_class_buckchg_ops_get_chg_status(0, &chg_status);
	mca_log_info("chg_status: %d\n", chg_status);
	if (chg_status == BUCK_STS_TERMINATION) {
		mca_log_err("pmic termination, total_err++, exit cp\n");
		info->pdc_state = QW_PDC_EXIT;
		info->total_err++;
	}

	if (chg_status != BUCK_STS_TAPER) {
		info->pmic_dynamic_cur = 0;
		info->pdc_reduce_fcc_cnt = 0;
		info->pmic_taper = 0;
		if (info->pdc_vbat_over) {
			info->pdc_vbat_over = false;
			info->reduce_cp_vol += 5;
		}
		mca_log_info("pmic not taper, pdc_reduced_cp_last_vol: %d\n", info->reduce_cp_vol);
		return;
	}

	info->pmic_taper = 1;
	if (!strategy_class_fg_ops_is_vacc2_ok()) {
		mca_log_info("vacc2 is calculating, return\n");
		return;
	}

	platform_class_buckchg_ops_set_iterm_enable(0, true);
	info->pdc_vbat_over = true;
	if (cur_max - ibat >= 500) {
		mca_log_info("pmic taper, delta ibat >= 500, increase cur_max right now\n");
		info->pmic_dynamic_cur = ibat;
	} else {
		cnt = info->pdc_reduce_fcc_cnt++;
		if (cnt >= 3) {
			mca_log_info("pmic taper, %dtimes, decrease cur_max\n", 3);
			info->pdc_reduce_fcc_cnt = 0;
			info->pmic_dynamic_cur = cur_max - 400;
		} else {
			mca_log_info("pmic taper, pdc_reduce_fcc_cnt: %d\n", cnt + 1);
		}
	}
	mca_log_info("pmic taper, pmic_dynamic_cur: %d\n", info->pmic_dynamic_cur);
}

static int mca_wireless_quick_charge_req_adp_volt(struct wireless_quick_charge_info *info,
						  int vstep)
{
	int vout = 0, ret;

	info->req_volt += vstep;
	mca_log_info("req adp volt=%d\n", info->req_volt);
	if (info->req_volt > info->max_rx_vout)
		info->req_volt = info->max_rx_vout;

	ret = mca_wireless_quick_charge_vout_setting(info, info->req_volt);
	if (ret)
		return ret;

	platform_class_wireless_get_vout_setted(0, &vout);
	info->req_volt = vout;

	return 0;
}

static int mca_wireless_quick_charge_regulation(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int stage = info->cur_stage[0], vbat = info->vbat[0], ibat = info->ibat_ma;
	int c_min = vp->ent[stage / 2].cur_min, last_volt = vp->ent[vp->cnt - 1].volt;
	int ibus, cur_max, vbat_th, th, delta, drop, vstep, over, rx_iout = 0, ret;
	bool pdc_active = false;

	if (mca_wireless_quick_charge_update_ibus(info)) {
		mca_log_err("regulation get ibus failed\n");
		return -1;
	}
	ibus = info->total_ibus;

	mca_wireless_quick_charge_update_decrease_current(info);
	cur_max = mca_wireless_quick_charge_select_max_ibat(info);
	if (cur_max <= info->exit_fcc_cur) {
		mca_log_info("fcc <= %dmA, stop quick charging, cur_max: %d\n", info->exit_fcc_cur,
			     cur_max);
		return 1;
	}

	vbat_th = mca_wireless_quick_charge_select_min_vbatt_th(info, cur_max);
	mca_log_info("cur_stage[%d]:vbat=%d,ibat=%d,vbat_th=%d,c_max=%d,c_min=%d,ibus=%d\n", stage,
		     vbat, ibat, vbat_th, cur_max, c_min, ibus);

	if (info->support_pdc) {
		th = ovp_th_round(last_volt + 20);
		mca_log_info("vbat_ovp_th: %d\n", th);
		ret = platform_class_cp_set_batovp_th(CP_MASTER, th);
		if (info->cp_role == CP_BOTH)
			ret |= platform_class_cp_set_batovp_th(CP_SLAVE, th);
		if (ret) {
			mca_log_err("set batovp_th failed\n");
			return -1;
		}
		pdc_active = (unsigned int)info->pdc_state > QW_PDC_ENTRY;
	}

	platform_class_wireless_get_iout(0, &rx_iout);
	delta = abs(cur_max - ibat);
	drop = mca_wireless_quick_charge_get_vstep(info, delta);
	vstep = mca_wireless_quick_charge_get_rising_vstep(info, delta);
	mca_log_info("dropping_vstep: %d, rising_vstep: %d, rx_iout: %d\n", drop, vstep, rx_iout);

	if (stage & 1) {
		if (ibat > cur_max - 50)
			vstep = -drop;
		else if (ibat > cur_max - info->delta_ibat)
			vstep = 0;
	} else if (rx_iout >= info->rx_iout_limit + 50) {
		vstep = -100;
	} else if ((pdc_active || rx_iout <= cur_max / info->div_ratio + 100) &&
		   ibat <= cur_max - 50) {
		th = cur_max - info->delta_ibat;
		if (ibat >= th && rx_iout >= th / info->div_ratio)
			vstep = 0;
	} else {
		vstep = -drop;
	}

	over = mca_wireless_quick_charge_is_stage_over_voltage(info);
	if (over > 0 && vstep >= -4 * over)
		vstep = -4 * over;

	if (info->support_pdc) {
		mca_wireless_quick_charge_check_pmic_dynamic_chg(info, cur_max);
		if (vstep > 0) {
			if (!strategy_class_fg_ops_is_vacc2_ok()) {
				mca_log_info("vacc2 not ok, final_vstep: %d => 0\n", vstep);
				vstep = 0;
			}
			if (info->pmic_taper) {
				mca_log_info("pmic is taper, final_vstep: %d => 0\n", vstep);
				vstep = 0;
			}
		}
	}

	mca_log_info("final_vstep: %d\n", vstep);
	if (!vstep) {
		mca_log_info("keep cur status\n");
		return 0;
	}

	ret = mca_wireless_quick_charge_req_adp_volt(info, vstep);
	if (ret) {
		mca_log_err("regulation req adp volt failed\n");
		return ret;
	}

	return 0;
}

static bool mca_wireless_quick_charge_is_charge_abnormal(struct wireless_quick_charge_info *info)
{
	bool master_en = false, slave_en = false, en = false;
	int role = info->cp_role;

	if (role == CP_BOTH) {
		/* both reads use the master charge pump */
		platform_class_cp_get_charging_enabled(CP_MASTER, &master_en);
		platform_class_cp_get_charging_enabled(CP_MASTER, &slave_en);
		if (master_en && slave_en)
			return false;
		mca_log_err("cp work abnormal, master %d slave %d\n", master_en, slave_en);
		info->total_err++;
		info->ibus_err[master_en ? CP_SLAVE : CP_MASTER]++;
		platform_class_cp_dump_register(CP_MASTER);
		platform_class_cp_dump_register(CP_SLAVE);
		return true;
	}

	platform_class_cp_get_charging_enabled(role, &en);
	if (en)
		return false;
	mca_log_err("cp work abnormal, role %d enbale %d\n", info->cp_role, en);
	platform_class_cp_dump_register(info->cp_role);
	info->total_err++;
	info->ibus_err[info->cp_role]++;

	return true;
}

static int mca_wireless_quick_charge_check_charge_done(struct wireless_quick_charge_info *info)
{
	static int taper_cnt;
	struct qw_volt_para *vp = info->volt_para[0];
	int reduce = info->reduce_cp_vol, delta_fv = info->smartchg_delta_fv;
	int last_volt = vp->ent[vp->cnt - 1].volt, last_min = vp->ent[vp->cnt - 1].cur_min;
	int cur_max, vbat, ibat, vbat_th, vterm_th, ibat_th, cycle = 0;
	bool pdc_cv = false;

	cur_max = mca_wireless_quick_charge_select_max_ibat(info);
	if (info->support_pdc)
		pdc_cv = info->pdc_state == QW_PDC_NORMAL_EXIT;
	if (cur_max <= info->exit_fcc_cur) {
		mca_log_info("fcc <= %dmA, stop quick charging, cur_max: %d\n", info->exit_fcc_cur,
			     cur_max);
		return -1;
	}

	vbat = info->vbat[0];
	ibat = info->ibat[0];
	vbat_th = last_volt - reduce;
	strategy_class_fg_ops_get_cyclecount(&cycle);
	vterm_th = vbat_th - delta_fv;
	if (cycle > 799)
		ibat_th = last_min + 500;
	else if (cycle > 399)
		ibat_th = last_min + 200;
	else
		ibat_th = last_min;

	if (vbat >= vterm_th &&
	    (ibat > ibat_th || cur_max > ibat_th + 200 || vbat > vterm_th + 5)) {
		info->sw_cv_cur = cur_max - 100;
		mca_log_info("vbat or ibat over thre, cur_max dec 100mA, sw_cv_cur: %d\n",
			     cur_max - 100);
	}

	if ((ibat > ibat_th || vbat < vterm_th) && vbat <= info->normal_vterm - 5)
		taper_cnt = 0;
	else
		taper_cnt++;

	if (taper_cnt >= 3 || pdc_cv) {
		info->charge_flag = QW_FLAG_DONE;
		mca_log_info("quick charge done exit\n");
		taper_cnt = 0;
	}

	mca_log_info("[vbat: %d],[ibat: %d],[vbat_th: %d],[ibat_th: %d],[cur_max: %d],[delta_fv: %d],[taper_cnt: %d]\n",
		     vbat, ibat, vbat_th, ibat_th, cur_max, delta_fv, taper_cnt);

	return 0;
}

static void mca_wireless_quick_charge_monitor_work(struct work_struct *work)
{
	struct wireless_quick_charge_info *info =
		container_of(work, struct wireless_quick_charge_info, monitor_work.work);
	int ret;

	info->monitor_interval = 1000;
	if (!info->qc_enable)
		goto stop;

	if (mca_wireless_quick_charge_is_charge_abnormal(info))
		goto stop;

	if (info->icl > info->icl_target) {
		if (info->icl >= info->icl_target + 100)
			info->icl -= 100;
		else
			info->icl = info->icl_target;
		mca_wireless_quick_charge_icl_setting(info, true, info->icl);
		mca_wireless_quick_charge_icl_setting(info, true, info->icl);
		mca_log_info("minus icl to %d, icl_target_ma:%d\n", info->icl, info->icl_target);
	}

	if (mca_wireless_quick_charge_can_tbat_do_charge(info, false)) {
		mca_log_info("monitor temp out of range\n");
		goto stop;
	}

	if (info->support_base_flip &&
	    (mca_wireless_quick_get_parallel_volt_para(info, 0) |
	     mca_wireless_quick_get_parallel_volt_para(info, 1))) {
		mca_log_err("get_parallel_volt_para fail\n");
		goto stop;
	}

	mca_wireless_quick_charge_update_vbat(info);
	mca_wireless_quick_charge_update_ibat(info);
	mca_wireless_quick_charge_update_ibus(info);
	mca_wireless_quick_charge_update_vbus(info);
	if (info->support_pdc)
		mca_wireless_quick_charge_update_vbat_diff(info);
	mca_wireless_quick_charge_select_stage(info);

	ret = mca_wireless_quick_charge_check_charge_done(info);
	if (info->charge_flag == QW_FLAG_DONE) {
		mca_log_info("monitor qc charge done\n");
		goto stop;
	}
	if (ret)
		goto stop;

	mca_wireless_quick_charge_change_path(info);
	ret = mca_wireless_quick_charge_regulation(info);
	if (ret) {
		if (ret != 1)
			info->total_err++;
		goto stop;
	}
	if (info->support_pdc && info->pdc_state == QW_PDC_EXIT)
		goto stop;

	schedule_delayed_work(&info->monitor_work, msecs_to_jiffies(info->monitor_interval));
	return;

stop:
	mca_wireless_quick_charge_stop_charging(info);
}

static void mca_wireless_quick_charge_ovp_monitor_work(struct work_struct *work)
{
	struct wireless_quick_charge_info *info =
		container_of(work, struct wireless_quick_charge_info, ovp_monitor_work.work);
	int vbat = 0, cycle = 0;

	strategy_class_fg_ops_get_voltage(&vbat);
	strategy_class_fg_ops_get_cyclecount(&cycle);
	mca_log_info("ovp_check: normal_vterm = %d, vbat = %d, cycle_count = %d\n",
		     info->normal_vterm, vbat, cycle);
	if (!info->running)
		return;

	if (vbat > info->normal_vterm) {
		mca_log_info("ovp_check: vbat too high, stop quick charge\n");
		if (cycle > 800 || (cycle > 300 && ++info->ovp_cnt >= 2)) {
			info->charge_flag = QW_FLAG_ERR;
			cancel_delayed_work_sync(&info->monitor_work);
			mca_wireless_quick_charge_stop_charging(info);
		} else if (cycle > 300) {
			cancel_delayed_work_sync(&info->monitor_work);
			mca_wireless_quick_charge_stop_charging(info);
		}
	}

	if (info->running)
		schedule_delayed_work(&info->ovp_monitor_work, 25);
}

static int mca_wireless_quick_charge_pre_regulate_vol(struct wireless_quick_charge_info *info)
{
	int cur_max, icl, vbat = 0, rx_vout, ret, i;

	cur_max = mca_wireless_quick_charge_select_max_ibat(info);
	if (cur_max <= info->exit_fcc_cur) {
		mca_log_info("fcc <= %dmA, stop quick charging, cur_max: %d\n", info->exit_fcc_cur,
			     cur_max);
		return 1;
	}

	icl = mca_get_effective_result(info->input_votable);
	if (cur_max >= 8000) {
		info->icl_limit = 800;
		info->delta_volt = 500;
	} else if (cur_max >= 7000) {
		info->icl_limit = 700;
		info->delta_volt = 400;
	} else {
		info->icl_limit = 500;
		info->delta_volt = cur_max >= 5000 ? 400 : 200;
	}

	if (info->support_pdc && info->pre_enable_pmic) {
		info->delta_volt = info->cp_mode ? 100 : 200;
		mca_log_info("delta_volt: %d\n", info->delta_volt);
	}

	while (icl > info->icl_limit) {
		icl -= 200;
		mca_wireless_quick_charge_icl_setting(info, true, icl);
		if (mca_wireless_quick_charge_msleep(500, info))
			return -1;
	}
	info->icl = info->icl_limit;
	mca_wireless_quick_charge_icl_setting(info, true, info->icl);

	platform_class_cp_get_battery_voltage(info->cp_role, &vbat);
	rx_vout = vbat * info->div_ratio;
	info->req_volt = rx_vout + info->delta_volt;
	mca_wireless_quick_charge_vout_setting(info, rx_vout);
	for (i = 0; i < 10; i++) {
		if (mca_wireless_quick_charge_msleep(200, info))
			return -1;
	}

	platform_class_wireless_get_vout(0, &rx_vout);
	info->req_curr = info->icl_limit;
	while (rx_vout < info->req_volt) {
		ret = mca_wireless_quick_charge_vout_setting(info, rx_vout);
		rx_vout += 200;
		if (mca_wireless_quick_charge_msleep(200, info) || ret)
			return -1;
	}

	ret = mca_wireless_quick_charge_vout_setting(info, rx_vout);
	for (i = 0; i < 6; i++) {
		if (mca_wireless_quick_charge_msleep(200, info))
			return -1;
	}
	mca_log_info("wls_curr_limit[%d], i_adpt_ma[%d], v_adpt_mv[%d]\n", icl, info->req_curr,
		     info->req_volt);

	return ret;
}

static int mca_wireless_quick_charge_get_vbus_tune_status(struct wireless_quick_charge_info *info)
{
	static int vbus_cp_mv_before, vbus_counts;
	int vbus = 0, stat = 0, status;

	platform_class_cp_get_bus_voltage(info->cp_role, &vbus);
	if (vbus == vbus_cp_mv_before && vbus_counts++ < 5) {
		mca_log_info("MCA_VBUS_TUNE_WAIT\n");
		return QW_TUNE_WAIT;
	}

	vbus_cp_mv_before = vbus;
	vbus_counts = 0;
	if (vbus < 6000) {
		mca_log_info("MCA_VBUS_TUNE_VBUS_LOW\n");
		return QW_TUNE_VBUS_LOW;
	}

	platform_class_cp_get_errorhl_stat(info->cp_role, &stat);
	if (!stat) {
		mca_log_info("MCA_VBUS_TUNE_OK\n");
		return QW_TUNE_OK;
	}

	if (stat == 1) {
		mca_log_info("MCA_VBUS_TUNE_READY_UP\n");
		status = QW_TUNE_READY_UP;
	} else {
		mca_log_info("MCA_VBUS_TUNE_READY_DOWN\n");
		status = QW_TUNE_READY_DOWN;
	}

	if (++info->tune_retry >= QW_TUNE_RETRY_MAX) {
		info->tune_retry = 0;
		mca_log_err("MCA_VBUS_TUNE_FAIL\n");
		return QW_TUNE_FAIL;
	}

	return status;
}

static int mca_wireless_quick_charge_tune_vbus(struct wireless_quick_charge_info *info)
{
	int vout_setted = 0, vbat = 0, target, status, ret, i;
	bool done;

	for (i = 0; i < QW_TUNE_RETRY_MAX; i++) {
		info->tune_retry = 0;
		strategy_class_wireless_ops_set_parallel_charge(true);
		status = mca_wireless_quick_charge_get_vbus_tune_status(info);
		platform_class_cp_get_battery_voltage(info->cp_role, &vbat);
		done = false;
		switch (status) {
		case QW_TUNE_OK:
			mca_log_info("adapter volt tune ok, retry %d times\n", info->tune_retry);
			done = true;
			break;
		case QW_TUNE_READY_UP:
			target = vbat * info->div_ratio + info->delta_volt;
			info->req_volt = min(info->req_volt + 100, target + 200);
			break;
		case QW_TUNE_READY_DOWN:
			target = vbat * info->div_ratio + info->delta_volt;
			info->req_volt = max(info->req_volt - 100, target);
			break;
		default:
			break;
		}

		mca_wireless_quick_charge_vout_setting(info, info->req_volt);
		ret = platform_class_wireless_get_vout(0, &vout_setted);
		if (ret)
			return ret;
		info->req_volt = vout_setted;
		mca_log_info("vout_setted %d\n", vout_setted);
		if (done)
			return 0;
		if (mca_wireless_quick_charge_msleep(200, info))
			return -1;
	}

	mca_log_info("retry 100 times, tune vbus fail\n");

	return -1;
}

static int mca_wireless_quick_charge_open_path(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp;
	int cur_max, vbat_th, cp_type, mode_ret, ret, th, ibus = 0, vout, ok = 0, i;

	mca_get_client_vote(info->vterm_votable, "jeita");
	cur_max = mca_wireless_quick_charge_select_max_ibat(info);
	if (cur_max <= info->exit_fcc_cur) {
		mca_log_info("fcc <= %dmA, stop quick charging, cur_max: %d\n", info->exit_fcc_cur,
			     cur_max);
		return 1;
	}

	ret = platform_class_cp_enable_adc(info->cp_role, true);
	cp_type = info->cp_type;
	mode_ret = platform_class_cp_set_mode(CP_MASTER, info->cp_mode);
	/* with two charge pumps only the ADC result counts */
	if (cp_type == 1)
		platform_class_cp_set_mode(CP_SLAVE, info->cp_mode);
	else
		ret |= mode_ret;
	if (ret) {
		mca_log_err("open path set cp mode fail\n");
		return ret;
	}

	vp = info->volt_para[0];
	vbat_th = vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol;
	if (info->support_pdc) {
		platform_class_cp_set_adjustadble_timeout(CP_MASTER, 44);
		platform_class_cp_set_adjustadble_timeout(CP_SLAVE, 44);
		if (info->pre_enable_pmic) {
			mca_vote_override(info->vterm_votable, "pmic_dynamic", true, vbat_th + 10);
			mca_vote_override(info->iterm_votable, "pmic_dynamic", true, 200);
			mca_vote_override(info->fcc_votable, "pmic_dynamic", true,
					  info->pdc_fcc_h_hys);
			mca_vote_override(info->input_votable, "pmic_dynamic", true,
					  info->pdc_entry_icl);
			info->pdc_state = QW_PDC_PARALLEL;
			msleep(500);
		}
	}

	mca_wireless_quick_change_bridge(info, 1);
	ret = mca_wireless_quick_charge_pre_regulate_vol(info);
	if (ret) {
		mca_log_err("pre regulate vol fail\n");
		return ret;
	}

	ret = mca_wireless_quick_charge_tune_vbus(info);
	if (ret) {
		mca_log_err("tune vbus fail\n");
		return ret;
	}

	platform_class_cp_enable_busucp(info->cp_role, false);
	if (info->support_pdc) {
		th = ovp_th_round(vbat_th + 20);
		mca_log_info("vbat_ovp_th: %d\n", th);
		ret = platform_class_cp_set_batovp_th(CP_MASTER, th);
		if (info->cp_role == CP_BOTH)
			ret |= platform_class_cp_set_batovp_th(CP_SLAVE, th);
		if (ret) {
			mca_log_err("set batovp_th failed\n");
			goto out;
		}
	}

	ret = platform_class_cp_set_charging_enable(info->cp_role, true);
	if (ret) {
		mca_log_err("open path set cp mode fail\n");
		goto out;
	}

	if (mca_wireless_quick_charge_msleep(200, info)) {
		ret = -1;
		goto out;
	}

	for (i = 0; i < QW_OPEN_IBUS_TRIES && ok < QW_OPEN_IBUS_OK_CNT; i++) {
		ret = platform_class_cp_get_bus_current(info->cp_role, &ibus);
		if (ret) {
			mca_log_err("open path get ibus fail\n");
			goto out;
		}
		mca_log_err("open path ibus %d\n", ibus);
		if (ibus > QW_OPEN_IBUS_MIN) {
			ok++;
		} else {
			info->req_volt += QW_OPEN_VOUT_STEP;
			mca_wireless_quick_charge_vout_setting(info, info->req_volt);
			vout = 0;
			platform_class_wireless_get_vout_setted(0, &vout);
			info->req_volt = vout;
		}
		if (mca_wireless_quick_charge_msleep(200, info)) {
			ret = -1;
			goto out;
		}
	}

	if (i == QW_OPEN_IBUS_TRIES) {
		info->ibus_err[info->cp_role]++;
		ret = -1;
	} else {
		ret = 0;
	}

out:
	platform_class_cp_enable_busucp(info->cp_role, true);

	return ret;
}

static struct qw_cp_ovp_spec_pdc *
mca_wireless_quick_charge_find_ovp_spec_pdc(struct wireless_quick_charge_info *info, int cycle)
{
	int i;

	for (i = 0; i < QW_CP_OVP_SPEC_MAX; i++) {
		if (cycle >= info->cp_ovp_spec_pdc[i].min_cc &&
		    cycle <= info->cp_ovp_spec_pdc[i].max_cc)
			return &info->cp_ovp_spec_pdc[i];
	}

	return NULL;
}

static struct qw_cp_ovp_spec *
mca_wireless_quick_charge_find_ovp_spec(struct wireless_quick_charge_info *info, int cycle)
{
	int i;

	for (i = 0; i < QW_CP_OVP_SPEC_MAX; i++) {
		if (cycle >= info->cp_ovp_spec[i].min_cc && cycle <= info->cp_ovp_spec[i].max_cc)
			return &info->cp_ovp_spec[i];
	}

	return NULL;
}

static void mca_wireless_quick_charge_select_cur_work_mode(struct wireless_quick_charge_info *info)
{
	struct qw_cp_ovp_spec_pdc *spec;
	int ibat_max[QW_DIV_NUM] = { 0 }, vbat = 0, cycle = 0, soc, need_div2, mode, best, i, idx;
	bool div4_allowed = true;

	soc = strategy_class_fg_ops_get_soc();
	need_div2 = info->need_div2;
	strategy_class_fg_ops_get_voltage(&vbat);
	strategy_class_fg_ops_get_cyclecount(&cycle);
	if (info->support_pdc && info->need_trans_div2) {
		spec = mca_wireless_quick_charge_find_ovp_spec_pdc(info, cycle);
		if (spec && soc >= spec->soc_limit_l) {
			mca_log_info("soc high, only use DIV2\n");
			div4_allowed = false;
		}
	}

	mode = info->adapter_mode & info->support_mode;
	if (div4_allowed && !need_div2 && (mode & BIT(2)))
		ibat_max[2] = max(min(info->adapter_power, info->div_max_curr[2]), 0);
	if (mode & BIT(1))
		ibat_max[1] = max(min(info->adapter_power, info->div_max_curr[1]), 0);
	if (mode & BIT(0))
		ibat_max[0] = max(min(info->adapter_power, info->div_max_curr[0]), 0);

	for (i = 0; i < QW_DIV_NUM; i++)
		mca_log_info("div%ld ibat_max %d\n", BIT(i), ibat_max[i]);

	best = 0;
	for (i = 1; i < QW_DIV_NUM; i++) {
		if (ibat_max[i] > ibat_max[best])
			best = i;
	}
	info->work_mode = BIT(best);

	switch (info->work_mode) {
	case 1:
		idx = 0;
		info->cp_mode = 2;
		break;
	case 2:
		idx = 1;
		info->cp_mode = 1;
		break;
	default:
		idx = 2;
		info->cp_mode = 0;
		break;
	}
	info->div_ratio = info->work_mode;
	info->delta_ibat = info->div_delta_ibat[idx];
	info->multi_ibus_th_cur = info->multi_ibus_th[idx];
	info->single_curr = info->div_single_curr[idx];
	info->max_curr = info->div_max_curr[idx];
	info->ibus_inc_hys_cur = info->ibus_inc_hys[idx];
	info->ibus_dec_hys_cur = info->ibus_dec_hys[idx];
	info->exit_fcc_cur = info->exit_fcc[idx];
	info->pdc_entry_icl = info->pdc_icl[idx];

	mca_log_info("work_mode=%d, s_cur=%d, m_cur=%d, exit_fcc=%d, pdc_icl=%d\n", info->work_mode,
		     info->single_curr, info->max_curr, info->exit_fcc_cur, info->pdc_entry_icl);
}

static bool mca_wireless_quick_charge_judge_vbat(struct wireless_quick_charge_info *info)
{
	struct qw_volt_para *vp = info->volt_para[0];
	int vbat = 0;

	if (info->support_pdc)
		info->max_vbat = vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol - 20;
	strategy_class_fg_ops_get_voltage(&vbat);
	if (vbat >= info->min_vbat && vbat <= info->max_vbat)
		return true;

	mca_log_info("vbat %d is out of range, try next loop\n", vbat);

	return false;
}

static bool mca_wireless_quick_charge_judge_overvoltage(struct wireless_quick_charge_info *info)
{
	struct qw_cp_ovp_spec_pdc *spec_pdc;
	struct qw_cp_ovp_spec *spec;
	int soc, vbat = 0, cycle = 0;

	soc = strategy_class_fg_ops_get_soc();
	info->pre_enable_pmic = 0;
	if (strategy_class_fg_ops_get_voltage(&vbat) |
	    strategy_class_fg_ops_get_cyclecount(&cycle)) {
		mca_log_err("get vbat or cycle count failed\n");
		return true;
	}

	mca_log_info("ovp_check: normal_vterm = %d, vbat = %d, cycle_count = %d, pre_enable_pmic = %d\n",
		     info->normal_vterm, vbat, cycle, info->pre_enable_pmic);
	if (info->support_pdc) {
		spec_pdc = mca_wireless_quick_charge_find_ovp_spec_pdc(info, cycle);
		if (!spec_pdc) {
			mca_log_err("cp ovp spec pdc not found\n");
			return true;
		}
		if (soc >= spec_pdc->soc_limit_l) {
			if (soc >= spec_pdc->soc_limit_h)
				return true;
			mca_log_info("need to pre enable pmic\n");
			info->pre_enable_pmic = 1;
			return false;
		}
		return vbat >= info->normal_vterm - spec_pdc->vterm_diff_limit;
	}

	spec = mca_wireless_quick_charge_find_ovp_spec(info, cycle);
	if (!spec) {
		mca_log_err("cp ovp spec not found\n");
		return true;
	}
	if (soc >= spec->soc_limit)
		return true;

	return vbat >= info->normal_vterm - spec->vterm_diff;
}

static void mca_wireless_quick_charge_start_charging(struct wireless_quick_charge_info *info)
{
	int role, ret;

	if (mca_wireless_quick_charge_can_tbat_do_charge(info, true))
		goto fail;

	if (!mca_wireless_quick_charge_judge_vbat(info))
		goto fail;

	if (mca_wireless_quick_charge_judge_overvoltage(info)) {
		mca_log_info("exist over voltage risk, exit wls quickchg\n");
		return;
	}

	role = info->cp_type;
	if (role) {
		if (info->ibus_err[CP_MASTER] < QW_IBUS_ERR_MAX) {
			role = CP_MASTER;
		} else if (info->ibus_err[CP_SLAVE] < QW_IBUS_ERR_MAX) {
			role = CP_SLAVE;
		} else {
			mca_log_err("select cp mode fail\n");
			goto fail;
		}
	}
	info->cp_role = role;

	if (info->support_base_flip &&
	    (mca_wireless_quick_get_parallel_volt_para(info, 0) |
	     mca_wireless_quick_get_parallel_volt_para(info, 1))) {
		mca_log_err("get_parallel_volt_para fail\n");
		goto fail;
	}

	if (info->support_pdc)
		platform_class_buckchg_ops_set_iterm_enable(0, false);
	mca_wireless_quick_charge_update_vbat(info);
	mca_wireless_quick_charge_update_ibat(info);
	mca_wireless_quick_charge_update_ibus(info);
	mca_wireless_quick_charge_select_stage(info);

	ret = mca_wireless_quick_charge_open_path(info);
	if (ret) {
		if (ret != 1)
			info->total_err++;
		mca_log_err("open path fail\n");
		goto fail;
	}

	if (mca_wireless_quick_charge_check_condition(info)) {
		mca_log_err("check condition fail\n");
		goto fail;
	}

	info->charge_flag = QW_FLAG_RUNNING;
	strategy_class_fg_set_fastcharge(0);
	info->monitor_interval = 1000;
	schedule_delayed_work(&info->monitor_work, 250);
	mod_delayed_work(system_wq, &info->ovp_monitor_work, 25);
	return;

fail:
	cancel_delayed_work_sync(&info->monitor_work);
	mca_wireless_quick_charge_stop_charging(info);
}

static int mca_wireless_quick_charge_adjust_adapter_mode(struct wireless_quick_charge_info *info)
{
	int mode = 0, ret;

	ret = strategy_class_wireless_ops_get_adapter_power(&info->adapter_power);
	strategy_class_wireless_ops_get_adapter_charger_mode(&mode);
	strategy_class_wireless_op_get_rx_iout_limit(&info->rx_iout_limit);
	info->adapter_mode = mode;

	return ret;
}

static void mca_wireless_quick_charge_startup(struct wireless_quick_charge_info *info, int value)
{
	bool support_pdc = info->support_pdc;
	int soc;

	info->qc_enable = value;
	mca_log_info("quick charge pre check\n");
	if (info->charge_flag == QW_FLAG_RUNNING || info->charge_flag == QW_FLAG_ERR)
		return;

	soc = strategy_class_fg_ops_get_soc();
	info->soc = soc;
	if (soc > (support_pdc ? QW_SOC_MAX_PDC : QW_SOC_MAX)) {
		mca_log_info("soc = %d, stop quick charge\n", soc);
		goto out;
	}

	if (info->sw_thermal_ichg && info->sw_thermal_ichg <= info->exit_fcc[2]) {
		mca_log_info("sw_thermal_ichg = %d(<=%d), stop quick charge\n",
			     info->sw_thermal_ichg, info->exit_fcc[2]);
		goto out;
	}

	if (mca_wireless_quick_charge_check_condition(info))
		goto out;

	if (info->total_err >= QW_TOTAL_ERR_MAX) {
		mca_wireless_quick_charge_stop_charging(info);
		info->charge_flag = QW_FLAG_ERR;
		goto out;
	}

	if (info->charge_flag == QW_FLAG_DONE) {
		mca_wireless_quick_charge_update_vbat(info);
		if (info->vbat[0] > info->recharge_vbat ||
		    (info->batt_type && info->vbat[1] > info->recharge_vbat)) {
			mca_log_info("chg done, check next loop\n");
			goto out;
		}
	}

	if (!strategy_class_fg_ops_is_vacc_ok()) {
		mca_log_info("vacc not ok, exit pre charge check\n");
		goto out;
	}

	info->icl_target = 100;
	info->running = 1;
	if (mca_wireless_quick_charge_adjust_adapter_mode(info)) {
		info->running = 0;
		info->total_err++;
		mca_log_err("get adapt mode fail,err=%d\n", info->total_err);
		goto out;
	}

	platform_class_wireless_set_cp_mode(0, info->adapter_mode);
	platform_class_wireless_set_fod_params(0, 0);
	mca_wireless_quick_charge_select_cur_work_mode(info);
	mca_wireless_quick_charge_start_charging(info);
	return;

out:
	mca_wireless_quick_change_bridge(info, 0);
}

static void mca_wireless_quick_charge_stop_now(struct wireless_quick_charge_info *info)
{
	cancel_delayed_work_sync(&info->monitor_work);
	mca_wireless_quick_charge_stop_charging(info);
}

static int mca_wireless_quick_charge_process_event(int event, int value, void *data)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);
	switch (event) {
	case QW_EV_WLS_ONLINE:
		if (value)
			break;
		mca_log_info("stop quick charge\n");
		info->online = 0;
		info->charge_abnormal = false;
		mca_wireless_quick_charge_exit_charging(info);
		break;
	case QW_EV_WLS_CONNECT:
		info->online = 1;
		break;
	case QW_EV_SW_QC_ICHG:
		info->sw_qc_ichg = value;
		break;
	case QW_EV_SW_THERMAL_ICHG:
		info->sw_thermal_ichg = value;
		break;
	case QW_EV_DEBUG_FCC:
		info->debug_fcc = value;
		break;
	case QW_EV_AUDIO_PHONE:
		info->audio_phone_sts = value;
		if (info->running && value && info->magnet_limit && info->support_hall) {
			mca_log_info("magnet tx with phone, stop quick charge %d\n", value);
			mca_wireless_quick_charge_stop_now(info);
		}
		break;
	case QW_EV_CAMERA:
		info->camera_sts = value;
		if (info->running && value && info->magnet_limit) {
			mca_log_info("magnet tx with camera, stop quick charge %d\n", value);
			mca_wireless_quick_charge_stop_now(info);
		}
		break;
	case QW_EV_THERMAL_PHONE:
		mca_log_info("thermal_phone_flag: %d\n", value);
		info->thermal_phone_flag = value;
		break;
	case QW_EV_CP_VBAT_OVP:
		if (info->online && info->support_pdc) {
			mca_log_info("cp vbat ovp, bat_ovp_count++\n");
			info->bat_ovp_count++;
		}
		break;
	case QW_EV_BATT_MISS:
		mca_log_info("batt-btb change event %d\n", value);
		mca_vote(info->chg_disable_votable, "batt_miss", true, value);
		break;
	case QW_EV_BATT_AUTH:
		info->batt_auth = 1;
		break;
	case QW_EV_BATT_EMERG:
		mca_vote(info->chg_disable_votable, "batt_emerg", true, 1);
		break;
	case QW_EV_VBAT_OVP:
		if (value) {
			info->charge_abnormal = true;
			if (info->running) {
				mca_log_info("vbat ovp triggered, stop quick charge\n");
				mca_wireless_quick_charge_stop_now(info);
			}
		} else {
			mca_log_info("vbat ovp cleared, going quick charge\n");
			info->charge_abnormal = false;
		}
		break;
	case QW_EV_ADSP_CRASH:
		info->charge_abnormal = true;
		if (info->running) {
			mca_log_info("adsp crash, stop quick charge\n");
			mca_wireless_quick_charge_stop_now(info);
		}
		break;
	case QW_EV_ADSP_RESTORE:
		mca_log_info("adsp restore, going quick charge\n");
		info->charge_abnormal = false;
		break;
	case QW_EV_55:
		info->ev55 = value;
		break;
	case QW_EV_TRY_QUICK:
		mca_wireless_quick_charge_startup(info, value);
		break;
	case QW_EV_DYNAMIC_CP_SWITCH:
		if (info->running) {
			mca_log_err("dynamic cp switching, stop quick charge\n");
			mca_wireless_quick_charge_stop_now(info);
		}
		break;
	case QW_EV_OTG_PRESENT:
		info->otg_present = !!value;
		break;
	default:
		break;
	}

	return 0;
}

static int mca_wireless_quick_charge_get_status(int status, void *val, void *data)
{
	struct wireless_quick_charge_info *info = data;
	struct qw_volt_para *vp;
	int ret;

	if (!info)
		return -1;

	switch (status) {
	case QW_STATUS_STATE:
		ret = info->charge_flag;
		break;
	case QW_STATUS_CURR_MAX:
		ret = mca_wireless_quick_charge_select_max_ibat(info);
		break;
	case QW_STATUS_RUNNING:
		ret = info->running;
		break;
	case QW_STATUS_CHG_EN:
		ret = !info->force_stop;
		break;
	case QW_STATUS_CP_MODE:
		ret = info->cp_mode;
		break;
	case QW_STATUS_VBUS:
		ret = info->vbus;
		break;
	case QW_STATUS_IBUS:
		ret = info->total_ibus;
		break;
	case QW_STATUS_ITERM:
		vp = info->volt_para[0];
		ret = vp->cnt ? vp->ent[vp->cnt - 1].cur_min : 1000;
		break;
	case QW_STATUS_PDC_STATE:
		if (info->pre_enable_pmic)
			ret = 1;
		else
			ret = info->pdc_state ? 2 : 0;
		break;
	case QW_STATUS_PDC_ACTIVE:
		ret = !!info->pdc_state;
		break;
	default:
		return -1;
	}

	*(int *)val = ret;

	return 0;
}

static int mca_wireless_quick_charge_chg_disable_voter_cb(struct mca_votable *votable,
							  void *data, int result,
							  const char *client)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	info->force_stop = result;
	mca_log_info("force_stop %d\n", result);
	if (info->force_stop && info->charge_flag == QW_FLAG_RUNNING) {
		cancel_delayed_work_sync(&info->monitor_work);
		mca_wireless_quick_charge_stop_charging(info);
	}

	return 0;
}

static void qw_vote_div_cur(struct mca_votable *div1, struct mca_votable *div2,
			    struct mca_votable *div4, int result)
{
	bool en = result != 0;

	mca_vote(div1, "if_ops", en, result);
	mca_vote(div2, "if_ops", en, result);
	mca_vote(div4, "if_ops", en, result);
}

static int mca_wireless_quick_charge_single_chg_cur_voter_cb(struct mca_votable *votable,
							     void *data, int result,
							     const char *client)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	qw_vote_div_cur(info->div1_single_votable, info->div2_single_votable,
			info->div4_single_votable, result);

	return 0;
}

static int mca_wireless_quick_charge_multi_chg_cur_voter_cb(struct mca_votable *votable,
							    void *data, int result,
							    const char *client)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	qw_vote_div_cur(info->div1_multi_votable, info->div2_multi_votable,
			info->div4_multi_votable, result);

	return 0;
}

static int mca_wireless_quickchg_if_set_chg_cur(const char *user, char *value, void *data)
{
	struct wireless_quick_charge_info *info = data;
	int single = 0, multi = 0;

	if (!user || !value || !info)
		return -1;

	if (sscanf(value, "%d#%d", &single, &multi) != 2)
		return -1;

	mca_log_err("single: %d, multi: %d\n", single, multi);
	mca_vote(info->single_chg_cur_votable, user, true, single);
	mca_vote(info->multi_chg_cur_votable, user, true, multi);

	return 0;
}

static int mca_wireless_quickchg_if_get_chg_cur(char *buf, void *data)
{
	struct wireless_quick_charge_info *info = data;
	const char *single_client, *multi_client;

	if (!buf || !info)
		return -1;

	single_client = mca_get_effective_client(info->single_chg_cur_votable);
	if (!single_client)
		return -1;
	multi_client = mca_get_effective_client(info->multi_chg_cur_votable);
	if (!multi_client)
		return -1;

	scnprintf(buf, 128, "single:eff_client:%s %d multi:eff_client:%s %d", single_client,
		  mca_get_effective_result(info->single_chg_cur_votable), multi_client,
		  mca_get_effective_result(info->multi_chg_cur_votable));

	return 0;
}

static struct mca_charge_if_ops g_quick_wireless_if_ops = {
	.type_name = "wl_quick",
	.set_chg_cur = mca_wireless_quickchg_if_set_chg_cur,
	.get_chg_cur = mca_wireless_quickchg_if_get_chg_cur,
};

static int mca_wireless_quick_charge_smartchg_delta_fv_callback(void *data, int fv)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", fv);
	info->smartchg_delta_fv = fv;

	return 0;
}

static int mca_wireless_quick_charge_smartchg_delta_ichg_callback(void *data, int ichg)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", ichg);
	info->smartchg_delta_ichg = ichg;

	return 0;
}

static int mca_wireless_quick_charge_smartchg_soc_limit_callback(void *data, int sts)
{
	struct wireless_quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", sts);
	info->soc_limit = sts != 0;
	mca_vote(info->chg_disable_votable, "soc_limit", true, sts);

	return 0;
}

static void
mca_wireless_quick_charge_smartchg_baa_update_volt_info(struct wireless_quick_charge_info *info,
							struct qw_baa_hdr *hdr,
							const struct qw_volt_ent *new_ent)
{
	struct qw_temp_para *temp = &info->batt_para[0][0].para[hdr->idx];
	struct qw_volt_para *vp = hdr->ffc ? &temp->ffc_volt : &temp->volt;
	struct qw_volt_ent *ent, *old;
	int i;

	mca_log_info("wireless para type: %d, ffc: %d, idx: %d, size: %d => %d, temp: %d:%d => %d:%d\n",
		     hdr->type, hdr->ffc, hdr->idx, vp->cnt, hdr->size, temp->temp_low,
		     temp->temp_high, hdr->temp_low, hdr->temp_high);

	ent = kcalloc(hdr->size, sizeof(*ent), GFP_KERNEL);
	if (!ent) {
		mca_log_err("volt para no mem\n");
		return;
	}

	for (i = 0; i < vp->cnt; i++)
		mca_log_debug("volt_para[%d] voltage: %d, current_max: %d, current_min: %d\n", i,
			      vp->ent[i].volt, vp->ent[i].cur_max, vp->ent[i].cur_min);

	for (i = 0; i < hdr->size; i++) {
		ent[i] = new_ent[i];
		mca_log_info("new_volt_para[%d] voltage: %d, current_max: %d, current_min: %d\n", i,
			     ent[i].volt, ent[i].cur_max, ent[i].cur_min);
	}

	old = vp->ent;
	vp->ent = ent;
	vp->cnt = hdr->size;
	if (hdr->ffc)
		temp->max_cur = ent[0].cur_max;
	kfree(old);
}

static int mca_wireless_quick_charge_smartchg_update_baa_para(void *data, u8 *para, int wired_cnt,
							      int wls_cnt)
{
	struct wireless_quick_charge_info *info = data;
	struct qw_volt_ent ent[QW_BAA_VOLT_MAX];
	struct qw_baa_hdr *hdr;
	u8 *p = para;
	int i;

	if (!info || !para) {
		mca_log_err("data or baa_para is NULL\n");
		return -1;
	}

	for (i = 0; i < wired_cnt + wls_cnt; i++) {
		hdr = (struct qw_baa_hdr *)p;
		if ((u32)hdr->size > QW_BAA_VOLT_MAX)
			return -1;
		memset(ent, 0, sizeof(ent));
		memcpy(ent, hdr->ent, hdr->size * sizeof(*ent));
		if (hdr->idx < 0 || hdr->idx >= info->batt_para[0][0].cnt)
			mca_log_err("temp_para_size: %d, temp_range.idx: %d is invalid\n",
				    hdr->idx >= info->batt_para[0][0].cnt, hdr->idx);
		else
			mca_wireless_quick_charge_smartchg_baa_update_volt_info(info, hdr, ent);
		p += sizeof(*hdr) + hdr->size * sizeof(struct qw_volt_ent);
	}

	return 0;
}

static struct mca_smartchg_if_ops g_quick_wireless_smartchg_if_ops = {
	.type = SMARTCHG_TYPE_WLS_QUICK,
	.set_delta_fv = mca_wireless_quick_charge_smartchg_delta_fv_callback,
	.set_delta_ichg = mca_wireless_quick_charge_smartchg_delta_ichg_callback,
	.soc_limit_sts = mca_wireless_quick_charge_smartchg_soc_limit_callback,
	.update_baa_para = mca_wireless_quick_charge_smartchg_update_baa_para,
};

static void mca_wireless_quick_charge_parse_u32_3(struct device_node *np, const char *name,
						  int *dst, const int *def)
{
	u32 val[QW_DIV_NUM] = { 0 };

	if (mca_parse_dts_u32_array(np, name, val, QW_DIV_NUM))
		memcpy(dst, def, sizeof(val));
	else
		memcpy(dst, val, sizeof(val));
}

static void mca_wireless_quick_charge_parse_chg_mode_info(struct wireless_quick_charge_info *info,
							  struct device_node *np)
{
	static const int def_delta[QW_DIV_NUM] = { 200, 200, 200 };
	static const int def_single[QW_DIV_NUM] = { 0, 0, 9200 };
	static const int def_ibus_th[QW_DIV_NUM] = { 1500, 1500, 1500 };
	static const int def_exit_fcc[QW_DIV_NUM] = { 2200, 2200, 2200 };

	mca_wireless_quick_charge_parse_u32_3(np, "div_delta_ibat", info->div_delta_ibat,
					      def_delta);
	mca_log_debug("div_delta_ibat %d %d %d\n", info->div_delta_ibat[0],
		      info->div_delta_ibat[1], info->div_delta_ibat[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "div_single_curr", info->div_single_curr,
					      def_single);
	mca_log_debug("div_single_curr %d %d %d\n", info->div_single_curr[0],
		      info->div_single_curr[1], info->div_single_curr[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "div_max_curr", info->div_max_curr,
					      info->div_single_curr);
	mca_log_debug("div_max_curr %d %d %d\n", info->div_max_curr[0], info->div_max_curr[1],
		      info->div_max_curr[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "multi_ibus_th", info->multi_ibus_th,
					      def_ibus_th);
	mca_log_debug("multi_ibus_th %d %d %d\n", info->multi_ibus_th[0], info->multi_ibus_th[1],
		      info->multi_ibus_th[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "ibus_inc_hysteresis", info->ibus_inc_hys,
					      def_delta);
	mca_log_debug("ibus_inc_hysteresis %d %d %d\n", info->ibus_inc_hys[0],
		      info->ibus_inc_hys[1], info->ibus_inc_hys[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "ibus_dec_hysteresis", info->ibus_dec_hys,
					      def_delta);
	mca_log_debug("ibus_dec_hysteresis %d %d %d\n", info->ibus_dec_hys[0],
		      info->ibus_dec_hys[1], info->ibus_dec_hys[2]);
	mca_wireless_quick_charge_parse_u32_3(np, "exit_fcc", info->exit_fcc, def_exit_fcc);
	mca_log_debug("exit_fcc %d %d %d\n", info->exit_fcc[0], info->exit_fcc[1],
		      info->exit_fcc[2]);
}

static void mca_wireless_quick_charge_parse_cp_ovp_spec_pdc(struct wireless_quick_charge_info *info)
{
	struct device_node *np = info->dev->of_node;
	u32 tmp[QW_CP_OVP_SPEC_MAX * 5] = { 0 };
	struct qw_cp_ovp_spec_pdc *spec;
	int n, i;

	n = mca_parse_dts_u32_count(np, "cp_ovp_spec_pdc", QW_CP_OVP_SPEC_MAX, 5);
	if (n < 0) {
		mca_log_err("count cp ovp spec failed");
		return;
	}

	if (mca_parse_dts_u32_array(np, "cp_ovp_spec_pdc", tmp, n)) {
		mca_log_err("parse cp ovp spec pdc data failed");
		return;
	}

	for (i = 0; i < n / 5 && i < QW_CP_OVP_SPEC_MAX; i++) {
		spec = &info->cp_ovp_spec_pdc[i];
		spec->min_cc = tmp[i * 5];
		spec->max_cc = tmp[i * 5 + 1];
		spec->vterm_diff_limit = tmp[i * 5 + 2];
		spec->soc_limit_l = tmp[i * 5 + 3];
		spec->soc_limit_h = tmp[i * 5 + 4];
		mca_log_info("cp_ovp_spec_pdc[%d] min_cc %d max_cc %d vterm_diff_limit %d soc_limit_l %d soc_limit_h %d\n",
			     i, spec->min_cc, spec->max_cc, spec->vterm_diff_limit,
			     spec->soc_limit_l, spec->soc_limit_h);
	}
}

static void
mca_wireless_quick_charge_parse_pmic_dynamic_info(struct wireless_quick_charge_info *info)
{
	static const int def_icl[QW_DIV_NUM] = { 2200, 2200, 1200 };
	struct device_node *np = info->dev->of_node;
	struct qw_pair enter[QW_PDC_ENTER_MAX] = { 0 };
	struct mca_hwid *hwid;
	struct property *prop;
	int n, i;

	hwid = mca_get_hwid_info();
	prop = of_find_property(np, "support_pmic_dynamic_chg", NULL);
	info->support_pdc = !!prop;
	if (!hwid || hwid->country_version) {
		prop = of_find_property(np, "support_pmic_dynamic_chg_gl", NULL);
		info->support_pdc = !!prop;
	}
	if (!prop)
		return;

	mca_wireless_quick_charge_parse_u32_3(np, "pdc_icl", info->pdc_icl, def_icl);
	mca_log_info("pmic_dynamic_chg.icl %d %d %d\n", info->pdc_icl[0], info->pdc_icl[1],
		     info->pdc_icl[2]);
	mca_parse_dts_u32(np, "need_trans_div2", &info->need_trans_div2, 0);
	mca_parse_dts_u32(np, "pdc_cp_ibus_min", &info->pdc_cp_ibus_min, 200);
	mca_parse_dts_u32(np, "pdc_fcc_h_hys", &info->pdc_fcc_h_hys, 2000);
	mca_parse_dts_u32(np, "pdc_fcc_l_hys", &info->pdc_fcc_l_hys, 1000);
	mca_parse_dts_u32(np, "pdc_exit_th", &info->pdc_exit_th, 1700);

	n = mca_parse_dts_string_array(np, "pmic_dynamic_enter_para", (u32 *)enter,
				       QW_PDC_ENTER_MAX, 2);
	if (n >= 0) {
		info->pdc_enter_cnt = n / 2;
		for (i = 0; i < info->pdc_enter_cnt && i < QW_PDC_ENTER_MAX; i++)
			info->pdc_enter[i] = enter[i];
	}

	mca_wireless_quick_charge_parse_cp_ovp_spec_pdc(info);
}

static void mca_wireless_quick_charge_parse_cp_ovp_spec(struct wireless_quick_charge_info *info)
{
	struct device_node *np = info->dev->of_node;
	u32 tmp[QW_CP_OVP_SPEC_MAX * 4] = { 0 };
	int n, i;

	n = mca_parse_dts_u32_count(np, "cp_ovp_spec", QW_CP_OVP_SPEC_MAX, 4);
	if (n < 0) {
		mca_log_err("count cp ovp spec failed");
		return;
	}

	if (mca_parse_dts_u32_array(np, "cp_ovp_spec", tmp, n)) {
		mca_log_err("parse cp ovp spec data failed");
		return;
	}

	for (i = 0; i < n / 4 && i < QW_CP_OVP_SPEC_MAX; i++) {
		info->cp_ovp_spec[i].min_cc = tmp[i * 4];
		info->cp_ovp_spec[i].max_cc = tmp[i * 4 + 1];
		info->cp_ovp_spec[i].vterm_diff = tmp[i * 4 + 2];
		info->cp_ovp_spec[i].soc_limit = tmp[i * 4 + 3];
	}
}

static int mca_wireless_quick_charge_parse_volt_para(struct device_node *np, const char *name,
						     struct qw_volt_para *vp)
{
	const char *str = NULL;
	int n, i, *dst;

	if (!strcmp(name, "null"))
		return 0;

	n = mca_parse_dts_count_strings(np, name, 10, 3);
	if (n < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	vp->cnt = n / 3;
	vp->ent = kcalloc(vp->cnt, sizeof(*vp->ent), GFP_KERNEL);
	if (!vp->ent) {
		mca_log_err("volt para no mem\n");
		return -ENOMEM;
	}

	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		mca_log_debug("[%d]volt_para %s\n", i, str);
		switch (i % 3) {
		case 0:
			dst = &vp->ent[i / 3].volt;
			break;
		case 1:
			dst = &vp->ent[i / 3].cur_max;
			break;
		default:
			dst = &vp->ent[i / 3].cur_min;
			break;
		}
		if (kstrtoint(str, 10, dst)) {
			kfree(vp->ent);
			vp->ent = NULL;
			return -1;
		}
	}

	return 0;
}

static void mca_wireless_quick_charge_parse_stage_para(struct device_node *np, const char *name,
						       struct qw_volt_para *vp)
{
	int i;

	if (!strcmp(name, "null"))
		return;

	vp->skip = kcalloc(2 * vp->cnt, sizeof(*vp->skip), GFP_KERNEL);
	if (!vp->ent || !vp->skip) {
		mca_log_err("volt para no mem\n");
		return;
	}

	mca_parse_dts_u32_array(np, name, vp->skip, 2 * vp->cnt);
	for (i = 0; i < 2 * vp->cnt; i++)
		mca_log_debug("[%d]stage_para %d\n", i, vp->skip[i]);
}

static int mca_wireless_quick_charge_parse_temp_para(struct device_node *np, const char *name,
						     struct qw_temp_tbl *tbl)
{
	struct qw_temp_para *para;
	const char *str = NULL;
	int n, i, *dst;

	n = mca_parse_dts_count_strings(np, name, 10, 9);
	if (n < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	tbl->cnt = n / 9;
	tbl->para = kcalloc(tbl->cnt, sizeof(*tbl->para), GFP_KERNEL);
	if (!tbl->para) {
		mca_log_err("temp para no mem\n");
		return -1;
	}

	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		mca_log_debug("[%d]temp_para %s\n", i, str);
		para = &tbl->para[i / 9];
		switch (i % 9) {
		case 0:
			dst = &para->temp_low;
			break;
		case 1:
			dst = &para->temp_high;
			break;
		case 2:
			dst = &para->hys_low;
			break;
		case 3:
			dst = &para->hys_high;
			break;
		case 4:
			dst = &para->max_cur;
			break;
		case 5:
			if (mca_wireless_quick_charge_parse_volt_para(np, str, &para->volt))
				goto err;
			continue;
		case 6:
			if (mca_wireless_quick_charge_parse_volt_para(np, str, &para->ffc_volt))
				goto err;
			continue;
		case 7:
			mca_wireless_quick_charge_parse_stage_para(np, str, &para->volt);
			continue;
		default:
			mca_wireless_quick_charge_parse_stage_para(np, str, &para->ffc_volt);
			continue;
		}
		if (kstrtoint(str, 10, dst))
			goto err;
	}

	for (i = 0; i < tbl->cnt; i++) {
		para = &tbl->para[i];
		mca_log_info("temp_para %d %d %d %d %d %d %d\n", para->temp_low, para->temp_high,
			     para->hys_low, para->hys_high, para->max_cur, para->volt.cnt,
			     para->ffc_volt.cnt);
	}

	return 0;

err:
	kfree(tbl->para);
	tbl->para = NULL;
	return -1;
}

static const char *mca_wireless_quick_charge_check_model_name(const char *cell_name)
{
	const char *dev_name = NULL;

	platform_fg_ops_get_device_name(0, &dev_name);
	if (!dev_name) {
		mca_log_err("get device name  fail\n");
		return cell_name;
	}

	mca_log_err("device name: %s, name: %s\n", dev_name, cell_name);
	/* this cell of this pack uses its own battery table */
	if (!strcmp("atl", cell_name) && !strcmp("3XM31", dev_name))
		return "atl2";

	return cell_name;
}

static const char * const batt_para_names[] = { "batt_para", "base_flip_para" };

static int mca_wireless_quick_charge_parse_batt_info(struct wireless_quick_charge_info *info,
						     unsigned int batt)
{
	struct device_node *np = info->dev->of_node;
	const char *main_name = NULL, *slave_name = NULL, *str = NULL, *cell_name, *name;
	struct mca_hwid *hwid;
	int n, i, cell = 0;

	hwid = mca_get_hwid_info();
	if (hwid && info->has_global_batt_para && hwid->country_version)
		np = of_find_node_by_name(NULL, "mca_quick_wireless_batt_para_gbl");
	if (!np) {
		mca_log_err("node in null\n");
		return -1;
	}

	if (batt >= ARRAY_SIZE(batt_para_names))
		return -1;
	name = batt_para_names[batt];

	n = mca_parse_dts_count_strings(np, name, 16, 3);
	if (n < 0) {
		mca_log_err("parse batt_para failed\n");
		return -1;
	}

	platform_fg_ops_get_batt_cell_info(0, &main_name);
	if (!main_name) {
		mca_log_err("get main cell name fail\n");
		return -1;
	}
	main_name = mca_wireless_quick_charge_check_model_name(main_name);
	mca_log_info("main_cell_name %s\n", main_name);

	if (info->batt_type >= 1) {
		platform_fg_ops_get_batt_cell_info(1, &slave_name);
		if (!slave_name) {
			mca_log_err("get slave cell name fail\n");
			return -1;
		}
		mca_log_info("slave_cell_name %s\n", slave_name);
	}

	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		mca_log_debug("[%d]batt para %s\n", i, str);
		switch (i % 3) {
		case 0:
			if (kstrtoint(str, 10, &cell))
				return -1;
			if (cell < 0 || cell > 1)
				i += 2;
			break;
		case 1:
			cell_name = cell == 0 ? main_name : (cell == 1 ? slave_name : NULL);
			if (cell_name && strcmp(str, cell_name)) {
				mca_log_info("can not match cell name\n");
				i++;
			}
			break;
		default:
			if (mca_wireless_quick_charge_parse_temp_para(np, str,
								      &info->batt_para[batt][cell]))
				return -1;
			break;
		}
	}

	if (!info->batt_para[0][0].para) {
		mca_log_err("parse master batt para failed\n");
		return -1;
	}

	return 0;
}

static int mca_wireless_quick_charge_parse_dt(struct wireless_quick_charge_info *info)
{
	struct device_node *np = info->dev->of_node;
	u32 tmp[QW_VSTEP_MAX * 3] = { 0 };
	int n, i, ret;

	if (!np) {
		mca_log_err("device tree node missing\n");
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "batt_type", &info->batt_type, 0);
	mca_parse_dts_u32(np, "cp_type", &info->cp_type, 0);
	mca_parse_dts_u32(np, "min_vbat", &info->min_vbat, 3300);
	mca_parse_dts_u32(np, "max_vbat", &info->max_vbat, 4400);
	mca_parse_dts_u32(np, "recharge_vbat", &info->recharge_vbat, 4300);
	mca_parse_dts_u32(np, "die_temp_max", &info->die_temp_max, 125);
	mca_parse_dts_u32(np, "adp_temp_max", &info->adp_temp_max, 125);
	mca_parse_dts_u32(np, "support_mode", &info->support_mode, 0);
	mca_parse_dts_u32(np, "support-cp-num-switch", &info->support_cp_num_switch, 0);
	if (info->support_cp_num_switch)
		mca_parse_dts_u32(np, "try-single-cp-fcc", &info->try_single_cp_fcc, 6000);
	info->has_global_batt_para = !!of_find_property(np, "has-global-batt-para", NULL);
	mca_parse_dts_u32(np, "rx-die-temp-thre", &info->rx_die_temp_thre, 100);
	mca_parse_dts_u32(np, "rx-high-die-temp-fcc", &info->rx_high_die_temp_fcc, 0);
	mca_parse_dts_u32(np, "support-hall", &info->support_hall, 0);
	info->support_base_flip = !!of_find_property(np, "support-base-flip", NULL);
	mca_parse_dts_u32(np, "max_rx_vout_request", &info->max_rx_vout, 19500);

	mca_wireless_quick_charge_parse_chg_mode_info(info, np);
	mca_wireless_quick_charge_parse_pmic_dynamic_info(info);

	n = mca_parse_dts_string_array(np, "vstep_para", tmp, QW_VSTEP_MAX, 3);
	for (i = 0; i < n / 3 && i < QW_VSTEP_MAX; i++) {
		info->vstep[i].ratio = tmp[i * 3];
		info->vstep[i].ibat_gap = tmp[i * 3 + 1];
		info->vstep[i].step = tmp[i * 3 + 2];
	}

	mca_wireless_quick_charge_parse_cp_ovp_spec(info);

	ret = mca_wireless_quick_charge_parse_batt_info(info, 0);
	if (info->support_base_flip == 1) {
		mca_log_err("parse mode for paraller batt\n");
		ret = mca_wireless_quick_charge_parse_batt_info(info, info->batt_type);
	}

	return ret ? -1 : 0;
}

static int mca_wireless_quick_charge_create_voter(struct wireless_quick_charge_info *info)
{
	struct mca_votable *delta_ichg;

	info->input_votable = mca_find_votable("wireless_buck_input");
	if (!info->input_votable)
		goto err;
	info->chg_en_votable = mca_find_votable("chg_enable");
	if (!info->chg_en_votable)
		goto err;
	info->fcc_votable = mca_find_votable("buck_charge_curr");
	if (!info->fcc_votable)
		goto err;
	info->vterm_votable = mca_find_votable("term_volt");
	if (!info->vterm_votable)
		goto err;
	info->iterm_votable = mca_find_votable("term_curr");
	if (!info->iterm_votable)
		goto err;
	info->input_suspend_votable = mca_find_votable("wireless_input_suspend");
	if (!info->input_suspend_votable)
		goto err;

	info->chg_disable_votable =
		mca_create_votable("wls_quick_chg_disable", 2,
				   mca_wireless_quick_charge_chg_disable_voter_cb, 0, info);
	if (IS_ERR(info->chg_disable_votable))
		goto err;
	info->single_chg_cur_votable =
		mca_create_votable("wls_single_chg_cur", 0,
				   mca_wireless_quick_charge_single_chg_cur_voter_cb, 0, info);
	if (IS_ERR(info->single_chg_cur_votable))
		goto err;
	info->multi_chg_cur_votable =
		mca_create_votable("wls_multi_chg_cur", 0,
				   mca_wireless_quick_charge_multi_chg_cur_voter_cb, 0, info);
	if (IS_ERR(info->multi_chg_cur_votable))
		goto err;

	delta_ichg = mca_find_votable("smartchg_delta_ichg");
	if (delta_ichg)
		info->smartchg_delta_ichg = mca_get_effective_result(delta_ichg);

	mca_log_info("create voter succ\n");
	if (mca_bmd_is_batt_missing())
		mca_vote(info->chg_disable_votable, "batt_miss", true, 1);

	return 0;

err:
	mca_log_err("init voter failed\n");
	return -1;
}

static int mca_wireless_quick_charge_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct wireless_quick_charge_info *info;
	int ret;

	mca_log_info("probe start probe_cnt: %d\n", ++probe_cnt);
	if (strategy_class_fg_ops_is_init_ok() <= 0) {
		mca_log_info("fg is not ready, wait for it\n");
		return -EPROBE_DEFER;
	}

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	platform_class_cp_get_chip_vendor(CP_MASTER, &info->cp_vendor);
	if (info->cp_vendor == 1 && (platform_class_cp_get_probe_ok(CP_MASTER) |
				     platform_class_cp_get_probe_ok(CP_SLAVE))) {
		mca_log_err("cp is not ready, wait for it\n");
		return -EPROBE_DEFER;
	}

	ret = mca_wireless_quick_charge_parse_dt(info);
	if (ret) {
		mca_log_err("parst dts failed\n");
		return ret;
	}

	if (mca_wireless_quick_charge_create_voter(info)) {
		mca_log_info("init voter fail, wait for it\n");
		return -EPROBE_DEFER;
	}

	INIT_DELAYED_WORK(&info->monitor_work, mca_wireless_quick_charge_monitor_work);
	INIT_DELAYED_WORK(&info->ovp_monitor_work, mca_wireless_quick_charge_ovp_monitor_work);

	mca_strategy_ops_register(STRATEGY_WLS_QUICK, mca_wireless_quick_charge_process_event,
				  mca_wireless_quick_charge_get_status, NULL, info);
	g_quick_wireless_if_ops.data = info;
	mca_charge_if_ops_register(&g_quick_wireless_if_ops);
	g_quick_wireless_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&g_quick_wireless_smartchg_if_ops);

	info->sw_qc_ichg = QW_SW_ICHG_DEFAULT;
	info->sw_thermal_ichg = QW_SW_ICHG_DEFAULT;
	platform_class_buckchg_ops_get_otg_wls_mutex(0, &info->otg_wls_mutex);
	mca_log_err("probe End\n");

	return 0;
}

static void mca_wireless_quick_charge_remove(struct platform_device *pdev)
{
}

static void mca_wireless_quick_charge_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id mca_wireless_quick_charge_of_match[] = {
	{ .compatible = "mca,quick_wireless" },
	{},
};

static struct platform_driver mca_wireless_quick_charge_driver = {
	.driver = {
		.name = "mca_wireless_quick_charge",
		.of_match_table = mca_wireless_quick_charge_of_match,
	},
	.probe = mca_wireless_quick_charge_probe,
	.remove = mca_wireless_quick_charge_remove,
	.shutdown = mca_wireless_quick_charge_shutdown,
};

static int __init mca_wireless_quick_charge_init(void)
{
	return platform_driver_register(&mca_wireless_quick_charge_driver);
}
module_init(mca_wireless_quick_charge_init);

static void __exit mca_wireless_quick_charge_exit(void)
{
	platform_driver_unregister(&mca_wireless_quick_charge_driver);
}
module_exit(mca_wireless_quick_charge_exit);

MODULE_DESCRIPTION("Xiaomi Wireless Quick Charge");
MODULE_AUTHOR("wuliyang@xiaomi.com");
MODULE_LICENSE("GPL v2");
