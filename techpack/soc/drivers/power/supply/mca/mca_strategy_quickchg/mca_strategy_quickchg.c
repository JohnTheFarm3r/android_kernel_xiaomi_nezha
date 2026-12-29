// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charge pump quick charge strategy. Negotiates PPS, PD and QC3 adapters, selects the charge
 * pump divider mode and stage from the battery tables and regulates the adapter voltage to
 * hold the target battery current.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_quick_charge"

#define STRATEGY_BUCKCHG		0
#define STRATEGY_QUICKCHG		1
#define SMARTCHG_TYPE_QUICK		2

#define MCA_EVENT_TYPE_CONNECT		0
#define MCA_EVENT_USB_ONLINE		1

#define BUCK_STATUS_ONLINE		0
#define BUCK_STATUS_CHG_TYPE		18
#define BUCK_EVENT_PPS_PTF		57

#define CP_MASTER			0
#define CP_SLAVE			1
#define CP_BOTH				2
#define BUCK_MAIN			0
#define PD_PORT				0

#define QC_PARA_MAX			16
#define PDO_MAX				7
#define BAA_VOLT_MAX			8

#define VOLT_5V				5000
#define VOLT_9V				9000
#define CP_VBUS_SAFE_MV			12000
#define STOP_VBUS_TRIES			10
#define PRE_CHECK_SOC_MAX		90
#define PRE_CHECK_ERR_MAX		11
#define OVP_TRY_EN_CP_MAX		2
#define PTF_CHECK_MAX			5
#define BASE_FLIP_OCP_LOW		3540
#define BASE_FLIP_OCP_HIGH		9280
#define QC_CMD_5V			2
#define QC_CMD_MINUS			16
#define QC_CMD_PLUS			32
#define PMIC_STS_TAPER			4
#define PMIC_STS_TERMINATION		5
#define MIEVENT_CP_OPEN_FAIL		1
#define QC_VFC_FSW_DEFAULT		480
#define CUKTECH_VID_VDO			0x2B010000A819ULL

enum qc_chg_type {
	QC_TYPE_UNKNOWN,
	QC_TYPE_HVDCP3 = 7,
	QC_TYPE_HVDCP3P5 = 8,
	QC_TYPE_PD = 10,
	QC_TYPE_PD_PPS = 11,
	QC_TYPE_PD_PPS_EX = 12,
};

enum qc_protocol {
	QC_PROTOCOL_PD = 1,
	QC_PROTOCOL_QC = 3,
};

enum qc_work_mode {
	QC_MODE_DIV1 = 1,
	QC_MODE_DIV2 = 2,
	QC_MODE_DIV4 = 4,
};

enum qc_tune_status {
	QC_TUNE_NONE,
	QC_TUNE_NO_VBUS,
	QC_TUNE_WAIT,
	QC_TUNE_UP,
	QC_TUNE_DOWN,
	QC_TUNE_OK,
	QC_TUNE_FAIL,
};

enum pdc_state {
	PDC_NONE,
	PDC_ENTRY,
	PDC_STEP_ADJUST_FCC,
	PDC_PARALLEL,
	PDC_LOW_FCC,
	PDC_CP_CHARGE_DONE,
	PDC_SWITCH_TO_PMIC,
	PDC_ABNORMAL,
};

enum qc_charge_flag {
	QC_FLAG_IDLE,
	QC_FLAG_RUNNING,
	QC_FLAG_DONE,
	QC_FLAG_ERR,
};

enum qc_event {
	QC_EV_USB_DISCONNECT = 0,
	QC_EV_USB_CONNECT = 1,
	QC_EV_CHARGER_TYPE = 5,
	QC_EV_PD_VERIFY_START = 6,
	QC_EV_WLS_REVCHG = 18,
	QC_EV_CP_VBAT_OVP = 25,
	QC_EV_CP_CBOOT_SHORT = 33,
	QC_EV_ANTIBURN = 37,
	QC_EV_BATT_MISS = 38,
	QC_EV_BATT_AUTH = 39,
	QC_EV_BATT_EMERG = 40,
	QC_EV_BATT_SAFE_LVL = 41,
	QC_EV_LPD = 42,
	QC_EV_CC_SHORT_VBUS = 44,
	QC_EV_VBAT_OVP = 45,
	QC_EV_BASE_FLIP = 46,
	QC_EV_RESTART = 50,
	QC_EV_STOP_CHARGING = 52,
	QC_EV_55 = 55,
	QC_EV_CSD_PULSE = 56,
	QC_EV_PPS_PTF = 57,
	QC_EV_EU_MODEL = 58,
	QC_EV_PLATE_SHOCK = 59,
	QC_EV_ALLOW_CHARGE = 62,
	QC_EV_TRY_QUICK = 69,
	QC_EV_SINK_SUSPEND = 70,
	QC_EV_DEBUG_SOC_LIMIT = 79,
};

enum qc_status {
	QC_STATUS_STATE = 2,
	QC_STATUS_QC_TYPE = 4,
	QC_STATUS_CURR_MAX = 5,
	QC_STATUS_POWER_MAX = 9,
	QC_STATUS_CHK_FLAGS = 10,
	QC_STATUS_11 = 11,
	QC_STATUS_12 = 12,
	QC_STATUS_IBUS = 13,
	QC_STATUS_ITERM = 14,
	QC_STATUS_TAPER_DONE = 17,
	QC_STATUS_PDC_STATE = 20,
	QC_STATUS_PDC_ACTIVE = 21,
};

struct mca_votable;

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
};

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct adapter_pdo {
	int type;
	int max_curr;
	int min_volt;
	int max_volt;
	int rsvd;
};

