// SPDX-License-Identifier: GPL-2.0-only
/*
 * Basic wireless charging strategy. Tracks the wireless receiver power good and interrupt
 * events, identifies the transmitter, sets the receiver output voltage and the buck input and
 * charge current limits, and hands over to the quick wireless strategy when allowed.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_basic_wireless"

#define STRATEGY_WLS_BASIC		2
#define STRATEGY_WLS_QUICK		3
#define STRATEGY_THERMAL		5
#define SMARTCHG_TYPE_WLS_BASIC		1

#define WLS_ADAPTER_PARA_MAX		18
#define WLS_ADAPTER_PARA_NUM		11
#define WLS_CMD_TYPE_MAX		6
#define WLS_CMD_PARA_ROWS		17
#define WLS_CMD_PARA_COLS		4
#define WLS_DEBUG_ARGS_MAX		50
#define WLS_UEVENT_LEN			500
#define WLS_TRANS_DATA_LEN		128
#define WLS_DEBUG_OFF			100000
#define WLS_SW_ICHG_DEFAULT		15600

#define UUID_GL_TX			0x09010a01
#define UUID_CAR_TX1			0x01070e01
#define UUID_CAR_TX2			0x0e0e0205
#define UUID_PHONE_TX			0x09058903
#define UUID_MAGNET_TX			0x09058907

enum wls_event {
	WLS_EV_WLS_ONLINE = 2,
	WLS_EV_WLS_CONNECT = 3,
	WLS_EV_IRQ = 8,
	WLS_EV_THERMAL_PHONE = 17,
	WLS_EV_BATT_HEALTH = 21,
	WLS_EV_BATT_BTB = 38,
	WLS_EV_BATT_AUTH = 39,
	WLS_EV_BATT_EMERG = 40,
	WLS_EV_PMIC_INIT_DONE = 43,
	WLS_EV_VBAT_OVP = 45,
	WLS_EV_ADSP_CRASH = 52,
	WLS_EV_ADSP_RESTORE = 53,
	WLS_EV_MAGNETIC_CASE = 72,
	WLS_EV_REVCHG_CP_CLOSED = 75,
};

enum wls_quick_event {
	WLS_QEV_SW_QC_ICHG = 11,
	WLS_QEV_SW_THERMAL_ICHG = 12,
	WLS_QEV_DEBUG_FCC = 13,
	WLS_QEV_AUDIO_PHONE = 15,
	WLS_QEV_CAMERA = 16,
	WLS_QEV_TRY_QUICK = 69,
	WLS_QEV_DYNAMIC_CP_SWITCH = 73,
};

enum wls_quick_status {
	WLS_QSTS_STATE = 2,
	WLS_QSTS_CURR = 5,
	WLS_QSTS_RUNNING = 6,
};

enum wls_irq {
	RX_INT_LDO_ON = BIT(0),
	RX_INT_FAST_CHARGE = BIT(1),
	RX_INT_AUTHEN_FINISH = BIT(2),
	RX_INT_RENEGO_DONE = BIT(3),
	RX_INT_OOB_GOOD = BIT(6),
	RX_INT_RPP = BIT(7),
	RX_INT_TRANSPARENT_SUCCESS = BIT(8),
	RX_INT_TRANSPARENT_FAIL = BIT(9),
	RX_INT_OCP_OTP_ALARM = BIT(11),
	RX_INT_POWER_OFF = BIT(13),
	RX_INT_POWER_ON = BIT(14),
	RX_INT_RENEGO_FAIL = BIT(15),
	RX_INT_ERR_CODE = BIT(16),
};

enum wls_trans_type {
	WLS_TRANS_SOC = 1,
	WLS_TRANS_Q_VALUE,
	WLS_TRANS_FAN_SPEED,
	WLS_TRANS_VOUT_RANGE,
	WLS_TRANS_MIN_FREQ,
	WLS_TRANS_FIXED_FREQ,
};

enum wls_chgr_stage {
	WLS_STAGE_NORMAL,
	WLS_STAGE_TAPER,
	WLS_STAGE_FULL,
	WLS_STAGE_RECHARGE,
};

enum wls_sysfs_attr {
	WLS_SYSFS_DEBUG,
	WLS_SYSFS_CAR_ADAPTER,
	WLS_SYSFS_FC_FLAG,
	WLS_SYSFS_LOW_INDUCTANCE_OFFSET,
	WLS_SYSFS_RX_SLEEP,
	WLS_SYSFS_AUDIO_PHONE_STS,
	WLS_SYSFS_CAMERA_STS,
	WLS_SYSFS_MAX,
};

enum wls_mievent {
	MIEVENT_WLS_FASTCHG_FAIL = 37,
	MIEVENT_WLS_Q_VALUE = 38,
	MIEVENT_WLS_OTP = 39,
	MIEVENT_WLS_OVP = 40,
	MIEVENT_WLS_OCP = 41,
	MIEVENT_WLS_I2C_ERR = 46,
	MIEVENT_WLS_HALL = 65,
};

#define MIEVENT_STATE_END		1

struct mca_votable;

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
};

struct mca_event_uevent {
	const char *msg;
	int len;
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
	void *rsvd;
	int (*quiet_sts)(void *data, int sts);
	int (*update_baa_para)(void *data, u8 *para, int wired_cnt, int wls_cnt);
	void *rsvd2;
};

extern bool mca_bmd_is_batt_missing(void) __weak;
extern int mca_charge_if_ops_register(struct mca_charge_if_ops *ops) __weak;
extern int mca_charge_mievent_report(unsigned int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int state, int id) __weak;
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
extern void mca_mod_delayed_work(struct delayed_work *dwork, unsigned long delay) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int cols) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **str) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val, u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern int mca_parse_dts_u8_array(struct device_node *np, const char *name, u8 *val,
				  int len) __weak;
extern bool mca_queue_delayed_work(struct delayed_work *dwork, unsigned long delay) __weak;
extern int mca_rerun_election(struct mca_votable *votable) __weak;
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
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
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable, int val) __weak;
extern int mca_vote_override(struct mca_votable *votable, const char *client, bool enable,
			     int val) __weak;
extern int mca_wireless_rev_set_firmware_state(int fw_update_state) __weak;
extern int platform_class_buckchg_ops_get_chg_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_otg_boost_src(int role, int *src) __weak;
extern int platform_class_buckchg_ops_get_term_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_wls_curr(int role, int *curr) __weak;
extern int platform_class_buckchg_ops_get_wls_input_curr_lmt(int role, int *curr) __weak;
extern int platform_class_buckchg_ops_set_aicl_enable(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_boost_enable(int role, int val) __weak;
extern int platform_class_buckchg_ops_set_chg(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_en_batt_diffsense(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_term_volt(int role, int mv) __weak;
extern int platform_class_buckchg_ops_set_wls_hiz(int role, bool en) __weak;
extern int platform_class_buckchg_ops_set_wls_input_curr_lmt(int role, int curr) __weak;
extern int platform_class_buckchg_ops_set_wls_vdd_flag(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate_with_check(int role, bool en, bool check) __weak;
extern int platform_class_cp_get_chip_vendor(int role, int *vendor) __weak;
extern int platform_class_loadsw_set_lowpower_mode(int role, bool en) __weak;
extern int platform_class_update_tx_magnetic_case_status(int role) __weak;
extern int platform_class_wireless_check_fw_update(int role, u8 *need_update) __weak;
extern int platform_class_wireless_check_i2c_is_ok(int role) __weak;
extern int platform_class_wireless_do_renego(int role, int power) __weak;
extern int platform_class_wireless_enable_vsys_ctrl(int role, bool en) __weak;
extern int platform_class_wireless_get_auth_value(int role, int *val) __weak;
extern int platform_class_wireless_get_debug_fod_type(int role, int *type) __weak;
extern int platform_class_wireless_get_detected_freq(int role, int *freq) __weak;
extern int platform_class_wireless_get_iout(int role, int *val) __weak;
extern int platform_class_wireless_get_magnetic_case_flag(int role, bool *flag) __weak;
extern int platform_class_wireless_get_poweroff_err_code(int role, u8 *code) __weak;
extern int platform_class_wireless_get_project_vendor(int role, int *vendor) __weak;
extern int platform_class_wireless_get_rsv_eppmode_fail(int role, int *val) __weak;
extern int platform_class_wireless_get_rx_brg_status(int role, u8 *status) __weak;
extern int platform_class_wireless_get_rx_err_code(int role, u8 *err_code, u8 *dfx_code) __weak;
extern int platform_class_wireless_get_rx_fastcharge_status(int role, u8 *status) __weak;
extern int platform_class_wireless_get_rx_power_mode(int role, u8 *epp) __weak;
extern int platform_class_wireless_get_ss_voltage(int role, int *val) __weak;
extern int platform_class_wireless_get_temp(int role, int *temp) __weak;
extern int platform_class_wireless_get_tx_adapter(int role, int *val) __weak;
extern int platform_class_wireless_get_tx_adapter_by_i2c(int role, int *adapter) __weak;
extern int platform_class_wireless_get_tx_max_power(int role, u8 *power) __weak;
extern int platform_class_wireless_get_tx_type(int role, int *type) __weak;
extern int platform_class_wireless_get_tx_uuid(int role, u8 *uuid) __weak;
extern int platform_class_wireless_get_vout(int role, int *val) __weak;
extern int platform_class_wireless_get_vrect(int role, int *val) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_wireless_receive_transparent_data(int role, u8 *buf, int len,
							    int *rlen) __weak;
extern int platform_class_wireless_send_transparent_data(int role, u8 *buf, int len) __weak;
extern int platform_class_wireless_send_tx_q_value(int role, u8 q) __weak;
extern int platform_class_wireless_set_adapter_voltage(int role, int mv) __weak;
extern int platform_class_wireless_set_cp_mode(int role, int mode) __weak;
extern int platform_class_wireless_set_debug_fod(int role, int *args, int cnt) __weak;
extern int platform_class_wireless_set_debug_fod_params(int role) __weak;
extern int platform_class_wireless_set_enable_mode(int role, int mode, bool en) __weak;
extern int platform_class_wireless_set_fod_params(int role, int params) __weak;
extern int platform_class_wireless_set_parallel_charge(int role, bool en) __weak;
extern int platform_class_wireless_set_tx_fan_speed(int role, int speed) __weak;
extern int platform_class_wireless_set_vout(int role, int mv) __weak;
extern int platform_class_wireless_switch_bridge(int role, int mode) __weak;
extern int protocol_class_pd_get_otg_plugin_status(int port, u8 *val) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int strategy_class_fg_ops_get_charging_done(bool *done) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_soc_decimal(int *soc_decimal, int *rate) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_is_init_ok(void) __weak;
extern int strategy_class_fg_set_fastcharge(int en) __weak;

struct wls_trans_node {
	struct list_head list;
	int type;
	int value;
};

struct wls_irq_node {
	struct list_head list;
	int flag;
};

struct wls_cmd_para {
	int icl;
	int fcc;
	int vout;
	int allow_qc;
};

struct wls_cmd_type {
	u8 cmd;
	u8 rows;
	struct wls_cmd_para *para;
};

/*
 * para[]: 0 max power limit, 1 voice box, 2 epp plate, 3 car mount, 4 epp train,
 * 6 charge pump div2 or 50W type, 7 first q value or low inductance, 8 second q value,
 * 9 fan control.
 */
struct wls_adapter_para {
	u32 uuid;
	int num;
	int para[WLS_ADAPTER_PARA_NUM];
};

struct basic_wireless_info {
	struct device *dev;
	struct power_supply *batt_psy;
	struct list_head trans_list;
	wait_queue_head_t wait_que;
	/* protects trans_list */
	spinlock_t trans_lock;
	struct list_head irq_list;
	wait_queue_head_t wait_que_irq;
	/* protects irq_list */
	spinlock_t irq_lock;
	struct mca_votable *icl_votable;
	struct mca_votable *fcc_votable;
	struct mca_votable *chg_en_votable;
	struct mca_votable *vterm_votable;
	struct mca_votable *iterm_votable;
	struct mca_votable *bpp_in_votable;
	struct mca_votable *bppqc2_in_votable;
	struct mca_votable *bppqc3_in_votable;
	struct mca_votable *epp_in_votable;
	struct mca_votable *auth_20w_votable;
	struct mca_votable *auth_30w_votable;
	struct mca_votable *auth_50w_votable;
	struct mca_votable *auth_80w_votable;
	struct mca_votable *auth_voice_box_votable;
	struct mca_votable *auth_magnet_30w_votable;
	struct mca_votable *auth_xiaomi_car_votable;
	struct mca_votable *sw_qc_ich_votable;
	struct mca_votable *sw_thermal_ich_votable;
	struct mca_votable *input_suspend_votable;
	struct mca_votable *sys_input_suspend_votable;
	struct mca_votable *force_vout_6v_votable;
	int project_vendor;
	int cp_vendor;
	u32 max_power;
	u32 support_mode;
	u32 support_q_value;
	u32 support_q_value_with_case;
	u32 support_multi_buck;
	u32 wls_vdd_src;
	u32 ffc_temp_low;
	u32 ffc_temp_high;
	u32 support_hall;
	u32 support_low_induct_offset;
	u32 enable_gl_re_wa;
	u32 pmic_fv_compensation;
	u32 soc_limit_fcc;
	u8 tx_q1[2];
	u32 tx_q2[2];
	u8 tx_case_q1[2];
	u32 tx_case_q2[2];
	u32 rx_max_iout[2];
	u32 support_dynamic_cp;
	u32 dynamic_cp_uuid;
	u32 dynamic_cp_min_tx_adapter;
	u32 dynamic_cp_4to2_threshold;
	u32 dynamic_cp_2_1_max_fcc;
	struct wls_cmd_type cmd_type[WLS_CMD_TYPE_MAX];
	struct wls_adapter_para adapter_para[WLS_ADAPTER_PARA_MAX];

	struct_group(sysfs_sts,
		int car_adapter;
		int fc_flag;
		int low_inductance_offset;
		int rx_sleep;
	);
	struct delayed_work trans_data_work;
	struct delayed_work process_irq_work;
	struct delayed_work monitor_work;
	struct delayed_work find_voter_work;
	struct delayed_work renegociation_work;
	struct delayed_work loop_work;
	struct delayed_work rx_fastcharge_work;
	u8 rsvd0[104];
	struct delayed_work drawload_work;
	struct delayed_work rx_alarm_work;
	struct delayed_work max_power_control_work;
	struct delayed_work fw_state_work;
	struct delayed_work set_vdd_flag_work;
	struct delayed_work soc_limit_stepper_work;
	struct delayed_work update_wireless_thermal_work;
	struct delayed_work mutex_unlock_work;
	struct delayed_work buckchg_sw_cv_work;
	struct delayed_work re_enable_pmic_work;
	struct delayed_work camera_sts_handle_work;
	struct delayed_work icl_step_work;
	struct delayed_work delay_report_hall_work;
	int probe_done;
	bool support_pmic_vacc;
	int online;
	int otg_boost_src;
	int soc_limit_sts;
	int sw_qc_ichg;
	int sw_thermal_ichg;
	int debug_fcc;
	int force_vout_6v;
	/* cleared when the receiver power good goes away */
	struct_group(charge_sts,
		int chgr_stage;
		int trans_state;
		int adapter_cmd;
		int dynamic_cp_state;
		u8 epp;
		int rsv_eppmode_fail;
		u8 tx_max_power;
		u8 tx_uuid[4];
		u8 fc_success;
		u8 fc_retry_cnt;
		u8 renego_cnt;
		u8 epp_fc_cnt;
		u8 trans_fail_cnt;
		bool qc_enable;
		bool soc_fcc_set;
		bool epp_fc_checked;
		bool bpp_low_iwls;
		bool trans_fail_handled;
		bool vdd_enabled;
		bool is_2_1_mode;
		bool is_4_1_mode;
		u32 uuid;
		int auth_value;
		int int_index;
		int pre_tx_adapter;
		int tx_adapter;
		int tx_type;
		int pre_iwls;
		int pre_vout;
		int soc;
		int ss_voltage;
		int target_vout;
		int target_iwls;
		int batt_status;
		int tx_q;
		int forward_charger_mode;
		int quick_charge_type;
		bool pre_fastchg;
		bool magnet_tx_flag;
		bool magnetic_case_flag;
		bool fc_done;
		int vbat;
		int ibat;
		int freq_range;
		int voltage_range;
		bool camera_freq_fixed;
		int adapter_power;
		int quick_charge_power;
		int wls_icl;
		bool icl_stepping;
		bool icl_direct;
	);
	int smartchg_delta_fv;
	int audio_phone_sts;
	u32 audio_phone_vol[3];
	u32 audio_phone_icl[3];
	int camera_sts;
	u32 camera_tx_uuid[4];
	u32 camera_target_freq[4];
	u8 wls_flag;
	int rx_temp;
	int quiet_sts;
	bool trans_busy;
	bool sw_cv_running;
	int thermal_phone_flag;
	int batt_overheat;
	int batt_cold;
	int trans_cnt;
	int irq_cnt;
	int support_base_flip;
	bool bridge_sw_flag;
	int rsvd1;
	u32 pmic_volt_accu;
};

