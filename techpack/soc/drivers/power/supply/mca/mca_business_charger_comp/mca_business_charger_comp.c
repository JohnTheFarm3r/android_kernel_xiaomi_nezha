// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charger business logic: registers the usb and wireless power supplies, passes mca events to the
 * charging strategies on a dedicated thread and reports the charger type and quick charge icon.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_business_charger"

#define usb_psy_err(fmt, ...) \
	__mca_log_err("[charger_usb_psy]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define wls_psy_err(fmt, ...) \
	__mca_log_err("[mca_charger_wireless_psy]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

enum mca_strategy_type {
	STRATEGY_BUCKCHG,
	STRATEGY_QUICKCHG,
	STRATEGY_WIRELESS,
	STRATEGY_QUICK_WIRELESS,
	STRATEGY_WIRELESS_REVCHG,
	STRATEGY_CHARGER_THERMAL,
	STRATEGY_FG,
	STRATEGY_JEITA,
	STRATEGY_SMART_CHARGE,
	STRATEGY_BMD,
};

enum mca_strategy_status {
	STRATEGY_STATUS_ONLINE = 0,
	STRATEGY_STATUS_INIT_DONE = 1,
	STRATEGY_STATUS_QC_TYPE = 4,
	STRATEGY_STATUS_POWER_MAX = 9,
	STRATEGY_STATUS_CHG_ENABLE = 10,
	STRATEGY_STATUS_CHG_MODE = 11,
	STRATEGY_STATUS_VBUS = 12,
	STRATEGY_STATUS_IBUS = 13,
};

enum mca_event_type {
	MCA_EVENT_TYPE_CONNECT = 0,
	MCA_EVENT_TYPE_CHARGER_TYPE = 1,
	MCA_EVENT_TYPE_CP_INFO = 3,
	MCA_EVENT_TYPE_HW_INFO = 4,
	MCA_EVENT_TYPE_CHG_STATUS = 5,
	MCA_EVENT_TYPE_DEBUG = 9,
};

enum business_event {
	EV_USB_DISCONNECT = 0,
	EV_USB_CONNECT = 1,
	EV_WLS_DISCONNECT = 2,
	EV_WLS_CONNECT = 3,
	EV_BC12_DONE = 4,
	EV_CHARGER_TYPE = 5,
	EV_PD_VERIFY_START = 6,
	EV_PD_VERIFY_DONE = 7,
	EV_ICON_UPDATE = 21,
	EV_MIEVENT_24 = 24,
	EV_VACC = 25,
	EV_MIEVENT_26 = 26,
	EV_MIEVENT_30 = 30,
	EV_MIEVENT_31 = 31,
	EV_CP_CBOOT_SHORT = 33,
	EV_CP_TDIE = 36,
	EV_ANTIBURN = 37,
	EV_BATT_BTB = 38,
	EV_BATT_AUTH_PASS = 39,
	EV_HW_40 = 40,
	EV_HW_41 = 41,
	EV_LPD_STATUS = 42,
	EV_PMIC_INIT_DONE = 43,
	EV_RP_SHORT_VBUS = 44,
	EV_VBAT_OVP = 45,
	EV_IBAT_OCP = 46,
	EV_QUICK_REVCHG = 47,
	EV_CALC_VACC = 50,
	EV_USB_PSY_CHANGED = 51,
	EV_CHG_STS_52 = 52,
	EV_CHG_STS_53 = 53,
	EV_SOC_LIMIT = 54,
	EV_DTPT = 55,
	EV_CSD_PULSE = 56,
	EV_EU_MODEL = 58,
	EV_PLATE_SHOCK = 59,
	EV_START_QUICK_REVCHG = 60,
	EV_REVCHG_BCL = 61,
	EV_ALLOW_CHARGE = 62,
	EV_SNK_POWER_SUSPEND = 70,
	EV_USB_SUSPEND = 71,
	EV_OTG_PRESENT = 74,
	EV_DEBUG_DOUBLE85 = 76,
	EV_DEBUG_REMOVE_TEMP_LIMIT = 77,
	EV_DEBUG_MEMORY_TEST = 78,
	EV_DEBUG_SOC_LIMIT = 79,
};

enum mca_mievent_id {
	MIEVENT_USB_FLOAT = 2,
	MIEVENT_RP_SHORT_VBUS = 3,
	MIEVENT_LPD = 4,
	MIEVENT_26 = 5,
	MIEVENT_31 = 6,
	MIEVENT_VACC = 7,
	MIEVENT_30 = 8,
	MIEVENT_24 = 9,
	MIEVENT_CID = 11,
	MIEVENT_CP_TDIE = 25,
};

/* adapter types reported by the protocol class */
#define ADAPTER_USB_FLOAT	4
#define ADAPTER_HVDCP		5
#define ADAPTER_PD_PPS		11
#define ADAPTER_PD_VERIFIED	12

#define PROTOCOL_PORT_PD	0
#define PROTOCOL_PORT_BC12	5

#define CHARGER_FLAG_BATT_AUTH_FAIL	BIT(0)
#define CHARGER_FLAG_BATT_MISSING	BIT(1)
#define CHARGER_FLAG_COLD		BIT(2)
#define CHARGER_FLAG_OVERHEAT		BIT(3)

#define PROPERTY_MAX		5
#define PROPERTY_LEN		50
#define DEBUG_CTRL_NAME_LEN	20
#define DEBUG_CTRL_MAX_VAL	5
#define UEVENT_LEN		500

struct mca_votable;

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct mca_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

struct mca_debugfs_attr_info {
	const char *name;
	u16 mode;
	int attr_id;
	ssize_t (*show)(void *data, char *buf);
	ssize_t (*store)(void *data, const char *buf, size_t count);
};

struct mca_debugfs_attr_data {
	const struct mca_debugfs_attr_info *attr;
	void *private;
};

struct charger_usb_psy {
	struct device *dev;
	struct power_supply_desc *desc;
	struct power_supply *psy;
	struct power_supply *batt_psy;
	struct mca_votable *input_suspend;
	int present;
	int online;
	int allow_charge;
	int antiburn;
};

struct charger_wls_psy {
	struct device *dev;
	struct power_supply_desc *desc;
	struct power_supply *psy;
	struct power_supply *batt_psy;
	int present;
	int online;
	int curr;
	int volt;
};

struct business_event_node {
	struct list_head list;
	int event;
	void *data;
};

struct debug_ctrl {
	char name[DEBUG_CTRL_NAME_LEN];
	int count;
	int val[DEBUG_CTRL_MAX_VAL];
};

struct charger_property {
	char name[PROPERTY_LEN];
	char value[PROPERTY_LEN];
};

struct business_charger {
	struct device *dev;
	struct charger_usb_psy *usb;
	struct charger_wls_psy *wls;
	struct notifier_block connect_nb;
	struct notifier_block type_nb;
	struct notifier_block hw_nb;
	struct notifier_block chg_sts_nb;
	struct notifier_block cp_info_nb;
	struct notifier_block debug_nb;
	struct list_head event_list;
	spinlock_t event_lock;
	wait_queue_head_t wait_que;
	struct task_struct *event_thread;
	struct wakeup_source *charger_ws;
	struct wakeup_source *revchg_ws;
	struct delayed_work wls_report_status_work;
	struct delayed_work wls_delay_enable_rx_work;
	struct delayed_work wls_reset_rx_work;
	struct delayed_work report_qc_type_work;
	struct delayed_work rerun_usb_sns_work;
	struct delayed_work pmic_init_done_work;
	u32 flags;
	int qc_icon;
	int power_max;
	int usb_online;
	int bc12_type;
	int pd_type;
	int real_type;
	int event_pending;
	int wls_online;
	int wls_type;
	int no_wakelock;
	int eu_model;
	int plate_shock;
	int start_quick_revchg;
	int revchg_bcl;
	int handle_state;
	int stop_handle_charge;
	u32 support_wls;
	int verify_done;
	ktime_t cid_time;
	u8 cid_status;
	u32 cp_type;
	int otg_present;
	bool otg_wls_mutex;
};

extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type, struct notifier_block *nb) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_debugfs_create_group(const char *name, struct mca_debugfs_attr_info *attrs,
				    int num, void *private) __weak;
extern int mca_log_charge_log_register(int type, struct mca_charge_log_ops *ops,
				       void *data) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_get_client_vote(struct mca_votable *votable, const char *client) __weak;
