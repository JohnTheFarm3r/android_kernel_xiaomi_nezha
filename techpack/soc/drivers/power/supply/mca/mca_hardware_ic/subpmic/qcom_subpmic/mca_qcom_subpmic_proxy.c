// SPDX-License-Identifier: GPL-2.0-only
/*
 * Proxy for the charger firmware on the ADSP: buck charger, QC and BC1.2 ops
 * of the mca platform classes are forwarded as mca_adsp_glink properties, and
 * ADSP notifications are turned into mca events, strategy calls and uevents.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/reboot.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_event.h>
#include <linux/mca/common/mca_log.h>
#include <linux/soc/qcom/battery_charger.h>

#define MCA_LOG_TAG "qcom_subpmic"

#define PROP_SHIP_MODE			0x5
#define PROP_SHUTDOWN			0x6
#define PROP_TOO_HOT_LIMIT		0x7
#define PROP_OVP_VTH			0x8
#define PROP_WLS_ICL			0x1003
#define PROP_WLS_INPUT_SUSPEND		0x1004
#define PROP_WLS_CURR			0x1007
#define PROP_WLS_VDD_FLAG		0x100c
#define PROP_CHG_STATUS			0x2001
#define PROP_CHG_TYPE			0x2002
#define PROP_CHG_ENABLE			0x2003
#define PROP_BUCK_FSW			0x2004
#define PROP_ICHG			0x2005
#define PROP_ITERM			0x2006
#define PROP_VTERM			0x2007
#define PROP_ICL			0x2008
#define PROP_INPUT_VOLT_LIMIT		0x2009
#define PROP_PRECHG_CURR		0x200a
#define PROP_PRECHG_VOLT		0x200b
#define PROP_VSYS			0x200c
#define PROP_OTG_BOOST_STATUS		0x200d
#define PROP_OTG_GATE_STATUS		0x200e
#define PROP_BOOST_ENABLE		0x200f
#define PROP_BOOST_SRC			0x2010
#define PROP_SUPPORT_CID		0x2011
#define PROP_BOOST_VOLT			0x2012
#define PROP_QC_VOLT			0x2013
#define PROP_AICL_ENABLE		0x2014
#define PROP_RERUN_AICL			0x2015
#define PROP_RESTART_AICL		0x2016
#define PROP_AICL_CONT_THD		0x2017
#define PROP_AICL_START_AT_MAX		0x2018
#define PROP_OPT_FSW			0x2019
#define PROP_ADAPTER_ALLOW_OVERRIDE	0x201a
#define PROP_QC3_VOLT			0x201b
#define PROP_INPUT_SUSPEND		0x201c
#define PROP_CP_PRESENT			0x201d
#define PROP_QC_VOLT_CMD		0x201e
#define PROP_LPD_SBU1			0x201f
#define PROP_LPD_SBU2			0x2020
#define PROP_LPD_CC1			0x2021
#define PROP_LPD_CC2			0x2022
#define PROP_LPD_DP			0x2023
#define PROP_LPD_DM			0x2024
#define PROP_LPD_CONTROL		0x2025
#define PROP_LPD_UART_CONTROL		0x2026
#define PROP_PACK_VBAT			0x2027
#define PROP_PACK_IBAT			0x2028
#define PROP_EU_MODEL			0x2029
#define PROP_ICL_STATUS			0x202a
#define PROP_PACK_TBAT			0x202b
#define PROP_SCREEN_STATUS		0x202d
#define PROP_BATT_DIFFSENSE		0x202e
#define PROP_HW_RECHG_THRESHOLD		0x202f
#define PROP_ITERM_ENABLE		0x2030
#define PROP_RERUN_PMIC			0x2031
#define PROP_USB_INPUT_SWAP		0x10005
#define PROP_WLS_INPUT_SWAP		0x10006
#define PROP_USB_ONLINE			0x20001
#define PROP_USB_VBUS			0x20002
#define PROP_USB_SNS_VOLT		0x20003
#define PROP_USB_IBUS			0x20004
#define PROP_LPD_ENABLE			0x20009
#define PROP_LPD_STATUS			0x2000a
#define PROP_USB_ADAP_TYPE		0x2000c
#define PROP_USBIN_RT_STS		0x2000e
#define PROP_PDOS			0x21014
#define PROP_AUDIO_STATUS		0x2102c

/* the ADSP returns four values */
#define ICL_STATUS_LEN			16

#define USBIN_COLLAPSE_RT_STS		BIT(1)

#define CHG_STATUS_TERMINATION		5

enum subpmic_notify {
	NOTIFY_USB_TYPE = 0,
	NOTIFY_PD_VERIFY = 2,
	NOTIFY_BOOST = 3,
	NOTIFY_LPD_STATUS = 4,
	NOTIFY_PD_EVENT = 5,
	NOTIFY_CC_SHORT_VBUS = 6,
	NOTIFY_PPS_PTF = 7,
	NOTIFY_SNK_POWER_SUSPEND = 8,
	NOTIFY_CP_REVERT = 9,
	NOTIFY_OTG_CP_CONFIG = 10,
	NOTIFY_SOFT_CID = 11,
	NOTIFY_CID_STS = 12,
};

#define MCA_EVENT_TYPE_CONNECT		0
#define MCA_EVENT_USB_DISCONNECT	0
#define MCA_EVENT_USB_CONNECT		1

#define MCA_EVENT_TYPE_CHARGER		1
#define MCA_EVENT_CHARGER_TYPE		5
#define MCA_EVENT_PD_VERIFY_START	6
#define MCA_EVENT_SNK_POWER_SUSPEND	70

#define MCA_EVENT_TYPE_HW_INFO		4
#define MCA_EVENT_LPD_STATUS		42
#define MCA_EVENT_PMIC_INIT_DONE	43
#define MCA_EVENT_RP_SHORT_VBUS		44
#define MCA_EVENT_QUICK_REVCHG		47
#define MCA_EVENT_BOOST_STATUS		48
#define MCA_EVENT_CID_STATUS		49
#define MCA_EVENT_OTG_PRESENT		74

#define MCA_EVENT_TYPE_CHG_STATUS	5
#define MCA_EVENT_GLINK_DOWN		52
#define MCA_EVENT_GLINK_UP		53

#define MCA_EVENT_TYPE_PD		8
#define MCA_EVENT_PD_NOTIFY		67

#define STRATEGY_BUCKCHG		0
#define STRATEGY_QUICKCHG		1
#define STRATEGY_WLS_QUICK		3
#define STRATEGY_WLS_REV		4
#define STRATEGY_EV_PPS_PTF		57
#define STRATEGY_EV_OTG_BOOST		74

#define MIEVENT_SOFT_CID		35

#define USB_TYPE_HVDCP			5
#define USB_TYPE_HVDCP3P5		8

#define QC_VOLT_MIN_MV			5000
#define QC_VOLT_MAX_MV			12000
#define QC_VBUS_PRESENT_MV		4000
#define QC_VBUS_POLL_MS			50

/* reverse charging through the CP needs VBUS from the OTG boost to drop first */
#define OTG_CP_VBUS_LOW_MV		5200
#define OTG_CP_VBUS_LOW_COUNT		2
#define OTG_CP_VBUS_POLL_MAX		100

#define SYNC_CFG_RETRY_MAX		100

#define UEVENT_BUF_LEN			500