struct adapter_power_cap {
	int nums;
	struct adapter_pdo pdo[PDO_MAX];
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

extern int charger_partition_read_batt_safe_ilim(int *ilim) __weak;
extern int charger_partition_write_batt_safe_ilim(int ilim) __weak;
extern int mca_bmd_force_detection(void) __weak;
extern bool mca_bmd_is_batt_missing(void) __weak;
extern int mca_charge_if_ops_register(struct mca_charge_if_ops *ops) __weak;
extern int mca_charge_mievent_report(int id, void *params, int num) __weak;
extern struct mca_votable *mca_create_votable(const char *name, int type,
					      int (*cb)(struct mca_votable *votable, void *data,
							int result, const char *client),
					      int default_result, void *data) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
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
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern bool mca_strategy_is_support_pps_100w(void) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int mca_vote_override(struct mca_votable *votable, const char *client, bool enable,
			     int val) __weak;
extern int platform_class_buckchg_ops_get_bus_curr(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_chg_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_icl_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_otg_wls_mutex(int role, bool *val) __weak;
extern int platform_class_buckchg_ops_set_buck_fsw(int idx, int fsw) __weak;
extern int platform_class_buckchg_ops_set_restart_aicl(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_usb_aicl_start_at_max(int idx, bool en) __weak;
extern int platform_class_cp_dump_register(int role) __weak;
extern int platform_class_cp_enable_adc(int role, bool en) __weak;
extern int platform_class_cp_enable_busucp(int role, bool en) __weak;
extern int platform_class_cp_get_battery_voltage(int role, int *val) __weak;
extern int platform_class_cp_get_bus_current(int role, int *val) __weak;
extern int platform_class_cp_get_bus_voltage(int role, int *volt) __weak;
extern int platform_class_cp_get_charging_enabled(int role, bool *en) __weak;
extern int platform_class_cp_get_chip_vendor(int role, int *vendor) __weak;
extern int platform_class_cp_get_errorhl_stat(int role, int *stat) __weak;
extern int platform_class_cp_get_fsw(int role, int *fsw) __weak;
extern int platform_class_cp_get_fsw_step(int role, int *step) __weak;
extern int platform_class_cp_get_present(int role, bool *present) __weak;
extern int platform_class_cp_get_probe_ok(int role) __weak;
extern int platform_class_cp_get_tdie(int role, int *val) __weak;
extern int platform_class_cp_set_adjustadble_timeout(int role, int val) __weak;
extern int platform_class_cp_set_batovp_th(int role, int volt) __weak;
extern int platform_class_cp_set_charging_enable(int role, bool en) __weak;
extern int platform_class_cp_set_default_fsw(int role) __weak;
extern int platform_class_cp_set_fsw(int role, int fsw) __weak;
extern int platform_class_cp_set_mode(int role, int mode) __weak;
extern int platform_class_loadsw_set_ibat_limit(int idx, int curr) __weak;
extern int platform_fg_ops_get_batt_cell_info(int role, const char **name) __weak;
extern int platform_fg_ops_get_curr(int idx, int *curr) __weak;
extern int platform_fg_ops_get_device_name(int role, const char **name) __weak;
extern int platform_fg_ops_get_error_state(int role, bool *err) __weak;
extern int platform_fg_ops_get_temp(int idx, int *temp) __weak;
extern int platform_fg_ops_get_volt(int idx, int *volt) __weak;
extern int protocol_class_get_adapter_power_cap(int port, struct adapter_power_cap *cap) __weak;
extern int protocol_class_get_adapter_pps_ptf(int protocol, int *ptf) __weak;
extern int protocol_class_pd_get_otg_plugin_status(int port, u8 *val) __weak;
extern int protocol_class_pd_get_port_num(void) __weak;
extern int protocol_class_pd_get_product_vdo(int port, u32 *val) __weak;
extern int protocol_class_pd_get_support_keep_pdo(int port, int *support) __weak;
extern int protocol_class_pd_get_usb_vendor_id(int port, u32 *vid) __weak;
extern int protocol_class_pd_get_zimi_cypress_flag(int port, int *flag) __weak;
extern int protocol_class_pd_set_fixed_volt(int port, int mv) __weak;
extern int protocol_class_qc_set_volt(int idx, int volt, int curr) __weak;
extern int protocol_class_qc_set_volt_cmd(int idx, int cmd) __weak;
extern int protocol_class_set_adapter_volt_and_curr(int port, int mv, int ma) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int strategy_class_fg_get_is_support_fast_mode(bool *support) __weak;
extern bool strategy_class_fg_is_chip_ok(void) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_cyclecount(int *count) __weak;
extern int strategy_class_fg_ops_get_rsoc(int *rsoc) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_is_init_ok(void) __weak;
extern int strategy_class_fg_ops_is_vacc2_ok(void) __weak;
extern int strategy_class_fg_ops_is_vacc_ok(void) __weak;
extern int strategy_class_fg_ops_set_charging_done(int done) __weak;
extern int strategy_class_fg_set_fastcharge(int en) __weak;

#define QC_DIV_NUM			3

struct qc_vstep {
	int ratio;
	int cycle_max;
	int cap_min;
	int vgap_min;
	int step;
};

struct qc_pair {
	int first;
	int second;
};

struct qc_enable_cp {
	int para[3];
};

struct qc_enable_cp_pdc {
	int para[4];
};

struct qc_third_pps {
	int vid;
	int vdo;
	int max_power;
	int enable_cp;
	int max_volt;
	int max_curr;
};

struct qc_pps_filter {
	int min_volt;
	int max_volt;
	int max_curr;
	int ratio;
};

struct qc_volt_ent {
	int volt;
	int cur_max;
	int cur_min;
};

struct qc_volt_para {
	int cnt;
	int *skip;
	struct qc_volt_ent *ent;
};

struct qc_temp_para {
	int temp_low;
	int temp_high;
	int hys_low;
	int hys_high;
	int max_cur;
	struct qc_volt_para volt;
	struct qc_volt_para ffc_volt;
};

struct qc_temp_tbl {
	int cnt;
	struct qc_temp_para *para;
};

struct qc_src_cap {
	int mode_mask;
	int type;
	int max_curr;
	int min_volt;
	int max_volt;
	int rsvd;
};

struct qc_queue {
	int *buf;
	int size;
	int count;
	int index;
	int sum;
	int avg;
};

struct qc_baa_hdr {
	int type;
	int ffc;
	int idx;
	int temp_low;
	int temp_high;
	int size;
	struct qc_volt_ent ent[];
};

struct quick_charge_info {
	struct device *dev;
	struct mca_votable *input_suspend_votable;
	struct mca_votable *buck_input_votable;
	struct mca_votable *buck_fcc_votable;
	struct mca_votable *buck_chg_en_votable;
	struct mca_votable *iterm_votable;
	struct mca_votable *vterm_votable;
	union {
		struct delayed_work monitor_work;
		u8 monitor_work_space[104];
	};
	union {
		struct delayed_work pps_ptf_work;
		u8 pps_ptf_work_space[104];
	};
	union {
		struct delayed_work vfc_work;
		u8 vfc_work_space[104];
	};
	union {
		struct delayed_work delay_enable_pmic_work;
		u8 delay_enable_pmic_work_space[104];
	};
	union {
		struct delayed_work ovp_monitor_work;
		u8 ovp_monitor_work_space[104];
	};
	union {
		struct notifier_block reboot_nb;
		u8 reboot_nb_space[24];
	};
	struct mca_votable *div1_single_votable;
	struct mca_votable *div1_multi_votable;
	struct mca_votable *div2_single_votable;
	struct mca_votable *div2_multi_votable;
	struct mca_votable *div4_single_votable;
	struct mca_votable *div4_multi_votable;
	struct mca_votable *curr_max_votable;
	struct mca_votable *chg_disable_votable;
	struct mca_votable *chg_en_votable;
	struct mca_votable *single_chg_cur_votable;
	struct mca_votable *multi_chg_cur_votable;
	struct mca_votable *thermal_flip_votable;
	int smartchg_delta_fv;
	int smartchg_delta_ichg;
	int pwr_boost_sts;
	int batt_type;
	int cp_type;
	int min_vbat;
	int max_vbat;
	int recharge_vbat;
	int die_temp_max;
	int adp_temp_max;
	int div_delta_ibat[3];
	int div_delta_volt[3];
	int div_single_curr[3];
	int div_max_curr[3];
	u8 pad_784[4];
	int non_mi_pps_max_curr[3];
	int open_path_th[3];
	int multi_ibus_th[3];
	int again_multi_ibus_th[3];
	int ibus_inc_hys[3];
	int ibus_dec_hys[3];
	int ibus_compensation[3];
	int adapter_ibus_compensation;
	int support_mode;
	bool is_qc;
	int qc3_max_vbus;
	int qc3p5_max_vbus;
	int qc3_ibat_max;
	int qc3_max_ibus;
	int qc3p5_max_ibus;
	int qc3p5_ibat_max;
	u8 pad_908[4];
	int qc_taper_soc_thr;
	u8 pad_916[4];
	int qc_vterm;
	int qc3_taper_vol_hys;
	int qc3p5_taper_vol_hys;
	int pps_taper_vol_hys;
	int taper_cnt;
	int hardware_cv;
	int has_global_batt_para;
	bool use_terminate_staged;
	int curr_terminate_hys;
	int terminate_staged[4];
	bool taper_done_no_retry;
	bool switch_to_pmic;
	int vstep_cnt;
	struct qc_vstep vstep[QC_PARA_MAX];
	int vstep_dec_cnt;
	struct qc_vstep vstep_dec[QC_PARA_MAX];
	int drop_fcc_cnt;
	struct qc_pair drop_fcc[2];
	int enable_cp_cnt;
	struct qc_enable_cp enable_cp[4];
	int third_pps_cnt;
	struct qc_third_pps third_pps[QC_PARA_MAX];
	int pps_filter_cnt;
	struct qc_pps_filter pps_filter[QC_PARA_MAX];
	struct qc_temp_tbl batt_para[2][2];
	int support_cp_vfc;
	int vfc_map_cnt;
	struct qc_pair vfc_map[15];
	int pdc_enter_cnt;
	struct qc_pair pdc_enter[4];
	int enable_cp_pdc_cnt;
	struct qc_enable_cp_pdc enable_cp_pdc[4];
	int flip_cur;
	int online;
	int cur_support_mode;
	int div1_single_max;
	int div1_multi_max;
	int div2_single_max;
	int div2_multi_max;
	int div4_single_max;
	int div4_multi_max;
	int thermal_flip_max;
	int curr_max;
	bool curr_max_low;

	struct_group(run,
		int adp_type;
		int charge_flag;
		int cap_change;
		int temp_dir;
		int total_err;
		int ibus_err[3];
		int protocol;
		int work_mode;
		int cp_mode;
		int cp_role;
		int dual_cp_count;
		u8 pad_2740[12];
		int power_max;
		int max_power;
		int quick_charge_type;
		int req_volt;
		int req_curr;
		int min_adp_volt;
		int max_adp_volt;
		int max_adp_curr;
		int max_ibat;
		u8 pad_2788[4];
		int div_ratio;
		int delta_volt;
		int delta_ibat;
		int single_curr;
		int max_curr;
		int non_mi_max_curr;
		int open_path_th_cur;
		int multi_ibus_th_cur;
		int again_multi_ibus_th_cur;
		int ibus_inc_hys_cur;
		int ibus_dec_hys_cur;
		int temp_max_cur;
		u8 pad_2840[12];
		int vbat_cell[2];
		int vcell[2];
		int ibat[2];
		int cell_ibat[2];
		int soc;
		int ibat_ma;
		int vbus;
		int total_ibus;
		int cp_total_ibus;
		int adp_idx[QC_DIV_NUM];
		int *thermal_max;
		int *path_en_cur;
		int temp_idx;
		u8 pad_2940[4];
		int cur_stage[2];
		int parall_stage[2];
		int ffc_flag;
		int zone_changed;
		int vfc_iout;
		int ibus_comp;
		bool is_pps_ex;
		bool cv_hold;
		int zimi_cypress_flag;
		int support_keep_pdo;
		bool keep_pdo;
		s64 keep_pdo_time;
		bool ovp_ban_cp;
		int try_en_cp_count;
		bool stop_flag;
		struct qc_src_cap src_cap[PDO_MAX];
		struct qc_volt_para *volt_para[2];
		struct qc_volt_para *parall_volt_para[2];
		s64 rsvd_3216;
		u8 pad_3224[12];
		int third_enable_cp;
		int third_max_volt;
		int third_max_curr;
		int drop_dec_sum;
		int taper_ibat_th;
		s64 single_path_start_ms;
		bool is_third_pps;
		bool is_cuktech;
		int need_div2;
		int pdc_entry_icl;
		int pdc_enter_vdelta;
		int pdc_temp_fcc;
		int pdc_temp_cur_max;
		int pmic_taper;
		int bat_ovp_count;
		bool bat_ovp_locked;
		bool pdc_vbat_over;
		int reduce_cp_vol;
		int pdc_vbat_cnt;
		bool pdc_reducing;
	);
	int chg_enable;
	int single_chg_cur;
	int multi_chg_cur;
	int div_en[QC_DIV_NUM];
	int path_en[QC_DIV_NUM][3];
	int cur_limit[QC_DIV_NUM][2];
	int cur_ratio;
	int volt_dec;
	int eu_timer_start;
	bool eu_timer_on;
	bool eu_limited;
	int eu_cnt;
	int en_buck_parallel_chg;
	bool buck_parallel_on;
	int buck_icl_fcc_curr[2];
	int buck_en_th[2];
	int buck_dis_th[2];
	bool support_pdc;
	int need_trans_div2;
	int pdc_icl[3];
	int pdc_fcc_h_hys;
	int pdc_fcc_l_hys;
	int pdc_cp_ibus_min;
	int ucp_enabled;
	int pre_enable_pmic;
	int pdc_active;
	struct qc_queue ibat_queue;
	struct qc_queue q_b;
	s64 pmic_cv_to_cc_time;
	struct qc_queue rbus_queue;
	struct qc_queue rbus_avg_queue;
	u8 pad_3632[4];
	int force_stop;
	bool otg_wls_mutex;
	int qc_tune_fail_cnt;
	int qc_retry_cnt;
	int ev55;
	int antiburn;
	int is_eu_model;
	int pps_ptf;
	int pps_ptf_default;
	int pps_ptf_interval;
	bool support_pps_status_immediate_req;
	bool pps_ptf_report;
	int real_curr_max;
	int curr_monitor_current;
	int curr_monitor_time_s;
	int cp_switch_pmic_th;
	int curr_max_limit_th;
	bool in_fast_temp;
	s64 max_cur_start;
	bool had_buck;
	bool flag_3713;
	int support_base_flip;
	int buck_parallel_fcc;
	union {
			/* serialises charging start against the stop path */
		struct mutex data_lock;
		u8 data_lock_space[48];
	};
	bool support_cancel_compensation;
	int max_vbat_threshold;
	int cp_vendor;
	int drop_fv_cycle;
	int cyclecount;
	int drop_fv_value;
	int batt_depolarize_time_s;
	bool force_normal_volt;
	int monitor_interval;
	bool support_batt_safe_lvl;
	bool batt_safe_lvl_active;
	bool pdc_enabled;
	bool adp_curr_limited;
	bool rbus_first_set;
	int rbus_first_avg;
};

static_assert(sizeof(struct quick_charge_info) == 3824);
static_assert(offsetof(struct quick_charge_info, dev) == 0);
static_assert(offsetof(struct quick_charge_info, buck_input_votable) == 16);
static_assert(offsetof(struct quick_charge_info, buck_chg_en_votable) == 32);
static_assert(offsetof(struct quick_charge_info, vterm_votable) == 48);
static_assert(offsetof(struct quick_charge_info, monitor_work) == 56);
static_assert(offsetof(struct quick_charge_info, pps_ptf_work) == 160);
static_assert(offsetof(struct quick_charge_info, vfc_work) == 264);
static_assert(offsetof(struct quick_charge_info, delay_enable_pmic_work) == 368);
static_assert(offsetof(struct quick_charge_info, reboot_nb) == 576);
static_assert(offsetof(struct quick_charge_info, div1_multi_votable) == 608);
static_assert(offsetof(struct quick_charge_info, div2_multi_votable) == 624);
static_assert(offsetof(struct quick_charge_info, div4_multi_votable) == 640);
static_assert(offsetof(struct quick_charge_info, chg_disable_votable) == 656);
static_assert(offsetof(struct quick_charge_info, single_chg_cur_votable) == 672);
static_assert(offsetof(struct quick_charge_info, thermal_flip_votable) == 688);
static_assert(offsetof(struct quick_charge_info, pwr_boost_sts) == 704);
static_assert(offsetof(struct quick_charge_info, max_vbat) == 720);
static_assert(offsetof(struct quick_charge_info, div_delta_ibat) == 736);
static_assert(offsetof(struct quick_charge_info, open_path_th) == 800);
static_assert(offsetof(struct quick_charge_info, ibus_dec_hys) == 848);
static_assert(offsetof(struct quick_charge_info, is_qc) == 880);
static_assert(offsetof(struct quick_charge_info, qc3_max_ibus) == 896);
static_assert(offsetof(struct quick_charge_info, qc_taper_soc_thr) == 912);
static_assert(offsetof(struct quick_charge_info, qc3p5_taper_vol_hys) == 928);
static_assert(offsetof(struct quick_charge_info, has_global_batt_para) == 944);
static_assert(offsetof(struct quick_charge_info, vstep_cnt) == 976);
static_assert(offsetof(struct quick_charge_info, enable_cp) == 1648);
static_assert(offsetof(struct quick_charge_info, third_pps_cnt) == 1696);
static_assert(offsetof(struct quick_charge_info, vfc_map) == 2416);
static_assert(offsetof(struct quick_charge_info, enable_cp_pdc) == 2576);
static_assert(offsetof(struct quick_charge_info, flip_cur) == 2640);
static_assert(offsetof(struct quick_charge_info, div1_multi_max) == 2656);
static_assert(offsetof(struct quick_charge_info, div4_multi_max) == 2672);
static_assert(offsetof(struct quick_charge_info, adp_type) == 2688);
static_assert(offsetof(struct quick_charge_info, total_err) == 2704);
static_assert(offsetof(struct quick_charge_info, protocol) == 2720);
static_assert(offsetof(struct quick_charge_info, dual_cp_count) == 2736);
static_assert(offsetof(struct quick_charge_info, power_max) == 2752);
static_assert(offsetof(struct quick_charge_info, req_curr) == 2768);
static_assert(offsetof(struct quick_charge_info, max_ibat) == 2784);
static_assert(offsetof(struct quick_charge_info, delta_ibat) == 2800);
static_assert(offsetof(struct quick_charge_info, open_path_th_cur) == 2816);
static_assert(offsetof(struct quick_charge_info, ibus_dec_hys_cur) == 2832);
static_assert(offsetof(struct quick_charge_info, total_ibus) == 2896);
static_assert(offsetof(struct quick_charge_info, path_en_cur) == 2928);
static_assert(offsetof(struct quick_charge_info, cur_stage) == 2944);
static_assert(offsetof(struct quick_charge_info, ffc_flag) == 2960);
static_assert(offsetof(struct quick_charge_info, is_pps_ex) == 2976);
static_assert(offsetof(struct quick_charge_info, keep_pdo_time) == 2992);
static_assert(offsetof(struct quick_charge_info, stop_flag) == 3008);
static_assert(offsetof(struct quick_charge_info, src_cap) == 3012);
static_assert(offsetof(struct quick_charge_info, volt_para) == 3184);
static_assert(offsetof(struct quick_charge_info, parall_volt_para) == 3200);
static_assert(offsetof(struct quick_charge_info, rsvd_3216) == 3216);
static_assert(offsetof(struct quick_charge_info, drop_dec_sum) == 3248);
static_assert(offsetof(struct quick_charge_info, is_third_pps) == 3264);
static_assert(offsetof(struct quick_charge_info, pdc_temp_fcc) == 3280);
static_assert(offsetof(struct quick_charge_info, bat_ovp_locked) == 3296);
static_assert(offsetof(struct quick_charge_info, chg_enable) == 3312);
static_assert(offsetof(struct quick_charge_info, eu_timer_on) == 3408);
static_assert(offsetof(struct quick_charge_info, buck_icl_fcc_curr) == 3424);
static_assert(offsetof(struct quick_charge_info, buck_dis_th) == 3440);
static_assert(offsetof(struct quick_charge_info, support_pdc) == 3448);
static_assert(offsetof(struct quick_charge_info, pdc_icl) == 3456);
static_assert(offsetof(struct quick_charge_info, pdc_fcc_l_hys) == 3472);
static_assert(offsetof(struct quick_charge_info, pdc_active) == 3488);
static_assert(offsetof(struct quick_charge_info, ibat_queue) == 3496);
static_assert(offsetof(struct quick_charge_info, q_b) == 3528);
static_assert(offsetof(struct quick_charge_info, rbus_queue) == 3568);
static_assert(offsetof(struct quick_charge_info, rbus_avg_queue) == 3600);
static_assert(offsetof(struct quick_charge_info, qc_retry_cnt) == 3648);
static_assert(offsetof(struct quick_charge_info, pps_ptf) == 3664);
static_assert(offsetof(struct quick_charge_info, real_curr_max) == 3680);
static_assert(offsetof(struct quick_charge_info, curr_max_limit_th) == 3696);
static_assert(offsetof(struct quick_charge_info, had_buck) == 3712);
static_assert(offsetof(struct quick_charge_info, data_lock) == 3728);
static_assert(offsetof(struct quick_charge_info, support_cancel_compensation) == 3776);
static_assert(offsetof(struct quick_charge_info, cyclecount) == 3792);
static_assert(offsetof(struct quick_charge_info, monitor_interval) == 3808);

static int last_flip_curr_max = -1;

static int quick_charge_parse_volt_para(struct device_node *np, const char *name,
					struct qc_volt_para *para)
{
	const char *str = NULL;
	struct qc_volt_ent *ent;
	int n, i, *val;

	if (!strcmp(name, "null"))
		return 0;

	n = mca_parse_dts_count_strings(np, name, 10, 3);
	if (n < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	para->cnt = n / 3;
	ent = kcalloc(para->cnt, sizeof(*ent), GFP_KERNEL);
	para->ent = ent;
	if (!ent) {
		mca_log_err("volt para no mem\n");
		return -ENOMEM;
	}

	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		if (i % 3 == 0)
			val = &ent[i / 3].volt;
		else if (i % 3 == 1)
			val = &ent[i / 3].cur_max;
		else
			val = &ent[i / 3].cur_min;
		if (kstrtoint(str, 10, val)) {
			kfree(ent);
			para->ent = NULL;
			return -1;
		}
	}

	for (i = 0; i < para->cnt; i++)
		mca_log_info("volt_para[%d] voltage: %d, current_max: %d, current_min: %d\n", i,
			     ent[i].volt, ent[i].cur_max, ent[i].cur_min);

	return 0;
}

static void quick_charge_parse_skip_para(struct device_node *np, const char *name,
					 struct qc_volt_para *para)
{
	if (!strcmp(name, "null"))
		return;

	para->skip = kcalloc(2 * para->cnt, sizeof(int), GFP_KERNEL);
	if (!para->ent) {
		mca_log_err("volt para no mem\n");
		return;
	}
	if (para->skip)
		mca_parse_dts_u32_array(np, name, (u32 *)para->skip, 2 * para->cnt);
}

static int quick_charge_parse_temp_para(struct device_node *np, const char *name,
					struct qc_temp_tbl *tbl)
{
	struct qc_temp_para *para;
	const char *str = NULL;
	int n, i, idx;

	n = mca_parse_dts_count_strings(np, name, 10, 9);
	if (n < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	tbl->cnt = n / 9;
	para = kcalloc(tbl->cnt, sizeof(*para), GFP_KERNEL);
	tbl->para = para;
	if (!para) {
		mca_log_err("temp para no mem\n");
		return -1;
	}

	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		idx = i / 9;
		switch (i % 9) {
		case 0:
			if (kstrtoint(str, 10, &para[idx].temp_low))
				goto err;
			break;
		case 1:
			if (kstrtoint(str, 10, &para[idx].temp_high))
				goto err;
			break;
		case 2:
			if (kstrtoint(str, 10, &para[idx].hys_low))
				goto err;
			break;
		case 3:
			if (kstrtoint(str, 10, &para[idx].hys_high))
				goto err;
			break;
		case 4:
			if (kstrtoint(str, 10, &para[idx].max_cur))
				goto err;
			break;
		case 5:
			if (quick_charge_parse_volt_para(np, str, &para[idx].volt))
				goto err;
			break;
		case 6:
			if (quick_charge_parse_volt_para(np, str, &para[idx].ffc_volt))
				goto err;
			break;
		case 7:
			quick_charge_parse_skip_para(np, str, &para[idx].volt);
			break;
		default:
			quick_charge_parse_skip_para(np, str, &para[idx].ffc_volt);
			break;
		}
	}

	for (i = 0; i < tbl->cnt; i++)
		mca_log_info("temp_para[%d]: %d %d, %d %d, %d, %d %d\n", i, para[i].temp_low,
			     para[i].temp_high, para[i].hys_low, para[i].hys_high, para[i].max_cur,
			     para[i].volt.cnt, para[i].ffc_volt.cnt);

	return 0;

err:
	kfree(para);
	tbl->para = NULL;
	return -1;
}

static void quick_charge_parse_vstep_para(struct device_node *np, const char *name,
					  struct qc_vstep *vstep, int *cnt)
{
	int n;

	n = mca_parse_dts_string_array(np, name, (u32 *)vstep, QC_PARA_MAX, 5);
	if (n >= 0)
		*cnt = n / 5;
}

static const char *const quick_charge_batt_para_name[] = {
	"batt_para",
	"base_flip_para",
};

static const char *quick_charge_check_model_name(const char *cell_name)
{
	const char *dev_name = NULL;

	platform_fg_ops_get_device_name(0, &dev_name);
	if (!dev_name) {
		mca_log_err("get device name  fail\n");
		return cell_name;
	}

	mca_log_info("device name: %s, name: %s\n", dev_name, cell_name);
	if (strcmp("atl", cell_name))
		return cell_name;
	if (strcmp("3XM31", dev_name)) {
		if (strcmp("2@BP", dev_name))
			return cell_name;
		mca_log_info("project O9 matched XM22@BP, adjust cell_name\n");
	}

	return "atl2";
}

static int quick_charge_parse_batt_info(struct quick_charge_info *info, int batt)
{
	struct device_node *np = info->dev->of_node;
	const char *main_name = NULL, *slave_name = NULL, *str = NULL, *para_name;
	struct mca_hwid *hwid = mca_get_hwid_info();
	int n, i, cell = 0;

	if (hwid && info->has_global_batt_para && hwid->country_version) {
		np = of_find_node_by_name(NULL, "mca_quick_charge_batt_para_gbl");
		if (!np) {
			mca_log_err("node in null\n");
			return -1;
		}
		if (of_find_property(np, "vstep_para", NULL))
			quick_charge_parse_vstep_para(np, "vstep_para", info->vstep,
						      &info->vstep_cnt);
	}

	para_name = quick_charge_batt_para_name[batt];
	n = mca_parse_dts_count_strings(np, para_name, QC_PARA_MAX, 3);
	if (n < 0) {
		mca_log_err("parse batt_para failed\n");
		return -1;
	}

	platform_fg_ops_get_batt_cell_info(0, &main_name);
	if (!main_name) {
		mca_log_err("get main cell name fail\n");
		return -EINVAL;
	}
	main_name = quick_charge_check_model_name(main_name);

	if (info->batt_type >= 1) {
		platform_fg_ops_get_batt_cell_info(1, &slave_name);
		if (!slave_name) {
			mca_log_err("get slave cell name fail\n");
			return -EINVAL;
		}
		mca_log_info("slave_cell_name %s\n", slave_name);
	}

	/* each entry is a cell index, the cell name and the temperature table name */
	for (i = 0; i < n; i++) {
		if (mca_parse_dts_string_index(np, para_name, i, &str))
			return -1;
		switch (i % 3) {
		case 0:
			if (kstrtoint(str, 10, &cell))
				return -1;
			if (cell < 0 || cell > 1)
				i += 2;
			break;
		case 1:
			if (cell == 0 && main_name && strcmp(str, main_name)) {
				mca_log_info("can not match cell name: %s, %s|%s\n", str, main_name,
					     slave_name);
				i++;
			} else if (cell == 1 && slave_name && strcmp(str, slave_name)) {
				mca_log_info("can not match cell name: %s, %s|%s\n", str, main_name,
					     slave_name);
				i++;
			}
			break;
		default:
			if (quick_charge_parse_temp_para(np, str, &info->batt_para[batt][cell]))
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

static void quick_charge_parse_triple(struct device_node *np, const char *name, int *val,
				      int def0, int def1, int def2)
{
	if (mca_parse_dts_u32_array(np, name, (u32 *)val, 3)) {
		val[0] = def0;
		val[1] = def1;
		val[2] = def2;
	}
}

static void quick_charge_parse_pair(struct device_node *np, const char *name, int *val,
				    int def0, int def1)
{
	if (mca_parse_dts_u32_array(np, name, (u32 *)val, 2)) {
		val[0] = def0;
		val[1] = def1;
	}
}

static void quick_charge_parse_chg_mode_info(struct quick_charge_info *info,
					     struct device_node *np)
{
	quick_charge_parse_triple(np, "div_delta_volt", info->div_delta_volt, 300, 300, 500);
	quick_charge_parse_triple(np, "div_delta_ibat", info->div_delta_ibat, 200, 200, 200);
	mca_log_info("div_delta_volt %d %d %d, div_delta_ibat %d %d %d\n",
		     info->div_delta_volt[0], info->div_delta_volt[1], info->div_delta_volt[2],
		     info->div_delta_ibat[0], info->div_delta_ibat[1], info->div_delta_ibat[2]);

	quick_charge_parse_triple(np, "div_single_curr", info->div_single_curr, 5000, 12000,
				  14000);
	if (mca_parse_dts_u32_array(np, "div_max_curr", (u32 *)info->div_max_curr, 3))
		memcpy(info->div_max_curr, info->div_single_curr, sizeof(info->div_max_curr));
	quick_charge_parse_triple(np, "non_mi_pps_max_curr", info->non_mi_pps_max_curr, 5000,
				  12000, 14000);
	mca_log_info("div_single_curr %d %d %d, div_max_curr %d %d %d, non_mi_pps_max_curr: %d %d %d\n",
		     info->div_single_curr[0], info->div_single_curr[1], info->div_single_curr[2],
		     info->div_max_curr[0], info->div_max_curr[1], info->div_max_curr[2],
		     info->non_mi_pps_max_curr[0], info->non_mi_pps_max_curr[1],
		     info->non_mi_pps_max_curr[2]);

	quick_charge_parse_triple(np, "multi_ibus_th", info->multi_ibus_th, 1500, 1500, 1500);
	quick_charge_parse_triple(np, "again_multi_ibus_th", info->again_multi_ibus_th, 2800,
				  2800, 2800);
	mca_log_info("multi_ibus_th %d %d %d, again_multi_ibus_th %d %d %d\n",
		     info->multi_ibus_th[0], info->multi_ibus_th[1], info->multi_ibus_th[2],
		     info->again_multi_ibus_th[0], info->again_multi_ibus_th[1],
		     info->again_multi_ibus_th[2]);

	quick_charge_parse_triple(np, "ibus_inc_hysteresis", info->ibus_inc_hys, 200, 200, 200);
	quick_charge_parse_triple(np, "ibus_dec_hysteresis", info->ibus_dec_hys, 200, 200, 200);
	mca_log_info("ibus_inc_hysteresis %d %d %d, ibus_dec_hysteresis %d %d %d\n",
		     info->ibus_inc_hys[0], info->ibus_inc_hys[1], info->ibus_inc_hys[2],
		     info->ibus_dec_hys[0], info->ibus_dec_hys[1], info->ibus_dec_hys[2]);

	quick_charge_parse_triple(np, "open_path_th", info->open_path_th, 300, 300, 300);
	quick_charge_parse_triple(np, "ibus_compensation", info->ibus_compensation, 0, 0, 0);
	mca_parse_dts_u32(np, "adapter_ibus_compensation", &info->adapter_ibus_compensation, 100);
	mca_log_info("open_path_th %d %d %d, ibus_compensation: %d %d %d, adapter_ibus_compensation: %d\n",
		     info->open_path_th[0], info->open_path_th[1], info->open_path_th[2],
		     info->ibus_compensation[0], info->ibus_compensation[1],
		     info->ibus_compensation[2], info->adapter_ibus_compensation);
}

static void quick_charge_parse_pmic_dynamic_info(struct quick_charge_info *info,
						 struct device_node *np)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int n, i;

	info->support_pdc = !!of_find_property(np, "support_pmic_dynamic_chg", NULL);
	if (!hwid || hwid->country_version)
		info->support_pdc = !!of_find_property(np, "support_pmic_dynamic_chg_gl", NULL);
	info->pdc_enabled = info->support_pdc;
	if (!info->support_pdc)
		return;

	quick_charge_parse_triple(np, "pdc_icl", info->pdc_icl, 2200, 2200, 1200);
	mca_log_info("pmic_dynamic_chg.icl %d %d %d\n", info->pdc_icl[0], info->pdc_icl[1],
		     info->pdc_icl[2]);
	mca_parse_dts_u32(np, "drop_fv_cycle_pdc", &info->drop_fv_cycle, 65535);
	mca_parse_dts_u32(np, "need_trans_div2", &info->need_trans_div2, 0);
	mca_parse_dts_u32(np, "pdc_cp_ibus_min", &info->pdc_cp_ibus_min, 200);
	mca_parse_dts_u32(np, "pdc_fcc_h_hys", &info->pdc_fcc_h_hys, 2000);
	mca_parse_dts_u32(np, "pdc_fcc_l_hys", &info->pdc_fcc_l_hys, 1000);

	n = mca_parse_dts_string_array(info->dev->of_node, "pmic_dynamic_enter_para",
				       (u32 *)info->pdc_enter, 4, 2);
	if (n >= 0)
		info->pdc_enter_cnt = n / 2;

	n = mca_parse_dts_string_array(info->dev->of_node, "enable_cp_para_pdc",
				       (u32 *)info->enable_cp_pdc, 4, 4);
	if (n >= 0) {
		info->enable_cp_pdc_cnt = n / 4;
		for (i = 0; i < info->enable_cp_pdc_cnt; i++)
			mca_log_info("enable_cp_pdc_para[%d]: %d %d %d %d\n", i,
				     info->enable_cp_pdc[i].para[0], info->enable_cp_pdc[i].para[1],
				     info->enable_cp_pdc[i].para[2],
					     info->enable_cp_pdc[i].para[3]);
	}
}

static void quick_charge_parse_third_pps_para(struct quick_charge_info *info,
					      struct device_node *np)
{
	struct qc_third_pps *p;
	int n, i;

	n = mca_parse_dts_string_array(np, "third_pps_charger_para", (u32 *)info->third_pps,
				       QC_PARA_MAX, 6);
	if (n < 0) {
		mca_log_err("parse third pps para failed\n");
		return;
	}

	info->third_pps_cnt = n / 6;
	mca_log_info("third pps para size: %d\n", info->third_pps_cnt);
	for (i = 0; i < info->third_pps_cnt; i++) {
		p = &info->third_pps[i];
		mca_log_info("row=%d, usb_vendor_id=0x%04X, product_vdo=0x%08X, max_power=%d, enable_cp=%d, max_volt=%d, max_current=%d\n",
			     i, p->vid, p->vdo, p->max_power, p->enable_cp, p->max_volt,
				     p->max_curr);
	}
}

static void quick_charge_parse_pps_filter_para(struct quick_charge_info *info,
					       struct device_node *np)
{
	struct qc_pps_filter *p;
	int n, i;

	n = mca_parse_dts_string_array(np, "pps_filter_curr_para", (u32 *)info->pps_filter,
				       QC_PARA_MAX, 4);
	if (n < 1 || n % 4) {
		info->pps_filter_cnt = 0;
		mca_log_err("pps_filter_curr_para invalid len=%d\n", n);
		return;
	}

	info->pps_filter_cnt = n / 4;
	mca_log_info("pps filter para size: %d\n", info->pps_filter_cnt);
	for (i = 0; i < info->pps_filter_cnt; i++) {
		p = &info->pps_filter[i];
		mca_log_info("row=%d, min_volt=%d, max_volt=%d, max_curr=%d, ratio=%d\n", i,
			     p->min_volt, p->max_volt, p->max_curr, p->ratio);
	}
}

static void quick_charge_parse_vfc_info(struct quick_charge_info *info)
{
	struct device_node *np = info->dev->of_node;
	int n;

	mca_parse_dts_u32(np, "support_cp_vfc", &info->support_cp_vfc, 0);
	if (!info->support_cp_vfc) {
		mca_log_err("not support cp vfc\n");
		return;
	}

	n = mca_parse_dts_string_array(np, "vfc_iout_fsw_map", (u32 *)info->vfc_map, 15, 2);
	if (n < 0) {
		mca_log_err("parse vfc_iout_fsw_map failed\n");
		return;
	}
	info->vfc_map_cnt = n / 2;
}

static int quick_charge_parse_dt(struct quick_charge_info *info)
{
	struct device_node *np = info->dev->of_node;
	int n, ret;

	if (!np) {
		pr_err("device tree node missing\n");
		mca_log_err("parst dts failed, ret: %d\n", -EINVAL);
		return -EINVAL;
	}

	mca_parse_dts_u32(np, "batt_type", &info->batt_type, 0);
	mca_parse_dts_u32(np, "cp_type", &info->cp_type, 0);
	mca_parse_dts_u32(np, "min_vbat", &info->min_vbat, 3300);
	mca_parse_dts_u32(np, "max_vbat", &info->max_vbat, 4400);
	mca_parse_dts_u32(np, "recharge_vbat", &info->recharge_vbat, 4250);
	mca_parse_dts_u32(np, "die_temp_max", &info->die_temp_max, 125);
	mca_parse_dts_u32(np, "adp_temp_max", &info->adp_temp_max, 125);
	mca_parse_dts_u32(np, "support_mode", &info->support_mode, 0);
	mca_parse_dts_u32(np, "qc3_max_vbus_limit", &info->qc3_max_vbus, 9500);
	mca_parse_dts_u32(np, "qc3_max_ibus_limit", &info->qc3_max_ibus, 2000);
	mca_parse_dts_u32(np, "qc3p5_max_vbus_limit", &info->qc3p5_max_vbus, 10000);
	mca_parse_dts_u32(np, "qc3p5_max_ibus_limit", &info->qc3p5_max_ibus, 2000);
	mca_parse_dts_u32(np, "qc3_ibat_max_limit", &info->qc3_ibat_max, 4000);
	mca_parse_dts_u32(np, "qc3p5_ibat_max_limit", &info->qc3p5_ibat_max, 4000);
	mca_parse_dts_u32(np, "qc_taper_soc_thr", &info->qc_taper_soc_thr, 100);
	mca_parse_dts_u32(np, "qc3_taper_vol_hys", &info->qc3_taper_vol_hys, 30);
	mca_parse_dts_u32(np, "qc3p5_taper_vol_hys", &info->qc3p5_taper_vol_hys, 20);
	mca_parse_dts_u32(np, "pps_taper_vol_hys", &info->pps_taper_vol_hys, 10);
	mca_parse_dts_u32(np, "real_curr_max", &info->real_curr_max, 12400);
	mca_parse_dts_u32(np, "hardware_cv", &info->hardware_cv, 0);
	mca_parse_dts_u32(np, "curr_monitor_current", &info->curr_monitor_current, 0);
	mca_parse_dts_u32(np, "curr_monitor_time_s", &info->curr_monitor_time_s, 0);
	mca_parse_dts_u32(np, "drop_fv_cycle", &info->drop_fv_cycle, 0);
	mca_parse_dts_u32(np, "drop_fv_value", &info->drop_fv_value, 20);
	mca_parse_dts_u32(np, "batt_depolarize_time_s", &info->batt_depolarize_time_s, 30);
	mca_parse_dts_u32(np, "cp_switch_pmic_th", &info->cp_switch_pmic_th, 1500);
	mca_parse_dts_u32(np, "curr_max_limit_th", &info->curr_max_limit_th, 1500);
	mca_parse_dts_u32(np, "max_vbat_threshold", &info->max_vbat_threshold, 5000);
	mca_parse_dts_u32(np, "pps-ptf-interval", &info->pps_ptf_interval, 10000);
	info->support_pps_status_immediate_req =
		!!of_find_property(np, "support-pps-status-immediate-req", NULL);
	info->has_global_batt_para = !!of_find_property(np, "has-global-batt-para", NULL);
	info->support_base_flip = !!of_find_property(np, "support-base-flip", NULL);
	info->support_cancel_compensation = !!of_find_property(np, "support_cancel_compensation",
							       NULL);

	info->use_terminate_staged = !!of_find_property(np, "use-terminate-staged", NULL);
	if (info->use_terminate_staged) {
		if (mca_parse_dts_u32_array(np, "terminate_staged_para",
					    (u32 *)info->terminate_staged, 4) < 0) {
			mca_log_err("parse terminate_staged_para failed, disable use_terminate_staged\n");
			info->use_terminate_staged = false;
		}
		mca_parse_dts_u32(np, "curr_terminate_hys", &info->curr_terminate_hys, 300);
	}

	mca_parse_dts_u32(np, "en_buck_parallel_chg", &info->en_buck_parallel_chg, 0);
	if (info->en_buck_parallel_chg) {
		quick_charge_parse_pair(np, "buck_icl_fcc_curr", info->buck_icl_fcc_curr, 1000,
					3000);
		quick_charge_parse_pair(np, "buck_en_th", info->buck_en_th, 15600, 2500);
		quick_charge_parse_pair(np, "buck_dis_th", info->buck_dis_th, 15600, 3850);
		mca_log_info("buck_icl_fcc_curr: %d %d, buck_en_th: %d %d, buck_dis_th: %d %d\n",
			     info->buck_icl_fcc_curr[0], info->buck_icl_fcc_curr[1],
			     info->buck_en_th[0], info->buck_en_th[1], info->buck_dis_th[0],
			     info->buck_dis_th[1]);
	}

	quick_charge_parse_chg_mode_info(info, np);
	quick_charge_parse_pmic_dynamic_info(info, np);
	quick_charge_parse_third_pps_para(info, np);
	quick_charge_parse_pps_filter_para(info, np);
	quick_charge_parse_vstep_para(np, "vstep_para", info->vstep, &info->vstep_cnt);
	quick_charge_parse_vstep_para(np, "vstep_dec_para", info->vstep_dec, &info->vstep_dec_cnt);

	n = mca_parse_dts_string_array(np, "drop_fcc_para", (u32 *)info->drop_fcc, 2, 2);
	if (n >= 0)
		info->drop_fcc_cnt = n / 2;
	n = mca_parse_dts_string_array(np, "enable_cp_para", (u32 *)info->enable_cp, 4, 3);
	if (n >= 0)
		info->enable_cp_cnt = n / 3;

	ret = quick_charge_parse_batt_info(info, 0);
	if (info->support_base_flip) {
		mca_log_err("parse mode for paraller batt\n");
		ret = quick_charge_parse_batt_info(info, info->batt_type);
	}

	quick_charge_parse_vfc_info(info);
	info->support_batt_safe_lvl = !!of_find_property(np, "support_batt_safe_lvl", NULL);

	if (ret)
		mca_log_err("parst dts failed, ret: %d\n", ret);

	return ret;
}

static void quick_charge_stop_charging(struct quick_charge_info *info);

static void quick_charge_force_stop(struct quick_charge_info *info)
{
	cancel_delayed_work_sync(&info->monitor_work);
	info->stop_flag = true;
	quick_charge_stop_charging(info);
}

static int quick_charge_div_voter_cb(struct quick_charge_info *info, int *target, int result)
{
	if (!info)
		return -1;

	mca_log_info("target thermal effective_result: %d\n", result);
	*target = result;

	return 0;
}

static int quick_charge_div1_single_voter_cb(struct mca_votable *votable, void *data, int result,
					     const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div1_single_max : NULL, result);
}

static int quick_charge_div1_multi_voter_cb(struct mca_votable *votable, void *data, int result,
					    const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div1_multi_max : NULL, result);
}

static int quick_charge_div2_single_voter_cb(struct mca_votable *votable, void *data, int result,
					     const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div2_single_max : NULL, result);
}

static int quick_charge_div2_multi_voter_cb(struct mca_votable *votable, void *data, int result,
					    const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div2_multi_max : NULL, result);
}

static int quick_charge_div4_single_voter_cb(struct mca_votable *votable, void *data, int result,
					     const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div4_single_max : NULL, result);
}

static int quick_charge_div4_multi_voter_cb(struct mca_votable *votable, void *data, int result,
					    const char *client)
{
	struct quick_charge_info *info = data;

	return quick_charge_div_voter_cb(info, info ? &info->div4_multi_max : NULL, result);
}

static int quick_charge_curr_max_voter_cb(struct mca_votable *votable, void *data, int result,
					  const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->curr_max = result;

	return 0;
}

static int quick_charge_thermal_flip_voter_cb(struct mca_votable *votable, void *data,
					      int result, const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_info("target thermal flip effective_result :%d\n", result);
	info->thermal_flip_max = result;

	return 0;
}

static int quick_charge_chg_disable_voter_cb(struct mca_votable *votable, void *data,
					     int result, const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->force_stop = result;
	mca_log_info("force_stop: %d\n", result);
	if (info->force_stop)
		quick_charge_force_stop(info);

	return 0;
}

static int quick_charge_chg_en_voter_cb(struct mca_votable *votable, void *data, int result,
					const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->chg_enable = result;
	if (!result)
		quick_charge_force_stop(info);

	return 0;
}

static void quick_charge_vote_div(struct mca_votable *v1, struct mca_votable *v2,
				  struct mca_votable *v4, int val)
{
	mca_vote(v1, "if_ops", val != 0, val);
	mca_vote(v2, "if_ops", val != 0, val);
	mca_vote(v4, "if_ops", val != 0, val);
}