static_assert(sizeof(struct wls_cmd_type) == 16);
static_assert(sizeof(struct wls_adapter_para) == 52);
static_assert(offsetof(struct basic_wireless_info, trans_list) == 16);
static_assert(offsetof(struct basic_wireless_info, wait_que) == 32);
static_assert(offsetof(struct basic_wireless_info, trans_lock) == 56);
static_assert(offsetof(struct basic_wireless_info, irq_list) == 64);
static_assert(offsetof(struct basic_wireless_info, wait_que_irq) == 80);
static_assert(offsetof(struct basic_wireless_info, irq_lock) == 104);
static_assert(offsetof(struct basic_wireless_info, icl_votable) == 112);
static_assert(offsetof(struct basic_wireless_info, force_vout_6v_votable) == 272);
static_assert(offsetof(struct basic_wireless_info, project_vendor) == 280);
static_assert(offsetof(struct basic_wireless_info, soc_limit_fcc) == 336);
static_assert(offsetof(struct basic_wireless_info, tx_q1) == 340);
static_assert(offsetof(struct basic_wireless_info, tx_q2) == 344);
static_assert(offsetof(struct basic_wireless_info, tx_case_q1) == 352);
static_assert(offsetof(struct basic_wireless_info, tx_case_q2) == 356);
static_assert(offsetof(struct basic_wireless_info, rx_max_iout) == 364);
static_assert(offsetof(struct basic_wireless_info, support_dynamic_cp) == 372);
static_assert(offsetof(struct basic_wireless_info, dynamic_cp_2_1_max_fcc) == 388);
static_assert(offsetof(struct basic_wireless_info, cmd_type) == 392);
static_assert(offsetof(struct basic_wireless_info, adapter_para) == 488);
static_assert(offsetof(struct basic_wireless_info, car_adapter) == 1424);
static_assert(offsetof(struct basic_wireless_info, rx_sleep) == 1436);
static_assert(sizeof_field(struct basic_wireless_info, sysfs_sts) == 16);
static_assert(offsetof(struct basic_wireless_info, trans_data_work) == 1440);
static_assert(offsetof(struct basic_wireless_info, process_irq_work) == 1544);
static_assert(offsetof(struct basic_wireless_info, monitor_work) == 1648);
static_assert(offsetof(struct basic_wireless_info, find_voter_work) == 1752);
static_assert(offsetof(struct basic_wireless_info, renegociation_work) == 1856);
static_assert(offsetof(struct basic_wireless_info, loop_work) == 1960);
static_assert(offsetof(struct basic_wireless_info, rx_fastcharge_work) == 2064);
static_assert(offsetof(struct basic_wireless_info, drawload_work) == 2272);
static_assert(offsetof(struct basic_wireless_info, rx_alarm_work) == 2376);
static_assert(offsetof(struct basic_wireless_info, max_power_control_work) == 2480);
static_assert(offsetof(struct basic_wireless_info, fw_state_work) == 2584);
static_assert(offsetof(struct basic_wireless_info, set_vdd_flag_work) == 2688);
static_assert(offsetof(struct basic_wireless_info, soc_limit_stepper_work) == 2792);
static_assert(offsetof(struct basic_wireless_info, update_wireless_thermal_work) == 2896);
static_assert(offsetof(struct basic_wireless_info, mutex_unlock_work) == 3000);
static_assert(offsetof(struct basic_wireless_info, buckchg_sw_cv_work) == 3104);
static_assert(offsetof(struct basic_wireless_info, re_enable_pmic_work) == 3208);
static_assert(offsetof(struct basic_wireless_info, camera_sts_handle_work) == 3312);
static_assert(offsetof(struct basic_wireless_info, icl_step_work) == 3416);
static_assert(offsetof(struct basic_wireless_info, delay_report_hall_work) == 3520);
static_assert(offsetof(struct basic_wireless_info, probe_done) == 3624);
static_assert(offsetof(struct basic_wireless_info, support_pmic_vacc) == 3628);
static_assert(offsetof(struct basic_wireless_info, online) == 3632);
static_assert(offsetof(struct basic_wireless_info, force_vout_6v) == 3656);
static_assert(offsetof(struct basic_wireless_info, chgr_stage) == 3660);
static_assert(offsetof(struct basic_wireless_info, epp) == 3676);
static_assert(offsetof(struct basic_wireless_info, rsv_eppmode_fail) == 3680);
static_assert(offsetof(struct basic_wireless_info, tx_max_power) == 3684);
static_assert(offsetof(struct basic_wireless_info, tx_uuid) == 3685);
static_assert(offsetof(struct basic_wireless_info, fc_success) == 3689);
static_assert(offsetof(struct basic_wireless_info, trans_fail_cnt) == 3693);
static_assert(offsetof(struct basic_wireless_info, is_4_1_mode) == 3701);
static_assert(offsetof(struct basic_wireless_info, uuid) == 3704);
static_assert(offsetof(struct basic_wireless_info, tx_adapter) == 3720);
static_assert(offsetof(struct basic_wireless_info, quick_charge_type) == 3764);
static_assert(offsetof(struct basic_wireless_info, pre_fastchg) == 3768);
static_assert(offsetof(struct basic_wireless_info, fc_done) == 3771);
static_assert(offsetof(struct basic_wireless_info, vbat) == 3772);
static_assert(offsetof(struct basic_wireless_info, camera_freq_fixed) == 3788);
static_assert(offsetof(struct basic_wireless_info, adapter_power) == 3792);
static_assert(offsetof(struct basic_wireless_info, icl_stepping) == 3804);
static_assert(offsetof(struct basic_wireless_info, icl_direct) == 3805);
static_assert(sizeof_field(struct basic_wireless_info, charge_sts) == 148);
static_assert(offsetof(struct basic_wireless_info, smartchg_delta_fv) == 3808);
static_assert(offsetof(struct basic_wireless_info, audio_phone_vol) == 3816);
static_assert(offsetof(struct basic_wireless_info, audio_phone_icl) == 3828);
static_assert(offsetof(struct basic_wireless_info, camera_sts) == 3840);
static_assert(offsetof(struct basic_wireless_info, camera_tx_uuid) == 3844);
static_assert(offsetof(struct basic_wireless_info, camera_target_freq) == 3860);
static_assert(offsetof(struct basic_wireless_info, wls_flag) == 3876);
static_assert(offsetof(struct basic_wireless_info, rx_temp) == 3880);
static_assert(offsetof(struct basic_wireless_info, quiet_sts) == 3884);
static_assert(offsetof(struct basic_wireless_info, trans_busy) == 3888);
static_assert(offsetof(struct basic_wireless_info, sw_cv_running) == 3889);
static_assert(offsetof(struct basic_wireless_info, thermal_phone_flag) == 3892);
static_assert(offsetof(struct basic_wireless_info, trans_cnt) == 3904);
static_assert(offsetof(struct basic_wireless_info, irq_cnt) == 3908);
static_assert(offsetof(struct basic_wireless_info, support_base_flip) == 3912);
static_assert(offsetof(struct basic_wireless_info, bridge_sw_flag) == 3916);
static_assert(offsetof(struct basic_wireless_info, pmic_volt_accu) == 3924);
static_assert(sizeof(struct basic_wireless_info) == 3928);

static struct basic_wireless_info *g_basic_wls_info;

struct wls_soc_limit_step {
	int fcc;
	int icl;
};

static const struct wls_soc_limit_step soc_limit_stepper_table[] = {
	{ 0, 0 }, { 1990, 850 }, { 1400, 750 }, { 1100, 650 }, { 900, 550 }, { 700, 450 },
	{ 500, 350 }, { 300, 350 }, { 200, 350 }, { 100, 250 }, { 0, 250 },
};

static void strategy_wireless_report_uevent(const char *fmt, int val)
{
	char buf[WLS_UEVENT_LEN] = { 0 };
	struct mca_event_uevent uevent = { 0 };

	uevent.len = snprintf(buf, sizeof(buf), fmt, val);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static int strategy_wireless_vout_limit(struct basic_wireless_info *info, int mv)
{
	if (info->force_vout_6v || info->bridge_sw_flag)
		return 6000;

	return mv;
}

static void strategy_wireless_set_vout(struct basic_wireless_info *info, int mv)
{
	platform_class_wireless_set_vout(0, strategy_wireless_vout_limit(info, mv));
}

static void strategy_wireless_icl_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->icl_votable, "xm_wls", en, ma);
}

static noinline void strategy_wireless_fcc_setting(struct basic_wireless_info *info, bool en,
						   int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	if (en) {
		mca_vote(info->fcc_votable, "xm_wls", true, ma);
		mca_vote(info->sw_qc_ich_votable, "xm_wls", true, ma);
	} else {
		mca_vote(info->fcc_votable, "xm_wls", false, 0);
		mca_vote(info->sw_qc_ich_votable, "xm_wls", false, 0);
	}
}

static void strategy_wireless_bridge_icl_setting(struct basic_wireless_info *info, bool en,
						 int ma)
{
	mca_log_info("bridge_sw en: %d, ma: %u\n", en, ma);
	mca_vote(info->icl_votable, "sw_bridge", en, ma);
}

static void strategy_wireless_otp_fcc_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->fcc_votable, "xm_wls_otp", en, ma);
	mca_vote(info->sw_qc_ich_votable, "xm_wls_otp", en, ma);
}

static void strategy_wireless_qvalue_icl_setting(struct basic_wireless_info *info, bool en,
						 int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->icl_votable, "xm_wls_qvalue", en, ma);
}

static void strategy_wireless_qvalue_fcc_setting(struct basic_wireless_info *info, bool en,
						 int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->fcc_votable, "xm_wls_qvalue", en, ma);
	mca_vote(info->sw_qc_ich_votable, "xm_wls_qvalue", en, ma);
}

static void strategy_wireless_soc_fcc_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->fcc_votable, "xm_wls_soc", en, ma);
	mca_vote(info->sw_qc_ich_votable, "xm_wls_soc", en, ma);
}

static void strategy_wireless_dynamic_cp_fcc_setting(struct basic_wireless_info *info, bool en,
						     int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->fcc_votable, "wls_dynamic_cp", en, ma);
	mca_vote(info->sw_qc_ich_votable, "wls_dynamic_cp", en, ma);
}

static void strategy_wireless_soc_icl_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->icl_votable, "xm_wls_soc", en, ma);
}

static void strategy_wireless_67w_fcc_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->fcc_votable, "xm_wls_67w", en, ma);
	mca_vote(info->sw_qc_ich_votable, "xm_wls_67w", en, ma);
}

static void strategy_wireless_67w_icl_setting(struct basic_wireless_info *info, bool en, int ma)
{
	mca_log_info("en: %d, ma: %u\n", en, ma);
	mca_vote(info->icl_votable, "xm_wls_67w", en, ma);
}

static int strategy_wireless_get_compatible_info(struct basic_wireless_info *info)
{
	int i;

	mca_log_info("uuid is %08x\n", info->uuid);
	for (i = 0; i < info->adapter_para[0].num; i++) {
		if (info->uuid == info->adapter_para[i].uuid) {
			mca_log_info("tx of xm redmi or zmi, i = %d\n", i);
			return i;
		}
	}

	mca_log_info("current adapter not xm or zmi\n");
	return -1;
}

static int strategy_wireless_get_sys_op_mode(struct basic_wireless_info *info)
{
	int mode = info->epp ? 2 : 1;

	mca_log_info("%d\n", mode);
	return mode;
}

static bool strategy_wireless_support_dynamic_cp(void)
{
	struct basic_wireless_info *info = g_basic_wls_info;

	return info && info->support_dynamic_cp && info->uuid == info->dynamic_cp_uuid &&
	       info->tx_adapter >= (int)info->dynamic_cp_min_tx_adapter;
}

static bool strategy_wireless_get_qc_enable(struct basic_wireless_info *info)
{
	if (info->force_vout_6v || !info->epp || !info->fc_success || !info->qc_enable ||
	    !info->pre_fastchg) {
		mca_log_err("can't enable quick charge, force_vout_6v:%d  epp:%d  fc:%d  qc_enable:%d  pre_fastchg:%d\n",
			    info->force_vout_6v, info->epp, info->fc_success, info->qc_enable,
			    info->pre_fastchg);
		return false;
	}

	mca_log_info("can quick charge!\n");
	return true;
}

static void strategy_wireless_add_trans_task_to_queue(struct basic_wireless_info *info, int type,
						      int value)
{
	struct wls_trans_node *node;

	node = kmalloc(sizeof(*node), GFP_ATOMIC);
	if (!node) {
		mca_log_err("create node error, return\n");
		return;
	}

	mca_log_info("add: data flag: 0x%02x, value: %d\n", type, value);
	spin_lock(&info->trans_lock);
	node->type = type;
	node->value = value;
	list_add_tail(&node->list, &info->trans_list);
	info->trans_cnt++;
	spin_unlock(&info->trans_lock);
	wake_up_interruptible(&info->wait_que);
}

static void strategy_wireless_add_irq_queue(struct basic_wireless_info *info, int flag)
{
	struct wls_irq_node *node;

	node = kmalloc(sizeof(*node), GFP_ATOMIC);
	if (!node) {
		mca_log_err("create node error, return\n");
		return;
	}

	mca_log_info("add: data flag: 0x%x\n", flag);
	spin_lock(&info->irq_lock);
	node->flag = flag;
	list_add_tail(&node->list, &info->irq_list);
	info->irq_cnt++;
	spin_unlock(&info->irq_lock);
}

void strategy_wireless_split_irq_index(struct basic_wireless_info *info, int flags);

void strategy_wireless_split_irq_index(struct basic_wireless_info *info, int flags)
{
	int bit = 0;

	while (flags > 0) {
		if (flags & 1)
			strategy_wireless_add_irq_queue(info, 1 << bit);
		bit++;
		flags = (unsigned int)flags >> 1;
	}

	wake_up_interruptible(&info->wait_que_irq);
}

static void strategy_wireless_stepper_pmic_icl(struct basic_wireless_info *info, int start,
					       int end, unsigned int delay_ms)
{
	int cur = start;

	strategy_wireless_icl_setting(info, true, cur);
	if (cur < end) {
		do {
			strategy_wireless_icl_setting(info, true, cur);
			cur += 100;
			msleep(delay_ms);
		} while (cur < end);
	} else {
		while (cur > end) {
			strategy_wireless_icl_setting(info, true, cur);
			cur = cur <= 100 ? 0 : cur - 100;
			msleep(delay_ms);
		}
	}
	strategy_wireless_icl_setting(info, true, end);
}

static void strategy_wireless_update_quick_charge_type(struct basic_wireless_info *info)
{
	unsigned int power;
	int idx;

	if (info->batt_cold || info->batt_overheat) {
		info->quick_charge_type = 0;
		return;
	}

	idx = strategy_wireless_get_compatible_info(info);
	switch (info->tx_adapter) {
	case 6:
		power = info->tx_type == 5 ? 20 : 0;
		break;
	case 9 ... 11:
		power = 20;
		break;
	case 12 ... 13:
		info->quick_charge_power = 30;
		info->quick_charge_type = 4;
		return;
	case 14:
		info->quick_charge_power = 50;
		info->quick_charge_type = 4;
		return;
	case 15 ... 16:
		power = info->max_power;
		if (idx != -1 && ((int)power < 51 || info->adapter_para[idx].para[6])) {
			info->quick_charge_power = 50;
			info->quick_charge_type = 4;
			return;
		}
		if (power > 80) {
			power = 0;
		} else if (power >= 30) {
			info->quick_charge_power = power;
			info->quick_charge_type = 4;
			return;
		}
		break;
	default:
		power = 0;
		break;
	}

	info->quick_charge_power = power;
	info->quick_charge_type = power < 20 ? 0 : 2;
}

int strategy_class_wireless_ops_get_adapter_power(int *power)
{
	struct basic_wireless_info *info = g_basic_wls_info;

	if (!info)
		return -1;

	*power = info->adapter_power;
	return 0;
}
EXPORT_SYMBOL(strategy_class_wireless_ops_get_adapter_power);

int strategy_class_wireless_ops_set_parallel_charge(bool parallel_charge_flag)
{
	static const unsigned int delay_ms[] = { 150000, 240000, 150000, 150000 };
	struct basic_wireless_info *info = g_basic_wls_info;
	unsigned int delay = 240000;
	int ret;

	if (!info)
		return -1;

	ret = platform_class_wireless_set_parallel_charge(0, parallel_charge_flag);
	if ((unsigned int)(info->project_vendor - 2) < ARRAY_SIZE(delay_ms))
		delay = delay_ms[info->project_vendor - 2];

	if (!parallel_charge_flag)
		cancel_delayed_work_sync(&info->max_power_control_work);
	else if (info->tx_adapter >= 14)
		schedule_delayed_work(&info->max_power_control_work, msecs_to_jiffies(delay));

	return ret;
}
EXPORT_SYMBOL(strategy_class_wireless_ops_set_parallel_charge);

int strategy_class_wireless_ops_get_wls_type(int *wls_type)
{
	if (!g_basic_wls_info)
		return -1;

	*wls_type = strategy_wireless_get_sys_op_mode(g_basic_wls_info);
	return 0;
}
EXPORT_SYMBOL(strategy_class_wireless_ops_get_wls_type);

static void strategy_wireless_get_dynamic_cp_mode(struct basic_wireless_info *info, int *mode)
{
	int fcc = 0;

	switch (info->dynamic_cp_state) {
	case 1:
	case 2:
		*mode = 2;
		break;
	case 0:
	case 3:
		fcc = min(mca_get_effective_result(info->sw_qc_ich_votable),
			  mca_get_effective_result(info->sw_thermal_ich_votable));
		*mode = fcc <= (int)info->dynamic_cp_4to2_threshold ? 2 : 4;
		break;
	default:
		break;
	}

	mca_log_info("dynamic_cp_state: %d, fcc: %d, dynamic_cp_mode: %d\n",
		     info->dynamic_cp_state, fcc, *mode);
	info->dynamic_cp_state = *mode == 2 ? 1 : 3;
}

int strategy_class_wireless_ops_get_adapter_charger_mode(int *cp_charger_mode)
{
	struct basic_wireless_info *info = g_basic_wls_info;
	int idx;

	if (!info)
		return -1;

	idx = strategy_wireless_get_compatible_info(info);
	if (strategy_wireless_support_dynamic_cp()) {
		strategy_wireless_get_dynamic_cp_mode(g_basic_wls_info, cp_charger_mode);
	} else if (info->project_vendor != 4 && info->project_vendor != 5) {
		*cp_charger_mode = 4;
	} else if (info->tx_adapter >= 9 && info->tx_adapter <= 13) {
		*cp_charger_mode = 2;
	} else if (info->tx_adapter >= 14 && info->tx_adapter <= 16 &&
		   (info->is_2_1_mode || info->support_mode == 2 ||
		    (idx != -1 && (info->adapter_para[idx].para[3] ||
				   (info->project_vendor == 4 &&
				    info->adapter_para[idx].para[6]))))) {
		*cp_charger_mode = 2;
	} else {
		*cp_charger_mode = 4;
	}

	info->forward_charger_mode = *cp_charger_mode;
	mca_log_info("forward_charger_mode = %d\n", *cp_charger_mode);
	return 0;
}
EXPORT_SYMBOL(strategy_class_wireless_ops_get_adapter_charger_mode);

void strategy_class_wireless_op_get_rx_iout_limit(int *rx_iout_limit_ma)
{
	struct basic_wireless_info *info = g_basic_wls_info;
	bool div2;
	int limit;

	if (!info)
		return;

	div2 = info->forward_charger_mode == 2;
	switch (info->tx_adapter) {
	case 9 ... 11:
		limit = div2 ? 2000 : 1100;
		break;
	case 12 ... 13:
		limit = div2 ? 3200 : 1700;
		break;
	case 14:
		limit = div2 ? 4900 : 2500;
		break;
	case 15 ... 16:
		if (info->project_vendor == 4 || info->project_vendor == 5)
			limit = div2 ? 4900 : 3800;
		else
			limit = 2500;
		break;
	default:
		limit = 1000;
		break;
	}

	*rx_iout_limit_ma = limit;
	mca_log_info("rx_iout_limit: %d\n", limit);
}
EXPORT_SYMBOL(strategy_class_wireless_op_get_rx_iout_limit);

static int strategy_wireless_set_input_curr_limit(struct mca_votable *votable, void *data,
						  int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->wls_icl = value;
	mca_log_info("set wls_icl: %d\n", value);
	if (info->icl_direct)
		return platform_class_buckchg_ops_set_wls_input_curr_lmt(0, value);

	if (!info->icl_stepping) {
		mca_log_info("wls_icl_step_work is done\n");
		schedule_delayed_work(&info->icl_step_work, 0);
	}

	return 0;
}

static int strategy_wireless_set_bpp_input(struct mca_votable *votable, void *data, int value,
					   const char *client)
{
	struct basic_wireless_info *info = data;
	bool en;

	if (!info)
		return -1;

	en = value && !info->epp &&
	     ((info->tx_adapter >= 1 && info->tx_adapter <= 3) || info->tx_adapter == 8 ||
	      info->tx_adapter == 10);
	mca_vote(info->icl_votable, "wireless_thermal_bpp", en, en ? value : 0);
	return 0;
}

static int strategy_wireless_set_bppqc2_input(struct mca_votable *votable, void *data, int value,
					      const char *client)
{
	struct basic_wireless_info *info = data;
	bool en;

	if (!info)
		return -1;

	en = value && info->tx_adapter == 5;
	mca_vote(info->icl_votable, "wireless_thermal_bppqc2", en, en ? value : 0);
	return 0;
}