struct platform_class_buckchg_ops {
	int (*is_init_ok)(void *data);
	int (*enable_hvdcp)(void *data, int val);
	int (*get_online)(void *data, int *val);
	int (*is_charge_done)(void *data, bool *val);
	int (*get_hiz_status)(void *data, int *val);
	int (*get_input_volt_lmt)(void *data, int *val);
	int (*get_input_curr_lmt)(void *data, int *val);
	int (*set_ovp_vth)(void *data, int val);
	int (*get_ovp_vth)(void *data, int *val);
	int (*get_bus_curr)(void *data, int *val);
	int (*get_bus_volt)(void *data, int *val);
	int (*get_usb_sns_volt)(void *data, int *val);
	int (*get_ac_volt)(void *data, int *val);
	int (*get_batt_volt_sns)(void *data, int *val);
	int (*get_batt_volt)(void *data, int *val);
	int (*get_batt_curr)(void *data, int *val);
	int (*get_sys_volt)(void *data, int *val);
	int (*get_bus_tsns)(void *data, int *val);
	int (*get_batt_tsns)(void *data, int *val);
	int (*get_die_temp)(void *data, int *val);
	int (*get_batt_id)(void *data, int *val);
	int (*get_chg_status)(void *data, int *val);
	int (*get_chg_type)(void *data, int *val);
	int (*get_term_curr)(void *data, int *val);
	int (*get_term_volt)(void *data, int *val);
	int (*get_wls_curr)(void *data, int *val);
	int (*set_hiz)(void *data, bool en);
	int (*set_wls_hiz)(void *data, bool en);
	int (*set_input_curr_lmt)(void *data, int val);
	int (*set_wls_input_curr_lmt)(void *data, int val);
	int (*get_wls_input_curr_lmt)(void *data, int *val);
	int (*set_input_volt_lmt)(void *data, int val);
	int (*set_ichg)(void *data, int val);
	int (*set_chg)(void *data, bool en);
	int (*set_buck_fsw)(void *data, int val);
	int (*set_otg)(void *data, bool en);
	int (*set_otg_curr)(void *data, int val);
	int (*set_otg_volt)(void *data, int val);
	int (*set_term)(void *data, bool en);
	int (*set_term_curr)(void *data, int val);
	int (*set_term_volt)(void *data, int val);
	int (*adc_enable)(void *data, bool en);
	int (*set_prechg_volt)(void *data, int val);
	int (*set_prechg_curr)(void *data, int val);
	int (*force_dpdm)(void *data, int val);
	int (*request_dpdm)(void *data, bool en);
	int (*set_wd_timeout)(void *data, int val);
	int (*kick_wd)(void *data);
	int (*set_qc_volt)(void *data, int val);
	int (*set_usb_aicl_cont_thd)(void *data, int val);
	int (*get_usb_aicl_cont_thd)(void *data, int *val);
	int (*set_usb_aicl_start_at_max)(void *data, bool en);
	int (*set_opt_fws)(void *data, int val);
	int (*usb_adapter_allow_override)(void *data, bool en);
	int (*set_qc3_volt)(void *data, int val);
	int (*get_otg_boost_src)(void *data, int *val);
	int (*get_otg_gate_enable_status)(void *data, int *val);
	int (*get_otg_boost_enable_status)(void *data, int *val);
	int (*set_boost_enable)(void *data, int val);
	int (*set_boost_voltage)(void *data, int val);
	int (*set_aicl_enable)(void *data, bool en);
	int (*set_rerun_aicl)(void *data, bool en);
	int (*set_restart_aicl)(void *data, bool en);
	int (*is_support_cid)(void *data, bool *val);
	int (*set_ship_mode)(void *data, bool en);
	int (*get_ship_mode)(void *data, bool *val);
	int (*set_wls_vdd_flag)(void *data, bool en);
	int (*get_lpd_enable)(void *data, int *val);
	int (*get_lpd_status)(void *data, int *val);
	int (*get_lpd_sbu1)(void *data, int *val);
	int (*get_lpd_sbu2)(void *data, int *val);
	int (*get_lpd_cc1)(void *data, int *val);
	int (*get_lpd_cc2)(void *data, int *val);
	int (*get_lpd_dp)(void *data, int *val);
	int (*get_lpd_dm)(void *data, int *val);
	int (*set_lpd_sbu1)(void *data, int val);
	int (*set_lpd_control)(void *data, int val);
	int (*get_lpd_control)(void *data, int *val);
	int (*set_lpd_uart_control)(void *data, int val);
	int (*get_lpd_uart_control)(void *data, int *val);
	int (*get_pack_vbat)(void *data, int *val);
	int (*get_pack_ibat)(void *data, int *val);
	int (*set_eu_model)(void *data, bool en);
	int (*get_icl_status)(void *data, int *val);
	int (*set_too_hot_limit)(void *data, int val);
	int (*get_pack_tbat)(void *data, int *val);
	int (*get_usbin_collapse_rt_sts)(void *data, int *val);
	int (*set_screen_status)(void *data, bool en);
	int (*set_audio_status)(void *data, int val);
	int (*get_usb_input_swap)(void *data, bool *val);
	int (*get_wls_input_swap)(void *data, bool *val);
	int (*get_otg_wls_mutex)(void *data, bool *val);
	int (*set_en_batt_diffsense)(void *data, bool en);
	int (*set_hw_rechg_threshold)(void *data, int val);
	int (*get_hw_rechg_threshold)(void *data, int *val);
	int (*set_iterm_enable)(void *data, bool en);
	int (*set_rerun_pmic)(void *data);
};

static_assert(offsetof(struct platform_class_buckchg_ops, set_rerun_pmic) == 0x300);

struct protocol_class_qc_ops {
	int (*get_qc_type)(int *type, void *data);
	int (*set_volt)(void *data, int volt);
	int (*set_volt_cmd)(void *data, int cmd);
	int (*qc3_check_class_type)(int *type, void *data);
};

struct platform_bc12_class_ops {
	int (*det_en)(int en, void *data);
	int (*get_real_type)(int *type, void *data);
};

struct mca_adsp_glink_ops {
	void (*state_cb)(void *data);
	void (*sync_cb)(void *data);
	void (*notify_cb)(int type, void *data, int len, void *priv);
};

extern int mca_adsp_glink_read_prop(u32 prop, void *buf, size_t len) __weak;
extern int mca_adsp_glink_write_prop(u32 prop, void *buf, size_t len) __weak;
extern int mca_adsp_glink_resister_ops(struct mca_adsp_glink_ops *ops, void *data) __weak;
extern int platform_bc12_class_ops_register(unsigned int idx, struct platform_bc12_class_ops *ops,
					    void *data) __weak;
extern int protocol_class_qc_register_ops(unsigned int idx, struct protocol_class_qc_ops *ops,
					  void *data) __weak;
extern int platform_class_buckchg_ops_register(int role, void *data,
					       struct platform_class_buckchg_ops *ops) __weak;