extern int mca_strategy_func_get_status(int type, int status, void *val) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int mca_strategy_func_set_config(int type, int cfg, int value) __weak;
extern bool mca_strategy_is_support_pps_100w(void) __weak;
extern int mca_charge_mievent_report(int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int id, int state) __weak;
extern int mca_bmd_force_detection(void) __weak;
extern int connector_antiburn_is_triggered(void) __weak;
extern bool lpd_is_charging_limit(void) __weak;
extern int charger_partition_write_double85(int val) __weak;
extern int charger_partition_write_remove_temp_limit(int val) __weak;
extern int charger_partition_write_memory_test(int val) __weak;
extern int charger_partition_write_soc_limit(int val) __weak;
extern int charger_partition_write_eu_model(int val) __weak;
extern int protocol_class_get_adapter_type(int port, int *type) __weak;
extern int protocol_class_get_adapter_max_power(int port, int *power) __weak;
extern int protocol_class_pd_get_port_num(void) __weak;
extern int protocol_class_pd_get_pd_verifed(int port, int *val) __weak;
extern int protocol_class_pd_get_cid_status(int port, u8 *val) __weak;
extern int protocol_class_pd_get_otg_plugin_status(int port, u8 *val) __weak;
extern int platform_class_buckchg_ops_get_bus_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_bus_curr(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_usb_sns_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_otg_wls_mutex(int role, bool *val) __weak;
extern int platform_class_buckchg_ops_is_init_ok(int role) __weak;
extern int platform_class_buckchg_ops_set_too_hot_limit(int role, bool en) __weak;
extern int platform_class_cp_get_battery_voltage(int role, int *val) __weak;
extern int platform_class_cp_get_tdie(int role, int *val) __weak;
extern int platform_class_wireless_set_enable_mode(int role, int mode, bool en) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;

static const char * const power_supply_usb_type_text[] = {
	"Unknown", "SDP", "CDP", "DCP", "USB_FLOAT", "HVDCP", "HVDCP_3", "HVDCP_3_B",
	"HVDCP_3P5", "C", "PD", "PD_PPS", "PD_PPS", "Unknown", "ACA", "DCP",
};

/* power supply type of the usb supply for adapter types 1 to 15 */
static const int usb_psy_type_map[] = {
	POWER_SUPPLY_TYPE_USB, POWER_SUPPLY_TYPE_USB_CDP, POWER_SUPPLY_TYPE_USB_DCP,
	POWER_SUPPLY_TYPE_USB_DCP, POWER_SUPPLY_TYPE_USB_DCP, POWER_SUPPLY_TYPE_USB_DCP,
	POWER_SUPPLY_TYPE_USB_DCP, POWER_SUPPLY_TYPE_USB_DCP, POWER_SUPPLY_TYPE_USB_PD,
	POWER_SUPPLY_TYPE_USB_PD, POWER_SUPPLY_TYPE_USB_PD, POWER_SUPPLY_TYPE_USB_PD,
	POWER_SUPPLY_TYPE_UNKNOWN, POWER_SUPPLY_TYPE_USB_ACA, POWER_SUPPLY_TYPE_USB_DCP,
};

/* quick charge icon for adapter types from HVDCP up to PD_PPS */
static const int qc_icon_map[] = { 1, 1, 2, 2, 0, 1, 1 };

/* the size of the data each event carries */
static const int chg_sts_data_len[] = { 4, 4, 4, 0, 4 };

enum debug_ctrl_id {
	DEBUG_CTRL_DOUBLE85,
	DEBUG_CTRL_REMOVE_TEMP_LIMIT,
	DEBUG_CTRL_SOC_LIMIT,
	DEBUG_CTRL_MEMORY_TEST,
};

static struct debug_ctrl g_debug_ctrl[] = {
	[DEBUG_CTRL_DOUBLE85] = { .name = "double85", .count = 1 },
	[DEBUG_CTRL_REMOVE_TEMP_LIMIT] = { .name = "remove_temp_limit", .count = 1 },
	[DEBUG_CTRL_SOC_LIMIT] = { .name = "soc_limit", .count = 2 },
	[DEBUG_CTRL_MEMORY_TEST] = { .name = "memory_test", .count = 1 },
};

static struct charger_property g_property[PROPERTY_MAX];
static int g_property_count;

static void business_charger_report_uevent(const char *msg)
{
	struct mca_event_uevent uevent = {
		.msg = msg,
		.len = strlen(msg),
	};

	mca_event_report_uevent(&uevent);
}

static void business_charger_batt_psy_changed(struct power_supply **batt_psy)
{
	if (!*batt_psy)
		*batt_psy = power_supply_get_by_name("battery");
	if (*batt_psy)
		power_supply_changed(*batt_psy);
}

static void business_usb_psy_event_process(struct charger_usb_psy *usb)
{
	if (usb)
		power_supply_changed(usb->psy);
}

static void business_charger_update_usb_psy(int real_type, struct charger_usb_psy *usb)
{
	if (real_type >= 1 && real_type <= ARRAY_SIZE(usb_psy_type_map))
		usb->desc->type = usb_psy_type_map[real_type - 1];
	else
		usb->desc->type = POWER_SUPPLY_TYPE_UNKNOWN;
	power_supply_changed(usb->psy);
	business_charger_batt_psy_changed(&usb->batt_psy);
}

static void business_charger_update_wireless_psy(struct charger_wls_psy *wls)
{
	power_supply_changed(wls->psy);
	business_charger_batt_psy_changed(&wls->batt_psy);
}

/* last: the highest adapter type that has its own icon in this context */
static int business_charger_qc_icon(int real_type, int last)
{
	if (real_type < ADAPTER_HVDCP || real_type > last)
		return 0;

	return qc_icon_map[real_type - ADAPTER_HVDCP];
}

static void business_charger_report_wired_quick_charge_type(struct business_charger *charger,
							    int icon)
{
	union power_supply_propval health = { 0 };
	char msg[UEVENT_LEN] = { 0 };

	charger->qc_icon = icon;
	if (charger->usb && charger->usb->batt_psy) {
		power_supply_get_property(charger->usb->batt_psy, POWER_SUPPLY_PROP_HEALTH, &health);
		if (health.intval == POWER_SUPPLY_HEALTH_OVERHEAT) {
			charger->flags |= CHARGER_FLAG_OVERHEAT;
			goto force_normal;
		}
		if (health.intval == POWER_SUPPLY_HEALTH_COLD) {
			charger->flags |= CHARGER_FLAG_COLD;
			goto force_normal;
		}
	}

	charger->flags &= ~(CHARGER_FLAG_COLD | CHARGER_FLAG_OVERHEAT);
	if (!charger->flags)
		goto report;

force_normal:
	mca_log_info("force normal icon 0x%x", charger->flags);
	icon = 0;
report:
	snprintf(msg, sizeof(msg), "POWER_SUPPLY_QUICK_CHARGE_TYPE=%d", icon);
	business_charger_report_uevent(msg);
}

static void update_usb_pd_type(struct business_charger *charger)
{
	static int last_type;
	int type;

	protocol_class_get_adapter_type(PROTOCOL_PORT_BC12, &charger->bc12_type);
	protocol_class_get_adapter_type(PROTOCOL_PORT_PD, &charger->pd_type);
	mca_log_info("last_bc12_type = %d, bc12_type = %d, pd_type = %d\n", last_type,
		     charger->bc12_type, charger->pd_type);

	if (charger->usb_online)
		type = charger->pd_type ? charger->pd_type : charger->bc12_type;
	else
		type = 0;
	if (type == last_type)
		return;

	mca_log_info("real_type changed: %d => %d\n", last_type, type);
	charger->real_type = type;
	business_charger_update_usb_psy(type, charger->usb);
	if (charger->real_type == ADAPTER_USB_FLOAT)
		mca_charge_mievent_report(MIEVENT_USB_FLOAT, NULL, 0);
	last_type = type;
}

static void business_charger_process_usb_sns_func(struct business_charger *charger, int event,
						  int present)
{
	mca_log_info("usb_resent: %d\n", present);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, event, present);
	if (present)
		platform_class_wireless_set_enable_mode(0, 2, false);
	else
		schedule_delayed_work(&charger->wls_delay_enable_rx_work, msecs_to_jiffies(1500));
}

static void business_charger_process_online_change(struct business_charger *charger, int event)
{
	static const int types[] = {
		STRATEGY_BUCKCHG, STRATEGY_QUICKCHG, STRATEGY_JEITA, STRATEGY_FG,
		STRATEGY_SMART_CHARGE, STRATEGY_CHARGER_THERMAL, STRATEGY_BMD,
	};
	static int active_flag;
	union power_supply_propval wls_online = { 0 };
	int i;

	power_supply_get_property(charger->wls->psy, POWER_SUPPLY_PROP_ONLINE, &wls_online);
	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE,
				     &charger->usb_online);
	mca_log_info("online %d\n", charger->usb_online);
	active_flag = charger->usb_online;
	if (active_flag) {
		if (!charger->no_wakelock) {
			mca_log_info("stay wake lock\n");
			__pm_stay_awake(charger->charger_ws);
			event = EV_USB_CONNECT;
		}
	} else {
		charger->pd_type = 0;
		charger->real_type = 0;
		charger->no_wakelock = 0;
		charger->qc_icon = 0;
		charger->power_max = 0;
		charger->verify_done = 0;
		__pm_relax(charger->charger_ws);
		mca_charge_mievent_set_state(0, 0);
		mca_log_info("relax wake lock\n");
		event = EV_USB_DISCONNECT;
	}

	update_usb_pd_type(charger);
	business_charger_process_usb_sns_func(charger, event, active_flag);
	for (i = 0; i < ARRAY_SIZE(types); i++)
		mca_strategy_func_process(types[i], event, active_flag);

	if (active_flag) {
		mca_strategy_func_process(STRATEGY_BUCKCHG, EV_CHARGER_TYPE, charger->real_type);
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_CHARGER_TYPE, charger->real_type);
	} else if (!wls_online.intval) {
		business_charger_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=0");
	}
}

static void business_charger_process_wireless_online_change(struct business_charger *charger,
							    int event)
{
	static const int types[] = {
		STRATEGY_WIRELESS_REVCHG, STRATEGY_WIRELESS, STRATEGY_QUICK_WIRELESS, STRATEGY_JEITA,
		STRATEGY_FG, STRATEGY_SMART_CHARGE, STRATEGY_CHARGER_THERMAL, STRATEGY_BMD,
	};
	static int wls_active_flag;
	union power_supply_propval val = { 0 };
	int i;

	mca_strategy_func_get_status(STRATEGY_WIRELESS, STRATEGY_STATUS_ONLINE,
				     &charger->wls_online);
	mca_log_info("wireless online %d\n", charger->wls_online);
	if (wls_active_flag == charger->wls_online)
		return;

	wls_active_flag = charger->wls_online;
	if (wls_active_flag) {
		if (!charger->no_wakelock) {
			mca_log_info("stay wake lock\n");
			__pm_stay_awake(charger->charger_ws);
			event = EV_WLS_CONNECT;
		}
		val.intval = charger->wls_online;
		if (power_supply_set_property(charger->wls->psy, POWER_SUPPLY_PROP_ONLINE, &val) < 0)
			mca_log_err("failed to set wls_online");
		cancel_delayed_work_sync(&charger->wls_report_status_work);
		business_charger_update_wireless_psy(charger->wls);
		mca_strategy_func_process(STRATEGY_BUCKCHG, event, wls_active_flag);
	} else {
		charger->wls_type = 0;
		mca_log_info("relax wake lock\n");
		mca_charge_mievent_set_state(0, 0);
		event = EV_WLS_DISCONNECT;
		/* the offline state reaches the wireless supply and the buck strategy later */
		schedule_delayed_work(&charger->wls_report_status_work, msecs_to_jiffies(2000));
	}

	for (i = 0; i < ARRAY_SIZE(types); i++)
		mca_strategy_func_process(types[i], event, wls_active_flag);
}