static int strategy_wireless_set_bppqc3_input(struct mca_votable *votable, void *data, int value,
					      const char *client)
{
	struct basic_wireless_info *info = data;
	bool en;

	if (!info)
		return -1;

	en = value && info->tx_adapter == 6;
	mca_vote(info->icl_votable, "wireless_thermal_bppqc3", en, en ? value : 0);
	return 0;
}

static int strategy_wireless_set_epp_input(struct mca_votable *votable, void *data, int value,
					   const char *client)
{
	struct basic_wireless_info *info = data;
	bool en;

	if (!info)
		return -1;

	en = value && info->epp && (info->tx_adapter == 7 || info->tx_adapter == 8);
	mca_vote(info->icl_votable, "wireless_thermal_epp", en, en ? value : 0);
	return 0;
}

static void strategy_wireless_thermal_ichg_vote(struct basic_wireless_info *info,
						const char *client, bool en, int value)
{
	if (en) {
		mca_vote(info->fcc_votable, client, true, value);
		mca_vote(info->sw_thermal_ich_votable, "wireless_thermal", true, value);
	} else {
		mca_vote(info->fcc_votable, client, false, 0);
	}
}

static bool strategy_wireless_is_car_tx(struct basic_wireless_info *info)
{
	return info->uuid == UUID_CAR_TX1 || info->uuid == UUID_CAR_TX2;
}

static int strategy_wireless_set_auth_20w_ichg(struct mca_votable *votable, void *data,
					       int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_20w",
					    value && info->tx_adapter >= 9 &&
					    info->tx_adapter <= 11, value);
	return 0;
}

static int strategy_wireless_set_auth_30w_ichg(struct mca_votable *votable, void *data,
					       int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_30w",
					    value && info->tx_adapter == 12 &&
					    !info->magnet_tx_flag, value);
	return 0;
}

static int strategy_wireless_set_auth_50w_ichg(struct mca_votable *votable, void *data,
					       int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_50w",
					    value && !strategy_wireless_is_car_tx(info) &&
					    info->tx_adapter >= 14 && info->adapter_power <= 9200,
					    value);
	return 0;
}

static int strategy_wireless_set_auth_80w_ichg(struct mca_votable *votable, void *data,
					       int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_80w",
					    value && !strategy_wireless_is_car_tx(info) &&
					    info->tx_adapter >= 15 && info->adapter_power > 9200,
					    value);
	return 0;
}

static int strategy_wireless_set_auth_voice_box_ichg(struct mca_votable *votable, void *data,
						     int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_box",
					    value && info->tx_adapter == 13, value);
	return 0;
}

static int strategy_wireless_set_auth_magnet_30w_ichg(struct mca_votable *votable, void *data,
						      int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_magnet",
					    value && info->magnet_tx_flag &&
					    info->tx_adapter == 12, value);
	return 0;
}

static int strategy_wireless_set_auth_xiaomi_car(struct mca_votable *votable, void *data,
						 int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	strategy_wireless_thermal_ichg_vote(info, "wireless_thermal_xiaomi_car",
					    value && strategy_wireless_is_car_tx(info), value);
	return 0;
}

static int strategy_wireless_sw_set_qc_ichg(struct mca_votable *votable, void *data, int value,
					    const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->sw_qc_ichg = value;
	mca_log_info("wireless sw set qc ichg is: %d\n", value);
	mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_SW_QC_ICHG, info->sw_qc_ichg);
	return 0;
}

static int strategy_wireless_sw_set_thermal_ichg(struct mca_votable *votable, void *data,
						 int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->sw_thermal_ichg = value;
	mca_log_info("wireless sw set thermal ichg is: %d\n", value);
	mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_SW_THERMAL_ICHG,
				  info->sw_thermal_ichg);
	return 0;
}

static int strategy_wireless_input_suspend(struct mca_votable *votable, void *data, int value,
					   const char *client)
{
	struct basic_wireless_info *info = data;
	int ret;

	if (!info)
		return -1;

	ret = platform_class_buckchg_ops_set_wls_hiz(0, value);
	if (info->support_multi_buck)
		ret |= platform_class_buckchg_ops_set_wls_hiz(1, value);
	mca_log_info("set wls hiz %d ret %d\n", value, ret);
	return ret;
}

static int strategy_wireless_force_set_vout_6v(struct mca_votable *votable, void *data,
					       int value, const char *client)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->force_vout_6v = value;
	mca_log_info("wireless force vout 6V is: %d\n", value);
	if (info->force_vout_6v)
		return platform_class_wireless_set_vout(0, 6000);

	return 0;
}

static int strategy_wireless_if_set_input_suspend(const char *user, char *value, void *data)
{
	struct basic_wireless_info *info = data;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	mca_log_err("set_wls_input_suspend: %d\n", val);
	mca_vote(info->input_suspend_votable, user, true, val != 0);
	return 0;
}

static int strategy_wireless_if_get_input_suspend(char *buf, void *data)
{
	struct basic_wireless_info *info = data;
	const char *client;

	if (!buf || !info)
		return -1;

	client = mca_get_effective_client(info->input_suspend_votable);
	if (!client)
		return -1;

	scnprintf(buf, 128, "eff_client:%s %d", client,
		  mca_get_effective_result(info->input_suspend_votable));
	return 0;
}

static int strategy_wireless_if_set_chg_cur(const char *user, char *value, void *data)
{
	struct basic_wireless_info *info = data;
	int val = 0;

	if (!user || !value || !info)
		return -1;

	if (kstrtoint(value, 0, &val))
		return -1;

	mca_log_err("set_wls_charge_current_limit: %d\n", val);
	mca_vote(info->fcc_votable, user, val != 0, val);
	return 0;
}

static int strategy_wireless_if_get_chg_cur(char *buf, void *data)
{
	struct basic_wireless_info *info = data;
	const char *client;

	if (!buf || !info)
		return -1;

	client = mca_get_effective_client(info->fcc_votable);
	if (!client)
		return -1;

	scnprintf(buf, 128, "eff_client:%s %d", client,
		  mca_get_effective_result(info->fcc_votable));
	return 0;
}

static struct mca_charge_if_ops g_strategy_wireless_if_ops = {
	.type_name = "wl_buck",
	.set_input_suspend = strategy_wireless_if_set_input_suspend,
	.get_input_suspend = strategy_wireless_if_get_input_suspend,
	.set_chg_cur = strategy_wireless_if_set_chg_cur,
	.get_chg_cur = strategy_wireless_if_get_chg_cur,
};

static void strategy_wireless_process_soc_limit_change(int en, struct basic_wireless_info *info)
{
	static u8 cur_step;

	if (en) {
		mca_log_info("SOC limit triggered\n");
		if (cur_step < ARRAY_SIZE(soc_limit_stepper_table) - 1)
			cur_step++;
	} else {
		mca_log_info("SOC limit released\n");
		if (cur_step)
			cur_step--;
		if (!cur_step)
			goto release;
	}

	mca_vote(info->fcc_votable, "soc_limit", true, soc_limit_stepper_table[cur_step].fcc);
	mca_vote(info->icl_votable, "soc_limit", true, soc_limit_stepper_table[cur_step].icl);
	if (cur_step == ARRAY_SIZE(soc_limit_stepper_table) - 1) {
		mca_vote(info->chg_en_votable, "soc_limit", true, 0);
	} else {
		mca_vote(info->chg_en_votable, "soc_limit", false, 0);
		schedule_delayed_work(&info->soc_limit_stepper_work, 1000);
	}
	goto out;

release:
	mca_vote(info->fcc_votable, "soc_limit", false, 0);
	mca_vote(info->icl_votable, "soc_limit", false, 0);
out:
	mca_log_info("cur_step = %d\n", cur_step);
}

static int strategy_wireless_smartchg_delta_fv_callback(void *data, int value)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	mca_log_err("effective_result: %d\n", value);
	info->smartchg_delta_fv = value;
	mca_log_err("effective_result: %d\n", value);
	return 0;
}

static int strategy_wireless_soc_limit_sts_callback(void *data, int value)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->soc_limit_sts = value;
	mca_log_info("effective_result: %d\n", value);
	if (!value || !info->online) {
		cancel_delayed_work_sync(&info->soc_limit_stepper_work);
		value = 0;
	}
	strategy_wireless_process_soc_limit_change(value, info);
	return 0;
}

static int strategy_wireless_quiet_sts_callback(void *data, int value)
{
	struct basic_wireless_info *info = data;

	if (!info)
		return -1;

	info->quiet_sts = value;
	mca_log_info("effective_result: %d\n", value);
	if (info->online)
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FAN_SPEED, 0);
	else
		mca_log_info("wireless is not online, keep sts wait for it\n");
	return 0;
}

static struct mca_smartchg_if_ops g_basic_smartchg_if_ops = {
	.type = SMARTCHG_TYPE_WLS_BASIC,
	.set_delta_fv = strategy_wireless_smartchg_delta_fv_callback,
	.soc_limit_sts = strategy_wireless_soc_limit_sts_callback,
	.quiet_sts = strategy_wireless_quiet_sts_callback,
};

static void strategy_wireless_enable_vdd(struct basic_wireless_info *info, bool en)
{
	int mode = en | (info->wls_vdd_src << 8);
	u8 otg_plugin = 0;

	mca_log_info("enable_vdd: %d\n", en);
	protocol_class_pd_get_otg_plugin_status(0, &otg_plugin);
	if (en) {
		info->vdd_enabled = true;
		platform_class_buckchg_ops_set_boost_enable(0, mode | 0x10000);
	} else {
		if (!(otg_plugin & 1) && info->vdd_enabled)
			platform_class_buckchg_ops_set_boost_enable(0, mode | 0x10000);
		info->vdd_enabled = false;
	}

	if (platform_class_buckchg_ops_set_wls_vdd_flag(0, info->vdd_enabled)) {
		mca_log_err("set wireless vdd boost fail, retry\n");
		schedule_delayed_work(&info->set_vdd_flag_work, 125);
	}
	msleep(20);
}

static void strategy_wireless_adapter_handle(struct basic_wireless_info *info)
{
	int fcc;

	mca_log_info("xm wls adapter handle:type[0x%02x],epp[%d]\n", info->tx_adapter, info->epp);
	if (info->fc_success) {
		switch (info->tx_adapter) {
		case 6 ... 7:
			msleep(2000);
			if (info->tx_type == 5) {
				strategy_wireless_stepper_pmic_icl(info, 800, 1600, 20);
				info->pre_iwls = 1600;
				info->pre_vout = 8000;
				strategy_wireless_icl_setting(info, true, 1600);
				mca_log_info("[xiaomi]TRX BPP FC set iwls 1600mA\n");
			} else {
				strategy_wireless_stepper_pmic_icl(info, 800, 1100, 20);
				info->pre_iwls = 1100;
				info->pre_vout = 8000;
				strategy_wireless_icl_setting(info, true, 1100);
				mca_log_info("[xiaomi]QC3/PD BPP FC set iwls 1100mA\n");
			}
			break;
		case 9 ... 11:
			fcc = info->project_vendor == 4 ? 3800 : 4000;
			info->pre_vout = 15000;
			strategy_wireless_fcc_setting(info, true, fcc);
			info->adapter_power = fcc;
			info->qc_enable = true;
			info->quick_charge_type = 2;
			mca_log_info("[xiaomi]20W adapter set fcc as requested\n");
			break;
		case 12 ... 13:
			info->pre_vout = 11000;
			strategy_wireless_fcc_setting(info, true, 6000);
			info->adapter_power = 6000;
			info->qc_enable = true;
			info->quick_charge_type = 4;
			mca_log_info("[xiaomi]30W adapter set fcc as requested\n");
			break;
		case 14:
			info->pre_vout = 11000;
			strategy_wireless_fcc_setting(info, true, 9200);
			info->adapter_power = 9200;
			info->quick_charge_type = 4;
			mca_log_info("[xiaomi]40~50W adapter set fcc as requested\n");
			info->qc_enable = true;
			break;
		case 15 ... 16:
			info->pre_vout = 11000;
			info->qc_enable = true;
			if (info->project_vendor == 5 && info->is_4_1_mode &&
			    (int)info->max_power >= 51)
				fcc = 13000;
			else
				fcc = 9200;
			strategy_wireless_fcc_setting(info, true, fcc);
			info->adapter_power = fcc;
			info->quick_charge_type = 4;
			mca_log_info("[xiaomi]60W adapter set fcc as requested\n");
			break;
		default:
			mca_log_info("[xiaomi]other adapter type\n");
			break;
		}
	} else {
		switch (info->tx_adapter) {
		case 1 ... 3:
		case 5:
			mca_log_info("[xiaomi]SDP/DCP/CDP/QC2 set iwls 750mA\n");
			info->pre_iwls = 750;
			strategy_wireless_icl_setting(info, true, 750);
			break;
		case 6 ... 8:
			if (!info->epp) {
				info->pre_iwls = 750;
				info->pre_vout = 6000;
				strategy_wireless_icl_setting(info, true, 750);
				mca_log_info("[xiaomi]FAIL/QC3/PD BPP set iwls 750mA\n");
			} else if (info->tx_max_power == 15) {
				info->pre_iwls = 1300;
				strategy_wireless_icl_setting(info, true, 1300);
				mca_log_info("[xiaomi]FAIL/QC3/PD EPP set iwls 1300mA\n");
			} else {
				info->pre_iwls = 850;
				strategy_wireless_icl_setting(info, true, 850);
				mca_log_info("[xiaomi]FAIL/QC3/PD EPP set iwls 850mA\n");
			}
			break;
		case 9 ... 16:
			if (info->tx_max_power == 15) {
				info->pre_iwls = 1300;
				info->pre_vout = 11000;
				strategy_wireless_icl_setting(info, true, 1300);
				mca_log_info("[xiaomi]ADPTER_XIAOMI EPP set iwls 1300mA\n");
			} else {
				info->pre_iwls = 850;
				info->pre_vout = 11000;
				strategy_wireless_icl_setting(info, true, 850);
				mca_log_info("[xiaomi]ADPTER_XIAOMI EPP set iwls 850mA\n");
			}
			break;
		default:
			mca_log_info("[xiaomi]other adapter type\n");
			break;
		}
	}

	schedule_delayed_work(&info->loop_work, 250);
}

static void strategy_wireless_transparent_fail(struct basic_wireless_info *info)
{
	if (info->trans_fail_cnt++ > 2) {
		info->trans_state = 0;
		if (info->trans_fail_handled || info->is_4_1_mode)
			return;

		info->is_2_1_mode = true;
		info->trans_fail_handled = true;
		info->pre_fastchg = true;
		info->voltage_range = 20000;
		strategy_wireless_set_vout(info, 8000);
		strategy_wireless_adapter_handle(info);
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_VOUT_RANGE,
							  info->voltage_range);
		schedule_delayed_work(&info->update_wireless_thermal_work, 0);
		mca_log_info("voltage_range 20V,is_2_1_mode :%d\n", info->is_2_1_mode);
	} else if (info->trans_state == 1) {
		info->voltage_range = info->tx_adapter <= 14 ? 32000 : 34000;
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_VOUT_RANGE,
							  info->voltage_range);
		mca_log_info("voltage_range failed\n");
	} else if (info->trans_state == 2) {
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_MIN_FREQ,
							  info->freq_range);
		mca_log_info("frequency_range failed\n");
	}
}

static void strategy_wireless_sw_cv_stop(struct basic_wireless_info *info)
{
	mca_log_info("chgr_stage: %d, stop sw_cv_work\n", info->chgr_stage);
	cancel_delayed_work(&info->buckchg_sw_cv_work);
	mca_vote(info->fcc_votable, "sw_cv", false, 0);
	info->sw_cv_running = false;
}

static void strategy_wireless_trans_unlock(struct basic_wireless_info *info)
{
	if (info->trans_busy) {
		info->trans_busy = false;
		wake_up_interruptible(&info->wait_que);
	}
}

static int strategy_wireless_get_q_index(struct basic_wireless_info *info, int idx)
{
	if (info->adapter_para[idx].para[7])
		return 0;
	if (info->adapter_para[idx].para[8])
		return 1;

	return -1;
}

static bool strategy_wireless_use_case_q(struct basic_wireless_info *info)
{
	return info->support_q_value_with_case && info->magnetic_case_flag;
}

static void strategy_wireless_send_tx_q_value(struct basic_wireless_info *info)
{
	int idx, q_idx;
	u8 q = 0;

	idx = strategy_wireless_get_compatible_info(info);
	if (idx != -1) {
		q_idx = strategy_wireless_get_q_index(info, idx);
		if (q_idx >= 0)
			q = strategy_wireless_use_case_q(info) ? info->tx_case_q1[q_idx] :
								  info->tx_q1[q_idx];
	}
	platform_class_wireless_send_tx_q_value(0, q);
}

static bool strategy_wireless_quiet_sts_func(struct basic_wireless_info *info)
{
	int idx, speed;

	idx = strategy_wireless_get_compatible_info(info);
	if (idx == -1 || !info->adapter_para[idx].para[9]) {
		mca_log_err("cannot support set fan speed\n");
		return false;
	}

	info->trans_busy = true;
	if (info->quiet_sts) {
		speed = 5;
		mca_log_info("enter wireless quiet charge mode, set tx to 0.%d speed\n", speed);
	} else {
		speed = 8;
		mca_log_info("exit wireless quiet charge mode, set tx to 0.%d speed\n", speed);
	}
	platform_class_wireless_set_tx_fan_speed(0, speed);
	return true;
}

static bool strategy_wireless_send_vout_range_request(struct basic_wireless_info *info, int vout)
{
	u8 data[4] = { 0x00, 0x28, 0xd6, 0x00 };

	if (!info->online || vout < 20000 || vout > 36000)
		return false;

	info->trans_busy = true;
	data[3] = (vout - 20000) / 500;
	platform_class_wireless_send_transparent_data(0, data, sizeof(data));
	mca_log_info("%d\n", vout);
	return true;
}

static bool strategy_wireless_send_min_freq_request(struct basic_wireless_info *info, u8 freq)
{
	u8 data[4] = { 0x00, 0x28, 0xd3, 0x00 };

	if (!info->online || freq < 116 || freq > 141)
		return false;

	info->trans_busy = true;
	data[3] = freq;
	platform_class_wireless_send_transparent_data(0, data, sizeof(data));
	mca_log_info("%d\n", freq);
	return true;
}

static bool strategy_wireless_send_fixed_freq_request(struct basic_wireless_info *info, u8 freq)
{
	u8 data[5] = { 0x00, 0x38, 0x10, 0x00, 0x00 };

	if (!info->online)
		return false;

	if (freq != 0xff && (freq < 115 || freq > 148)) {
		mca_log_info("invalid frequency: %d\n", freq);
		return false;
	}

	data[4] = freq;
	info->trans_busy = true;
	if (freq == 0xff)
		data[3] = 0xff;
	mca_log_info("sending fixed frequency: %d\n", freq);
	platform_class_wireless_send_transparent_data(0, data, sizeof(data));
	msleep(500);
	return true;
}