extern int protocol_class_pd_get_pd_active(int role, int *active) __weak;
extern int protocol_class_pd_set_pd_active(int role, int active) __weak;
extern int platform_class_cp_get_present(int role, bool *present) __weak;
extern int platform_class_cp_get_chip_vendor(int role, int *vendor) __weak;
extern int platform_class_cp_get_bus_voltage(int role, int *vbus_mv) __weak;
extern int platform_class_cp_enable_adc(int role, bool en) __weak;
extern int platform_class_cp_set_revchg(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate(int role, bool en) __weak;
extern int platform_class_cp_enable_ovpgate_with_check(int role, bool en, bool check) __weak;
extern int platform_class_wireless_get_reverse_chg_en(int role, int *en) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;
extern int platform_class_wireless_set_rx_standby_mode(int role, bool en) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern void mca_event_block_notify(unsigned int type, unsigned long event, void *data) __weak;
extern void mca_event_report_uevent(struct mca_event_uevent *uevent) __weak;
extern void mca_charge_mievent_report(int event_index, void *data, int size) __weak;
extern void mca_charge_mievent_set_state(int state, int event_index) __weak;

struct qcom_subpmic_event {
	struct list_head list;
	int type;
	int value;
};

struct qcom_subpmic {
	struct device *dev;
	struct delayed_work usb_type_work;
	struct work_struct notify_change_work;
	struct work_struct otg_cp_config_work;
	int otg_cp_config;
	bool ship_mode;
	struct notifier_block ship_mode_nb;
	struct notifier_block shutdown_nb;
	struct delayed_work sync_cfg_work;
	struct list_head event_list;
	/* protects event_list, taken in the glink callback */
	spinlock_t event_lock;
	bool support_2s_charging;
	bool support_dual_panel;
	bool support_multi_bc12;
	bool support_cid;
	bool otg_wls_mutex;
	int otg_boost_src;
	int usb_online;
	int wls_online;
	int real_type;
	int glink_down;
	int init_ok;
	int lpd_status;
	int cc_short_vbus;
	int pps_ptf;
	u8 cp_revert[4];
	int soft_cid;
	u8 snk_power_suspend;
	bool eu_model;
	int reverse_chg_en;
	int cid_sts;
	int last_boost;
};

int qti_battery_charger_get_prop(const char *name, enum battery_charger_prop prop_id, int *val)
{
	if (!val)
		return -EINVAL;

	/* fixed battery resistance in uOhm, the ADSP is not asked */
	*val = prop_id == BATTERY_RESISTANCE ? 100000 : 0;

	return 0;
}
EXPORT_SYMBOL(qti_battery_charger_get_prop);

int mca_subpmic_proxy_get_otg_wls_mutex(void *data, bool *otg_wls_mutex)
{
	struct qcom_subpmic *sp = data;

	if (!sp || !otg_wls_mutex)
		return -EINVAL;

	*otg_wls_mutex = sp->otg_wls_mutex;

	return 0;
}
EXPORT_SYMBOL(mca_subpmic_proxy_get_otg_wls_mutex);

static int qcom_subpmic_get_usb_real_type(int *type, void *data)
{
	struct qcom_subpmic *sp = data;

	*type = sp->real_type;

	return 0;
}

static int qcom_subpmic_set_qc_volt(void *data, int volt)
{
	struct qcom_subpmic *sp = data;
	bool qc3p5 = sp->real_type == USB_TYPE_HVDCP3P5;
	unsigned int step_mv = qc3p5 ? 20 : 200;
	unsigned int step_ms = qc3p5 ? 5 : 50;
	ktime_t start = ktime_get_boottime();
	int vbus = 0;
	int margin, diff, target, ret;
	unsigned int delta;
	s64 timeout_ms;

	if (volt < QC_VOLT_MIN_MV || volt > QC_VOLT_MAX_MV) {
		mca_log_err("invalid qc voltage: %d\n", volt);
		return -1;
	}

	margin = qc3p5 ? 500 : 800;
	mca_adsp_glink_read_prop(PROP_USB_VBUS, &vbus, sizeof(vbus));
	vbus /= 1000;
	diff = volt - vbus;
	/* the wait ends once VBUS is within the margin of the requested voltage */
	target = diff > 0 ? volt - margin : volt + margin;
	mca_log_info("real_type: %d, volt: %d, vbus: %d\n", sp->real_type, volt, vbus);

	ret = mca_adsp_glink_write_prop(PROP_QC_VOLT, &volt, sizeof(volt));
	if (ret || sp->real_type == USB_TYPE_HVDCP || volt == QC_VOLT_MIN_MV)
		return ret;

	delta = abs(diff);
	if (delta < step_mv)
		return 0;

	timeout_ms = delta / step_mv * step_ms;
	do {
		msleep(QC_VBUS_POLL_MS);
		mca_adsp_glink_read_prop(PROP_USB_VBUS, &vbus, sizeof(vbus));
		vbus /= 1000;
		mca_log_info("vbus: %d\n", vbus);
		if (vbus < QC_VBUS_PRESENT_MV || !sp->usb_online) {
			mca_log_err("usb removed, break\n");
			return 0;
		}
		if ((diff > 0 && vbus > target) || (diff < 0 && vbus < target))
			return 0;
	} while (ktime_ms_delta(ktime_get_boottime(), start) <= timeout_ms);

	mca_log_info("wait time out, break\n");

	return 0;
}

static int qcom_subpmic_set_qc_volt_cmd(void *data, int cmd)
{
	mca_log_info("set_qc_volt_cmd: %d", cmd);

	return mca_adsp_glink_write_prop(PROP_QC_VOLT_CMD, &cmd, sizeof(cmd));
}

static int qcom_subpmic_get_bus_volt(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_USB_VBUS, val, sizeof(*val));
}

static void qcom_subpmic_update_usb_online(struct qcom_subpmic *sp, int online)
{
	if (sp->usb_online == online)
		return;

	mca_log_err("update usb online: %d->%d\n", sp->usb_online, online);
	sp->usb_online = online;
	if (online) {
		protocol_class_pd_set_pd_active(0, 1);
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_CONNECT, NULL);
	} else {
		protocol_class_pd_set_pd_active(0, 0);
		mca_event_block_notify(MCA_EVENT_TYPE_CONNECT, MCA_EVENT_USB_DISCONNECT, NULL);
		pm_relax(sp->dev);
	}
}

static void qcom_subpmic_update_usb_real_type(struct qcom_subpmic *sp, int type)
{
	/* after an ADSP restart the type is reported again even if unchanged */
	if (sp->real_type == type && !sp->glink_down)
		return;

	mca_log_err("update usb real type: %d->%d\n", sp->real_type, type);
	sp->real_type = type;
	sp->glink_down = 0;
	mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_CHARGER_TYPE, &sp->real_type);
}

static void qcom_subpmic_update_usb_type_work(struct work_struct *work)
{
	struct qcom_subpmic *sp = container_of(to_delayed_work(work), struct qcom_subpmic,
					       usb_type_work);
	int online = 0, type = 0, pd_active = 0;
	int ret;

	if (sp->support_multi_bc12) {
		protocol_class_pd_get_pd_active(1, &pd_active);
		if (pd_active)
			return;
	}

	ret = mca_adsp_glink_read_prop(PROP_USB_ONLINE, &online, sizeof(online));
	if (ret < 0) {
		mca_log_err("Failed to read usb_online rc=%d\n", ret);
		goto requeue;
	}
	qcom_subpmic_update_usb_online(sp, online);

	if (!sp->init_ok) {
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_PMIC_INIT_DONE, NULL);
		sp->init_ok = 1;
	}

	ret = mca_adsp_glink_read_prop(PROP_USB_ADAP_TYPE, &type, sizeof(type));
	if (ret < 0) {
		mca_log_err("Failed to read USB_ADAP_TYPE rc=%d\n", ret);
		goto requeue;
	}
	qcom_subpmic_update_usb_real_type(sp, type);

	return;

