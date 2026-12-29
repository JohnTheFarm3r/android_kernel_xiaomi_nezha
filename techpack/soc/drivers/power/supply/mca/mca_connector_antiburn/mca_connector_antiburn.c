// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB connector overheat protection. Watches the connector NTCs and stops
 * charging, drops the adapter to 5 V and opens the VBUS MOSFET when the
 * connector gets too hot or heats up too fast.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/gpio.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/thermal.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_connector_antiburn"

#define MCA_EVENT_USB_CONNECT		0
#define MCA_EVENT_TYPE_HW_INFO		4
#define MCA_EVENT_TYPE_THERMAL		6
#define MCA_EVENT_TYPE_DEBUG		9

#define MCA_EVENT_USB_ONLINE		1
#define MCA_EVENT_CONN_ANTIBURN		37
#define MCA_EVENT_BOOST_STATUS		48
#define MCA_EVENT_CID_STATUS		49
#define MCA_EVENT_THERMAL_BOARD_TEMP	63
#define MCA_EVENT_DEBUG_FIRST		76
#define MCA_EVENT_DEBUG_LAST		78

#define MCA_CHARGE_LOG_CONNECTOR	7
#define MCA_MIEVENT_CONN_ANTIBURN	10
#define MCA_MIEVENT_HW_ANTIBURN_FAIL	34

#define USBPD_UVDM_CMD_255		255
#define ADAPTER_TYPE_PD			5

#define CONN_FAST_INTERVAL_MS		1000
#define CONN_SLOW_INTERVAL_MS		5000
#define CONN_MAX_TEMP_MC		75000
#define CONN_IDLE_TEMP_MC		55000
#define CONN_IDLE_FAST_CHECKS		5
#define CONN_FAKE_TEMP_DEFAULT		45
#define CONN_VSNS_THRESHOLD_UV		601000
#define CONN_VSNS_TIMES			5
#define CONN_RISE_TEMP			61
#define CONN_MOS_LIMIT_TEMP		80

enum antiburn_attr_list {
	ANTIBURN_CONNECTOR_TEMP_1,
	ANTIBURN_CONNECTOR_TEMP_2,
	ANTIBURN_RESET_VSAFE0V = 3,
	ANTIBURN_NTC_ALARM,
	ANTIBURN_MOS_CTRL,
};

struct mca_event_uevent {
	const char *msg;
	int len;
};

struct mca_hwid {
	u32 platform_version;
	u32 country_version;
};

struct mca_log_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

struct connector_antiburn {
	struct device *dev;
	struct thermal_zone_device *tz[2];
	struct notifier_block thermal_nb;
	struct notifier_block debug_nb;
	struct notifier_block connect_nb;
	struct notifier_block hw_nb;
	int triggered;
	int reset_vsafe0v;
	int ntc_alarm;
	int connector_temp[2];
	int temp_increase_rate[2];
	int fake_temp[2];
	int thermal_board_temp;
	int max_thermal_board_temp;
	int comb_sensorboard_con_trigger_temp;
	int comb_rate_conn_trigger_temp;
	int trigger_temp;
	int recharge_temp;
	int mos_ctrl_gpio;
	u32 antiburn_otg_detect;
	u32 support_soft_antiburn;
	u32 support_hw_antiburn;
	u32 use_double_ntc;
	u32 monitor_interval;
	int max_temp_increase_rate;
	const char *thermal_zone_name[2];
	u8 otg_plugin_status;
	int usb_online;
	u8 cid_status;
	u32 otg_boost_src;
	u32 en_src;
	bool support_base_flip;
	int disable_antiburn;
	u32 support_elaboration_anti_strategy;
	struct delayed_work monitor_work;
};

extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_string(struct device_node *np, const char *name,
				const char **out) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int mca_event_block_notify_register(int type, struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type, struct notifier_block *nb) __weak;
extern int mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern int mca_charge_mievent_report(unsigned int id, void *params, int num) __weak;
extern void mca_charge_mievent_set_state(int id, int state) __weak;
extern int mca_log_charge_log_register(int type, struct mca_log_charge_log_ops *ops,
				       void *data) __weak;
extern bool mca_queue_delayed_work(struct delayed_work *dwork, unsigned long delay) __weak;
extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_buckchg_ops_get_bus_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_usb_sns_volt(int role, int *val) __weak;
extern int platform_class_buckchg_ops_set_boost_enable(int role, int val) __weak;
extern int platform_class_buckchg_ops_set_qc_volt(int role, int mv) __weak;
extern int protocol_class_get_adapter_type(int type, int *val) __weak;
extern int protocol_class_pd_get_cid_status(int port, u8 *val) __weak;
extern int protocol_class_pd_get_otg_plugin_status(int port, u8 *val) __weak;
extern int protocol_class_pd_request_vdm_cmd(int port, int cmd, void *data, int len) __weak;
extern int protocol_class_pd_set_fixed_volt(int port, int mv) __weak;

