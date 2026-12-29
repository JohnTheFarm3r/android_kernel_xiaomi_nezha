// SPDX-License-Identifier: GPL-2.0-only
/*
 * Smart charging policy. Turns charge scenes, user features (night charging,
 * navigation, endurance, battery care, sense charging, bypass charging) and
 * battery safety levels into float voltage, charge current and SOC limits,
 * and passes them to the charging strategies registered through
 * mca_smartchg_if_ops_register().
 */
#include <linux/alarmtimer.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#include "mca_smart_charge.h"

#define MCA_LOG_TAG "mca_smart_charge"

#define STRATEGY_BUCKCHG		0
#define STRATEGY_WLS_BASIC		2
#define STRATEGY_SMART_CHG		8

#define STRATEGY_STATUS_ONLINE		0

#define SMARTCHG_EV_USB_OUT		0
#define SMARTCHG_EV_USB_IN		1
#define SMARTCHG_EV_WLS_OUT		2
#define SMARTCHG_EV_WLS_IN		3
#define SMARTCHG_EV_BATT_SAFE		41
#define SMARTCHG_EV_DTPT		55

#define MCA_EVENT_TYPE_CHG_STATUS	5
#define MCA_EVENT_CSD_PULSE		56
#define MCA_EVENT_TYPE_THERMAL		6
#define MCA_EVENT_THERMAL_BOARD_TEMP	63
#define MCA_EVENT_TYPE_PANEL		7
#define MCA_EVENT_PANEL_SCREEN_STATE	65

#define MIEVENT_STATE_END		1
#define MIEVENT_SMART_ENDURANCE		13
#define MIEVENT_SMART_NAVIGATION	14
#define MIEVENT_SMART_BYPASS		15
#define MIEVENT_SOC_LIMIT		16
#define MIEVENT_ENDURANCE_SOC		30
#define MIEVENT_NAVIGATION_SOC		31
#define MIEVENT_BATT_SAFE_LIMIT		56

#define MCA_VOTE_MIN			0
#define MCA_VOTE_SUM			1

#define SMARTCHG_MMAP_SIZE		4096
#define SMARTCHG_IOCTL_SET_DATA		_IOC(_IOC_READ | _IOC_WRITE, 0x10, 0x01, SMARTCHG_MMAP_SIZE)
/* offset of the first parameter block behind the header of the shared buffer */
#define SMARTCHG_BAA_HDR_SIZE		36
#define SMARTCHG_BAA_JEITA_ITEM_SIZE	20
#define SMARTCHG_BAA_QC_HDR_SIZE	24
#define SMARTCHG_BAA_QC_ITEM_SIZE	12

#define SMARTCHG_SCENE_MAX		702
#define SMARTCHG_SCENE_EXT_BASE		1000
#define SMARTCHG_SOC_LIMIT_DEFAULT	101
#define SMARTCHG_NIGHT_SOC		80
#define SMARTCHG_MISHOW_SOC		80
#define SMARTCHG_DTPT_DELTA_FV		15
#define SMARTCHG_SENSE_FAKE_BASE	100
#define SMARTCHG_BATT_SAFE_LVL_MAX	4
#define SMARTCHG_CC_ICHG_ROWS		2
#define SMARTCHG_BYPASS_ROWS		10
#define SMARTCHG_BYPASS_HOLD_S		10
#define SMARTCHG_WORK_MS		5000
#define SMARTCHG_SOC_LIMIT_WORK_MS	1000

enum smartchg_func_type {
	SMARTCHG_FUNC_NIGHT,
	SMARTCHG_FUNC_NAVIGATION,
	SMARTCHG_FUNC_POWER_BOOST,
	SMARTCHG_FUNC_3,
	SMARTCHG_FUNC_ENDURANCE,
	SMARTCHG_FUNC_WLS_SUPER,
	SMARTCHG_FUNC_SENSE,
	SMARTCHG_FUNC_WLS_QUIET,
	SMARTCHG_FUNC_EXTREME_COLD,
	SMARTCHG_FUNC_POWER_BOOST2,
	SMARTCHG_FUNC_BYPASS,
	SMARTCHG_FUNC_MAX = 15,
};

enum smartchg_attr_list {
	SMARTCHG_PROP_SMART_CHG,
	SMARTCHG_PROP_SMART_FV,
	SMARTCHG_PROP_SMART_ICHG,
	SMARTCHG_PROP_SMART_BATT,
	SMARTCHG_PROP_SMART_NIGHT,
	SMARTCHG_PROP_POSTURE,
	SMARTCHG_PROP_SCENE,
	SMARTCHG_PROP_BOARD_TEMP,
	SMARTCHG_PROP_SMART_SIC_MODE,
	SMARTCHG_PROP_AUDIO_NOTIFY,
	SMARTCHG_PROP_SOC_LIMIT,
	SMARTCHG_PROP_BATT_SAFE_LVL,
	SMARTCHG_PROP_BATT_SAFE_VLIM,
};

struct mca_hwid {
	u32 rsvd;
	u32 country_version;
};

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct mca_votable;

struct smartchg_func {
	u16 en;
	u16 val;
	bool fake;
	int fake_val;
};

struct smartchg_cc_ichg_cfg {
	int cc_max;
	int delta_ichg;
};

struct smartchg_bypass_cfg {
	int temp_low;
	int temp_high;
	int temp_low_hys;
	int temp_high_hys;
	int fcc;
};

struct smart_charge_info {
	struct class *class;
	struct cdev cdev;
	struct device *cdev_dev;
	struct device *dev;
	dev_t devno;
	struct delayed_work work;
	struct delayed_work sense_chg_work;
	struct delayed_work soc_limit_work;
	struct work_struct bypass_hold_work;
	struct work_struct screen_status_work;
	struct mca_votable *delta_fv_votable;
	struct mca_votable *delta_ichg_votable;
	struct mca_votable *set_fcc_votable;
	struct mca_votable *soc_limit_votable;
	struct mca_votable *curr_max_votable;
	struct notifier_block panel_nb;
	struct notifier_block thermal_nb;
	struct alarm bypass_alarm;
	int smartchg_delta_fv;
	int smartchg_delta_ichg;
	int soc_limit;
	int online;
	int wls_online;
	int usb_online;
	int cycle_count;
	u32 cell_type;
	int smart_sic_mode;
	int screen_state;
	bool screen_on;
	int scene;
	int scene_ext;
	int board_temp;
	u32 enable_fv_dec_by_cc;
	int smart_night_val;
	int smart_batt_val;
	int smart_delta_ichg;
	bool support_cc_ichg;
	bool support_sensechg_v2;
	bool support_batt_safe_lvl;
	bool soc_limit_enabled;
	struct smartchg_cc_ichg_cfg cc_ichg_cfg[SMARTCHG_CC_ICHG_ROWS];
	u32 smart_bypass_support;
	int bypass_active;
	int cur_temp_index;
	int bypass_fcc;
	int bypass_state;
	u32 smart_bypass_entry_soc;
	int high_lmt_cnt;
	int med_lmt_cnt;
	int low_lmt_cnt;
	struct smartchg_bypass_cfg high_lmt_cfg[SMARTCHG_BYPASS_ROWS];
	struct smartchg_bypass_cfg med_lmt_cfg[SMARTCHG_BYPASS_ROWS];
	struct smartchg_bypass_cfg low_lmt_cfg[SMARTCHG_BYPASS_ROWS];
	long ctrl_val;
	u8 ctrl_invalid;
	struct smartchg_func func[SMARTCHG_FUNC_MAX];
	void *mmap_addr;
	int mapped;
	int pulse_mode;
	u32 support_csd;
	int plugin_rsoc;
	int night_enable_rsoc;
	u16 soc_report_flags;
	int audio_notify;
	int batt_safe_lvl;
	int batt_safe_vlim;
	bool batt_safe_activated;
};