requeue:
	queue_delayed_work(system_wq, &sp->usb_type_work, msecs_to_jiffies(2000));
}

static void qcom_subpmic_sync_cfg_work(struct work_struct *work)
{
	struct qcom_subpmic *sp = container_of(to_delayed_work(work), struct qcom_subpmic,
					       sync_cfg_work);
	static int count;
	bool cp_present = false;
	int ret;

	ret = platform_class_cp_get_present(0, &cp_present);
	if (ret) {
		mca_log_err("Failed to get cp state, rc=%d\n", ret);
		goto retry;
	}

	ret = mca_adsp_glink_write_prop(PROP_CP_PRESENT, &cp_present, sizeof(cp_present));
	if (ret) {
		mca_log_err("Failed to send cp state, rc=%d\n", ret);
		goto retry;
	}

	ret = mca_adsp_glink_read_prop(PROP_BOOST_SRC, &sp->otg_boost_src,
				       sizeof(sp->otg_boost_src));
	if (ret) {
		mca_log_err("Failed to get boost source, rc=%d\n", ret);
		goto retry;
	}

	ret = mca_adsp_glink_read_prop(PROP_SUPPORT_CID, &sp->support_cid, sizeof(sp->support_cid));
	if (ret) {
		mca_log_err("Failed to get cid config, rc=%d\n", ret);
		goto retry;
	}

	ret = mca_adsp_glink_write_prop(PROP_EU_MODEL, &sp->eu_model, sizeof(sp->eu_model));
	if (ret) {
		mca_log_err("Failed to send eu model, rc=%d\n", ret);
		goto retry;
	}

	mca_log_err("sync config to bp success\n");

	return;

retry:
	if (count++ < SYNC_CFG_RETRY_MAX)
		queue_delayed_work(system_wq, &sp->sync_cfg_work, msecs_to_jiffies(1000));
}

static void qcom_subpmic_notify_change_work(struct work_struct *work)
{
	struct qcom_subpmic *sp = container_of(work, struct qcom_subpmic, notify_change_work);
	struct qcom_subpmic_event *evt;
	int pdos = 1;
	bool off;

	for (;;) {
		spin_lock(&sp->event_lock);
		evt = list_first_entry_or_null(&sp->event_list, struct qcom_subpmic_event, list);
		if (evt)
			list_del(&evt->list);
		spin_unlock(&sp->event_lock);
		if (!evt)
			break;

		switch (evt->type) {
		case NOTIFY_PD_VERIFY:
			mca_adsp_glink_write_prop(PROP_PDOS, &pdos, sizeof(pdos));
			mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_PD_VERIFY_START,
					       NULL);
			break;
		case NOTIFY_BOOST:
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_BOOST_STATUS,
					       &evt->value);
			if (sp->otg_wls_mutex) {
				mca_log_info("recv enable_boost_notify notfiy 2\n");
				mca_strategy_func_process(STRATEGY_WLS_REV, STRATEGY_EV_OTG_BOOST,
							  evt->value);
				mca_strategy_func_process(STRATEGY_WLS_QUICK, STRATEGY_EV_OTG_BOOST,
							  evt->value);
			} else if (evt->value) {
				mca_log_err("otg connected, notify wls 22.5W revchg to stop\n");
				mca_strategy_func_process(STRATEGY_WLS_REV, STRATEGY_EV_OTG_BOOST,
							  1);
			}

			off = !evt->value;
			if (!sp->otg_boost_src) {
				if (off)
					memset(sp->cp_revert, 0, sizeof(sp->cp_revert));
				mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,
						       MCA_EVENT_QUICK_REVCHG, sp->cp_revert);
				break;
			}

			mca_log_err("enable_ovpgate: %d\n", off);
			platform_class_cp_enable_ovpgate_with_check(0, false, off);
			if (off) {
				sp->cp_revert[2] = 0;
				sp->cp_revert[3] = 1;
				mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO,
						       MCA_EVENT_QUICK_REVCHG, sp->cp_revert);
				memset(sp->cp_revert, 0, sizeof(sp->cp_revert));
			}
			break;
		case NOTIFY_PD_EVENT:
			mca_event_block_notify(MCA_EVENT_TYPE_PD, MCA_EVENT_PD_NOTIFY, NULL);
			break;
		default:
			break;
		}

		kfree(evt);
	}
}

static void qcom_subpmic_otg_cp_config(struct qcom_subpmic *sp, bool en)
{
	int vbus_mv = 0;
	int count, i;
	bool mutex;

	if (!sp) {
		mca_log_err("qcom_subpmic is null\n");
		platform_class_cp_set_revchg(0, en);
		return;
	}

	mutex = sp->otg_wls_mutex;
	if (mutex && en) {
		mca_log_info("get reverse_chg_en %d\n", sp->reverse_chg_en);
		if (sp->wls_online || sp->reverse_chg_en) {
			platform_class_cp_enable_adc(0, true);
			count = 0;
			for (i = 0; i < OTG_CP_VBUS_POLL_MAX; i++) {
				platform_class_cp_get_bus_voltage(0, &vbus_mv);
				mca_log_debug("get cp vbus_mv: %d, count %d\n", vbus_mv, count);
				count = vbus_mv < OTG_CP_VBUS_LOW_MV ? count + 1 : 0;
				if (count > OTG_CP_VBUS_LOW_COUNT)
					break;
				usleep_range(10000, 12000);
			}
		}
	}

	if (en) {
		platform_class_cp_set_revchg(0, true);
		if (mutex) {
			platform_class_cp_enable_adc(0, false);
			platform_class_wireless_set_rx_standby_mode(0, true);
		}
	} else {
		platform_class_cp_set_revchg(0, false);
		if (mutex)
			platform_class_cp_enable_adc(0, false);
	}
}

static void qcom_subpmic_otg_cp_config_work(struct work_struct *work)
{
	struct qcom_subpmic *sp = container_of(work, struct qcom_subpmic, otg_cp_config_work);

	qcom_subpmic_otg_cp_config(sp, sp->otg_cp_config);
}

static int qcom_subpmic_ship_mode(struct notifier_block *nb, unsigned long code, void *unused)
{
	struct qcom_subpmic *sp = container_of(nb, struct qcom_subpmic, ship_mode_nb);
	int cp_vendor = -1;
	int ret;

	if ((code != SYS_POWER_OFF && code != SYS_DOWN) || !sp->ship_mode)
		return NOTIFY_DONE;

	platform_class_cp_get_chip_vendor(0, &cp_vendor);
	mca_log_err("set adsp shipmode, cp_vendor: %d\n", cp_vendor);
	if ((unsigned int)cp_vendor >= 2)
		platform_class_cp_enable_ovpgate(0, false);

	ret = mca_adsp_glink_write_prop(PROP_SHIP_MODE, &code, sizeof(code));
	if (ret < 0)
		pr_emerg("Failed to write ship mode: %d\n", ret);

	return NOTIFY_DONE;
}

