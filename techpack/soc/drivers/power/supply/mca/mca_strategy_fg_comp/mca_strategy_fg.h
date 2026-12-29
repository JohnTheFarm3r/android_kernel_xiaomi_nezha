/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * mca_strategy_fg.h
 *
 * Shared state of the fuel gauge strategy driver.
 */

#ifndef __MCA_STRATEGY_FG_H__
#define __MCA_STRATEGY_FG_H__

#include <linux/device.h>
#include <linux/notifier.h>
#include <linux/power_supply.h>
#include <linux/stddef.h>
#include <linux/types.h>
#include <linux/workqueue.h>

#define FG_MASTER			0
#define FG_SLAVE			1
#define FG_NUM				2

#define FG_TYPE_SINGLE			0
#define FG_TYPE_PARALLEL		1
#define FG_TYPE_NONE			2

#define PAR_TOTAL			0
#define PAR_MASTER			1
#define PAR_SLAVE			2
#define PAR_NUM				3

#define BUCK_MAIN			0
#define WLS_MAIN			0
#define LOADSW_MAIN			0

#define STRATEGY_QUICKCHG		1
#define STRATEGY_CP			2
#define STRATEGY_WIRELESS		3
#define STRATEGY_FG			6
#define STRATEGY_JEITA			7
#define STRATEGY_BUCKCHG		0

#define CP_STATUS_WLS			0
#define QC_STATUS_STATE			2
#define QC_STATUS_VBAT_OVP		21
#define JEITA_STATUS_FV			16
#define BUCK_STATUS_CHG_TYPE		18

#define PMIC_STS_TAPER			4
#define PMIC_STS_TERMINATION		5
#define PMIC_STS_FAST			3

#define HWID_COUNTRY_GL			1
#define HWID_COUNTRY_IN			2

#define SOC_DECIMAL_MAX			16
#define EXTREME_COLD_PARA_MAX		10
#define EXTREME_COLD_CYCLE_TEMP		1
#define EXTREME_COLD_TEMP		2
#define FL4P0_CYCLE_MAX			5
#define FL4P0_TEMP_MAX			7
#define DOD_WEIGHT_NUM			3
#define VACC_SAMPLE_NUM			3
#define SMOOTH_CURR_UNIT_NUM		4
#define SMOOTH_VOL_OFFSET_NUM		5
#define SMOOTH_TEMP_UNIT_NUM		2
#define SMOOTH_CHARGER_TYPE_SLOW	1
#define ISC_SAMPLE_ROWS			2
#define ISC_SAMPLE_COLS			5
#define ISC_STATE_WAIT			0
#define ISC_STATE_SAMPLE		1
#define LI_PLATING_SAMPLES1		10
#define LI_PLATING_SAMPLES2		30
#define BATT_SN_LEN			32
#define SHUTDOWN_DELAY_UEVENT_LEN	64
#define FAKE_TEMP_NONE			(-999)

#define MCA_EVENT_TYPE_BATT		2
#define MCA_EVENT_TYPE_CHARGER		4
#define MCA_EVENT_TYPE_BATT_INFO	5
#define MCA_EVENT_TYPE_THERMAL		6
#define MCA_EVENT_TYPE_PANEL		7
#define MCA_EVENT_BATT_STATUS_CHANGED	19
#define MCA_EVENT_BATT_HEALTH		21

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
};

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct fg_iterm_para {
	int temp;
	int hys;
	int iterm;
	int ffc_iterm;
};

struct strategy_fg_iterm_tbl {
	int cnt;
	struct fg_iterm_para *para;
};

struct vcutoff_para {
	int thr;
	int fw;
	int delay;
	int sw;
};

struct vcutoff_para_tbl {
	int cnt;
	struct vcutoff_para *para;
};

struct vcutoff_temp_para {
	int temp_low;
	int temp_high;
	int low_hys;
	int high_hys;
	struct vcutoff_para_tbl vcutoff;
};

struct vcutoff_cfg {
	int temp_para_size;
	int last_temp_index;
	int cur_vcutoff_index;
	int vcutoff_para_size;
	int siloss_gear;
	int i_aver_gear;
	int init_update_siloss;
	struct vcutoff_temp_para *temp_para;
};

struct fg_abnormal_count {
	int count;
	int data[4];
	int hcount;
	int hdata[4];
};

struct fg_abnormal_cov {
	int count;
	int data;
	int hcount;
	int hdata;
};

struct fg_batt_abnormal_info {
	struct fg_abnormal_count cuv;
	struct fg_abnormal_count ocd;
	int hscd[5];
	struct fg_abnormal_cov cov;
	struct fg_abnormal_cov occ;
};

struct strategy_fg_soc_decimal {
	int soc;
	int rate;
};

struct strategy_fg_extreme_cold {
	int cycle;
	int temp;
	int comp;
};