static_assert(sizeof(struct smartchg_func) == 12);
static_assert(sizeof(struct smartchg_bypass_cfg) == 20);

extern int charger_partition_get_mishow(u8 *mishow) __weak;
extern int charger_partition_read_batt_safe_vlim(int *vlim) __weak;
extern int charger_partition_write_batt_emerg_sn(char *sn) __weak;
extern int charger_partition_write_batt_safe_ilim(int ilim) __weak;
extern int charger_partition_write_batt_safe_vlim(int vlim) __weak;
extern int mca_charge_mievent_report(int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int id, int state) __weak;
extern struct mca_votable *mca_create_votable(const char *name, int type,
					      int (*cb)(struct mca_votable *votable, void *data,
							int result, const char *client),
					      int default_result, void *data) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type, struct notifier_block *nb) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern const char *mca_get_effective_client(struct mca_votable *votable) __weak;
extern int mca_get_effective_result(struct mca_votable *votable) __weak;
extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_log_get_charge_boot_mode(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern int mca_strategy_func_get_status(int type, int status, void *val) __weak;
extern int mca_strategy_ops_register(int type,
				     int (*process_event)(int event, int value, void *data),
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
extern int platform_class_buckchg_ops_set_audio_status(int role, int status) __weak;
extern int platform_class_buckchg_ops_set_screen_status(int role, int status) __weak;
extern int strategy_class_fg_ops_get_cyclecount(int *count) __weak;
extern int strategy_class_fg_ops_get_real_soc_decimal(void) __weak;
extern int strategy_class_fg_ops_get_rsoc(int *rsoc) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;

static struct mca_smartchg_if_ops *g_mca_smartchg_if_ops[MCA_SMARTCHG_IF_MAX];
static struct smart_charge_info *global_smartchg_info;

int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops)
{
	if (!ops) {
		mca_log_err("ops invalid %d\n", -1);
		return -1;
	}

	if ((unsigned int)ops->type >= MCA_SMARTCHG_IF_MAX) {
		mca_log_err("ops->type invalid %d\n", ops->type);
		return -1;
	}

	g_mca_smartchg_if_ops[ops->type] = ops;

	return 0;
}
EXPORT_SYMBOL(mca_smartchg_if_ops_register);

static void smart_charge_report_scene(int scene)
{
	static int last_report_scene = -1;
	struct mca_event_uevent uevent = { 0 };
	char buf[500] = { 0 };
	int report = -1;

	/* only these scenes are reported to user space */
	if (scene >= 0 && scene < 20 && (BIT(scene) & 0x848A1))
		report = scene;

	if (report == last_report_scene)
		return;

	mca_log_info("report scene: %d => %d\n", last_report_scene, report);
	last_report_scene = report;
	uevent.len = snprintf(buf, sizeof(buf), "MCA_SMARTCHG_SCENE=%d", report);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

void mca_smartchg_set_scene(int scene)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return;
	}

	mca_log_info("set scene: %d:%d => %d\n", info->scene, info->scene_ext, scene);
	if ((unsigned int)scene <= SMARTCHG_SCENE_MAX) {
		if (info->scene != scene)
			smart_charge_report_scene(scene);
		info->scene = scene;
	} else if ((unsigned int)(scene - SMARTCHG_SCENE_EXT_BASE) <= SMARTCHG_SCENE_MAX) {
		info->scene_ext = scene - SMARTCHG_SCENE_EXT_BASE;
	} else if (scene == -1) {
		info->scene_ext = -1;
	}

	cancel_delayed_work_sync(&info->sense_chg_work);
	queue_delayed_work(system_wq, &info->sense_chg_work, 0);
}
EXPORT_SYMBOL(mca_smartchg_set_scene);

int mca_smartchg_get_scene(void)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return 0;
	}

	if (info->scene_ext != -1)
		return info->scene_ext;

	return info->scene;
}
EXPORT_SYMBOL(mca_smartchg_get_scene);

void mca_smartchg_set_board_temp(int board_temp)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return;
	}

	mca_log_info("set board_temp: %d\n", board_temp);
	info->board_temp = board_temp;
}
EXPORT_SYMBOL(mca_smartchg_set_board_temp);

int mca_smartchg_get_board_temp(void)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return 0;
	}

	return info->board_temp;
}
EXPORT_SYMBOL(mca_smartchg_get_board_temp);

int mca_smartchg_is_extreme_cold_enabled(void)
{
	struct smart_charge_info *info = global_smartchg_info;

	return info && info->func[SMARTCHG_FUNC_EXTREME_COLD].en == 1;
}
EXPORT_SYMBOL(mca_smartchg_is_extreme_cold_enabled);

int mca_smartchg_get_limit_soc(void)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return 0;
	}

	if (info->soc_limit_enabled == 1)
		return info->soc_limit;

	return 0;
}
EXPORT_SYMBOL(mca_smartchg_get_limit_soc);

int mca_smartchg_set_batt_emerg_soc_limit(int soc)
{
	struct smart_charge_info *info = global_smartchg_info;

	if (!info) {
		mca_log_err("info is null\n");
		return 0;
	}

	if (soc >= 1 && soc <= 100)
		mca_vote(info->soc_limit_votable, "batt_emerg", true, soc);

	return 0;
}
EXPORT_SYMBOL(mca_smartchg_set_batt_emerg_soc_limit);

void start_smart_bypass_hold_timer(struct smart_charge_info *info)
{
	struct timespec64 ts;
	int ret;

	ret = alarm_try_to_cancel(&info->bypass_alarm);
	if (ret < 0) {
		mca_log_info("callback was running, skip timer\n");
		return;
	}

	ts = ns_to_timespec64(ktime_get_boottime());
	mca_log_info("alarm timer start:%d, now=%lld, next=%lld\n", ret, ts.tv_sec,
		     ts.tv_sec + SMARTCHG_BYPASS_HOLD_S);
	alarm_start(&info->bypass_alarm, ktime_set(ts.tv_sec + SMARTCHG_BYPASS_HOLD_S, ts.tv_nsec));
}

static void smartcharging_handle_power_boost(struct smart_charge_info *info, int second)
{
	static struct mca_smartchg_if_ops *if_ops;
	int i;

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->pwr_boost_sts)
			if_ops->pwr_boost_sts(if_ops->data, second ?
					      info->func[SMARTCHG_FUNC_POWER_BOOST2].en :
					      info->func[SMARTCHG_FUNC_POWER_BOOST].en);
	}
}

static void smartcharging_handle_wls_super(struct smart_charge_info *info)
{
	static struct mca_smartchg_if_ops *if_ops;
	int i;

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->super_sts)
			if_ops->super_sts(if_ops->data, info->func[SMARTCHG_FUNC_WLS_SUPER].en);
	}
}

static void smartcharging_handle_wls_quiet(struct smart_charge_info *info)
{
	static struct mca_smartchg_if_ops *if_ops;
	int i;

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->quiet_sts)
			if_ops->quiet_sts(if_ops->data, info->func[SMARTCHG_FUNC_WLS_QUIET].en);
	}
}