static int qcom_subpmic_shutdown_cb(struct notifier_block *nb, unsigned long code, void *unused)
{
	int ret;

	if (code != SYS_POWER_OFF && code != SYS_DOWN)
		return NOTIFY_DONE;

	mca_log_info("start adsp shutdown\n");
	ret = mca_adsp_glink_write_prop(PROP_SHUTDOWN, &code, sizeof(code));
	if (ret < 0)
		pr_emerg("Failed to write shutdown cmd to adsp: %d\n", ret);

	return NOTIFY_DONE;
}

static int qcom_subpmic_bc12_det_en(int en, void *data)
{
	return 0;
}

static int qcom_subpmic_is_init_ok(void *data)
{
	struct qcom_subpmic *sp = data;

	if (!sp || !sp->init_ok)
		return -1;

	return sp->init_ok;
}

static int qcom_subpmic_get_online(void *data, int *val)
{
	struct qcom_subpmic *sp = data;

	*val = sp->usb_online;

	return 0;
}

static int qcom_subpmic_is_charge_done(void *data, bool *val)
{
	int status = 0;
	int ret;

	ret = mca_adsp_glink_read_prop(PROP_CHG_STATUS, &status, sizeof(status));
	if (ret < 0)
		return ret;

	*val = status == CHG_STATUS_TERMINATION;

	return 0;
}

static int qcom_subpmic_get_input_current_limit(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_ICL, val, sizeof(*val));
}

static int qcom_subpmic_set_ovp_vth(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_OVP_VTH, &val, sizeof(val));
}

static int qcom_subpmic_get_ovp_vth(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_OVP_VTH, val, sizeof(*val));
}

static int qcom_subpmic_get_bus_curr(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_USB_IBUS, val, sizeof(*val));
}

static int qcom_subpmic_get_usb_sns_volt(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_USB_SNS_VOLT, val, sizeof(*val));
}

static int qcom_subpmic_get_vsys_volt(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_VSYS, val, sizeof(*val));
}

static int qcom_subpmic_get_chg_status(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_CHG_STATUS, val, sizeof(*val));
}

static int qcom_subpmic_get_chg_type(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_CHG_TYPE, val, sizeof(*val));
}

static int qcom_subpmic_get_term_current(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_ITERM, val, sizeof(*val));
}

static int qcom_subpmic_get_term_volt(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_VTERM, val, sizeof(*val));
}

static int qcom_subpmic_get_wls_curr(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_WLS_CURR, val, sizeof(*val));
}

static int qcom_subpmic_set_input_suspend(void *data, bool en)
{
	mca_log_info("set input suspend %d\n", en);
	return mca_adsp_glink_write_prop(PROP_INPUT_SUSPEND, &en, sizeof(en));
}

static int qcom_subpmic_set_wireless_input_suspend(void *data, bool en)
{
	mca_log_info("set wls input suspend %d\n", en);
	return mca_adsp_glink_write_prop(PROP_WLS_INPUT_SUSPEND, &en, sizeof(en));
}

static int qcom_subpmic_set_input_current_limit(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_ICL, &val, sizeof(val));
}

static int qcom_subpmic_set_wls_input_current_limit(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_WLS_ICL, &val, sizeof(val));
}

static int qcom_subpmic_get_wls_input_current_limit(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_WLS_ICL, val, sizeof(*val));
}

static int qcom_subpmic_set_input_volt_limit(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_INPUT_VOLT_LIMIT, &val, sizeof(val));
}

static int qcom_subpmic_set_charge_current(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_ICHG, &val, sizeof(val));
}

static int qcom_subpmic_enable_charging(void *data, bool en)
{
	mca_log_info("enable charging: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_CHG_ENABLE, &en, sizeof(en));
}

static int qcom_subpmic_set_buck_fsw(void *data, int val)
{
	mca_log_info("set buck fsw: %d\n", val);
	return mca_adsp_glink_write_prop(PROP_BUCK_FSW, &val, sizeof(val));
}

static int qcom_subpmic_set_term_current(void *data, int val)
{
	mca_log_info("set iterm: %d\n", val);
	return mca_adsp_glink_write_prop(PROP_ITERM, &val, sizeof(val));
}

static int qcom_subpmic_set_term_volt(void *data, int val)
{
	mca_log_info("set vterm: %d\n", val);
	return mca_adsp_glink_write_prop(PROP_VTERM, &val, sizeof(val));
}

static int qcom_subpmic_set_prechg_volt(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_PRECHG_VOLT, &val, sizeof(val));
}

static int qcom_subpmic_set_prechg_current(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_PRECHG_CURR, &val, sizeof(val));
}

static int qcom_subpmic_set_usb_aicl_cont_thd(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_AICL_CONT_THD, &val, sizeof(val));
}

static int qcom_subpmic_get_usb_aicl_cont_thd(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_AICL_CONT_THD, val, sizeof(*val));
}

static int qcom_subpmic_set_usb_aicl_start_at_max(void *data, bool en)
{
	return mca_adsp_glink_write_prop(PROP_AICL_START_AT_MAX, &en, sizeof(en));
}

static int qcom_subpmic_set_opt_fws(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_OPT_FSW, &val, sizeof(val));
}

static int qcom_subpmic_usb_adapter_allow_override(void *data, bool en)
{
	return mca_adsp_glink_write_prop(PROP_ADAPTER_ALLOW_OVERRIDE, &en, sizeof(en));
}

static int qcom_subpmic_set_qc3_volt(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_QC3_VOLT, &val, sizeof(val));
}

/* returns the source, not an error code */
static int qcom_subpmic_get_otg_boost_src(void *data, int *val)
{
	struct qcom_subpmic *sp = data;

	*val = sp->otg_boost_src;
	mca_log_info("get otg_boost_src: %d\n", sp->otg_boost_src);

	return sp->otg_boost_src;
}

static int qcom_subpmic_get_otg_gate_enable_status(void *data, int *val)
{
	mca_log_info("get otg plugin status\n");

	return mca_adsp_glink_read_prop(PROP_OTG_GATE_STATUS, val, sizeof(*val));
}

static int qcom_subpmic_get_otg_boost_enable_status(void *data, int *val)
{
	mca_log_info("get otg enable status\n");

	return mca_adsp_glink_read_prop(PROP_OTG_BOOST_STATUS, val, sizeof(*val));
}

static int qcom_subpmic_set_boost_enable(void *data, int val)
{
	mca_log_info("set otg enable: 0x%2x\n", val);
	return mca_adsp_glink_write_prop(PROP_BOOST_ENABLE, &val, sizeof(val));
}

static int qcom_subpmic_set_boost_voltage(void *data, int val)
{
	mca_log_info("set boost voltage: 0x%2x\n", val);
	return mca_adsp_glink_write_prop(PROP_BOOST_VOLT, &val, sizeof(val));
}