struct strategy_fg_smooth {
	int en;
	int curr_unit[SMOOTH_CURR_UNIT_NUM];
	int vol_offset[SMOOTH_VOL_OFFSET_NUM];
	int temp_unit[SMOOTH_TEMP_UNIT_NUM];
	int low_temp_unit[SMOOTH_VOL_OFFSET_NUM][SMOOTH_CURR_UNIT_NUM];
	int high_temp_unit[SMOOTH_VOL_OFFSET_NUM][SMOOTH_CURR_UNIT_NUM];
};

struct strategy_fg_vacc {
	int started;
	int count_term;
	int temp_fv;
	int cc_cv_seen;
	int idx;
	int temp[VACC_SAMPLE_NUM];
	bool calculating;
};

struct strategy_fg_vacc2 {
	int first;
	int count;
	int temp[VACC_SAMPLE_NUM];
	bool calculating;
};

struct strategy_fg_batt {
	int curr;
	int curr_mean;
	int volt;
	int volt_mean;
	int rsoc;
	int cyclecount;
	int temp;
	int original_temp;
	int extreme_cold_comp;
	int reserved;
	int soh;
	int rm;
	int fcc;
	int last_fcc;
	int raw_soc;
	int soc_boundary;
	int soc_transfer;
};

struct strategy_fg_batt_par {
	int curr;
	int volt;
	int temp;
	int original_temp;
	int rsoc;
	int rm;
	int fcc;
	int cyclecount;
	int soh;
};

struct strategy_fg_ov {
	int last_fv;
	int count;
	int report_count;
	bool ignore;
	bool reported;
};

struct isc_sample {
	s64 time;
	int temp;
	int volt;
	int curr;
	int reserved;
	int cc;
};

struct isc_detect_info {
	bool running;
	bool need_stop;
	int reserved;
	int sample_index;
	int done_cnt;
	int count;
	int state;
	struct isc_sample samples[ISC_SAMPLE_ROWS][ISC_SAMPLE_COLS];
};

struct li_plating_info {
	bool running;
	int full_count;
	int count;
	int before_full_index;
	bool stopped;
	int state;
	struct isc_sample samples1[LI_PLATING_SAMPLES1];
	struct isc_sample samples2[LI_PLATING_SAMPLES2];
};