static void smart_charge_handle_sense_chg(struct smart_charge_info *info)
{
	struct smartchg_func *sense = &info->func[SMARTCHG_FUNC_SENSE];
	struct mca_event_uevent uevent = { 0 };
	char buf[500] = { 0 };
	int scene, posture, mode;

	scene = info->scene_ext != -1 ? info->scene_ext : info->scene;
	posture = sense->fake == 1 ? sense->fake_val : sense->val;
	if (!sense->en || posture < 1 || posture > 6)
		return;

	if ((unsigned int)scene > 61) {
		mca_log_err("unsupport scene: %d\n", info->scene);
		return;
	}

	if (BIT_ULL(scene) & 0x2000000000004800ULL) {
		mode = posture < 3 ? 8 : 0;
	} else if (BIT_ULL(scene) & 0x0200000000000080ULL) {
		if (info->support_sensechg_v2 != 1) {
			mca_log_err("unsupport scene: %d\n", info->scene);
			return;
		}
		mode = posture < 3 ? 8 : 0;
	} else if (scene == 5) {
		if (posture < 3)
			mode = 8;
		else
			mode = posture < 6 ? 4 : 0;
	} else {
		mca_log_err("unsupport scene: %d\n", info->scene);
		return;
	}

	/* screen off halves the mode */
	if (!info->screen_state)
		mode >>= 1;

	mca_log_info("active_stat: %d, online: %d, screen_state: %d, scene: %d, posture: %d, smart_sic_mode: %d -> %d\n",
		     sense->en, info->online, info->screen_state, scene, posture,
		     info->smart_sic_mode, mode);
	if (mode == info->smart_sic_mode)
		return;

	info->smart_sic_mode = mode;
	if (!info->online)
		return;

	uevent.len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_SMART_SIC_MODE=%d", mode);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static void smartcharging_handle_controlmessage(struct smart_charge_info *info, int soc)
{
	u32 val = info->ctrl_val;
	u32 header = val & 0xFFFE;
	u32 arg = val >> 16;
	int multi = (header - 1) & header;

	mca_log_info("smart_header: %d", multi);
	if (multi) {
		info->ctrl_invalid = 1;
		mca_log_err("error input invalid\n");
		return;
	}

	info->ctrl_invalid = 0;
	mca_log_err("input correct\n");
	mca_log_info("smart_chg_control: enable: %d, func_type: 0x%04x, func_value: %d\n",
		     val & 1, header, arg);

	if (val & BIT(1)) {
		info->func[SMARTCHG_FUNC_NAVIGATION].en = val & 1;
		info->func[SMARTCHG_FUNC_NAVIGATION].val = arg & 0xff;
		mca_vote(info->soc_limit_votable, "navigation",
			 info->func[SMARTCHG_FUNC_NAVIGATION].en,
			 info->func[SMARTCHG_FUNC_NAVIGATION].val);
		if (info->ctrl_val & 1)
			mca_charge_mievent_report(MIEVENT_SMART_NAVIGATION, &soc, 1);
		else
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_SMART_NAVIGATION);
		if (soc >= (u8)(info->ctrl_val >> 16))
			info->soc_report_flags |= BIT(1);
		else
			info->soc_report_flags &= ~BIT(1);
	} else if (val & BIT(4)) {
		info->func[SMARTCHG_FUNC_ENDURANCE].en = val & 1;
		info->func[SMARTCHG_FUNC_ENDURANCE].val = arg & 0xff;
		mca_vote(info->soc_limit_votable, "endurance",
			 info->func[SMARTCHG_FUNC_ENDURANCE].en,
			 info->func[SMARTCHG_FUNC_ENDURANCE].val);
		if (info->ctrl_val & 1)
			mca_charge_mievent_report(MIEVENT_SMART_ENDURANCE, &soc, 1);
		else
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_SMART_ENDURANCE);
		if (soc >= (u8)(info->ctrl_val >> 16))
			info->soc_report_flags |= BIT(4);
		else
			info->soc_report_flags &= ~BIT(4);
	} else if (val & BIT(2)) {
		info->func[SMARTCHG_FUNC_POWER_BOOST].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_POWER_BOOST].val = 0;
		smartcharging_handle_power_boost(info, 0);
	} else if (val & BIT(5)) {
		info->func[SMARTCHG_FUNC_WLS_SUPER].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_WLS_SUPER].val = 0;
		smartcharging_handle_wls_super(info);
	} else if (val & BIT(3)) {
		info->func[SMARTCHG_FUNC_3].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_3].val = 0;
	} else if (val & BIT(7)) {
		info->func[SMARTCHG_FUNC_WLS_QUIET].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_WLS_QUIET].val = 0;
		smartcharging_handle_wls_quiet(info);
	} else if (val & BIT(6)) {
		info->func[SMARTCHG_FUNC_SENSE].en = val & 1;
		/* values above 100 fake the posture for debugging, 100 clears the fake */
		if (arg > SMARTCHG_SENSE_FAKE_BASE) {
			mca_log_info("debug sense charge, set value: %d\n", arg);
			info->func[SMARTCHG_FUNC_SENSE].fake = true;
			info->func[SMARTCHG_FUNC_SENSE].fake_val = (u16)(info->ctrl_val >> 16) -
								   SMARTCHG_SENSE_FAKE_BASE;
		} else if (arg == SMARTCHG_SENSE_FAKE_BASE) {
			mca_log_info("debug sense charge, cancel fake value: %d\n", arg);
			info->func[SMARTCHG_FUNC_SENSE].fake = false;
			info->func[SMARTCHG_FUNC_SENSE].fake_val = 0;
		} else {
			info->func[SMARTCHG_FUNC_SENSE].val = arg;
		}
		smart_charge_handle_sense_chg(info);
	} else if (val & BIT(8)) {
		info->func[SMARTCHG_FUNC_EXTREME_COLD].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_EXTREME_COLD].val = 0;
	} else if (val & BIT(9)) {
		info->func[SMARTCHG_FUNC_POWER_BOOST2].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_POWER_BOOST2].val = 0;
		smartcharging_handle_power_boost(info, 1);
	} else if (val & BIT(10)) {
		info->func[SMARTCHG_FUNC_BYPASS].en = info->ctrl_val & 1;
		info->func[SMARTCHG_FUNC_BYPASS].val = 0;
	}
}

static void smartcharging_receive_control_message(int val)
{
	struct smart_charge_info *info;
	int soc;

	global_smartchg_info->ctrl_val = val;
	mca_log_info("smart_chg value is %08x\n", val);
	info = global_smartchg_info;
	soc = strategy_class_fg_ops_get_soc();
	if (!info)
		return;

	smartcharging_handle_controlmessage(info, soc);
}

static int get_smart_chg_message(struct smart_charge_info *info)
{
	int header = info->ctrl_invalid;
	int i;

	for (i = 1; i < SMARTCHG_FUNC_MAX; i++) {
		if (info->func[i].en)
			header |= BIT(i);
		else
			header &= ~BIT(i);
	}

	mca_log_info("control_header = %d\n", header);

	return header;
}

static void handle_smart_batt_message(int val)
{
	struct smart_charge_info *info = global_smartchg_info;

	info->smart_batt_val = val;
	mca_log_info("smart_batt_val is %d vote_value %d\n", val, info->cell_type * val);
	mca_vote(info->delta_fv_votable, "smart_batt", true, info->cell_type * val);
}

static void handle_smart_night_message(int val)
{
	struct smart_charge_info *info = global_smartchg_info;

	info->smart_night_val = val;
	mca_log_info("smart_night_val is %d\n", val != 0);
	if (val)
		strategy_class_fg_ops_get_rsoc(&info->night_enable_rsoc);
	info->func[SMARTCHG_FUNC_NIGHT].en = val;
	info->func[SMARTCHG_FUNC_NIGHT].val = SMARTCHG_NIGHT_SOC;
	mca_vote(info->soc_limit_votable, "night", info->func[SMARTCHG_FUNC_NIGHT].en,
		 info->func[SMARTCHG_FUNC_NIGHT].val);
}

static void mca_smart_batt_safe_limit_reset(void)
{
	char sn[32] = { 0 };

	charger_partition_write_batt_safe_ilim(0);
	charger_partition_write_batt_safe_vlim(0);
	charger_partition_write_batt_emerg_sn(sn);
}