static struct connector_antiburn *g_conn;
static bool adc_err_flag;
static bool flag_restore;

int connector_antiburn_is_triggered(void)
{
	return g_conn ? g_conn->triggered : 0;
}
EXPORT_SYMBOL(connector_antiburn_is_triggered);

static void connector_antiburn_uevent(const char *fmt, int val)
{
	struct mca_event_uevent uevent;
	char msg[500] = "";

	uevent.len = snprintf(msg, sizeof(msg), fmt, val);
	uevent.msg = msg;
	mca_event_report_uevent(&uevent);
}

static void connector_temp_uevent(int temp)
{
	mca_log_info("connector temp uevent notify\n");
	connector_antiburn_uevent("POWER_SUPPLY_CONNECTOR_TEMP=%d", temp);
}

static void adapter_reset_vsafe0V_uevent(int val)
{
	mca_log_info("adapter vbus drop 0V notify\n");
	connector_antiburn_uevent("POWER_SUPPLY_ADAPTER_RESET_VSAFE0V=%d", val);
}

static void connector_ntc_alarm_uevent(int val)
{
	mca_log_info("ntc alarm notify\n");
	connector_antiburn_uevent("POWER_SUPPLY_NTC_ALARM=%d", val);
}

static int connector_antiburn_get_temperature(struct connector_antiburn *conn, int index)
{
	int temp = conn->support_elaboration_anti_strategy ? 25000 : 25;
	int ret;

	if (conn->fake_temp[index] != CONN_FAKE_TEMP_DEFAULT && conn->fake_temp[index])
		return conn->fake_temp[index];

	ret = thermal_zone_get_temp(conn->tz[index], &temp);
	if (ret) {
		mca_log_err("iio get temp error, index is %d, connector_temp is %d, ret is %d",
			    index, temp, ret);
		adc_err_flag = true;
		return conn->connector_temp[index];
	}

	/* the first good read after an ADC error must not count as a sudden rise */
	if (adc_err_flag) {
		adc_err_flag = false;
		flag_restore = true;
	}
	mca_log_info(" CONNECTOR_PROP_TEMP read %d, index is %d\n", temp, index);

	return conn->support_elaboration_anti_strategy ? temp : temp / 1000;
}

static void connector_antiburn_get_temp_increase_rate(struct connector_antiburn *conn)
{
	static bool first_boot_flag;
	static int last_connector_temp[2];
	static ktime_t last_time;
	ktime_t now;
	s64 time_gap;
	int i, gap;

	if (!first_boot_flag) {
		last_time = ktime_get();
		first_boot_flag = true;
		last_connector_temp[0] = conn->connector_temp[0];
		last_connector_temp[1] = conn->connector_temp[1];
		conn->temp_increase_rate[0] = 0;
		conn->temp_increase_rate[1] = 0;
	}

	now = ktime_get();
	time_gap = ktime_ms_delta(now, last_time);
	if (time_gap <= 0) {
		mca_log_err("timestamp is error, time_gap is %lld, current time is %lld, last time is %lld\n",
			    time_gap, now, last_time);
		return;
	}

	for (i = 0; i < 2; i++) {
		gap = conn->connector_temp[i] - last_connector_temp[i];
		conn->temp_increase_rate[i] = 1000 * gap / time_gap;
		last_connector_temp[i] = conn->connector_temp[i];
		if (conn->temp_increase_rate[i] > conn->max_temp_increase_rate && flag_restore) {
			conn->temp_increase_rate[i] = 0;
			flag_restore = false;
			mca_log_info("temp_gap is %d, current temp is %d, last temp is %d, temp increase rate is %d, index is %d\n",
				     gap, conn->connector_temp[i], last_connector_temp[i],
				     conn->temp_increase_rate[i], i);
		}
	}
	last_time = now;
}

static void connector_antiburn_ensure_vbus_sense5V(void)
{
	int real_type = 0, bus_volt = 0;
	int i;

	protocol_class_get_adapter_type(ADAPTER_TYPE_PD, &real_type);
	mca_log_err("real_type is %d, bus_volt is %d", real_type, 0);

	for (i = 0; i < 3; i++) {
		bool qc = real_type >= 5 && real_type <= 8;
		bool pd = real_type >= 10 && real_type <= 12;

		if (!qc && !pd)
			break;

		platform_class_buckchg_ops_get_bus_volt(0, &bus_volt);
		bus_volt /= 1000;
		if (bus_volt < 6000)
			break;

		if (qc)
			platform_class_buckchg_ops_set_qc_volt(0, 5000);
		else
			protocol_class_pd_set_fixed_volt(0, 5000);
		msleep(200);

		if (i == 2)
			break;

		protocol_class_get_adapter_type(ADAPTER_TYPE_PD, &real_type);
		mca_log_err("real_type is %d, bus_volt is %d", real_type, bus_volt);
	}
}