static void business_charger_update_icon(struct business_charger *charger)
{
	if (charger->real_type == ADAPTER_PD_PPS || charger->real_type == ADAPTER_PD_VERIFIED)
		schedule_delayed_work(&charger->report_qc_type_work, 0);
	else if (charger->usb_online)
		business_charger_report_wired_quick_charge_type(charger,
			business_charger_qc_icon(charger->real_type, ADAPTER_PD_PPS - 1));
}

static void business_charger_process_handle_logic(struct business_charger *charger)
{
	static int last_handle_state, last_stop_handle_charge;
	int stop = charger->stop_handle_charge;
	int state = charger->handle_state;
	bool keep;
	int allow;

	if (last_stop_handle_charge && !stop && state)
		allow = 0;
	else if (!stop || last_stop_handle_charge == stop)
		allow = -1;
	else
		allow = 1;
	keep = last_handle_state == state || !state || stop;
	if (last_handle_state && !state)
		allow = 1;
	if (!keep)
		allow = 0;

	mca_log_info("last_allow_charge = %d, last_handle_state = %d, last_stop_handle_charge = %d, allow_charge = %d, handle_state = %d, stop_handle_charge = %d\n",
		     charger->usb->allow_charge, last_handle_state, last_stop_handle_charge, allow,
		     state, stop);
	last_handle_state = charger->handle_state;
	last_stop_handle_charge = charger->stop_handle_charge;
	if (allow == -1 || allow == charger->usb->allow_charge)
		return;

	charger->usb->allow_charge = allow;
	business_usb_psy_event_process(charger->usb);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_ALLOW_CHARGE, allow);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_ALLOW_CHARGE, allow);
	if (allow) {
		if (charger->real_type != ADAPTER_PD_VERIFIED && charger->usb_online)
			business_charger_report_wired_quick_charge_type(charger,
				business_charger_qc_icon(charger->real_type, ADAPTER_PD_PPS));
		if (charger->usb_online) {
			mca_log_info("stay wake lock\n");
			__pm_stay_awake(charger->charger_ws);
			return;
		}
	} else if (charger->real_type) {
		business_charger_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=0");
	}
	mca_log_info("relax wake lock\n");
	__pm_relax(charger->charger_ws);
}

static int business_charger_property_getprop(const char *name, char *value)
{
	int i;

	if (!name || !value)
		return -1;

	for (i = 0; i < g_property_count; i++) {
		if (!strcmp(g_property[i].name, name)) {
			strscpy(value, g_property[i].value, PROPERTY_LEN);
			return 0;
		}
	}

	return -1;
}

static bool endswith(const char *str, const char *suffix)
{
	size_t len = strlen(str), slen = strlen(suffix);

	return len >= slen && !strcmp(str + len - slen, suffix);
}

static bool business_charger_is_region_in(const char *region)
{
	static const char * const region_list[] = {
		"SA", "UA", "RS", "ME", "AL", "MK", "MD", "BA", "TR",
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(region_list); i++) {
		mca_log_info("region_list[%d]: %s, region: %s\n", i, region_list[i], region);
		if (!strcmp(region_list[i], region))
			return true;
	}

	return false;
}

static void business_charger_check_eu_model(void)
{
	char name[PROPERTY_LEN] = { 0 }, region[PROPERTY_LEN] = { 0 };
	int eu_model = 0;

	if (!business_charger_property_getprop("ro.product.name", name)) {
		mca_log_info("product_name: %s\n", name);
		if (endswith(name, "_eea") || endswith(name, "_tr"))
			eu_model = 1;
		else if (endswith(name, "_global") &&
			 !business_charger_property_getprop("persist.vendor.region.charger", region))
			eu_model = business_charger_is_region_in(region);
	}

	mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, EV_EU_MODEL, &eu_model);
	mca_log_info("product_name: %s, contry_region: %s, is_eu_model: %d\n", name, region,
		     eu_model);
}

static void business_charger_process_pmic_init_done(struct business_charger *charger)
{
	mca_log_err("pmic init done\n");
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_PMIC_INIT_DONE, 1);
	mca_strategy_func_process(STRATEGY_WIRELESS, EV_PMIC_INIT_DONE, 1);
	mca_strategy_func_process(STRATEGY_FG, EV_PMIC_INIT_DONE, 1);
	if (charger->support_wls)
		schedule_delayed_work(&charger->wls_reset_rx_work, 0);
}

static void business_charger_process_charger_type(struct business_charger *charger)
{
	ktime_t now = ktime_get_boottime();
	u8 cid_status = 0;

	update_usb_pd_type(charger);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_CHARGER_TYPE, charger->real_type);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_CHARGER_TYPE, charger->real_type);
	mca_strategy_func_process(STRATEGY_FG, EV_CHARGER_TYPE, charger->real_type);
	mca_strategy_func_process(STRATEGY_CHARGER_THERMAL, EV_CHARGER_TYPE, charger->real_type);
	if (charger->real_type != ADAPTER_PD_VERIFIED && charger->usb_online)
		business_charger_report_wired_quick_charge_type(charger,
			business_charger_qc_icon(charger->real_type, ADAPTER_PD_PPS));

	if (charger->real_type) {
		/* an adapter type that follows a cable id detection within one second */
		if (charger->cid_status == 1 && now - charger->cid_time < NSEC_PER_SEC)
			mca_charge_mievent_report(MIEVENT_CID, NULL, 0);
	} else {
		protocol_class_pd_get_cid_status(0, &cid_status);
		charger->cid_status = cid_status;
		if (cid_status == 1)
			charger->cid_time = now;
	}
}

static void business_charger_process_verify_process_change(struct business_charger *charger,
							   int verify_done)
{
	charger->verify_done = verify_done;
	mca_log_info("pd verify process done: %d\n", charger->verify_done);
	cancel_delayed_work_sync(&charger->report_qc_type_work);
	schedule_delayed_work(&charger->report_qc_type_work, msecs_to_jiffies(1000));
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_PD_VERIFY_DONE, charger->verify_done);
}

static void business_charger_process_cp_cboot_short(int val)
{
	mca_log_info("occur cp cboot short: %d\n", val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_CP_CBOOT_SHORT, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_CP_CBOOT_SHORT, val);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_CP_CBOOT_SHORT, val);
}

static void business_charger_process_antiburn_change(struct business_charger *charger)
{
	int val = connector_antiburn_is_triggered();

	mca_log_info("antiburn: %d\n", val);
	charger->usb->antiburn = val;
	business_usb_psy_event_process(charger->usb);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_ANTIBURN, val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_ANTIBURN, val);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_ANTIBURN, val);
}

static void business_charger_process_batt_btb_change(struct business_charger *charger, int val)
{
	mca_log_info("batt_missing: %d\n", val);
	if (val & 1)
		charger->flags |= CHARGER_FLAG_BATT_MISSING;
	else
		charger->flags &= ~CHARGER_FLAG_BATT_MISSING;
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_BATT_BTB, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_BATT_BTB, val);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_BATT_BTB, val);
	mca_strategy_func_process(STRATEGY_WIRELESS, EV_BATT_BTB, val);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_BATT_BTB, val);
}

static void business_charger_process_batt_auth_pass(struct business_charger *charger)
{
	mca_log_err("reviced batt_auth pass\n");
	charger->flags &= ~CHARGER_FLAG_BATT_AUTH_FAIL;
	business_charger_update_icon(charger);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_BATT_AUTH_PASS, 1);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_BATT_AUTH_PASS, 1);
	mca_strategy_func_process(STRATEGY_WIRELESS, EV_BATT_AUTH_PASS, 1);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_BATT_AUTH_PASS, 1);
}

static void business_charger_process_lpd_status_change(int val)
{
	int limit = val && lpd_is_charging_limit();

	mca_log_info("%s: occur liquited need drop charging power: %d\n", __func__, limit);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_LPD_STATUS, limit);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_LPD_STATUS, limit);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_LPD_STATUS, val);
	mca_charge_mievent_report(MIEVENT_LPD, &val, 1);
}

static void business_charger_process_rp_short_vbus_change(int val)
{
	mca_log_info("occur cc short vbus: %d\n", val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_RP_SHORT_VBUS, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_RP_SHORT_VBUS, val);
	mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_RP_SHORT_VBUS, val);
	if (val)
		mca_charge_mievent_report(MIEVENT_RP_SHORT_VBUS, NULL, 0);
}

static void business_charger_process_vbat_ovp_status_change(int val)
{
	mca_log_info("occur vbat_ovp_status: %d\n", val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_VBAT_OVP, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_VBAT_OVP, val);
	mca_strategy_func_process(STRATEGY_WIRELESS, EV_VBAT_OVP, val);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_VBAT_OVP, val);
}

static void business_charger_process_ibat_ocp_status_change(int val)
{
	mca_log_info("occur ibat_ocp_status: %d\n", val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_IBAT_OCP, val);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_IBAT_OCP, val);
}

/* bits 24 to 27 flag an abort, the low byte is the reverse charge state */
static void business_charger_process_quick_revchg(struct business_charger *charger, int val)
{
	u8 otg_plugin = 0;
	bool stay = false;

	if (!(val & 0xF000000)) {
		protocol_class_pd_get_otg_plugin_status(0, &otg_plugin);
		stay = (u8)val == 2 && (otg_plugin & 1);
	}

	if (stay) {
		mca_log_info("stay wake lock\n");
		__pm_stay_awake(charger->revchg_ws);
	} else {
		mca_log_info("relax wake lock\n");
		__pm_relax(charger->revchg_ws);
	}
	mca_log_info("handle quick revchg changed: %#x\n", val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_QUICK_REVCHG, val);
}

static void business_charger_process_soc_limit_change(int val)
{
	mca_log_info("smartchg_pmic: %d\n", val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_SOC_LIMIT, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_SOC_LIMIT, val);
	mca_strategy_func_process(STRATEGY_WIRELESS, EV_SOC_LIMIT, val);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_SOC_LIMIT, val);
}

static void business_charger_process_dtpt_change(int val)
{
	mca_log_info("dtpt_status: %d\n", val);
	mca_strategy_func_process(STRATEGY_SMART_CHARGE, EV_DTPT, val);
	mca_strategy_func_process(STRATEGY_JEITA, EV_DTPT, val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_DTPT, val);
	mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_DTPT, val);
}