static void mca_smart_batt_safe_limit_dfx_report(struct smart_charge_info *info)
{
	int data[4];

	data[0] = info->batt_safe_lvl;
	data[1] = mca_get_effective_result(info->soc_limit_votable);
	data[2] = mca_get_client_vote(info->delta_fv_votable, "batt_safe");
	data[3] = mca_get_client_vote(info->curr_max_votable, "batt_safe");
	mca_charge_mievent_report(MIEVENT_BATT_SAFE_LIMIT, data, ARRAY_SIZE(data));
}

static ssize_t smart_charge_sysfs_show(struct device *dev, struct device_attribute *attr,
				       char *buf);
static ssize_t smart_charge_sysfs_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count);

static struct mca_sysfs_attr_info smartchg_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_CHG, smart_chg),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_FV, smart_fv),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_ICHG, smart_ichg),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_BATT, smart_batt),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_NIGHT, smart_night),
	mca_sysfs_attr_ro(smart_charge_sysfs, 0440, SMARTCHG_PROP_POSTURE, posture),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SCENE, scene),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_BOARD_TEMP, board_temp),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SMART_SIC_MODE, smart_sic_mode),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_AUDIO_NOTIFY, audio_notify),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_SOC_LIMIT, soc_limit),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_BATT_SAFE_LVL, batt_safe_lvl),
	mca_sysfs_attr_rw(smart_charge_sysfs, 0664, SMARTCHG_PROP_BATT_SAFE_VLIM, batt_safe_vlim),
};

static struct attribute *smartchg_sysfs_attrs[ARRAY_SIZE(smartchg_sysfs_field_tbl) + 1];

static const struct attribute_group smartchg_sysfs_attr_group = {
	.attrs = smartchg_sysfs_attrs,
};

static ssize_t smart_charge_sysfs_show(struct device *dev, struct device_attribute *attr,
				       char *buf)
{
	struct smart_charge_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, smartchg_sysfs_field_tbl,
					  ARRAY_SIZE(smartchg_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	if (!info) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	switch (attr_info->sysfs_attr_name) {
	case SMARTCHG_PROP_SMART_CHG:
		val = get_smart_chg_message(global_smartchg_info);
		break;
	case SMARTCHG_PROP_SMART_FV:
		val = max(mca_get_client_vote(info->delta_fv_votable, "smart_chg"), 0);
		break;
	case SMARTCHG_PROP_SMART_ICHG:
		val = max(mca_get_client_vote(info->delta_ichg_votable, "smart_chg"), 0);
		break;
	case SMARTCHG_PROP_SMART_BATT:
		val = global_smartchg_info->smart_batt_val;
		break;
	case SMARTCHG_PROP_SMART_NIGHT:
		val = global_smartchg_info->smart_night_val;
		break;
	case SMARTCHG_PROP_POSTURE:
		if (info->func[SMARTCHG_FUNC_SENSE].fake == 1)
			val = info->func[SMARTCHG_FUNC_SENSE].fake_val;
		else
			val = info->func[SMARTCHG_FUNC_SENSE].val;
		break;
	case SMARTCHG_PROP_SCENE:
		val = mca_smartchg_get_scene();
		break;
	case SMARTCHG_PROP_BOARD_TEMP:
		val = info->board_temp;
		break;
	case SMARTCHG_PROP_SMART_SIC_MODE:
		val = info->smart_sic_mode;
		break;
	case SMARTCHG_PROP_AUDIO_NOTIFY:
		val = info->audio_notify;
		break;
	case SMARTCHG_PROP_SOC_LIMIT:
		val = info->soc_limit;
		break;
	case SMARTCHG_PROP_BATT_SAFE_LVL:
		val = info->batt_safe_lvl;
		break;
	case SMARTCHG_PROP_BATT_SAFE_VLIM:
		val = info->batt_safe_vlim;
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t smart_charge_sysfs_store(struct device *dev, struct device_attribute *attr,
					const char *buf, size_t count)
{
	struct smart_charge_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, smartchg_sysfs_field_tbl,
					  ARRAY_SIZE(smartchg_sysfs_field_tbl));
	if (!attr_info)
		return -1;

	if (!info) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case SMARTCHG_PROP_SMART_CHG:
		smartcharging_receive_control_message(val);
		break;
	case SMARTCHG_PROP_SMART_FV:
		val *= info->cell_type;
		mca_vote(info->delta_fv_votable, "smart_chg", true, val);
		break;
	case SMARTCHG_PROP_SMART_ICHG:
		mca_vote(info->delta_ichg_votable, "smart_chg", true, val);
		break;
	case SMARTCHG_PROP_SMART_BATT:
		handle_smart_batt_message(val);
		break;
	case SMARTCHG_PROP_SMART_NIGHT:
		handle_smart_night_message(val);
		break;
	case SMARTCHG_PROP_SCENE:
		mca_smartchg_set_scene(val);
		break;
	case SMARTCHG_PROP_BOARD_TEMP:
		mca_smartchg_set_board_temp(val);
		break;
	case SMARTCHG_PROP_AUDIO_NOTIFY:
		info->audio_notify = val;
		platform_class_buckchg_ops_set_audio_status(0, val);
		break;
	case SMARTCHG_PROP_SOC_LIMIT:
		if (val >= 1 && val <= 100)
			mca_vote(info->soc_limit_votable, "sysfs", true, val);
		else
			mca_vote(info->soc_limit_votable, "sysfs", false, 0);
		break;
	case SMARTCHG_PROP_BATT_SAFE_LVL:
		if (info->support_batt_safe_lvl != 1)
			break;
		if (!val) {
			mca_smart_batt_safe_limit_reset();
		} else if ((unsigned int)val <= SMARTCHG_BATT_SAFE_LVL_MAX) {
			info->batt_safe_lvl = val;
			mca_smart_batt_safe_limit_dfx_report(info);
		}
		break;
	case SMARTCHG_PROP_BATT_SAFE_VLIM:
		if (info->support_batt_safe_lvl == 1 && val >= 0) {
			info->batt_safe_vlim = val;
			charger_partition_write_batt_safe_vlim(val);
		}
		break;
	default:
		break;
	}

	mca_log_info("set the %d value = %d\n", attr_info->sysfs_attr_name, val);

	return count;
}

static void smart_charge_set_soc_limit(bool enable)
{
	static struct mca_smartchg_if_ops *if_ops;
	int i;

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->soc_limit_sts)
			if_ops->soc_limit_sts(if_ops->data, enable);
	}
}

static int mca_smart_charge_process_event(int event, int value, void *data)
{
	struct smart_charge_info *info = data;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);

	switch (event) {
	case SMARTCHG_EV_USB_OUT:
		info->usb_online = 0;
		if (info->wls_online) {
			info->online = 1;
			return 0;
		}
		goto check_offline;
	case SMARTCHG_EV_WLS_OUT:
		info->wls_online = 0;
		goto check_offline;
	case SMARTCHG_EV_USB_IN:
		info->usb_online = 1;
		info->online = 1;
		break;
	case SMARTCHG_EV_WLS_IN:
		info->wls_online = 1;
		info->online = 1;
		break;
	case SMARTCHG_EV_DTPT:
		if (value)
			mca_vote(info->delta_fv_votable, "dtpt", true, SMARTCHG_DTPT_DELTA_FV);
		else
			mca_vote(info->delta_fv_votable, "dtpt", false, 0);
		return 0;
	case SMARTCHG_EV_BATT_SAFE:
		if (info->support_batt_safe_lvl == 1) {
			info->batt_safe_activated = true;
			queue_delayed_work(system_wq, &info->work, 0);
			mca_log_info("batt_safe_lvl: activated, schedule work\n");
		}
		return 0;
	default:
		return 0;
	}

	strategy_class_fg_ops_get_rsoc(&info->plugin_rsoc);
	mca_vote(info->delta_ichg_votable, "batt_health", info->online != 0,
		 info->smart_delta_ichg);
	cancel_delayed_work_sync(&info->work);
	queue_delayed_work(system_wq, &info->work, 0);
	cancel_delayed_work_sync(&info->soc_limit_work);
	queue_delayed_work(system_wq, &info->soc_limit_work, 0);

	return 0;