static int quick_charge_single_chg_cur_voter_cb(struct mca_votable *votable, void *data,
						int result, const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->single_chg_cur = result;
	quick_charge_vote_div(info->div1_single_votable, info->div2_single_votable,
			      info->div4_single_votable, result);

	return 0;
}

static int quick_charge_multi_chg_cur_voter_cb(struct mca_votable *votable, void *data,
					       int result, const char *client)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->multi_chg_cur = result;
	quick_charge_vote_div(info->div1_multi_votable, info->div2_multi_votable,
			      info->div4_multi_votable, result);

	return 0;
}

static int quick_charge_create_voter(struct quick_charge_info *info)
{
	struct mca_votable *v;

	info->div1_single_votable = mca_create_votable("div1_single", 0,
						       quick_charge_div1_single_voter_cb, 0, info);
	if (IS_ERR(info->div1_single_votable))
		goto err;
	info->div1_multi_votable = mca_create_votable("div1_multi", 0,
						      quick_charge_div1_multi_voter_cb, 0, info);
	if (IS_ERR(info->div1_multi_votable))
		goto err;
	info->div2_single_votable = mca_create_votable("div2_single", 0,
						       quick_charge_div2_single_voter_cb, 0, info);
	if (IS_ERR(info->div2_single_votable))
		goto err;
	info->div2_multi_votable = mca_create_votable("div2_multi", 0,
						      quick_charge_div2_multi_voter_cb, 0, info);
	if (IS_ERR(info->div2_multi_votable))
		goto err;
	info->div4_single_votable = mca_create_votable("div4_single", 0,
						       quick_charge_div4_single_voter_cb, 0, info);
	if (IS_ERR(info->div4_single_votable))
		goto err;
	info->div4_multi_votable = mca_create_votable("div4_multi", 0,
						      quick_charge_div4_multi_voter_cb, 0, info);
	if (IS_ERR(info->div4_multi_votable))
		goto err;
	info->curr_max_votable = mca_create_votable("curr_max", 0, quick_charge_curr_max_voter_cb,
						    0, info);
	if (IS_ERR(info->curr_max_votable))
		goto err;
	info->thermal_flip_votable = mca_create_votable("thermal_flip", 0,
							quick_charge_thermal_flip_voter_cb, 0,
							info);
	if (IS_ERR(info->thermal_flip_votable))
		goto err;
	info->chg_disable_votable = mca_create_votable("quick_chg_disable", 2,
						       quick_charge_chg_disable_voter_cb, 0, info);
	if (IS_ERR(info->chg_disable_votable))
		goto err;
	info->chg_en_votable = mca_create_votable("quick_chg_en", 3, quick_charge_chg_en_voter_cb,
						  1, info);
	if (IS_ERR(info->chg_en_votable))
		goto err;
	info->single_chg_cur_votable = mca_create_votable("single_chg_cur", 0,
							  quick_charge_single_chg_cur_voter_cb, 0,
							  info);
	if (IS_ERR(info->single_chg_cur_votable))
		goto err;
	info->multi_chg_cur_votable = mca_create_votable("multi_chg_cur", 0,
							 quick_charge_multi_chg_cur_voter_cb, 0,
							 info);
	if (IS_ERR(info->multi_chg_cur_votable))
		goto err;

	v = mca_find_votable("smartchg_delta_ichg");
	if (v)
		info->smartchg_delta_ichg = mca_get_effective_result(v);
	info->vterm_votable = mca_find_votable("term_volt");
	if (!info->vterm_votable)
		goto err;
	info->iterm_votable = mca_find_votable("term_curr");
	if (!info->iterm_votable)
		goto err;

	return 0;

err:
	mca_log_err("init voter failed\n");
	return -1;
}

static int quick_charge_queue_init(struct quick_charge_info *info, struct qc_queue *q, int size)
{
	q->size = size;
	q->buf = devm_kcalloc(info->dev, size, sizeof(int), GFP_KERNEL);

	return q->buf ? 0 : -1;
}

static void quick_charge_queue_reset(struct qc_queue *q)
{
	if (!q->buf || !q->size)
		return;

	q->count = 0;
	q->index = 0;
	q->sum = 0;
	q->avg = 0;
	memset(q->buf, 0, q->size * sizeof(int));
}

static void quick_charge_data_queue_push(struct qc_queue *q, int val)
{
	if (!q || !q->buf || !q->size)
		return;

	q->sum -= q->buf[q->index];
	q->buf[q->index] = val;
	q->sum += val;
	q->index = (q->index + 1) % q->size;
	if (q->count + 1 < q->size)
		q->count++;
	else
		q->count = q->size;
	q->avg = (u32)q->sum / (u32)q->count;
	mca_log_debug("push: %d, index: %d, count: %d/%d, sum: %d, avg: %d", val, q->index,
		      q->count, q->size, q->sum, q->avg);
}

static int quick_charge_init_data(struct quick_charge_info *info)
{
	int i, j;

	info->chg_enable = 1;
	info->cur_support_mode = info->support_mode;
	if (quick_charge_queue_init(info, &info->ibat_queue, 20) ||
	    quick_charge_queue_init(info, &info->q_b, 5) ||
	    quick_charge_queue_init(info, &info->rbus_queue, 5) ||
	    quick_charge_queue_init(info, &info->rbus_avg_queue, 5))
		return -1;

	for (i = 0; i < QC_DIV_NUM; i++) {
		info->div_en[i] = 1;
		for (j = 0; j < 3; j++)
			info->path_en[i][j] = 1;
	}

	return 0;
}

static int quick_charge_msleep(unsigned int ms, struct quick_charge_info *info)
{
	int buck_online = 1, n;

	for (n = ms / 10; n > 0; n--) {
		mca_strategy_func_get_status(STRATEGY_BUCKCHG, BUCK_STATUS_ONLINE, &buck_online);
		if (!info->online || info->force_stop || info->cap_change || !buck_online ||
		    !info->chg_enable) {
			mca_log_err("sleep fast return, online: %d, force_stop: %d, cap_change: %d, buck_online: %d, sysfs_chg_enable %d\n",
				    info->online, info->force_stop, info->cap_change, buck_online,
				    info->chg_enable);
			return -1;
		}
		usleep_range(9900, 11000);
	}

	return 0;
}

static int quick_charge_jump_stage(struct quick_charge_info *info, int stage,
				   struct qc_volt_para *para)
{
	/* odd stages are the CV part of a step and are dropped on aged batteries */
	while (stage < 2 * para->cnt) {
		if (!info || !para->skip)
			return stage;
		if ((stage & 1) && info->cyclecount >= 301)
			para->skip[stage] = 1;
		if (!para->skip[stage])
			return stage;
		stage++;
	}

	return stage - 1;
}

static bool quick_charge_is_second_consecutive_increase(struct quick_charge_info *info)
{
	struct qc_queue *q = &info->rbus_avg_queue;
	int i;

	if (!info->rbus_queue.buf || info->rbus_queue.count < info->rbus_queue.size)
		return false;

	quick_charge_data_queue_push(q, info->rbus_queue.avg);
	if (!q->buf || q->count < q->size)
		return false;

	for (i = 0; i < q->size - 1; i++) {
		if (q->buf[(q->index + i) % q->size] - q->buf[(q->index + i + 1) % q->size] >= 0)
			return false;
	}

	mca_log_info("rbus is consecutive increase\n");
	mca_log_info("rbus_avg is consecutive increase\n");

	return true;
}

static int quick_charge_check_curr_max(struct quick_charge_info *info)
{
	int rsoc = 0;

	if (!info || !info->volt_para[0]) {
		mca_log_err("null pointer\n");
		return -1;
	}

	strategy_class_fg_ops_get_rsoc(&rsoc);
	if (info->curr_max >= info->curr_max_limit_th) {
		info->curr_max_low = false;
		return 0;
	}

	info->curr_max_low = true;
	mca_log_info("curr_max too low: %d < %d, stop charging\n", info->curr_max,
		     info->curr_max_limit_th);

	return -1;
}

static int quick_charge_update_ibus(struct quick_charge_info *info)
{
	int ibus[2] = { 0 }, ibus_buck = 0;

	if (info->cp_role == CP_BOTH) {
		if (platform_class_cp_get_bus_current(CP_MASTER, &ibus[0])) {
			info->ibus_err[0]++;
			return -1;
		}
		if (platform_class_cp_get_bus_current(CP_SLAVE, &ibus[1])) {
			info->ibus_err[1]++;
			return -1;
		}
	} else if (info->cp_role == CP_MASTER || info->cp_role == CP_SLAVE) {
		if (platform_class_cp_get_bus_current(info->cp_role, &ibus[info->cp_role])) {
			info->ibus_err[info->cp_role]++;
			return -1;
		}
	} else {
		return -1;
	}

	info->cp_total_ibus = ibus[0] + ibus[1];
	info->total_ibus = info->cp_total_ibus;
	if (info->support_pdc || info->en_buck_parallel_chg || info->support_base_flip) {
		if (platform_class_buckchg_ops_get_bus_curr(BUCK_MAIN, &ibus_buck)) {
			mca_log_err("get buck ibus failed!\n");
			return -1;
		}
		info->total_ibus += ibus_buck / 1000;
	}

	mca_log_info("ibus[0]: %d, ibus[1]: %d, ibus_buck: %d\n", ibus[0], ibus[1], ibus_buck);

	return 0;
}

static void quick_charge_read_vbat(struct quick_charge_info *info)
{
	if (!strategy_class_fg_ops_get_voltage(&info->vbat_cell[0]) && info->batt_type >= 1 &&
	    !platform_fg_ops_get_volt(0, &info->vcell[0]))
		platform_fg_ops_get_volt(1, &info->vcell[1]);
}

static bool quick_charge_check_charge_done_once(struct quick_charge_info *info)
{
	if (info->charge_flag != QC_FLAG_DONE)
		return false;

	quick_charge_read_vbat(info);
	if (!info->batt_type || info->vbat_cell[0] < info->recharge_vbat)
		return (info->batt_type ? info->vbat_cell[1] :
			info->vbat_cell[0]) >= info->recharge_vbat;

	return true;
}

static bool quick_charge_check_third_pps_charger(struct quick_charge_info *info)
{
	u32 vid = 0, vdo = 0;
	struct qc_third_pps *p;
	int port, i;

	port = protocol_class_pd_get_port_num();
	info->third_enable_cp = 1;
	if (info->adp_type != QC_TYPE_PD_PPS && info->adp_type != QC_TYPE_PD_PPS_EX)
		return true;

	protocol_class_pd_get_usb_vendor_id(port, &vid);
	protocol_class_pd_get_product_vdo(port, &vdo);
	mca_log_info("Discover Identity: usb_vendor_id=0x%04X, product_vdo=0x%08X, max_power=%d\n",
		     vid, vdo, info->max_power);
	if ((((u64)vid << 32) | vdo) == CUKTECH_VID_VDO) {
		info->is_cuktech = true;
		mca_log_info("is cuktech adapter chargering\n");
	}

	for (i = 0; i < info->third_pps_cnt; i++) {
		p = &info->third_pps[i];
		if (vid == p->vid && vdo == p->vdo && info->max_power == p->max_power) {
			info->third_enable_cp = p->enable_cp;
			info->third_max_volt = p->max_volt;
			info->third_max_curr = p->max_curr;
			info->is_third_pps = true;
			mca_log_info("enable_cp: %d, max_volt: %d, max_current: %d\n",
				     p->enable_cp, p->max_volt, p->max_curr);
			break;
		}
	}

	return info->third_enable_cp != 0;
}

static bool stategy_quickchg_is_pdo_9v(struct quick_charge_info *info)
{
	struct adapter_power_cap cap = { 0 };
	int i;

	if (info->adp_type < QC_TYPE_PD || info->adp_type > QC_TYPE_PD_PPS_EX)
		return false;
	if (info->adp_type == QC_TYPE_PD_PPS && mca_strategy_is_support_pps_100w())
		return false;
	if (info->antiburn)
		return false;
	if (protocol_class_get_adapter_power_cap(PD_PORT, &cap))
		return false;
	if (!cap.nums) {
		mca_log_info("pd 2.0 pwr_cap.nums is null\n");
		return false;
	}

	for (i = 0; i < cap.nums && i < PDO_MAX; i++) {
		if (cap.pdo[i].min_volt == VOLT_9V && cap.pdo[i].max_volt == VOLT_9V) {
			mca_log_info("pdo[%d] can support 9v: %d\n", i, 1);
			return true;
		}
	}

	return false;
}

static int quick_charge_req_adp_volt_and_cur(struct quick_charge_info *info)
{
	int volt, curr;

	mca_log_info("req adp volt=%d, curr=%d, switch_to_pmic=%d\n", info->req_volt,
		     info->req_curr, info->switch_to_pmic);

	if (!info->switch_to_pmic && (info->max_adp_curr <= 0 || info->max_adp_volt < 1 ||
				      info->req_volt < info->min_adp_volt)) {
		mca_log_err("min_adp_volt: %d, max_adp_volt: %d, max_adp_curr: %d, cur_adp_volt: %d\n",
			    info->min_adp_volt, info->max_adp_volt, info->max_adp_curr,
			    info->req_volt);
		return -1;
	}

	if (info->req_curr > info->max_adp_curr)
		info->req_curr = info->max_adp_curr;
	if (info->req_volt > info->max_adp_volt)
		info->req_volt = info->max_adp_volt;
	volt = info->req_volt;
	curr = info->req_curr;

	switch (info->adp_type) {
	case QC_TYPE_HVDCP3:
	case QC_TYPE_HVDCP3P5:
		if (info->switch_to_pmic) {
			if (info->antiburn) {
				protocol_class_qc_set_volt_cmd(0, 2);
				return 0;
			}
			volt = VOLT_9V;
		}
		protocol_class_qc_set_volt(0, volt, curr);
		return 0;
	case QC_TYPE_PD_PPS:
	case QC_TYPE_PD_PPS_EX:
		if (!info->switch_to_pmic) {
			info->req_volt = 20 * (volt / 20);
			protocol_class_set_adapter_volt_and_curr(info->protocol, info->req_volt,
								 curr);
			return 0;
		}
		fallthrough;
	case QC_TYPE_PD:
		protocol_class_pd_set_fixed_volt(PD_PORT, stategy_quickchg_is_pdo_9v(info) ?
						 VOLT_9V : VOLT_5V);
		return 0;
	default:
		return 0;
	}
}

static void strategy_quickchg_disable_pmic_dynamic_charging(struct quick_charge_info *info)
{
	mca_log_info("disable pmic dynamic charging! cp_total_ibus: %d\n", info->cp_total_ibus);
	platform_class_cp_enable_busucp(CP_MASTER, true);
	platform_class_cp_enable_busucp(CP_SLAVE, true);
	info->pdc_active = 0;
	info->ucp_enabled = 0;
	info->pre_enable_pmic = 0;
	info->pdc_temp_fcc = 0;
	info->pdc_temp_cur_max = 0;
	info->pmic_taper = 0;
	info->pdc_vbat_over = false;
	info->reduce_cp_vol = 0;
	info->pdc_vbat_cnt = 0;
	info->pdc_reducing = false;
	platform_class_buckchg_ops_set_usb_aicl_start_at_max(BUCK_MAIN, false);
	mca_vote_override(info->input_suspend_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->vterm_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->iterm_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->buck_input_votable, "pmic_dynamic", false, 0);
	mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", false, 0);
	mca_vote(info->curr_max_votable, "pmic_dynamic", false, 0);
}

static void strategy_quickchg_disable_buck_parallel_charging(struct quick_charge_info *info)
{
	mca_log_info("disable parallel charging! cp_total_ibus: %d\n", info->cp_total_ibus);
	platform_class_buckchg_ops_set_buck_fsw(BUCK_MAIN, 5000);
	mca_vote(info->input_suspend_votable, "wire_qc", true, 1);
	mca_vote_override(info->buck_input_votable, "parallel", false, 0);
	mca_vote_override(info->buck_fcc_votable, "parallel", false, 0);
	info->buck_parallel_on = false;
}

static void strategy_quickchg_enable_buck_parallel_charging(struct quick_charge_info *info)
{
	mca_log_info("enable parallel charging! cp_total_ibus: %d\n", info->cp_total_ibus);
	platform_class_buckchg_ops_set_buck_fsw(BUCK_MAIN, 18000);
	mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
	mca_vote_override(info->buck_input_votable, "parallel", true, info->buck_icl_fcc_curr[0]);
	mca_vote_override(info->buck_fcc_votable, "parallel", true, info->buck_icl_fcc_curr[1]);
	info->buck_parallel_on = true;
}

static void quick_charge_cp_set_mode(struct quick_charge_info *info, int mode)
{
	int role = info->cp_role;

	if (role == CP_BOTH) {
		platform_class_cp_set_mode(CP_MASTER, mode);
		role = CP_SLAVE;
	}
	platform_class_cp_set_mode(role, mode);
}

static void quick_charge_stop_charging(struct quick_charge_info *info)
{
	int cp_vbus = 0, n, role;
	u8 otg = 0;

	mca_log_err("stop charge\n");
	platform_class_cp_set_charging_enable(CP_MASTER, false);
	platform_class_cp_set_charging_enable(CP_SLAVE, false);
	if (info->support_pdc) {
		platform_class_cp_set_adjustadble_timeout(CP_MASTER, 40);
		platform_class_cp_set_adjustadble_timeout(CP_SLAVE, 40);
		platform_class_cp_set_batovp_th(info->cp_role, 0);
		if (info->cp_role == CP_BOTH)
			platform_class_cp_set_batovp_th(CP_BOTH, 0);
	}
	cancel_delayed_work_sync(&info->vfc_work);

	role = info->cp_role;
	if (role == CP_BOTH) {
		platform_class_cp_set_default_fsw(CP_MASTER);
		role = CP_SLAVE;
	}
	platform_class_cp_set_default_fsw(role);

	info->eu_timer_start = 0;
	info->eu_timer_on = false;
	info->eu_limited = false;
	info->eu_cnt = 0;
	quick_charge_queue_reset(&info->ibat_queue);
	quick_charge_queue_reset(&info->q_b);
	quick_charge_queue_reset(&info->rbus_queue);
	quick_charge_queue_reset(&info->rbus_avg_queue);
	info->force_normal_volt = false;
	info->flag_3713 = false;
	info->buck_parallel_fcc = 0;
	info->dual_cp_count = 0;
	info->flip_cur = 0;
	info->single_path_start_ms = 0;
	info->adp_curr_limited = false;
	info->rbus_first_set = false;
	info->is_cuktech = false;

	if (info->adp_type == QC_TYPE_PD_PPS && mca_strategy_is_support_pps_100w())
		info->req_volt = VOLT_5V;
	else
		info->req_volt = VOLT_9V;
	if (info->antiburn)
		info->req_volt = VOLT_5V;
	info->req_curr = 2000;
	info->switch_to_pmic = true;

	/* bring the adapter down before the charge pump input is left floating */
	for (n = STOP_VBUS_TRIES; n > 0; n--) {
		platform_class_cp_get_bus_voltage(CP_MASTER, &cp_vbus);
		mca_log_info("avoid vusb_ovp. cp_vbus: %d\n", cp_vbus);
		if (cp_vbus < CP_VBUS_SAFE_MV)
			break;
		if (quick_charge_req_adp_volt_and_cur(info))
			mca_log_err("stop req volt failed\n");
		msleep(300);
	}

	if (info->otg_wls_mutex)
		protocol_class_pd_get_otg_plugin_status(PD_PORT, &otg);
	if (info->otg_wls_mutex && otg == 1)
		mca_log_err("otg present, skip set cp mode\n");
	else
		quick_charge_cp_set_mode(info, 1);

	if (info->en_buck_parallel_chg && info->buck_parallel_on)
		strategy_quickchg_disable_buck_parallel_charging(info);
	if (info->support_pdc)
		strategy_quickchg_disable_pmic_dynamic_charging(info);

	mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
	mca_vote(info->buck_input_votable, "wire_qc", false, 0);
	mca_vote(info->curr_max_votable, "anti_disconn", false, 0);
	mca_vote(info->curr_max_votable, "third-party", false, 0);
	mca_vote(info->curr_max_votable, "non_mi_pps", false, 0);
	if (info->support_base_flip) {
		mca_vote(info->curr_max_votable, "base-flip", false, 0);
		mca_vote_override(info->buck_input_votable, "parallel", false, 0);
		mca_vote_override(info->buck_fcc_votable, "parallel", false, 0);
	}
	platform_class_cp_enable_adc(CP_MASTER, false);
	platform_class_cp_enable_adc(CP_SLAVE, false);
	info->cur_stage[0] = 0;
	info->cur_stage[1] = 0;
	info->rsvd_3216 = 0;
	info->switch_to_pmic = false;
	if (info->charge_flag != QC_FLAG_DONE)
		info->charge_flag = QC_FLAG_IDLE;
}

static void quick_charge_update_source_capabilities(struct quick_charge_info *info,
						    struct adapter_power_cap *cap);
static int quick_charge_adjust_adapter_mode(struct quick_charge_info *info);
static void quick_charge_select_cur_work_mode(struct quick_charge_info *info);
static void quick_charge_update_work_mode_para(struct quick_charge_info *info);
static void quick_charge_start_charging(struct quick_charge_info *info);

static void quick_charge_exit_charging(struct quick_charge_info *info)
{
	info->online = 0;
	info->is_qc = false;
	info->taper_done_no_retry = false;
	info->taper_cnt = 0;
	mca_vote(info->curr_max_votable, "sw_ocp", false, 0);
	mca_vote(info->chg_en_votable, "vbat_ovp", false, 1);
	mca_vote(info->chg_en_votable, "lpd", false, 0);
	mca_vote(info->chg_en_votable, "ptf", false, 0);
	mca_log_err("exit quick charge\n");
	cancel_delayed_work_sync(&info->ovp_monitor_work);
	cancel_delayed_work_sync(&info->pps_ptf_work);
	if (!info->pdc_enabled) {
		cancel_delayed_work_sync(&info->delay_enable_pmic_work);
		queue_delayed_work(system_wq, &info->delay_enable_pmic_work, 0);
	}
	quick_charge_force_stop(info);
	memset(&info->run, 0, sizeof(info->run));
	strategy_class_fg_set_fastcharge(0);
}

static void quick_charge_stop_locked(struct quick_charge_info *info)
{
	info->cap_change = 1;
	mutex_lock(&info->data_lock);
	mca_log_info("Acquire mutex_lock\n");
	quick_charge_force_stop(info);
	mutex_unlock(&info->data_lock);
	mca_log_info("Release mutex_lock\n");
	info->cap_change = 0;
}

static void quick_charge_try_keep_charging(struct quick_charge_info *info)
{
	struct adapter_power_cap cap = { 0 };
	int old_mode = info->work_mode, i;

	mca_log_info("charge_flag: %d, max_power: %d, support_keep_pdo: %d\n", info->charge_flag,
		     info->max_power, info->support_keep_pdo);
	if (info->charge_flag != QC_FLAG_RUNNING || info->adp_type != QC_TYPE_PD_PPS_EX ||
	    !info->support_keep_pdo)
		goto stop;

	if (protocol_class_get_adapter_power_cap(info->protocol, &cap)) {
		mca_log_err("get adapter power cap failed\n");
		goto stop;
	}

	for (i = 0; i < PDO_MAX; i++) {
		mca_log_info("cap[%d] min_voltage: %d->%d, max_voltage: %d->%d, max_current: %d->%d\n",
			     i, info->src_cap[i].min_volt, cap.pdo[i].min_volt,
			     info->src_cap[i].max_volt, cap.pdo[i].max_volt,
			     info->src_cap[i].max_curr, cap.pdo[i].max_curr);
		if (cap.pdo[i].min_volt != info->src_cap[i].min_volt ||
		    cap.pdo[i].max_volt != info->src_cap[i].max_volt ||
		    cap.pdo[i].max_curr > info->src_cap[i].max_curr)
			goto stop;
	}

	quick_charge_update_source_capabilities(info, &cap);
	if (quick_charge_adjust_adapter_mode(info)) {
		mca_log_err("adjust adapter mode failed\n");
		goto stop;
	}

	quick_charge_select_cur_work_mode(info);
	if (info->work_mode != old_mode) {
		mca_log_info("change work mode %d->%d\n", old_mode, info->work_mode);
		goto stop;
	}

	quick_charge_update_work_mode_para(info);
	info->keep_pdo = true;
	info->keep_pdo_time = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
	mca_log_info("keep_pdo: %d\n", info->keep_pdo);
	return;

stop:
	quick_charge_stop_locked(info);
}