struct strategy_fg {
	struct device *dev;
	struct delayed_work monitor_work;
	u8 reserved0[104];
	struct delayed_work delay_reset_full_flag_work;
	struct delayed_work dtpt_monitor_work;
	struct delayed_work fl4p0_calibration_work;
	struct delayed_work force_report_full_work;
	struct delayed_work batt_abnormal_dfx_work;
	struct delayed_work isc_detect_work;
	struct delayed_work isc_detect_2_work;
	struct delayed_work li_plating_work;
	struct delayed_work update_vcoutoff_v2_work;
	struct delayed_work startup_shutdown_work;
	struct delayed_work soc_not_full_dfx_work;
	struct delayed_work batt_overvoltage_dfx_work;
	struct delayed_work check_vbat_empty_work;
	struct notifier_block panel_nb;
	struct notifier_block thermal_nb;
	int report_full_rsoc;
	int fg_type;
	int soc_proportion;
	int soc_proportion_c;
	u8 reserved1[20];
	int soc_decimal_len;
	int adapt_power;
	int support_dtpt;
	int cool_threshold;
	int charge_full_design;
	int clear_cc_per_hundred;
	int show_model_by_country;
	const char *model_name;
	const char *model_name_global;
	const char *model_name_in;
	struct strategy_fg_soc_decimal soc_decimal[SOC_DECIMAL_MAX];
	int lossless_rechg_temp_low;
	int lossless_rechg_temp_high;
	int lossless_rechg_rest_time;
	int support_lossless_rechg;
	int lossless_rechg_nor;
	int support_extreme_cold;
	int extreme_cold_cnt;
	struct strategy_fg_extreme_cold extreme_cold[EXTREME_COLD_PARA_MAX];
	int support_base_flip;
	int support_pnc;
	struct strategy_fg_iterm_tbl iterm_para[FG_NUM];
	int fg_hightemp_vterm;
	int force_full_hys;
	int force_full_high_hys;
	int normal_force_full_hys;
	int support_fl4p0;
	int support_normal_early_done_rechg;
	int early_done_rechg_rsoc_min;
	int early_done_rechg_rsoc_max;
	int early_done_rechg_rest_time;
	int fl4p0_ffc_safe_iterm[FL4P0_CYCLE_MAX][FL4P0_TEMP_MAX];
	int vterm_delta;
	int force_vterm_delta;
	int support_batt_xvdd_dfx;
	int capacity_comp;
	int support_dynamic_capacity_comp;
	bool support_clear_cycle;
	bool support_battery_safe_v1;
	struct strategy_fg_smooth smooth;
	struct delayed_work calculate_vacc_work;
	struct delayed_work calculate_vacc2_work;
	struct strategy_fg_vacc vacc;
	struct strategy_fg_vacc2 vacc2;
	int hw_rechg_thr;
	int vacc_value;
	bool support_pmic_vacc;
	int pmic_vacc_hys_h;
	int pmic_vacc_hys_l;
	int pmic_vacc_vol_hys_l;
	bool support_pmic_cp_dynamic;
	int vacc_mode;
	bool vacc2_done;
	bool fg_init_ok;
	int batt_status;
	s64 suspend_time;
	bool fg_error;
	int fg_error_cnt;
	bool charging_done;
	bool recharging;
	bool lossless_recharge;
	s64 term_recharge_time;
	bool is_eu_model;
	bool smooth_full;
	int charger_type;
	bool apd_update;
	int apd_max_power;
	bool voter_ok;
	struct mca_votable *chg_en_votable;
	struct mca_votable *term_volt_votable;
	struct mca_votable *term_curr_votable;
	struct mca_votable *buck_fcc_votable;
	struct mca_votable *flip_fcc_votable;
	struct mca_votable *input_suspend_votable;
	struct strategy_fg_batt batt;
	int mapped_soc;
	int mapped_soc_decimal;
	int ui_soc;
	int real_soc_decimal;
	int verify_slave_flag;
	int dc;
	int health;
	int board_temp;
	s64 plugin_time;
	s64 unplug_time;
	bool keep_full_flag;
	s64 xmpps_initialtime;
	int xmpps_initialrm;
	int xmpps_initialsoc;
	bool slow_charger_reported;
	struct power_supply *batt_psy;
	bool fastcharge;
	bool screen_on;
	int dod_count;
	int vcutoff_fw;
	int vcutoff_shutdown_delay;
	int vcutoff_sw;
	bool vbatt_empty;
	bool vbat_empty_work_queued;
	bool support_cc_vcutoff;
	bool support_dod_vcutoff;
	bool support_dod_vcutoff_v2;
	bool support_vpack_low_shutdown;
	bool support_full_design_gl;
	bool support_normal_force_full;
	int dod_weight[DOD_WEIGHT_NUM];
	struct vcutoff_cfg dod_cfg;
	struct vcutoff_cfg cc_cfg;
	int fake_bap_match;
	int fake_soc;
	int fake_temp;
	int fake_dod_count;
	bool enable_rollback;
	int authentic;
	int slave_authentic;
	struct strategy_fg_batt_par par[PAR_NUM];
	int update_period;
	int monitor_interval;
	int pack_vbat;
	int pack_ibat;
	int pack_tbat;
	int last_cycle_hundred;
	int fl4p0_cal_temp;
	bool force_full_sent;
	bool power_present;
	bool wls_online;
	bool usb_online;
	bool resume_update;
	bool boot_update;
	bool co_set[FG_NUM];
	bool co_reset;
	bool par_force_full_sent[FG_NUM];
	int term_curr[FG_NUM];
	bool soc_delt_saved;
	bool first_termination;
	bool force_full_pending;
	bool soft_term_pending;
	bool fl4p0_cal_done;
	bool self_equal[FG_NUM];
	u8 self_equal_count[FG_NUM];
	int self_equal_max_count;
	bool fg_probe_ok[FG_NUM];
	bool fg_error_dual[FG_NUM];
	int last_para_term;
	int batt_emerg_level;
	bool batt_emerg_check;
	char batt_emerg_sn[BATT_SN_LEN + 1];
	bool vcutoff_increase;
	int soc_not_full_count;
	int once_lossless_recharge;
	s64 charging_done_time;
	int recharge_rest_time;
	bool recharge_once;
	bool recharge_once_eu;
	bool fast_mode_en;
	struct strategy_fg_ov ov;
	int capa_comp_refresh;
	bool shutdown_delay_en;
	int shutdown_delay_confirm_count;
	struct isc_detect_info isc1;
	struct isc_detect_info isc2;
	struct li_plating_info li_plating;
	bool has_second_supplier_para;
	bool fastcharge_req;
};