check_offline:
	info->online = info->usb_online != 0;
	if (info->usb_online)
		return 0;

	mca_vote(info->delta_ichg_votable, "batt_health", false, info->smart_delta_ichg);
	cancel_delayed_work_sync(&info->work);
	cancel_delayed_work_sync(&info->soc_limit_work);
	info->ctrl_val = 0;
	info->soc_limit_enabled = false;
	smart_charge_set_soc_limit(false);
	info->bypass_active = 0;

	return 0;
}

static int smart_charge_panel_notifier_cb(struct notifier_block *nb, unsigned long event,
					  void *data)
{
	struct smart_charge_info *info = container_of(nb, struct smart_charge_info, panel_nb);
	int state;

	if (event != MCA_EVENT_PANEL_SCREEN_STATE)
		return NOTIFY_DONE;

	state = *(int *)data;
	mca_log_info("update screen_state: %d => %d\n", info->screen_state, state);
	info->screen_state = state;
	info->screen_on = state != 0;
	cancel_work(&info->screen_status_work);
	queue_work(system_wq, &info->screen_status_work);
	cancel_delayed_work_sync(&info->sense_chg_work);
	queue_delayed_work(system_wq, &info->sense_chg_work, 0);

	return NOTIFY_DONE;
}

static int smart_charge_thermal_notifier_cb(struct notifier_block *nb, unsigned long event,
					    void *data)
{
	struct smart_charge_info *info = container_of(nb, struct smart_charge_info, thermal_nb);

	if (event == MCA_EVENT_THERMAL_BOARD_TEMP)
		info->board_temp = *(int *)data / 100;

	return NOTIFY_DONE;
}

static void smart_charge_csd_send_pulse(struct smart_charge_info *info)
{
	int temp = 0, rsoc = 0;
	int soc, night, pulse = -1;

	soc = strategy_class_fg_ops_get_soc();
	strategy_class_fg_ops_get_rsoc(&rsoc);
	strategy_class_fg_ops_get_temperature(&temp);
	night = info->func[SMARTCHG_FUNC_NIGHT].en;

	if (info->pulse_mode) {
		/* leave the pulse mode once the cycle count moved on and night charging is off */
		if (info->cycle_count % 25 && !night)
			pulse = 0;
	} else if (soc >= 50 && soc <= 80 && temp >= 200 && temp <= 459) {
		if (info->plugin_rsoc <= 45 && !info->screen_state && info->cycle_count > 100 &&
		    !(info->cycle_count % 25) && rsoc == 50)
			pulse = 1;
		else if (night && info->night_enable_rsoc <= 45 && rsoc == 50)
			pulse = 2;
		else if (night && info->night_enable_rsoc > 45 && rsoc == 76)
			pulse = 3;
	}
	temp /= 10;

	if (pulse >= 0) {
		info->pulse_mode = pulse;
		mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, MCA_EVENT_CSD_PULSE,
				       &info->pulse_mode);
	}

	mca_log_info("soc: %d, rsoc: %d, plugin_rsoc: %d, night_enable_rsoc: %d, batt_temp: %d, cycle: %d, night: %d, pulse_mode: %d",
		     soc, rsoc, info->plugin_rsoc, info->night_enable_rsoc, temp,
		     info->cycle_count, night != 0, info->pulse_mode);
}

static void update_smart_bypass_temp_section(struct smart_charge_info *info,
					     struct smartchg_bypass_cfg *cfg, int cnt)
{
	int temp = info->board_temp;
	int idx = -1;
	int cur, i;

	for (i = 0; i < cnt; i++) {
		if (temp >= cfg[i].temp_low && temp < cfg[i].temp_high) {
			idx = i;
			break;
		}
	}

	if (idx < 0) {
		mca_log_err("temp over range invalid, current:%d\n", idx);
		return;
	}

	/* move to the new section only after the hysteresis of the current one is passed */
	cur = info->cur_temp_index;
	if (cur < idx) {
		if (temp >= cfg[cur].temp_high + cfg[cur].temp_high_hys)
			info->cur_temp_index = idx;
	} else if (cur > idx) {
		if (temp < cfg[cur].temp_low - cfg[cur].temp_low_hys)
			info->cur_temp_index = idx;
	}

	mca_log_info("board_temp:%d, cur_temp_index:%d\n", temp, info->cur_temp_index);
}

static void smart_charge_handle_bypass_chg(struct smart_charge_info *info)
{
	struct smartchg_bypass_cfg *cfg;
	int bypass = info->func[SMARTCHG_FUNC_BYPASS].en;
	int data[3] = { 0 };
	int fcc = 0;

	if (!bypass)
		goto out;

	if (strategy_class_fg_ops_get_soc() < (int)info->smart_bypass_entry_soc) {
		mca_log_info("soc not in range, quit bypass mode\n");
		bypass = 0;
		goto out;
	}

	if (info->wls_online) {
		mca_log_info("wlschg online, quit bypass mode\n");
		bypass = 0;
		goto out;
	}

	switch (info->scene) {
	case 8:
	case 11:
	case 28:
	case 58:
	case 61:
	case 78:
		cfg = info->med_lmt_cfg;
		update_smart_bypass_temp_section(info, cfg, info->med_lmt_cnt);
		break;
	case 18:
	case 19:
	case 20:
	case 25:
	case 75:
	case 501:
	case 700:
	case 702:
		cfg = info->high_lmt_cfg;
		update_smart_bypass_temp_section(info, cfg, info->high_lmt_cnt);
		break;
	default:
		cfg = info->low_lmt_cfg;
		update_smart_bypass_temp_section(info, cfg, info->low_lmt_cnt);
		break;
	}

	fcc = cfg[info->cur_temp_index].fcc;
	info->bypass_active = 1;
	if (fcc != info->bypass_fcc) {
		alarm_cancel(&info->bypass_alarm);
		mca_vote(info->set_fcc_votable, "smart_bypass", true, fcc);
		data[0] = info->scene;
		data[1] = fcc;
		data[2] = info->board_temp;
		mca_charge_mievent_report(MIEVENT_SMART_BYPASS, data, ARRAY_SIZE(data));
	}

out:
	mca_log_info("bypass[%d->%d] fcc[%d %d]\n", info->bypass_state, bypass, fcc,
		     info->bypass_fcc);
	if (info->bypass_state != bypass) {
		info->bypass_state = bypass;
		if (!bypass)
			mca_vote(info->set_fcc_votable, "smart_bypass", false, 0);
	}
	if (fcc != info->bypass_fcc)
		info->bypass_fcc = fcc;
}