static int qcom_subpmic_set_aicl_enable(void *data, bool en)
{
	mca_log_info("set aicl enable: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_AICL_ENABLE, &en, sizeof(en));
}

static int qcom_subpmic_set_rerun_aicl(void *data, bool en)
{
	mca_log_info("set rerun aicl: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_RERUN_AICL, &en, sizeof(en));
}

static int qcom_subpmic_set_restart_aicl(void *data, bool en)
{
	mca_log_info("set restart aicl: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_RESTART_AICL, &en, sizeof(en));
}

static int qcom_subpmic_is_support_cid(void *data, bool *val)
{
	struct qcom_subpmic *sp = data;

	*val = sp->support_cid;

	return 0;
}

static int qcom_subpmic_set_ship_mode(void *data, bool en)
{
	struct qcom_subpmic *sp = data;
	struct mca_event_uevent uevent = { 0 };

	sp->ship_mode = en;
	mca_log_err("is_enable_shipmode = %d\n", en);
	uevent.msg = "MCA_LOG_FULL_EVENT";
	uevent.len = strlen(uevent.msg);
	mca_event_report_uevent(&uevent);

	return 0;
}

static int qcom_subpmic_get_ship_mode(void *data, bool *val)
{
	struct qcom_subpmic *sp = data;

	*val = sp->ship_mode;

	return 0;
}

static int qcom_subpmic_set_wls_vdd_flag(void *data, bool en)
{
	mca_log_info("set wls vdd flag: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_WLS_VDD_FLAG, &en, sizeof(en));
}

static int qcom_subpmic_get_lpd_enable(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_ENABLE, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_status(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_STATUS, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_sbu1(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_SBU1, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_sbu2(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_SBU2, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_cc1(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_CC1, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_cc2(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_CC2, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_dp(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_DP, val, sizeof(*val));
}

static int qcom_subpmic_get_lpd_dm(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_DM, val, sizeof(*val));
}

static int qcom_subpmic_set_lpd_sbu1(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_LPD_SBU1, &val, sizeof(val));
}

static int qcom_subpmic_set_lpd_control(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_LPD_CONTROL, &val, sizeof(val));
}

static int qcom_subpmic_get_lpd_control(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_CONTROL, val, sizeof(*val));
}

static int qcom_subpmic_set_lpd_uart_control(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_LPD_UART_CONTROL, &val, sizeof(val));
}

static int qcom_subpmic_get_lpd_uart_control(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_LPD_UART_CONTROL, val, sizeof(*val));
}

static int qcom_subpmic_get_pack_vbat(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_PACK_VBAT, val, sizeof(*val));
}

static int qcom_subpmic_get_pack_ibat(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_PACK_IBAT, val, sizeof(*val));
}

static int qcom_subpmic_set_eu_model(void *data, bool en)
{
	struct qcom_subpmic *sp = data;
	int ret;

	ret = mca_adsp_glink_write_prop(PROP_EU_MODEL, &en, sizeof(en));
	if (ret < 0)
		mca_log_err("Failed to write eu model to adsp: %d\n", ret);

	sp->eu_model = en;
	mca_log_info("set_eu_model = %d\n", en);

	return 0;
}

static int qcom_subpmic_get_icl_status(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_ICL_STATUS, val, ICL_STATUS_LEN);
}

static int qcom_subpmic_set_too_hot_limit(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_TOO_HOT_LIMIT, &val, sizeof(val));
}

static int qcom_subpmic_get_pack_tbat(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_PACK_TBAT, val, sizeof(*val));
}

static int qcom_subpmic_get_usbin_collapse_rt_sts(void *data, int *val)
{
	int sts = 0;
	int ret;

	*val = 0;
	ret = mca_adsp_glink_read_prop(PROP_USBIN_RT_STS, &sts, sizeof(sts));
	if (!ret)
		*val = !!(sts & USBIN_COLLAPSE_RT_STS);

	return ret;
}

static int qcom_subpmic_set_screen_status(void *data, bool en)
{
	mca_log_info("set screen status: %d\n", en);
	return mca_adsp_glink_write_prop(PROP_SCREEN_STATUS, &en, sizeof(en));
}

static int qcom_subpmic_set_audio_status(void *data, int val)
{
	mca_log_info("set audio status: %d\n", val);
	return mca_adsp_glink_write_prop(PROP_AUDIO_STATUS, &val, sizeof(val));
}

static int qcom_subpmic_get_usb_input_swap(void *data, bool *val)
{
	return mca_adsp_glink_read_prop(PROP_USB_INPUT_SWAP, val, sizeof(*val));
}

static int qcom_subpmic_get_wls_input_swap(void *data, bool *val)
{
	return mca_adsp_glink_read_prop(PROP_WLS_INPUT_SWAP, val, sizeof(*val));
}

static int qcom_subpmic_get_otg_wls_mutex(void *data, bool *val)
{
	struct qcom_subpmic *sp = data;

	if (!sp || !val)
		return -EINVAL;

	*val = sp->otg_wls_mutex;

	return 0;
}

static int qcom_subpmic_set_en_batt_diffsense(void *data, bool en)
{
	return mca_adsp_glink_write_prop(PROP_BATT_DIFFSENSE, &en, sizeof(en));
}

static int qcom_subpmic_set_hw_rechg_threshold(void *data, int val)
{
	return mca_adsp_glink_write_prop(PROP_HW_RECHG_THRESHOLD, &val, sizeof(val));
}

static int qcom_subpmic_get_hw_rechg_threshold(void *data, int *val)
{
	return mca_adsp_glink_read_prop(PROP_HW_RECHG_THRESHOLD, val, sizeof(*val));
}

static int qcom_subpmic_set_iterm_enable(void *data, bool en)
{
	return mca_adsp_glink_write_prop(PROP_ITERM_ENABLE, &en, sizeof(en));
}

static int qcom_subpmic_set_rerun_pmic(void *data)
{
	bool rerun = true;

	return mca_adsp_glink_write_prop(PROP_RERUN_PMIC, &rerun, sizeof(rerun));
}

static void qcom_subpmic_glink_down_cb(void *data)
{
	struct qcom_subpmic *sp = data;

	mca_log_info("glink down\n");
	sp->glink_down = 1;
	mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, MCA_EVENT_GLINK_DOWN, NULL);
}

static void qcom_subpmic_sync_cb(void *data)
{
	struct qcom_subpmic *sp = data;

	mca_log_info("glink up\n");
	mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, MCA_EVENT_GLINK_UP, NULL);
	queue_delayed_work(system_wq, &sp->usb_type_work, 0);
	queue_delayed_work(system_wq, &sp->sync_cfg_work, 0);
}

static int qcom_subpmic_get_wls_online(void)
{
	int online = 0;
	int ret;

	ret = platform_class_wireless_is_present(0, &online);
	if (ret < 0) {
		mca_log_err("Failed to get wls present rc=%d\n", ret);
		return 0;
	}

	mca_log_info("get wls present wls_online=%d\n", online);

	return online;
}