static void connector_antiburn_set_mos(struct connector_antiburn *conn, int val)
{
	gpiod_direction_output_raw(gpio_to_desc(conn->mos_ctrl_gpio), val);
}

/* Stops charging, brings VBUS down to 5 V and opens the VBUS MOSFET. */
static void connector_antiburn_trigger(struct connector_antiburn *conn, int real_type,
				       int *conn_temp, const char *func)
{
	int bus_volt = 0;
	u32 vdm_data = 0;

	conn->triggered = 1;
	conn->ntc_alarm = 1;
	connector_temp_uevent(10 * *conn_temp);
	connector_ntc_alarm_uevent(conn->ntc_alarm);

	if (real_type >= 10 && real_type <= 12) {
		protocol_class_pd_request_vdm_cmd(0, USBPD_UVDM_CMD_255, &vdm_data, 0);
		msleep(50);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_CONN_ANTIBURN, NULL);
		mca_charge_mievent_report(MCA_MIEVENT_CONN_ANTIBURN, conn_temp, 1);
		msleep(200);
		connector_antiburn_ensure_vbus_sense5V();
		platform_class_buckchg_ops_get_bus_volt(0, &bus_volt);
		if (bus_volt < 3600000) {
			conn->reset_vsafe0v = 1;
			adapter_reset_vsafe0V_uevent(1);
		}
	} else {
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_CONN_ANTIBURN, NULL);
		mca_charge_mievent_report(MCA_MIEVENT_CONN_ANTIBURN, conn_temp, 1);
		msleep(200);
		connector_antiburn_ensure_vbus_sense5V();
	}

	if (conn->otg_plugin_status == 1)
		platform_class_buckchg_ops_set_boost_enable(0, conn->otg_boost_src << 8 |
							    conn->en_src << 16);

	if (conn->support_hw_antiburn) {
		connector_antiburn_set_mos(conn, 1);
		mca_log_err("%s: triggering hw anti burn", func);
		msleep(50);
		platform_class_buckchg_ops_get_bus_volt(0, &bus_volt);
		if (bus_volt >= 4100000)
			mca_charge_mievent_report(MCA_MIEVENT_HW_ANTIBURN_FAIL, NULL, 0);
	}
}

static void connector_antiburn_recover(struct connector_antiburn *conn, int conn_temp,
				       const char *func)
{
	conn->triggered = 0;
	conn->reset_vsafe0v = 0;
	mca_log_err("%s: recovery antiburn conn->usb_online is %d, conn->otg_plugin_status is %d, conn->cid_status is %d\n",
		    func, conn->usb_online, conn->otg_plugin_status, conn->cid_status);
	connector_temp_uevent(10 * conn_temp);
	adapter_reset_vsafe0V_uevent(conn->reset_vsafe0v);
	if (conn->support_hw_antiburn) {
		connector_antiburn_set_mos(conn, 0);
		mca_log_err("%s: close hw anti burn", func);
	}
	mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_CONN_ANTIBURN, NULL);
	mca_charge_mievent_set_state(1, MCA_MIEVENT_CONN_ANTIBURN);
}

static void connector_antiburn_clear_alarm(struct connector_antiburn *conn, int conn_temp)
{
	if (conn->ntc_alarm != 1 || conn->cid_status)
		return;

	conn->ntc_alarm = 0;
	connector_temp_uevent(10 * conn_temp);
	connector_ntc_alarm_uevent(conn->ntc_alarm);
}

static void connector_antiburn_read_status(struct connector_antiburn *conn)
{
	protocol_class_pd_get_otg_plugin_status(0, &conn->otg_plugin_status);
	platform_class_buckchg_ops_get_online(0, &conn->usb_online);
	protocol_class_pd_get_cid_status(0, &conn->cid_status);
}

/*
 * With the MOSFET open a rising connector temperature and a VBUS sense
 * voltage still present mean the MOSFET is leaking. Close it again before it
 * burns, the adapter is already at 5 V.
 */