static void business_charger_process_csd_pulse_change(struct business_charger *charger, int val)
{
	if (charger->real_type != ADAPTER_PD_VERIFIED) {
		mca_log_info("not standard pd verify, ignore csd pulse event\n");
		return;
	}

	mca_log_info("receive csd pulse request: %d\n", val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_CSD_PULSE, val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_CSD_PULSE, val);
}

static void business_charger_process_eu_model(struct business_charger *charger, int *val)
{
	if (!val)
		return;

	charger->eu_model = *val;
	mca_strategy_func_process(STRATEGY_FG, EV_EU_MODEL, charger->eu_model);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_EU_MODEL, charger->eu_model);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_EU_MODEL, charger->eu_model);
	charger_partition_write_eu_model(charger->eu_model);
}

static void business_charger_process_snk_power_suspend(int val)
{
	mca_log_info("bsinkpowersuspend: %d\n", val);
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_SNK_POWER_SUSPEND, val);
}

static void business_charger_process_usb_suspend_change(struct business_charger *charger,
							u8 suspend)
{
	if (suspend == 1) {
		__pm_relax(charger->charger_ws);
		mca_log_info("relax wake lock\n");
	} else if (charger->usb_online) {
		__pm_stay_awake(charger->charger_ws);
		mca_log_info("stay wake lock\n");
	}
}

static void business_charger_process_otg_connect_func(struct business_charger *charger,
						      int present)
{
	charger->otg_present = present;
	platform_class_wireless_set_enable_mode(0, 2, !present);
	mca_log_info("otg_present: set rx sleep done %d\n", present);
}

static void business_charger_process_debug_ctrl(int id, int event, int val)
{
	if (val == g_debug_ctrl[id].val[0])
		return;

	g_debug_ctrl[id].val[0] = val;
	mca_strategy_func_process(STRATEGY_CHARGER_THERMAL, event, val);
	if (event == EV_DEBUG_MEMORY_TEST) {
		mca_strategy_func_process(STRATEGY_FG, event, val);
		mca_strategy_func_process(STRATEGY_BUCKCHG, event, val);
	} else {
		mca_strategy_func_process(STRATEGY_FG, event, val);
	}
	platform_class_buckchg_ops_set_too_hot_limit(0, !val);
}

/* start soc in bits 8 to 15, stop soc in bits 0 to 7 */
static void business_charger_process_debug_ctrl_soc_limit(int val)
{
	struct debug_ctrl *ctrl = &g_debug_ctrl[DEBUG_CTRL_SOC_LIMIT];
	int start = val >> 8, stop = val & 0xff;

	if (start > 100 || stop > 100) {
		mca_log_err("soc_limit value is invalid: %d\n", val);
		return;
	}
	if (start == ctrl->val[0] && stop == ctrl->val[1])
		return;

	ctrl->val[0] = start;
	ctrl->val[1] = stop;
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_DEBUG_SOC_LIMIT, val);
}

static void business_charger_process_event(struct business_charger *charger,
					   struct business_event_node *node)
{
	int *data = node->data;
	int vacc[2] = { 0 };

	mca_log_info("event_node->event: %d\n", node->event);
	switch (node->event) {
	case EV_USB_DISCONNECT:
	case EV_USB_CONNECT:
		business_charger_process_online_change(charger, node->event);
		break;
	case EV_WLS_DISCONNECT:
	case EV_WLS_CONNECT:
		business_charger_process_wireless_online_change(charger, node->event);
		break;
	case EV_BC12_DONE:
		mca_strategy_func_process(STRATEGY_BUCKCHG, EV_BC12_DONE, *(u8 *)data);
		break;
	case EV_CHARGER_TYPE:
		business_charger_process_charger_type(charger);
		break;
	case EV_PD_VERIFY_START:
		cancel_delayed_work_sync(&charger->report_qc_type_work);
		schedule_delayed_work(&charger->report_qc_type_work,
				      charger->real_type == ADAPTER_PD_VERIFIED ?
				      0 : msecs_to_jiffies(1000));
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_PD_VERIFY_START, 0);
		mca_strategy_func_process(STRATEGY_BUCKCHG, EV_PD_VERIFY_START, 0);
		mca_strategy_func_process(STRATEGY_CHARGER_THERMAL, EV_PD_VERIFY_START, 0);
		break;
	case EV_PD_VERIFY_DONE:
		business_charger_process_verify_process_change(charger, *data);
		break;
	case EV_ICON_UPDATE:
		business_charger_update_icon(charger);
		mca_strategy_func_process(STRATEGY_WIRELESS, EV_ICON_UPDATE, 0);
		break;
	case EV_MIEVENT_24:
		mca_charge_mievent_report(MIEVENT_24, NULL, 0);
		break;
	case EV_VACC:
		strategy_class_fg_ops_get_voltage(&vacc[0]);
		platform_class_cp_get_battery_voltage(0, &vacc[1]);
		mca_charge_mievent_report(MIEVENT_VACC, vacc, 2);
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_VACC, 1);
		mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_VACC, 1);
		break;
	case EV_MIEVENT_26:
		mca_charge_mievent_report(MIEVENT_26, NULL, 0);
		break;
	case EV_MIEVENT_30:
		mca_charge_mievent_report(MIEVENT_30, NULL, 0);
		break;
	case EV_MIEVENT_31:
		mca_charge_mievent_report(MIEVENT_31, NULL, 0);
		break;
	case EV_CP_CBOOT_SHORT:
		business_charger_process_cp_cboot_short(*data);
		break;
	case EV_CP_TDIE:
		if (charger->cp_type == 1) {
			platform_class_cp_get_tdie(0, &data[0]);
			platform_class_cp_get_tdie(1, &data[1]);
		}
		mca_charge_mievent_report(MIEVENT_CP_TDIE, data, 2);
		break;
	case EV_ANTIBURN:
		business_charger_process_antiburn_change(charger);
		break;
	case EV_BATT_BTB:
		business_charger_process_batt_btb_change(charger, *(u8 *)data);
		break;
	case EV_BATT_AUTH_PASS:
		business_charger_process_batt_auth_pass(charger);
		break;
	case EV_HW_40:
		mca_strategy_func_process(STRATEGY_BUCKCHG, EV_HW_40, *(u8 *)data);
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_HW_40, *(u8 *)data);
		mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, EV_HW_40, *(u8 *)data);
		mca_strategy_func_process(STRATEGY_WIRELESS, EV_HW_40, *(u8 *)data);
		mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, EV_HW_40, *(u8 *)data);
		break;
	case EV_HW_41:
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_HW_41, *data);
		mca_strategy_func_process(STRATEGY_SMART_CHARGE, EV_HW_41, *data);
		break;
	case EV_LPD_STATUS:
		business_charger_process_lpd_status_change(*data);
		break;
	case EV_PMIC_INIT_DONE:
		business_charger_process_pmic_init_done(charger);
		break;
	case EV_RP_SHORT_VBUS:
		business_charger_process_rp_short_vbus_change(*data);
		break;
	case EV_VBAT_OVP:
		business_charger_process_vbat_ovp_status_change(*data);
		break;
	case EV_IBAT_OCP:
		business_charger_process_ibat_ocp_status_change(*data);
		break;
	case EV_QUICK_REVCHG:
		business_charger_process_quick_revchg(charger, *data);
		break;
	case EV_CALC_VACC:
		mca_log_info("start calculate vacc\n");
		mca_strategy_func_process(STRATEGY_QUICKCHG, EV_CALC_VACC, 1);
		break;
	case EV_USB_PSY_CHANGED:
		business_usb_psy_event_process(charger->usb);
		break;
	case EV_CHG_STS_52:
	case EV_CHG_STS_53:
		mca_strategy_func_process(STRATEGY_BUCKCHG, node->event, 0);
		mca_strategy_func_process(STRATEGY_QUICKCHG, node->event, 0);
		mca_strategy_func_process(STRATEGY_WIRELESS, node->event, 0);
		mca_strategy_func_process(STRATEGY_QUICK_WIRELESS, node->event, 0);
		mca_strategy_func_process(STRATEGY_WIRELESS_REVCHG, node->event, 0);
		break;
	case EV_SOC_LIMIT:
		business_charger_process_soc_limit_change(*data);
		break;
	case EV_DTPT:
		business_charger_process_dtpt_change(*data);
		break;
	case EV_CSD_PULSE:
		business_charger_process_csd_pulse_change(charger, data ? *data : 0);
		break;
	case EV_EU_MODEL:
		business_charger_process_eu_model(charger, data);
		break;
	case EV_SNK_POWER_SUSPEND:
		business_charger_process_snk_power_suspend(*(u8 *)data);
		break;
	case EV_USB_SUSPEND:
		business_charger_process_usb_suspend_change(charger, *(u8 *)data);
		break;
	case EV_OTG_PRESENT:
		business_charger_process_otg_connect_func(charger, *data);
		break;
	case EV_DEBUG_DOUBLE85:
		business_charger_process_debug_ctrl(DEBUG_CTRL_DOUBLE85, node->event, *data);
		break;
	case EV_DEBUG_REMOVE_TEMP_LIMIT:
		business_charger_process_debug_ctrl(DEBUG_CTRL_REMOVE_TEMP_LIMIT, node->event, *data);
		break;
	case EV_DEBUG_MEMORY_TEST:
		business_charger_process_debug_ctrl(DEBUG_CTRL_MEMORY_TEST, node->event, *data);
		break;
	case EV_DEBUG_SOC_LIMIT:
		business_charger_process_debug_ctrl_soc_limit(*data);
		break;
	default:
		break;
	}
}

static int business_charger_event_thread(void *arg)
{
	struct business_charger *charger = arg;
	struct business_event_node *node;

	business_charger_process_online_change(charger, EV_USB_CONNECT);
	business_charger_process_wireless_online_change(charger, EV_WLS_CONNECT);

	while (!kthread_should_stop()) {
		wait_event_interruptible(charger->wait_que,
					 charger->event_pending == 1 || kthread_should_stop());
		charger->event_pending = 0;

		spin_lock(&charger->event_lock);
		while (!list_empty(&charger->event_list)) {
			node = list_first_entry(&charger->event_list, struct business_event_node,
						list);
			list_del(&node->list);
			spin_unlock(&charger->event_lock);

			business_charger_process_event(charger, node);

			spin_lock(&charger->event_lock);
			kfree(node->data);
			kfree(node);
		}
		spin_unlock(&charger->event_lock);
	}

	return 0;
}