static void moisture_detection_uevent(int sts)
{
	struct mca_event_uevent uevent = { 0 };
	char buf[UEVENT_BUF_LEN] = { 0 };

	mca_log_info("moisture detection uevent notify\n");
	uevent.len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_MOISTURE_DET_STS=%d", sts);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static void cc_short_vbus_uevent(int sts)
{
	struct mca_event_uevent uevent = { 0 };
	char buf[UEVENT_BUF_LEN] = { 0 };

	mca_log_info("cc short vbus uevent notify\n");
	uevent.len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_CC_SHORT_VBUS=%d", sts);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
}

static void qcom_subpmic_notify_cb(int type, void *data, int len, void *priv)
{
	struct qcom_subpmic *sp = priv;
	struct qcom_subpmic_event *evt;
	int *val = data;
	int pd_active = 0;

	if (!sp)
		return;

	pm_wakeup_dev_event(sp->dev, 1000, true);

	switch (type) {
	case NOTIFY_USB_TYPE:
		if (sp->support_multi_bc12) {
			protocol_class_pd_get_pd_active(1, &pd_active);
			if (pd_active)
				break;
		}
		qcom_subpmic_update_usb_online(sp, val[0]);
		qcom_subpmic_update_usb_real_type(sp, val[1]);
		break;
	case NOTIFY_PD_VERIFY:
	case NOTIFY_BOOST:
	case NOTIFY_PD_EVENT:
		if (type == NOTIFY_BOOST) {
			if (*val == sp->last_boost) {
				mca_log_info("skip redundant boost notify: %d\n", *val);
				break;
			}
			sp->last_boost = *val;
		}

		evt = kmalloc(sizeof(*evt), GFP_ATOMIC);
		if (!evt)
			break;

		evt->type = type;
		if (type == NOTIFY_BOOST) {
			evt->value = *val;
			mca_log_err("recv enable boost notify: %d\n", *val);
		}

		spin_lock(&sp->event_lock);
		list_add_tail(&evt->list, &sp->event_list);
		spin_unlock(&sp->event_lock);
		queue_work(system_wq, &sp->notify_change_work);
		break;
	case NOTIFY_LPD_STATUS:
		sp->lpd_status = *val;
		mca_log_err("recv adsp report lpd status: %d\n", sp->lpd_status);
		moisture_detection_uevent(sp->lpd_status);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_LPD_STATUS,
				       &sp->lpd_status);
		break;
	case NOTIFY_CC_SHORT_VBUS:
		sp->cc_short_vbus = *val;
		mca_log_err("recv cc short vbus notify: %d\n", sp->cc_short_vbus);
		cc_short_vbus_uevent(sp->cc_short_vbus);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_RP_SHORT_VBUS,
				       &sp->cc_short_vbus);
		break;
	case NOTIFY_PPS_PTF:
		sp->pps_ptf = *val;
		mca_log_err("recv pps ptf notify: %d\n", sp->pps_ptf);
		mca_strategy_func_process(STRATEGY_QUICKCHG, STRATEGY_EV_PPS_PTF, sp->pps_ptf);
		mca_strategy_func_process(STRATEGY_BUCKCHG, STRATEGY_EV_PPS_PTF, sp->pps_ptf);
		break;
	case NOTIFY_SNK_POWER_SUSPEND:
		if (!sp->eu_model)
			break;
		mca_log_err("recv bsinkpowersuspend change\n");
		sp->snk_power_suspend = *(u8 *)data;
		mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_SNK_POWER_SUSPEND,
				       &sp->snk_power_suspend);
		break;
	case NOTIFY_CP_REVERT:
		memcpy(sp->cp_revert, data, sizeof(sp->cp_revert));
		mca_log_info("recv cp revert notify");
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_QUICK_REVCHG,
				       sp->cp_revert);
		break;
	case NOTIFY_OTG_CP_CONFIG:
		sp->otg_cp_config = *val;
		mca_log_info("recv otg cp config notify: %d", sp->otg_cp_config);
		if (sp->otg_wls_mutex) {
			platform_class_wireless_get_reverse_chg_en(0, &sp->reverse_chg_en);
			sp->wls_online = qcom_subpmic_get_wls_online();
		}

		/* the CP config waits for VBUS to drop: not in the glink callback */
		if (sp->otg_wls_mutex && (sp->wls_online || sp->reverse_chg_en))
			queue_work(system_wq, &sp->otg_cp_config_work);
		else
			qcom_subpmic_otg_cp_config(sp, sp->otg_cp_config);

		if (sp->otg_wls_mutex)
			mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_OTG_PRESENT,
					       &sp->otg_cp_config);
		break;
	case NOTIFY_SOFT_CID:
		sp->soft_cid = *val;
		mca_log_info("recv soft cid notify: %d\n", sp->soft_cid);
		if (sp->soft_cid)
			mca_charge_mievent_report(MIEVENT_SOFT_CID, NULL, 0);
		else
			mca_charge_mievent_set_state(1, MIEVENT_SOFT_CID);
		break;
	case NOTIFY_CID_STS:
		sp->cid_sts = *val;
		mca_log_info("recv cid_sts: %d", sp->cid_sts);
		mca_event_block_notify(MCA_EVENT_TYPE_HW_INFO, MCA_EVENT_CID_STATUS, &sp->cid_sts);
		break;
	default:
		break;
	}
}

static struct protocol_class_qc_ops g_adsp_qc_ops = {
	.get_qc_type = qcom_subpmic_get_usb_real_type,
	.set_volt = qcom_subpmic_set_qc_volt,
	.set_volt_cmd = qcom_subpmic_set_qc_volt_cmd,
};

static struct platform_bc12_class_ops g_qcom_pmic_bc12_ops = {
	.det_en = qcom_subpmic_bc12_det_en,
	.get_real_type = qcom_subpmic_get_usb_real_type,
};