static bool connector_antiburn_check_mos(struct connector_antiburn *conn)
{
	int last_temp[2] = {}, temp[2], rate[2];
	int vsns_times = 0, vsns = 0;
	int i;

	for (i = 0; ; i++) {
		platform_class_buckchg_ops_get_usb_sns_volt(0, &vsns);
		if (vsns >= CONN_VSNS_THRESHOLD_UV)
			vsns_times++;
		else
			vsns_times = 0;
		vsns /= 1000;
		mca_log_err("conn_vsns: %d, vsns_thre_times: %d", vsns, vsns_times);

		if (i == 2) {
			temp[0] = connector_antiburn_get_temperature(conn, 0);
			temp[1] = connector_antiburn_get_temperature(conn, 1);
			mca_log_err("conn_temp_last: %d, %d", temp[0], temp[1]);
		} else if (i < 3 || (i & 1)) {
			temp[0] = last_temp[0];
			temp[1] = last_temp[1];
		} else {
			temp[0] = connector_antiburn_get_temperature(conn, 0);
			rate[0] = temp[0] - last_temp[0];
			conn->connector_temp[0] = temp[0];
			mca_log_err("i: %d, conn_temp: %d, temp_rate: %d", 0, temp[0], rate[0]);
			temp[1] = connector_antiburn_get_temperature(conn, 1);
			rate[1] = temp[1] - last_temp[1];
			conn->connector_temp[1] = temp[1];
			mca_log_err("i: %d, conn_temp: %d, temp_rate: %d", 1, temp[1], rate[1]);

			if ((rate[0] > 0 && temp[0] >= CONN_RISE_TEMP) ||
			    (rate[1] > 0 && temp[1] >= CONN_RISE_TEMP)) {
				mca_log_err("conn_temp continue up, will check v_sns");
				if (vsns_times < CONN_VSNS_TIMES)
					return true;

				for (;;) {
					msleep(1000);
					conn->connector_temp[0] = connector_antiburn_get_temperature(conn, 0);
					conn->connector_temp[1] = connector_antiburn_get_temperature(conn, 1);
					protocol_class_pd_get_cid_status(0, &conn->cid_status);
					mca_log_err("conn_temp_now_2: %d, %d, cid_status: %d",
						    conn->connector_temp[0], conn->connector_temp[1],
						    conn->cid_status);
					if (conn->connector_temp[0] > CONN_MOS_LIMIT_TEMP ||
					    conn->connector_temp[1] > CONN_MOS_LIMIT_TEMP)
						break;
					if (!conn->cid_status)
						return false;
				}
				if (conn->cid_status) {
					connector_antiburn_set_mos(conn, 0);
					mca_log_err("recover anti mosfet for protect it");
				}
				return true;
			}
		}

		protocol_class_pd_get_cid_status(0, &conn->cid_status);
		if (!conn->cid_status) {
			mca_log_err("cid disconnect, skip check");
			return true;
		}
		msleep(1000);
		last_temp[0] = temp[0];
		last_temp[1] = temp[1];
	}
}

static int connector_antiburn_check_status(struct connector_antiburn *conn)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int idx = conn->connector_temp[0] < conn->connector_temp[1];
	int conn_temp = max(conn->connector_temp[0], conn->connector_temp[1]);
	int rate = conn->temp_increase_rate[idx];
	int real_type = 0;
	bool safe;

	conn_temp = max(conn_temp, 25);
	connector_antiburn_read_status(conn);
	mca_log_info("connector_temp: %d(%d/%d), triggered: %d, cid_status: %d, otg_plugin_status: %d, usb_online: %d\n",
		     conn_temp, conn->connector_temp[0], conn->connector_temp[1], conn->triggered,
		     conn->cid_status, conn->otg_plugin_status, conn->usb_online);

	safe = conn_temp < conn->trigger_temp &&
	       (conn_temp < conn->comb_sensorboard_con_trigger_temp ||
		conn->thermal_board_temp > conn->max_thermal_board_temp) &&
	       (conn_temp < conn->comb_rate_conn_trigger_temp ||
		rate < conn->max_temp_increase_rate);

	if (safe || conn->disable_antiburn || conn->triggered ||
	    (!conn->cid_status && !conn->usb_online)) {
		if (conn_temp < conn->recharge_temp && rate < conn->max_temp_increase_rate &&
		    conn->triggered && !conn->otg_plugin_status && !conn->cid_status)
			connector_antiburn_recover(conn, conn_temp, __func__);
		goto out;
	}

	mca_log_err("triggering antiburn, online: %d, otg: %d, cid: %d, temp: %d/%d, increase_rate: %d, thermal_board_temp: %d\n",
		    conn->usb_online, conn->otg_plugin_status, conn->cid_status,
		    conn->connector_temp[0], conn->connector_temp[1], rate,
		    conn->thermal_board_temp);
	protocol_class_get_adapter_type(ADAPTER_TYPE_PD, &real_type);
	connector_antiburn_trigger(conn, real_type, &conn_temp, __func__);
	if (conn->support_hw_antiburn && hwid && hwid->platform_version == 1)
		connector_antiburn_check_mos(conn);

out:
	connector_antiburn_clear_alarm(conn, conn_temp);
	if (conn->otg_plugin_status || conn->usb_online == 1)
		return CONN_FAST_INTERVAL_MS;
	return CONN_SLOW_INTERVAL_MS;
}