static void smart_charge_workfunc(struct work_struct *work)
{
	struct smart_charge_info *info = container_of(to_delayed_work(work),
						       struct smart_charge_info, work);
	static bool partition_read_done;
	struct smart_charge_info *g_info;
	struct mca_hwid *hwid;
	int delta = 0;
	u8 mishow;
	int i;

	hwid = mca_get_hwid_info();
	if (!info->online) {
		mca_log_err("adapter is plugout\n");
		return;
	}

	if (info->support_batt_safe_lvl == 1) {
		if (info->batt_safe_activated == 1) {
			if (!partition_read_done && !info->batt_safe_vlim &&
			    !charger_partition_read_batt_safe_vlim(&info->batt_safe_vlim)) {
				partition_read_done = true;
				mca_log_info("batt_safe: read vlim=%d from partition\n",
					     info->batt_safe_vlim);
			}
			if (info->batt_safe_vlim >= 1)
				mca_vote(info->delta_fv_votable, "batt_safe", true,
					 info->batt_safe_vlim);
		}
		if (!info->curr_max_votable)
			info->curr_max_votable = mca_find_votable("curr_max");
	}

	strategy_class_fg_ops_get_cyclecount(&info->cycle_count);
	for (i = 0; i < SMARTCHG_CC_ICHG_ROWS; i++) {
		if (info->cycle_count <= info->cc_ichg_cfg[i].cc_max) {
			delta = info->cc_ichg_cfg[i].delta_ichg;
			break;
		}
	}
	if (delta != info->smart_delta_ichg) {
		info->smart_delta_ichg = delta;
		mca_vote(info->delta_ichg_votable, "batt_health", true, delta);
		mca_log_info("cycle_count %d smart_delta_ichg %d\n", info->cycle_count,
			     info->smart_delta_ichg);
	}

	if (hwid && !hwid->country_version && info->support_csd)
		smart_charge_csd_send_pulse(info);

	if (info->smart_bypass_support)
		smart_charge_handle_bypass_chg(info);

	mishow = 0;
	g_info = global_smartchg_info;
	if (mca_log_get_charge_boot_mode()) {
		charger_partition_get_mishow(&mishow);
		if (mishow == 1)
			mca_vote(g_info->soc_limit_votable, "mishow", true, SMARTCHG_MISHOW_SOC);
	}

	queue_delayed_work(system_wq, &info->work, msecs_to_jiffies(SMARTCHG_WORK_MS));
}

static void smart_charge_sense_chg_workfunc(struct work_struct *work)
{
	struct smart_charge_info *info = container_of(to_delayed_work(work),
						       struct smart_charge_info, sense_chg_work);

	if (info)
		smart_charge_handle_sense_chg(info);
}

static void smart_charge_soc_limit_workfunc(struct work_struct *work)
{
	struct smart_charge_info *info = container_of(to_delayed_work(work),
						       struct smart_charge_info, soc_limit_work);
	const char *client;
	int data[3] = { 0 };
	int soc, decimal;

	if (!info->online) {
		mca_log_err("adapter is plugout, don't handle soc limit\n");
		return;
	}

	if (!info->soc_limit) {
		mca_log_info("disable soc limit\n");
		info->soc_limit_enabled = false;
		smart_charge_set_soc_limit(false);
		return;
	}

	soc = strategy_class_fg_ops_get_soc();
	decimal = strategy_class_fg_ops_get_real_soc_decimal();
	mca_log_info("soc=%d.%02d, soc_limit=%d, enable=%d\n", soc, decimal, info->soc_limit,
		     info->soc_limit_enabled);

	if (soc > info->soc_limit || (soc == info->soc_limit && decimal > 49)) {
		if (!info->soc_limit_enabled) {
			info->soc_limit_enabled = true;
			smart_charge_set_soc_limit(true);
			data[1] = info->soc_limit;
			data[2] = soc;
			client = mca_get_effective_client(info->soc_limit_votable);
			if (client)
				data[0] = !strncmp(client, "batt_emerg", sizeof("batt_emerg"));
			mca_charge_mievent_report(MIEVENT_SOC_LIMIT, data, ARRAY_SIZE(data));
		}
		if (soc >= info->soc_limit + 2) {
			if (info->func[SMARTCHG_FUNC_ENDURANCE].en &&
			    !(info->soc_report_flags & BIT(4))) {
				mca_charge_mievent_report(MIEVENT_ENDURANCE_SOC, &soc, 1);
				info->soc_report_flags |= BIT(4);
			}
			if (info->func[SMARTCHG_FUNC_NAVIGATION].en &&
			    !(info->soc_report_flags & BIT(1))) {
				mca_charge_mievent_report(MIEVENT_NAVIGATION_SOC, &soc, 1);
				info->soc_report_flags |= BIT(1);
			}
		}
	} else if (soc <= info->soc_limit - 5 && info->soc_limit_enabled == 1) {
		info->soc_limit_enabled = false;
		smart_charge_set_soc_limit(false);
	}

	queue_delayed_work(system_wq, &info->soc_limit_work,
			   msecs_to_jiffies(SMARTCHG_SOC_LIMIT_WORK_MS));
}

static void smart_bypass_hold_timer_handler_work(struct work_struct *work)
{
	struct smart_charge_info *info = container_of(work, struct smart_charge_info,
						       bypass_hold_work);

	mca_vote(info->set_fcc_votable, "smart_bypass", false, 0);
}

static void smart_charge_set_screen_status_work(struct work_struct *work)
{
	struct smart_charge_info *info = container_of(work, struct smart_charge_info,
						       screen_status_work);

	platform_class_buckchg_ops_set_screen_status(0, info->screen_on);
}

static enum alarmtimer_restart smart_bypass_hold_timer_handler(struct alarm *alarm,
							       ktime_t now)
{
	struct smart_charge_info *info = container_of(alarm, struct smart_charge_info,
						       bypass_alarm);

	queue_work(system_wq, &info->bypass_hold_work);

	return ALARMTIMER_NORESTART;
}

static int smart_charge_fv_control(struct mca_votable *votable, void *data, int result,
				   const char *client)
{
	static struct mca_smartchg_if_ops *if_ops;
	struct smart_charge_info *info = data;
	int i;

	if (!info)
		return -1;

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->set_delta_fv)
			if_ops->set_delta_fv(if_ops->data, result);
		else
			mca_log_info(" %d %p\n", i, if_ops);
	}

	info->smartchg_delta_fv = result;
	mca_log_err("smartchg_delta_fv %d\n", result);

	return 0;
}

static int smart_charge_ichg_control(struct mca_votable *votable, void *data, int result,
				     const char *client)
{
	static struct mca_smartchg_if_ops *if_ops;
	struct smart_charge_info *info = data;
	int i;

	if (!info)
		return -1;

	info->smartchg_delta_ichg = result;
	mca_log_err("smartchg_delta_ichg %d\n", result);

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->set_delta_ichg)
			if_ops->set_delta_ichg(if_ops->data, result);
	}

	return 0;
}

static int smart_charge_set_fcc_control(struct mca_votable *votable, void *data, int result,
					const char *client)
{
	static struct mca_smartchg_if_ops *if_ops;
	struct smart_charge_info *info = data;
	int i;

	if (!info)
		return -1;

	mca_log_err("smartchg_set_fcc %d\n", result);

	for (i = 0; i < MCA_SMARTCHG_IF_MAX; i++) {
		if_ops = g_mca_smartchg_if_ops[i];
		if (if_ops && if_ops->set_fcc)
			if_ops->set_fcc(if_ops->data, result);
	}

	return 0;
}

static int smart_charge_set_soc_limit_cb(struct mca_votable *votable, void *data, int result,
					 const char *client)
{
	struct smart_charge_info *info = data;

	if (!info)
		return -1;

	if (result >= 1 && result <= 100) {
		info->soc_limit = result;
		cancel_delayed_work_sync(&info->soc_limit_work);
		queue_delayed_work(system_wq, &info->soc_limit_work, 0);
	} else {
		info->soc_limit = 0;
	}

	return 0;
}

/* each wired block holds a header and a counted list of items */
static bool smart_charge_skip_qc_blocks(struct smart_charge_info *info, int *offset, int cnt)
{
	int i;

	for (i = 0; i < cnt; i++) {
		if (*offset < 0 || *offset > SMARTCHG_MMAP_SIZE - SMARTCHG_BAA_QC_HDR_SIZE)
			return false;
		*offset += SMARTCHG_BAA_QC_HDR_SIZE + SMARTCHG_BAA_QC_ITEM_SIZE *
			   *(int *)((u8 *)info->mmap_addr + *offset + 20);
	}

	return *offset >= 0 && *offset <= SMARTCHG_MMAP_SIZE;
}