static void business_charger_add_event_node(int event, const void *data, unsigned int len,
					    struct business_charger *charger)
{
	struct business_event_node *node;

	node = kzalloc(sizeof(*node), GFP_ATOMIC);
	if (!node)
		return;

	node->event = event;
	if (data) {
		node->data = kmalloc(len, GFP_ATOMIC);
		if (node->data)
			memcpy(node->data, data, len);
	}

	spin_lock(&charger->event_lock);
	list_add_tail(&node->list, &charger->event_list);
	spin_unlock(&charger->event_lock);

	charger->event_pending = 1;
	wake_up_interruptible(&charger->wait_que);
}

static int business_charger_notifier_connect_cb(struct notifier_block *nb, unsigned long event,
						void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, connect_nb);
	unsigned int len = (event == EV_BC12_DONE || event == EV_USB_SUSPEND) ? 1 : 0;

	mca_log_info("event %lu\n", event);
	business_charger_add_event_node(event, data, len, charger);

	return NOTIFY_OK;
}

static int business_charger_notifier_type_cb(struct notifier_block *nb, unsigned long event,
					     void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, type_nb);
	unsigned int len;

	if (event == EV_CHARGER_TYPE || event == EV_PD_VERIFY_DONE)
		len = 4;
	else if (event == EV_SNK_POWER_SUSPEND)
		len = 1;
	else
		len = 0;

	mca_log_info("event %lu\n", event);
	business_charger_add_event_node(event, data, len, charger);

	return NOTIFY_OK;
}

/* events 40, 41, 42, 44, 45, 46, 47 and 74 carry an int, 38 carries a byte */
#define HW_EVENT_INT_MASK	0x10000003DCULL

static int business_charger_notifier_hw_cb(struct notifier_block *nb, unsigned long event,
					   void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, hw_nb);
	unsigned int len = 0;

	if (event >= EV_BATT_BTB && event - EV_BATT_BTB <= 36) {
		if (BIT_ULL(event - EV_BATT_BTB) & HW_EVENT_INT_MASK)
			len = 4;
		else
			len = event == EV_BATT_BTB;
	}

	mca_log_info("event %lu\n", event);
	business_charger_add_event_node(event, data, len, charger);

	return NOTIFY_OK;
}

static int business_charger_notifier_chg_sts_cb(struct notifier_block *nb, unsigned long event,
						void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, chg_sts_nb);
	unsigned int len = 0;

	mca_log_info("event %lu\n", event);
	if (event >= EV_SOC_LIMIT && event - EV_SOC_LIMIT < ARRAY_SIZE(chg_sts_data_len))
		len = chg_sts_data_len[event - EV_SOC_LIMIT];
	business_charger_add_event_node(event, data, len, charger);

	return NOTIFY_OK;
}

static int business_charger_notifier_cp_info_cb(struct notifier_block *nb, unsigned long event,
						void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, cp_info_nb);
	unsigned int len;

	mca_log_info("event %lu\n", event);
	if (event == EV_CP_TDIE)
		len = 8;
	else
		len = event == EV_CP_CBOOT_SHORT ? 4 : 0;
	business_charger_add_event_node(event, data, len, charger);

	return NOTIFY_OK;
}

static int business_charger_notifier_debug_cb(struct notifier_block *nb, unsigned long event,
					      void *data)
{
	struct business_charger *charger = container_of(nb, struct business_charger, debug_nb);

	mca_log_info("debug event %lu\n", event);
	business_charger_add_event_node(event, data, (event & ~3UL) == EV_DEBUG_DOUBLE85 ? 4 : 0,
					charger);

	return NOTIFY_OK;
}

static void business_charger_wireless_report_status_work(struct work_struct *work)
{
	struct business_charger *charger = container_of(to_delayed_work(work),
		struct business_charger, wls_report_status_work);
	union power_supply_propval val = { 0 };
	int usb_online = 0;

	mca_log_info("wireless delay report status work\n");
	val.intval = charger->wls_online;
	if (power_supply_set_property(charger->wls->psy, POWER_SUPPLY_PROP_ONLINE, &val) < 0)
		mca_log_err("failed to set wls_online");
	business_charger_update_wireless_psy(charger->wls);
	business_charger_report_uevent("POWER_SUPPLY_TX_ADAPTER=0");
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_WLS_DISCONNECT, charger->wls_online);
	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb_online);
	if (!usb_online) {
		__pm_relax(charger->charger_ws);
		business_charger_report_uevent("POWER_SUPPLY_QUICK_CHARGE_TYPE=0");
	}
}

static void business_charger_wireless_delay_enable_rx_work(struct work_struct *work)
{
	struct business_charger *charger = container_of(to_delayed_work(work),
		struct business_charger, wls_delay_enable_rx_work);
	int usb_online = 0;
	bool busy;

	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb_online);
	platform_class_buckchg_ops_get_otg_wls_mutex(0, &charger->otg_wls_mutex);
	mca_log_info("delay_enable_rx when charger->otg_online %d, usb_online %d, charger->otg_wls_mutex %d\n",
		     charger->otg_present, usb_online, charger->otg_wls_mutex);
	if (charger->otg_wls_mutex)
		busy = charger->otg_present || usb_online;
	else
		busy = usb_online;
	if (!busy)
		platform_class_wireless_set_enable_mode(0, 2, true);
	mca_log_info("delay_enable_rx when usb out\n");
}

static void business_charger_wireless_reset_rx_work(struct work_struct *work)
{
	int usb_online = 0;

	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb_online);
	mca_log_info("get usb_present %d\n", usb_online);
	if (usb_online)
		return;

	platform_class_wireless_set_enable_mode(0, 1, false);
	usleep_range(125000, 150000);
	platform_class_wireless_set_enable_mode(0, 1, true);
}

static void business_charger_report_quick_charge_type_work(struct work_struct *work)
{
	struct business_charger *charger = container_of(to_delayed_work(work),
		struct business_charger, report_qc_type_work);
	int port, verified = 0, power = 0, icon;

	port = protocol_class_pd_get_port_num();
	if (charger->real_type != ADAPTER_PD_VERIFIED) {
		protocol_class_pd_get_pd_verifed(port, &verified);
		if (verified)
			update_usb_pd_type(charger);
	}

	if (charger->real_type == ADAPTER_PD_VERIFIED) {
		protocol_class_get_adapter_max_power(1, &power);
		charger->power_max = max(charger->power_max, power);
		if (power >= 50)
			icon = 4;
		else if (power >= 30)
			icon = 3;
		else if (power >= 20)
			icon = 2;
		else
			icon = 1;
	} else if (charger->real_type == ADAPTER_PD_PPS && charger->verify_done &&
		   mca_strategy_is_support_pps_100w()) {
		protocol_class_get_adapter_max_power(1, &power);
		charger->power_max = max(charger->power_max, power);
		icon = power >= 30 ? 3 : 1;
	} else {
		return;
	}

	mca_log_info("real_type: %d, power_max: %d, icon_type: %d\n", charger->real_type, power,
		     icon);
	business_charger_report_wired_quick_charge_type(charger, icon);
}

static void business_charger_wireless_rerun_usb_sns_work(struct work_struct *work)
{
	struct business_charger *charger = container_of(to_delayed_work(work),
		struct business_charger, rerun_usb_sns_work);
	int usb_online = 0;

	mca_log_info("wireless rerun cp vusb work\n");
	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb_online);
	business_charger_process_usb_sns_func(charger, usb_online ? EV_USB_CONNECT :
					      EV_USB_DISCONNECT, usb_online);
}

static void business_charger_pmic_init_done_notify_work(struct work_struct *work)
{
	struct business_charger *charger = container_of(to_delayed_work(work),
		struct business_charger, pmic_init_done_work);
	int wls_init = 1, buck_init = 0;

	mca_log_info("pmic init done notify work\n");
	if (charger->support_wls)
		mca_strategy_func_get_status(STRATEGY_WIRELESS, STRATEGY_STATUS_INIT_DONE,
					     &wls_init);
	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_INIT_DONE, &buck_init);
	if (!wls_init || !buck_init) {
		mca_log_err("wls_basic or buckchg not init done, rerun work\n");
		schedule_delayed_work(&charger->pmic_init_done_work, msecs_to_jiffies(1000));
		return;
	}

	if (platform_class_buckchg_ops_is_init_ok(0) <= 0) {
		mca_log_err("pmic not init done, return & wait event\n");
		return;
	}

	business_charger_process_pmic_init_done(charger);
}

enum business_charger_attr {
	BUSINESS_CHARGER_REAL_TYPE,
	BUSINESS_CHARGER_POWER_MAX,
	BUSINESS_CHARGER_QUICK_CHARGE_TYPE,
	BUSINESS_CHARGER_IS_EU_MODEL,
	BUSINESS_CHARGER_PLATE_SHOCK,
	BUSINESS_CHARGER_START_QUICK_REVCHG,
	BUSINESS_CHARGER_REVCHG_BCL,
	BUSINESS_CHARGER_HANDLE_STATE,
	BUSINESS_CHARGER_STOP_HANDLE_CHARGE,
	BUSINESS_CHARGER_DEBUG_CTRL,
	BUSINESS_CHARGER_PROPERTY,
};

static ssize_t bussiness_charger_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf);
static ssize_t bussiness_charger_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count);

static struct mca_sysfs_attr_info bussiness_charger_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(bussiness_charger_sysfs, 0444, BUSINESS_CHARGER_REAL_TYPE, real_type),
	mca_sysfs_attr_ro(bussiness_charger_sysfs, 0444, BUSINESS_CHARGER_POWER_MAX, power_max),
	mca_sysfs_attr_ro(bussiness_charger_sysfs, 0444, BUSINESS_CHARGER_QUICK_CHARGE_TYPE,
			  quick_charge_type),
	mca_sysfs_attr_ro(bussiness_charger_sysfs, 0444, BUSINESS_CHARGER_IS_EU_MODEL, is_eu_model),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_PLATE_SHOCK, plate_shock),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_START_QUICK_REVCHG,
			  reverse_quick_charge),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_REVCHG_BCL, revchg_bcl),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_HANDLE_STATE,
			  handle_state),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_STOP_HANDLE_CHARGE,
			  stop_handle_charge),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_DEBUG_CTRL, debug_ctrl),
	mca_sysfs_attr_rw(bussiness_charger_sysfs, 0664, BUSINESS_CHARGER_PROPERTY, property),
};