static void quick_charge_pre_charge_check(struct quick_charge_info *info)
{
	struct adapter_power_cap cap = { 0 };
	bool present = false;

	if (info->charge_flag == QC_FLAG_RUNNING)
		return;

	if (!info->online) {
		mca_strategy_func_get_status(STRATEGY_BUCKCHG, BUCK_STATUS_ONLINE, &info->online);
		mca_log_err("check charger online: %d\n", info->online);
		if (!info->online)
			return;
	}

	if (!strategy_class_fg_is_chip_ok()) {
		mca_log_info("fg i2c error, exit pre charge check\n");
		return;
	}
	if (!strategy_class_fg_ops_is_vacc_ok()) {
		mca_log_info("vacc not ok, exit pre charge check\n");
		return;
	}
	if (info->ovp_ban_cp) {
		mca_log_info("ovp_check:ban opening cp, exit quick charging\n");
		return;
	}
	if (info->try_en_cp_count >= OVP_TRY_EN_CP_MAX) {
		mca_log_info("ovp_check:try_en_cp_count:%d, exit quick charging\n",
			     info->try_en_cp_count);
		return;
	}

	platform_class_cp_get_present(CP_MASTER, &present);
	if (!present) {
		mca_log_info("cp not present, exit pre charge check\n");
		return;
	}

	if (!info->support_pdc) {
		info->soc = strategy_class_fg_ops_get_soc();
		if (info->soc >= PRE_CHECK_SOC_MAX) {
			mca_log_err("soc too high\n");
			return;
		}
	}

	if (info->total_err >= PRE_CHECK_ERR_MAX) {
		mca_log_err("total err too many\n");
		info->charge_flag = QC_FLAG_ERR;
		return;
	}

	if (info->force_stop || !info->cur_support_mode || !info->chg_enable ||
	    (!info->support_pdc && info->taper_done_no_retry)) {
		mca_log_err("force_stop: %d, cur_support_mode: %d, chg_enable: %d, taper_done_no_retry: %d\n",
			    info->force_stop, info->cur_support_mode, info->chg_enable,
			    info->taper_done_no_retry);
		return;
	}

	if (quick_charge_check_charge_done_once(info)) {
		mca_log_info("charge done once, check next loop\n");
		return;
	}

	if (!info->adp_type) {
		mca_strategy_func_get_status(STRATEGY_BUCKCHG, BUCK_STATUS_CHG_TYPE,
					     &info->adp_type);
		mca_log_err("check charger real type: %d\n", info->adp_type);
	}

	if (info->adp_type == QC_TYPE_HVDCP3 || info->adp_type == QC_TYPE_HVDCP3P5) {
		info->work_mode = QC_MODE_DIV2;
		info->min_adp_volt = 5000;
		info->max_adp_volt = 9500;
		info->max_adp_curr = 2500;
	} else if (info->adp_type == QC_TYPE_PD_PPS || info->adp_type == QC_TYPE_PD_PPS_EX) {
		if (protocol_class_get_adapter_power_cap(info->protocol, &cap)) {
			info->total_err++;
			mca_log_err("get pdos failed, err=%d\n", info->total_err);
			return;
		}
		quick_charge_update_source_capabilities(info, &cap);
		if (quick_charge_adjust_adapter_mode(info)) {
			info->total_err++;
			mca_log_err("get adapt mode fail, err=%d\n", info->total_err);
			return;
		}
		if (!quick_charge_check_third_pps_charger(info)) {
			mca_log_info("thrid pps charger not support cp charging\n");
			return;
		}
		quick_charge_select_cur_work_mode(info);
	} else {
		mca_log_err("unsupported adp_type: %d\n", info->adp_type);
		return;
	}

	quick_charge_update_work_mode_para(info);
	mutex_lock(&info->data_lock);
	mca_log_info("Acquire mutex_lock\n");
	quick_charge_start_charging(info);
	mutex_unlock(&info->data_lock);
	mca_log_info("Release mutex_lock\n");
}

static void quick_charge_vote_onoff(struct mca_votable *votable, const char *client, int value)
{
	mca_vote(votable, client, value != 0, value == 0);
}

static int quick_charge_process_event(int event, int value, void *data)
{
	struct quick_charge_info *info = data;
	int ocp;

	if (!info)
		return -1;

	mca_log_info("event: %d, value: %d\n", event, value);
	switch (event) {
	case QC_EV_USB_DISCONNECT:
		quick_charge_exit_charging(info);
		break;
	case QC_EV_USB_CONNECT:
		info->online = 1;
		break;
	case QC_EV_CHARGER_TYPE:
		mca_log_info("change type change event %d cur %d\n", value, info->adp_type);
		if (info->adp_type == value)
			break;
		info->adp_type = value;
		if (value == QC_TYPE_HVDCP3 || value == QC_TYPE_HVDCP3P5) {
			info->is_qc = true;
			info->protocol = QC_PROTOCOL_QC;
			break;
		}
		if (value != QC_TYPE_PD_PPS && value != QC_TYPE_PD_PPS_EX)
			break;
		info->protocol = QC_PROTOCOL_PD;
		if (value == QC_TYPE_PD_PPS_EX) {
			info->is_pps_ex = true;
			protocol_class_pd_get_support_keep_pdo(PD_PORT, &info->support_keep_pdo);
			if (!info->pps_ptf_default)
				break;
		} else if (!mca_strategy_is_support_pps_100w() && !info->pps_ptf_default) {
			break;
		}
		if (info->support_pps_status_immediate_req)
			info->pps_ptf_report = true;
		queue_delayed_work(system_wq, &info->pps_ptf_work,
				   msecs_to_jiffies(info->pps_ptf_interval));
		break;
	case QC_EV_PD_VERIFY_START:
		quick_charge_try_keep_charging(info);
		break;
	case QC_EV_WLS_REVCHG:
		mca_log_info("wireless revchg event %d\n", value);
		mca_vote(info->chg_disable_votable, "wireless_revchg", true, value);
		break;
	case QC_EV_CP_VBAT_OVP:
		if (info->online && info->support_pdc) {
			mca_log_info("cp vbat ovp, bat_ovp_count++\n");
			info->bat_ovp_count++;
		}
		break;
	case QC_EV_CP_CBOOT_SHORT:
		quick_charge_vote_onoff(info->chg_en_votable, "cp_cboot_short", value);
		mca_log_info("check cp cboot short to determine whether to exit quick charge");
		break;
	case QC_EV_ANTIBURN:
		info->antiburn = value;
		mca_log_info("anti-burn change event %d\n", value);
		mca_vote(info->chg_disable_votable, "antiburn", true, value);
		break;
	case QC_EV_BATT_MISS:
		mca_vote(info->chg_disable_votable, "batt_miss", value != 0, value ? 1 : 0);
		break;
	case QC_EV_BATT_AUTH:
		mca_vote(info->chg_disable_votable, "batt_auth", false, 0);
		break;
	case QC_EV_BATT_EMERG:
		mca_vote(info->chg_disable_votable, "batt_emerg", true, 1);
		break;
	case QC_EV_BATT_SAFE_LVL:
		if (info->support_batt_safe_lvl) {
			info->batt_safe_lvl_active = true;
			mca_log_info("batt_safe_lvl: activate current_ratio limit\n");
		}
		break;
	case QC_EV_LPD:
		quick_charge_vote_onoff(info->chg_en_votable, "lpd", value);
		mca_log_info("check lpd status to determine whether to exit quick charge");
		break;
	case QC_EV_CC_SHORT_VBUS:
		quick_charge_vote_onoff(info->chg_en_votable, "cc_short_vbus", value);
		mca_log_info("check cc short vbus to determine whether to exit quick charge");
		break;
	case QC_EV_VBAT_OVP:
		if (value)
			mca_vote(info->chg_en_votable, "vbat_ovp", true, 0);
		else
			mca_vote(info->chg_en_votable, "vbat_ovp", false, 1);
		break;
	case QC_EV_BASE_FLIP:
		if (value == 1 || value == 3)
			ocp = BASE_FLIP_OCP_LOW;
		else if (value == 2)
			ocp = BASE_FLIP_OCP_HIGH;
		else
			ocp = 0;
		mca_log_info("support_base_flip: %d, sw_ocp_curr: %d", info->support_base_flip,
			     ocp);
		if (ocp && info->support_base_flip)
			mca_vote(info->curr_max_votable, "sw_ocp", true, ocp);
		else
			mca_vote(info->curr_max_votable, "sw_ocp", false, 0);
		break;
	case QC_EV_RESTART:
		if (info->online)
			quick_charge_force_stop(info);
		break;
	case QC_EV_STOP_CHARGING:
		quick_charge_force_stop(info);
		break;
	case QC_EV_55:
		info->ev55 = value;
		break;
	case QC_EV_CSD_PULSE:
		mca_log_info("csd pulse event %d\n", value);
		mca_vote(info->chg_disable_votable, "csd_pulse", true, value);
		break;
	case QC_EV_PPS_PTF:
		info->pps_ptf = value;
		mca_log_info("pps_ptf= %d\n", value);
		if ((info->pps_ptf & ~1) == 2) {
			mca_log_info("exit quick charge when PPS_PTF too high %d\n", value);
			mca_vote(info->chg_en_votable, "ptf", true, 0);
		} else {
			mca_vote(info->chg_en_votable, "ptf", false, 0);
		}
		break;
	case QC_EV_EU_MODEL:
		mca_log_err("set is_eu_model %d\n", value);
		info->is_eu_model = value;
		break;
	case QC_EV_PLATE_SHOCK:
		mca_vote(info->chg_en_votable, "plate_shock", value != 0, 0);
		break;
	case QC_EV_ALLOW_CHARGE:
		mca_vote(info->chg_en_votable, "handle", value == 0, 0);
		break;
	case QC_EV_TRY_QUICK:
		quick_charge_pre_charge_check(info);
		break;
	case QC_EV_SINK_SUSPEND:
		if (value) {
			platform_class_cp_set_charging_enable(CP_MASTER, false);
			platform_class_cp_set_charging_enable(CP_SLAVE, false);
			mca_log_info("Enter bSinkPowerSuspend\n");
		}
		mca_vote(info->chg_disable_votable, "bSinkPowerSuspend", true, value);
		break;
	case QC_EV_DEBUG_SOC_LIMIT:
		mca_vote(info->chg_disable_votable, "debug_soc_limit", true, value);
		break;
	default:
		break;
	}

	return 0;
}

static int quick_charge_get_status(int status, void *val, void *data)
{
	struct quick_charge_info *info = data;
	struct qc_volt_para *vp;
	int *out = val;

	if (!info)
		return -1;

	switch (status) {
	case QC_STATUS_STATE:
		*out = info->charge_flag;
		break;
	case QC_STATUS_QC_TYPE:
		*out = info->quick_charge_type;
		break;
	case QC_STATUS_CURR_MAX:
		*out = info->curr_max;
		break;
	case QC_STATUS_POWER_MAX:
		*out = info->power_max / 1000;
		break;
	case QC_STATUS_CHK_FLAGS:
		if (info->force_stop)
			*out = 0;
		else
			*out = info->chg_enable << 9 | info->div_en[0] << 8 |
			       info->path_en[0][0] << 7 | info->path_en[0][1] << 6 |
			       info->div_en[1] << 5 | info->path_en[1][0] << 4 |
			       info->path_en[1][1] << 3 | info->div_en[2] << 2 |
			       info->path_en[2][0] << 1 | info->path_en[2][0];
		break;
	case QC_STATUS_11:
		*out = info->cp_mode;
		break;
	case QC_STATUS_12:
		*out = info->vbus;
		break;
	case QC_STATUS_IBUS:
		*out = info->total_ibus;
		break;
	case QC_STATUS_ITERM:
		vp = info->volt_para[0];
		*out = vp->cnt ? vp->ent[vp->cnt - 1].cur_min : 1000;
		break;
	case QC_STATUS_TAPER_DONE:
		*out = info->taper_done_no_retry;
		break;
	case QC_STATUS_PDC_STATE:
		*out = info->pre_enable_pmic ? 1 : (info->pdc_active ? 2 : 0);
		break;
	case QC_STATUS_PDC_ACTIVE:
		*out = info->pdc_active != 0;
		break;
	default:
		return -1;
	}

	return 0;
}

static int quick_charge_shutdown(struct notifier_block *nb, unsigned long event, void *data)
{
	struct quick_charge_info *info = container_of(nb, struct quick_charge_info, reboot_nb);
	struct mca_event_uevent uevent = { "MCA_LOG_FULL_EVENT", 18 };

	mca_log_err("receive shutdown\n");
	mca_vote(info->chg_disable_votable, "shutdown", true, 1);
	if (info->ffc_flag)
		strategy_class_fg_set_fastcharge(0);
	mca_event_report_uevent(&uevent);
	msleep(20);
	mca_log_err("end shutdown\n");

	return 0;
}

static void quick_charge_pps_ptf_work(struct work_struct *work)
{
	static int check_num;
	struct quick_charge_info *info = container_of(work, struct quick_charge_info,
						      pps_ptf_work.work);

	if ((info->adp_type != QC_TYPE_PD_PPS || !mca_strategy_is_support_pps_100w()) &&
	    !info->pps_ptf_default) {
		check_num = 0;
		info->pps_ptf_report = false;
		return;
	}

	protocol_class_get_adapter_pps_ptf(info->protocol, &info->pps_ptf);
	if (info->pps_ptf) {
		check_num = 0;
	} else {
		info->pps_ptf = info->pps_ptf_default;
		mca_log_info("pps_ptf: %d, check_num: %d\n", info->pps_ptf, ++check_num);
		if (check_num >= PTF_CHECK_MAX) {
			check_num = 0;
			info->pps_ptf_report = false;
			mca_log_info("this pps charger not support to get ptf, stop get action\n");
			return;
		}
	}

	queue_delayed_work(system_wq, &info->pps_ptf_work, 2500);
	if (info->support_pps_status_immediate_req && info->pps_ptf_report) {
		info->pps_ptf_report = false;
		mca_strategy_func_process(STRATEGY_BUCKCHG, BUCK_EVENT_PPS_PTF, info->pps_ptf);
	}
}

static void quick_charge_delay_enable_pmic_work(struct work_struct *work)
{
	struct quick_charge_info *info = container_of(work, struct quick_charge_info,
						      delay_enable_pmic_work.work);

	mca_log_err("%ds after batt depolarize done, rerun enable pmic\n",
		    info->batt_depolarize_time_s);
	mca_vote(info->buck_chg_en_votable, "cp_chg_done", false, 0);
	mca_vote(info->buck_input_votable, "cp_chg_done", false, 0);
}

static void quick_charge_ovp_monitor_work(struct work_struct *work)
{
	struct quick_charge_info *info = container_of(work, struct quick_charge_info,
						      ovp_monitor_work.work);
	struct qc_volt_para *vp = info->volt_para[0];
	int vbat = info->vbat_cell[0], vfloat;

	if (info->stop_flag)
		return;

	if (info->support_pdc)
		vfloat = mca_get_client_vote(info->vterm_votable, "jeita");
	else
		vfloat = vp->ent[vp->cnt - 1].volt;

	quick_charge_read_vbat(info);
	strategy_class_fg_ops_get_cyclecount(&info->cyclecount);
	if (info->cyclecount >= info->drop_fv_cycle)
		vfloat += info->drop_fv_value;
	else if (!info->support_pdc)
		return;

	mca_log_info("ovp_check: vfloat = %d, vbat = %d, cyclecount = %d\n", vfloat, vbat,
		     info->cyclecount);
	if (info->cyclecount >= 801 && vbat > vfloat) {
		info->ovp_ban_cp = true;
	} else if (info->cyclecount >= 301 && info->cyclecount <= 800 && vbat > vfloat) {
		info->try_en_cp_count++;
	} else {
		queue_delayed_work(system_wq, &info->ovp_monitor_work, 25);
		return;
	}

	cancel_delayed_work_sync(&info->monitor_work);
	info->stop_flag = true;
	quick_charge_stop_charging(info);
}

static int strategy_quickchg_if_set_input_suspend(const char *user, char *value, void *data)
{
	struct quick_charge_info *info = data;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	mca_log_err("set_input_suspend: %d\n", val);
	if (val) {
		info->charge_flag = QC_FLAG_IDLE;
		info->taper_done_no_retry = false;
	}
	mca_vote(info->chg_en_votable, user, true, val == 0);

	return 0;
}

static int strategy_quickchg_if_get_input_suspend(char *buf, void *data)
{
	struct quick_charge_info *info = data;
	const char *client;

	if (!buf || !info)
		return -1;

	client = mca_get_effective_client(info->chg_en_votable);
	if (!client)
		return -1;

	scnprintf(buf, 128, "eff_client:%s %d", client,
		  mca_get_effective_result(info->chg_en_votable) == 0);

	return 0;
}

static int strategy_quickchg_if_set_chg_en(const char *user, unsigned int value, void *data)
{
	struct quick_charge_info *info = data;

	if (!user || !info)
		return -1;

	mca_vote(info->chg_en_votable, user, true, value != 0);

	return 0;
}

static int strategy_quickchg_if_get_chg_en(char *buf, void *data)
{
	struct quick_charge_info *info = data;
	const char *client;

	if (!buf || !info)
		return -1;

	client = mca_get_effective_client(info->chg_en_votable);
	if (!client)
		return -1;

	scnprintf(buf, 128, "eff_client:%s %d", client,
		  mca_get_effective_result(info->chg_en_votable));

	return 0;
}

static int strategy_quickchg_if_set_chg_cur(const char *user, char *value, void *data)
{
	struct quick_charge_info *info = data;
	int single = 0, multi = 0;

	if (!user || !value || !info)
		return -1;

	if (sscanf(value, "%d#%d", &single, &multi) != 2)
		return -1;

	mca_vote(info->single_chg_cur_votable, user, true, single);
	mca_vote(info->multi_chg_cur_votable, user, true, multi);

	return 0;
}

static int strategy_quickchg_if_get_chg_cur(char *buf, void *data)
{
	struct quick_charge_info *info = data;
	const char *single, *multi;

	if (!buf || !info)
		return -1;

	single = mca_get_effective_client(info->single_chg_cur_votable);
	if (!single)
		return -1;
	multi = mca_get_effective_client(info->multi_chg_cur_votable);
	if (!multi)
		return -1;

	scnprintf(buf, 128, "single:eff_client:%s %d multi:eff_client:%s %d", single,
		  mca_get_effective_result(info->single_chg_cur_votable), multi,
		  mca_get_effective_result(info->multi_chg_cur_votable));

	return 0;
}

static struct mca_charge_if_ops g_strategy_quickchg_if_ops = {
	.type_name = "quick",
	.set_input_suspend = strategy_quickchg_if_set_input_suspend,
	.get_input_suspend = strategy_quickchg_if_get_input_suspend,
	.set_chg_en = strategy_quickchg_if_set_chg_en,
	.get_chg_en = strategy_quickchg_if_get_chg_en,
	.set_chg_cur = strategy_quickchg_if_set_chg_cur,
	.get_chg_cur = strategy_quickchg_if_get_chg_cur,
};

static int strategy_quickchg_smartchg_delta_fv_callback(void *data, int fv)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", fv);
	info->smartchg_delta_fv = fv;

	return 0;
}

static int strategy_quickchg_smartchg_delta_ichg_callback(void *data, int ichg)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", ichg);
	info->smartchg_delta_ichg = ichg;

	return 0;
}

static int strategy_quickchg_smartchg_set_fcc_callback(void *data, int fcc)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_vote(info->curr_max_votable, "smartchg", fcc != 0, fcc);

	return 0;
}

static int strategy_quickchg_smartchg_soc_limit_callback(void *data, int sts)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", sts);
	mca_vote(info->chg_disable_votable, "soc_limit", true, sts);

	return 0;
}

static int strategy_quickchg_smartchg_pwr_boost_sts_callback(void *data, int sts)
{
	struct quick_charge_info *info = data;

	if (!info)
		return -1;

	info->pwr_boost_sts = sts;

	return 0;
}

static void strategy_quickchg_smartchg_baa_update_volt_info(struct quick_charge_info *info,
							    struct qc_baa_hdr *hdr)
{
	struct qc_temp_para *temp = &info->batt_para[0][0].para[hdr->idx];
	struct qc_volt_para *vp = hdr->ffc ? &temp->ffc_volt : &temp->volt;
	struct qc_volt_ent *ent, *old;
	int i;

	mca_log_info("wired para type: %d, ffc: %d, idx: %d, size: %d => %d, temp: %d:%d => %d:%d\n",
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
		ent[i] = hdr->ent[i];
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

static int strategy_quickchg_smartchg_update_baa_para(void *data, u8 *para, int wired_cnt,
						      int wls_cnt)
{
	struct quick_charge_info *info = data;
	struct qc_baa_hdr *hdr;
	u8 *p = para;
	int i;

	if (!info || !para) {
		mca_log_err("data or baa_para is NULL\n");
		return -1;
	}

	for (i = 0; i < wired_cnt + wls_cnt; i++) {
		hdr = (struct qc_baa_hdr *)p;
		if ((u32)hdr->size > BAA_VOLT_MAX)
			return -1;
		if (hdr->idx < 0 || hdr->idx >= info->batt_para[0][0].cnt)
			mca_log_err("temp_para_size: %d, temp_range.idx: %d is invalid\n",
				    hdr->idx >= info->batt_para[0][0].cnt, hdr->idx);
		else
			strategy_quickchg_smartchg_baa_update_volt_info(info, hdr);
		p += sizeof(*hdr) + hdr->size * sizeof(struct qc_volt_ent);
	}

	return 0;
}

static struct mca_smartchg_if_ops g_quickchg_smartchg_if_ops = {
	.type = SMARTCHG_TYPE_QUICK,
	.set_delta_fv = strategy_quickchg_smartchg_delta_fv_callback,
	.set_delta_ichg = strategy_quickchg_smartchg_delta_ichg_callback,
	.set_fcc = strategy_quickchg_smartchg_set_fcc_callback,
	.soc_limit_sts = strategy_quickchg_smartchg_soc_limit_callback,
	.pwr_boost_sts = strategy_quickchg_smartchg_pwr_boost_sts_callback,
	.update_baa_para = strategy_quickchg_smartchg_update_baa_para,
};

enum quick_charge_attr_list {
	QC_ATTR_MODE_ENABLE,
	QC_ATTR_CP_PATH_ENABLE,
	QC_ATTR_POWER_MAX,
	QC_ATTR_FAKE_PPS_PTF,
	QC_ATTR_QUICK_CHARGE_TYPE,
	QC_ATTR_CURRENT_LIMIT,
	QC_ATTR_CURRENT_RATIO,
	QC_ATTR_VOLT_DEC,
	QC_ATTR_VFC_IOUT,
	QC_ATTR_VFC_ENABLE,
	QC_ATTR_PARALLEL_ICL_FCC,
	QC_ATTR_PARALLEL_EN_TH,
	QC_ATTR_PARALLEL_DIS_TH,
	QC_ATTR_VSTEP,
};

static ssize_t mca_quick_charge_sysfs_show(struct device *dev, struct device_attribute *attr,
					   char *buf);
static ssize_t mca_quick_charge_sysfs_store(struct device *dev, struct device_attribute *attr,
					    const char *buf, size_t count);

static struct mca_sysfs_attr_info mca_quick_charge_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_MODE_ENABLE, mode_enable),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_CP_PATH_ENABLE, cp_path_enable),
	mca_sysfs_attr_ro(mca_quick_charge_sysfs, 0444, QC_ATTR_POWER_MAX, power_max),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_FAKE_PPS_PTF, fake_pps_ptf),
	mca_sysfs_attr_ro(mca_quick_charge_sysfs, 0444, QC_ATTR_QUICK_CHARGE_TYPE,
			  quick_charge_type),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_CURRENT_LIMIT, current_limit),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_CURRENT_RATIO, current_ration),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_VOLT_DEC, volt_dec),
	mca_sysfs_attr_ro(mca_quick_charge_sysfs, 0444, QC_ATTR_VFC_IOUT, vfc_iout),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_VFC_ENABLE, vfc_enable),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_PARALLEL_ICL_FCC,
			  parallel_icl_fcc),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_PARALLEL_EN_TH, parallel_en_th),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_PARALLEL_DIS_TH, parallel_dis_th),
	mca_sysfs_attr_rw(mca_quick_charge_sysfs, 0664, QC_ATTR_VSTEP, vstep),
};

#define QC_SYSFS_ATTRS_SIZE ARRAY_SIZE(mca_quick_charge_sysfs_field_tbl)

static struct attribute *mca_quick_charge_sysfs_attrs[QC_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group mca_quick_charge_sysfs_attr_group = {
	.attrs = mca_quick_charge_sysfs_attrs,
};

static ssize_t mca_quick_charge_sysfs_show(struct device *dev, struct device_attribute *attr,
					   char *buf)
{
	struct quick_charge_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	ssize_t len = 0;
	int i;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, mca_quick_charge_sysfs_field_tbl,
					  QC_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case QC_ATTR_MODE_ENABLE:
		return snprintf(buf, PAGE_SIZE, "div4_en=%d div2_en=%d div1_en=%d\n",
				info->div_en[2], info->div_en[1], info->div_en[0]);
	case QC_ATTR_CP_PATH_ENABLE:
		return snprintf(buf, PAGE_SIZE,
				"div4_m=%d div4_s=%d div2_m=%d div2_s=%d div1_m=%d div1_s=%d\n",
				info->path_en[2][0], info->path_en[2][1], info->path_en[1][0],
				info->path_en[1][1], info->path_en[0][0], info->path_en[0][1]);
	case QC_ATTR_POWER_MAX:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->power_max);
	case QC_ATTR_FAKE_PPS_PTF:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->pps_ptf_default);
	case QC_ATTR_QUICK_CHARGE_TYPE:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->quick_charge_type);
	case QC_ATTR_CURRENT_LIMIT:
		return snprintf(buf, PAGE_SIZE,
				"div4_s=%d div4_m=%d div2_s=%d div2_m=%d div1_s=%d div1_m=%d\n",
				info->cur_limit[2][0], info->cur_limit[2][1], info->cur_limit[1][0],
				info->cur_limit[1][1], info->cur_limit[0][0],
					info->cur_limit[0][1]);
	case QC_ATTR_CURRENT_RATIO:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->cur_ratio);
	case QC_ATTR_VOLT_DEC:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->volt_dec);
	case QC_ATTR_VFC_IOUT:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->vfc_iout);
	case QC_ATTR_VFC_ENABLE:
		return snprintf(buf, PAGE_SIZE, "%d\n", info->support_cp_vfc);
	case QC_ATTR_PARALLEL_ICL_FCC:
		return snprintf(buf, PAGE_SIZE, "%d %d\n", info->buck_icl_fcc_curr[0],
				info->buck_icl_fcc_curr[1]);
	case QC_ATTR_PARALLEL_EN_TH:
		return snprintf(buf, PAGE_SIZE, "%d %d\n", info->buck_en_th[0],
				info->buck_en_th[1]);
	case QC_ATTR_PARALLEL_DIS_TH:
		return snprintf(buf, PAGE_SIZE, "%d %d\n", info->buck_dis_th[0],
				info->buck_dis_th[1]);
	case QC_ATTR_VSTEP:
		for (i = 0; i < info->vstep_cnt && i < QC_PARA_MAX; i++)
			len += snprintf(buf + len, PAGE_SIZE - len, "%d %d %d %d %d\n",
					info->vstep[i].ratio, info->vstep[i].cycle_max,
					info->vstep[i].cap_min, info->vstep[i].vgap_min,
					info->vstep[i].step);
		return len;
	default:
		return 0;
	}
}