static_assert(offsetof(struct strategy_fg, dev) == 0);
static_assert(offsetof(struct strategy_fg, monitor_work) == 8);
static_assert(offsetof(struct strategy_fg, delay_reset_full_flag_work) == 216);
static_assert(offsetof(struct strategy_fg, dtpt_monitor_work) == 320);
static_assert(offsetof(struct strategy_fg, fl4p0_calibration_work) == 424);
static_assert(offsetof(struct strategy_fg, force_report_full_work) == 528);
static_assert(offsetof(struct strategy_fg, batt_abnormal_dfx_work) == 632);
static_assert(offsetof(struct strategy_fg, isc_detect_work) == 736);
static_assert(offsetof(struct strategy_fg, isc_detect_2_work) == 840);
static_assert(offsetof(struct strategy_fg, li_plating_work) == 944);
static_assert(offsetof(struct strategy_fg, update_vcoutoff_v2_work) == 1048);
static_assert(offsetof(struct strategy_fg, startup_shutdown_work) == 1152);
static_assert(offsetof(struct strategy_fg, soc_not_full_dfx_work) == 1256);
static_assert(offsetof(struct strategy_fg, batt_overvoltage_dfx_work) == 1360);
static_assert(offsetof(struct strategy_fg, check_vbat_empty_work) == 1464);
static_assert(offsetof(struct strategy_fg, panel_nb) == 1568);
static_assert(offsetof(struct strategy_fg, thermal_nb) == 1592);
static_assert(offsetof(struct strategy_fg, report_full_rsoc) == 1616);
static_assert(offsetof(struct strategy_fg, fg_type) == 1620);
static_assert(offsetof(struct strategy_fg, soc_proportion) == 1624);
static_assert(offsetof(struct strategy_fg, soc_proportion_c) == 1628);
static_assert(offsetof(struct strategy_fg, soc_decimal_len) == 1652);
static_assert(offsetof(struct strategy_fg, adapt_power) == 1656);
static_assert(offsetof(struct strategy_fg, support_dtpt) == 1660);
static_assert(offsetof(struct strategy_fg, cool_threshold) == 1664);
static_assert(offsetof(struct strategy_fg, charge_full_design) == 1668);
static_assert(offsetof(struct strategy_fg, clear_cc_per_hundred) == 1672);
static_assert(offsetof(struct strategy_fg, show_model_by_country) == 1676);
static_assert(offsetof(struct strategy_fg, model_name) == 1680);
static_assert(offsetof(struct strategy_fg, model_name_global) == 1688);
static_assert(offsetof(struct strategy_fg, model_name_in) == 1696);
static_assert(offsetof(struct strategy_fg, soc_decimal) == 1704);
static_assert(offsetof(struct strategy_fg, lossless_rechg_temp_low) == 1832);
static_assert(offsetof(struct strategy_fg, lossless_rechg_temp_high) == 1836);
static_assert(offsetof(struct strategy_fg, lossless_rechg_rest_time) == 1840);
static_assert(offsetof(struct strategy_fg, support_lossless_rechg) == 1844);
static_assert(offsetof(struct strategy_fg, lossless_rechg_nor) == 1848);
static_assert(offsetof(struct strategy_fg, support_extreme_cold) == 1852);
static_assert(offsetof(struct strategy_fg, extreme_cold_cnt) == 1856);
static_assert(offsetof(struct strategy_fg, extreme_cold) == 1860);
static_assert(offsetof(struct strategy_fg, support_base_flip) == 1980);
static_assert(offsetof(struct strategy_fg, support_pnc) == 1984);
static_assert(offsetof(struct strategy_fg, iterm_para) == 1992);
static_assert(offsetof(struct strategy_fg, fg_hightemp_vterm) == 2024);
static_assert(offsetof(struct strategy_fg, force_full_hys) == 2028);
static_assert(offsetof(struct strategy_fg, force_full_high_hys) == 2032);
static_assert(offsetof(struct strategy_fg, normal_force_full_hys) == 2036);
static_assert(offsetof(struct strategy_fg, support_fl4p0) == 2040);
static_assert(offsetof(struct strategy_fg, support_normal_early_done_rechg) == 2044);
static_assert(offsetof(struct strategy_fg, early_done_rechg_rsoc_min) == 2048);
static_assert(offsetof(struct strategy_fg, early_done_rechg_rsoc_max) == 2052);
static_assert(offsetof(struct strategy_fg, early_done_rechg_rest_time) == 2056);
static_assert(offsetof(struct strategy_fg, fl4p0_ffc_safe_iterm) == 2060);
static_assert(offsetof(struct strategy_fg, vterm_delta) == 2200);
static_assert(offsetof(struct strategy_fg, force_vterm_delta) == 2204);
static_assert(offsetof(struct strategy_fg, support_batt_xvdd_dfx) == 2208);
static_assert(offsetof(struct strategy_fg, capacity_comp) == 2212);
static_assert(offsetof(struct strategy_fg, support_dynamic_capacity_comp) == 2216);
static_assert(offsetof(struct strategy_fg, support_clear_cycle) == 2220);
static_assert(offsetof(struct strategy_fg, support_battery_safe_v1) == 2221);
static_assert(offsetof(struct strategy_fg, smooth) == 2224);
static_assert(offsetof(struct strategy_fg, calculate_vacc_work) == 2432);
static_assert(offsetof(struct strategy_fg, calculate_vacc2_work) == 2536);
static_assert(offsetof(struct strategy_fg, vacc) == 2640);
static_assert(offsetof(struct strategy_fg, vacc.calculating) == 2672);
static_assert(offsetof(struct strategy_fg, vacc2) == 2676);
static_assert(offsetof(struct strategy_fg, vacc2.calculating) == 2696);
static_assert(offsetof(struct strategy_fg, hw_rechg_thr) == 2700);
static_assert(offsetof(struct strategy_fg, vacc_value) == 2704);
static_assert(offsetof(struct strategy_fg, support_pmic_vacc) == 2708);
static_assert(offsetof(struct strategy_fg, pmic_vacc_hys_h) == 2712);
static_assert(offsetof(struct strategy_fg, pmic_vacc_hys_l) == 2716);
static_assert(offsetof(struct strategy_fg, pmic_vacc_vol_hys_l) == 2720);
static_assert(offsetof(struct strategy_fg, support_pmic_cp_dynamic) == 2724);
static_assert(offsetof(struct strategy_fg, vacc_mode) == 2728);
static_assert(offsetof(struct strategy_fg, vacc2_done) == 2732);
static_assert(offsetof(struct strategy_fg, fg_init_ok) == 2733);
static_assert(offsetof(struct strategy_fg, batt_status) == 2736);
static_assert(offsetof(struct strategy_fg, suspend_time) == 2744);
static_assert(offsetof(struct strategy_fg, fg_error) == 2752);
static_assert(offsetof(struct strategy_fg, fg_error_cnt) == 2756);
static_assert(offsetof(struct strategy_fg, charging_done) == 2760);
static_assert(offsetof(struct strategy_fg, recharging) == 2761);
static_assert(offsetof(struct strategy_fg, lossless_recharge) == 2762);
static_assert(offsetof(struct strategy_fg, term_recharge_time) == 2768);
static_assert(offsetof(struct strategy_fg, is_eu_model) == 2776);
static_assert(offsetof(struct strategy_fg, smooth_full) == 2777);
static_assert(offsetof(struct strategy_fg, charger_type) == 2780);
static_assert(offsetof(struct strategy_fg, apd_update) == 2784);
static_assert(offsetof(struct strategy_fg, apd_max_power) == 2788);
static_assert(offsetof(struct strategy_fg, voter_ok) == 2792);
static_assert(offsetof(struct strategy_fg, chg_en_votable) == 2800);
static_assert(offsetof(struct strategy_fg, term_volt_votable) == 2808);
static_assert(offsetof(struct strategy_fg, term_curr_votable) == 2816);
static_assert(offsetof(struct strategy_fg, buck_fcc_votable) == 2824);
static_assert(offsetof(struct strategy_fg, flip_fcc_votable) == 2832);
static_assert(offsetof(struct strategy_fg, input_suspend_votable) == 2840);
static_assert(offsetof(struct strategy_fg, batt) == 2848);
static_assert(offsetof(struct strategy_fg, batt.extreme_cold_comp) == 2880);
static_assert(offsetof(struct strategy_fg, batt.soh) == 2888);
static_assert(offsetof(struct strategy_fg, batt.raw_soc) == 2904);
static_assert(offsetof(struct strategy_fg, batt.soc_transfer) == 2912);
static_assert(offsetof(struct strategy_fg, mapped_soc) == 2916);
static_assert(offsetof(struct strategy_fg, mapped_soc_decimal) == 2920);
static_assert(offsetof(struct strategy_fg, ui_soc) == 2924);
static_assert(offsetof(struct strategy_fg, real_soc_decimal) == 2928);
static_assert(offsetof(struct strategy_fg, verify_slave_flag) == 2932);
static_assert(offsetof(struct strategy_fg, dc) == 2936);
static_assert(offsetof(struct strategy_fg, health) == 2940);
static_assert(offsetof(struct strategy_fg, board_temp) == 2944);
static_assert(offsetof(struct strategy_fg, plugin_time) == 2952);
static_assert(offsetof(struct strategy_fg, unplug_time) == 2960);
static_assert(offsetof(struct strategy_fg, keep_full_flag) == 2968);
static_assert(offsetof(struct strategy_fg, xmpps_initialtime) == 2976);
static_assert(offsetof(struct strategy_fg, xmpps_initialrm) == 2984);
static_assert(offsetof(struct strategy_fg, xmpps_initialsoc) == 2988);
static_assert(offsetof(struct strategy_fg, slow_charger_reported) == 2992);
static_assert(offsetof(struct strategy_fg, batt_psy) == 3000);
static_assert(offsetof(struct strategy_fg, fastcharge) == 3008);
static_assert(offsetof(struct strategy_fg, screen_on) == 3009);
static_assert(offsetof(struct strategy_fg, dod_count) == 3012);
static_assert(offsetof(struct strategy_fg, vcutoff_fw) == 3016);
static_assert(offsetof(struct strategy_fg, vcutoff_shutdown_delay) == 3020);
static_assert(offsetof(struct strategy_fg, vcutoff_sw) == 3024);
static_assert(offsetof(struct strategy_fg, vbatt_empty) == 3028);
static_assert(offsetof(struct strategy_fg, vbat_empty_work_queued) == 3029);
static_assert(offsetof(struct strategy_fg, support_cc_vcutoff) == 3030);
static_assert(offsetof(struct strategy_fg, support_dod_vcutoff) == 3031);
static_assert(offsetof(struct strategy_fg, support_dod_vcutoff_v2) == 3032);
static_assert(offsetof(struct strategy_fg, support_vpack_low_shutdown) == 3033);
static_assert(offsetof(struct strategy_fg, support_full_design_gl) == 3034);
static_assert(offsetof(struct strategy_fg, support_normal_force_full) == 3035);
static_assert(offsetof(struct strategy_fg, dod_weight) == 3036);
static_assert(offsetof(struct strategy_fg, dod_cfg) == 3048);
static_assert(offsetof(struct strategy_fg, dod_cfg.siloss_gear) == 3064);
static_assert(offsetof(struct strategy_fg, dod_cfg.i_aver_gear) == 3068);
static_assert(offsetof(struct strategy_fg, dod_cfg.init_update_siloss) == 3072);
static_assert(offsetof(struct strategy_fg, dod_cfg.temp_para) == 3080);
static_assert(offsetof(struct strategy_fg, cc_cfg) == 3088);
static_assert(offsetof(struct strategy_fg, cc_cfg.temp_para) == 3120);
static_assert(offsetof(struct strategy_fg, fake_bap_match) == 3128);
static_assert(offsetof(struct strategy_fg, fake_soc) == 3132);
static_assert(offsetof(struct strategy_fg, fake_temp) == 3136);
static_assert(offsetof(struct strategy_fg, fake_dod_count) == 3140);
static_assert(offsetof(struct strategy_fg, enable_rollback) == 3144);
static_assert(offsetof(struct strategy_fg, authentic) == 3148);
static_assert(offsetof(struct strategy_fg, slave_authentic) == 3152);
static_assert(offsetof(struct strategy_fg, par) == 3156);
static_assert(offsetof(struct strategy_fg, update_period) == 3264);
static_assert(offsetof(struct strategy_fg, monitor_interval) == 3268);
static_assert(offsetof(struct strategy_fg, pack_vbat) == 3272);
static_assert(offsetof(struct strategy_fg, pack_ibat) == 3276);
static_assert(offsetof(struct strategy_fg, pack_tbat) == 3280);
static_assert(offsetof(struct strategy_fg, last_cycle_hundred) == 3284);
static_assert(offsetof(struct strategy_fg, fl4p0_cal_temp) == 3288);
static_assert(offsetof(struct strategy_fg, force_full_sent) == 3292);
static_assert(offsetof(struct strategy_fg, power_present) == 3293);
static_assert(offsetof(struct strategy_fg, wls_online) == 3294);
static_assert(offsetof(struct strategy_fg, usb_online) == 3295);
static_assert(offsetof(struct strategy_fg, resume_update) == 3296);
static_assert(offsetof(struct strategy_fg, boot_update) == 3297);
static_assert(offsetof(struct strategy_fg, co_set) == 3298);
static_assert(offsetof(struct strategy_fg, co_reset) == 3300);
static_assert(offsetof(struct strategy_fg, par_force_full_sent) == 3301);
static_assert(offsetof(struct strategy_fg, term_curr) == 3304);
static_assert(offsetof(struct strategy_fg, soc_delt_saved) == 3312);
static_assert(offsetof(struct strategy_fg, first_termination) == 3313);
static_assert(offsetof(struct strategy_fg, force_full_pending) == 3314);
static_assert(offsetof(struct strategy_fg, soft_term_pending) == 3315);
static_assert(offsetof(struct strategy_fg, fl4p0_cal_done) == 3316);
static_assert(offsetof(struct strategy_fg, self_equal) == 3317);
static_assert(offsetof(struct strategy_fg, self_equal_count) == 3319);
static_assert(offsetof(struct strategy_fg, self_equal_max_count) == 3324);
static_assert(offsetof(struct strategy_fg, fg_probe_ok) == 3328);
static_assert(offsetof(struct strategy_fg, fg_error_dual) == 3330);
static_assert(offsetof(struct strategy_fg, last_para_term) == 3332);
static_assert(offsetof(struct strategy_fg, batt_emerg_level) == 3336);
static_assert(offsetof(struct strategy_fg, batt_emerg_check) == 3340);
static_assert(offsetof(struct strategy_fg, batt_emerg_sn) == 3341);
static_assert(offsetof(struct strategy_fg, vcutoff_increase) == 3374);
static_assert(offsetof(struct strategy_fg, soc_not_full_count) == 3376);
static_assert(offsetof(struct strategy_fg, once_lossless_recharge) == 3380);
static_assert(offsetof(struct strategy_fg, charging_done_time) == 3384);
static_assert(offsetof(struct strategy_fg, recharge_rest_time) == 3392);
static_assert(offsetof(struct strategy_fg, recharge_once) == 3396);
static_assert(offsetof(struct strategy_fg, recharge_once_eu) == 3397);
static_assert(offsetof(struct strategy_fg, fast_mode_en) == 3398);
static_assert(offsetof(struct strategy_fg, ov) == 3400);
static_assert(offsetof(struct strategy_fg, capa_comp_refresh) == 3416);
static_assert(offsetof(struct strategy_fg, shutdown_delay_en) == 3420);
static_assert(offsetof(struct strategy_fg, shutdown_delay_confirm_count) == 3424);
static_assert(offsetof(struct strategy_fg, isc1) == 3432);
static_assert(offsetof(struct strategy_fg, isc1.done_cnt) == 3444);
static_assert(offsetof(struct strategy_fg, isc1.state) == 3452);
static_assert(offsetof(struct strategy_fg, isc1.samples) == 3456);
static_assert(offsetof(struct strategy_fg, isc2) == 3776);
static_assert(offsetof(struct strategy_fg, li_plating) == 4120);
static_assert(offsetof(struct strategy_fg, li_plating.stopped) == 4136);
static_assert(offsetof(struct strategy_fg, li_plating.state) == 4140);
static_assert(offsetof(struct strategy_fg, li_plating.samples1) == 4144);
static_assert(offsetof(struct strategy_fg, li_plating.samples2) == 4464);
static_assert(offsetof(struct strategy_fg, has_second_supplier_para) == 5424);
static_assert(offsetof(struct strategy_fg, fastcharge_req) == 5425);
static_assert(sizeof(struct strategy_fg) == 5432);