#define BUSINESS_CHARGER_ATTRS_SIZE	ARRAY_SIZE(bussiness_charger_sysfs_field_tbl)

static struct attribute *bussiness_charger_sysfs_attrs[BUSINESS_CHARGER_ATTRS_SIZE + 1];

static const struct attribute_group bussiness_charger_sysfs_attr_group = {
	.attrs = bussiness_charger_sysfs_attrs,
};

static ssize_t business_charger_show_debug_ctrl(char *buf)
{
	ssize_t len = 0;
	int i, j;

	for (i = 0; i < ARRAY_SIZE(g_debug_ctrl); i++) {
		len += sprintf(buf + len, "%s", g_debug_ctrl[i].name);
		for (j = 0; j < g_debug_ctrl[i].count; j++)
			len += sprintf(buf + len, " %d", g_debug_ctrl[i].val[j]);
		len += sprintf(buf + len, "\n");
	}

	return len;
}

static ssize_t business_charger_show_property(char *buf)
{
	ssize_t len = 0;
	int i;

	for (i = 0; i < g_property_count; i++)
		len += sprintf(buf + len, "%s=%s\n", g_property[i].name, g_property[i].value);

	return len;
}

static ssize_t bussiness_charger_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf)
{
	struct business_charger *charger = dev_get_drvdata(dev);
	union power_supply_propval online = { 0 };
	struct mca_sysfs_attr_info *info;
	int val = 0, wls_online = 0;

	info = mca_sysfs_lookup_attr(attr->attr.name, bussiness_charger_sysfs_field_tbl,
				     BUSINESS_CHARGER_ATTRS_SIZE);
	if (!info)
		return -1;
	if (!charger)
		return 0;

	switch (info->sysfs_attr_name) {
	case BUSINESS_CHARGER_REAL_TYPE:
		return snprintf(buf, PAGE_SIZE, "%s\n",
				charger->real_type < ARRAY_SIZE(power_supply_usb_type_text) ?
				power_supply_usb_type_text[charger->real_type] : "Unknown");
	case BUSINESS_CHARGER_POWER_MAX:
		if (charger->usb_online) {
			val = charger->power_max;
		} else {
			power_supply_get_property(charger->wls->psy, POWER_SUPPLY_PROP_ONLINE,
						  &online);
			if (online.intval)
				mca_strategy_func_get_status(STRATEGY_WIRELESS,
							     STRATEGY_STATUS_POWER_MAX, &val);
		}
		mca_log_info("power_max: %d\n", val);
		return snprintf(buf, PAGE_SIZE, "%d\n", val);
	case BUSINESS_CHARGER_QUICK_CHARGE_TYPE:
		if (charger->usb_online) {
			val = charger->qc_icon;
		} else {
			mca_strategy_func_get_status(STRATEGY_WIRELESS, STRATEGY_STATUS_ONLINE,
						     &wls_online);
			if (wls_online)
				mca_strategy_func_get_status(STRATEGY_WIRELESS,
							     STRATEGY_STATUS_QC_TYPE, &val);
		}
		return snprintf(buf, PAGE_SIZE, "%d\n", val);
	case BUSINESS_CHARGER_IS_EU_MODEL:
		mca_log_info("get eu_model: %d\n", charger->eu_model);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->eu_model);
	case BUSINESS_CHARGER_PLATE_SHOCK:
		mca_log_info("plate_shock: %d\n", charger->plate_shock);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->plate_shock);
	case BUSINESS_CHARGER_START_QUICK_REVCHG:
		mca_log_info("start_quick_revchg: %d\n", charger->start_quick_revchg);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->start_quick_revchg);
	case BUSINESS_CHARGER_REVCHG_BCL:
		mca_log_info("revchg_bcl: %d\n", charger->revchg_bcl);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->revchg_bcl);
	case BUSINESS_CHARGER_HANDLE_STATE:
		mca_log_info("handle_state: %d\n", charger->handle_state);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->handle_state);
	case BUSINESS_CHARGER_STOP_HANDLE_CHARGE:
		mca_log_info("stop_handle_charge: %d\n", charger->stop_handle_charge);
		return snprintf(buf, PAGE_SIZE, "%d\n", charger->stop_handle_charge);
	case BUSINESS_CHARGER_DEBUG_CTRL:
		return business_charger_show_debug_ctrl(buf);
	case BUSINESS_CHARGER_PROPERTY:
		return business_charger_show_property(buf);
	default:
		return 0;
	}
}

static void business_charger_process_plate_shock(struct business_charger *charger)
{
	int val;

	mca_log_info("plate_shock: %d\n", charger->plate_shock);
	val = charger->plate_shock == 1;
	mca_strategy_func_process(STRATEGY_QUICKCHG, EV_PLATE_SHOCK, val);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_PLATE_SHOCK, val);
}

static void business_charger_process_start_quick_revchg(struct business_charger *charger)
{
	mca_log_info("start_quick_revchg: %d\n", charger->start_quick_revchg);
	if (!charger->start_quick_revchg) {
		mca_log_info("user cancel start_quick_revchg, do nothing\n");
		return;
	}

	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_START_QUICK_REVCHG,
				  charger->start_quick_revchg);
}

static void business_charger_process_set_revchg_bcl(struct business_charger *charger)
{
	mca_log_info("set_revchg_bcl: %d\n", charger->revchg_bcl);
	mca_strategy_func_process(STRATEGY_BUCKCHG, EV_REVCHG_BCL, charger->revchg_bcl);
}

static void business_charger_process_property_input(const char *buf)
{
	struct charger_property *prop;
	char name[PROPERTY_LEN] = { 0 };
	const char *eq, *value;
	int i;

	if (!buf) {
		mca_log_err("invalid input\n");
		return;
	}

	mca_log_info("input: %s\n", buf);
	eq = strchr(buf, '=');
	if (!eq) {
		mca_log_err("missing '=' in input: %s\n", buf);
		return;
	}
	if (eq == buf || eq - buf >= PROPERTY_LEN) {
		mca_log_err("property name is empty or too long: %s\n", buf);
		return;
	}
	strscpy(name, buf, eq - buf + 1);

	value = eq + 1;
	if (!*value || strlen(value) >= PROPERTY_LEN) {
		mca_log_err("property value is empty or too long: %s\n", buf);
		return;
	}

	for (i = 0; i < g_property_count; i++) {
		if (!strcmp(g_property[i].name, name)) {
			if (!strcmp(g_property[i].value, value))
				return;
			break;
		}
	}
	if (i >= PROPERTY_MAX) {
		mca_log_err("property count exceeded\n");
		return;
	}

	prop = &g_property[i];
	strscpy(prop->name, name, PROPERTY_LEN);
	strscpy(prop->value, value, PROPERTY_LEN);
	if (i == g_property_count)
		g_property_count++;
	mca_log_info("update %s=%s\n", prop->name, prop->value);
	if (!strcmp(prop->name, "ro.product.name") ||
	    !strcmp(prop->name, "persist.vendor.region.charger"))
		business_charger_check_eu_model();
}

static void business_charger_debug_ctrl_set(int id, int event, const char *buf,
					    int (*write)(int val))
{
	char name[DEBUG_CTRL_NAME_LEN];
	int val;

	if (sscanf(buf, "%19s %d", name, &val) != 2) {
		mca_log_err("invalid input\n");
		return;
	}
	if (val == g_debug_ctrl[id].val[0])
		return;

	mca_event_block_notify(MCA_EVENT_TYPE_DEBUG, event, &val);
	write(val);
}

static void business_charger_process_debug_ctrl_input(const char *buf)
{
	struct debug_ctrl *soc_limit = &g_debug_ctrl[DEBUG_CTRL_SOC_LIMIT];
	char name[DEBUG_CTRL_NAME_LEN];
	int start, stop, val;

	mca_log_err("debug_ctrl input: %s\n", buf);
	if (!strncmp(buf, g_debug_ctrl[DEBUG_CTRL_DOUBLE85].name,
		     strlen(g_debug_ctrl[DEBUG_CTRL_DOUBLE85].name))) {
		business_charger_debug_ctrl_set(DEBUG_CTRL_DOUBLE85, EV_DEBUG_DOUBLE85, buf,
						charger_partition_write_double85);
	} else if (!strncmp(buf, g_debug_ctrl[DEBUG_CTRL_REMOVE_TEMP_LIMIT].name,
			    strlen(g_debug_ctrl[DEBUG_CTRL_REMOVE_TEMP_LIMIT].name))) {
		business_charger_debug_ctrl_set(DEBUG_CTRL_REMOVE_TEMP_LIMIT,
						EV_DEBUG_REMOVE_TEMP_LIMIT, buf,
						charger_partition_write_remove_temp_limit);
	} else if (!strncmp(buf, soc_limit->name, strlen(soc_limit->name))) {
		if (sscanf(buf, "%19s %d %d", name, &start, &stop) != 3) {
			mca_log_err("invalid input\n");
		} else if ((unsigned int)start > 100 || (unsigned int)stop > 100) {
			mca_log_err("invalid soc value: %d %d\n", start, stop);
		} else if (start != soc_limit->val[0] || stop != soc_limit->val[1]) {
			val = stop | (start << 8);
			mca_event_block_notify(MCA_EVENT_TYPE_DEBUG, EV_DEBUG_SOC_LIMIT, &val);
			charger_partition_write_soc_limit(val);
		}
	} else if (!strncmp(buf, g_debug_ctrl[DEBUG_CTRL_MEMORY_TEST].name,
			    strlen(g_debug_ctrl[DEBUG_CTRL_MEMORY_TEST].name))) {
		business_charger_debug_ctrl_set(DEBUG_CTRL_MEMORY_TEST, EV_DEBUG_MEMORY_TEST, buf,
						charger_partition_write_memory_test);
	} else {
		mca_log_err("invalid name\n");
	}
}