static void smart_charge_handle_baa_data(struct smart_charge_info *info)
{
	static struct mca_smartchg_if_ops *if_ops;
	int *hdr = info->mmap_addr;
	int offset;

	if (!hdr) {
		mca_log_err("mmap_addr is NULL\n");
		return;
	}

	if_ops = g_mca_smartchg_if_ops[MCA_SMARTCHG_IF_JEITA];
	if (if_ops && if_ops->update_baa_para) {
		mca_log_info("jeita update_baa_para offset: %d, size: %d/%d\n",
			     SMARTCHG_BAA_HDR_SIZE, hdr[3], hdr[4]);
		if_ops->update_baa_para(if_ops->data, (u8 *)info->mmap_addr + SMARTCHG_BAA_HDR_SIZE,
					hdr[3], hdr[4]);
	} else {
		mca_log_err("jeita update_baa_para is null\n");
	}

	offset = SMARTCHG_BAA_HDR_SIZE + SMARTCHG_BAA_JEITA_ITEM_SIZE * (hdr[3] + hdr[4]);
	if_ops = g_mca_smartchg_if_ops[MCA_SMARTCHG_IF_QUICK];
	if (if_ops && if_ops->update_baa_para) {
		mca_log_info("wired qc update_baa_para offset: %d, size: %d/%d\n",
			     offset, hdr[5], hdr[6]);
		if_ops->update_baa_para(if_ops->data, (u8 *)info->mmap_addr + offset,
					hdr[5], hdr[6]);
	} else {
		mca_log_err("wired qc update_baa_para is null\n");
	}

	if (!smart_charge_skip_qc_blocks(info, &offset, hdr[5]) ||
	    !smart_charge_skip_qc_blocks(info, &offset, hdr[6]))
		return;

	if_ops = g_mca_smartchg_if_ops[MCA_SMARTCHG_IF_WLS_QUICK];
	if (if_ops && if_ops->update_baa_para) {
		mca_log_err("wls qc update_baa_para offset: %d, size: %d/%d\n",
			    offset, hdr[7], hdr[8]);
		if_ops->update_baa_para(if_ops->data, (u8 *)info->mmap_addr + offset,
					hdr[7], hdr[8]);
	} else {
		mca_log_err("wls qc update_baa_para is null\n");
	}
}

static int smart_charge_cal_checksum(struct smart_charge_info *info)
{
	int *hdr = info->mmap_addr;
	u8 *data = info->mmap_addr;
	int len = min(hdr[2], SMARTCHG_MMAP_SIZE);
	int sum = 0;
	int i;

	mca_log_err("header: %d, %d, %d; %d, %d; %d, %d; %d, %d\n", hdr[0], hdr[1], hdr[2],
		    hdr[3], hdr[4], hdr[5], hdr[6], hdr[7], hdr[8]);
	for (i = 4; i < len; i++)
		sum += data[i];
	mca_log_err("cal checksum %d, origin checksum %d\n", sum, hdr[0]);

	return sum;
}

static void smart_charge_handle_mmap_data(struct smart_charge_info *info)
{
	int *hdr = info->mmap_addr;

	if (smart_charge_cal_checksum(info) != hdr[0]) {
		mca_log_err("checksum failed\n");
		return;
	}

	if (info->enable_fv_dec_by_cc)
		smart_charge_handle_baa_data(info);
}

static long smart_charge_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct smart_charge_info *info = file->private_data;
	unsigned long ret;

	if (cmd != SMARTCHG_IOCTL_SET_DATA) {
		mca_log_err("invalid cmd\n");
		return -EINVAL;
	}

	if (!info || !info->mmap_addr) {
		mca_log_err("mmap addr is null\n");
		return -EINVAL;
	}

	ret = copy_from_user(info->mmap_addr, (void __user *)arg, SMARTCHG_MMAP_SIZE);
	mca_log_info("data ret = %d\n", (int)ret);
	if (ret)
		return -EINVAL;

	return 0;
}

static int smart_charge_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct smart_charge_info *info = file->private_data;
	unsigned long size;
	int ret;

	if (!info || !info->mmap_addr || info->mapped) {
		mca_log_err("map addr error\n");
		return -1;
	}

	size = vma->vm_end - vma->vm_start;
	if (size > SMARTCHG_MMAP_SIZE) {
		mca_log_err("map addr len error\n");
		return -1;
	}

	vma->vm_page_prot = pgprot_noncached(vma->vm_page_prot);
	ret = remap_pfn_range(vma, vma->vm_start, virt_to_phys(info->mmap_addr) >> PAGE_SHIFT,
			      size, vma->vm_page_prot);
	mca_log_err("vma start 0x%x, prot %d\n", (unsigned int)vma->vm_start,
		    (int)pgprot_val(vma->vm_page_prot));
	info->mapped = 1;
	if (ret) {
		mca_log_err("remap pfn failed %d\n", ret);
		return ret;
	}

	return 0;
}

static int smart_charge_file_open(struct inode *inode, struct file *file)
{
	struct smart_charge_info *info = container_of(inode->i_cdev, struct smart_charge_info,
						       cdev);

	if (info->mmap_addr)
		return 0;

	info->mmap_addr = kzalloc(SMARTCHG_MMAP_SIZE, GFP_KERNEL);
	if (!info->mmap_addr)
		return -1;

	mca_log_err("malloc memery succ\n");
	file->private_data = info;

	return 0;
}

static int smart_charge_file_close(struct inode *inode, struct file *file)
{
	struct smart_charge_info *info = container_of(inode->i_cdev, struct smart_charge_info,
						       cdev);

	if (info && info->mmap_addr) {
		smart_charge_handle_mmap_data(info);
		info->mapped = 0;
		kfree(info->mmap_addr);
		info->mmap_addr = NULL;
	}

	mca_log_err("release memery succ\n");

	return 0;
}

static const struct file_operations g_smt_chg_file_ops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = smart_charge_ioctl,
	.compat_ioctl = smart_charge_ioctl,
	.mmap = smart_charge_mmap,
	.open = smart_charge_file_open,
	.release = smart_charge_file_close,
};

static int smart_charge_parse_bypass_cfg(struct device_node *np, const char *name,
					 struct smartchg_bypass_cfg *cfg, int *cnt)
{
	int len, ret;

	len = mca_parse_dts_u32_count(np, name, SMARTCHG_BYPASS_ROWS, 5);
	if (len < 0)
		return len;

	*cnt = len / 5;
	ret = mca_parse_dts_u32_array(np, name, (u32 *)cfg, len);

	return ret < 0 ? 1 : 0;
}