static void strategy_wireless_process_trans_func(struct basic_wireless_info *info, int type,
						 int value)
{
	u8 data[3];

	switch (type) {
	case WLS_TRANS_SOC:
		if (!info->online || !info->fc_done)
			return;
		info->trans_busy = true;
		info->soc = strategy_class_fg_ops_get_soc();
		data[0] = 0x00;
		data[1] = 0x05;
		data[2] = info->soc;
		platform_class_wireless_send_transparent_data(0, data, sizeof(data));
		break;
	case WLS_TRANS_Q_VALUE:
		if (!info->online)
			return;
		info->trans_busy = true;
		strategy_wireless_send_tx_q_value(info);
		break;
	case WLS_TRANS_FAN_SPEED:
		if (!info->online || !strategy_wireless_quiet_sts_func(info))
			return;
		schedule_delayed_work(&info->mutex_unlock_work, 750);
		return;
	case WLS_TRANS_VOUT_RANGE:
		mca_log_info("trans data value: %d\n", value);
		if (!strategy_wireless_send_vout_range_request(info, value))
			return;
		break;
	case WLS_TRANS_MIN_FREQ:
		mca_log_info("trans data value: %d\n", value);
		if (!strategy_wireless_send_min_freq_request(info, value))
			return;
		break;
	case WLS_TRANS_FIXED_FREQ:
		mca_log_info("trans data value: %d\n", value);
		if (!strategy_wireless_send_fixed_freq_request(info, value))
			return;
		schedule_delayed_work(&info->mutex_unlock_work, 375);
		return;
	default:
		mca_log_err("not support this type\n");
		return;
	}

	schedule_delayed_work(&info->mutex_unlock_work, 500);
}

static bool strategy_wireless_process_trans(struct basic_wireless_info *info)
{
	struct wls_trans_node *node, *tmp;

	if (list_empty(&info->trans_list))
		goto out;

	while (!info->trans_busy) {
		spin_lock(&info->trans_lock);
		list_for_each_entry_safe(node, tmp, &info->trans_list, list) {
			if (info->trans_busy)
				break;
			list_del(&node->list);
			spin_unlock(&info->trans_lock);
			mca_log_info("cur_node: data_flag: %d, value: %d\n", node->type,
				     node->value);
			strategy_wireless_process_trans_func(info, node->type, node->value);
			spin_lock(&info->trans_lock);
			kfree(node);
			info->trans_cnt--;
		}
		spin_unlock(&info->trans_lock);
		if (list_empty(&info->trans_list))
			break;
	}

out:
	return !info->online;
}

static void strategy_wireless_trans_data_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							trans_data_work.work);

	while (info->online)
		wait_event_interruptible(info->wait_que, strategy_wireless_process_trans(info));
}

static bool strategy_wireless_set_fastchg_adapter(struct basic_wireless_info *info)
{
	switch (info->tx_adapter) {
	case 6 ... 7:
		if (info->epp)
			return false;
		mca_log_info("bpp+ set adapter voltage to 9V\n");
		if (platform_class_wireless_set_adapter_voltage(0, 9000) < 0)
			mca_log_info("bpp+ set adapter voltage failed!!!\n");
		return true;
	case 9 ... 16:
		mca_log_info("EPP+ set adapter voltage to 15V\n");
		if (platform_class_wireless_set_adapter_voltage(0, 15000) < 0)
			mca_log_info("epp+ set adapter voltage failed!!!\n");
		return true;
	default:
		mca_log_info("other adapter, don't set adapter voltage\n");
		return false;
	}
}

static void strategy_wireless_rx_fastcharge_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							rx_fastcharge_work.work);

	if (!strategy_wireless_set_fastchg_adapter(info)) {
		info->fc_done = true;
		schedule_delayed_work(&info->update_wireless_thermal_work, 0);
	}

	if (info->tx_adapter >= 9 && info->tx_adapter <= 11 && info->soc > 94)
		return;

	if (info->fc_retry_cnt > 2) {
		mca_log_err("fastcharge retry failed\n");
		mca_charge_mievent_report(MIEVENT_WLS_FASTCHG_FAIL, NULL, 0);
	} else if (info->tx_adapter >= 9) {
		schedule_delayed_work(&info->rx_fastcharge_work, 875);
		info->fc_retry_cnt++;
	}
	mca_log_info("wireless rx fastcharge work\n");
}

static void strategy_wireless_pre_authen_process(struct basic_wireless_info *info)
{
	int adapter = 0;

	if (platform_class_wireless_get_tx_adapter_by_i2c(0, &adapter)) {
		mca_log_info("pre authen get tx adapter fail\n");
		return;
	}

	mca_log_info("get tx adapter: %d\n", adapter);
	if (adapter) {
		info->pre_tx_adapter = adapter;
		info->tx_adapter = adapter;
	}
	if (info->tx_adapter == 1)
		return;

	strategy_wireless_update_quick_charge_type(info);
	strategy_wireless_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=%d",
					info->quick_charge_type);
}

static void strategy_wireless_fc_int_handler(struct basic_wireless_info *info)
{
	int idx = strategy_wireless_get_compatible_info(info);
	u8 status = 0;

	platform_class_wireless_get_rx_fastcharge_status(0, &status);
	mca_log_err("fast chg result: %d\n", status);
	info->fc_success = status;
	info->fc_flag = status;
	cancel_delayed_work_sync(&info->rx_fastcharge_work);

	if (status) {
		if (info->support_mode == 2 || info->tx_adapter < 14 ||
		    (idx != -1 && info->adapter_para[idx].para[3])) {
			info->pre_fastchg = true;
			strategy_wireless_adapter_handle(info);
			strategy_wireless_set_vout(info, 8000);
			info->pre_vout = 8000;
			schedule_delayed_work(&info->update_wireless_thermal_work, 0);
		} else {
			strategy_wireless_set_vout(info, 11000);
			info->trans_state = 2;
			info->freq_range = 137;
			strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_MIN_FREQ, 137);
			mca_log_info("frequency_range 137kHz\n");
		}

		platform_class_buckchg_ops_get_otg_boost_src(0, &info->otg_boost_src);
		if (info->epp && info->otg_boost_src == info->wls_vdd_src) {
			strategy_wireless_enable_vdd(info, true);
			platform_class_wireless_enable_vsys_ctrl(0, true);
		}
	} else if (info->tx_adapter < 12 || info->fc_retry_cnt > 2) {
		mca_log_info("fast chg failed\n");
		strategy_wireless_adapter_handle(info);
		info->pre_vout = 15000;
		schedule_delayed_work(&info->update_wireless_thermal_work, 0);
	} else {
		mca_log_info("fast chg failed, retry cnt: %d\n", info->fc_retry_cnt);
		schedule_delayed_work(&info->rx_fastcharge_work, 0);
	}

	if (info->fc_success || info->fc_retry_cnt >= 3)
		info->fc_done = true;
	else if (!info->fc_done)
		return;

	strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FAN_SPEED, 0);
}

static u32 strategy_wireless_get_tx_q2(struct basic_wireless_info *info, int q_idx)
{
	return strategy_wireless_use_case_q(info) ? info->tx_case_q2[q_idx] : info->tx_q2[q_idx];
}

static void strategy_wireless_help_fcc_change(struct basic_wireless_info *info, u8 cmd)
{
	struct mca_votable *votable;
	struct wls_cmd_para *para;
	int adapter = info->tx_adapter;
	int i;

	if (info->adapter_cmd == cmd)
		return;

	mca_log_info("receive data:0x%x\n", cmd);
	for (i = 0; i < WLS_CMD_TYPE_MAX; i++) {
		if (info->cmd_type[i].cmd == cmd)
			break;
	}
	if (i == WLS_CMD_TYPE_MAX) {
		mca_log_err("cannot find cmd_type_%02x\n", cmd);
		return;
	}

	if (!info->cmd_type[i].para || adapter < 0 || adapter >= info->cmd_type[i].rows)
		return;
	para = &info->cmd_type[i].para[adapter];

	info->adapter_cmd = cmd;
	mca_log_info("current for adapter cmd:0x%x\n", cmd);
	votable = mca_find_votable("wls_quick_chg_disable");
	if (votable)
		mca_vote(votable, "basic_wls_set", true, para->allow_qc == 0);

	if (para->icl)
		strategy_wireless_67w_icl_setting(info, true, para->icl);
	else
		strategy_wireless_67w_icl_setting(info, false, 0);

	if (para->fcc)
		strategy_wireless_67w_fcc_setting(info, true, para->fcc);
	else
		strategy_wireless_67w_fcc_setting(info, false, 0);
}

static void strategy_wireless_q_value_reduce_voltage_func(struct basic_wireless_info *info)
{
	int idx, q_idx, vout;
	u32 q2;

	idx = strategy_wireless_get_compatible_info(info);
	if (idx == -1)
		return;

	q_idx = strategy_wireless_get_q_index(info, idx);
	if (q_idx < 0)
		return;

	q2 = strategy_wireless_get_tx_q2(info, q_idx);
	if (!q2 || info->tx_q > (int)q2)
		return;

	if (info->chgr_stage == WLS_STAGE_FULL)
		vout = 6000;
	else
		vout = strategy_wireless_vout_limit(info, 11000);
	platform_class_wireless_set_vout(0, vout);
	mca_log_info("q_value=%d < tx_q2=%d reduce voltage\n", info->tx_q, q2);
}

static void strategy_wireless_transparent_success(struct basic_wireless_info *info)
{
	struct mca_hwid *hwid;

	info->trans_fail_cnt = 0;
	hwid = mca_get_hwid_info();
	if (info->trans_state == 1) {
		if (info->enable_gl_re_wa && hwid && hwid->country_version &&
		    info->uuid == UUID_GL_TX) {
			info->is_4_1_mode = false;
			info->is_2_1_mode = true;
		} else {
			info->is_4_1_mode = true;
			info->is_2_1_mode = false;
		}
		info->pre_fastchg = true;
		strategy_wireless_adapter_handle(info);
		schedule_delayed_work(&info->update_wireless_thermal_work, 0);
		info->trans_state = 0;
		mca_log_info("limit success\n");
	} else if (info->trans_state == 2) {
		info->trans_state = 1;
		if (info->support_mode == 2) {
			mca_log_info("voltage_range not set\n");
		} else {
			if (hwid && hwid->platform_version == 3 && info->uuid == UUID_GL_TX)
				info->voltage_range = 33000;
			else
				info->voltage_range = 32000;
			strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_VOUT_RANGE,
								  info->voltage_range);
			mca_log_info("voltage_range %dV\n", info->voltage_range / 1000);
		}
	} else {
		return;
	}

	if (info->trans_state == 1)
		strategy_wireless_q_value_reduce_voltage_func(info);
}

static void strategy_wireless_chg_handler(struct basic_wireless_info *info)
{
	int fod_type = 0, soc_decimal = 0, soc_rate = 0;
	u8 buf[WLS_TRANS_DATA_LEN] = { 0 };
	u8 err_code = 0, dfx_code = 66;
	int rlen = 0, l_len, idx, q_idx;
	unsigned long delay;
	u32 params[2];
	u32 q2;

	mca_log_info("wireless chg handler, int_index = %d\n", info->int_index);
	switch (info->int_index) {
	case RX_INT_POWER_ON:
		mca_log_info("RX_INT_POWER_ON\n");
		if (platform_class_wireless_get_rx_power_mode(0, &info->epp))
			mca_log_info("get rx power mode failed\n");
		mca_log_info("epp : %d\n", info->epp);
		break;
	case RX_INT_LDO_ON:
		mca_log_info("RX_INT_LDO_ON!\n");
		strategy_wireless_pre_authen_process(info);
		cancel_delayed_work_sync(&info->rx_fastcharge_work);
		platform_class_buckchg_ops_set_aicl_enable(0, false);
		platform_class_update_tx_magnetic_case_status(0);
		if (platform_class_wireless_get_ss_voltage(0, &info->ss_voltage))
			mca_log_info("get ss_voltage failed in LDO_ON!\n");

		if (platform_class_wireless_get_rx_power_mode(0, &info->epp)) {
			mca_log_info("get rx power mode failed\n");
		} else if (!info->epp) {
			platform_class_wireless_get_rsv_eppmode_fail(0, &info->rsv_eppmode_fail);
			mca_log_info("get value in LDO_ON! eppmode %d rsv01DA = 0x%04x\n",
				     info->epp, info->rsv_eppmode_fail);
		}

		schedule_delayed_work(&info->update_wireless_thermal_work, 0);
		if (platform_class_wireless_get_tx_max_power(0, &info->tx_max_power))
			mca_log_info("get tx max power failed\n");

		if (info->epp) {
			strategy_wireless_icl_setting(info, true, 200);
			schedule_delayed_work(&info->drawload_work, 75);
		} else if (info->project_vendor == 5 || info->project_vendor == 2) {
			strategy_wireless_icl_setting(info, true, 250);
			schedule_delayed_work(&info->drawload_work, 75);
		} else {
			strategy_wireless_stepper_pmic_icl(info, 250, 750, 20);
		}
		break;
	case RX_INT_AUTHEN_FINISH:
		mca_log_err("RX_INT_AUTHEN_FINISH\n");
		platform_class_wireless_get_auth_value(0, &info->auth_value);
		platform_class_wireless_get_tx_uuid(0, info->tx_uuid);
		info->uuid |= get_unaligned_be32(info->tx_uuid);
		mca_log_err("uuid_value is 0x%08x\n", info->uuid);
		platform_class_wireless_get_tx_adapter(0, &info->tx_adapter);
		platform_class_wireless_get_tx_type(0, &info->tx_type);
		if (!info->auth_value) {
			mca_log_info("authen failed!\n");
			strategy_wireless_adapter_handle(info);
			schedule_delayed_work(&info->update_wireless_thermal_work, 0);
			info->fc_done = true;
			goto authen_done;
		}

		if (info->auth_value >= 4) {
			platform_class_wireless_get_debug_fod_type(0, &fod_type);
			if (fod_type) {
				platform_class_wireless_set_debug_fod_params(0);
			} else {
				platform_class_wireless_set_fod_params(0, info->auth_value);
				if (info->project_vendor == 5) {
					platform_class_wireless_set_cp_mode(0, 2);
					platform_class_wireless_set_fod_params(0, info->auth_value);
				}
			}
		}

		if (info->epp) {
			idx = strategy_wireless_get_compatible_info(info);
		} else {
			mca_log_info("bpp tx hw id: 0x%x, 0x%x\n", info->tx_uuid[0],
				     info->tx_uuid[1]);
			idx = -1;
		}

		if (info->tx_uuid[2] & 0x80)
			info->magnet_tx_flag = true;
		mca_log_info("uuid2: 0x%x, magnet_tx_flag: %d\n", info->tx_uuid[2],
			     info->magnet_tx_flag);

		if (idx != -1) {
			if (info->adapter_para[idx].para[3] && info->tx_adapter >= 9) {
				info->car_adapter = 1;
				strategy_wireless_report_uevent("POWER_SUPPLY_WLS_CAR_ADAPTER=%d",
								1);
			}
			if (info->adapter_para[idx].para[1])
				info->tx_adapter = 13;
			if (info->support_low_induct_offset && info->adapter_para[idx].para[7]) {
				info->low_inductance_offset = 1;
				strategy_wireless_report_uevent("POWER_SUPPLY_LOW_INDUCTANCE_OFFSET=%d",
								1);
			}
		}

		if (info->support_q_value && idx != -1 && info->online) {
			q_idx = strategy_wireless_get_q_index(info, idx);
			if (q_idx >= 0) {
				mca_log_info("send_tx_q_value_request\n");
				strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_Q_VALUE,
									  0);
			}
		}

		strategy_wireless_update_quick_charge_type(info);
		if (info->pre_tx_adapter != info->tx_adapter) {
			strategy_wireless_report_uevent("POWER_SUPPLY_TX_ADAPTER=%d",
							info->tx_adapter);
			mca_log_info("wireless update soc decimal work\n");
			strategy_class_fg_ops_get_soc_decimal(&soc_decimal, &soc_rate);
			strategy_wireless_report_uevent("POWER_SUPPLY_SOC_DECIMAL=%d", soc_decimal);
			strategy_wireless_report_uevent("POWER_SUPPLY_SOC_DECIMAL_RATE=%d",
							soc_rate);
			strategy_wireless_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=%d",
							info->quick_charge_type);
		}

		delay = msecs_to_jiffies((info->project_vendor == 4 ? 1000 : 500) *
					 max(info->trans_cnt, 1));
		if (info->tx_adapter < 14) {
			strategy_wireless_adapter_handle(info);
			if (info->tx_type == 5)
				strategy_wireless_stepper_pmic_icl(info, 750, 100, 100);
			schedule_delayed_work(&info->rx_fastcharge_work, delay);
		} else {
			schedule_delayed_work(&info->renegociation_work, delay);
		}
authen_done:
		if (info->camera_sts)
			schedule_delayed_work(&info->camera_sts_handle_work, 0);
		break;
	case RX_INT_RENEGO_DONE:
		mca_log_info("RX_INT_RENEGO_DONE\n");
		cancel_delayed_work_sync(&info->renegociation_work);
		strategy_wireless_rx_fastcharge_work(&info->rx_fastcharge_work.work);
		break;
	case RX_INT_RENEGO_FAIL:
		mca_log_info("RX_INT_RENEGO_FAIL\n");
		cancel_delayed_work_sync(&info->renegociation_work);
		schedule_delayed_work(&info->renegociation_work, 0);
		break;
	case RX_INT_FAST_CHARGE:
		mca_log_err("RX_INT_FAST_CHARGE\n");
		strategy_wireless_fc_int_handler(info);
		break;
	case RX_INT_TRANSPARENT_SUCCESS:
		mca_log_info("RX_INT_TRANSPARENT_SUCCESS\n");
		platform_class_wireless_receive_transparent_data(0, buf, sizeof(buf), &rlen);
		cancel_delayed_work_sync(&info->mutex_unlock_work);
		strategy_wireless_trans_unlock(info);
		l_len = rlen & 0xf;
		mca_log_info("h_len = %d, l_len = %d\n", (rlen >> 4) & 0xf, l_len);
		if (l_len == 1) {
			if (buf[0] == 0x05)
				strategy_wireless_help_fcc_change(info, buf[2]);
			else if (buf[0] == 0x28 && (buf[3] & 0x3c) != 0x3c)
				strategy_wireless_transparent_fail(info);
			else if (buf[0] == 0x28)
				strategy_wireless_transparent_success(info);
		} else if (l_len == 4 && buf[4] == 0x62) {
			info->tx_q = buf[5];
			mca_log_info("tx_q = %d\n", info->tx_q);
			idx = strategy_wireless_get_compatible_info(info);
			if (idx == -1)
				break;

			q_idx = strategy_wireless_get_q_index(info, idx);
			if (q_idx < 0)
				break;

			q2 = strategy_wireless_get_tx_q2(info, q_idx);
			if (!q2 || info->tx_q > (int)q2)
				break;

			strategy_wireless_qvalue_fcc_setting(info, true, 1000);
			strategy_wireless_qvalue_icl_setting(info, true, 400);
			mca_log_info("Q value is smaller than Q2, set power to 5W\n");
			params[0] = q2;
			params[1] = info->tx_q;
			mca_charge_mievent_report(MIEVENT_WLS_Q_VALUE, params, 2);
		}
		break;
	case RX_INT_TRANSPARENT_FAIL:
		mca_log_info("RX_INT_TRANSPARENT_FAIL\n");
		platform_class_wireless_receive_transparent_data(0, buf, sizeof(buf), &rlen);
		cancel_delayed_work_sync(&info->mutex_unlock_work);
		strategy_wireless_trans_unlock(info);
		mca_log_info("h_len = %d, l_len = %d\n", (rlen >> 4) & 0xf, rlen & 0xf);
		if (buf[0] == 0x28 && info->trans_state)
			strategy_wireless_transparent_fail(info);
		break;
	case RX_INT_OOB_GOOD:
		mca_log_info("RX_INT_OOB_GOOD\n");
		break;
	case RX_INT_RPP:
		mca_log_info("RX_INT_RPP\n");
		break;
	case RX_INT_OCP_OTP_ALARM:
		mca_log_info("RX_INT_OCP_OTP_ALARM\n");
		schedule_delayed_work(&info->rx_alarm_work, 125);
		break;
	case RX_INT_POWER_OFF:
		platform_class_wireless_get_poweroff_err_code(0, &err_code);
		mca_log_err("RX_INT_POWER_OFF, err_code:0x%02x\n", err_code);
		if (err_code == 5)
			mca_charge_mievent_report(MIEVENT_WLS_OCP, NULL, 0);
		else if (err_code == 4)
			mca_charge_mievent_report(MIEVENT_WLS_OVP, NULL, 0);
		else if (err_code == 3)
			mca_charge_mievent_report(MIEVENT_WLS_OTP, &info->rx_temp, 1);
		break;
	case RX_INT_ERR_CODE:
		platform_class_wireless_get_rx_err_code(0, &err_code, &dfx_code);
		mca_log_err("RX_INT_ERR_CODE, err_code:0x%02x, dfx_code:%d\n", err_code, dfx_code);
		if (dfx_code == MIEVENT_WLS_OCP)
			mca_charge_mievent_report(MIEVENT_WLS_OCP, NULL, 0);
		else if (dfx_code == MIEVENT_WLS_OVP)
			mca_charge_mievent_report(MIEVENT_WLS_OVP, NULL, 0);
		else if (dfx_code == MIEVENT_WLS_OTP)
			mca_charge_mievent_report(MIEVENT_WLS_OTP, &info->rx_temp, 1);
		break;
	default:
		break;
	}
}