static void quick_charge_set_chg_enable(struct quick_charge_info *info, const char *buf)
{
	char name[16] = { 0 };
	int val = 0, idx;

	if (sscanf(buf, "%15s %d", name, &val) != 2) {
		mca_log_err("unable to parse input:%s\n", buf);
		return;
	}

	if (!strcmp(name, "all")) {
		mca_log_info("set all mode enable %d\n", val);
		info->div_en[0] = val;
		info->div_en[1] = val;
		info->div_en[2] = val;
		if (val) {
			info->cur_support_mode = info->support_mode;
			return;
		}
		info->cur_support_mode = 0;
		if (info->charge_flag == QC_FLAG_RUNNING)
			quick_charge_force_stop(info);
		return;
	}

	if (!strcmp(name, "div4"))
		idx = 2;
	else if (!strcmp(name, "div2"))
		idx = 1;
	else if (!strcmp(name, "div1"))
		idx = 0;
	else
		return;

	if (info->div_en[idx] == val)
		return;

	info->div_en[idx] = val;
	if (val) {
		info->cur_support_mode |= BIT(idx);
		return;
	}

	info->cur_support_mode &= ~BIT(idx);
	if (info->work_mode == BIT(idx) && info->charge_flag == QC_FLAG_RUNNING)
		quick_charge_force_stop(info);
}

static void quick_charge_set_path_enable(struct quick_charge_info *info, const char *buf)
{
	char name[16];
	int div, val, idx;

	while (1) {
		while (*buf == ' ')
			buf++;
		memset(name, 0, sizeof(name));
		if (!*buf || sscanf(buf, "div%d_%15s %d", &div, name, &val) != 3)
			return;

		if (div == 1)
			idx = 0;
		else if (div == 2)
			idx = 1;
		else if (div == 4)
			idx = 2;
		else
			return;

		if (!strcmp(name, "master")) {
			info->path_en[idx][0] = val;
			buf += 13;
		} else if (!strcmp(name, "slave")) {
			info->path_en[idx][1] = val;
			buf += 12;
		} else {
			return;
		}
	}
}

static void quick_charge_parse_vstep_debug_para(struct quick_charge_info *info, const char *buf)
{
	struct qc_vstep vstep[QC_PARA_MAX] = { 0 };
	char *dup, *str, *row, *tok;
	int cnt = 0, i, *v;

	dup = kstrdup(buf, GFP_KERNEL);
	mca_log_info("input buf: %s\n", buf);
	if (!dup)
		return;

	str = dup;
	while ((row = strsep(&str, ","))) {
		if (cnt == QC_PARA_MAX) {
			mca_log_err("input too many vstep para");
			goto out;
		}
		v = (int *)&vstep[cnt];
		for (i = 0; i < 5; i++) {
			tok = strsep(&row, " ");
			if (!tok || kstrtoint(tok, 10, &v[i])) {
				mca_log_err("input vstep para error");
				goto out;
			}
		}
		cnt++;
	}

	info->vstep_cnt = cnt;
	for (i = 0; i < cnt; i++) {
		info->vstep[i] = vstep[i];
		mca_log_info("set vstep_para[%d]: %d %d %d %d %d\n", i, vstep[i].ratio,
			     vstep[i].cap_min, vstep[i].cycle_max, vstep[i].vgap_min,
			     vstep[i].step);
	}

out:
	kfree(dup);
}

static ssize_t mca_quick_charge_sysfs_store(struct device *dev, struct device_attribute *attr,
					    const char *buf, size_t count)
{
	struct quick_charge_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, mca_quick_charge_sysfs_field_tbl,
					  QC_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case QC_ATTR_MODE_ENABLE:
		quick_charge_set_chg_enable(info, buf);
		break;
	case QC_ATTR_CP_PATH_ENABLE:
		quick_charge_set_path_enable(info, buf);
		break;
	case QC_ATTR_FAKE_PPS_PTF:
		if (sscanf(buf, "%d", &info->pps_ptf_default) != 1)
			break;
		info->pps_ptf = info->pps_ptf_default;
		mca_strategy_func_process(STRATEGY_BUCKCHG, BUCK_EVENT_PPS_PTF, info->pps_ptf);
		mca_strategy_func_process(STRATEGY_QUICKCHG, QC_EV_PPS_PTF, info->pps_ptf);
		break;
	case QC_ATTR_CURRENT_RATIO:
		mca_log_info("set quick charge current ratio: %s\n", buf);
		if (sscanf(buf, "%d", &info->cur_ratio) != 1)
			break;
		if (info->support_batt_safe_lvl) {
			if ((unsigned int)info->cur_ratio > 99)
				info->cur_ratio = 0;
			else
				charger_partition_write_batt_safe_ilim(info->cur_ratio);
		}
		break;
	case QC_ATTR_VOLT_DEC:
		if (sscanf(buf, "%d", &info->volt_dec) != 1)
			break;
		break;
	case QC_ATTR_VFC_ENABLE:
		if (sscanf(buf, "%d", &info->support_cp_vfc) != 1)
			break;
		break;
	case QC_ATTR_PARALLEL_ICL_FCC:
		if (sscanf(buf, "%d %d", &info->buck_icl_fcc_curr[0],
			   &info->buck_icl_fcc_curr[1]) != 2)
			break;
		mca_log_info("set parallel chg buck icl: %d, fcc: %d\n", info->buck_icl_fcc_curr[0],
			     info->buck_icl_fcc_curr[1]);
		break;
	case QC_ATTR_PARALLEL_EN_TH:
		if (sscanf(buf, "%d %d", &info->buck_en_th[0], &info->buck_en_th[1]) != 2)
			break;
		mca_log_info("set parallel chg enable th: %d %d\n", info->buck_en_th[0],
			     info->buck_en_th[1]);
		break;
	case QC_ATTR_PARALLEL_DIS_TH:
		if (sscanf(buf, "%d %d", &info->buck_dis_th[0], &info->buck_dis_th[1]) != 2)
			break;
		mca_log_info("set parallel chg disable th: %d %d\n", info->buck_dis_th[0],
			     info->buck_dis_th[1]);
		break;
	case QC_ATTR_VSTEP:
		quick_charge_parse_vstep_debug_para(info, buf);
		break;
	default:
		break;
	}

	return count;
}

static void quick_charge_update_source_capabilities(struct quick_charge_info *info,
						    struct adapter_power_cap *cap)
{
	struct adapter_pdo *pdo;
	int i, power;

	if (!cap) {
		mca_log_err("cap_info is null\n");
		return;
	}

	memset(info->src_cap, 0, sizeof(info->src_cap));
	for (i = 0; i < cap->nums && i < PDO_MAX; i++) {
		pdo = &cap->pdo[i];
		if (!pdo->max_volt)
			break;
		info->src_cap[i].type = pdo->type;
		info->src_cap[i].max_curr = pdo->max_curr;
		info->src_cap[i].min_volt = pdo->min_volt;
		info->src_cap[i].max_volt = pdo->max_volt;
		info->src_cap[i].rsvd = pdo->rsvd;
		power = pdo->max_curr * pdo->max_volt / 1000000;
		info->max_power = max(info->max_power, power);
	}
}

static int quick_charge_adjust_adapter_mode(struct quick_charge_info *info)
{
	/* two cells in series need twice the bus voltage for the same divider */
	int shift = info->batt_type == 2;
	int div4_volt = 18000 << shift, div4_min = 12000 << shift;
	int div2_volt = 9000 << shift, div2_min = 6000 << shift;
	int div1_volt = 4500 << shift, div1_min = 3600 << shift;
	struct qc_src_cap *cap;
	int mode = 0, i;

	for (i = 0; i < PDO_MAX; i++) {
		cap = &info->src_cap[i];
		if (!cap->max_volt)
			break;
		if (cap->max_volt >= div4_volt && cap->min_volt <= div4_min) {
			mode |= QC_MODE_DIV4;
			cap->mode_mask |= QC_MODE_DIV4;
		}
		if (cap->max_volt >= div2_volt && cap->min_volt <= div2_min) {
			mode |= QC_MODE_DIV2;
			cap->mode_mask |= QC_MODE_DIV2;
		}
		if (info->adp_type == QC_TYPE_PD_PPS_EX && cap->max_volt >= div1_volt &&
		    cap->min_volt <= div1_min) {
			mode |= QC_MODE_DIV1;
			cap->mode_mask |= QC_MODE_DIV1;
		}
		mca_log_info("cap[%d]: min_volt=%d, max_volt=%d, max_curr=%d, adp_mode=%d\n", i,
			     cap->min_volt, cap->max_volt, cap->max_curr, cap->mode_mask);
	}

	return mode ? 0 : -1;
}

static int quick_charge_check_adap_max_volt(struct quick_charge_info *info, int max_volt)
{
	int delta = 0;

	if ((info->adp_type == QC_TYPE_PD_PPS && max_volt > 10000) ||
	    info->zimi_cypress_flag == 1)
		delta = 1000;

	mca_log_info("adp_type: %d, zimi_cypress_flag: %d, delta: %d, max_volt: %d\n",
		     info->adp_type, info->zimi_cypress_flag, delta, max_volt);

	return max_volt - delta;
}

static void quick_charge_select_cur_work_mode(struct quick_charge_info *info)
{
	int ibat_max[QC_DIV_NUM] = { 0 }, curr_max[QC_DIV_NUM] = { 0 };
	int cyclecount = 0, soc, ibat, i, idx, adp_idx;
	bool allow_div4 = !info->need_div2;
	struct qc_enable_cp_pdc *row;
	struct qc_pps_filter *f;
	struct qc_src_cap *cap;

	soc = strategy_class_fg_ops_get_soc();
	strategy_class_fg_ops_get_cyclecount(&cyclecount);
	if (info->support_pdc && info->need_trans_div2) {
		for (i = 0; i < info->enable_cp_pdc_cnt && i < 4; i++) {
			row = &info->enable_cp_pdc[i];
			if (cyclecount < row->para[0]) {
				if (soc >= row->para[2]) {
					mca_log_info("soc high, only use DIV2\n");
					allow_div4 = false;
				}
				break;
			}
		}
	}

	for (i = 0; i < PDO_MAX; i++) {
		cap = &info->src_cap[i];
		if (!cap->max_volt)
			break;
		if (allow_div4 &&
		    (info->adp_type == QC_TYPE_PD_PPS_EX || mca_strategy_is_support_pps_100w()) &&
		    (cap->mode_mask & info->cur_support_mode & QC_MODE_DIV4)) {
			ibat = min(4 * cap->max_curr, info->div_max_curr[2]);
			if (ibat >= ibat_max[2] && cap->max_curr >= curr_max[2]) {
				ibat_max[2] = ibat;
				curr_max[2] = cap->max_curr;
				info->adp_idx[2] = i;
			}
		}
		if (cap->mode_mask & info->cur_support_mode & QC_MODE_DIV2) {
			ibat = min(2 * cap->max_curr, info->div_max_curr[1]);
			if (ibat >= ibat_max[1] && cap->max_curr >= curr_max[1]) {
				ibat_max[1] = ibat;
				curr_max[1] = cap->max_curr;
				info->adp_idx[1] = i;
			}
		}
		if (cap->mode_mask & info->cur_support_mode & QC_MODE_DIV1) {
			ibat = min(cap->max_curr, info->div_max_curr[0]);
			if (ibat >= ibat_max[0] && cap->max_curr >= curr_max[0]) {
				ibat_max[0] = ibat;
				curr_max[0] = cap->max_curr;
				info->adp_idx[0] = i;
			}
		}
	}

	for (i = 0; i < QC_DIV_NUM; i++)
		mca_log_info("div%ld ibat_max %d index %d", BIT(i), ibat_max[i], info->adp_idx[i]);

	idx = ibat_max[1] > ibat_max[0];
	if (ibat_max[2] > ibat_max[idx])
		idx = 2;

	protocol_class_pd_get_zimi_cypress_flag(PD_PORT, &info->zimi_cypress_flag);
	adp_idx = info->adp_idx[idx];
	info->work_mode = BIT(idx);
	info->max_ibat = ibat_max[idx];
	if (adp_idx >= PDO_MAX)
		return;

	cap = &info->src_cap[adp_idx];
	info->min_adp_volt = cap->min_volt;
	info->max_adp_volt = cap->max_volt;
	if (info->protocol == QC_PROTOCOL_PD)
		info->max_adp_volt = quick_charge_check_adap_max_volt(info, cap->max_volt);
	info->max_adp_curr = cap->max_curr;

	if (info->adp_type == QC_TYPE_PD_PPS) {
		for (i = 0; i < info->pps_filter_cnt && i < QC_PARA_MAX; i++) {
			f = &info->pps_filter[i];
			if (cap->min_volt == f->min_volt && cap->max_volt == f->max_volt &&
			    cap->max_curr == f->max_curr) {
				mca_log_info("pps filter matched: min_volt=%d, max_volt=%d, max_curr=%d, ratio=%d\n",
					     f->min_volt, f->max_volt, f->max_curr, f->ratio);
				info->max_adp_curr = f->ratio * info->max_adp_curr / 1000;
				break;
			}
		}
	}

	if (info->is_third_pps && info->third_enable_cp) {
		info->max_adp_volt = min(info->max_adp_volt, info->third_max_volt);
		info->max_adp_curr = min(info->max_adp_curr, info->third_max_curr);
	}

	mca_log_info("index: %d, adp_index: %d, max_ibat_final: %d, min_volt: %d, max_volt: %d, max_curr: %d\n",
		     idx, adp_idx, info->max_ibat, info->min_adp_volt, info->max_adp_volt,
		     info->max_adp_curr);
}

static void quick_charge_update_work_mode_para(struct quick_charge_info *info)
{
	int idx, cp_mode, thermal;
	int *max;

	switch (info->work_mode) {
	case QC_MODE_DIV4:
		idx = 2;
		cp_mode = 0;
		break;
	case QC_MODE_DIV2:
		idx = 1;
		cp_mode = 1;
		break;
	case QC_MODE_DIV1:
		idx = 0;
		cp_mode = 2;
		break;
	default:
		idx = -1;
		break;
	}

	if (idx >= 0) {
		info->cp_mode = cp_mode;
		info->div_ratio = info->work_mode;
		info->delta_volt = info->div_delta_volt[idx];
		info->delta_ibat = info->div_delta_ibat[idx];
		info->single_curr = info->div_single_curr[idx];
		info->max_curr = info->div_max_curr[idx];
		info->non_mi_max_curr = info->non_mi_pps_max_curr[idx];
		info->open_path_th_cur = info->open_path_th[idx];
		info->multi_ibus_th_cur = info->multi_ibus_th[idx];
		info->again_multi_ibus_th_cur = info->again_multi_ibus_th[idx];
		info->ibus_inc_hys_cur = info->ibus_inc_hys[idx];
		info->ibus_dec_hys_cur = info->ibus_dec_hys[idx];
		info->thermal_max = &info->div1_single_max + 2 * idx;
		info->path_en_cur = info->path_en[idx];
		info->ibus_comp = info->ibus_compensation[idx];
		info->pdc_entry_icl = info->pdc_icl[idx];
	}

	max = info->thermal_max;
	if (info->cp_type == 1)
		thermal = max[1];
	else if (info->cp_type == 0)
		thermal = max[0];
	else
		thermal = 0;
	mca_vote(info->curr_max_votable, "thermal", thermal >= 1, thermal >= 1 ? thermal : 0);
	mca_vote(info->curr_max_votable, "channel", true,
		 info->cp_role == CP_BOTH ? info->max_curr : info->single_curr);
	mca_vote(info->curr_max_votable, "adapter", true, info->div_ratio * info->max_adp_curr);
	if (info->adp_type == QC_TYPE_PD_PPS && mca_strategy_is_support_pps_100w())
		mca_vote(info->curr_max_votable, "non_mi_pps", true, info->non_mi_max_curr);

	mca_log_info("delta_volt: %d, single_curr: %d, max_curr: %d, work_mode: %d\n",
		     info->delta_volt, info->single_curr, info->max_curr, info->work_mode);
}

static int quick_charge_pre_regulate_volt(struct quick_charge_info *info)
{
	int vbat = 0;

	if (platform_class_cp_get_battery_voltage(info->cp_role, &vbat)) {
		mca_log_err("open path get vbat fail\n");
		return -1;
	}

	info->req_volt = info->delta_volt + info->div_ratio * vbat;
	info->req_curr = 2000;
	quick_charge_req_adp_volt_and_cur(info);

	return quick_charge_msleep(300, info) ? -1 : 0;
}

static int quick_charge_tune_vbus(struct quick_charge_info *info)
{
	int lo = info->req_volt - 50, hi = info->req_volt + 200;
	int vbus = 0, step, n;

	for (n = 15; n > 0; n--) {
		if (platform_class_cp_get_bus_voltage(info->cp_role, &vbus))
			return -1;
		mca_log_info("open path tune vbus: %d\n", vbus);
		if (vbus >= lo && vbus <= hi) {
			mca_log_info("tune vbus OK: %d\n", vbus);
			mca_log_info("tune vbus end vbus_stat: %d\n", QC_TUNE_OK);
			return 0;
		}

		step = info->adp_type == QC_TYPE_HVDCP3 ? 200 : 40;
		if (vbus >= lo)
			step = -step;
		info->req_volt += step;
		quick_charge_req_adp_volt_and_cur(info);
		if (quick_charge_msleep(300, info))
			return -1;
	}

	mca_log_info("tune vbus end vbus_stat: %d\n", QC_TUNE_FAIL);

	return -1;
}

static int quick_charge_open_path(struct quick_charge_info *info)
{
	int ibus = 0, vbat = 0, vbus = 0, ret, en_ret, pre_ret, i, volt;
	bool enabled = false, logged;
	int mode_ret;

	ret = platform_class_cp_enable_adc(info->cp_role, true);
	mode_ret = platform_class_cp_set_mode(CP_MASTER, info->cp_mode);
	if (info->cp_type == 1)
		platform_class_cp_set_mode(CP_SLAVE, info->cp_mode);
	else
		ret |= mode_ret;
	if (ret) {
		mca_log_err("set cp_mode or adc failed\n");
		return ret;
	}

	if (info->adp_type == QC_TYPE_PD_PPS)
		mca_vote(info->buck_input_votable, "wire_qc", true, 100);
	else
		mca_vote(info->input_suspend_votable, "wire_qc", true, 1);
	if (info->support_pdc)
		platform_class_cp_enable_busucp(info->cp_role, false);
	msleep(300);

	pre_ret = quick_charge_pre_regulate_volt(info);
	if (info->support_pdc && info->pre_enable_pmic) {
		platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
		if (quick_charge_msleep(2000, info))
			return -1;
		ret = quick_charge_pre_regulate_volt(info) | pre_ret |
			quick_charge_update_ibus(info);
		if (ret) {
			mca_log_err("open path pre regulate volt fail\n");
			return ret;
		}
	}

	if (info->is_qc || quick_charge_tune_vbus(info))
		return -1;

	en_ret = platform_class_cp_set_charging_enable(info->cp_role, true);
	if (quick_charge_msleep(300, info))
		return -1;

	for (i = 10; i > 0; i--) {
		ret = platform_class_cp_get_bus_current(info->cp_role, &ibus) | en_ret;
		ret |= platform_class_cp_get_battery_voltage(info->cp_role, &vbat);
		ret |= platform_class_cp_get_bus_voltage(info->cp_role, &vbus);
		ret |= platform_class_cp_get_charging_enabled(info->cp_role, &enabled);
		if (ret) {
			mca_log_err("open path get ibus and cp anbale status fail\n");
			return ret;
		}

		logged = enabled;
		if (enabled) {
			en_ret = 0;
		} else {
			volt = info->delta_volt + info->div_ratio * vbat;
			mca_log_info("open_path_th: cur_adapt_volt %d, last_cur_adp_volt %d\n",
				     volt,
				     info->req_volt);
			info->req_volt = max(volt, info->req_volt);
			en_ret = platform_class_cp_set_charging_enable(info->cp_role, true);
			if (quick_charge_msleep(300, info))
				return -1;
		}

		mca_log_info("open_path_th: %d, ibus[%d]: %d, cp_enabled: %d, vbus: %d, vbat:%d\n",
			     info->open_path_th_cur, info->cp_role, ibus, logged, vbus, vbat);
		if (ibus > info->open_path_th_cur)
			break;

		info->req_volt += 40;
		quick_charge_req_adp_volt_and_cur(info);
		if (quick_charge_msleep(200, info))
			return -1;
	}

	if (enabled) {
		if (info->adp_type == QC_TYPE_PD_PPS) {
			mca_vote(info->input_suspend_votable, "wire_qc", true, 1);
			mca_vote(info->buck_input_votable, "wire_qc", false, 0);
		}
		return 0;
	}

	mca_charge_mievent_report(MIEVENT_CP_OPEN_FAIL, &info->cp_role, 1);
	if (info->cp_role < ARRAY_SIZE(info->ibus_err))
		info->ibus_err[info->cp_role]++;

	return -1;
}

static int quick_charge_qc_retry_to_enable_cp(struct quick_charge_info *info)
{
	int n;

	platform_class_cp_set_charging_enable(CP_MASTER, true);
	if (quick_charge_msleep(200, info))
		return -1;
	quick_charge_update_ibus(info);

	for (n = 0; n < 5 && info->total_ibus < 250; n++) {
		info->req_volt += info->adp_type == QC_TYPE_HVDCP3 ? 200 : 20;
		quick_charge_req_adp_volt_and_cur(info);
		if (quick_charge_msleep(100, info))
			return -1;
		quick_charge_update_ibus(info);
	}

	return 0;
}

static int quick_charge_get_qc_vbus_tune_status(struct quick_charge_info *info, int *ret)
{
	static int vbus_cp_mv_before;
	static int vbus_counts;
	int vbus = 0, err = 0, status;

	*ret = platform_class_cp_get_bus_voltage(CP_MASTER, &vbus);
	mca_log_info("vbus_cp_mv: %d\n", vbus);
	if (vbus == vbus_cp_mv_before && vbus_counts++ <= 4)
		return QC_TUNE_WAIT;

	vbus_cp_mv_before = vbus;
	vbus_counts = 0;
	if (vbus < 3000)
		return QC_TUNE_NO_VBUS;

	platform_class_cp_get_errorhl_stat(CP_MASTER, &err);
	if (!err && abs(vbus - info->req_volt) <= 1500)
		return QC_TUNE_OK;

	if (err == 1 || info->req_volt - vbus >= 1500)
		status = QC_TUNE_UP;
	else if (err == 2 || vbus - info->req_volt >= 1500)
		status = QC_TUNE_DOWN;
	else
		status = QC_TUNE_NONE;

	if (status != QC_TUNE_NONE)
		info->qc_tune_fail_cnt++;
	if (info->qc_tune_fail_cnt >= 40) {
		info->qc_tune_fail_cnt = 0;
		mca_log_err("XM_VBUS_TUNE_FAIL Reset QC 5V\n");
		protocol_class_qc_set_volt_cmd(0, QC_CMD_5V);
		return QC_TUNE_FAIL;
	}

	return status;
}

static int quick_charge_qc_open_path(struct quick_charge_info *info)
{
	int vbat = 0, ret, status, step, i;
	bool enabled = false;

	ret = platform_class_cp_enable_adc(CP_MASTER, true) |
	      platform_class_cp_set_mode(CP_MASTER, 1);
	if (ret) {
		mca_log_err("set cp_mode or adc failed\n");
		return ret;
	}

	ret = platform_class_cp_get_battery_voltage(CP_MASTER, &vbat);
	if (ret) {
		mca_log_err("open path get vbat fail\n");
		return ret;
	}

	if (info->support_pdc)
		platform_class_cp_enable_busucp(info->cp_role, false);
	info->req_curr = 2000;
	info->req_volt = info->delta_volt + 2 * vbat;
	mca_vote(info->input_suspend_votable, "wire_qc", true, 1);
	mca_log_info("set adp volt %d cur %d\n", info->req_volt, info->req_curr);
	quick_charge_req_adp_volt_and_cur(info);
	if (quick_charge_msleep(3000, info))
		return -1;

	for (i = 0; i < 40; i++) {
		status = quick_charge_get_qc_vbus_tune_status(info, &ret);
		mca_log_info("qc vbus tune status[%d]: %d\n", i, status);
		if (status == QC_TUNE_NO_VBUS || status == QC_TUNE_FAIL)
			return -1;
		if (status == QC_TUNE_OK)
			break;

		if (status == QC_TUNE_UP || status == QC_TUNE_DOWN) {
			step = info->adp_type == QC_TYPE_HVDCP3 ? 200 : 20;
			if (status == QC_TUNE_DOWN)
				step = -step;
			info->req_volt += step;
			protocol_class_qc_set_volt_cmd(0, status == QC_TUNE_UP ? QC_CMD_PLUS :
						       QC_CMD_MINUS);
		}
		if (ret)
			return ret;
		if (quick_charge_msleep(100, info))
			return -1;
	}

	if (i == 40)
		return 0;

	ret = platform_class_cp_set_charging_enable(CP_MASTER, true);
	if (ret) {
		mca_log_err("open path enable cp charging fail\n");
		return ret;
	}
	if (quick_charge_msleep(300, info))
		return -1;

	platform_class_cp_get_charging_enabled(CP_MASTER, &enabled);
	if (enabled) {
		mca_log_info("open path enable cp charging success\n");
		return 0;
	}

	mca_log_err("open path enable cp charging failed, retry\n");
	info->qc_retry_cnt++;
	if (quick_charge_qc_retry_to_enable_cp(info))
		return -1;

	platform_class_cp_get_charging_enabled(CP_MASTER, &enabled);
	if (enabled) {
		info->qc_retry_cnt = 0;
		mca_log_info("retry enable cp charging success\n");
		return 0;
	}

	if (info->qc_retry_cnt >= 5)
		info->qc_retry_cnt = 0;
	mca_charge_mievent_report(MIEVENT_CP_OPEN_FAIL, &info->cp_role, 1);

	return -1;
}