static int smart_charge_parse_dt(struct smart_charge_info *info, struct device_node *np)
{
	u32 cc_ichg[SMARTCHG_CC_ICHG_ROWS * 2] = { 0 };
	int len, ret, i;

	mca_parse_dts_u32(np, "cell_type", &info->cell_type, 1);
	mca_parse_dts_u32(np, "enable_fv_dec_by_cc", &info->enable_fv_dec_by_cc, 0);
	mca_parse_dts_u32(np, "support_csd", &info->support_csd, 0);
	info->support_sensechg_v2 = of_property_read_bool(np, "support_sensechg_v2");
	info->support_cc_ichg = of_property_read_bool(np, "support_cc_ichg");
	if (info->support_cc_ichg) {
		len = mca_parse_dts_u32_count(np, "cc_ichg_cfg", SMARTCHG_CC_ICHG_ROWS, 2);
		if (len < 0) {
			mca_log_err("parse cc_ichg_cfg failed\n");
			return -1;
		}

		ret = mca_parse_dts_u32_array(np, "cc_ichg_cfg", cc_ichg, ARRAY_SIZE(cc_ichg));
		if (ret) {
			mca_log_err(" parse cc_ichg_cfg failed\n");
			return -1;
		}

		for (i = 0; i < len / 2 && i < SMARTCHG_CC_ICHG_ROWS; i++) {
			info->cc_ichg_cfg[i].cc_max = cc_ichg[2 * i];
			info->cc_ichg_cfg[i].delta_ichg = cc_ichg[2 * i + 1];
			mca_log_info("cc_max: %d, delta_ichg: %d\n", info->cc_ichg_cfg[i].cc_max,
				     info->cc_ichg_cfg[i].delta_ichg);
		}
	}

	mca_parse_dts_u32(np, "smart_bypass_support", &info->smart_bypass_support, 0);
	if (info->smart_bypass_support) {
		mca_parse_dts_u32(np, "smart_bypass_entry_soc", &info->smart_bypass_entry_soc, 0);

		ret = smart_charge_parse_bypass_cfg(np, "smart_bypass_high_lmt_cfg",
						    info->high_lmt_cfg, &info->high_lmt_cnt);
		if (ret < 0)
			mca_log_err("parse smart_bypass_high_lmt_cfg failed\n");
		if (ret)
			return -1;

		ret = smart_charge_parse_bypass_cfg(np, "smart_bypass_med_lmt_cfg",
						    info->med_lmt_cfg, &info->med_lmt_cnt);
		if (ret < 0)
			mca_log_err("parse smart_bypass_med_lmt_cfg failed\n");
		if (ret)
			return -1;

		ret = smart_charge_parse_bypass_cfg(np, "smart_bypass_low_lmt_cfg",
						    info->low_lmt_cfg, &info->low_lmt_cnt);
		if (ret < 0)
			mca_log_err("parse smart_bypass_low_lmt_cfg failed\n");
		if (ret)
			return -1;
	}

	info->support_batt_safe_lvl = of_property_read_bool(np, "support_batt_safe_lvl");

	return 0;
}

static int smart_charge_init_voter(struct smart_charge_info *info)
{
	info->delta_fv_votable = mca_create_votable("smartchg_delta_fv", MCA_VOTE_SUM,
						    smart_charge_fv_control, 0, info);
	if (IS_ERR(info->delta_fv_votable)) {
		mca_log_err("smartchg_delta_fv voteable failed\n");
		return -1;
	}

	info->delta_ichg_votable = mca_create_votable("smartchg_delta_ichg", MCA_VOTE_SUM,
						      smart_charge_ichg_control, 0, info);
	if (IS_ERR(info->delta_ichg_votable)) {
		mca_log_err("smartchg_delta_ichg voteable failed\n");
		return -1;
	}

	info->set_fcc_votable = mca_create_votable("smartchg_set_fcc", MCA_VOTE_MIN,
						   smart_charge_set_fcc_control, 0, info);
	if (IS_ERR(info->set_fcc_votable)) {
		mca_log_err("smartchg_fcc_voter voteable failed\n");
		return -1;
	}

	info->soc_limit_votable = mca_create_votable("soc_limit", MCA_VOTE_MIN,
						     smart_charge_set_soc_limit_cb,
						     SMARTCHG_SOC_LIMIT_DEFAULT, info);
	if (IS_ERR(info->soc_limit_votable)) {
		mca_log_err("create soc_limit_voter voteable failed\n");
		return -1;
	}

	return 0;
}

static int smart_charge_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct smart_charge_info *info;
	struct device_node *np;
	int usb_online = 0, wls_online = 0;
	int ret;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}

	platform_set_drvdata(pdev, info);
	np = pdev->dev.of_node;
	info->dev = &pdev->dev;
	global_smartchg_info = info;

	if (smart_charge_parse_dt(info, np)) {
		mca_log_err("parse dt failed\n");
		return -1;
	}

	mca_sysfs_init_attrs(smartchg_sysfs_attrs, smartchg_sysfs_field_tbl,
			     ARRAY_SIZE(smartchg_sysfs_field_tbl));
	mca_sysfs_create_link_group("charger", "smart_charge", info->dev,
				    &smartchg_sysfs_attr_group);

	if (smart_charge_init_voter(info)) {
		mca_log_err("init voter err\n");
		return -1;
	}

	if (info->support_batt_safe_lvl == 1)
		info->curr_max_votable = mca_find_votable("curr_max");

	mca_strategy_ops_register(STRATEGY_SMART_CHG, mca_smart_charge_process_event, NULL, NULL,
				  info);

	info->panel_nb.notifier_call = smart_charge_panel_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, &info->panel_nb);
	info->thermal_nb.notifier_call = smart_charge_thermal_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_THERMAL, &info->thermal_nb);

	INIT_DELAYED_WORK(&info->work, smart_charge_workfunc);
	INIT_DELAYED_WORK(&info->sense_chg_work, smart_charge_sense_chg_workfunc);
	INIT_DELAYED_WORK(&info->soc_limit_work, smart_charge_soc_limit_workfunc);
	INIT_WORK(&info->bypass_hold_work, smart_bypass_hold_timer_handler_work);
	INIT_WORK(&info->screen_status_work, smart_charge_set_screen_status_work);
	alarm_init(&info->bypass_alarm, ALARM_BOOTTIME, smart_bypass_hold_timer_handler);

	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb_online);
	mca_strategy_func_get_status(STRATEGY_WLS_BASIC, STRATEGY_STATUS_ONLINE, &wls_online);

	ret = alloc_chrdev_region(&info->devno, 0, 1, "smart_charge");
	if (ret) {
		mca_log_err("alloc chrdev num failed\n");
		return ret;
	}

	cdev_init(&info->cdev, &g_smt_chg_file_ops);
	info->cdev.owner = THIS_MODULE;
	if (cdev_add(&info->cdev, info->devno, 1)) {
		mca_log_err("cdev add failed\n");
		goto err_region;
	}

	info->class = class_create("smart_charge");
	if (!info->class) {
		mca_log_err("create smart charge class failed\n");
		goto err_cdev;
	}

	info->cdev_dev = device_create(info->class, NULL, info->devno, NULL, "smart_charge_cdev");
	if (!info->cdev_dev) {
		mca_log_err("create smart charge device failed\n");
		goto err_class;
	}

	if (usb_online || wls_online) {
		info->online = 1;
		queue_delayed_work(system_wq, &info->work, 0);
	}

	info->scene_ext = -1;
	mca_log_info("done\n");

	return 0;

err_class:
	class_destroy(info->class);
err_cdev:
	cdev_del(&info->cdev);
err_region:
	unregister_chrdev_region(info->devno, 1);

	return -1;
}

static void smart_charge_remove(struct platform_device *pdev)
{
	struct smart_charge_info *info = platform_get_drvdata(pdev);

	unregister_chrdev_region(info->devno, 1);
	cdev_del(&info->cdev);
	device_destroy(info->class, info->devno);
	class_destroy(info->class);
	mca_sysfs_remove_link_group("charger", "smart_charge", &pdev->dev,
				    &smartchg_sysfs_attr_group);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_PANEL, &info->panel_nb);
}

static const struct of_device_id match_table[] = {
	{ .compatible = "xiaomi,smart_charge" },
	{},
};

static struct platform_driver smart_charge_driver = {
	.driver = {
		.name = "smart_charge",
		.of_match_table = match_table,
	},
	.probe = smart_charge_probe,
	.remove = smart_charge_remove,
};

module_platform_driver(smart_charge_driver);

MODULE_DESCRIPTION("smart charge driver");
MODULE_AUTHOR("liuzhengqing@xiaomi.com");
MODULE_LICENSE("GPL v2");