static struct platform_class_buckchg_ops g_qcom_buckchg_ops = {
	.is_init_ok = qcom_subpmic_is_init_ok,
	.get_online = qcom_subpmic_get_online,
	.is_charge_done = qcom_subpmic_is_charge_done,
	.get_input_curr_lmt = qcom_subpmic_get_input_current_limit,
	.set_ovp_vth = qcom_subpmic_set_ovp_vth,
	.get_ovp_vth = qcom_subpmic_get_ovp_vth,
	.get_bus_curr = qcom_subpmic_get_bus_curr,
	.get_bus_volt = qcom_subpmic_get_bus_volt,
	.get_usb_sns_volt = qcom_subpmic_get_usb_sns_volt,
	.get_sys_volt = qcom_subpmic_get_vsys_volt,
	.get_chg_status = qcom_subpmic_get_chg_status,
	.get_chg_type = qcom_subpmic_get_chg_type,
	.get_term_curr = qcom_subpmic_get_term_current,
	.get_term_volt = qcom_subpmic_get_term_volt,
	.get_wls_curr = qcom_subpmic_get_wls_curr,
	.set_hiz = qcom_subpmic_set_input_suspend,
	.set_wls_hiz = qcom_subpmic_set_wireless_input_suspend,
	.set_input_curr_lmt = qcom_subpmic_set_input_current_limit,
	.set_wls_input_curr_lmt = qcom_subpmic_set_wls_input_current_limit,
	.get_wls_input_curr_lmt = qcom_subpmic_get_wls_input_current_limit,
	.set_input_volt_lmt = qcom_subpmic_set_input_volt_limit,
	.set_ichg = qcom_subpmic_set_charge_current,
	.set_chg = qcom_subpmic_enable_charging,
	.set_buck_fsw = qcom_subpmic_set_buck_fsw,
	.set_term_curr = qcom_subpmic_set_term_current,
	.set_term_volt = qcom_subpmic_set_term_volt,
	.set_prechg_volt = qcom_subpmic_set_prechg_volt,
	.set_prechg_curr = qcom_subpmic_set_prechg_current,
	.set_qc_volt = qcom_subpmic_set_qc_volt,
	.set_usb_aicl_cont_thd = qcom_subpmic_set_usb_aicl_cont_thd,
	.get_usb_aicl_cont_thd = qcom_subpmic_get_usb_aicl_cont_thd,
	.set_usb_aicl_start_at_max = qcom_subpmic_set_usb_aicl_start_at_max,
	.set_opt_fws = qcom_subpmic_set_opt_fws,
	.usb_adapter_allow_override = qcom_subpmic_usb_adapter_allow_override,
	.set_qc3_volt = qcom_subpmic_set_qc3_volt,
	.get_otg_boost_src = qcom_subpmic_get_otg_boost_src,
	.get_otg_gate_enable_status = qcom_subpmic_get_otg_gate_enable_status,
	.get_otg_boost_enable_status = qcom_subpmic_get_otg_boost_enable_status,
	.set_boost_enable = qcom_subpmic_set_boost_enable,
	.set_boost_voltage = qcom_subpmic_set_boost_voltage,
	.set_aicl_enable = qcom_subpmic_set_aicl_enable,
	.set_rerun_aicl = qcom_subpmic_set_rerun_aicl,
	.set_restart_aicl = qcom_subpmic_set_restart_aicl,
	.is_support_cid = qcom_subpmic_is_support_cid,
	.set_ship_mode = qcom_subpmic_set_ship_mode,
	.get_ship_mode = qcom_subpmic_get_ship_mode,
	.set_wls_vdd_flag = qcom_subpmic_set_wls_vdd_flag,
	.get_lpd_enable = qcom_subpmic_get_lpd_enable,
	.get_lpd_status = qcom_subpmic_get_lpd_status,
	.get_lpd_sbu1 = qcom_subpmic_get_lpd_sbu1,
	.get_lpd_sbu2 = qcom_subpmic_get_lpd_sbu2,
	.get_lpd_cc1 = qcom_subpmic_get_lpd_cc1,
	.get_lpd_cc2 = qcom_subpmic_get_lpd_cc2,
	.get_lpd_dp = qcom_subpmic_get_lpd_dp,
	.get_lpd_dm = qcom_subpmic_get_lpd_dm,
	.set_lpd_sbu1 = qcom_subpmic_set_lpd_sbu1,
	.set_lpd_control = qcom_subpmic_set_lpd_control,
	.get_lpd_control = qcom_subpmic_get_lpd_control,
	.set_lpd_uart_control = qcom_subpmic_set_lpd_uart_control,
	.get_lpd_uart_control = qcom_subpmic_get_lpd_uart_control,
	.get_pack_vbat = qcom_subpmic_get_pack_vbat,
	.get_pack_ibat = qcom_subpmic_get_pack_ibat,
	.set_eu_model = qcom_subpmic_set_eu_model,
	.get_icl_status = qcom_subpmic_get_icl_status,
	.set_too_hot_limit = qcom_subpmic_set_too_hot_limit,
	.get_pack_tbat = qcom_subpmic_get_pack_tbat,
	.get_usbin_collapse_rt_sts = qcom_subpmic_get_usbin_collapse_rt_sts,
	.set_screen_status = qcom_subpmic_set_screen_status,
	.set_audio_status = qcom_subpmic_set_audio_status,
	.get_usb_input_swap = qcom_subpmic_get_usb_input_swap,
	.get_wls_input_swap = qcom_subpmic_get_wls_input_swap,
	.get_otg_wls_mutex = qcom_subpmic_get_otg_wls_mutex,
	.set_en_batt_diffsense = qcom_subpmic_set_en_batt_diffsense,
	.set_hw_rechg_threshold = qcom_subpmic_set_hw_rechg_threshold,
	.get_hw_rechg_threshold = qcom_subpmic_get_hw_rechg_threshold,
	.set_iterm_enable = qcom_subpmic_set_iterm_enable,
	.set_rerun_pmic = qcom_subpmic_set_rerun_pmic,
};

static struct mca_adsp_glink_ops g_qcom_subpmic_glink_cb = {
	.state_cb = qcom_subpmic_glink_down_cb,
	.sync_cb = qcom_subpmic_sync_cb,
	.notify_cb = qcom_subpmic_notify_cb,
};

static int qcom_subpmic_probe(struct platform_device *pdev)
{
	struct device_node *np = pdev->dev.of_node;
	struct qcom_subpmic *sp;
	int ret;

	mca_log_info("probe start\n");
	sp = devm_kzalloc(&pdev->dev, sizeof(*sp), GFP_KERNEL);
	if (!sp)
		return -ENOMEM;

	sp->dev = &pdev->dev;
	sp->last_boost = -1;
	sp->support_2s_charging = of_property_read_bool(np, "mi,support-2s-charging");
	sp->support_dual_panel = of_property_read_bool(np, "mi,support-dual-panel");
	sp->support_multi_bc12 = of_property_read_bool(np, "mi,support-multi-bc12");
	sp->otg_wls_mutex = of_property_read_bool(np, "otg-wls-mutex");
	INIT_LIST_HEAD(&sp->event_list);
	spin_lock_init(&sp->event_lock);
	INIT_DELAYED_WORK(&sp->usb_type_work, qcom_subpmic_update_usb_type_work);
	INIT_DELAYED_WORK(&sp->sync_cfg_work, qcom_subpmic_sync_cfg_work);
	INIT_WORK(&sp->notify_change_work, qcom_subpmic_notify_change_work);
	INIT_WORK(&sp->otg_cp_config_work, qcom_subpmic_otg_cp_config_work);

	sp->ship_mode_nb.notifier_call = qcom_subpmic_ship_mode;
	sp->ship_mode_nb.priority = 255;
	register_reboot_notifier(&sp->ship_mode_nb);
	sp->shutdown_nb.notifier_call = qcom_subpmic_shutdown_cb;
	sp->shutdown_nb.priority = 255;
	register_reboot_notifier(&sp->shutdown_nb);

	device_init_wakeup(sp->dev, true);
	platform_set_drvdata(pdev, sp);

	ret = platform_bc12_class_ops_register(0, &g_qcom_pmic_bc12_ops, sp);
	if (ret) {
		mca_log_err("%s register protocol ops fail\n", __func__);
		goto err;
	}

	ret = protocol_class_qc_register_ops(0, &g_adsp_qc_ops, sp);
	if (ret) {
		mca_log_err("%s register qc ops fail\n", __func__);
		goto err;
	}

	ret = platform_class_buckchg_ops_register(0, sp, &g_qcom_buckchg_ops);
	if (ret) {
		mca_log_err("%s register buckchg ops fail\n", __func__);
		goto err;
	}

	ret = mca_adsp_glink_resister_ops(&g_qcom_subpmic_glink_cb, sp);
	if (ret) {
		mca_log_err("%s register glink ops fail\n", __func__);
		goto err;
	}

	queue_delayed_work(system_wq, &sp->usb_type_work, 0);
	queue_delayed_work(system_wq, &sp->sync_cfg_work, msecs_to_jiffies(100));
	mca_log_err("probe ok\n");

	return 0;

err:
	unregister_reboot_notifier(&sp->ship_mode_nb);
	unregister_reboot_notifier(&sp->shutdown_nb);

	return ret;
}

static void qcom_subpmic_remove(struct platform_device *pdev)
{
}

static void qcom_subpmic_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,qcom_subpmic" },
	{ },
};

static struct platform_driver qcom_subpmic_driver = {
	.driver = {
		.name = "qcom_subpmic",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = qcom_subpmic_probe,
	.remove = qcom_subpmic_remove,
	.shutdown = qcom_subpmic_shutdown,
};

module_platform_driver(qcom_subpmic_driver);

MODULE_DESCRIPTION("qcom subpmic  driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