static bool strategy_wireless_process_irq(struct basic_wireless_info *info)
{
	struct wls_irq_node *node, *tmp;

	if (list_empty(&info->irq_list))
		goto out;

	do {
		spin_lock(&info->irq_lock);
		list_for_each_entry_safe(node, tmp, &info->irq_list, list) {
			list_del(&node->list);
			spin_unlock(&info->irq_lock);
			mca_log_info("cur_node: data_flag: %d\n", node->flag);
			info->int_index = node->flag;
			strategy_wireless_chg_handler(info);
			info->int_index = 0;
			spin_lock(&info->irq_lock);
			kfree(node);
			info->irq_cnt--;
		}
		spin_unlock(&info->irq_lock);
	} while (!list_empty(&info->irq_list));

out:
	return !info->online;
}

static void strategy_wireless_process_irq_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							process_irq_work.work);

	while (info->online)
		wait_event_interruptible(info->wait_que_irq, strategy_wireless_process_irq(info));
}

static void strategy_wireless_switch_to_half_bridge(struct basic_wireless_info *info)
{
	int vout = 0, iout = 0, i;
	u8 brg_status = 0;

	if (!info->support_base_flip)
		return;

	platform_class_wireless_get_rx_brg_status(0, &brg_status);
	if (brg_status) {
		mca_log_err("bridge_sw no need switch, bridge is HALF\n");
		return;
	}

	info->bridge_sw_flag = true;
	platform_class_wireless_set_vout(0, 6000);
	strategy_wireless_bridge_icl_setting(info, true, 300);
	for (i = 0; i < 15; i++) {
		msleep(300);
		platform_class_wireless_get_vout(0, &vout);
		platform_class_wireless_get_iout(0, &iout);
		if (vout <= 6500 && iout <= 400) {
			platform_class_wireless_switch_bridge(0, 0);
			break;
		}
		mca_log_err("bridge_sw is waiting, rx_vout %d, rx_iout %d \n", vout, iout);
	}
	info->bridge_sw_flag = false;
	msleep(20);
	platform_class_wireless_get_rx_brg_status(0, &brg_status);
	strategy_wireless_bridge_icl_setting(info, false, 0);
	mca_log_err("bridge_sw switch bridge end, bridge state is %d\n", brg_status);
}

static void strategy_wireless_enable_fast_charge_mode(int quick_charge_status)
{
	if (quick_charge_status == 2)
		mca_log_err("strategy_wireless_re_enable_pmic_work should run, no ops\n");
	else if (strategy_class_fg_get_fastcharge())
		strategy_class_fg_set_fastcharge(0);
}

static void strategy_wireless_monitor_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							monitor_work.work);
	static int quick_charge_status = 3;
	static int last_quick_enable = -1;
	int suspend, chg_en, vterm, prev_status, fcc = 0, chg_status = 0;
	unsigned int interval;
	bool qc_enable;

	mca_log_info("wireless monitor work\n");
	qc_enable = info->online && strategy_wireless_get_qc_enable(info);
	mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_TRY_QUICK, qc_enable);
	if (last_quick_enable == qc_enable) {
		if (!qc_enable)
			strategy_wireless_switch_to_half_bridge(info);
	} else {
		last_quick_enable = qc_enable;
	}

	prev_status = quick_charge_status;
	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_STATE, &quick_charge_status);
	interval = (prev_status == 1 && quick_charge_status == 1) ? 5000 : 10000;
	if (quick_charge_status == 1)
		goto requeue;

	suspend = mca_get_effective_result(info->input_suspend_votable);
	chg_en = mca_get_effective_result(info->chg_en_votable);
	if (prev_status == 1) {
		info->pre_vout = 11000;
		mca_log_err("reset pre_vout to 11V\n");
	}

	if (mca_get_client_vote(info->chg_en_votable, "wls_qc_done")) {
		if (!suspend && info->chgr_stage != WLS_STAGE_FULL) {
			platform_class_buckchg_ops_get_chg_status(0, &chg_status);
			if (chg_en && chg_status == 7) {
				platform_class_buckchg_ops_set_chg(0, false);
				platform_class_buckchg_ops_set_chg(0, true);
				mca_log_err("recover wireless buck charging\n");
			}
		}
	} else {
		mca_log_err("wls qc done, disable PMIC for 90s\n");
		schedule_delayed_work(&info->re_enable_pmic_work, 22500);
	}

	strategy_wireless_enable_fast_charge_mode(quick_charge_status);
	if (info->chgr_stage == WLS_STAGE_FULL)
		strategy_wireless_sw_cv_stop(info);

	if (info->support_pmic_vacc)
		vterm = mca_get_client_vote(info->vterm_votable, "jeita");
	else
		vterm = mca_get_effective_result(info->vterm_votable);

	if (info->sw_cv_running) {
		if (!chg_en || info->vbat <= vterm - 20) {
			mca_log_err("vbat: %d, vterm: %d, chg_en: %d, stop sw_cv_work\n",
				    info->vbat, vterm, chg_en);
			strategy_wireless_sw_cv_stop(info);
		}
	} else if (info->chgr_stage != WLS_STAGE_FULL && vterm >= 4300 &&
		   info->vbat >= vterm - 10 && prev_status != 1) {
		mca_log_err("vbat: %d, vterm: %d, start sw_cv_work\n", info->vbat, vterm);
		info->sw_cv_running = true;
		mca_vote(info->fcc_votable, "sw_cv", false, 0);
		mca_queue_delayed_work(&info->buckchg_sw_cv_work, 500);
	}

requeue:
	schedule_delayed_work(&info->monitor_work, msecs_to_jiffies(interval));
	if (strategy_wireless_support_dynamic_cp() && quick_charge_status == 1 &&
	    info->forward_charger_mode == 4) {
		mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_CURR, &fcc);
		if (fcc <= (int)info->dynamic_cp_4to2_threshold) {
			info->dynamic_cp_state = 2;
			mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_DYNAMIC_CP_SWITCH, 0);
			strategy_wireless_dynamic_cp_fcc_setting(info, true,
								 info->dynamic_cp_2_1_max_fcc);
		}
	}
}

static int strategy_wireless_find_voter(struct basic_wireless_info *info)
{
	info->fcc_votable = mca_find_votable("buck_charge_curr");
	if (!info->fcc_votable)
		goto err;
	info->chg_en_votable = mca_find_votable("chg_enable");
	if (!info->chg_en_votable)
		goto err;
	info->vterm_votable = mca_find_votable("term_volt");
	if (!info->vterm_votable)
		goto err;
	info->iterm_votable = mca_find_votable("term_curr");
	if (!info->iterm_votable)
		goto err;
	info->sys_input_suspend_votable = mca_find_votable("input_suspend");
	if (!info->sys_input_suspend_votable)
		goto err;

	return 0;

err:
	mca_log_err("find voter fail, wait for it\n");
	return -1;
}

static void strategy_wireless_find_voter_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							find_voter_work.work);

	if (strategy_wireless_find_voter(info)) {
		mca_log_err("find voter fail\n");
		schedule_delayed_work(&info->find_voter_work, 125);
	}
}

static void strategy_wireless_renegociation_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							renegociation_work.work);

	switch (info->tx_adapter) {
	case 12 ... 13:
		platform_class_wireless_do_renego(0, 20);
		break;
	case 14:
		if (info->project_vendor == 4 && info->uuid == UUID_GL_TX)
			platform_class_wireless_do_renego(0, 25);
		else
			platform_class_wireless_do_renego(0, 20);
		break;
	case 15 ... 16:
		platform_class_wireless_do_renego(0, 25);
		break;
	default:
		break;
	}

	if (info->renego_cnt <= 2) {
		schedule_delayed_work(&info->renegociation_work, 375);
		info->renego_cnt++;
	}
	mca_log_info("wireless renegociation work\n");
}

static void strategy_wireless_drawload_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							drawload_work.work);
	int iwls = 0, iout = 0, vout = 0, chg_status = 0;
	int i, j;

	platform_class_buckchg_ops_get_chg_status(0, &chg_status);
	for (i = 0; i < 51; i++) {
		platform_class_buckchg_ops_get_wls_curr(0, &iwls);
		platform_class_wireless_get_vout(0, &vout);
		platform_class_wireless_get_iout(0, &iout);
		platform_class_buckchg_ops_get_chg_status(0, &chg_status);
		mca_log_info("BPP drawload, iwls:%d, chgr_sts:%d, iout:%d, vout:%d\n", iwls,
			     chg_status, iout, vout);
		if (chg_status == 3 || chg_status == 4)
			break;
		for (j = 0; j < 5; j++) {
			if (!info->online)
				return;
			usleep_range(9900, 11000);
		}
	}

	msleep(100);
	if (info->epp)
		strategy_wireless_stepper_pmic_icl(info, 200, info->tx_max_power == 15 ? 1300 : 800,
						   20);
	else
		strategy_wireless_stepper_pmic_icl(info, 250, 750, 20);
	mca_log_info("wireless drawload work\n");
}

static void strategy_wireless_rx_alarm_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							rx_alarm_work.work);
	int iout = 0, fcc = 0, qc_state = 3, max_iout, otp_th, recover_th;
	bool ocp, otp;

	platform_class_wireless_get_iout(0, &iout);
	max_iout = info->rx_max_iout[info->forward_charger_mode == 2 ? 0 : 1];
	platform_class_wireless_get_temp(0, &info->rx_temp);
	otp_th = info->project_vendor == 4 ? 89 : 83;
	recover_th = info->project_vendor == 4 ? 81 : 75;
	ocp = iout >= max_iout;
	otp = info->rx_temp > otp_th;
	mca_log_info("ocp_otp alarm ocp_flag:%d otp_flag:%d\n", ocp, otp);
	if (!ocp && !otp && info->rx_temp < recover_th) {
		strategy_wireless_otp_fcc_setting(info, false, 0);
		return;
	}

	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_STATE, &qc_state);
	if (qc_state == 1)
		mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_CURR, &fcc);
	else
		fcc = mca_get_effective_result(info->fcc_votable);

	if (ocp && fcc - 100 >= 1)
		strategy_wireless_fcc_setting(info, true, fcc - 100);
	if (otp && fcc - 500 >= 1)
		strategy_wireless_otp_fcc_setting(info, true, fcc - 500);

	schedule_delayed_work(&info->rx_alarm_work, 1000);
}

static void strategy_wireless_max_power_control_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							max_power_control_work.work);
	int idx = strategy_wireless_get_compatible_info(info);
	int fcc;

	if (!info->online || info->tx_adapter < 14)
		return;

	if (info->tx_adapter != 14 && info->project_vendor == 5) {
		if (idx == -1 || !info->adapter_para[idx].para[0])
			return;
		fcc = 9000;
		mca_log_info("max_power_control\n");
	} else if (info->project_vendor == 4 || info->project_vendor == 1) {
		fcc = 8000;
		mca_log_info("max_power_control\n");
	} else {
		return;
	}

	strategy_wireless_fcc_setting(info, true, fcc);
}

static void strategy_wireless_fw_state_work(struct work_struct *work)
{
	mca_log_info("wireless fw_state work\n");
	mca_wireless_rev_set_firmware_state(1);
	strategy_wireless_report_uevent("POWER_SUPPLY_WLS_FW_STATE=%d", 1);
}

static void strategy_wireless_set_vdd_flag_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							set_vdd_flag_work.work);

	if (platform_class_buckchg_ops_set_wls_vdd_flag(0, info->vdd_enabled)) {
		mca_log_err("set wireless vdd boost fail, retry\n");
		schedule_delayed_work(&info->set_vdd_flag_work, 125);
	}
}

static void strategy_wireless_soc_limit_stepper_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							soc_limit_stepper_work.work);

	strategy_wireless_process_soc_limit_change(info->soc_limit_sts, info);
}

static void strategy_wireless_update_wireless_thermal_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							update_wireless_thermal_work.work);

	if (info->online)
		mca_strategy_func_process(STRATEGY_THERMAL, 14, 0);
}

static void strategy_wireless_mutex_unlock_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							mutex_unlock_work.work);

	strategy_wireless_trans_unlock(info);
}

static void strategy_wireless_buckchg_sw_cv_workfunc(struct work_struct *work)
{
	static const struct {
		int curr;
		int delta;
	} sw_cv_volt_delta_map[] = { { 1000, 5 }, { 0, 2 } };
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							buckchg_sw_cv_work.work);
	int vterm, iterm, fcc, ibat, ibat_ma, i, fv = 0, delta = 5;
	unsigned int interval;

	vterm = mca_get_effective_result(info->vterm_votable);
	iterm = mca_get_effective_result(info->iterm_votable);
	fcc = mca_get_effective_result(info->fcc_votable);
	if (info->support_pmic_vacc) {
		vterm = mca_get_client_vote(info->vterm_votable, "jeita");
		interval = 500;
	} else {
		interval = 5000;
	}

	strategy_class_fg_ops_get_voltage(&info->vbat);
	strategy_class_fg_ops_get_current(&info->ibat);
	ibat = -info->ibat;
	ibat_ma = ibat / 1000;
	mca_log_info("vbat: %d, ibat: %d, vterm: %d, iterm: %d, fcc: %d\n", info->vbat, ibat_ma,
		     vterm, iterm, fcc);

	for (i = 0; i < ARRAY_SIZE(sw_cv_volt_delta_map); i++) {
		if (ibat_ma > sw_cv_volt_delta_map[i].curr) {
			delta = sw_cv_volt_delta_map[i].delta;
			break;
		}
	}

	if (!info->support_pmic_vacc) {
		if (info->vbat >= vterm - delta) {
			if (ibat_ma - 50 > iterm) {
				if (fcc - ibat_ma < 100)
					mca_vote(info->fcc_votable, "sw_cv", true, fcc - 50);
				else
					mca_vote(info->fcc_votable, "sw_cv", true,
						 50 * (ibat / 50000));
			}
			interval = 2000;
		} else {
			interval = 5000;
		}
	}

	if (info->vbat >= vterm - 1) {
		if (info->support_pmic_vacc) {
			platform_class_buckchg_ops_get_term_volt(0, &fv);
			vterm = fv;
		} else {
			fv = vterm;
		}
		mca_log_err("WARNING: batt ov, reduce fv. set_vterm_val:%d\n", vterm);
		platform_class_buckchg_ops_set_term_volt(0, fv + info->pmic_fv_compensation - 5);
	}

	mca_queue_delayed_work(&info->buckchg_sw_cv_work, msecs_to_jiffies(interval));
}

static void strategy_wireless_re_enable_pmic_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							re_enable_pmic_work.work);

	mca_log_err("30s after wls qc done, re enable pmic\n");
	strategy_class_fg_set_fastcharge(0);
	mca_vote(info->chg_en_votable, "wls_qc_done", false, 0);
}

static void strategy_wireless_step_freq(struct basic_wireless_info *info, int freq, int target)
{
	while (freq - 4 > target) {
		freq -= 4;
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FIXED_FREQ, freq);
	}
	while (freq + 4 < target) {
		freq += 4;
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FIXED_FREQ, freq);
	}
	strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FIXED_FREQ, target);
}

static void strategy_wireless_camera_sts_handle_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							camera_sts_handle_work.work);
	static int old_freq;
	struct mca_votable *votable;
	int i, target, freq = 0;

	votable = mca_find_votable("wls_quick_chg_disable");
	if (!info->online) {
		mca_log_err("offline, no ops\n");
		return;
	}

	if (!info->fc_done) {
		mca_log_err("fc not done, check later\n");
		schedule_delayed_work(&info->camera_sts_handle_work, 375);
		return;
	}

	for (i = 0; i < ARRAY_SIZE(info->camera_tx_uuid); i++) {
		if (info->uuid == info->camera_tx_uuid[i])
			break;
	}
	if (i == ARRAY_SIZE(info->camera_tx_uuid)) {
		mca_log_err("not camera affected tx, no ops\n");
		return;
	}

	if (!votable) {
		mca_log_err("qcchg_disable_voter not found!\n");
		return;
	}

	if (info->camera_sts) {
		if (info->camera_freq_fixed)
			goto check;
		target = info->camera_target_freq[i];
		mca_log_err("camera on, fix wls freq to: %d\n", target);
		mca_vote(votable, "camera_sts", true, 1);
		platform_class_wireless_get_detected_freq(0, &freq);
		old_freq = freq;
		strategy_wireless_step_freq(info, freq, target);
		info->camera_freq_fixed = true;
	} else {
		if (!info->camera_freq_fixed)
			goto check;
		mca_log_err("camera off, restore wls freq to: %d\n", old_freq);
		platform_class_wireless_get_detected_freq(0, &freq);
		strategy_wireless_step_freq(info, freq, old_freq);
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_FIXED_FREQ, 0xff);
		mca_vote(votable, "camera_sts", false, 0);
		info->camera_freq_fixed = false;
	}

check:
	if (info->camera_sts != info->camera_freq_fixed)
		schedule_delayed_work(&info->camera_sts_handle_work, 0);
}