int strategy_soc_smooth_parse_dt(struct strategy_fg *info);
int fg_ui_soc_smooth(struct strategy_fg *info, bool prohibit_jump);
int mca_battery_shutdown_reparsing_for_second_supplier(void *data);
int mca_battery_shutdown_parse_dt(void *data);
int mca_battery_shutdown_update_cc_para(void *data, int *fw, int *delay, int *sw);
int mca_battery_shutdown_update_vcutoff_para(void *data);
void strategy_update_vcoutoff_v2_work(struct work_struct *work);
int mca_battery_shutdown_check_shutdown_delay(void *data, int *ui_soc);
void stop_isc_detect_work(struct isc_detect_info *isc);
void strategy_isc_detect_work(struct work_struct *work);
void mca_strategy_start_isc_detect_2_work(void *data);
void stop_isc_detect_2_work(struct isc_detect_info *isc);
void strategy_isc_detect_2_work(struct work_struct *work);
int mca_strategy_check_li_plating(void *data);
void stop_li_plating_detect_work(struct li_plating_info *li);
void strategy_li_plating_work(struct work_struct *work);

extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 default_val) __weak;
extern int mca_parse_dts_s32(struct device_node *np, const char *name, s32 *val,
			     s32 default_val) __weak;
extern int mca_parse_dts_u32_index(struct device_node *np, const char *name, int idx,
				   u32 *val) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern int mca_parse_dts_string(struct device_node *np, const char *name,
				const char **out) __weak;