static int connector_antiburn_check_status_v2(struct connector_antiburn *conn)
{
	static int not_attched_count;
	int *temp = conn->connector_temp, *rate = conn->temp_increase_rate;
	int max_temp = max(temp[0], temp[1]);
	int conn_temp = max(max_temp, 25000);
	int real_type = 0, real_type_bc = 0;
	bool hot;

	connector_antiburn_read_status(conn);
	mca_log_info("connector_temp:%d:%d, temp_increase_rate:%d:%d, triggered:%d, cid_status:%d, otg_plugin_status: %d, usb_online:%d\n",
		     temp[0], temp[1], rate[0], rate[1], conn->triggered, conn->cid_status,
		     conn->otg_plugin_status, conn->usb_online);

	hot = max_temp >= CONN_MAX_TEMP_MC || conn_temp >= conn->trigger_temp ||
	      (conn_temp >= conn->comb_sensorboard_con_trigger_temp &&
	       conn->thermal_board_temp <= conn->max_thermal_board_temp) ||
	      (temp[0] >= conn->comb_rate_conn_trigger_temp &&
	       rate[0] >= conn->max_temp_increase_rate) ||
	      (temp[1] >= conn->comb_rate_conn_trigger_temp &&
	       rate[1] >= conn->max_temp_increase_rate);

	if (hot && (conn->cid_status || conn->usb_online) && !conn->disable_antiburn &&
	    !conn->triggered) {
		mca_log_err("triggering antiburn conn->usb_online is %d, conn->otg_plugin_status is %d, conn->cid_status is %d\n",
			    conn->usb_online, conn->otg_plugin_status, conn->cid_status);
		mca_log_err("usb_online: %d, otg_plugin_status: %d, conn_therm: %d/%d, temp_increase_rate: %d, thermal_board_temp: %d\n",
			    conn->usb_online, conn->otg_plugin_status, temp[0], temp[1], 0,
			    conn->thermal_board_temp);
		protocol_class_get_adapter_type(0, &real_type);
		protocol_class_get_adapter_type(ADAPTER_TYPE_PD, &real_type_bc);
		if (!real_type)
			real_type = real_type_bc;
		mca_log_info("real_type:%d, real_type_bc:%d\n", real_type, real_type_bc);
		connector_antiburn_trigger(conn, real_type, &conn_temp, __func__);
	} else if (temp[0] < conn->recharge_temp && rate[0] < conn->max_temp_increase_rate &&
		   temp[1] < conn->recharge_temp && rate[1] < conn->max_temp_increase_rate &&
		   conn->triggered && !conn->otg_plugin_status && !conn->cid_status) {
		connector_antiburn_recover(conn, conn_temp, __func__);
	}

	connector_antiburn_clear_alarm(conn, conn_temp);

	if (!conn->otg_plugin_status && conn->usb_online != 1 && !conn->cid_status &&
	    temp[0] < CONN_IDLE_TEMP_MC && temp[1] < CONN_IDLE_TEMP_MC)
		return not_attched_count++ < CONN_IDLE_FAST_CHECKS ? CONN_FAST_INTERVAL_MS :
								      CONN_SLOW_INTERVAL_MS;

	not_attched_count = 0;
	return CONN_FAST_INTERVAL_MS;
}

static void connector_antiburn_monitor_workfunc(struct work_struct *work)
{
	struct connector_antiburn *conn = container_of(to_delayed_work(work),
						       struct connector_antiburn, monitor_work);

	conn->connector_temp[0] = connector_antiburn_get_temperature(conn, 0);
	conn->connector_temp[1] = connector_antiburn_get_temperature(conn, 1);
	connector_antiburn_get_temp_increase_rate(conn);

	if (conn->support_elaboration_anti_strategy)
		conn->monitor_interval = connector_antiburn_check_status_v2(conn);
	else
		conn->monitor_interval = connector_antiburn_check_status(conn);

	mca_queue_delayed_work(&conn->monitor_work, msecs_to_jiffies(conn->monitor_interval));
}

static void connector_antiburn_run_now(struct connector_antiburn *conn)
{
	cancel_delayed_work_sync(&conn->monitor_work);
	mca_queue_delayed_work(&conn->monitor_work, msecs_to_jiffies(CONN_FAST_INTERVAL_MS));
	conn->monitor_interval = CONN_FAST_INTERVAL_MS;
}

static int connector_antiburn_thermal_notifier_event(struct notifier_block *nb,
						     unsigned long event, void *data)
{
	struct connector_antiburn *conn = container_of(nb, struct connector_antiburn, thermal_nb);

	if (event == MCA_EVENT_THERMAL_BOARD_TEMP) {
		conn->thermal_board_temp = *(int *)data / 1000;
		mca_log_info("get thermal_board_temp: %d\n", conn->thermal_board_temp);
	} else {
		mca_log_info("not supported thermal board notifier event: %lu\n", event);
	}

	return 0;
}