static void strategy_wireless_icl_step_workfunc(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							icl_step_work.work);
	int cur = 0, target;

	platform_class_buckchg_ops_get_wls_input_curr_lmt(0, &cur);
	mca_log_info("last_icl_limit %d -> target_current %d\n", cur, info->wls_icl);
	target = info->wls_icl;
	if (target / (int)info->pmic_volt_accu == cur / (int)info->pmic_volt_accu) {
		info->icl_stepping = false;
		return;
	}

	if (abs(target - cur) > 200)
		target = target < cur ? cur - 200 : cur + 200;
	platform_class_buckchg_ops_set_wls_input_curr_lmt(0, target);
	info->icl_stepping = true;
	schedule_delayed_work(&info->icl_step_work, 50);
}

static void strategy_wireless_delay_report_hall_work(struct work_struct *work)
{
	bool flag = false;

	platform_class_wireless_get_magnetic_case_flag(0, &flag);
	if (flag)
		mca_charge_mievent_report(MIEVENT_WLS_HALL, NULL, 0);
	else
		mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_WLS_HALL);
	strategy_wireless_report_uevent("POWER_SUPPLY_WLS_HALL=%d", flag);
}

static void strategy_wireless_get_batt_chgr_status(struct basic_wireless_info *info)
{
	union power_supply_propval val = { 0 };
	int rc;

	info->batt_psy = power_supply_get_by_name("battery");
	if (!info->batt_psy) {
		mca_log_err("batt_psy is not find, return\n");
		return;
	}

	rc = power_supply_get_property(info->batt_psy, POWER_SUPPLY_PROP_STATUS, &val);
	if (rc < 0)
		mca_log_err("Couldn't read battery status, rc=%d\n", rc);
	info->batt_status = val.intval;
}

static void strategy_wireless_get_chgr_stage(struct basic_wireless_info *info)
{
	bool done = false;

	if (!info)
		return;

	strategy_class_fg_ops_get_charging_done(&done);
	switch (info->chgr_stage) {
	case WLS_STAGE_NORMAL:
		if (info->soc == 100) {
			info->chgr_stage = WLS_STAGE_TAPER;
			mca_log_info("change normal to taper mode\n");
		}
		break;
	case WLS_STAGE_TAPER:
		if (info->soc == 100) {
			if (info->batt_status == POWER_SUPPLY_STATUS_FULL) {
				info->chgr_stage = WLS_STAGE_FULL;
				mca_log_info("change taper to full mode\n");
			}
		} else if (info->soc <= 98) {
			info->chgr_stage = WLS_STAGE_NORMAL;
			mca_log_info("change full to normal mode\n");
		}
		break;
	case WLS_STAGE_FULL:
		if (!done && info->batt_status == POWER_SUPPLY_STATUS_CHARGING) {
			info->chgr_stage = WLS_STAGE_RECHARGE;
			mca_log_info("change full to recharge mode\n");
		}
		break;
	case WLS_STAGE_RECHARGE:
		if (info->batt_status == POWER_SUPPLY_STATUS_FULL) {
			info->chgr_stage = WLS_STAGE_FULL;
			mca_log_info("change recharge to full mode\n");
		}
		break;
	default:
		mca_log_info("error chgr stage!\n");
		break;
	}
}

static void strategy_wireless_get_charging_info(struct basic_wireless_info *info)
{
	int vout = 0, vrect = 0, iout = 0, iwls = 0, chg_status = 7, freq = 0;
	int icl, fcc, chg_en, qc_running = 0;
	u8 brg_status = 0;

	platform_class_wireless_get_vout(0, &vout);
	platform_class_wireless_get_vrect(0, &vrect);
	platform_class_wireless_get_iout(0, &iout);
	platform_class_buckchg_ops_get_wls_curr(0, &iwls);
	platform_class_buckchg_ops_get_chg_status(0, &chg_status);
	platform_class_wireless_get_rx_brg_status(0, &brg_status);
	platform_class_wireless_get_detected_freq(0, &freq);
	info->soc = strategy_class_fg_ops_get_soc();
	if (info->tx_adapter > 8 || (info->tx_adapter == 6 && info->magnet_tx_flag))
		strategy_wireless_add_trans_task_to_queue(info, WLS_TRANS_SOC, 0);

	strategy_wireless_get_batt_chgr_status(info);
	strategy_wireless_get_chgr_stage(info);
	strategy_class_fg_ops_get_voltage(&info->vbat);
	icl = mca_get_effective_result(info->icl_votable);
	fcc = mca_get_effective_result(info->fcc_votable);
	chg_en = mca_get_effective_result(info->chg_en_votable);
	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_RUNNING, &qc_running);
	if (info->epp && info->fc_success && !info->epp_fc_checked) {
		info->epp_fc_cnt++;
		if (qc_running) {
			info->epp_fc_checked = true;
		} else if (info->epp_fc_cnt >= 3) {
			info->epp_fc_checked = true;
			mca_log_info("after epp fastcharge, no enter quick_chg mode, set vout 11V\n");
			if (!info->magnet_tx_flag || !info->audio_phone_sts) {
				strategy_wireless_set_vout(info, 11000);
				info->pre_vout = 11000;
			}
		}
	}

	mca_log_err("wireless loop: vout:%d, vrect:%d, iout:%d, iwls:%d, vbat_cell_mv:%d, soc:%d, tx_adapter:%d, freq:%d\n",
		    vout, vrect, iout, iwls, info->vbat, info->soc, info->tx_adapter, freq);
	mca_log_err("wireless loop: icl:%d, buck_fcc:%d, chg_en:%d, charging_status:%d, pmic_status:%d, stage:%d, brg_status: %d\n",
		    icl, fcc, chg_en != 0, info->batt_status, chg_status, info->chgr_stage,
		    brg_status);
}

static int strategy_wireless_epp_iwls(struct basic_wireless_info *info)
{
	return info->tx_max_power == 15 ? 1300 : 850;
}

static void strategy_wireless_get_default_vout_iwls(struct basic_wireless_info *info)
{
	int vout, iwls;

	switch (info->tx_adapter) {
	case 5:
		vout = 6500;
		iwls = 750;
		break;
	case 6 ... 7:
		if (info->epp) {
			vout = 11000;
			iwls = strategy_wireless_epp_iwls(info);
		} else if (info->fc_success) {
			vout = 9000;
			iwls = info->tx_type == 5 ? 1600 : 1100;
		} else {
			vout = 6000;
			iwls = 750;
		}
		break;
	case 8:
		if (info->epp) {
			vout = 11000;
			iwls = strategy_wireless_epp_iwls(info);
		} else {
			vout = 6000;
			iwls = info->bpp_low_iwls ? 300 : 750;
		}
		break;
	case 9 ... 16:
		vout = 11000;
		iwls = info->fc_success ? 1300 : strategy_wireless_epp_iwls(info);
		break;
	default:
		if (info->epp) {
			vout = 11000;
			iwls = strategy_wireless_epp_iwls(info);
		} else {
			vout = 6000;
			iwls = 750;
		}
		break;
	}

	mca_log_info("default target vout: %u, target iwls: %u\n", vout, iwls);
	info->target_vout = vout;
	info->target_iwls = iwls;
}

static void strategy_wireless_get_fx_vout(struct basic_wireless_info *info, int *vout)
{
	struct wls_cmd_type *cmd = NULL;
	int i, adapter = info->tx_adapter;

	for (i = 0; i < WLS_CMD_TYPE_MAX; i++) {
		if (info->adapter_cmd == info->cmd_type[i].cmd) {
			cmd = &info->cmd_type[i];
			break;
		}
	}

	if (!cmd || !cmd->para || adapter < 0 || adapter >= cmd->rows ||
	    !cmd->para[adapter].vout)
		return;

	mca_log_info("fx target vout: %u\n", cmd->para[adapter].vout);
	*vout = cmd->para[adapter].vout;
}

static void strategy_wireless_get_phone_sts_vout_iwls(struct basic_wireless_info *info,
						      int *vout, int *iwls)
{
	int type;

	if (!info->audio_phone_sts || !info->fc_done || !info->support_hall)
		return;

	if (info->magnetic_case_flag &&
	    (info->auth_value < 4 || info->uuid == UUID_PHONE_TX))
		type = 1;
	else if (info->magnetic_case_flag && info->magnet_tx_flag)
		type = 0;
	else if (info->tx_type == 5)
		type = 2;
	else
		return;

	*vout = info->audio_phone_vol[type];
	*iwls = info->audio_phone_icl[type];
	mca_log_info("audio phone tx type: %d, vout: %d, iwls: %d\n", type, *vout, *iwls);
}

static void strategy_wireless_get_vout_by_power(struct basic_wireless_info *info, int *vout)
{
	int icl, fcc;

	if (info->uuid != UUID_CAR_TX1 && info->uuid != UUID_PHONE_TX &&
	    info->uuid != UUID_CAR_TX2 && info->uuid != UUID_MAGNET_TX)
		return;

	icl = mca_get_effective_result(info->icl_votable);
	fcc = mca_get_effective_result(info->fcc_votable);
	if (fcc >= 1000 && icl > 400)
		return;

	*vout = 6000;
	mca_log_info("magnetic tx/SU7 YU7 target vout by power: %u\n", *vout);
}

static void strategy_wireless_get_camera_sts_vout_iwls(struct basic_wireless_info *info,
						       int *vout, int *iwls)
{
	int i;

	if (!info->camera_sts || !info->fc_done)
		return;

	for (i = 0; i < ARRAY_SIZE(info->camera_tx_uuid); i++) {
		if (info->uuid == info->camera_tx_uuid[i]) {
			*vout = 5000;
			*iwls = 100;
			mca_log_info("camera sts: %d, vout: %d, iwls: %d\n", info->camera_sts,
				     *vout, *iwls);
			return;
		}
	}
}

static void strategy_wireless_get_target_vout_iwls(struct basic_wireless_info *info)
{
	int vout, iwls, qc_running = 0;

	strategy_wireless_get_default_vout_iwls(info);
	vout = info->target_vout;
	iwls = info->target_iwls;
	strategy_wireless_get_fx_vout(info, &vout);
	info->target_vout = min(vout, info->target_vout);
	strategy_wireless_get_phone_sts_vout_iwls(info, &vout, &iwls);
	info->target_vout = min(vout, info->target_vout);
	info->target_iwls = min(iwls, info->target_iwls);
	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_RUNNING, &qc_running);
	if (!qc_running)
		strategy_wireless_get_vout_by_power(info, &vout);
	info->target_vout = min(vout, info->target_vout);
	strategy_wireless_get_camera_sts_vout_iwls(info, &vout, &iwls);
	info->target_vout = min(vout, info->target_vout);
	info->target_iwls = min(iwls, info->target_iwls);
	mca_log_info("target vout: %u, target iwls: %u\n", info->target_vout, info->target_iwls);
}

static void strategy_wireless_epp_stage_limit(struct basic_wireless_info *info)
{
	if (info->chgr_stage == WLS_STAGE_FULL) {
		info->target_vout = 11000;
		info->target_iwls = 250;
		if (info->pre_iwls != 250)
			strategy_wireless_icl_setting(info, true, 250);
	}
	if (info->chgr_stage == WLS_STAGE_RECHARGE) {
		info->target_vout = 11000;
		info->target_iwls = 550;
		if (info->pre_iwls != 550)
			strategy_wireless_icl_setting(info, true, 550);
	}
}

/*
 * Leaving the 15V quick charge level, the receiver output is lowered in 1V steps so the
 * transmitter can follow before the 11V target is applied.
 */
static int strategy_wireless_ramp_down_vout(struct basic_wireless_info *info)
{
	int vout = 0;

	platform_class_wireless_get_vout(0, &vout);
	if (vout > 11000) {
		do {
			vout -= 1000;
			strategy_wireless_set_vout(info, vout);
			msleep(200);
		} while (vout > 11000);
	}

	return vout;
}

static void strategy_wireless_epp_set_vout(struct basic_wireless_info *info, bool use_rx_vout)
{
	int vout;

	if (info->target_vout == 11000) {
		vout = strategy_wireless_ramp_down_vout(info);
		strategy_wireless_set_vout(info, use_rx_vout ? vout : info->target_vout);
		info->qc_enable = false;
	} else if (info->target_vout == 15000) {
		strategy_wireless_set_vout(info, 15000);
		info->qc_enable = true;
	}
	info->pre_vout = info->target_vout;
}

static void strategy_wireless_epp_plate_tx_work(struct basic_wireless_info *info)
{
	mca_log_info("enter epp plate tx work\n");
	strategy_wireless_epp_stage_limit(info);
	if (info->target_vout == info->pre_vout && info->target_iwls == info->pre_iwls)
		return;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("epp plate, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_epp_set_vout(info, false);
	}

	mca_log_info("epp plate, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
		     info->pre_iwls);
	strategy_wireless_icl_setting(info, true, info->target_iwls);
	info->pre_iwls = info->target_iwls;
}

static void strategy_wireless_epp_train_tx_work(struct basic_wireless_info *info)
{
	int temp = 0;

	strategy_class_fg_ops_get_temperature(&temp);
	mca_log_info("enter epp train tx work, BatteryTemperature=%d\n", temp);
	temp /= 10;
	if (temp >= 38) {
		info->target_vout = 11000;
		info->target_iwls = temp < 41 ? 700 : 500;
		info->fc_success = 0;
		strategy_wireless_fcc_setting(info, true, 1990);
	}

	strategy_wireless_epp_stage_limit(info);
	if (info->target_vout == info->pre_vout && info->target_iwls == info->pre_iwls)
		return;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("epp train, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_epp_set_vout(info, true);
	}

	mca_log_info("epp train, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
		     info->pre_iwls);
	strategy_wireless_icl_setting(info, true, info->target_iwls);
	info->pre_iwls = info->target_iwls;
}

static void strategy_wireless_epp_musical_box_work(struct basic_wireless_info *info)
{
	int temp = 0, fcc;

	strategy_class_fg_ops_get_temperature(&temp);
	mca_log_info("enter epp musical box work, BatteryTemperature=%d\n", temp);
	temp /= 10;
	if (temp >= 39) {
		info->fc_success = 0;
		info->target_vout = 11000;
		info->target_iwls = 850;
		fcc = temp <= 43 ? 1900 - 200 * (temp - 39) : 1000;
	} else if (temp == 38) {
		fcc = 2100;
	} else if (temp == 37) {
		fcc = 2300;
	} else if (temp == 36) {
		fcc = 2500;
	} else {
		fcc = 6000;
	}
	strategy_wireless_fcc_setting(info, true, fcc);

	strategy_wireless_epp_stage_limit(info);
	if (info->target_vout == info->pre_vout && info->target_iwls == info->pre_iwls)
		return;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("epp musical box, set new vout: %u, pre vout: %u\n",
			     info->target_vout, info->pre_vout);
		strategy_wireless_epp_set_vout(info, false);
	}

	mca_log_info("epp musical box, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
		     info->pre_iwls);
	strategy_wireless_icl_setting(info, true, info->target_iwls);
	info->pre_iwls = info->target_iwls;
}

static void strategy_wireless_epp_plus_work(struct basic_wireless_info *info)
{
	int qc_running = 0;

	mca_log_info("enter epp plus work\n");
	if (info->chgr_stage == WLS_STAGE_FULL) {
		info->target_vout = 6000;
		info->target_iwls = 300;
		if (info->pre_iwls != 300)
			strategy_wireless_icl_setting(info, true, 300);
	}
	if (info->chgr_stage == WLS_STAGE_RECHARGE) {
		info->target_iwls = 550;
		if (info->pre_iwls != 550)
			strategy_wireless_stepper_pmic_icl(info, info->pre_iwls, 550, 50);
	}

	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_RUNNING, &qc_running);
	if (info->target_vout != info->pre_vout && !qc_running) {
		mca_log_info("epp plus, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_set_vout(info, info->target_vout);
		msleep(200);
		info->pre_vout = info->target_vout;
	}

	if (info->target_iwls != info->pre_iwls) {
		mca_log_info("epp plus, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
			     info->pre_iwls);
		strategy_wireless_icl_setting(info, true, info->target_iwls);
		info->pre_iwls = info->target_iwls;
	}

	if (info->soc >= 70 && !info->soc_fcc_set) {
		info->soc_fcc_set = true;
		strategy_wireless_fcc_setting(info, true, info->soc_limit_fcc);
	}
}

static void strategy_wireless_epp_standard_work(struct basic_wireless_info *info)
{
	mca_log_info("enter standard epp work\n");
	if (info->chgr_stage == WLS_STAGE_FULL)
		info->target_iwls = 250;
	else if (info->chgr_stage == WLS_STAGE_RECHARGE)
		info->target_iwls = 550;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("standard epp, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_set_vout(info, info->target_vout);
		info->pre_vout = info->target_vout;
	}

	if (info->target_iwls != info->pre_iwls) {
		mca_log_info("standard epp, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
			     info->pre_iwls);
		strategy_wireless_stepper_pmic_icl(info, info->pre_iwls, info->target_iwls, 200);
		info->pre_iwls = info->target_iwls;
	}
}

static void strategy_wireless_bpp_standard_work(struct basic_wireless_info *info)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int temp = 0;

	mca_log_info("enter standard bpp work\n");
	if (hwid && hwid->platform_version == 3) {
		strategy_class_fg_ops_get_temperature(&temp);
		if (temp >= 310)
			info->target_iwls = 500;
	}

	if (info->target_iwls != info->pre_iwls) {
		mca_log_info("standard bpp, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
			     info->pre_iwls);
		strategy_wireless_icl_setting(info, true, info->target_iwls);
		info->pre_iwls = info->target_iwls;
	}
}

static void strategy_wireless_bpp_plus_work(struct basic_wireless_info *info)
{
	mca_log_info("enter bpp plus work\n");
	if (info->soc >= 95) {
		info->target_vout = 6000;
		info->target_iwls = 750;
	}
	if (info->chgr_stage == WLS_STAGE_FULL)
		info->target_iwls = 250;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("bpp plus, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_set_vout(info, info->target_vout);
		info->pre_vout = info->target_vout;
	}

	if (info->target_iwls != info->pre_iwls) {
		mca_log_info("bpp plus, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
			     info->pre_iwls);
		strategy_wireless_icl_setting(info, true, info->target_iwls);
		info->pre_iwls = info->target_iwls;
	}
}

static void strategy_wireless_qc2_adapter_work(struct basic_wireless_info *info)
{
	mca_log_info("enter qc2 adapter work\n");
	if (info->soc >= 95)
		info->target_iwls = info->soc > 98 ? 420 : 500;
	if (info->chgr_stage == WLS_STAGE_FULL)
		info->target_iwls = 200;

	if (info->target_vout != info->pre_vout) {
		mca_log_info("qc2 adapter, set new vout: %u, pre vout: %u\n", info->target_vout,
			     info->pre_vout);
		strategy_wireless_set_vout(info, info->target_vout);
		info->pre_vout = info->target_vout;
	}

	if (info->target_iwls != info->pre_iwls) {
		mca_log_info("qc2 adapter, set new iwls: %u, pre iwls: %u\n", info->target_iwls,
			     info->pre_iwls);
		strategy_wireless_icl_setting(info, true, info->target_iwls);
		info->pre_iwls = info->target_iwls;
	}
}