static int quick_charge_judge_vbat(struct quick_charge_info *info, int vterm)
{
	int vbat = 0;

	strategy_class_fg_ops_get_voltage(&vbat);
	if (info->support_pdc)
		info->max_vbat = vterm - 20;
	if (vbat < info->min_vbat || vbat > info->max_vbat) {
		mca_log_info("vbat %d is out of range, try next loop\n", vbat);
		return -1;
	}

	return 0;
}

static int quick_charge_judge_enable_cp(struct quick_charge_info *info, int vterm, int soc)
{
	int vbat = 0, cycle = 0, vfloat, i, cnt;
	struct qc_enable_cp_pdc *pdc;
	struct qc_enable_cp *row;

	info->pre_enable_pmic = 0;
	if (strategy_class_fg_ops_get_voltage(&vbat) |
	    strategy_class_fg_ops_get_cyclecount(&cycle)) {
		mca_log_err("get vbat or cycle count failed\n");
		return -1;
	}

	vfloat = vterm - info->reduce_cp_vol;
	if (cycle >= info->drop_fv_cycle)
		vfloat += info->drop_fv_value;
	mca_log_info("ovp_check:vfloat = %d, vbat = %d, cycle_count = %d, pre_enable_pmic = %d\n",
		     vfloat, vbat, cycle, info->pre_enable_pmic);

	if (!info->support_pdc) {
		cnt = min(info->enable_cp_cnt, 4);
		for (i = 0; i < cnt; i++) {
			row = &info->enable_cp[i];
			if (cycle < row->para[0])
				return (vfloat - vbat <= row->para[1] || soc >= row->para[2]) ?
					-1 : 0;
		}
		return 0;
	}

	cnt = min(info->enable_cp_pdc_cnt, 4);
	for (i = 0; i < cnt; i++) {
		pdc = &info->enable_cp_pdc[i];
		if (cycle >= pdc->para[0])
			continue;
		if (soc >= pdc->para[2]) {
			if (soc >= pdc->para[3])
				return -1;
			mca_log_info("need to pre enable pmic\n");
			info->pre_enable_pmic = 1;
			return 0;
		}
		return vfloat - vbat <= pdc->para[1] ? -1 : 0;
	}

	return 0;
}

static int quick_charge_can_tbat_do_charge(struct quick_charge_info *info, int start);
static int mca_quick_get_parallel_volt_para(struct quick_charge_info *info, int cell);
static void quick_charge_select_stage(struct quick_charge_info *info);

static int quick_charge_vterm(struct quick_charge_info *info)
{
	struct qc_volt_para *vp = info->volt_para[0];

	return vp->ent[vp->cnt - 1].volt;
}

static void quick_charge_start_charging(struct quick_charge_info *info)
{
	int curr_max = info->curr_max, vterm, ovp_th, ret, rsoc = 0, soc, role;
	bool fast_mode = false;

	mca_get_client_vote(info->vterm_votable, "jeita");
	if (quick_charge_can_tbat_do_charge(info, 1)) {
		mca_log_info("temp range invalid\n");
		return;
	}

	if (quick_charge_judge_vbat(info, quick_charge_vterm(info))) {
		mca_log_info("vbatt range invalid\n");
		return;
	}

	soc = strategy_class_fg_ops_get_soc();
	if (quick_charge_judge_enable_cp(info, quick_charge_vterm(info), soc)) {
		mca_log_info("exist over voltage risk, exit quick charging\n");
		return;
	}

	strategy_class_fg_ops_get_rsoc(&rsoc);
	if (info->curr_max < info->curr_max_limit_th) {
		info->curr_max_low = true;
		mca_log_info("curr_max too low: %d < %d, stop charging\n", info->curr_max,
			     info->curr_max_limit_th);
		mca_log_info("curr_max too low\n");
		return;
	}
	info->curr_max_low = false;

	/* a charge pump that failed to open five times is skipped */
	role = CP_MASTER;
	if (info->cp_type) {
		if (info->ibus_err[CP_MASTER] >= 5) {
			if (info->ibus_err[CP_SLAVE] >= 5) {
				mca_log_err("select cp mode fail\n");
				return;
			}
			role = CP_SLAVE;
		}
	}
	info->cp_role = role;

	if (info->support_base_flip &&
	    (mca_quick_get_parallel_volt_para(info, 0) | mca_quick_get_parallel_volt_para(info,
											  1))) {
		mca_log_err("get_parallel_volt_para fail\n");
		return;
	}

	quick_charge_select_stage(info);
	if (info->support_cp_vfc) {
		platform_class_cp_set_fsw(CP_MASTER, 480);
		if (info->cp_type == 1)
			platform_class_cp_set_fsw(CP_SLAVE, 480);
	}

	vterm = quick_charge_vterm(info);
	if (info->support_pdc) {
		platform_class_cp_set_adjustadble_timeout(CP_MASTER, 44);
		platform_class_cp_set_adjustadble_timeout(CP_SLAVE, 44);
		if (info->pre_enable_pmic) {
			info->delta_volt = info->cp_mode ? 100 : 200;
			mca_log_info("delta_volt: %d, vbat_th: %d\n", info->delta_volt, vterm);
			platform_class_buckchg_ops_set_usb_aicl_start_at_max(BUCK_MAIN, true);
			mca_vote_override(info->vterm_votable, "pmic_dynamic", true, vterm + 10);
			mca_vote_override(info->iterm_votable, "pmic_dynamic", true, 200);
			mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", true,
					  curr_max >= 3500 ? info->pdc_fcc_h_hys :
						  info->pdc_fcc_l_hys);
			mca_vote_override(info->input_suspend_votable, "pmic_dynamic", true, 0);
			mca_vote_override(info->buck_input_votable, "pmic_dynamic", true,
					  info->pdc_entry_icl);
			platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
			info->pdc_active = curr_max >= 3500 ? 3 : 4;
			msleep(500);
		}
	}

	platform_class_cp_enable_busucp(info->cp_role, false);
	if (info->is_qc)
		ret = quick_charge_qc_open_path(info);
	else
		ret = quick_charge_open_path(info);

	if (info->support_pdc) {
		/* round up to the 25 mV step of the charge pump battery OVP */
		ovp_th = vterm + 20;
		if (ovp_th % 25)
			ovp_th = vterm - ovp_th % 25 + 45;
		mca_log_info("vbat_ovp_th: %d\n", ovp_th);
		ret = platform_class_cp_set_batovp_th(CP_MASTER, ovp_th);
		if (info->cp_role == CP_BOTH)
			ret |= platform_class_cp_set_batovp_th(CP_SLAVE, ovp_th);
	}
	platform_class_cp_enable_busucp(info->cp_role, true);

	if (ret) {
		info->total_err++;
		if (info->support_pdc) {
			strategy_quickchg_disable_pmic_dynamic_charging(info);
			mca_vote(info->buck_input_votable, "wire_qc", false, 0);
			mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
			platform_class_cp_set_adjustadble_timeout(CP_MASTER, 40);
			platform_class_cp_set_adjustadble_timeout(CP_SLAVE, 40);
			platform_class_cp_set_charging_enable(info->cp_role, false);
			platform_class_cp_set_batovp_th(info->cp_role, 0);
		} else {
			mca_vote(info->buck_input_votable, "wire_qc", false, 0);
			mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
			platform_class_cp_set_charging_enable(info->cp_role, false);
		}
		info->switch_to_pmic = true;
		quick_charge_req_adp_volt_and_cur(info);
		info->switch_to_pmic = false;
		mca_log_err("open path fail\n");
		return;
	}

	strategy_class_fg_get_is_support_fast_mode(&fast_mode);
	info->charge_flag = QC_FLAG_RUNNING;
	info->had_buck = false;
	info->cv_hold = false;
	info->monitor_interval = fast_mode ? 700 : 1000;
	info->stop_flag = false;
	info->max_cur_start = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
	if (info->ffc_flag)
		strategy_class_fg_set_fastcharge(1);
	mca_log_info("start charging, real_curr_max: %d, interval: %d\n", info->real_curr_max,
		     info->monitor_interval);
	queue_delayed_work(system_wq, &info->monitor_work, 0);
	queue_delayed_work(system_wq, &info->ovp_monitor_work, 0);
	if (info->support_cp_vfc)
		queue_delayed_work(system_wq, &info->vfc_work, 1250);
}

static void quick_charge_select_parall_stage(struct quick_charge_info *info, int cell,
					     int prev_stage, int *out)
{
	struct qc_volt_para *vp = info->parall_volt_para[cell];
	int max_volt, min_curr = 0, stage = 0, k, s, fc;

	k = vp->cnt;
	s = 2 * vp->cnt;
	while (k >= 1) {
		max_volt = vp->ent[k - 1].volt;
		if (k == vp->cnt)
			max_volt -= info->smartchg_delta_fv;
		min_curr = vp->ent[k - 1].cur_min;
		if (info->vcell[cell] >= max_volt) {
			stage = info->cell_ibat[cell] <= min_curr ? s : s - 1;
			break;
		}
		mca_log_info("cc_max_volatge %d cv_min_current %d stage %d", max_volt, min_curr,
			     prev_stage);
		k--;
		s -= 2;
	}

	stage = quick_charge_jump_stage(info, stage, vp);
	fc = strategy_class_fg_get_fastcharge();
	if (stage > info->parall_stage[cell] || fc != info->ffc_flag)
		info->parall_stage[cell] = stage;
	mca_log_info("parall_cur_stage[%d] %d", cell, info->parall_stage[cell]);
	*out = stage;
}

static void quick_charge_select_stage(struct quick_charge_info *info)
{
	int i, n, idx = 0, max_volt = 0, min_curr = 0, stage = 0, old, fc, parall;
	struct qc_volt_para *vp;
	bool cp_en = false;
	s64 now;

	for (i = 0; i < 2; i++) {
		vp = info->volt_para[i];
		if (!vp)
			break;

		n = vp->cnt - 1;
		if (n >= 0) {
			min_curr = vp->ent[n].cur_min;
			max_volt = vp->ent[n].volt -
				(info->smartchg_delta_fv + info->reduce_cp_vol);
			idx = n;
			if (info->vbat_cell[i] < max_volt) {
				/* highest step whose voltage the battery has passed */
				for (idx = n - 1; idx >= 0; idx--) {
					max_volt = vp->ent[idx].volt;
					min_curr = vp->ent[idx].cur_min;
					if (info->vbat_cell[i] >= max_volt)
						break;
				}
			}
			if (idx >= 0)
				stage = info->ibat[i] >= min_curr ? 2 * idx + 1 : 2 * idx + 2;
		}

		now = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
		platform_class_cp_get_charging_enabled(CP_MASTER, &cp_en);
		if (info->in_fast_temp && stage <= 1 && cp_en && info->ffc_flag &&
		    now - info->max_cur_start >= info->curr_monitor_time_s) {
			mca_log_info("max current duration too long, switch next stage\n");
			stage = 2;
		}

		stage = quick_charge_jump_stage(info, stage, vp);
		fc = strategy_class_fg_get_fastcharge();
		old = info->cur_stage[i];
		if (stage > old || fc != info->ffc_flag || info->zone_changed) {
			mca_log_info("volt_para[%d]: max_volt: %d, min_curr: %d, vbat: %d, ibat: %d, stage: %d => %d, ffc_flag: %d => %d, zone_changed: %d\n",
				     idx, max_volt, min_curr, info->vbat_cell[i], info->ibat[i],
					     old,
				     stage, fc, info->ffc_flag, info->zone_changed);
			info->cur_stage[i] = stage;
			info->zone_changed = 0;
		}
	}

	if (!info->support_base_flip)
		return;

	mca_log_info("get base and flip stage for ocp");
	quick_charge_select_parall_stage(info, 0, stage, &parall);
	quick_charge_select_parall_stage(info, 1, parall, &parall);
}

static int quick_charge_can_tbat_do_charge(struct quick_charge_info *info, int start)
{
	struct qc_temp_tbl *tbl = &info->batt_para[0][0];
	int old = info->temp_idx, temp = 0, ret, i;
	struct qc_temp_para *cur, *new;
	struct qc_volt_para *vp;
	int ffc, cnt, vol;

	if (start && info->adp_type == QC_TYPE_PD_PPS_EX) {
		info->is_pps_ex = false;
		mca_log_info("PD VERIFY SUCCESS\n");
	}

	ret = strategy_class_fg_ops_get_temperature(&temp);
	if (ret) {
		mca_log_err("get %d batt temp fail\n", 0);
		return ret;
	}

	temp /= 10;
	for (i = 0; i < tbl->cnt; i++) {
		if (temp >= tbl->para[i].temp_low && temp < tbl->para[i].temp_high)
			break;
	}
	if (i >= tbl->cnt) {
		mca_log_err("%d can not find temp_para\n", 0);
		return -1;
	}

	cur = &tbl->para[old];
	new = &tbl->para[i];
	if (!new->max_cur) {
		mca_log_info("max_current is 0, should set fast charge to false\n");
		info->ffc_flag = 0;
		strategy_class_fg_set_fastcharge(0);
		if (!start) {
			if (old < i)
				info->temp_dir = 1;
			if (old > i)
				info->temp_dir = 2;
			info->temp_idx = i;
		}
		return -1;
	}

	if (start) {
		if (info->temp_dir == 2) {
			if (temp <= cur->hys_high + cur->temp_high) {
				mca_log_info("hys high not satisfied\n");
				return -1;
			}
		} else if (info->temp_dir == 1 && temp >= cur->temp_low - cur->hys_low) {
			mca_log_info("hys high not satisfied\n");
			return -1;
		}
		info->temp_dir = 0;
	} else if (old == i || !info->temp_max_cur ||
		   (old < i && temp < cur->hys_high + cur->temp_high) ||
		   (old > i && temp >= cur->temp_low - cur->hys_low)) {
		return 0;
	}

	info->temp_idx = i;
	info->zone_changed = 1;
	info->temp_max_cur = new->max_cur;
	if (info->adp_type == QC_TYPE_PD_PPS_EX && new->ffc_volt.cnt && !info->force_normal_volt) {
		vp = &new->ffc_volt;
		ffc = 1;
	} else {
		vp = &new->volt;
		if (!vp->cnt) {
			mca_log_err("no volt para\n");
			info->ffc_flag = 0;
			return -1;
		}
		ffc = 0;
	}
	info->ffc_flag = ffc;
	info->volt_para[0] = vp;

	if (info->curr_monitor_time_s && new->max_cur >= info->curr_monitor_current) {
		info->in_fast_temp = true;
		mca_log_info("enter fast charging temp range\n");
	} else {
		info->in_fast_temp = false;
	}

	if (start && info->support_pdc) {
		/* repeated charge pump battery OVP lowers the last step for this session */
		cnt = info->bat_ovp_count;
		if (info->bat_ovp_locked) {
			vol = 10;
			info->reduce_cp_vol = 10;
		} else if (cnt <= 2) {
			vol = info->reduce_cp_vol;
		} else {
			vol = 10;
			info->bat_ovp_locked = true;
			info->reduce_cp_vol = 10;
		}
		mca_log_info("bat_ovp_count = %d, reduce cp last vol: %dmV\n", cnt, vol);
	}

	mca_log_info("temp: %d, temp_para_index: %d => %d, temp_max_cur: %d, ffc_flag: %d\n", temp,
		     old, i, new->max_cur, info->ffc_flag);

	return 0;
}

static int mca_quick_get_parallel_volt_para(struct quick_charge_info *info, int cell)
{
	struct qc_temp_tbl *tbl = &info->batt_para[1][cell];
	struct qc_temp_para *p;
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
	if (i >= tbl->cnt)
		return -1;

	p = &tbl->para[i];
	if (info->adp_type == QC_TYPE_PD_PPS_EX && p->ffc_volt.cnt) {
		mca_log_info("select ffc volt para\n");
		info->parall_volt_para[cell] = &p->ffc_volt;
	} else if (p->volt.cnt) {
		mca_log_info("select normal volt para\n");
		info->parall_volt_para[cell] = &p->volt;
	} else {
		mca_log_err("no volt para\n");
		ret = -1;
	}

	return ret;
}

static void quick_charge_qc_regulation(struct quick_charge_info *info)
{
	static int ibat_before, ibat_count, vbat_before, vbat_count, dec_count;
	int vbat = info->vbat_cell[0], ibat = info->ibat_ma, dfv = info->smartchg_delta_fv;
	int vbus = 0, ibus, fcc_lim, ibus_lim, thermal, cmd;
	bool ibat_stable, vbat_stable, plus = false, minus = false;
	struct qc_volt_para *vp = info->volt_para[0];

	info->qc_vterm = vp->ent[vp->cnt - 1].volt;
	if (quick_charge_update_ibus(info)) {
		mca_log_err("regulation qc get ibus failed\n");
		return;
	}

	ibus = info->total_ibus;
	if (platform_class_cp_get_bus_voltage(CP_MASTER, &vbus)) {
		info->ibus_err[0]++;
		mca_log_err("regulation qc get vbus failed\n");
		return;
	}
	info->vbus = vbus;
	mca_log_info("ibat: %d, ibus: %d, vbus:%d\n", ibat, ibus, vbus);

	if (info->adp_type == QC_TYPE_HVDCP3) {
		fcc_lim = info->qc3_ibat_max;
		ibus_lim = info->qc3_max_ibus;
	} else {
		fcc_lim = info->qc3p5_ibat_max;
		ibus_lim = info->qc3p5_max_ibus;
	}

	thermal = info->div2_single_max;
	if (thermal < 1500) {
		if (thermal)
			return;
	} else {
		fcc_lim = min(fcc_lim, thermal);
		ibus_lim = min(ibus_lim, (int)((unsigned int)thermal >> 1) + 100);
		mca_log_info("target_limit_fcc_ma: %d, target_limit_ibus_ma:%d\n", fcc_lim,
			     ibus_lim);
	}

	/* a reading repeated five times is treated as stale */
	ibat_stable = ibat == ibat_before && ibat_count < 5;
	if (ibat_stable) {
		ibat_count++;
	} else {
		ibat_count = 0;
		ibat_before = ibat;
	}
	vbat_stable = vbat == vbat_before && vbat_count < 5;
	if (vbat_stable) {
		vbat_count++;
	} else {
		vbat_count = 0;
		vbat_before = vbat;
	}

	if (info->adp_type == QC_TYPE_HVDCP3P5) {
		if (!(vbus > info->qc3p5_max_vbus || ibus >= ibus_lim - 100 || vbat_stable) &&
		    !(vbat >= info->qc_vterm - dfv - 20 || ibat_stable || ibat >= fcc_lim - 50)) {
			mca_log_info("QC3P5 D plus pluse sent\n");
			plus = true;
		}
		if ((!vbat_stable && vbat > info->qc_vterm - dfv - 10) ||
		    (ibat > fcc_lim + 50 && !ibat_stable) || ibus > ibus_lim + 50) {
			mca_log_info("QC3P5 D mius pluse sent\n");
			minus = true;
		}
	} else if (info->adp_type == QC_TYPE_HVDCP3) {
		if (!(vbus > info->qc3_max_vbus || ibus >= ibus_lim - 500 || vbat_stable) &&
		    !(vbat >= info->qc_vterm - dfv - 50 || ibat_stable || ibat >= fcc_lim - 700)) {
			mca_log_info("QC3 D plus pluse sent\n");
			plus = true;
		}
		if ((!vbat_stable && vbat > info->qc_vterm - dfv - 15) ||
		    (ibat > fcc_lim && !ibat_stable) || ibus > ibus_lim + 300) {
			/* QC3 steps 200 mV, lower only on every second request */
			if (++dec_count == 2) {
				dec_count = 0;
				mca_log_info("QC3 D mius pluse sent\n");
				minus = true;
			}
		}
	} else {
		return;
	}

	if (minus)
		cmd = QC_CMD_MINUS;
	else if (plus)
		cmd = QC_CMD_PLUS;
	else
		return;

	mca_log_info("QC3/3+ set hvdcp cmd %d\n", cmd);
	if (protocol_class_qc_set_volt_cmd(0, cmd))
		mca_log_err("QC3/3+ set pluse hvdcp cmd failed\n");
}

static void mca_eu_pps_anti_disconnection_strategy(struct quick_charge_info *info, int ibus)
{
	s64 now;

	if (info->adp_type != QC_TYPE_PD_PPS || !mca_strategy_is_support_pps_100w() ||
	    info->eu_limited)
		return;

	if (ibus >= info->max_adp_curr - 200) {
		info->eu_cnt = 0;
		now = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
		if (!info->eu_timer_on) {
			info->eu_timer_on = true;
			info->eu_timer_start = now;
			mca_log_info("timer_start: %lld\n", (long long)info->eu_timer_start);
		} else if (now - info->eu_timer_start >= 120) {
			info->eu_limited = true;
			mca_vote(info->curr_max_votable, "anti_disconn", true,
				 2 * info->max_ibat / 3);
		}
	} else if (info->eu_timer_on) {
		if (info->eu_cnt++ >= 3) {
			info->eu_timer_on = false;
			info->eu_cnt = 0;
			mca_log_info("count reset timer for eu_pps max ibus\n");
		}
	}
}

static int mca_quick_charge_update_jeita_fcc(struct quick_charge_info *info, int jeita)
{
	struct qc_volt_para *vp = info->volt_para[0];
	int cycle = info->cyclecount, drop = 0, sum, floor, d, i;

	if (vp && info->vbat_cell[0] >= vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol) {
		for (i = 0; i < info->drop_fcc_cnt && i < 2; i++) {
			if (cycle < info->drop_fcc[i].first) {
				drop = info->drop_fcc[i].second;
				mca_log_info("cur_cycle: %d, drop_fcc_step: %d\n", cycle, drop);
				break;
			}
		}
	}

	mca_log_info("drop_curr %d old_jeita_fcc %d\n", drop, jeita);
	sum = info->drop_dec_sum;
	floor = info->taper_ibat_th;
	d = jeita - sum;
	if (d > floor)
		jeita -= sum;
	else
		jeita = floor + 100;
	if (d > floor && info->ibat_ma <= jeita)
		info->drop_dec_sum = sum + drop;
	mca_log_info("new_jeita_fcc %d decrease_sum %d update_buff %d\n", jeita, info->drop_dec_sum,
		     drop);

	return jeita;
}

static int mca_quick_charge_select_max_ibat(struct quick_charge_info *info)
{
	static bool read_batt_safe_ilim_ok;
	struct qc_volt_para *vp = info->volt_para[0];
	int stage = info->cur_stage[0], delta = info->smartchg_delta_ichg;
	int jeita = vp->ent[stage / 2].cur_max, cur_max, lim, tdie = 0;

	if (!info->pdc_enabled && info->cyclecount >= info->drop_fv_cycle)
		jeita = mca_quick_charge_update_jeita_fcc(info, jeita);

	if (info->support_batt_safe_lvl && info->batt_safe_lvl_active) {
		if (!read_batt_safe_ilim_ok && !info->cur_ratio &&
		    !charger_partition_read_batt_safe_ilim(&info->cur_ratio)) {
			read_batt_safe_ilim_ok = true;
			mca_log_info("batt_safe: read ilim=%d from partition\n", info->cur_ratio);
		}
		if (info->cur_ratio >= 1 && !stage && info->cur_ratio <= 99)
			mca_vote(info->curr_max_votable, "batt_safe", true,
				 info->cur_ratio * jeita / 100);
	}

	if (info->ev55)
		cur_max = 8 * jeita / 10;
	else
		cur_max = jeita - delta;
	cur_max = min(cur_max, info->temp_max_cur);
	mca_vote(info->curr_max_votable, "jeita", true, cur_max);

	platform_class_cp_get_tdie(CP_MASTER, &tdie);
	mca_log_info("support_base_flip: %d, cur_stage: %d, cur_max: %d, delta_cur: %d, cur_work_cp: %d, tdie: %d\n",
		     info->support_base_flip, stage, cur_max, delta, info->cp_role, tdie);

	if (info->adp_type == QC_TYPE_PD_PPS && !mca_strategy_is_support_pps_100w()) {
		mca_vote(info->curr_max_votable, "third-party", false, 0);
		lim = info->pwr_boost_sts ? 11000 : 6000;
		cur_max = min(lim, info->curr_max - 200);
		mca_vote(info->curr_max_votable, "third-party", true, cur_max);
	}

	return cur_max;
}

static int quick_charge_volt_section(struct qc_volt_para *vp, int stage)
{
	int sec = vp->cnt - 1;

	if (stage <= 2 * sec)
		sec = (stage + 1) / 2;

	return sec;
}

static void mca_quick_charger_get_base_limit_cur(struct quick_charge_info *info, int cur_max)
{
	static int over_curr_count;
	static bool run_sw_ocp;
	struct qc_volt_para *vp = info->parall_volt_para[0];
	int stage, sec, ibat, base_max, final, cnt;
	bool trigger, run;

	if (!vp->ent) {
		mca_vote(info->curr_max_votable, "base-flip", false, 0);
		return;
	}

	stage = info->parall_stage[0];
	ibat = info->cell_ibat[0];
	sec = quick_charge_volt_section(vp, stage);
	base_max = vp->ent[sec].cur_max;
	cnt = ibat >= base_max ? over_curr_count + 1 : 0;
	trigger = cur_max && cnt > 3;
	over_curr_count = cnt;
	if (trigger) {
		cnt = 0;
		over_curr_count = 0;
		final = cur_max - 100;
		run = true;
		run_sw_ocp = true;
	} else if (ibat >= base_max - 500 || !run_sw_ocp) {
		run = ibat >= base_max - 500 ? run_sw_ocp : false;
		final = cur_max;
	} else {
		final = 0;
		run = false;
		run_sw_ocp = false;
	}

	mca_log_err("runSwOcp:%d cur_base_stage:%d cur_volt_section:%d base_ibat:%d base_vbat:%d base_cur_max:%d over_curr_count:%d cur_max:%d final_cur:%d\n",
		    run, stage, sec, ibat, info->vcell[0], base_max, cnt, cur_max, final);
	mca_vote(info->curr_max_votable, "base-flip", final != 0, final);
}