static int connector_antiburn_debug_notifier_cb(struct notifier_block *nb,
						unsigned long event, void *data)
{
	struct connector_antiburn *conn = container_of(nb, struct connector_antiburn, debug_nb);

	if (event >= MCA_EVENT_DEBUG_FIRST && event <= MCA_EVENT_DEBUG_LAST) {
		conn->disable_antiburn = *(int *)data;
		mca_log_info("debug[%lu] disable_antiburn: %d\n", event, conn->disable_antiburn);
	}

	return 0;
}

static int connector_antiburn_connect_cb(struct notifier_block *nb, unsigned long event,
					 void *data)
{
	struct connector_antiburn *conn = container_of(nb, struct connector_antiburn, connect_nb);

	if (!conn->support_elaboration_anti_strategy)
		return 0;

	if (conn->monitor_interval == CONN_FAST_INTERVAL_MS) {
		mca_log_info("usb connect, monitor_work already quick, return...");
	} else if (event == MCA_EVENT_USB_ONLINE) {
		mca_log_info("usb connect, run monitor_work now");
		connector_antiburn_run_now(conn);
	}

	return 0;
}

static int connector_antiburn_hw_cb(struct notifier_block *nb, unsigned long event, void *data)
{
	struct connector_antiburn *conn = container_of(nb, struct connector_antiburn, hw_nb);
	int status;

	if (!conn->support_elaboration_anti_strategy)
		return 0;

	if (conn->monitor_interval == CONN_FAST_INTERVAL_MS) {
		mca_log_info("cid/otg connect, monitor_work already quick, return...");
		return 0;
	}

	if (event == MCA_EVENT_CID_STATUS) {
		status = *(int *)data;
		mca_log_info("cid_sts = %d\n", status);
		if (status == 1) {
			mca_log_info("cid_sts, run monitor_work now");
			connector_antiburn_run_now(conn);
		}
	} else if (event == MCA_EVENT_BOOST_STATUS) {
		status = *(int *)data;
		mca_log_info("boost_sts = %d\n", status);
		if (status == 1) {
			mca_log_info("otg connect, run monitor_work now");
			connector_antiburn_run_now(conn);
		}
	}

	return 0;
}

static ssize_t antiburn_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t antiburn_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count);

static struct mca_sysfs_attr_info antiburn_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, ANTIBURN_CONNECTOR_TEMP_1, connector_temp_1),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, ANTIBURN_CONNECTOR_TEMP_2, connector_temp_2),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, ANTIBURN_RESET_VSAFE0V, reset_vsafe0V),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, ANTIBURN_NTC_ALARM, ntc_alarm),
	mca_sysfs_attr_rw(antiburn_sysfs, 0664, ANTIBURN_MOS_CTRL, mos_ctrl),
};

#define ANTIBURN_SYSFS_ATTRS_SIZE ARRAY_SIZE(antiburn_sysfs_field_tbl)