extern int mca_parse_dts_string_array(struct device_node *np, const char *name, u32 *val,
				      int max_rows, int cols) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int cols) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **out) __weak;
extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool en, int val) __weak;
extern int mca_vote_override(struct mca_votable *votable, const char *client, bool en,
			     int val) __weak;
extern int mca_get_effective_result(struct mca_votable *votable) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern int mca_rerun_election(struct mca_votable *votable) __weak;
extern void mca_queue_delayed_work(struct delayed_work *work, unsigned long delay) __weak;
extern void mca_mod_delayed_work(struct delayed_work *work, unsigned long delay) __weak;
extern int mca_event_block_notify(int type, unsigned long event, void *data) __weak;
extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern void mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern int mca_charge_mievent_report(int event, int *params, int num) __weak;
extern int mca_charge_mievent_set_state(int state, int event) __weak;
extern int mca_strategy_ops_register(int type,
				     int (*process_event)(int event, int value, void *data),
				     void *get_status, void *set_status, void *data) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_smartchg_get_limit_soc(void) __weak;
extern int mca_smartchg_is_extreme_cold_enabled(void) __weak;
extern void mca_smartchg_set_batt_emerg_soc_limit(int soc) __weak;
extern void mca_bmd_force_detection(void) __weak;
extern bool mca_qcom_smem_is_zero_speed(void) __weak;
extern int strategy_class_fg_ops_set_charging_done(bool done) __weak;
extern int strategy_class_fg_set_fastcharge(bool en) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_is_chip_ok(void) __weak;
extern int charger_partition_get_eu_model(bool *eu_model) __weak;
extern int charger_partition_read_batt_emerg_sn(char *sn) __weak;
extern int charger_partition_write_batt_emerg_sn(char *sn) __weak;
extern int charger_partition_read_batt_safe_vlim(int *vlim) __weak;
extern int charger_partition_read_batt_safe_ilim(int *ilim) __weak;
extern int charger_partition_write_batt_safe_vlim(int vlim) __weak;
extern int charger_partition_write_batt_safe_ilim(int ilim) __weak;
extern int charger_partition_read_ocd_count(int *ocd, int *hocd) __weak;
extern int charger_partition_read_cuv_count(int *cuv, int *hcuv) __weak;
extern int charger_partition_read_hscd_count(int *hscd) __weak;
extern int charger_partition_write_ocd_count(int ocd, int hocd) __weak;
extern int charger_partition_write_cuv_count(int cuv, int hcuv) __weak;
extern int charger_partition_write_hcsd_count(int hscd) __weak;
extern int protocol_class_get_adapter_max_power(int port, int *power) __weak;
extern int platform_class_cp_get_batovp_th(int role, int *val) __weak;
extern int platform_class_loadsw_set_lowpower_mode(int role, bool en) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_chg_status(int role, int *status) __weak;
extern int platform_class_buckchg_ops_get_hw_rechg_threshold(int role, int *val) __weak;
extern int platform_class_buckchg_ops_set_hw_rechg_threshold(int role, int val) __weak;
extern int platform_class_buckchg_ops_set_usb_aicl_start_at_max(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_restart_aicl(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_rerun_pmic(int role) __weak;
extern int platform_class_buckchg_ops_get_term_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_pack_vbat(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_pack_ibat(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_pack_tbat(int role, int *val) __weak;
extern int platform_fg_ops_probe_ok(int role, bool *ok) __weak;
extern int platform_fg_ops_get_error_state(int role, bool *err) __weak;
extern int platform_fg_ops_get_batt_info(int role, struct strategy_fg_batt_par *info) __weak;
extern int platform_fg_ops_get_rsoc(int role, int *val) __weak;
extern int platform_fg_ops_get_curr(int role, int *val) __weak;
extern int platform_fg_ops_get_volt(int role, int *val) __weak;
extern int platform_fg_ops_get_temp(int role, int *val) __weak;
extern int platform_fg_ops_set_temp(int role, int val) __weak;
extern int platform_fg_ops_get_original_temp(int role, int *val) __weak;
extern int platform_fg_ops_get_cyclecount(int role, int *val) __weak;
extern int platform_fg_ops_get_soh(int role, int *val) __weak;
extern int platform_fg_ops_get_ui_soh(int role, int *val) __weak;
extern int platform_fg_ops_get_rm(int role, int *val) __weak;
extern int platform_fg_ops_get_fcc(int role, int *val) __weak;
extern int platform_fg_ops_get_fcc_default(int role, int *val) __weak;
extern int platform_fg_ops_get_full_design(int role, int *val) __weak;
extern int platform_fg_ops_get_fastcharge(int role, int *val) __weak;
extern int platform_fg_ops_set_fastcharge(int role, bool en) __weak;
extern int platform_fg_ops_get_authentic(int role, int *val) __weak;
extern int platform_fg_ops_set_authentic(int role, int val) __weak;
extern int platform_fg_ops_get_verify_digest(int role, char *buf) __weak;
extern int platform_fg_ops_set_verify_digest(int role, const char *buf) __weak;
extern int platform_fg_ops_get_adapt_power(int role, int *val) __weak;
extern int platform_fg_ops_get_batt_sn(int role, char *sn) __weak;
extern int platform_fg_ops_get_batt_cell_info(int role, const char **name) __weak;
extern int platform_fg_ops_get_batt_qmax(int role, int *val) __weak;
extern int platform_fg_ops_get_batt_abnormal_info(int role,
						  struct fg_batt_abnormal_info *info) __weak;
extern int platform_fg_ops_get_calc_rvalue(int role) __weak;
extern int platform_fg_ops_get_calibration_charge_energy(int role, int *val) __weak;
extern int platform_fg_ops_get_calibration_ffc_iterm(int role, int *val) __weak;
extern int platform_fg_ops_get_real_supplement_energy(int role, int *val) __weak;
extern int platform_fg_ops_get_cc_coulomb_integral(int role, int *val) __weak;
extern int platform_fg_ops_get_clear_cycle_flag(int role, int *val) __weak;
extern int platform_fg_ops_set_clear_cycle(int role) __weak;
extern int platform_fg_ops_set_clear_count_data(int role) __weak;
extern int platform_fg_ops_get_count_level1(int role, int *val) __weak;
extern int platform_fg_ops_get_count_level2(int role, int *val) __weak;
extern int platform_fg_ops_get_count_level3(int role, int *val) __weak;
extern int platform_fg_ops_get_count_lowtemp(int role, int *val) __weak;
extern int platform_fg_ops_get_dod_count(int role) __weak;
extern int platform_fg_ops_get_csd_flag(int role, int *val) __weak;
extern int platform_fg_ops_get_cutoff_voltage(int role, int *val) __weak;
extern int platform_fg_ops_set_cutoff_voltage(int role, int val) __weak;
extern int platform_fg_ops_set_reboot_vol_thr(int role, int val) __weak;
extern int platform_fg_ops_get_fast_mode_times(int role, int *val) __weak;
extern int platform_fg_ops_set_fast_mode_times(int role, int val) __weak;
extern int platform_fg_ops_get_fc(int role, u8 *val) __weak;
extern int platform_fg_ops_set_co(int role, int val) __weak;
extern int platform_fg_ops_get_fg_vendor(int role, int *val) __weak;
extern int platform_fg_ops_fl4p0_enable_check(int role) __weak;
extern int platform_fg_ops_get_iaver(int role, int *val) __weak;
extern int platform_fg_ops_get_vsiloss(int role, int *val) __weak;
extern int platform_fg_ops_get_isc_alert_level(int role, int *val) __weak;
extern int platform_fg_ops_get_soa_alert_level(int role, int *val) __weak;
extern int platform_fg_ops_get_pack_vendor(int role, int *val) __weak;
extern int platform_fg_ops_get_temp_max(int role, int *val) __weak;
extern int platform_fg_ops_get_temp_min(int role, int *val) __weak;
extern int platform_fg_ops_set_force_report_full(int role) __weak;
extern int platform_fg_ops_update_fw(int role) __weak;

#endif /* __MCA_STRATEGY_FG_H__ */