static void mca_quick_charger_set_flip_cur(struct quick_charge_info *info)
{
	struct qc_volt_para *vp = info->parall_volt_para[1];
	int stage, sec, last_volt, vcell, fmax, fc;

	if (!vp->ent)
		return;

	stage = info->parall_stage[1];
	last_volt = vp->ent[vp->cnt - 1].volt;
	sec = quick_charge_volt_section(vp, stage);
	vcell = info->vcell[1];
	fmax = vp->ent[sec].cur_max;
	if (last_flip_curr_max < fmax && last_flip_curr_max != -1 && vcell > last_volt - 30)
		fmax = last_flip_curr_max;
	last_flip_curr_max = fmax;

	fc = info->flip_cur;
	if (vcell > last_volt - 18) {
		fc = fc ? fc - 50 : fmax;
		info->flip_cur = fc;
	}
	platform_class_loadsw_set_ibat_limit(0, fc ? fc : fmax);
	mca_log_err("last_flip_curr_max %d, flip_cur %d, flip_curr_max %d, cur_stage %d, cur_volt_section:%d, ibat_slave %d, vbat_slave %d\n",
		    last_flip_curr_max, info->flip_cur, fmax, stage, sec, info->cell_ibat[1],
			    vcell);
}

static int mca_quick_charge_get_vstep(struct quick_charge_info *info, int curr_max, int ibat,
				      int vgap)
{
	struct qc_volt_para *vp = info->volt_para[0];
	int stage = info->cur_stage[0], cap = curr_max - ibat, acap = abs(cap);
	int cyc, vfloat, step, s, i;
	struct qc_vstep *row;

	if (cap <= 0) {
		for (i = 0; i < info->vstep_dec_cnt && i < QC_PARA_MAX; i++) {
			row = &info->vstep_dec[i];
			if (!row->ratio)
				break;
			if (row->ratio == info->div_ratio && acap >= row->cap_min) {
				step = 20 * row->step;
				mca_log_info("cur_cap: %d, vstep_ratio: %d, vstep: %d\n", acap,
					     row->step,
					     step);
				return step ? step : 20;
			}
		}
		return 20;
	}

	cyc = info->cyclecount;
	vfloat = vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol;
	if (cyc >= info->drop_fv_cycle)
		vfloat += info->drop_fv_value;
	if (stage == 2 * vp->cnt - 1)
		return 20;
	if (info->support_pdc) {
		if (cyc > 799)
			return 20;
	} else if (cyc > 799 || info->vbat_cell[0] >= vfloat - 100) {
		return 20;
	}

	for (i = 0; i < info->vstep_cnt && i < QC_PARA_MAX; i++) {
		row = &info->vstep[i];
		if (!row->ratio)
			break;
		if (row->ratio == info->div_ratio && cyc <= row->cycle_max &&
		    acap >= row->cap_min && row->vgap_min <= vgap) {
			s = row->step;
			step = 20 * ((stage & 1) ? s / 2 : s);
			mca_log_info("cur_cap: %d, vbat_gap: %d, is_cv_stage: %d, vstep_ratio: %d, vstep: %d\n",
				     acap, vgap, stage & 1, s, step);
			return step ? step : 20;
		}
	}

	return 20;
}

static int quick_charge_batovp_th(int vterm)
{
	int th = vterm + 20;

	/* round up to the 25 mV step of the charge pump battery OVP */
	if (th % 25)
		th = vterm - th % 25 + 45;

	return th;
}

static int strategy_quickchg_pmic_dynamic_check_reduce_fcc(struct quick_charge_info *info, int eff)
{
	int cur, ibat, reduce;

	cur = mca_get_effective_result(info->curr_max_votable);
	ibat = info->ibat_ma;
	mca_log_info("curr_max: %d, ibat: %d\n", cur, ibat);
	reduce = cur - ibat <= 499 ? 200 : cur - ibat;
	mca_log_info("pmic_dynamic_check_reduce_fcc: %d\n", reduce);
	mca_vote(info->curr_max_votable, "pmic_dynamic", true, eff - reduce);

	return reduce;
}

static void strategy_quickchg_check_pmic_status(struct quick_charge_info *info, int vbat, int vth,
						int eff)
{
	int icl[4] = { 0 }, chg_sts = 0, reduce;

	platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &chg_sts);
	platform_class_buckchg_ops_get_icl_status(BUCK_MAIN, icl);
	mca_log_info("pmic_sts: %d, max_icl: %d, aicl_icl: %d, thm_icl: %d, icl_status: %d\n",
		     chg_sts, icl[0], icl[1], icl[2], icl[3]);
	if (!info->ucp_enabled && info->cp_total_ibus >= 301) {
		mca_log_info("enable ucp\n");
		platform_class_cp_enable_busucp(info->cp_role, true);
		info->ucp_enabled = 1;
	}
	if (chg_sts == PMIC_STS_TERMINATION) {
		mca_log_err("pmic termination, total_err++, exit cp\n");
		info->pmic_taper = 0;
		info->pdc_active = PDC_ABNORMAL;
		info->total_err++;
	}

	if (chg_sts != PMIC_STS_TAPER) {
		if (info->pdc_reducing) {
			info->pdc_reducing = false;
			info->pmic_cv_to_cc_time = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
			mca_log_info("pmic not taper, vbat_now_mv <= vbat_th: cnt:%d, vbat_now_mv > vbat_th flag:%d. pmic_cv_to_cc_time:%d\n",
				     info->pdc_vbat_cnt, info->pdc_vbat_over,
				     (int)info->pmic_cv_to_cc_time);
			mca_vote(info->curr_max_votable, "pmic_dynamic", false, 0);
		}
		if (info->pdc_vbat_over) {
			info->reduce_cp_vol += 5;
			info->pdc_vbat_over = false;
		}
		info->pmic_taper = 0;
		info->pdc_vbat_cnt = 0;
		mca_log_info("pmic not taper, pdc_reduced_cp_last_vol: %d\n", info->reduce_cp_vol);
		return;
	}

	info->pmic_taper = 1;
	if (!strategy_class_fg_ops_is_vacc2_ok()) {
		mca_log_info("vacc2 is calculating, return\n");
		return;
	}

	/* the PMIC tapers: wait for three readings under the threshold before backing off */
	if (!info->pdc_reducing) {
		if (vbat <= vth) {
			if (info->pdc_vbat_cnt++ < 3) {
				mca_log_info("pmic taper, reduce cur_max: %d, vbat over th cnt: %d, start_reduce_cur_max: %d\n",
					     0, info->pdc_vbat_cnt, info->pdc_reducing);
				return;
			}
			info->pdc_reducing = true;
			info->pdc_vbat_over = true;
		} else {
			info->pdc_vbat_cnt = 0;
			info->pdc_reducing = true;
		}
	}

	reduce = strategy_quickchg_pmic_dynamic_check_reduce_fcc(info, eff);
	mca_log_info("pmic taper, reduce cur_max: %d, vbat over th cnt: %d, start_reduce_cur_max: %d\n",
		     reduce, info->pdc_vbat_cnt, info->pdc_reducing);
}

static void strategy_quickchg_check_pmic_dynamic_chg(struct quick_charge_info *info)
{
	int vbat = info->vbat_cell[0], ibat = info->ibat_ma, jv, min_c, vth, eff, pv;
	struct qc_volt_para *vp = info->volt_para[0];
	struct qc_volt_ent *last = &vp->ent[vp->cnt - 1];

	jv = mca_get_client_vote(info->vterm_votable, "jeita");
	min_c = last->cur_min;
	vth = last->volt - info->reduce_cp_vol;
	eff = mca_get_effective_result(info->curr_max_votable);
	pv = mca_get_client_vote(info->curr_max_votable, "pmic_dynamic");
	mca_log_info("check pmic dynamic charging, curr_state:%d!\n", info->pdc_active);

	switch (info->pdc_active) {
	case PDC_NONE:
		if (vbat <= jv - info->pdc_enter_vdelta)
			break;
		if (ibat <= info->pdc_fcc_h_hys) {
			mca_log_info("CP enter CV_mode, quit quickchg\n");
			info->pdc_active = PDC_SWITCH_TO_PMIC;
			mca_log_info("pmic dynamic charging normal exit!\n");
			break;
		}
		if (info->need_trans_div2 && info->div_ratio == QC_MODE_DIV4) {
			mca_log_info("CP need trans to 2:1 mode, quit quickchg\n");
			info->need_div2 = 1;
			info->pdc_active = PDC_ABNORMAL;
			return;
		}
		if (ibat <= 4600) {
			mca_log_info("ibat low, disable IBUS_UCP first\n");
			platform_class_cp_enable_busucp(info->cp_role, false);
		}
		mca_log_info("pmic dynamic charging NONE -> ENTRY!\n");
		platform_class_buckchg_ops_set_usb_aicl_start_at_max(BUCK_MAIN, true);
		mca_vote_override(info->vterm_votable, "pmic_dynamic", true, jv);
		mca_vote_override(info->iterm_votable, "pmic_dynamic", true, 200);
		info->pdc_temp_fcc = 500;
		mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", true, 500);
		mca_vote(info->curr_max_votable, "pmic_dynamic", true, ibat - info->pdc_fcc_h_hys);
		info->pdc_active = PDC_ENTRY;
		return;
	case PDC_ENTRY:
		if (ibat > eff)
			return;
		mca_log_info("pmic dynamic charging ENTRY -> STEP_ADJUST_FCC!\n");
		mca_vote_override(info->buck_input_votable, "pmic_dynamic", true,
				  info->pdc_entry_icl);
		mca_vote_override(info->input_suspend_votable, "pmic_dynamic", true, 0);
		platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
		info->pdc_active = PDC_STEP_ADJUST_FCC;
		goto check_pmic;
	case PDC_STEP_ADJUST_FCC:
		if (info->pdc_temp_fcc >= info->pdc_fcc_h_hys) {
			if (info->pdc_temp_cur_max >= info->pdc_fcc_h_hys) {
				mca_log_info("pmic dynamic charging STEP_ADJUST_FCC -> PARALLEL!\n");
				mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", true,
						  info->pdc_fcc_h_hys);
				mca_vote(info->curr_max_votable, "pmic_dynamic", false, 0);
				platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
				info->pdc_active = PDC_PARALLEL;
				goto check_pmic;
			}
		} else {
			info->pdc_temp_fcc += 25;
			mca_log_info("pmic dynamic charging pdc_temp_fcc: %d\n",
				     info->pdc_temp_fcc);
			mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", true,
					  info->pdc_temp_fcc);
			platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
		}
		if (info->pdc_temp_cur_max < info->pdc_fcc_h_hys) {
			info->pdc_temp_cur_max += 200;
			mca_log_info("pmic dynamic charging pdc_temp_cur_max: %d\n",
				     info->pdc_temp_cur_max);
			mca_vote(info->curr_max_votable, "pmic_dynamic", true,
				 info->pdc_temp_cur_max + pv);
		}
		break;
	case PDC_PARALLEL:
		quick_charge_update_ibus(info);
		if (vbat >= vth && ibat <= min_c + 300) {
			mca_log_info("pmic dynamic charging PARALLEL -> CP_CHARGE_DONE!\n");
			info->pdc_active = PDC_CP_CHARGE_DONE;
			goto check_pmic;
		}
		if (ibat <= min_c + 300 || info->cp_total_ibus > info->pdc_cp_ibus_min)
			break;
		mca_log_info("pmic dynamic charging PARALLEL1 -> LOW_FCC!\n");
		mca_vote_override(info->buck_fcc_votable, "pmic_dynamic", true,
				  info->pdc_fcc_l_hys);
		info->pdc_active = PDC_LOW_FCC;
		goto check_pmic;
	case PDC_LOW_FCC:
		quick_charge_update_ibus(info);
		if (vbat >= vth && ibat <= min_c + 300) {
			mca_log_info("pmic dynamic charging LOW_FCC -> CP_CHARGE_DONE!\n");
			info->pdc_active = PDC_CP_CHARGE_DONE;
			goto check_pmic;
		}
		if (vbat < vth - 5 || ibat <= min_c ||
		    info->cp_total_ibus > info->pdc_cp_ibus_min)
			break;
		mca_log_info("pmic dynamic charging LOW_FCC -> SWITCH_TO_PMIC!\n");
		info->pdc_active = PDC_SWITCH_TO_PMIC;
		goto check_pmic;
	case PDC_CP_CHARGE_DONE:
	case PDC_SWITCH_TO_PMIC:
		mca_log_info("pmic dynamic charging normal exit!\n");
		break;
	case PDC_ABNORMAL:
		mca_log_info("pmic dynamic charging abnormal exit!\n");
		return;
	default:
		goto check_pmic;
	}

	if ((unsigned int)info->pdc_active <= PDC_ENTRY)
		return;

check_pmic:
	strategy_quickchg_check_pmic_status(info, vbat, vth, eff);
}

static void strategy_quickchg_open_buck_charging(struct quick_charge_info *info, int curr_max,
						 int ibat)
{
	int ibus_cp[2] = { 0 }, ibus_buck = 0, icl[4] = { 0 }, fcc, icl_limit, ibus;

	platform_class_cp_get_bus_current(CP_MASTER, &ibus_cp[0]);
	platform_class_cp_get_bus_current(CP_SLAVE, &ibus_cp[1]);
	platform_class_buckchg_ops_get_bus_curr(BUCK_MAIN, &ibus_buck);
	platform_class_buckchg_ops_get_icl_status(BUCK_MAIN, icl);
	mca_log_info("ibus_buck: %d, aicl_status: %d, master_ibus: %d, slave_ibus: %d\n", ibus_buck,
		     icl[1], ibus_cp[0], ibus_cp[1]);

	if (info->adp_type == QC_TYPE_PD_PPS_EX && info->cp_role == CP_MASTER) {
		fcc = 20 * (ibat / 50);
		if (fcc != info->buck_parallel_fcc && info->buck_parallel_fcc) {
			icl_limit = 10 * (ibat / 50) + 300;
			info->buck_parallel_fcc = fcc;
			mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
			mca_vote_override(info->buck_input_votable, "icl_limit", true, icl_limit);
			mca_vote_override(info->buck_fcc_votable, "fcc_limit", true,
					  info->buck_parallel_fcc);
			platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
			mca_log_err("single cp, enable buck parallel charging, pmih_fcc :%d, pmih_icl :%d\n",
				    info->buck_parallel_fcc, icl_limit);
		}
		return;
	}

	if (info->adp_type == QC_TYPE_PD_PPS_EX && info->cp_role == CP_BOTH) {
		ibus = info->total_ibus;
		if (curr_max > 11000 && ibus > 5200)
			fcc = 3000;
		else if (curr_max > 8000 && ibus > 4200)
			fcc = 2000;
		else if (curr_max > 5000 && ibus > 2700)
			fcc = 1000;
		else
			fcc = 400;

		if (curr_max > ibat && fcc != info->buck_parallel_fcc) {
			info->buck_parallel_fcc = fcc;
			mca_vote(info->input_suspend_votable, "wire_qc", false, 0);
			mca_vote_override(info->buck_input_votable, "parallel", true,
					  (fcc >> 1) + 300);
			mca_vote_override(info->buck_fcc_votable, "parallel", true, fcc);
			platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
			mca_log_err("enable buck parallel charging, pmih_fcc: %d, pmih_icl: %d\n",
				    fcc,
				    (fcc >> 1) + 300);
		}
		return;
	}

	info->buck_parallel_fcc = 0;
	mca_vote(info->input_suspend_votable, "wire_qc", true, 1);
	mca_vote_override(info->buck_input_votable, "parallel", false, 0);
	mca_vote_override(info->buck_fcc_votable, "parallel", false, 0);
}

static int mca_quick_charge_is_rbus_delta_overrun(struct quick_charge_info *info, bool inc,
						  int limit)
{
	struct qc_queue *q = &info->rbus_queue;

	if (!q->buf || q->count < q->size)
		return false;

	if (!info->rbus_first_set) {
		info->rbus_first_set = true;
		info->rbus_first_avg = q->avg;
		mca_log_info("first_rbus_avg: %d\n", q->avg);
	}
	if (q->avg - info->rbus_first_avg < 15)
		return false;

	mca_log_info("rbus_delta_overrun, current rbus_avg: %d\n", q->avg);
	if (!inc)
		return false;

	info->adp_curr_limited = true;
	mca_vote(info->curr_max_votable, "adapter", true, limit);

	return true;
}

static int mca_quick_charge_set_curr_max_limit(struct quick_charge_info *info, int step, int rbus)
{
	int ibus = info->total_ibus, mac = info->max_adp_curr, limit;
	bool inc;

	if (mac >= 3000) {
		if (ibus < 90 * mac / 100) {
			info->adp_curr_limited = false;
			goto out;
		}
		limit = mac * info->div_ratio * 90 / 100;
	} else {
		if (mac < 1000 || ibus < (int)(95 * mac / 100u - 150)) {
			info->adp_curr_limited = false;
			goto out;
		}
		limit = 95 * mac * info->div_ratio / 100 - 150;
	}

	/* the adapter is close to its limit: rising cable resistance caps the current */
	if (step >= 1) {
		quick_charge_data_queue_push(&info->rbus_queue, rbus);
		inc = quick_charge_is_second_consecutive_increase(info);
		mca_quick_charge_is_rbus_delta_overrun(info, inc, limit);
		step = 20;
	} else if (step < 0) {
		if (info->adp_curr_limited)
			step = min(step, -200);
	} else {
		step = 0;
	}

out:
	mca_log_info("rbus: %d, ibus: %d, max_adp_curr: %d, adp_max_curr_voter: %d, adp_cc_max: %d, pre_vstep: %d\n",
		     rbus, ibus, mac, mca_get_client_vote(info->curr_max_votable, "adapter"),
		     info->adp_curr_limited, step);

	return step;
}

static const int quick_charge_mode_max_volt[] = { 5500, 11000, 0, 21000 };

static void mca_quick_charge_select_pdo(struct quick_charge_info *info, int volt)
{
	int mode = info->work_mode, lim = 0, i;
	struct qc_src_cap *cap;

	if ((unsigned int)(mode - 1) <= 3)
		lim = quick_charge_mode_max_volt[mode - 1];

	for (i = 0; i < PDO_MAX; i++) {
		cap = &info->src_cap[i];
		if (!cap->max_volt)
			return;
		if ((cap->mode_mask & mode) && cap->max_volt <= lim && cap->max_volt >= volt &&
		    cap->min_volt != cap->max_volt && cap->min_volt <= volt)
			break;
	}
	if (i == PDO_MAX || info->max_adp_volt == cap->max_volt)
		return;

	mca_log_info("change to new pdo[%d]: min_volt=%d, max_volt=%d, max_curr=%d\n", i,
		     cap->min_volt, cap->max_volt, cap->max_curr);
	info->min_adp_volt = cap->min_volt;
	info->max_adp_volt = cap->max_volt;
	info->max_adp_curr = cap->max_curr;
	if (info->is_third_pps && info->third_enable_cp) {
		info->max_adp_volt = min(info->max_adp_volt, info->third_max_volt);
		info->max_adp_curr = min(info->max_adp_curr, info->third_max_curr);
	}
	mca_vote(info->curr_max_votable, "adapter", true, info->div_ratio * info->max_adp_curr);
}

static void quick_charge_regulation(struct quick_charge_info *info)
{
	static u64 last_buck_time_ms, last_boost_time_ms;
	struct qc_volt_para *vp = info->volt_para[0];
	int stage0 = info->cur_stage[0], vbat = info->vbat_cell[0], ibat = info->ibat_ma;
	int cnt0 = vp->cnt, vterm = vp->ent[vp->cnt - 1].volt,
		cur_min = vp->ent[stage0 / 2].cur_min;
	int ibus, cur_max, stage, curr_max, sidx, last, target, gap, cap, step, th, ret, rbus;
	int cp_vbus = 0, final, volt, dib, lim;
	u64 now_ms, d_boost, d_buck;
	bool pdc_busy;

	now_ms = ktime_get_boottime_ns() / NSEC_PER_MSEC;
	if (quick_charge_update_ibus(info)) {
		mca_log_err("regulation get ibus failed\n");
		return;
	}
	ibus = info->total_ibus;

	mca_eu_pps_anti_disconnection_strategy(info, ibus);
	cur_max = mca_quick_charge_select_max_ibat(info);

	if (info->support_base_flip) {
		mca_quick_get_parallel_volt_para(info, 0);
		mca_quick_get_parallel_volt_para(info, 1);
		mca_quick_charger_get_base_limit_cur(info, cur_max);
		mca_quick_charger_set_flip_cur(info);
	}

	if (info->curr_max_low)
		return;

	stage = info->cur_stage[0];
	curr_max = info->curr_max;
	sidx = stage / 2;
	last = vp->cnt - 1;
	if (sidx == last)
		target = vp->ent[last].volt - (info->smartchg_delta_fv + info->reduce_cp_vol);
	else
		target = vp->ent[sidx].volt;
	gap = target - vbat;
	cap = curr_max - ibat;
	step = mca_quick_charge_get_vstep(info, curr_max, ibat, gap);

	pdc_busy = false;
	if (info->support_pdc) {
		if (info->force_normal_volt && vbat >= vterm) {
			mca_log_info("skip set vbat_ovp_th: switch_normal=%d, vbat=%d, th=%d\n", 1,
				     vbat,
				     vterm);
		} else {
			th = quick_charge_batovp_th(vterm);
			mca_log_info("vbat_ovp_th: %d\n", th);
			ret = platform_class_cp_set_batovp_th(CP_MASTER, th);
			if (info->cp_role == CP_BOTH)
				ret |= platform_class_cp_set_batovp_th(CP_SLAVE, th);
			if (ret) {
				mca_log_err("set batovp_th failed\n");
				return;
			}
		}
		pdc_busy = (unsigned int)info->pdc_active > PDC_ENTRY;
	}

	if (info->adp_type == QC_TYPE_PD_PPS_EX) {
		if (stage0 == 2 * cnt0 - 1) {
			info->ibus_comp = -100;
		} else if (info->support_cancel_compensation && vbat > info->max_vbat_threshold) {
			info->ibus_comp = 0;
			mca_log_info("max_vbat_threshold %d, vbat %d\n", info->max_vbat_threshold,
				     vbat);
		} else if (!info->ibus_comp) {
			if (info->work_mode == QC_MODE_DIV4)
				info->ibus_comp = info->ibus_compensation[2];
			else if (info->work_mode == QC_MODE_DIV2)
				info->ibus_comp = info->ibus_compensation[1];
			else if (info->work_mode == QC_MODE_DIV1)
				info->ibus_comp = info->ibus_compensation[0];
		}
	} else {
		info->ibus_comp = 0;
	}

	d_boost = now_ms - last_boost_time_ms;
	d_buck = now_ms - last_buck_time_ms;
	dib = info->delta_ibat;
	lim = curr_max - dib;
	if (stage0 & 1) {
		if (target <= vbat) {
			/* CV step: back off in proportion to the overshoot */
			step = min3(max(2 * gap * info->div_ratio, -100), -step, -20);
			goto vstep_done;
		}
		if (info->cv_hold) {
			step = 0;
			if (d_boost >= 2000 && d_buck >= 2000) {
				if (curr_max <= ibat)
					step = -20;
				else if (vbat < target - 5)
					step = 20;
			}
			goto vstep_done;
		}
	}

	if ((!pdc_busy && ibus - info->ibus_comp > curr_max / info->div_ratio) ||
	    ibus >= info->max_adp_curr - info->adapter_ibus_compensation || curr_max <= ibat ||
	    ibat >= info->real_curr_max) {
		step = -step;
	} else if (!pdc_busy && ibus - info->ibus_comp >= lim / info->div_ratio) {
		step = 0;
	} else if (ibat >= lim || ibat >= info->real_curr_max - dib || vbat >= target - 5) {
		step = 0;
	}

vstep_done:
	if (info->had_buck) {
		if ((step == 20 && d_boost < 2000) || (step == 20 && d_buck < 1000))
			step = 0;
		else if (d_buck < 1000 && step == -20)
			step = 0;
	}

	if (info->keep_pdo) {
		if (ibus <= info->max_adp_curr - 200) {
			if (ktime_get_coarse_boottime_ns() / NSEC_PER_SEC - info->keep_pdo_time >
				    11)
				info->keep_pdo = false;
			else
				step = min(step, 0);
		} else {
			step = min3(info->max_adp_curr - ibus, step, -60);
		}
	}

	if (info->en_buck_parallel_chg) {
		quick_charge_update_ibus(info);
		if (info->buck_parallel_on) {
			if (info->curr_max < info->buck_dis_th[0] && info->cp_total_ibus >= 1 &&
			    info->cp_total_ibus < info->buck_dis_th[1])
				strategy_quickchg_disable_buck_parallel_charging(info);
		} else if (info->curr_max >= info->buck_en_th[0] &&
			   info->cp_total_ibus > info->buck_en_th[1]) {
			strategy_quickchg_enable_buck_parallel_charging(info);
		}
	}

	if (info->support_pdc) {
		strategy_quickchg_check_pmic_dynamic_chg(info);
		if (step >= 1) {
			if (!strategy_class_fg_ops_is_vacc2_ok()) {
				mca_log_info("vacc2 not ok, final_vstep: %d => 0\n", step);
				step = 0;
			}
			if (info->pmic_taper) {
				mca_log_info("pmic is taper, final_vstep: %d => 0\n", step);
				step = 0;
			}
		}
	}

	if (info->support_base_flip)
		strategy_quickchg_open_buck_charging(info, curr_max, ibat);

	if (step > 0) {
		last_boost_time_ms = now_ms;
	} else if (step < 0) {
		info->had_buck = true;
		last_buck_time_ms = now_ms;
	}

	platform_class_cp_get_bus_voltage(CP_MASTER, &cp_vbus);
	rbus = info->total_ibus ? 1000 * (info->req_volt - cp_vbus) / info->total_ibus : 0;
	step = mca_quick_charge_set_curr_max_limit(info, step, rbus);

	final = step;
	if (info->is_cuktech && step < 0)
		final = min(step, -200);

	mca_log_err("cur_stage[%d]: adp_volt: %d/%d, ibat: %d/%d/%d/%d, vbat: %d/%d, ibus: %d/%d, time_diff: %llu/%llu, final_vstep: %d\n",
		    stage0, info->req_volt, cp_vbus, curr_max, cur_min, ibat, cap, target, vbat,
			    ibus,
		    info->ibus_comp, d_boost, d_buck, final);
	if (!final)
		return;

	volt = info->req_volt + final;
	if (info->adp_type == QC_TYPE_PD_PPS_EX)
		mca_quick_charge_select_pdo(info, volt);
	info->req_volt = volt;
	info->req_curr = info->max_adp_curr;
	if (quick_charge_req_adp_volt_and_cur(info))
		mca_log_err("regulation req adp volt failed\n");
}