static void strategy_wireless_loop_work(struct work_struct *work)
{
	struct basic_wireless_info *info = container_of(work, struct basic_wireless_info,
							loop_work.work);
	int iout = 0, qc_running = 0, rx_vout = 0, fcc, idx;

	mca_log_info("wireless loop work\n");
	strategy_wireless_get_charging_info(info);
	mca_strategy_func_get_status(STRATEGY_WLS_QUICK, WLS_QSTS_RUNNING, &qc_running);
	if (qc_running) {
		strategy_wireless_soc_icl_setting(info, false, 0);
	} else {
		platform_class_wireless_get_iout(0, &iout);
		strategy_wireless_soc_icl_setting(info, true, iout + 250);
	}

	platform_class_wireless_get_vout(0, &rx_vout);
	fcc = mca_get_effective_result(info->fcc_votable);
	if (info->thermal_phone_flag)
		mca_vote(info->icl_votable, "thermal_phone", true,
			 info->vbat * (fcc + 500) / rx_vout);
	else
		mca_vote(info->icl_votable, "thermal_phone", false, 0);

	idx = strategy_wireless_get_compatible_info(info);
	strategy_wireless_get_target_vout_iwls(info);
	if (idx != -1 && info->tx_adapter >= 9 && info->adapter_para[idx].para[2]) {
		strategy_wireless_epp_plate_tx_work(info);
		goto out;
	}
	if (idx != -1 && info->tx_adapter >= 9 && info->adapter_para[idx].para[4]) {
		strategy_wireless_epp_train_tx_work(info);
		goto out;
	}

	switch (info->tx_adapter) {
	case 5:
		strategy_wireless_qc2_adapter_work(info);
		break;
	case 6 ... 7:
		if (info->epp)
			strategy_wireless_epp_standard_work(info);
		else
			strategy_wireless_bpp_plus_work(info);
		break;
	case 8:
		if (info->epp)
			strategy_wireless_epp_standard_work(info);
		else
			strategy_wireless_bpp_standard_work(info);
		break;
	case 9 ... 12:
	case 14 ... 16:
		strategy_wireless_epp_plus_work(info);
		break;
	case 13:
		strategy_wireless_epp_musical_box_work(info);
		break;
	default:
		break;
	}

out:
	schedule_delayed_work(&info->loop_work, 2500);
}

static void strategy_wireless_power_good_on(struct basic_wireless_info *info)
{
	int present = 0, ret;
	u8 fw_update = 0;

	mca_log_err("wireless power_good_on\n");
	msleep(50);
	if (platform_class_wireless_check_i2c_is_ok(0)) {
		mca_log_err("check rx i2c error, retry\n");
		ret = platform_class_wireless_check_i2c_is_ok(0);
		platform_class_wireless_is_present(0, &present);
		if (ret && present) {
			mca_charge_mievent_report(MIEVENT_WLS_I2C_ERR, NULL, 0);
			mca_log_err("wireless Rx I2c check fail\n");
		}
	}

	platform_class_loadsw_set_lowpower_mode(0, false);
	platform_class_wireless_get_project_vendor(0, &info->project_vendor);
	platform_class_cp_get_chip_vendor(0, &info->cp_vendor);
	if (info->cp_vendor == 1)
		platform_class_cp_enable_ovpgate_with_check(0, 2, false);
	platform_class_wireless_get_magnetic_case_flag(0, &info->magnetic_case_flag);
	info->wls_flag = 0;
	mca_vote(info->chg_en_votable, "online", true, 1);
	mca_vote(info->fcc_votable, "volt_thermal_limit", false, 0);
	info->icl_direct = true;
	strategy_wireless_icl_setting(info, true, 0);
	info->icl_direct = false;
	schedule_delayed_work(&info->monitor_work, 38);
	schedule_delayed_work(&info->process_irq_work, 0);
	schedule_delayed_work(&info->trans_data_work, 0);
	cancel_delayed_work_sync(&info->renegociation_work);
	if (!mca_get_effective_result(info->input_suspend_votable))
		platform_class_buckchg_ops_set_wls_hiz(0, false);

	info->tx_adapter = 1;
	strategy_wireless_report_uevent("POWER_SUPPLY_TX_ADAPTER=%d", 1);
	info->soc = strategy_class_fg_ops_get_soc();
	if (info->soc >= 70) {
		info->soc_fcc_set = true;
		strategy_wireless_soc_fcc_setting(info, true, info->soc_limit_fcc);
	}

	platform_class_wireless_check_fw_update(0, &fw_update);
	if (fw_update == 1) {
		schedule_delayed_work(&info->fw_state_work, 2500);
		return;
	}

	mca_wireless_rev_set_firmware_state(0);
	strategy_wireless_report_uevent("POWER_SUPPLY_WLS_FW_STATE=%d", 0);
}

static void strategy_wireless_reset_charge_para(struct basic_wireless_info *info)
{
	int usb_online = 0;

	mca_log_info("stop charging\n");
	info->sw_cv_running = false;
	memset(&info->charge_sts, 0, sizeof(info->charge_sts));
	memset(&info->sysfs_sts, 0, sizeof(info->sysfs_sts));
	mca_strategy_func_get_status(0, 0, &usb_online);
	mca_log_info("usb_online=%d\n", usb_online);
	if (!usb_online) {
		mca_vote(info->chg_en_votable, "online", true, 0);
		mca_vote(info->fcc_votable, "volt_thermal_limit", true, 100);
		mca_vote(info->chg_en_votable, "vbat_ovp", false, 1);
	}
}

static void strategy_wireless_power_good_off(struct basic_wireless_info *info)
{
	struct mca_votable *votable;

	mca_log_err("wireless power_good_off\n");
	strategy_wireless_sw_cv_stop(info);
	info->trans_busy = false;
	wake_up_interruptible(&info->wait_que);
	wake_up_interruptible(&info->wait_que_irq);
	cancel_delayed_work_sync(&info->trans_data_work);
	cancel_delayed_work_sync(&info->process_irq_work);
	cancel_delayed_work_sync(&info->max_power_control_work);
	cancel_delayed_work_sync(&info->monitor_work);
	cancel_delayed_work_sync(&info->update_wireless_thermal_work);
	cancel_delayed_work_sync(&info->rx_fastcharge_work);
	cancel_delayed_work_sync(&info->rx_alarm_work);
	cancel_delayed_work_sync(&info->loop_work);
	cancel_delayed_work_sync(&info->renegociation_work);
	cancel_delayed_work_sync(&info->drawload_work);
	cancel_delayed_work_sync(&info->icl_step_work);
	platform_class_loadsw_set_lowpower_mode(0, true);
	if (info->cp_vendor == 1)
		platform_class_cp_enable_ovpgate_with_check(0, 2, true);
	platform_class_buckchg_ops_set_wls_hiz(0, true);
	platform_class_buckchg_ops_set_aicl_enable(0, true);
	strategy_wireless_enable_vdd(info, false);
	strategy_wireless_report_uevent("POWER_SUPPLY_WLS_CAR_ADAPTER=%d", 0);
	strategy_wireless_report_uevent("POWER_SUPPLY_LOW_INDUCTANCE_OFFSET=%d", 0);
	mca_vote(info->sw_thermal_ich_votable, "wireless_thermal", false, 0);
	strategy_wireless_icl_setting(info, false, 0);
	strategy_wireless_fcc_setting(info, false, 0);
	strategy_wireless_otp_fcc_setting(info, false, 0);
	strategy_wireless_soc_fcc_setting(info, false, 0);
	strategy_wireless_soc_icl_setting(info, false, 0);
	strategy_wireless_dynamic_cp_fcc_setting(info, false, 0);
	strategy_wireless_67w_fcc_setting(info, false, 0);
	strategy_wireless_67w_icl_setting(info, false, 0);
	strategy_wireless_qvalue_fcc_setting(info, false, 0);
	strategy_wireless_qvalue_icl_setting(info, false, 0);
	strategy_class_fg_set_fastcharge(0);
	strategy_wireless_reset_charge_para(info);
	mca_vote(info->icl_votable, "thermal_phone", false, 0);
	mca_vote(info->chg_en_votable, "wls_qc_done", false, 0);
	votable = mca_find_votable("wls_quick_chg_disable");
	if (votable)
		mca_vote(votable, "basic_wls_set", false, 0);
}

static void strategy_wireless_process_battery_health_change(struct basic_wireless_info *info)
{
	union power_supply_propval val = { 0 };

	info->batt_psy = power_supply_get_by_name("battery");
	if (!info->batt_psy) {
		mca_log_err("batt_psy is not find, return\n");
		return;
	}

	power_supply_get_property(info->batt_psy, POWER_SUPPLY_PROP_HEALTH, &val);
	if (val.intval == POWER_SUPPLY_HEALTH_OVERHEAT) {
		info->batt_overheat = 1;
	} else if (val.intval == POWER_SUPPLY_HEALTH_COLD) {
		info->batt_cold = 1;
	} else {
		info->batt_overheat = 0;
		info->batt_cold = 0;
	}

	if (info->online) {
		strategy_wireless_update_quick_charge_type(info);
		strategy_wireless_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=%d",
						info->quick_charge_type);
	}
}

static void strategy_wireless_process_batt_btb_change(struct basic_wireless_info *info,
						      int value)
{
	mca_log_info("value: %d\n", value);
	if (value) {
		mca_vote(info->fcc_votable, "batt_miss", true, 500);
		mca_vote(info->vterm_votable, "batt_miss", true, 4200);
	} else {
		mca_vote(info->fcc_votable, "batt_miss", false, 100);
		mca_vote(info->vterm_votable, "batt_miss", false, 4400);
	}
}

static void strategy_wireless_process_pmic_init_done(struct basic_wireless_info *info)
{
	mca_log_info("deal with pmic_init_done\n");
	mca_rerun_election(info->icl_votable);
}

static int strategy_wireless_process_event(int event, int value, void *data)
{
	struct basic_wireless_info *info = data;
	struct mca_votable *votable;
	int chg_status = 0;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);
	switch (event) {
	case WLS_EV_WLS_ONLINE:
	case WLS_EV_WLS_CONNECT:
		votable = mca_find_votable("wls_quick_chg_disable");
		if (votable)
			mca_vote(votable, "basic_wls_set", true, value == 0);
		if (info->support_pmic_vacc)
			platform_class_buckchg_ops_set_en_batt_diffsense(0, value);
		if (info->online == value)
			break;
		info->online = value;
		if (value)
			strategy_wireless_power_good_on(info);
		else
			strategy_wireless_power_good_off(info);
		break;
	case WLS_EV_IRQ:
		strategy_wireless_split_irq_index(info, value);
		break;
	case WLS_EV_THERMAL_PHONE:
		mca_log_info("thermal_phone_flag: %d\n", value);
		info->thermal_phone_flag = value;
		break;
	case WLS_EV_BATT_HEALTH:
		mca_log_info("battery health change\n");
		strategy_wireless_process_battery_health_change(info);
		break;
	case WLS_EV_BATT_BTB:
		strategy_wireless_process_batt_btb_change(info, value);
		break;
	case WLS_EV_BATT_AUTH:
		mca_log_info("receive batt_auth event, value %d\n", value);
		mca_vote(info->fcc_votable, "batt_auth", false, 0);
		if (info->online)
			mod_delayed_work(system_wq, &info->monitor_work, 0);
		break;
	case WLS_EV_BATT_EMERG:
		mca_vote(info->fcc_votable, "batt_emerg", true, 500);
		break;
	case WLS_EV_PMIC_INIT_DONE:
		strategy_wireless_process_pmic_init_done(info);
		break;
	case WLS_EV_VBAT_OVP:
		if (value)
			mca_vote(info->chg_en_votable, "vbat_ovp", true, 0);
		else
			mca_vote(info->chg_en_votable, "vbat_ovp", false, 1);
		break;
	case WLS_EV_ADSP_CRASH:
		mca_log_info("adsp crash, stop charging\n");
		break;
	case WLS_EV_ADSP_RESTORE:
		mca_log_info("adsp restore, enable charging\n");
		if (info->online) {
			if (strategy_wireless_get_qc_enable(info) &&
			    info->otg_boost_src == info->wls_vdd_src)
				strategy_wireless_enable_vdd(info, true);
			break;
		}
		info->vdd_enabled = false;
		if (platform_class_buckchg_ops_set_wls_vdd_flag(0, false)) {
			mca_log_err("set wireless vdd boost fail, retry\n");
			schedule_delayed_work(&info->set_vdd_flag_work, 125);
		}
		break;
	case WLS_EV_MAGNETIC_CASE:
		mca_log_info("magnetic case status : %d\n", value);
		mca_mod_delayed_work(&info->delay_report_hall_work, 250);
		break;
	case WLS_EV_REVCHG_CP_CLOSED:
		mca_log_info("wls revchg cp closed\n");
		if (mca_get_effective_result(info->input_suspend_votable) ||
		    info->chgr_stage == WLS_STAGE_FULL)
			break;
		platform_class_buckchg_ops_get_chg_status(0, &chg_status);
		if (!mca_get_effective_result(info->chg_en_votable) || chg_status != 7)
			break;
		platform_class_buckchg_ops_set_chg(0, false);
		platform_class_buckchg_ops_set_chg(0, true);
		mca_log_err("recover wireless buck charging\n");
		break;
	default:
		break;
	}

	return 0;
}

static int strategy_wireless_get_status(int status, void *value, void *data)
{
	struct basic_wireless_info *info = data;
	int *val = value;

	if (!val || !info)
		return -1;

	switch (status) {
	case 0:
		platform_class_wireless_is_present(0, val);
		return 0;
	case 1:
		*val = info->probe_done;
		break;
	case 3:
		*val = info->online ? strategy_wireless_get_qc_enable(info) : 0;
		break;
	case 4:
		*val = info->quick_charge_type;
		break;
	case 7:
		*val = info->wls_flag;
		break;
	case 8:
		*val = (info->online && info->magnet_tx_flag) ? info->magnetic_case_flag : 0;
		break;
	case 9:
		*val = info->quick_charge_power;
		break;
	default:
		return -1;
	}

	return 0;
}

static void strategy_wireless_debug_process_data(struct basic_wireless_info *info,
						 const char *buf)
{
	int args[WLS_DEBUG_ARGS_MAX] = { 0 };
	char *data, *str, *token;
	size_t len = strlen(buf) + 1;
	u8 cnt = 0;

	data = kmalloc(len, GFP_KERNEL);
	if (!data) {
		mca_log_err("malloc failed\n");
		return;
	}

	mca_log_info("buf length is %d\n", (int)strlen(buf));
	memcpy(data, buf, len);
	str = data;
	token = strsep(&str, " ");
	while (token && cnt < WLS_DEBUG_ARGS_MAX) {
		if (kstrtoint(token, 10, &args[cnt]))
			goto out;
		mca_log_info("args[%d]: %d\n", cnt, args[cnt]);
		cnt++;
		token = strsep(&str, " ");
	}

	switch (args[0]) {
	case 1:
		mca_log_info("wls debug set fcc\n");
		info->debug_fcc = args[1];
		if (args[1] == WLS_DEBUG_OFF)
			mca_vote_override(info->fcc_votable, "wls_debug", false, 0);
		else
			mca_vote_override(info->fcc_votable, "wls_debug", true, args[1]);
		mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_DEBUG_FCC, info->debug_fcc);
		break;
	case 2:
		mca_log_info("wls debug set icl\n");
		if (args[1] == WLS_DEBUG_OFF)
			mca_vote_override(info->icl_votable, "wls_debug", false, 0);
		else
			mca_vote_override(info->icl_votable, "wls_debug", true, args[1]);
		break;
	case 3:
		mca_log_info("wls debug set one epp fod\n");
		if (cnt == 4)
			platform_class_wireless_set_debug_fod(0, args, 4);
		break;
	case 4:
		mca_log_info("wls debug set all epp fod\n");
		if (cnt == 25)
			platform_class_wireless_set_debug_fod(0, args, 25);
		break;
	case 5:
		mca_log_info("wls debug set all fod\n");
		if (!(cnt & 1) && cnt >= 12)
			platform_class_wireless_set_debug_fod(0, args, cnt);
		break;
	case 6:
		mca_log_info("wls debug set vout\n");
		if (args[1] < 1 || args[1] > 18000)
			mca_log_info("wls debug set error vout\n");
		else if (platform_class_wireless_set_vout(0, args[1]) < 0)
			mca_log_info("wls debug set adapter voltage failed!!!\n");
		break;
	default:
		break;
	}

out:
	kfree(data);
}

static ssize_t strategy_wireless_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf);
static ssize_t strategy_wireless_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count);

static struct mca_sysfs_attr_info strategy_wireless_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_DEBUG, wls_debug),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_CAR_ADAPTER, wls_car_adapter),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_FC_FLAG, wls_fc_flag),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_LOW_INDUCTANCE_OFFSET,
			  low_inductance_offset),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_RX_SLEEP, set_rx_sleep),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_AUDIO_PHONE_STS,
			  audio_phone_sts),
	mca_sysfs_attr_rw(strategy_wireless_sysfs, 0664, WLS_SYSFS_CAMERA_STS, camera_sts),
};

static struct attribute *strategy_wireless_sysfs_attrs[WLS_SYSFS_MAX + 1];

static const struct attribute_group strategy_wireless_sysfs_attr_group = {
	.attrs = strategy_wireless_sysfs_attrs,
};

static ssize_t strategy_wireless_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf)
{
	struct basic_wireless_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int vout = 0, vrect = 0, iout = 0;
	ssize_t count = 0;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_wireless_sysfs_field_tbl,
					  ARRAY_SIZE(strategy_wireless_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case WLS_SYSFS_DEBUG:
		platform_class_wireless_get_vout(0, &vout);
		platform_class_wireless_get_vrect(0, &vrect);
		platform_class_wireless_get_iout(0, &iout);
		count = snprintf(buf, PAGE_SIZE, "vout=%d, vrect=%d, iout=%d\n", vout, vrect, iout);
		break;
	case WLS_SYSFS_CAR_ADAPTER:
		count = snprintf(buf, PAGE_SIZE, "%d\n", info->car_adapter);
		break;
	case WLS_SYSFS_FC_FLAG:
		count = snprintf(buf, PAGE_SIZE, "%d\n", info->fc_flag);
		break;
	case WLS_SYSFS_LOW_INDUCTANCE_OFFSET:
		count = snprintf(buf, PAGE_SIZE, "%d\n", info->low_inductance_offset);
		break;
	case WLS_SYSFS_AUDIO_PHONE_STS:
		count = snprintf(buf, PAGE_SIZE, "%d\n", info->audio_phone_sts);
		break;
	case WLS_SYSFS_CAMERA_STS:
		count = snprintf(buf, PAGE_SIZE, "%d\n", info->camera_sts);
		break;
	default:
		break;
	}

	return count;
}

static ssize_t strategy_wireless_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count)
{
	struct basic_wireless_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_wireless_sysfs_field_tbl,
					  ARRAY_SIZE(strategy_wireless_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case WLS_SYSFS_DEBUG:
		strategy_wireless_debug_process_data(info, buf);
		break;
	case WLS_SYSFS_RX_SLEEP:
		if (sscanf(buf, "%d\n", &info->rx_sleep) != 1)
			return -1;
		mca_log_info("set rx sleep by user:%d", info->rx_sleep);
		platform_class_wireless_set_enable_mode(0, 4, !info->rx_sleep);
		break;
	case WLS_SYSFS_AUDIO_PHONE_STS:
		sscanf(buf, "%d", &info->audio_phone_sts);
		mca_log_info("set audio phone status:%d", info->audio_phone_sts);
		mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_AUDIO_PHONE,
					  info->audio_phone_sts);
		if (info->fc_done) {
			info->pre_vout = 11000;
			mod_delayed_work(system_wq, &info->loop_work, 0);
		}
		break;
	case WLS_SYSFS_CAMERA_STS:
		sscanf(buf, "%d", &info->camera_sts);
		mca_log_info("set camera status:%d", info->camera_sts);
		mca_strategy_func_process(STRATEGY_WLS_QUICK, WLS_QEV_CAMERA, info->camera_sts);
		schedule_delayed_work(&info->camera_sts_handle_work, 250);
		break;
	default:
		break;
	}

	return count;
}