static struct attribute *antiburn_sysfs_attrs[ANTIBURN_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group antiburn_sysfs_attr_group = {
	.attrs = antiburn_sysfs_attrs,
};

static ssize_t antiburn_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct connector_antiburn *conn = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int val;

	info = mca_sysfs_lookup_attr(attr->attr.name, antiburn_sysfs_field_tbl,
				     ANTIBURN_SYSFS_ATTRS_SIZE);
	if (!info)
		return -1;

	if (!conn) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	switch (info->sysfs_attr_name) {
	case ANTIBURN_CONNECTOR_TEMP_1:
	case ANTIBURN_CONNECTOR_TEMP_2:
		val = connector_antiburn_get_temperature(conn, info->sysfs_attr_name);
		if (!conn->support_elaboration_anti_strategy)
			val *= 10;
		break;
	case ANTIBURN_RESET_VSAFE0V:
		val = conn->reset_vsafe0v;
		break;
	case ANTIBURN_NTC_ALARM:
		val = conn->ntc_alarm;
		break;
	case ANTIBURN_MOS_CTRL:
		if (!conn->support_hw_antiburn) {
			mca_log_err("not support_hw_antiburn\n");
			return 0;
		}
		val = gpiod_get_raw_value(gpio_to_desc(conn->mos_ctrl_gpio));
		mca_log_err("show mos_ctrl:%d\n", val);
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t antiburn_sysfs_store(struct device *dev, struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct connector_antiburn *conn = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int val = 0;

	info = mca_sysfs_lookup_attr(attr->attr.name, antiburn_sysfs_field_tbl,
				     ANTIBURN_SYSFS_ATTRS_SIZE);
	if (!info)
		return -1;

	if (!conn) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case ANTIBURN_CONNECTOR_TEMP_1:
	case ANTIBURN_CONNECTOR_TEMP_2:
		conn->fake_temp[info->sysfs_attr_name] = val / 10;
		mca_log_err("set the %d ntc = %d\n", info->sysfs_attr_name, val);
		cancel_delayed_work_sync(&conn->monitor_work);
		mca_queue_delayed_work(&conn->monitor_work, msecs_to_jiffies(CONN_FAST_INTERVAL_MS));
		break;
	case ANTIBURN_MOS_CTRL:
		if (!conn->support_hw_antiburn) {
			mca_log_err("not support_hw_antiburn\n");
			break;
		}
		if (val == 0 || val == 1)
			connector_antiburn_set_mos(conn, val);
		mca_log_err("set mos_ctrl:%d\n", val);
		break;
	default:
		break;
	}

	return count;
}

static int connector_antiburn_dump_log_head(void *data, char *buf, int size)
{
	return snprintf(buf, size, "port_temp port_temp1 shell_temp ");
}

static int connector_antiburn_dump_log_context(void *data, char *buf, int size)
{
	struct connector_antiburn *conn = data;
	int temp0, temp1 = -1;

	if (!conn)
		return snprintf(buf, size, "%-10d%-11d%-11d", -1, -1, -1);

	temp0 = connector_antiburn_get_temperature(conn, 0);
	if (conn->use_double_ntc)
		temp1 = connector_antiburn_get_temperature(conn, 1);

	return snprintf(buf, size, "%-10d%-11d%-11d", temp0, temp1, conn->thermal_board_temp);
}

static struct mca_log_charge_log_ops g_connector_antiburn_log_ops = {
	.dump_log_head = connector_antiburn_dump_log_head,
	.dump_log_context = connector_antiburn_dump_log_context,
};

static void connector_antiburn_parse_dt(struct connector_antiburn *conn, struct device_node *np)
{
	bool milli;

	mca_parse_dts_u32(np, "support_elaboration_anti_strategy",
			  &conn->support_elaboration_anti_strategy, 0);
	/* the elaborated strategy works in milli degrees */
	milli = conn->support_elaboration_anti_strategy;

	mca_parse_dts_u32(np, "trigger_temp", (u32 *)&conn->trigger_temp, milli ? 65000 : 65);
	mca_parse_dts_u32(np, "recharge_temp", (u32 *)&conn->recharge_temp, milli ? 55000 : 55);
	mca_parse_dts_u32(np, "support_soft_antiburn", &conn->support_soft_antiburn, 1);
	mca_parse_dts_u32(np, "support_hw_antiburn", &conn->support_hw_antiburn, 1);
	mca_parse_dts_u32(np, "use_double_ntc", &conn->use_double_ntc, 0);
	mca_parse_dts_u32(np, "antiburn_otg_detect", &conn->antiburn_otg_detect, 1);
	mca_parse_dts_u32(np, "monitor_interval", &conn->monitor_interval, 1000);
	mca_parse_dts_u32(np, "max_temp_increase_rate", (u32 *)&conn->max_temp_increase_rate,
			  milli ? 4000 : 4);
	mca_parse_dts_string(np, "thermal-zone-name", &conn->thermal_zone_name[0]);
	mca_parse_dts_string(np, "thermal-zone-name2", &conn->thermal_zone_name[1]);
	mca_parse_dts_u32(np, "comb_sensorboard_con_trigger_temp",
			  (u32 *)&conn->comb_sensorboard_con_trigger_temp, milli ? 60000 : 60);
	mca_parse_dts_u32(np, "comb_rate_conn_trigger_temp",
			  (u32 *)&conn->comb_rate_conn_trigger_temp,
			  milli ? 35000 : 35);
	mca_parse_dts_u32(np, "max_thermal_board_temp", (u32 *)&conn->max_thermal_board_temp, 50);
	mca_parse_dts_u32(np, "otg_boost_src", &conn->otg_boost_src, 2);
	mca_parse_dts_u32(np, "en_src", &conn->en_src, 0);
	conn->support_base_flip = of_property_read_bool(np, "support-base-flip");

	mca_log_err("%d:%d:%d:%d:%d:%d", conn->support_elaboration_anti_strategy,
		    conn->trigger_temp, conn->recharge_temp, conn->max_temp_increase_rate,
		    conn->comb_sensorboard_con_trigger_temp, conn->comb_rate_conn_trigger_temp);
}

static int connector_antiburn_gpio_init(struct connector_antiburn *conn)
{
	int ret;

	mca_log_info("Hw antiburn init gpio\n");
	conn->mos_ctrl_gpio = -1;
	if (!conn->support_hw_antiburn) {
		mca_log_info("No gpio config\n");
		return -1;
	}

	conn->mos_ctrl_gpio = of_get_named_gpio(conn->dev->of_node, "mos-ctrl-gpio", 0);
	if (conn->mos_ctrl_gpio < 0)
		mca_log_err("failed to parse mos ctrl gpio\n");

	ret = gpio_request(conn->mos_ctrl_gpio, "mos-ctrl-gpio");
	if (ret) {
		mca_log_err("unable to request antiburn mos ctrl gpio ret is %d\n", ret);
		conn->mos_ctrl_gpio = -1;
		return ret;
	}

	ret = gpiod_direction_output_raw(gpio_to_desc(conn->mos_ctrl_gpio), 0);
	if (ret) {
		mca_log_err("unable to set direction for pmic gpio\n");
		return ret;
	}

	return 0;
}

static int connector_antiburn_probe(struct platform_device *pdev)
{
	static int probe_cnt;
	struct connector_antiburn *conn;
	int ret;

	mca_log_info("probe_cnt = %d\n", ++probe_cnt);

	conn = devm_kzalloc(&pdev->dev, sizeof(*conn), GFP_KERNEL);
	if (!conn)
		return -ENOMEM;

	conn->dev = &pdev->dev;
	platform_set_drvdata(pdev, conn);

	connector_antiburn_parse_dt(conn, pdev->dev.of_node);

	ret = connector_antiburn_gpio_init(conn);
	if (ret) {
		mca_log_err("connector_antiburn_gpio_init failed, err is %d\n", ret);
		goto err;
	}

	conn->tz[0] = thermal_zone_get_zone_by_name(conn->thermal_zone_name[0]);
	if (IS_ERR(conn->tz[0])) {
		mca_log_err("thermal zone get conn_therm failed\n");
		goto err;
	}

	if (conn->use_double_ntc) {
		conn->tz[1] = thermal_zone_get_zone_by_name(conn->thermal_zone_name[1]);
		if (IS_ERR(conn->tz[1])) {
			mca_log_err("thermal zone get conn_therm2 failed\n");
			goto err;
		}
	}

	g_conn = conn;

	conn->thermal_nb.notifier_call = connector_antiburn_thermal_notifier_event;
	mca_event_block_notify_register(MCA_EVENT_TYPE_THERMAL, &conn->thermal_nb);
	conn->debug_nb.notifier_call = connector_antiburn_debug_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_DEBUG, &conn->debug_nb);
	conn->connect_nb.notifier_call = connector_antiburn_connect_cb;
	mca_event_block_notify_register(MCA_EVENT_USB_CONNECT, &conn->connect_nb);
	conn->hw_nb.notifier_call = connector_antiburn_hw_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_HW_INFO, &conn->hw_nb);

	INIT_DELAYED_WORK(&conn->monitor_work, connector_antiburn_monitor_workfunc);
	mca_queue_delayed_work(&conn->monitor_work, msecs_to_jiffies(conn->monitor_interval));

	mca_log_charge_log_register(MCA_CHARGE_LOG_CONNECTOR, &g_connector_antiburn_log_ops, conn);

	mca_sysfs_init_attrs(antiburn_sysfs_attrs, antiburn_sysfs_field_tbl,
			     ANTIBURN_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("hw_monitor", "connector", conn->dev,
				    &antiburn_sysfs_attr_group);

	mca_log_err("probe OK");

	return 0;

err:
	if (conn->mos_ctrl_gpio >= 0)
		gpio_free(conn->mos_ctrl_gpio);
	return -EPROBE_DEFER;
}