static void quick_charge_read_battery(struct quick_charge_info *info)
{
	if (!strategy_class_fg_ops_get_voltage(&info->vbat_cell[0]) && info->batt_type >= 1 &&
	    !platform_fg_ops_get_volt(0, &info->vcell[0]))
		platform_fg_ops_get_volt(1, &info->vcell[1]);

	if (strategy_class_fg_ops_get_current(&info->ibat[0]))
		return;
	if (info->batt_type >= 1 && (platform_fg_ops_get_curr(0, &info->cell_ibat[0]) ||
				     platform_fg_ops_get_curr(1, &info->cell_ibat[1])))
		return;

	/* the gauge reports discharge positive in uA */
	info->ibat[0] = -info->ibat[0] / 1000;
	info->cell_ibat[0] = -info->cell_ibat[0] / 1000;
	info->cell_ibat[1] = -info->cell_ibat[1] / 1000;
	info->ibat_ma = info->ibat[0];
}

static void mca_quick_charge_update_vbat_diff(struct quick_charge_info *info)
{
	int i;

	if (!info->support_pdc)
		return;

	for (i = 0; i < info->pdc_enter_cnt && i < 4; i++) {
		if (info->cyclecount <= info->pdc_enter[i].first) {
			info->pdc_enter_vdelta = info->pdc_enter[i].second;
			mca_log_info("pdc_vbat_diff: %d\n", info->pdc_enter_vdelta);
			return;
		}
	}
}

static bool mca_quick_charge_qc_is_charge_abnormal(struct quick_charge_info *info)
{
	bool en = false;

	platform_class_cp_get_charging_enabled(CP_MASTER, &en);
	if (en)
		return false;

	mca_log_err("cp work abnormal, enbale %d\n", 0);
	info->total_err++;
	info->ibus_err[0]++;

	return true;
}

static bool mca_quick_charge_is_charge_abnormal(struct quick_charge_info *info)
{
	bool master = false, slave = false, fg_err = false, fg_err_slave = false;
	bool en = false;

	if (info->cp_role == CP_BOTH) {
		platform_class_cp_get_charging_enabled(CP_MASTER, &master);
		platform_class_cp_get_charging_enabled(CP_SLAVE, &slave);
		if (master && slave)
			return false;

		mca_log_err("cp work abnormal, master %d slave %d\n", master, slave);
		info->total_err++;
		info->ibus_err[master ? CP_SLAVE : CP_MASTER]++;
		platform_class_cp_dump_register(CP_MASTER);
		platform_class_cp_dump_register(CP_SLAVE);
		return true;
	}

	platform_class_cp_get_charging_enabled(info->cp_role, &en);
	if (!en) {
		mca_log_err("cp work abnormal, role %d enbale %d\n", info->cp_role, 0);
		platform_class_cp_dump_register(CP_MASTER);
		info->total_err++;
		if (info->cp_role < ARRAY_SIZE(info->ibus_err))
			info->ibus_err[info->cp_role]++;
		return true;
	}

	platform_fg_ops_get_error_state(0, &fg_err);
	if (info->batt_type < 1) {
		if (fg_err) {
			mca_log_err("fg work abnormal, fg_err %d\n", fg_err);
			return true;
		}
		return false;
	}

	platform_fg_ops_get_error_state(1, &fg_err_slave);
	if (fg_err || fg_err_slave) {
		mca_log_err("fg work abnormal, fg_err %d fg_err_slave %d\n", fg_err, fg_err_slave);
		return true;
	}

	return false;
}

static void mca_quick_charge_qc_check_if_goto_taper(struct quick_charge_info *info, int ibat_th)
{
	struct qc_volt_para *vp = info->volt_para[0];
	int vterm, hys;

	vterm = vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol;
	info->qc_vterm = vterm;
	hys = info->adp_type == QC_TYPE_HVDCP3P5 ? info->qc3p5_taper_vol_hys :
						   info->qc3_taper_vol_hys;
	if (!(info->vbat_cell[0] > vterm - info->smartchg_delta_fv - 1 - hys &&
	      info->ibat_ma < ibat_th) &&
	    strategy_class_fg_ops_get_soc() <= info->qc_taper_soc_thr) {
		info->taper_cnt = 0;
		return;
	}

	if (info->taper_cnt++ < 4)
		return;

	info->taper_done_no_retry = true;
	info->charge_flag = QC_FLAG_DONE;
	mca_log_info("qc taper done\n");
}

static void mca_quick_charge_check_if_goto_taper(struct quick_charge_info *info, int ibat_th,
						 int iterm, bool force)
{
	struct qc_volt_para *vp = info->volt_para[0];
	int n = vp->cnt - 1, vth, th;

	th = max(iterm + 300, info->cp_switch_pmic_th);
	if (info->cyclecount < info->drop_fv_cycle)
		th = ibat_th;
	info->taper_ibat_th = th;
	if (n != info->cur_stage[0] / 2 && !force)
		return;

	vth = vp->ent[n].volt - (info->smartchg_delta_fv + info->reduce_cp_vol +
				 info->pps_taper_vol_hys);
	if (!force && !(info->vbat_cell[0] >= vth && info->ibat_ma < th)) {
		info->taper_cnt = 0;
		return;
	}

	mca_log_info("check if goto hw taper vbat: %d >= %d, ibat: %d < %d, count: %d\n",
		     info->vbat_cell[0], vth, info->ibat_ma, th, info->taper_cnt);
	info->cv_hold = true;
	if (info->taper_cnt++ < 4 && !force)
		return;

	info->taper_done_no_retry = true;
	info->charge_flag = QC_FLAG_DONE;
	mca_log_info("pps taper done\n");
}

static void mca_quick_charge_check_charge_done(struct quick_charge_info *info, int iterm)
{
	static int count;
	struct qc_volt_para *vp = info->volt_para[0];
	int vterm, th, ib;

	vterm = vp->ent[vp->cnt - 1].volt - info->reduce_cp_vol;
	if (info->is_qc) {
		info->qc_vterm = vterm;
		th = vterm - info->smartchg_delta_fv - 1 -
		     (info->adp_type == QC_TYPE_HVDCP3P5 ? info->qc3p5_taper_vol_hys :
							   info->qc3_taper_vol_hys);
	} else {
		th = vterm - (info->smartchg_delta_fv + info->pps_taper_vol_hys);
	}

	if (!info->use_terminate_staged)
		ib = iterm + 300;
	else if (iterm < info->terminate_staged[1])
		ib = iterm + info->curr_terminate_hys;
	else if (iterm > info->terminate_staged[3])
		ib = iterm * info->terminate_staged[2] / 100;
	else
		ib = iterm * info->terminate_staged[0] / 100;

	if (info->vbat_cell[0] < th || info->ibat[0] > ib) {
		count = 0;
		return;
	}

	mca_log_info("vterm: %d, vbat: %d, iterm: %d, ibat: %d, count: %d\n", th,
		     info->vbat_cell[0], iterm, info->ibat[0], count);
	info->cv_hold = true;
	if (++count < 5)
		return;

	info->charge_flag = QC_FLAG_DONE;
	if (info->ffc_flag)
		strategy_class_fg_ops_set_charging_done(1);
	count = 0;
	mca_log_info("quick charge done!\n");
}

static void mca_quick_charge_check_switch_ffc_mode(struct quick_charge_info *info)
{
	struct qc_temp_para *tp;
	int vth, ffc_iterm;
	s64 now, delta;

	if (info->support_pdc) {
		now = ktime_get_coarse_boottime_ns() / NSEC_PER_SEC;
		if (info->pdc_reducing) {
			mca_log_info("pmic is cv ing, NOT switch to normal mode\n");
			return;
		}
		delta = now - info->pmic_cv_to_cc_time;
		if (delta <= 7) {
			mca_log_info("delta time is %ds pmic from cv to cc, NOT switch to normal mode\n",
				     (int)delta);
			return;
		}
		if (info->pdc_active == PDC_ENTRY || info->pdc_active == PDC_STEP_ADJUST_FCC) {
			mca_log_info("dynamic chg curr state: %d, NOT switch to normal mode\n",
				     info->pdc_active);
			return;
		}
	}

	tp = &info->batt_para[0][0].para[info->temp_idx];
	if (!tp->volt.cnt || !tp->ffc_volt.cnt || !tp->volt.ent || !tp->ffc_volt.ent ||
	    !info->ffc_flag)
		return;

	vth = tp->volt.ent[tp->volt.cnt - 1].volt - (info->smartchg_delta_fv + info->reduce_cp_vol);
	if (info->vbat_cell[0] < vth)
		return;

	ffc_iterm = tp->ffc_volt.ent[tp->ffc_volt.cnt - 1].cur_min;
	if (info->curr_max >= ffc_iterm) {
		if (info->q_b.avg >= ffc_iterm)
			return;
		if (ktime_get_coarse_boottime_ns() / NSEC_PER_SEC - info->max_cur_start < 60)
			return;
	}

	mca_log_info("switch to normal mode, vbat: %d >= %d, ffc_iterm: %d, curr_max: %d, ibat_avg: %d\n",
		     info->vbat_cell[0], vth, ffc_iterm, info->curr_max, info->q_b.avg);
	info->volt_para[0] = &tp->volt;
	info->force_normal_volt = true;
	info->ffc_flag = 0;
	info->zone_changed = 1;
}

static int mca_quick_charge_select_volt_para(struct quick_charge_info *info)
{
	if (quick_charge_can_tbat_do_charge(info, info->is_pps_ex))
		return -1;

	if (info->support_base_flip) {
		if (mca_quick_get_parallel_volt_para(info, 0) |
		    mca_quick_get_parallel_volt_para(info, 1)) {
			mca_log_err("get_parallel_volt_para fail\n");
			return -1;
		}
		return 0;
	}

	mca_quick_charge_check_switch_ffc_mode(info);

	return 0;
}

static void mca_quick_charge_try2_single_path(struct quick_charge_info *info)
{
	int ibus, th, dec, keep;
	s64 now, elapsed;

	if (info->support_base_flip) {
		now = ktime_get_boottime_ns() / NSEC_PER_MSEC;
		mca_log_err("first start_time_ms %d\n", (int)info->single_path_start_ms);
		if (!info->single_path_start_ms)
			info->single_path_start_ms = now;
		elapsed = now - info->single_path_start_ms;
		mca_log_err("after start_time_ms %d, time_now_ms %d, elapsed_ms %d\n",
			    (int)info->single_path_start_ms, (int)now, (int)elapsed);
		if ((u64)elapsed < 60000)
			return;
	}

	if (quick_charge_update_ibus(info))
		return;

	ibus = info->total_ibus;
	th = info->multi_ibus_th_cur;
	dec = info->ibus_dec_hys_cur;
	if (info->support_base_flip) {
		mca_log_err("multi_ibus_th %d, ibus_dec:%d\n", th, dec);
		if (ibus > th + dec)
			return;
	}
	if (ibus > th - dec)
		return;

	/* keep the charge pump whose path is enabled, stop the other one */
	keep = info->path_en_cur[0] != 0;
	platform_class_cp_set_charging_enable(keep, false);
	platform_class_cp_enable_adc(keep, false);
	info->cp_role = !keep;
	mca_vote(info->curr_max_votable, "channel", true, info->single_curr);
}

static void mca_quick_charge_try2_multi_path(struct quick_charge_info *info)
{
	int th, ibus, other;

	if (quick_charge_update_ibus(info))
		return;

	th = info->dual_cp_count ? info->again_multi_ibus_th_cur : info->multi_ibus_th_cur;
	ibus = info->total_ibus;
	mca_log_info("multi_ibus_th: %d, dual_cp_count: %d\n", th, info->dual_cp_count);
	if (ibus < th + info->ibus_inc_hys_cur)
		return;

	other = info->cp_role == CP_MASTER;
	if (info->ibus_err[other] > 4)
		return;

	platform_class_cp_enable_adc(other, true);
	if (platform_class_cp_set_mode(other, info->cp_mode)) {
		mca_log_err("open path set cp mode fail\n");
		return;
	}
	platform_class_cp_set_charging_enable(other, true);
	if (quick_charge_msleep(500, info))
		return;

	if (platform_class_cp_get_bus_current(other, &ibus)) {
		info->ibus_err[other]++;
		platform_class_cp_set_charging_enable(other, false);
		return;
	}
	if (ibus < 300)
		return;

	info->cp_role = CP_BOTH;
	info->dual_cp_count++;
	mca_vote(info->curr_max_votable, "channel", true, info->max_curr);
}

static void mca_quick_charge_change_path(struct quick_charge_info *info)
{
	if (info->cp_type != 1 || info->is_qc)
		return;

	mca_log_debug("cur_work_cp: %d\n", info->cp_role);
	if (info->cp_role == CP_BOTH)
		mca_quick_charge_try2_single_path(info);
	else
		mca_quick_charge_try2_multi_path(info);
}

static void quick_charge_monitor_work(struct work_struct *work)
{
	struct quick_charge_info *info = container_of(work, struct quick_charge_info,
						      monitor_work.work);
	struct qc_volt_para *vp;
	int extra, iterm, ibat_th, thermal, *max;
	bool force = false, done_check = false;

	if (!strategy_class_fg_is_chip_ok()) {
		mca_log_info("fg i2c error, exit quick charging\n");
		goto stop;
	}

	quick_charge_read_battery(info);
	quick_charge_update_ibus(info);
	strategy_class_fg_ops_get_cyclecount(&info->cyclecount);
	mca_quick_charge_update_vbat_diff(info);

	max = info->thermal_max;
	if (info->cp_type == 1)
		thermal = max[1];
	else if (info->cp_type == 0)
		thermal = max[0];
	else
		thermal = 0;
	mca_vote(info->curr_max_votable, "thermal", thermal >= 1, thermal >= 1 ? thermal : 0);

	quick_charge_data_queue_push(&info->q_b, info->ibat_ma);
	if (info->support_cp_vfc)
		quick_charge_data_queue_push(&info->ibat_queue, info->cp_total_ibus);

	if (info->is_qc ? mca_quick_charge_qc_is_charge_abnormal(info) :
			  mca_quick_charge_is_charge_abnormal(info)) {
		mca_log_err("monitor charge abnormal\n");
		goto stop;
	}

	/* aged batteries leave the charge pump at a higher current */
	vp = info->volt_para[0];
	if (info->cyclecount > 799)
		extra = 500;
	else if (info->cyclecount > 399)
		extra = 200;
	else
		extra = 0;
	iterm = vp->ent[vp->cnt - 1].cur_min;
	ibat_th = extra + info->cp_switch_pmic_th;

	if (info->support_pdc && info->pdc_active == PDC_CP_CHARGE_DONE)
		done_check = true;
	else if (info->support_pdc && info->pdc_active == PDC_SWITCH_TO_PMIC)
		force = true;
	else if (iterm >= ibat_th && !info->hardware_cv &&
		 (info->pdc_enabled || info->cyclecount < info->drop_fv_cycle))
		done_check = true;

	if (done_check)
		mca_quick_charge_check_charge_done(info, iterm);
	else if (info->is_qc)
		mca_quick_charge_qc_check_if_goto_taper(info, ibat_th);
	else
		mca_quick_charge_check_if_goto_taper(info, ibat_th, iterm, force);

	if (info->charge_flag == QC_FLAG_DONE || info->taper_done_no_retry) {
		mca_log_info("monitor quick charge done\n");
		if (info->pdc_enabled || info->cyclecount < info->drop_fv_cycle)
			goto stop;

		mca_vote(info->buck_chg_en_votable, "cp_chg_done", true, 0);
		mca_vote(info->buck_input_votable, "cp_chg_done", true, 1600);
		strategy_class_fg_set_fastcharge(0);
		mca_log_err("cp quick charge done, disable pmic for %ds\n",
			    info->batt_depolarize_time_s);
		queue_delayed_work(system_wq, &info->delay_enable_pmic_work,
				   msecs_to_jiffies(info->batt_depolarize_time_s * 1000));
		goto stop;
	}

	if (mca_quick_charge_select_volt_para(info)) {
		mca_log_info("monitor temp out of range\n");
		goto stop;
	}

	quick_charge_select_stage(info);
	if (info->ffc_flag != strategy_class_fg_get_fastcharge())
		strategy_class_fg_set_fastcharge(info->ffc_flag != 0);

	mca_quick_charge_change_path(info);
	if (info->is_qc)
		quick_charge_qc_regulation(info);
	else
		quick_charge_regulation(info);

	if (info->support_pdc && info->pdc_active == PDC_ABNORMAL)
		goto stop;

	if (quick_charge_check_curr_max(info)) {
		mca_log_info("curr_max too low, stop charging\n");
		goto stop;
	}

	queue_delayed_work(system_wq, &info->monitor_work,
			   msecs_to_jiffies(info->monitor_interval));
	return;

stop:
	info->stop_flag = true;
	quick_charge_stop_charging(info);
}

static void strategy_quickchg_update_cp_fsw(struct quick_charge_info *info, int target)
{
	int step = 0, cur = 0, diff, n, dir, k, f, role;

	platform_class_cp_get_fsw_step(CP_MASTER, &step);
	role = info->cp_role == CP_BOTH ? CP_MASTER : info->cp_role;
	platform_class_cp_get_fsw(role, &cur);
	mca_log_info("fsw_target: %d, cur_fsw: %d, fsw_step: %d\n", target, cur, step);

	diff = target - cur;
	if (!diff)
		return;

	dir = diff < 0 ? -1 : 1;
	n = step ? abs(diff) / step : 0;
	/* walk the switching frequency one step at a time */
	for (k = dir; n > 0; n--, k += dir) {
		f = k * step + cur;
		if (info->cp_role == CP_BOTH) {
			platform_class_cp_set_fsw(CP_MASTER, f);
			platform_class_cp_set_fsw(CP_SLAVE, f);
		} else {
			platform_class_cp_set_fsw(info->cp_role, f);
		}
	}

	role = info->cp_role == CP_BOTH ? CP_MASTER : info->cp_role;
	platform_class_cp_get_fsw(role, &cur);
	mca_log_info("after: cur_fsw: %d, direction: %d\n", cur, dir);
}

static void quick_charge_vfc_work(struct work_struct *work)
{
	struct quick_charge_info *info = container_of(work, struct quick_charge_info,
						      vfc_work.work);
	int avg, cp_iout, iout, fsw = QC_VFC_FSW_DEFAULT, i;

	if (!info->support_cp_vfc)
		return;

	avg = info->ibat_queue.avg;
	cp_iout = info->cp_role == CP_BOTH ? avg / 2 : avg;
	iout = cp_iout * info->div_ratio;
	for (i = 0; i < info->vfc_map_cnt && i < ARRAY_SIZE(info->vfc_map); i++) {
		if (iout > info->vfc_map[i].first) {
			fsw = info->vfc_map[i].second;
			break;
		}
	}
	info->vfc_iout = iout;
	if (i >= ARRAY_SIZE(info->vfc_map))
		i = ARRAY_SIZE(info->vfc_map) - 1;
	mca_log_info("ibus_avg: %d, ratio: %d, cp_iout: %d, map_iout_fsw: [%d:%d], fsw_target: %d\n",
		     cp_iout, info->div_ratio, iout, info->vfc_map[i].first,
			     info->vfc_map[i].second,
		     fsw);

	strategy_quickchg_update_cp_fsw(info, fsw);
	queue_delayed_work(system_wq, &info->vfc_work, 1250);
}

static int quick_charge_probe(struct platform_device *pdev)
{
	struct quick_charge_info *info;
	int online = 0, ret;

	mca_log_info("probe begin\n");
	if (strategy_class_fg_ops_is_init_ok() <= 0) {
		mca_log_info("fg is not ready, wait for it\n");
		return -EPROBE_DEFER;
	}

	info = devm_kmalloc(&pdev->dev, sizeof(*info), GFP_KERNEL | __GFP_ZERO);
	if (!info)
		return -ENOMEM;

	platform_class_cp_get_chip_vendor(CP_MASTER, &info->cp_vendor);
	if (info->cp_vendor == 1 &&
	    (platform_class_cp_get_probe_ok(CP_MASTER) |
	     platform_class_cp_get_probe_ok(CP_SLAVE))) {
		mca_log_err("cp is not ready, wait for it\n");
		return -EPROBE_DEFER;
	}

	info->input_suspend_votable = mca_find_votable("input_suspend");
	if (!info->input_suspend_votable) {
		mca_log_info("get voter fail, wait for it\n");
		return -EPROBE_DEFER;
	}
	info->buck_input_votable = mca_find_votable("buck_input");
	if (!info->buck_input_votable) {
		mca_log_info("get buck_input voter fail, wait for it\n");
		return -EPROBE_DEFER;
	}
	info->buck_fcc_votable = mca_find_votable("buck_charge_curr");
	if (!info->buck_fcc_votable) {
		mca_log_info("get buck_charge_curr voter fail, wait for it\n");
		return -EPROBE_DEFER;
	}
	info->buck_chg_en_votable = mca_find_votable("chg_enable");
	if (!info->buck_chg_en_votable) {
		mca_log_info("get buck_charge_enable voter fail, wait for it\n");
		return -EPROBE_DEFER;
	}

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	ret = quick_charge_parse_dt(info);
	if (ret)
		return ret == -1 ? -1 : -EPROBE_DEFER;

	if (quick_charge_create_voter(info) || quick_charge_init_data(info))
		return -EPROBE_DEFER;

	mca_sysfs_init_attrs(mca_quick_charge_sysfs_attrs, mca_quick_charge_sysfs_field_tbl,
			     QC_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("charger", "quick_charge", info->dev,
				    &mca_quick_charge_sysfs_attr_group);
	mutex_init(&info->data_lock);
	INIT_DELAYED_WORK(&info->monitor_work, quick_charge_monitor_work);
	INIT_DELAYED_WORK(&info->pps_ptf_work, quick_charge_pps_ptf_work);
	INIT_DELAYED_WORK(&info->vfc_work, quick_charge_vfc_work);
	INIT_DELAYED_WORK(&info->delay_enable_pmic_work, quick_charge_delay_enable_pmic_work);
	INIT_DELAYED_WORK(&info->ovp_monitor_work, quick_charge_ovp_monitor_work);

	mca_strategy_ops_register(STRATEGY_QUICKCHG, quick_charge_process_event,
				  quick_charge_get_status, NULL, info);
	g_strategy_quickchg_if_ops.data = info;
	mca_charge_if_ops_register(&g_strategy_quickchg_if_ops);
	g_quickchg_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&g_quickchg_smartchg_if_ops);

	info->reboot_nb.notifier_call = quick_charge_shutdown;
	info->reboot_nb.priority = 255;
	if (register_reboot_notifier(&info->reboot_nb) < 0)
		mca_log_err("register reboot notify failed\n");

	mca_vote(info->chg_disable_votable, "batt_auth", true, 1);
	if (mca_bmd_is_batt_missing())
		mca_vote(info->chg_disable_votable, "batt_miss", true, 1);
	mca_bmd_force_detection();

	platform_class_buckchg_ops_get_online(BUCK_MAIN, &online);
	if (online) {
		mca_log_err("avoid missing usb_online event in probe\n");
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_ONLINE, NULL);
	}
	platform_class_buckchg_ops_get_otg_wls_mutex(BUCK_MAIN, &info->otg_wls_mutex);
	mca_log_err("probe end\n");

	return 0;
}

static void quick_charge_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group("charger", "quick_charge", &pdev->dev,
				    &mca_quick_charge_sysfs_attr_group);
}

static const struct of_device_id mca_quick_charge_info_of_match[] = {
	{ .compatible = "mca,quick_charger" },
	{},
};
MODULE_DEVICE_TABLE(of, mca_quick_charge_info_of_match);

static struct platform_driver mca_quick_charge_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "strtategy-quick-charge",
		.of_match_table = mca_quick_charge_info_of_match,
	},
	.probe = quick_charge_probe,
	.remove = quick_charge_remove,
};

static int __init mca_quick_charge_init(void)
{
	return platform_driver_register(&mca_quick_charge_driver);
}
module_init(mca_quick_charge_init);

static void __exit mca_quick_charge_exit(void)
{
	platform_driver_unregister(&mca_quick_charge_driver);
}
module_exit(mca_quick_charge_exit);

MODULE_DESCRIPTION("strategy quick charger");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_AUTHOR("lvchen@xiaomi.com");
MODULE_LICENSE("GPL v2");