static int strategy_wireless_parse_q_value_info(struct basic_wireless_info *info)
{
	struct device_node *np = info->dev->of_node;
	u32 q2[2] = { 0 };
	u8 q1[2] = { 0 };
	int ret = 0;

	mca_parse_dts_u32(np, "support_q_value", &info->support_q_value, 0);
	if (info->support_q_value) {
		if (mca_parse_dts_u8_array(np, "tx_q1", q1, 2)) {
			info->tx_q1[0] = 0x15;
			info->tx_q1[1] = 0x15;
		} else {
			memcpy(info->tx_q1, q1, sizeof(info->tx_q1));
		}
		mca_log_info("tx_q1 0x%02x 0x%02x\n", info->tx_q1[0], info->tx_q1[1]);

		ret = mca_parse_dts_u32_array(np, "tx_q2", q2, 2);
		if (ret) {
			info->tx_q2[0] = 27;
			info->tx_q2[1] = 27;
		} else {
			memcpy(info->tx_q2, q2, sizeof(info->tx_q2));
		}
		mca_log_info("tx_q2 %d %d\n", info->tx_q2[0], info->tx_q2[1]);
	}

	mca_parse_dts_u32(np, "support_q_value_with_case", &info->support_q_value_with_case, 0);
	if (info->support_q_value_with_case) {
		if (mca_parse_dts_u8_array(np, "tx_case_q1", q1, 2)) {
			info->tx_case_q1[0] = 0x15;
			info->tx_case_q1[1] = 0x15;
		} else {
			memcpy(info->tx_case_q1, q1, sizeof(info->tx_case_q1));
		}
		mca_log_info("tx_case_q1 0x%02x 0x%02x\n", info->tx_case_q1[0],
			     info->tx_case_q1[1]);

		ret = mca_parse_dts_u32_array(np, "tx_case_q2", q2, 2);
		if (ret) {
			info->tx_case_q2[0] = 27;
			info->tx_case_q2[1] = 27;
		} else {
			memcpy(info->tx_case_q2, q2, sizeof(info->tx_case_q2));
		}
		mca_log_info("tx_case_q2 %d %d\n", info->tx_case_q2[0], info->tx_case_q2[1]);
	}

	return ret;
}

static int strategy_wireless_parse_adapter_para(struct basic_wireless_info *info,
						struct device_node *np, const char *name, int idx)
{
	const char *str = NULL;
	int count, i;

	count = mca_parse_dts_count_strings(np, name, WLS_ADAPTER_PARA_MAX, WLS_ADAPTER_PARA_NUM);
	if (count < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		mca_log_debug("[%d]uuid_adapter para %s\n", i, str);
		if (kstrtoint(str, 2, &info->adapter_para[idx].para[i % WLS_ADAPTER_PARA_NUM]))
			return -1;
	}

	return 0;
}

static int strategy_wireless_parse_adapter_info(struct basic_wireless_info *info)
{
	struct device_node *np = info->dev->of_node;
	const char *str = NULL;
	int count, i;

	count = mca_parse_dts_count_strings(np, "adapter_para", WLS_ADAPTER_PARA_MAX, 2);
	if (count < 0) {
		mca_log_err("parse adapter_para failed\n");
		return -1;
	}

	info->adapter_para[0].num = (unsigned int)count >> 1;
	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, "adapter_para", i, &str))
			return -1;
		mca_log_debug("[%d]wls_adapter para %s\n", i, str);
		if (i & 1) {
			if (strategy_wireless_parse_adapter_para(info, np, str, i / 2))
				return -1;
		} else if (kstrtoint(str, 16, (int *)&info->adapter_para[i / 2].uuid)) {
			return -1;
		}
	}

	return 0;
}

static int strategy_wireless_parse_cmd_type_para(struct basic_wireless_info *info,
						 struct device_node *np, const char *name, int idx)
{
	u32 tmp[WLS_CMD_PARA_ROWS * WLS_CMD_PARA_COLS] = { 0 };
	struct wls_cmd_para *para;
	int count, rows, i;

	count = mca_parse_dts_u32_count(np, name, WLS_CMD_PARA_ROWS, WLS_CMD_PARA_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed", name);
		return -1;
	}

	if (mca_parse_dts_u32_array(np, name, tmp, count)) {
		mca_log_err("parse %s data failed", name);
		return -1;
	}

	rows = count / WLS_CMD_PARA_COLS;
	para = kcalloc(rows, sizeof(*para), GFP_KERNEL);
	if (!para)
		return -1;

	info->cmd_type[idx].para = para;
	info->cmd_type[idx].rows = rows;
	for (i = 0; i < rows; i++) {
		para[i].icl = tmp[i * WLS_CMD_PARA_COLS];
		para[i].fcc = tmp[i * WLS_CMD_PARA_COLS + 1];
		para[i].vout = tmp[i * WLS_CMD_PARA_COLS + 2];
		para[i].allow_qc = tmp[i * WLS_CMD_PARA_COLS + 3];
		mca_log_debug("[%d] icl_setting: %d; fcc_setting: %d; vout: %d; allow_qc: %d\n", i,
			      para[i].icl, para[i].fcc, para[i].vout, para[i].allow_qc);
	}

	return 0;
}

static int strategy_wireless_parse_adapter_cmd_type_info(struct basic_wireless_info *info)
{
	struct device_node *np = info->dev->of_node;
	const char *str = NULL;
	int count, i;

	count = mca_parse_dts_count_strings(np, "adapter_cmd_type_para", WLS_CMD_TYPE_MAX, 2);
	if (count < 0) {
		mca_log_err("parse adapter_cmd_type_para failed\n");
		return -1;
	}

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, "adapter_cmd_type_para", i, &str))
			return -1;
		mca_log_debug("[%d]adapter_cmd_type_para %s\n", i, str);
		if (i & 1) {
			if (strategy_wireless_parse_cmd_type_para(info, np, str, i / 2))
				return -1;
		} else if (kstrtou8(str, 16, &info->cmd_type[i / 2].cmd)) {
			return -1;
		}
	}

	return 0;
}

static int strategy_wireless_parse_dt(struct basic_wireless_info *info)
{
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid = mca_get_hwid_info();
	u32 rx_max_iout[2] = { 0 };

	if (!np) {
		mca_log_err("device tree node missing\n");
		return -EINVAL;
	}

	if (!hwid)
		return -ENOMEM;

	mca_parse_dts_u32(np, "support-dynamic-cp", &info->support_dynamic_cp, 0);
	if (info->support_dynamic_cp) {
		mca_parse_dts_u32(np, "dynamic-cp-uuid", &info->dynamic_cp_uuid, 0);
		mca_parse_dts_u32(np, "dynamic-cp-min-tx-adapter", &info->dynamic_cp_min_tx_adapter,
				  0);
		mca_parse_dts_u32(np, "dynamic-cp-4to2-threshold", &info->dynamic_cp_4to2_threshold,
				  0);
		mca_parse_dts_u32(np, "dynamic-cp-2-1-max-fcc", &info->dynamic_cp_2_1_max_fcc,
				  9200);
	}

	mca_parse_dts_u32(np, "pmic_volt_accu", &info->pmic_volt_accu, 50);
	mca_parse_dts_u32(np, "max_power", &info->max_power, 50);
	mca_parse_dts_u32(np, "support_mode", &info->support_mode, 4);
	mca_parse_dts_u32(np, "support_multi_buck", &info->support_multi_buck, 0);
	mca_parse_dts_u32(np, "wls_vdd_src", &info->wls_vdd_src, 2);
	mca_parse_dts_u32(np, "ffc_temp_low", &info->ffc_temp_low, 20);
	mca_parse_dts_u32(np, "ffc_temp_high", &info->ffc_temp_high, 48);
	mca_parse_dts_u32(np, "support-hall", &info->support_hall, 0);
	mca_parse_dts_u32(np, "support-low-induct-offset", &info->support_low_induct_offset, 0);
	mca_parse_dts_u32(np, "enable-gl-re-wa", &info->enable_gl_re_wa, 0);
	mca_parse_dts_u32_array(np, "audio_phone_vol", info->audio_phone_vol,
				ARRAY_SIZE(info->audio_phone_vol));
	mca_parse_dts_u32_array(np, "audio_phone_icl", info->audio_phone_icl,
				ARRAY_SIZE(info->audio_phone_icl));
	mca_parse_dts_u32_array(np, "camera-wa-affected-tx-uuid", info->camera_tx_uuid,
				ARRAY_SIZE(info->camera_tx_uuid));
	mca_parse_dts_u32_array(np, "camera-wa-target-freq", info->camera_target_freq,
				ARRAY_SIZE(info->camera_target_freq));
	mca_parse_dts_u32(np, "pmic_fv_compensation", &info->pmic_fv_compensation, 0);
	mca_parse_dts_u32(np, "soc_limit_fcc", &info->soc_limit_fcc, 6000);
	info->support_pmic_vacc = of_property_read_bool(np, "support_pmic_vacc");
	if (hwid->country_version)
		info->support_pmic_vacc = of_property_read_bool(np, "support_pmic_vacc_gl");
	info->support_base_flip = of_property_read_bool(np, "support-base-flip");

	if (mca_parse_dts_u32_array(np, "rx_max_iout", rx_max_iout, 2)) {
		info->rx_max_iout[0] = 2650;
		info->rx_max_iout[1] = 2650;
	} else {
		memcpy(info->rx_max_iout, rx_max_iout, sizeof(info->rx_max_iout));
	}
	mca_log_debug("rx_max_iout %d %d\n", info->rx_max_iout[0], info->rx_max_iout[0]);

	if (strategy_wireless_parse_q_value_info(info))
		mca_log_err("parst dts q value info failed\n");

	if (strategy_wireless_parse_adapter_info(info))
		mca_log_err("parst dts adapter info failed\n");

	if (strategy_wireless_parse_adapter_cmd_type_info(info)) {
		mca_log_err("parst dts adapter cmd type failed\n");
		return -1;
	}

	return 0;
}

static int basic_wireless_class_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct basic_wireless_info *info;
	int present = 0, ret;

	mca_log_info("probe start probe_cnt: %d\n", ++probe_cnt);
	if (strategy_class_fg_ops_is_init_ok() <= 0) {
		mca_log_info("fg is not ready, wait for it\n");
		return -EPROBE_DEFER;
	}

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->batt_psy = power_supply_get_by_name("battery");
	if (!info->batt_psy)
		mca_log_err("batt_psy is not ready, wait for it\n");

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	device_init_wakeup(&pdev->dev, true);

	ret = strategy_wireless_parse_dt(info);
	if (ret) {
		mca_log_err("parst dts failed\n");
		return ret;
	}

	INIT_LIST_HEAD(&info->trans_list);
	spin_lock_init(&info->trans_lock);
	init_waitqueue_head(&info->wait_que);
	INIT_LIST_HEAD(&info->irq_list);
	spin_lock_init(&info->irq_lock);
	init_waitqueue_head(&info->wait_que_irq);
	INIT_DELAYED_WORK(&info->trans_data_work, strategy_wireless_trans_data_work);
	INIT_DELAYED_WORK(&info->process_irq_work, strategy_wireless_process_irq_work);
	INIT_DELAYED_WORK(&info->monitor_work, strategy_wireless_monitor_work);
	INIT_DELAYED_WORK(&info->find_voter_work, strategy_wireless_find_voter_work);
	INIT_DELAYED_WORK(&info->renegociation_work, strategy_wireless_renegociation_work);
	INIT_DELAYED_WORK(&info->loop_work, strategy_wireless_loop_work);
	INIT_DELAYED_WORK(&info->rx_fastcharge_work, strategy_wireless_rx_fastcharge_work);
	INIT_DELAYED_WORK(&info->drawload_work, strategy_wireless_drawload_work);
	INIT_DELAYED_WORK(&info->rx_alarm_work, strategy_wireless_rx_alarm_work);
	INIT_DELAYED_WORK(&info->max_power_control_work, strategy_wireless_max_power_control_work);
	INIT_DELAYED_WORK(&info->fw_state_work, strategy_wireless_fw_state_work);
	INIT_DELAYED_WORK(&info->set_vdd_flag_work, strategy_wireless_set_vdd_flag_work);
	INIT_DELAYED_WORK(&info->soc_limit_stepper_work, strategy_wireless_soc_limit_stepper_work);
	INIT_DELAYED_WORK(&info->update_wireless_thermal_work,
			  strategy_wireless_update_wireless_thermal_work);
	INIT_DELAYED_WORK(&info->mutex_unlock_work, strategy_wireless_mutex_unlock_work);
	INIT_DELAYED_WORK(&info->buckchg_sw_cv_work, strategy_wireless_buckchg_sw_cv_workfunc);
	INIT_DELAYED_WORK(&info->re_enable_pmic_work, strategy_wireless_re_enable_pmic_work);
	INIT_DELAYED_WORK(&info->camera_sts_handle_work, strategy_wireless_camera_sts_handle_work);
	INIT_DELAYED_WORK(&info->icl_step_work, strategy_wireless_icl_step_workfunc);
	INIT_DELAYED_WORK(&info->delay_report_hall_work, strategy_wireless_delay_report_hall_work);

	mca_strategy_ops_register(STRATEGY_WLS_BASIC, strategy_wireless_process_event,
				  strategy_wireless_get_status, NULL, info);

	info->icl_votable = mca_create_votable("wireless_buck_input", 0,
					       strategy_wireless_set_input_curr_limit, 1600, info);
	if (IS_ERR(info->icl_votable))
		goto err;
	info->bpp_in_votable = mca_create_votable("wireless_bpp_in", 0,
						  strategy_wireless_set_bpp_input, 1600, info);
	if (IS_ERR(info->bpp_in_votable))
		goto err;
	info->bppqc2_in_votable = mca_create_votable("wireless_bppqc2_in", 0,
						     strategy_wireless_set_bppqc2_input, 1600,
						     info);
	if (IS_ERR(info->bppqc2_in_votable))
		goto err;
	info->bppqc3_in_votable = mca_create_votable("wireless_bppqc3_in", 0,
						     strategy_wireless_set_bppqc3_input, 1600,
						     info);
	if (IS_ERR(info->bppqc3_in_votable))
		goto err;
	info->epp_in_votable = mca_create_votable("wireless_epp_in", 0,
						  strategy_wireless_set_epp_input, 1300, info);
	if (IS_ERR(info->epp_in_votable))
		goto err;
	info->auth_20w_votable = mca_create_votable("wireless_auth_20w", 0,
						    strategy_wireless_set_auth_20w_ichg,
						    WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->auth_20w_votable))
		goto err;
	info->auth_30w_votable = mca_create_votable("wireless_auth_30w", 0,
						    strategy_wireless_set_auth_30w_ichg,
						    WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->auth_30w_votable))
		goto err;
	info->auth_50w_votable = mca_create_votable("wireless_auth_50w", 0,
						    strategy_wireless_set_auth_50w_ichg,
						    WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->auth_50w_votable))
		goto err;
	info->auth_80w_votable = mca_create_votable("wireless_auth_80w", 0,
						    strategy_wireless_set_auth_80w_ichg,
						    WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->auth_80w_votable))
		goto err;
	info->auth_voice_box_votable =
		mca_create_votable("wireless_auth_voice_box", 0,
				   strategy_wireless_set_auth_voice_box_ichg, WLS_SW_ICHG_DEFAULT,
				   info);
	if (IS_ERR(info->auth_voice_box_votable))
		goto err;
	info->auth_magnet_30w_votable =
		mca_create_votable("wireless_auth_magnet_30w", 0,
				   strategy_wireless_set_auth_magnet_30w_ichg, WLS_SW_ICHG_DEFAULT,
				   info);
	if (IS_ERR(info->auth_magnet_30w_votable))
		goto err;
	info->auth_xiaomi_car_votable =
		mca_create_votable("wireless_auth_xiaomi_car", 0,
				   strategy_wireless_set_auth_xiaomi_car, WLS_SW_ICHG_DEFAULT,
				   info);
	if (IS_ERR(info->auth_xiaomi_car_votable))
		goto err;
	info->sw_qc_ich_votable = mca_create_votable("wireless_sw_qc_ich", 0,
						     strategy_wireless_sw_set_qc_ichg,
						     WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->sw_qc_ich_votable))
		goto err;
	info->sw_thermal_ich_votable = mca_create_votable("wireless_sw_thermal_ich", 0,
							  strategy_wireless_sw_set_thermal_ichg,
							  WLS_SW_ICHG_DEFAULT, info);
	if (IS_ERR(info->sw_thermal_ich_votable))
		goto err;
	info->input_suspend_votable = mca_create_votable("wireless_input_suspend", 2,
							 strategy_wireless_input_suspend, 0, info);
	if (IS_ERR(info->input_suspend_votable))
		goto err;
	info->force_vout_6v_votable = mca_create_votable("wireless_force_vout_6v", 2,
							 strategy_wireless_force_set_vout_6v, 0,
							 info);

	schedule_delayed_work(&info->find_voter_work, 0);
	mca_sysfs_init_attrs(strategy_wireless_sysfs_attrs, strategy_wireless_sysfs_field_tbl,
			     ARRAY_SIZE(strategy_wireless_sysfs_field_tbl));
	mca_sysfs_create_link_group("charger", "wls_basic_charge", info->dev,
				    &strategy_wireless_sysfs_attr_group);

	g_basic_wls_info = info;
	g_strategy_wireless_if_ops.data = info;
	mca_charge_if_ops_register(&g_strategy_wireless_if_ops);
	g_basic_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&g_basic_smartchg_if_ops);

	platform_class_wireless_is_present(0, &present);
	if (present) {
		mca_log_err("avoid missing wls_online event in probe\n");
		mca_event_block_notify(0, WLS_EV_WLS_CONNECT, NULL);
	}

	if (mca_bmd_is_batt_missing()) {
		mca_vote(info->fcc_votable, "batt_miss", true, 500);
		mca_vote(info->vterm_votable, "batt_miss", true, 4200);
	}

	info->probe_done = 1;
	mca_log_err("probe End\n");
	return 0;

err:
	mca_log_err("init voter err\n");
	return -1;
}

static void basic_wireless_class_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group("charger", "wls_basic_charge", &pdev->dev,
				    &strategy_wireless_sysfs_attr_group);
}

static void basic_wireless_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,basic_wireless" },
	{},
};

static struct platform_driver basic_wireless_class_driver = {
	.driver = {
		.name = "basic_wireless_class",
		.of_match_table = match_table,
	},
	.probe = basic_wireless_class_probe,
	.remove = basic_wireless_class_remove,
	.shutdown = basic_wireless_class_shutdown,
};

module_platform_driver(basic_wireless_class_driver);

MODULE_DESCRIPTION("Basic Wireless Class");
MODULE_AUTHOR("wuliyang@xiaomi.com");
MODULE_LICENSE("GPL v2");