static ssize_t bussiness_charger_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count)
{
	struct business_charger *charger = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;

	info = mca_sysfs_lookup_attr(attr->attr.name, bussiness_charger_sysfs_field_tbl,
				     BUSINESS_CHARGER_ATTRS_SIZE);
	if (!info)
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case BUSINESS_CHARGER_PLATE_SHOCK:
		if (sscanf(buf, "%d", &charger->plate_shock) == 1)
			business_charger_process_plate_shock(charger);
		break;
	case BUSINESS_CHARGER_START_QUICK_REVCHG:
		if (sscanf(buf, "%d", &charger->start_quick_revchg) == 1)
			business_charger_process_start_quick_revchg(charger);
		break;
	case BUSINESS_CHARGER_REVCHG_BCL:
		if (sscanf(buf, "%d", &charger->revchg_bcl) == 1) {
			mca_log_info("revchg_bcl set: %d\n", charger->revchg_bcl);
			business_charger_process_set_revchg_bcl(charger);
		}
		break;
	case BUSINESS_CHARGER_HANDLE_STATE:
		if (sscanf(buf, "%d", &charger->handle_state) == 1)
			business_charger_process_handle_logic(charger);
		break;
	case BUSINESS_CHARGER_STOP_HANDLE_CHARGE:
		if (sscanf(buf, "%d", &charger->stop_handle_charge) == 1)
			business_charger_process_handle_logic(charger);
		break;
	case BUSINESS_CHARGER_DEBUG_CTRL:
		business_charger_process_debug_ctrl_input(buf);
		break;
	case BUSINESS_CHARGER_PROPERTY:
		business_charger_process_property_input(buf);
		break;
	default:
		break;
	}

	return count;
}

static int business_charger_sysfs_create_group(struct business_charger *charger)
{
	mca_sysfs_init_attrs(bussiness_charger_sysfs_attrs, bussiness_charger_sysfs_field_tbl,
			     BUSINESS_CHARGER_ATTRS_SIZE);
	return mca_sysfs_create_link_group("charger", "charger_common", charger->dev,
					   &bussiness_charger_sysfs_attr_group);
}

enum business_debugfs_attr {
	BUSINESS_DEBUGFS_DAM_TEST,
};

static ssize_t business_debugfs_show(void *data, char *buf)
{
	struct mca_debugfs_attr_data *attr_data = data;
	struct business_charger *charger = attr_data->private;

	if (!charger || !attr_data->attr) {
		mca_log_err("null pointer store\n");
		return 0;
	}

	if (attr_data->attr->attr_id != BUSINESS_DEBUGFS_DAM_TEST)
		return 0;

	return scnprintf(buf, PAGE_SIZE, "%d\n", charger->no_wakelock);
}

/* a non-zero value keeps the charger from holding a wakelock while plugged */
static ssize_t business_debugfs_store(void *data, const char *buf, size_t count)
{
	struct mca_debugfs_attr_data *attr_data = data;
	struct business_charger *charger = attr_data->private;
	int val = 0;

	if (kstrtoint(buf, 16, &val))
		return -EINVAL;

	if (attr_data->attr->attr_id != BUSINESS_DEBUGFS_DAM_TEST)
		return count;

	charger->no_wakelock = val;
	if (val) {
		mca_log_info("relax wake_lock\n");
		__pm_relax(charger->charger_ws);
	} else if (charger->usb_online) {
		__pm_stay_awake(charger->charger_ws);
		mca_log_info("stay wake_lock\n");
	}

	return count;
}

static struct mca_debugfs_attr_info g_business_charge_debugfs_field_tbl[] = {
	{
		.name = "dam_test",
		.mode = 0664,
		.attr_id = BUSINESS_DEBUGFS_DAM_TEST,
		.show = business_debugfs_show,
		.store = business_debugfs_store,
	},
};

static int business_charge_dump_log_head(void *data, char *buf, int size)
{
	return snprintf(buf, size,
			"Online ChargeType ChargeEnable ChargeMode Vbus   Ibus   BTB_Status Batt_Auth ");
}

static int business_charge_dump_log_context(void *data, char *buf, int size)
{
	struct business_charger *charger = data;
	int online = 0, type = 0, mode = 0, en = 0, vbus = 0, ibus = 0, mode_type = 0;
	u32 enable;

	if (!charger)
		return snprintf(buf, size, "%-7d%-11d0x%-11x%-11d%-7d%-7d%-11d%-10d",
				-1, -1, -1, -1, -1, -1, -1, -1);

	if (charger->usb_online) {
		online = 1;
		type = charger->real_type;
		mode_type = STRATEGY_QUICKCHG;
	} else if (charger->wls_online) {
		online = 2;
		type = charger->wls_type;
		mode_type = STRATEGY_QUICK_WIRELESS;
	}
	if (online)
		mca_strategy_func_get_status(mode_type, STRATEGY_STATUS_CHG_MODE, &mode);

	/* buck enable in bit 0, wired quick charge from bit 4, wireless quick charge from bit 14 */
	mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_CHG_ENABLE, &en);
	enable = en;
	en = 0;
	mca_strategy_func_get_status(STRATEGY_QUICKCHG, STRATEGY_STATUS_CHG_ENABLE, &en);
	enable |= en << 4;
	en = 0;
	mca_strategy_func_get_status(STRATEGY_QUICK_WIRELESS, STRATEGY_STATUS_CHG_ENABLE, &en);
	enable |= en << 14;

	if (mode) {
		mode_type = charger->usb_online ? STRATEGY_QUICKCHG : STRATEGY_QUICK_WIRELESS;
		mca_strategy_func_get_status(mode_type, STRATEGY_STATUS_VBUS, &vbus);
		mca_strategy_func_get_status(mode_type, STRATEGY_STATUS_IBUS, &ibus);
	} else {
		platform_class_buckchg_ops_get_bus_volt(0, &vbus);
		platform_class_buckchg_ops_get_bus_curr(0, &ibus);
		vbus /= 1000;
		ibus /= 1000;
	}

	return snprintf(buf, size, "%-7d%-11d0x%-11x%-11d%-7d%-7d%-11d%-10d", online, type,
			enable, mode, vbus, ibus, !!(charger->flags & CHARGER_FLAG_BATT_MISSING),
			!(charger->flags & CHARGER_FLAG_BATT_AUTH_FAIL));
}

static struct mca_charge_log_ops g_business_charger_log_ops = {
	.dump_log_head = business_charge_dump_log_head,
	.dump_log_context = business_charge_dump_log_context,
};

static int usb_psy_get_prop(struct power_supply *psy, enum power_supply_property psp,
			    union power_supply_propval *val)
{
	struct charger_usb_psy *usb = power_supply_get_drvdata(psy);
	int volt = 0, curr = 0;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE,
					     &usb->present);
		val->intval = usb->present;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		if (!usb->input_suspend)
			usb->input_suspend = mca_find_votable("input_suspend");
		if (usb->input_suspend && mca_get_client_vote(usb->input_suspend, "micharge")) {
			val->intval = 0;
			break;
		}
		mca_strategy_func_get_status(STRATEGY_BUCKCHG, STRATEGY_STATUS_ONLINE, &usb->online);
		val->intval = usb->allow_charge && !usb->antiburn ? usb->online : 0;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		platform_class_buckchg_ops_get_usb_sns_volt(0, &volt);
		val->intval = volt;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		platform_class_buckchg_ops_get_bus_volt(0, &volt);
		val->intval = volt;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		platform_class_buckchg_ops_get_bus_curr(0, &curr);
		val->intval = curr;
		break;
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_TYPE:
		val->intval = 0;
		break;
	default:
		usb_psy_err("Get prop %d is not supported in usb\n", psp);
		usb_psy_err("Couldn't get prop %d rc = %d\n", psp, -EINVAL);
		return -ENODATA;
	}

	return 0;
}

static int usb_psy_set_prop(struct power_supply *psy, enum power_supply_property psp,
			    const union power_supply_propval *val)
{
	if (psp != POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT) {
		usb_psy_err("set prop %d is not supported in usb\n", psp);
		usb_psy_err("Couldn't set prop %d rc = %d\n", psp, -EINVAL);
		return -ENODATA;
	}

	mca_strategy_func_set_config(STRATEGY_BUCKCHG, 0, val->intval);
	return 0;
}

static int usb_psy_prop_is_writeable(struct power_supply *psy, enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT;
}

static const enum power_supply_property usb_psy_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_TYPE,
};

/* the type follows the detected adapter */
static struct power_supply_desc usb_psy_desc = {
	.name = "usb",
	.type = POWER_SUPPLY_TYPE_UNKNOWN,
	.properties = usb_psy_props,
	.num_properties = ARRAY_SIZE(usb_psy_props),
	.get_property = usb_psy_get_prop,
	.set_property = usb_psy_set_prop,
	.property_is_writeable = usb_psy_prop_is_writeable,
};

static struct charger_usb_psy *business_charger_usb_psy_init(struct device *dev)
{
	struct power_supply_config cfg = { 0 };
	struct charger_usb_psy *usb;

	usb = devm_kzalloc(dev, sizeof(*usb), GFP_KERNEL);
	if (!usb)
		return NULL;

	usb->dev = dev;
	cfg.of_node = dev->of_node;
	cfg.drv_data = usb;
	usb->psy = devm_power_supply_register(dev, &usb_psy_desc, &cfg);
	if (IS_ERR(usb->psy)) {
		usb_psy_err("Couldn't register usb power supply\n");
		return NULL;
	}
	usb->desc = &usb_psy_desc;

	usb->batt_psy = power_supply_get_by_name("battery");
	if (!usb->batt_psy)
		usb_psy_err("get batt psy fail\n");
	usb_psy_err("usb psy success\n");

	return usb;
}

static int wireless_psy_get_prop(struct power_supply *psy, enum power_supply_property psp,
				 union power_supply_propval *val)
{
	struct charger_wls_psy *wls = power_supply_get_drvdata(psy);
	int ret;