static void connector_antiburn_remove(struct platform_device *pdev)
{
	struct connector_antiburn *conn = platform_get_drvdata(pdev);

	mca_sysfs_remove_link_group("hw_monitor", "connector", &pdev->dev,
				    &antiburn_sysfs_attr_group);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_THERMAL, &conn->thermal_nb);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_DEBUG, &conn->debug_nb);
	mca_event_block_notify_unregister(MCA_EVENT_USB_CONNECT, &conn->connect_nb);
	mca_event_block_notify_unregister(MCA_EVENT_TYPE_HW_INFO, &conn->hw_nb);
	cancel_delayed_work_sync(&conn->monitor_work);
	g_conn = NULL;

	if (conn->mos_ctrl_gpio >= 0) {
		gpio_free(conn->mos_ctrl_gpio);
		mca_log_info("remove mos ctrl gpio success");
	}
}

static const struct of_device_id match_table[] = {
	{ .compatible = "xiaomi,connector_antiburn" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver connector_antiburn_driver = {
	.driver = {
		.name = "connector_antiburn",
		.of_match_table = match_table,
	},
	.probe = connector_antiburn_probe,
	.remove = connector_antiburn_remove,
};
module_platform_driver(connector_antiburn_driver);

MODULE_DESCRIPTION("Connector antiburn");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
MODULE_LICENSE("GPL v2");