	if (!wls->batt_psy) {
		wls->batt_psy = power_supply_get_by_name("battery");
		if (!wls->batt_psy) {
			wls_psy_err("get batt psy fail\n");
			val->intval = 0;
			return 0;
		}
	}

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		mca_strategy_func_get_status(STRATEGY_WIRELESS, STRATEGY_STATUS_ONLINE,
					     &wls->present);
		val->intval = wls->present;
		break;
	case POWER_SUPPLY_PROP_ONLINE:
		val->intval = wls->online;
		break;
	case POWER_SUPPLY_PROP_CURRENT_NOW:
		strategy_class_fg_ops_get_current(&wls->curr);
		val->intval = wls->curr;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		strategy_class_fg_ops_get_voltage(&wls->volt);
		val->intval = wls->volt;
		break;
	case POWER_SUPPLY_PROP_TEMP:
		ret = strategy_class_fg_ops_get_temperature(&val->intval);
		if (ret < 0) {
			wls_psy_err("Couldn't get prop %d rc = %d\n", psp, ret);
			return -ENODATA;
		}
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX:
	case POWER_SUPPLY_PROP_CURRENT_MAX:
	case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
	case POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX:
		val->intval = 0;
		break;
	default:
		wls_psy_err("Get prop %d is not supported in wireless\n", psp);
		wls_psy_err("Couldn't get prop %d rc = %d\n", psp, -EINVAL);
		return -ENODATA;
	}

	return 0;
}

static int wireless_psy_set_prop(struct power_supply *psy, enum power_supply_property psp,
				 const union power_supply_propval *val)
{
	struct charger_wls_psy *wls = power_supply_get_drvdata(psy);

	if (psp != POWER_SUPPLY_PROP_ONLINE) {
		wls_psy_err("Set prop %d is not supported in wireless psy\n", psp);
		wls_psy_err("Couldn't set prop %d rc = %d\n", psp, -EINVAL);
		return -ENODATA;
	}

	wls->online = val->intval;
	return 0;
}

static int wireless_psy_prop_is_writeable(struct power_supply *psy,
					  enum power_supply_property psp)
{
	return psp == POWER_SUPPLY_PROP_ONLINE;
}

static const enum power_supply_property wireless_psy_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MAX,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_CURRENT_MAX,
	POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CHARGE_CONTROL_LIMIT_MAX,
};

static const struct power_supply_desc wireless_psy_desc = {
	.name = "wireless",
	.type = POWER_SUPPLY_TYPE_WIRELESS,
	.properties = wireless_psy_props,
	.num_properties = ARRAY_SIZE(wireless_psy_props),
	.get_property = wireless_psy_get_prop,
	.set_property = wireless_psy_set_prop,
	.property_is_writeable = wireless_psy_prop_is_writeable,
};

static struct charger_wls_psy *business_charger_wireless_psy_init(struct device *dev)
{
	struct power_supply_config cfg = { 0 };
	struct charger_wls_psy *wls;

	wls = devm_kzalloc(dev, sizeof(*wls), GFP_KERNEL);
	if (!wls)
		return NULL;

	wls->dev = dev;
	cfg.of_node = dev->of_node;
	cfg.drv_data = wls;
	wls->psy = devm_power_supply_register(dev, &wireless_psy_desc, &cfg);
	if (IS_ERR(wls->psy)) {
		wls_psy_err("Couldn't register wireless power supply\n");
		wls_psy_err("Couldn't init wireless psy rc=%ld\n", PTR_ERR(wls->psy));
		return NULL;
	}
	wls_psy_err("wls psy success\n");

	wls->batt_psy = power_supply_get_by_name("battery");
	if (!wls->batt_psy)
		wls_psy_err("get batt psy fail\n");

	return wls;
}

static void business_charger_parse_dt(struct business_charger *charger)
{
	struct device_node *np = charger->dev->of_node;

	mca_parse_dts_u32(np, "support-wls", &charger->support_wls, 0);
	mca_log_info("support-wls: %d\n", charger->support_wls);
	mca_parse_dts_u32(np, "cp_type", &charger->cp_type, 0);
	mca_log_info("cp_type %d\n", charger->cp_type);
}

static const struct {
	int type;
	size_t offset;
	int (*cb)(struct notifier_block *nb, unsigned long event, void *data);
} business_charger_notifiers[] = {
	{ MCA_EVENT_TYPE_CONNECT, offsetof(struct business_charger, connect_nb),
	  business_charger_notifier_connect_cb },
	{ MCA_EVENT_TYPE_CHARGER_TYPE, offsetof(struct business_charger, type_nb),
	  business_charger_notifier_type_cb },
	{ MCA_EVENT_TYPE_HW_INFO, offsetof(struct business_charger, hw_nb),
	  business_charger_notifier_hw_cb },
	{ MCA_EVENT_TYPE_CHG_STATUS, offsetof(struct business_charger, chg_sts_nb),
	  business_charger_notifier_chg_sts_cb },
	{ MCA_EVENT_TYPE_CP_INFO, offsetof(struct business_charger, cp_info_nb),
	  business_charger_notifier_cp_info_cb },
	{ MCA_EVENT_TYPE_DEBUG, offsetof(struct business_charger, debug_nb),
	  business_charger_notifier_debug_cb },
};

static struct notifier_block *business_charger_nb(struct business_charger *charger, int i)
{
	return (void *)charger + business_charger_notifiers[i].offset;
}

static void business_charger_unregister_notifiers(struct business_charger *charger, int count)
{
	while (count--)
		mca_event_block_notify_unregister(business_charger_notifiers[count].type,
						  business_charger_nb(charger, count));
}

static void business_charger_cancel_works(struct business_charger *charger)
{
	cancel_delayed_work_sync(&charger->wls_report_status_work);
	cancel_delayed_work_sync(&charger->wls_delay_enable_rx_work);
	cancel_delayed_work_sync(&charger->wls_reset_rx_work);
	cancel_delayed_work_sync(&charger->report_qc_type_work);
	cancel_delayed_work_sync(&charger->rerun_usb_sns_work);
	cancel_delayed_work_sync(&charger->pmic_init_done_work);
}

static int business_charger_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct business_charger *charger;
	struct notifier_block *nb;
	int i;

	mca_log_err("probe begin cnt %d\n", ++probe_cnt);
	charger = devm_kzalloc(&pdev->dev, sizeof(*charger), GFP_KERNEL);
	if (!charger)
		return -ENOMEM;

	charger->dev = &pdev->dev;
	platform_set_drvdata(pdev, charger);
	business_charger_parse_dt(charger);

	charger->usb = business_charger_usb_psy_init(charger->dev);
	if (!charger->usb) {
		mca_log_err("Couldn't init usb psy rc=%d\n", 0);
		return -EINVAL;
	}
	charger->wls = business_charger_wireless_psy_init(charger->dev);
	if (!charger->wls) {
		mca_log_err("Couldn't init wireless psy rc=%d\n", 0);
		return -EINVAL;
	}

	INIT_LIST_HEAD(&charger->event_list);
	spin_lock_init(&charger->event_lock);
	init_waitqueue_head(&charger->wait_que);
	charger->usb->allow_charge = 1;
	charger->usb->antiburn = 0;
	charger->stop_handle_charge = 1;
	/* the battery counts as unauthenticated until the auth pass event */
	charger->flags = CHARGER_FLAG_BATT_AUTH_FAIL;
	INIT_DELAYED_WORK(&charger->wls_report_status_work,
			  business_charger_wireless_report_status_work);
	INIT_DELAYED_WORK(&charger->wls_delay_enable_rx_work,
			  business_charger_wireless_delay_enable_rx_work);
	INIT_DELAYED_WORK(&charger->wls_reset_rx_work, business_charger_wireless_reset_rx_work);
	INIT_DELAYED_WORK(&charger->report_qc_type_work,
			  business_charger_report_quick_charge_type_work);
	INIT_DELAYED_WORK(&charger->rerun_usb_sns_work,
			  business_charger_wireless_rerun_usb_sns_work);
	INIT_DELAYED_WORK(&charger->pmic_init_done_work,
			  business_charger_pmic_init_done_notify_work);

	for (i = 0; i < ARRAY_SIZE(business_charger_notifiers); i++) {
		nb = business_charger_nb(charger, i);
		nb->notifier_call = business_charger_notifiers[i].cb;
		if (mca_event_block_notify_register(business_charger_notifiers[i].type, nb)) {
			business_charger_unregister_notifiers(charger, i);
			mca_log_info("%s !!\n", "Over probe cnt max");
			return -EPROBE_DEFER;
		}
	}

	schedule_delayed_work(&charger->rerun_usb_sns_work, msecs_to_jiffies(10000));
	schedule_delayed_work(&charger->pmic_init_done_work, 0);

	charger->charger_ws = wakeup_source_register(charger->dev, "charger_wakelock");
	if (!charger->charger_ws)
		mca_log_err("reg wakelock failed\n");
	charger->revchg_ws = wakeup_source_register(charger->dev, "revchg_wakelock");
	if (!charger->revchg_ws)
		mca_log_err("register revchg_wake_lock failed\n");

	charger->event_thread = kthread_run(business_charger_event_thread, charger,
					    "charger_event_thread");
	if (IS_ERR(charger->event_thread))
		charger->event_thread = NULL;

	if (business_charger_sysfs_create_group(charger))
		mca_log_err("create sysfs failed\n");
	mca_debugfs_create_group("business_charger", g_business_charge_debugfs_field_tbl,
				 ARRAY_SIZE(g_business_charge_debugfs_field_tbl), charger);
	mca_log_charge_log_register(0, &g_business_charger_log_ops, charger);
	mca_bmd_force_detection();
	mca_log_err("probe success\n");

	return 0;
}

static void business_charger_remove(struct platform_device *pdev)
{
	struct business_charger *charger = platform_get_drvdata(pdev);

	mca_sysfs_remove_link_group("charger", "charger_common", charger->dev,
				    &bussiness_charger_sysfs_attr_group);
	business_charger_unregister_notifiers(charger, ARRAY_SIZE(business_charger_notifiers));
	if (charger->event_thread)
		kthread_stop(charger->event_thread);
	business_charger_cancel_works(charger);
	wakeup_source_unregister(charger->revchg_ws);
	wakeup_source_unregister(charger->charger_ws);
}

static const struct of_device_id business_charger_match_table[] = {
	{ .compatible = "mca,business_charger" },
	{ }
};
MODULE_DEVICE_TABLE(of, business_charger_match_table);

static struct platform_driver business_charger_driver = {
	.driver = {
		.name = "business_charger",
		.of_match_table = business_charger_match_table,
	},
	.probe = business_charger_probe,
	.remove = business_charger_remove,
};
module_platform_driver(business_charger_driver);

MODULE_DESCRIPTION("business charger core");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL v2");
