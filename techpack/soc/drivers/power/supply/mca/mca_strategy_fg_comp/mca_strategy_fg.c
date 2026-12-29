// SPDX-License-Identifier: GPL-2.0-only
/*
 * mca_strategy_fg.c
 *
 * Fuel gauge strategy: battery data collection, charge termination and recharge, vacc
 * calibration, battery protection checks and the fuel gauge class ops.
 */

#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/power_supply.h>
#include <linux/random.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/time64.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>
#include "mca_strategy_fg.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_strategy_fg"
#endif

#define MIEVENT_STATE_END		1
#define MIEVENT_SOC_NOT_FULL		12
#define MIEVENT_ISC_ALERT_1		17
#define MIEVENT_ISC_ALERT_2		18
#define MIEVENT_ISC_ALERT_3		19
#define MIEVENT_CSD			20
#define MIEVENT_SOC_JUMP		22
#define MIEVENT_VBAT_EMPTY		23
#define MIEVENT_BATT_AUTH		32
#define MIEVENT_BATT_AUTH_DUAL		33
#define MIEVENT_BATT_OVERVOLTAGE	36
#define MIEVENT_CHARGE_SLOWLY		49
#define MIEVENT_SLOW_CHARGER		50
#define MIEVENT_BATT_OCD		51
#define MIEVENT_BATT_CUV		52
#define MIEVENT_BATT_HSCD		53
#define MIEVENT_BATT_COV		54
#define MIEVENT_BATT_OCC		55
#define MIEVENT_FCC_ABNORMAL		57
#define MIEVENT_CYCLE_HUNDRED		58
#define MIEVENT_FG_I2C_ERROR		59
#define MIEVENT_BATT_TEMP_HIGH		62
#define MIEVENT_BATT_TEMP_LOW		63
#define MIEVENT_VBAT_DIFF		64

#define MCA_EVENT_BATT_AUTH_PASS	39
#define MCA_EVENT_BATT_EMERG		40
#define MCA_EVENT_BATT_SAFE_LEVEL	41
#define MCA_EVENT_CAL_VACC		50
#define MCA_EVENT_DTPT_STATUS		55
#define MCA_EVENT_BOARD_TEMP		63
#define MCA_EVENT_PANEL_STATE		65

#define FG_EV_USB_DISCONNECT		0
#define FG_EV_USB_CONNECT		1
#define FG_EV_WLS_DISCONNECT		2
#define FG_EV_WLS_CONNECT		3
#define FG_EV_CHARGER_TYPE		5
#define FG_EV_PD_VERIFY			6
#define FG_EV_BATT_EMERG		40
#define FG_EV_STARTUP_SHUTDOWN		43
#define FG_EV_EU_MODEL			58
#define FG_EV_FG_ERROR			68
#define FG_EV_FAKE_SOC_1		76
#define FG_EV_FAKE_SOC_2		77
#define FG_EV_FAKE_TEMP			78

#define VACC_MODE_NONE			0
#define VACC_MODE_START			1
#define VACC_MODE_WAIT			2

#define CP_MASTER			0
#define FG_VENDOR_G2			4
#define CHARGER_TYPE_XMPPS		12
#define VOLT_MEAN_NUM			5
#define CURR_MEAN_NUM			5
#define ITERM_PARA_MAX			6
#define ITERM_PARA_COLS			4
#define FORCE_FULL_COUNT_MAX		3
#define FAST_MODE_TIMES			7200
#define FL4P0_ENERGY_DONE		0xffff
#define STARTUP_REBOOT_VOL_THR		229
#define OV_FV_NORMAL_MIN		4200
#define SHUTDOWN_DELAY_CONFIRM_MAX	6
#define BATT_AUTH_CHECK_NS		(361LL * NSEC_PER_SEC)
#define VBAT_DIFF_CHECK_NS		(180LL * NSEC_PER_SEC)
#define SUSPEND_RESUME_NS		3001000000LL

enum strategy_fg_prop {
	FG_PROP_AUTHENTIC = 0,
	FG_PROP_SLAVE_AUTHENTIC,
	FG_PROP_VERIFY_SLAVE_FLAG,
	FG_PROP_VERIFY_DIGEST,
	FG_PROP_BATT_POWER_MATCH,
	FG_PROP_FAST_CHARGE,
	FG_PROP_SOC_DECIMAL,
	FG_PROP_SOC_DECIMAL_RATE,
	FG_PROP_FAKE_SOC,
	FG_PROP_FAKE_TEMP,
	FG_PROP_BATTERY_NUM,
	FG_PROP_UPDATE_PERIOD,
	FG_PROP_PACK_VBAT,
	FG_PROP_DOD_COUNT,
	FG_PROP_ENABLE_ROLLBACK,
	FG_PROP_SOH_NEW,
	FG_PROP_MASTER_SELF_EQUAL_COUNT,
	FG_PROP_SLAVE_SELF_EQUAL_COUNT,
	FG_PROP_SELF_EQUAL_MAX_COUNT,
	FG_PROP_PACK_TBAT,
	FG_PROP_RAW_SOC,
	FG_PROP_CALC_RVALUE,
	FG_PROP_BATT_EMERG,
	FG_PROP_CLEAR_CYCLE,
	FG_PROP_CLEAR_CYCLE_FLAG,
	FG_PROP_I_AVER_GEAR,
	FG_PROP_SILOSS_GEAR,
	FG_PROP_SOC_BOUNDARY,
	FG_PROP_SOC_TRANSFER,
};

struct strategy_fg_ops {
	int (*is_init_ok)(void *data);
	int (*is_chip_ok)(void *data);
	int (*dual_ops_is_chip_ok)(void *data, int role);
	int (*is_vacc_ok)(void *data);
	int (*is_vacc2_ok)(void *data);
	int (*get_rsoc)(void *data, int *val);
	int (*get_soc)(void *data);
	int (*get_temp)(void *data, int *val);
	int (*get_thermal_temp)(void *data, int *val);
	int (*get_curr)(void *data, int *val);
	int (*get_volt)(void *data, int *val);
	int (*get_cycle)(void *data, int *val);
	int (*get_rm)(void *data, int *val);
	int (*get_comp_rm)(void *data, int *val);
	int (*get_volt_mean)(void *data, int *val);
	int (*get_soc_decimal)(void *data, int *soc_decimal, int *rate);
	int (*get_real_soc_decimal)(void *data);
	int (*get_charging_done)(void *data, bool *done);
	int (*set_charging_done)(void *data, bool done);
	int (*get_model_name)(void *data, const char **name);
	int (*set_fastcharge)(void *data, bool en);
	int (*get_fastcharge)(void *data);
	int (*get_authentic)(void *data, bool *auth);
	int (*get_dc)(void *data, int *val);
	int (*get_fcc)(void *data, int *val);
	int (*get_comp_fcc)(void *data, int *val);
	int (*get_health)(void *data, int *val);
	int (*get_soh)(void *data, int *val);
	int (*get_first_termiation)(void *data, int *val);
	int (*get_pack_vendor_id)(void *data, int *val);
	int (*get_is_support_fast_mode)(void *data, bool *val);
	int (*get_vacc)(void *data, int *val);
};

extern int strategy_class_fg_ops_register(void *data, struct strategy_fg_ops *ops) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;

static void strategy_fg_update_cycle(struct strategy_fg *info);
static void strategy_fg_get_dod_count(struct strategy_fg *info, int *dod_count);
static void fg_update_status(struct strategy_fg *info, bool force);
static int strategy_fg_set_fake_soc(struct strategy_fg *info, int soc);
static void strategy_fg_init_voter(struct strategy_fg *info);
static int strategy_fg_ops_get_soc(void *data);
static int strategy_fg_ops_get_volt(void *data, int *volt);
static int strategy_fg_ops_get_soc_decimal(void *data, int *soc_decimal, int *rate);
static int strategy_fg_ops_get_comp_fcc(void *data, int *fcc);
static int strategy_fg_ops_set_fastcharge(void *data, bool en);

void strategy_check_vbat_empty_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						check_vbat_empty_work.work);
	static int empty_count;
	int params[3] = { 0 };
	int volt = 0;
	bool counting = false;

	strategy_class_fg_ops_get_voltage(&volt);
	if (volt <= info->vcutoff_sw) {
		mca_log_info("curr_volt: %d<=%d, empty_count: %d, vbatt_empty: %d\n", volt,
			     info->vcutoff_sw, empty_count, info->vbatt_empty);
		if (++empty_count >= 5) {
			info->vbatt_empty = true;
			info->vbat_empty_work_queued = false;
			params[0] = volt;
			params[1] = info->batt.curr;
			params[2] = info->batt.temp;
			mca_charge_mievent_report(MIEVENT_VBAT_EMPTY, params, 3);
			if (!info->shutdown_delay_en)
				return;
		} else {
			if (!info->shutdown_delay_en)
				goto requeue;
			counting = true;
		}
	} else {
		empty_count = 0;
		info->vbat_empty_work_queued = false;
		if (!info->shutdown_delay_en)
			return;
	}

	mca_log_info("double confirm shutdown delay: vbat_now_mv: %d\n", volt);
	if (volt <= info->vcutoff_shutdown_delay)
		info->shutdown_delay_confirm_count++;
	else
		info->shutdown_delay_confirm_count = 0;
	mca_log_info("shutdown_delay_confirm_count: %d\n", info->shutdown_delay_confirm_count);
	if (info->shutdown_delay_confirm_count > SHUTDOWN_DELAY_CONFIRM_MAX && !counting)
		return;

requeue:
	queue_delayed_work(system_wq, &info->check_vbat_empty_work, 250);
}

void strategy_fg_record_volt_mean(struct strategy_fg *info)
{
	static int vol_i;
	static int voltage_nums[VOLT_MEAN_NUM];
	struct timespec64 ts;
	int sum = 0, n, zero_speed;

	if (!info || !info->fg_init_ok)
		return;
	if (info->batt.volt < 1000)
		return;

	voltage_nums[vol_i] = info->batt.volt;
	vol_i = vol_i + 1 == VOLT_MEAN_NUM ? 0 : vol_i + 1;
	for (n = 0; n < VOLT_MEAN_NUM && voltage_nums[n]; n++)
		sum += max(voltage_nums[n], 0);
	info->batt.volt_mean = n ? sum / n : 0;

	ts = ns_to_timespec64(ktime_get_boottime());
	zero_speed = mca_qcom_smem_is_zero_speed();
	if (info->batt_status == POWER_SUPPLY_STATUS_CHARGING && zero_speed && ts.tv_sec < 120) {
		mca_log_err("chg_status = %d, is_zero_speed = %d, tv_sec = %u, ignore vbatt_empty...\n",
			    info->batt_status, zero_speed, (unsigned int)ts.tv_sec);
		return;
	}

	if (info->vbatt_empty || info->batt.volt > info->vcutoff_sw ||
	    info->vbat_empty_work_queued)
		return;

	cancel_delayed_work_sync(&info->check_vbat_empty_work);
	queue_delayed_work(system_wq, &info->check_vbat_empty_work, 250);
	info->vbat_empty_work_queued = true;
}

void strategy_fg_update_batt_info(struct strategy_fg *info)
{
	int dc[2] = { 0 };
	int ret;

	if (info->charge_full_design >= 1) {
		info->dc = info->charge_full_design * 1000;
	} else {
		ret = platform_fg_ops_get_full_design(FG_MASTER, &dc[0]);
		if (info->fg_type)
			ret |= platform_fg_ops_get_full_design(FG_SLAVE, &dc[1]);
		if (!ret)
			info->dc = info->fg_type ? dc[0] + dc[1] : dc[0];
	}

	strategy_fg_update_cycle(info);

	if (info->fg_type == FG_TYPE_PARALLEL) {
		ret = platform_fg_ops_get_rm(FG_SLAVE, &info->par[PAR_SLAVE].rm);
		ret |= platform_fg_ops_get_rm(FG_MASTER, &info->par[PAR_MASTER].rm);
		if (!ret)
			info->par[PAR_TOTAL].rm = info->par[PAR_SLAVE].rm +
						  info->par[PAR_MASTER].rm;
	} else if (info->fg_type == FG_TYPE_SINGLE) {
		platform_fg_ops_get_rm(FG_MASTER, &info->batt.rm);
	}

	mca_log_info("batt_dc: %d, batt_cyclecount: %d, batt_rm: %d\n", info->dc,
		     info->batt.cyclecount, info->batt.rm);
}

static void strategy_fg_update_cycle(struct strategy_fg *info)
{
	int ret;

	if (info->fg_type == FG_TYPE_PARALLEL) {
		ret = platform_fg_ops_get_cyclecount(FG_SLAVE, &info->par[PAR_SLAVE].cyclecount);
		ret |= platform_fg_ops_get_cyclecount(FG_MASTER, &info->par[PAR_MASTER].cyclecount);
		if (!ret)
			info->par[PAR_TOTAL].cyclecount = max(info->par[PAR_MASTER].cyclecount,
							      info->par[PAR_SLAVE].cyclecount);
	} else if (info->fg_type == FG_TYPE_SINGLE) {
		platform_fg_ops_get_cyclecount(FG_MASTER, &info->batt.cyclecount);
	}
}

void strategy_startup_shutdown_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						startup_shutdown_work.work);
	int online = 0, delay_ms;
	bool ok = false;
	s64 now = ktime_get_coarse_boottime();
	int time = now / NSEC_PER_SEC;

	if (now >= 60 * NSEC_PER_SEC) {
		platform_fg_ops_set_reboot_vol_thr(FG_MASTER, 0);
		mca_log_err("reset startup shutdown flag time:[%d]s\n", time);
		return;
	}

	if (platform_fg_ops_probe_ok(FG_MASTER, &ok)) {
		delay_ms = 5000;
	} else {
		platform_class_buckchg_ops_get_online(BUCK_MAIN, &online);
		mca_log_err("usb online:%d, time:%d\n", online, time);
		if (!online)
			return;
		delay_ms = (62 - time) * 1000;
		platform_fg_ops_set_reboot_vol_thr(FG_MASTER, STARTUP_REBOOT_VOL_THR);
		mca_log_err("set startup shutdown flag\n");
	}
	mca_log_err("startup shutdown work run[%d]s\n", time);
	queue_delayed_work(system_wq, &info->startup_shutdown_work, msecs_to_jiffies(delay_ms));
}

void strategy_soc_not_full_dfx_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						soc_not_full_dfx_work.work);
	int params[3];
	int soc = info->ui_soc;

	if (soc == 100 || info->recharging || !info->power_present) {
		info->soc_not_full_count = 0;
		return;
	}

	if (++info->soc_not_full_count < 10) {
		queue_delayed_work(system_wq, &info->soc_not_full_dfx_work, 2500);
		return;
	}

	info->soc_not_full_count = 0;
	params[0] = info->batt.volt;
	params[1] = soc;
	params[2] = info->batt.rsoc;
	mca_charge_mievent_report(MIEVENT_SOC_NOT_FULL, params, 3);
}

void strategy_batt_overvoltage_dfx_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						batt_overvoltage_dfx_work.work);
	static s64 high_temp_fv_time;
	struct mca_event_uevent uevent;
	int params[7] = { 0 };
	int cp_status[2] = { 0 };
	int fv = 0, vbat, ov, role;
	bool ignore;

	if (!info || !info->fg_init_ok)
		return;

	mca_strategy_func_get_status(STRATEGY_JEITA, JEITA_STATUS_FV, &fv);
	if (!fv)
		goto requeue;

	if (fv < info->ov.last_fv) {
		if (fv >= OV_FV_NORMAL_MIN)
			info->ov.ignore = true;
		else
			high_temp_fv_time = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	}
	info->ov.last_fv = fv;

	strategy_fg_ops_get_volt(info, &vbat);
	ov = info->batt.volt - fv;
	if (ov < 1) {
		info->ov.ignore = false;
		info->ov.count = 0;
		if (info->ov.reported) {
			uevent.msg = "CHARGE_DFX_BATTERY_OVERVOLTAGE=0";
			uevent.len = 32;
			mca_event_report_uevent(&uevent);
			info->ov.reported = false;
		}
		goto requeue;
	}

	ignore = !mca_get_effective_result(info->chg_en_votable) || info->ov.ignore ||
		 (fv < OV_FV_NORMAL_MIN &&
		  ktime_get_coarse_boottime() / NSEC_PER_SEC - high_temp_fv_time < 10);
	mca_log_info("vbat=%d, vfloat=%d, overvolt_val=%d, ov_count=%d, ignore=%d, report_count=%d\n",
		     info->batt.volt, fv, ov, info->ov.count, ignore, info->ov.report_count);
	if (ignore)
		goto requeue;

	info->ov.count++;
	if (ov <= 5 && info->ov.count < 5)
		goto requeue;

	params[0] = fv;
	params[1] = info->batt.volt;
	params[2] = info->batt.cyclecount;
	params[3] = info->fastcharge;
	if (info->support_pmic_vacc) {
		if (info->usb_online || info->wls_online) {
			role = info->usb_online ? STRATEGY_QUICKCHG : STRATEGY_WIRELESS;
			mca_strategy_func_get_status(role, QC_STATUS_VBAT_OVP, &cp_status[1]);
		}
		platform_class_cp_get_batovp_th(CP_MASTER, &cp_status[0]);
		params[4] = info->vacc_value;
		params[5] = cp_status[1];
		params[6] = cp_status[0];
	}
	mca_charge_mievent_report(MIEVENT_BATT_OVERVOLTAGE, params, 7);
	uevent.msg = "CHARGE_DFX_BATTERY_OVERVOLTAGE=1";
	uevent.len = 32;
	mca_event_report_uevent(&uevent);
	info->ov.count = 0;
	info->ov.reported = true;
	if (++info->ov.report_count >= 5) {
		memset(&info->ov, 0, sizeof(info->ov));
		return;
	}

requeue:
	queue_delayed_work(system_wq, &info->batt_overvoltage_dfx_work, 250);
}

int strategy_lossless_rechg_parse_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	u32 cfg[3] = { 0 };
	int ret;

	ret = mca_parse_dts_u32(np, "support-lossless-rechg", &info->support_lossless_rechg, 0);
	if (ret < 0) {
		mca_log_err("parse support-lossless-rechg failed %d\n", ret);
		return ret;
	}

	ret = mca_parse_dts_u32(np, "lossless-rechg-nor", &info->lossless_rechg_nor, 1);
	if (ret < 0) {
		mca_log_err("parse lossless-rechg-nor failed %d\n", ret);
		return ret;
	}

	if (!info->support_lossless_rechg)
		return ret;

	ret = mca_parse_dts_u32_array(np, "lossless_rechg_cfg", cfg, 3);
	if (ret < 0) {
		mca_log_err("parse lossless-rechg_cfg failed %d\n", ret);
		return ret;
	}
	info->lossless_rechg_temp_low = cfg[0];
	info->lossless_rechg_temp_high = cfg[1];
	info->lossless_rechg_rest_time = cfg[2];

	return ret;
}

int strategy_full_design_parse_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid = mca_get_hwid_info();
	bool gl;

	info->support_full_design_gl = of_find_property(np, "support_full_design_gl", NULL);
	gl = hwid && info->support_full_design_gl && hwid->country_version;
	mca_parse_dts_u32(np, gl ? "charge-full-design-gl" : "charge-full-design",
			  &info->charge_full_design, 5000);

	return 0;
}

int strategy_fg_ops_is_init_ok(void *data)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;

	return 1;
}

int strategy_fg_ops_is_chip_ok(void *data)
{
	struct strategy_fg *info = data;

	if (!info->fg_init_ok)
		return 0;

	return !info->fg_error;
}

int strategy_fg_dual_ops_is_chip_ok(void *data, int index)
{
	struct strategy_fg *info = data;

	if (index == FG_SLAVE && info->fg_probe_ok[FG_SLAVE])
		return !info->fg_error_dual[FG_SLAVE];
	if (index == FG_MASTER && info->fg_probe_ok[FG_MASTER])
		return !info->fg_error_dual[FG_MASTER];

	return 0;
}

static void strategy_calculate_vacc_reset_params(struct strategy_fg *info)
{
	memset(&info->vacc, 0, sizeof(info->vacc));
	if (!info->hw_rechg_thr)
		platform_class_buckchg_ops_set_hw_rechg_threshold(BUCK_MAIN, 0);
	platform_class_buckchg_ops_set_usb_aicl_start_at_max(BUCK_MAIN, false);
	strategy_fg_ops_set_fastcharge(info, info->fastcharge_req);
	mca_vote_override(info->term_volt_votable, "cal_vacc", false, 0);
	mca_vote_override(info->input_suspend_votable, "cal_vacc", false, 0);
}

static void strategy_calculate_vacc_reduce_fv(struct strategy_fg *info)
{
	int max_fv = mca_get_client_vote(info->term_volt_votable, "jeita") - 10;

	info->vacc.count_term++;
	info->vacc.temp_fv = min(info->vacc.temp_fv - 5, max_fv);
	mca_log_info("reduce:next temp fv: %d\n", info->vacc.temp_fv);
	mca_vote_override(info->term_volt_votable, "cal_vacc", true, info->vacc.temp_fv);
	platform_class_buckchg_ops_set_rerun_pmic(BUCK_MAIN);
	msleep(200);
}

static void strategy_calculate_vacc_increase_fv(struct strategy_fg *info)
{
	int max_fv = mca_get_client_vote(info->term_volt_votable, "jeita") - 10;

	info->vacc.count_term++;
	info->vacc.temp_fv = min(info->vacc.temp_fv + 10, max_fv);
	mca_log_info("increase:next temp fv: %d\n", info->vacc.temp_fv);
	mca_vote_override(info->term_volt_votable, "cal_vacc", true, info->vacc.temp_fv);
	platform_class_buckchg_ops_set_rerun_pmic(BUCK_MAIN);
	msleep(200);
}

static void strategy_fg_report_battery_status_changed(struct strategy_fg *info)
{
	static int last_soc, last_temp;
	int temp = info->batt.temp / 10;

	if (info->ui_soc == last_soc && temp == last_temp)
		return;

	mca_log_info("ui_soc: %d => %d, temp: %d => %d\n", last_soc, info->ui_soc, last_temp, temp);
	last_temp = temp;
	last_soc = info->ui_soc;
	mca_event_block_notify(MCA_EVENT_TYPE_BATT, MCA_EVENT_BATT_STATUS_CHANGED, NULL);
}

static int strategy_fg_get_parallel_error_state(struct strategy_fg *info)
{
	bool err_m = false, err_s = false;
	int ret;

	ret = platform_fg_ops_get_error_state(FG_MASTER, &err_m);
	ret |= platform_fg_ops_get_error_state(FG_SLAVE, &err_s);
	pr_err("%s master %d slave %d\n", __func__, err_m, err_s);
	if (!ret) {
		info->fg_error_dual[FG_MASTER] = err_m;
		info->fg_error_dual[FG_SLAVE] = err_s;
		info->fg_error = err_m || err_s;
	}

	return ret;
}

static int strategy_fg_parallel_pick_temp(struct strategy_fg *info, int m, int s)
{
	int lo = min(m, s), hi = max(m, s);

	if (lo > 1000 || s <= info->cool_threshold || m <= info->cool_threshold)
		return lo;
	return hi;
}

static int strategy_fg_get_parallel_temp(struct strategy_fg *info)
{
	int ret;

	ret = platform_fg_ops_get_temp(FG_SLAVE, &info->par[PAR_SLAVE].temp);
	ret |= platform_fg_ops_get_temp(FG_MASTER, &info->par[PAR_MASTER].temp);
	pr_err("%s master %d slave %d\n", __func__, info->par[PAR_MASTER].temp,
	       info->par[PAR_SLAVE].temp);
	if (ret)
		return -1;

	info->par[PAR_TOTAL].temp =
		strategy_fg_parallel_pick_temp(info, info->par[PAR_MASTER].temp,
					       info->par[PAR_SLAVE].temp);
	return 0;
}

static int strategy_fg_get_parallel_original_temp(struct strategy_fg *info)
{
	int ret;

	ret = platform_fg_ops_get_original_temp(FG_SLAVE, &info->par[PAR_SLAVE].original_temp);
	ret |= platform_fg_ops_get_original_temp(FG_MASTER, &info->par[PAR_MASTER].original_temp);
	pr_info("%s master %d slave %d\n", __func__, info->par[PAR_MASTER].original_temp,
		info->par[PAR_SLAVE].original_temp);
	if (ret)
		return -1;

	info->par[PAR_TOTAL].original_temp =
		strategy_fg_parallel_pick_temp(info, info->par[PAR_MASTER].original_temp,
					       info->par[PAR_SLAVE].original_temp);
	return 0;
}

static int strategy_fg_get_parallel_rsoc(struct strategy_fg *info, int *rsoc)
{
	int fcc_m = 0, fcc_s = 0, rate, ret;

	ret = platform_fg_ops_get_fcc(FG_MASTER, &fcc_m);
	ret |= platform_fg_ops_get_fcc(FG_SLAVE, &fcc_s);
	if (ret)
		return -1;

	ret = platform_fg_ops_get_rsoc(FG_MASTER, &info->par[PAR_MASTER].rsoc);
	ret |= platform_fg_ops_get_rsoc(FG_SLAVE, &info->par[PAR_SLAVE].rsoc);
	if (ret)
		return -1;

	rate = 100 * fcc_m / (fcc_m + fcc_s);
	*rsoc = (info->par[PAR_SLAVE].rsoc * (100 - rate) +
		 info->par[PAR_MASTER].rsoc * rate + 50) / 100;
	return 0;
}

static int strategy_fg_get_parallel_sum(int ret, int *total, int m, int s)
{
	if (ret)
		return -1;
	*total = m + s;
	return 0;
}

static int strategy_fg_get_parallel_max(int ret, int *total, int m, int s)
{
	if (ret)
		return -1;
	*total = max(m, s);
	return 0;
}

static int strategy_fg_get_parallel_batt_info(struct strategy_fg *info)
{
	struct strategy_fg_batt_par *t = &info->par[PAR_TOTAL];
	struct strategy_fg_batt_par *m = &info->par[PAR_MASTER];
	struct strategy_fg_batt_par *s = &info->par[PAR_SLAVE];
	int ret, r_curr, r_temp, r_otemp, r_rsoc, r_volt, r_cycle, r_soh, r_rm, r_fcc, i;

	ret = platform_fg_ops_get_curr(FG_SLAVE, &s->curr);
	ret |= platform_fg_ops_get_curr(FG_MASTER, &m->curr);
	r_curr = strategy_fg_get_parallel_sum(ret, &t->curr, m->curr, s->curr);
	r_temp = strategy_fg_get_parallel_temp(info);
	r_otemp = strategy_fg_get_parallel_original_temp(info);
	r_rsoc = strategy_fg_get_parallel_rsoc(info, &t->rsoc);
	platform_fg_ops_get_volt(FG_MASTER, &m->volt);
	ret = platform_fg_ops_get_volt(FG_SLAVE, &s->volt);
	r_volt = strategy_fg_get_parallel_max(ret, &t->volt, m->volt, s->volt);
	ret = platform_fg_ops_get_cyclecount(FG_SLAVE, &s->cyclecount);
	ret |= platform_fg_ops_get_cyclecount(FG_MASTER, &m->cyclecount);
	r_cycle = strategy_fg_get_parallel_max(ret, &t->cyclecount, m->cyclecount, s->cyclecount);
	ret = platform_fg_ops_get_soh(FG_SLAVE, &s->soh);
	ret |= platform_fg_ops_get_soh(FG_MASTER, &m->soh);
	r_soh = strategy_fg_get_parallel_max(ret, &t->soh, m->soh, s->soh);
	ret = platform_fg_ops_get_rm(FG_SLAVE, &s->rm);
	ret |= platform_fg_ops_get_rm(FG_MASTER, &m->rm);
	r_rm = strategy_fg_get_parallel_sum(ret, &t->rm, m->rm, s->rm);
	ret = platform_fg_ops_get_fcc(FG_SLAVE, &s->fcc);
	ret |= platform_fg_ops_get_fcc(FG_MASTER, &m->fcc);
	r_fcc = strategy_fg_get_parallel_sum(ret, &t->fcc, m->fcc, s->fcc);

	for (i = 0; i <= info->fg_type; i++) {
		struct strategy_fg_batt_par *p = &info->par[i ? PAR_SLAVE : PAR_MASTER];

		mca_log_err("fg_index[%d], CURRENT:%d RSOC:%d VOLTAGE:%d TEMP:%d ORIGINAL_TEMP:%d\n",
			    i, p->curr, p->rsoc, p->volt, p->temp, p->original_temp);
		mca_log_info("fg_index[%d], CYCLECOUNT:%d S:%d RM:%d F:%d\n", i, p->cyclecount,
			     p->soh, p->rm, p->fcc);
	}

	return r_temp | r_curr | r_otemp | r_rsoc | r_volt | r_cycle | r_soh | r_rm | r_fcc;
}

static void dfx_fg_check_vbat_diff(struct strategy_fg *info)
{
	static bool check_started;
	int vbat[2], diff;
	s64 now;

	if (!check_started) {
		now = ktime_get_coarse_boottime();
		if (now > VBAT_DIFF_CHECK_NS)
			check_started = true;
		else
			mca_log_err("time_now: %lld\n", now / NSEC_PER_SEC);
		return;
	}

	diff = abs(info->par[PAR_MASTER].volt - info->par[PAR_SLAVE].volt);
	mca_log_err("batt volt diff = %d\n", diff);
	if (diff <= 200) {
		mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_VBAT_DIFF);
	} else {
		vbat[0] = info->par[PAR_MASTER].volt;
		vbat[1] = info->par[PAR_SLAVE].volt;
		mca_charge_mievent_report(MIEVENT_VBAT_DIFF, vbat, 2);
	}
}

static int strategy_fg_get_extreme_cold_comp(struct strategy_fg *info, int temp)
{
	int i;

	if (info->support_extreme_cold == EXTREME_COLD_TEMP && info->batt.extreme_cold_comp)
		return info->batt.extreme_cold_comp;

	for (i = 0; i < info->extreme_cold_cnt && i < EXTREME_COLD_PARA_MAX; i++) {
		if (info->support_extreme_cold == EXTREME_COLD_TEMP &&
		    temp < info->extreme_cold[i].temp)
			return info->extreme_cold[i].comp;
		if (info->support_extreme_cold == EXTREME_COLD_CYCLE_TEMP &&
		    info->batt.cyclecount < info->extreme_cold[i].cycle &&
		    temp < info->extreme_cold[i].temp)
			return info->extreme_cold[i].comp;
	}

	return info->batt.extreme_cold_comp;
}

static int mca_strategy_update_fg_info(struct strategy_fg *info)
{
	static bool master_i2c_error;
	static int fcc_abnormal_cnt;
	struct strategy_fg_batt_par *t = &info->par[PAR_TOTAL];
	int ret, fcc, last_fcc, rate, raw_m, raw_s;
	int fc_m = 0, fc_s = 0;

	if (info->fg_type == FG_TYPE_SINGLE)
		platform_fg_ops_get_error_state(FG_MASTER, &info->fg_error);
	else if (info->fg_type == FG_TYPE_PARALLEL)
		strategy_fg_get_parallel_error_state(info);

	if (info->fg_error) {
		if (info->support_base_flip && info->fg_error_dual[FG_MASTER] &&
		    !info->fg_error_dual[FG_SLAVE])
			master_i2c_error = true;
		mca_charge_mievent_report(MIEVENT_FG_I2C_ERROR, &info->ui_soc, 1);
		if (++info->fg_error_cnt >= 3) {
			info->ui_soc = 15;
			info->batt.temp = 250;
			strategy_fg_report_battery_status_changed(info);
		}
		return -1;
	}

	info->fg_error_cnt = 0;
	if (master_i2c_error && info->power_present) {
		mca_log_err("last master i2c error and slave i2c is ok, now dual i2c is ok, so set exit lowpower\n");
		platform_class_loadsw_set_lowpower_mode(LOADSW_MAIN, false);
		master_i2c_error = false;
	}

	if (!info->fg_init_ok)
		return -1;

	switch (info->fg_type) {
	case FG_TYPE_SINGLE:
		ret = platform_fg_ops_get_batt_info(FG_MASTER, t);
		if (ret)
			return ret;
		break;
	case FG_TYPE_PARALLEL:
		ret = strategy_fg_get_parallel_batt_info(info);
		if (ret)
			return ret;
		dfx_fg_check_vbat_diff(info);
		break;
	case FG_TYPE_NONE:
		break;
	default:
		return -1;
	}

	if (info->last_cycle_hundred != info->batt.cyclecount / 100 &&
	    !(info->batt.cyclecount % 100)) {
		info->last_cycle_hundred = info->batt.cyclecount / 100;
		mca_charge_mievent_report(MIEVENT_CYCLE_HUNDRED, &info->batt.cyclecount, 1);
		if (info->clear_cc_per_hundred) {
			mca_log_err("clear_CC_per_hundred: %d\n", info->last_cycle_hundred);
			if (info->fg_init_ok && info->fg_type == FG_TYPE_SINGLE)
				platform_fg_ops_set_clear_count_data(FG_MASTER);
		}
	}

	info->batt.curr = t->curr;
	info->batt.volt = t->volt;
	if (mca_smartchg_is_extreme_cold_enabled())
		info->batt.extreme_cold_comp = strategy_fg_get_extreme_cold_comp(info, t->temp);
	else
		info->batt.extreme_cold_comp = 0;

	info->batt.original_temp = t->original_temp;
	info->batt.rsoc = t->rsoc;
	info->batt.temp = t->temp - info->batt.extreme_cold_comp;
	info->batt.rm = t->rm;
	info->batt.fcc = t->fcc;
	fcc = t->fcc;
	last_fcc = info->batt.last_fcc;
	if (last_fcc > 0 && fcc > 0) {
		if ((info->dc > 0 && fcc > 11 * info->dc / 10) ||
		    abs(fcc - last_fcc) > 2 * last_fcc / 10) {
			if (++fcc_abnormal_cnt <= 2) {
				mca_log_err("fcc abnormal %d->%d, cnt=%d, use prev\n", last_fcc,
					    fcc,
					    fcc_abnormal_cnt);
				fcc = info->batt.last_fcc;
				info->batt.fcc = fcc;
			} else {
				mca_log_err("fcc abnormal %d->%d, cnt=%d, accept\n", last_fcc, fcc,
					    fcc_abnormal_cnt);
				fcc = info->batt.fcc;
				fcc_abnormal_cnt = 0;
			}
		} else {
			fcc_abnormal_cnt = 0;
		}
	}
	if (fcc > 0)
		info->batt.last_fcc = fcc;

	info->batt.cyclecount = t->cyclecount;
	info->batt.soh = t->soh;
	if (info->fg_type == FG_TYPE_PARALLEL) {
		rate = 100 * info->par[PAR_MASTER].fcc /
		       (info->par[PAR_SLAVE].fcc + info->par[PAR_MASTER].fcc);
		raw_s = 10 * info->par[PAR_SLAVE].rm / (info->par[PAR_SLAVE].fcc / 1000);
		raw_m = 10 * info->par[PAR_MASTER].rm / (info->par[PAR_MASTER].fcc / 1000);
		info->batt.raw_soc = (raw_s * (100 - rate) + raw_m * rate + 50) / 100;
		mca_log_info("master_rate:%d, slave_rate:%d, master_raw_soc:%d, slave_raw_soc:%d\n",
			     rate, 100 - rate, raw_m, raw_s);
	} else {
		info->batt.raw_soc = 10000 * (info->batt.rm / 1000) / (fcc / 1000);
	}

	strategy_fg_get_dod_count(info, &info->dod_count);
	if (info->fg_init_ok) {
		platform_fg_ops_get_fastcharge(FG_MASTER, &fc_m);
		if (info->fg_type) {
			platform_fg_ops_get_fastcharge(FG_SLAVE, &fc_s);
			info->fastcharge = fc_m && fc_s;
		} else {
			info->fastcharge = fc_m;
		}
	} else {
		info->fastcharge = false;
	}

	return 0;
}

static void strategy_fg_get_dod_count(struct strategy_fg *info, int *dod_count)
{
	int l1 = 0, l2 = 0, l3 = 0, lt = 0, s1 = 0, s2 = 0, s3 = 0, slt = 0, slave;

	if (!info->support_dod_vcutoff && !info->support_dod_vcutoff_v2)
		return;

	if (info->fake_dod_count) {
		*dod_count = info->fake_dod_count;
		return;
	}

	platform_fg_ops_get_dod_count(FG_MASTER);
	platform_fg_ops_get_count_level1(FG_MASTER, &l1);
	platform_fg_ops_get_count_level2(FG_MASTER, &l2);
	platform_fg_ops_get_count_level3(FG_MASTER, &l3);
	platform_fg_ops_get_count_lowtemp(FG_MASTER, &lt);
	*dod_count = (l1 * info->dod_weight[0] + l2 * info->dod_weight[1] +
		      l3 * info->dod_weight[2]) / 10;
	if (!info->fg_type)
		return;

	platform_fg_ops_get_dod_count(FG_SLAVE);
	platform_fg_ops_get_count_level1(FG_SLAVE, &s1);
	platform_fg_ops_get_count_level2(FG_SLAVE, &s2);
	platform_fg_ops_get_count_level3(FG_SLAVE, &s3);
	platform_fg_ops_get_count_lowtemp(FG_SLAVE, &slt);
	slave = (s1 * info->dod_weight[0] + s2 * info->dod_weight[1] +
		 s3 * info->dod_weight[2]) / 10;
	mca_log_info("master_dod_count: %d, slave_dod_count:%d", *dod_count, slave);
	*dod_count = max(*dod_count, slave);
}

static void mca_strategy_check_batt_emerg(struct strategy_fg *info)
{
	char sn[BATT_SN_LEN + 1] = { 0 };
	int vlim = 0, ilim = 0, emerg_len, sn_len, ret;

	if (!info || !info->batt_emerg_check)
		return;

	if (platform_fg_ops_get_batt_sn(FG_MASTER, sn)) {
		mca_log_err("get batt sn failed, try again\n");
		return;
	}

	emerg_len = strlen(info->batt_emerg_sn);
	sn_len = strlen(sn);
	mca_log_info("batt_emerg_sn: %s, len: %d; batt_sn: %s, len: %d\n", info->batt_emerg_sn,
		     emerg_len, sn, sn_len);
	if (emerg_len == BATT_SN_LEN && sn_len == BATT_SN_LEN) {
		if (!strncmp(sn, info->batt_emerg_sn, BATT_SN_LEN)) {
			ret = charger_partition_read_batt_safe_vlim(&vlim);
			ret |= charger_partition_read_batt_safe_ilim(&ilim);
			if (ret) {
				info->batt_emerg_check = true;
				return;
			}
			if (vlim || ilim) {
				info->batt_emerg_level = 0;
				mca_log_info("batt_safe_lvl: vlim=%d, ilim=%d, trigger safe level policy\n",
					     vlim, ilim);
				mca_event_block_notify(MCA_EVENT_TYPE_CHARGER,
						       MCA_EVENT_BATT_SAFE_LEVEL,
						       &info->batt_emerg_level);
			} else {
				info->batt_emerg_level = 1;
				mca_smartchg_set_batt_emerg_soc_limit(60);
				mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_BATT_EMERG,
						       &info->batt_emerg_level);
			}
		} else {
			charger_partition_write_batt_safe_vlim(0);
			charger_partition_write_batt_safe_ilim(0);
		}
	}
	info->batt_emerg_check = false;
}

static void mca_strategy_parallel_force_fw_report_full(struct strategy_fg *info, int idx)
{
	static int force_full_count[FG_NUM];
	struct strategy_fg_batt_par *p = &info->par[idx + 1];
	int count_max = 6, iterm, vterm, force_iterm, force_vterm;

	if (info->lossless_recharge)
		count_max = info->support_base_flip ? 2 : 6;

	if (info->voter_ok) {
		iterm = info->term_curr[idx];
		vterm = mca_get_client_vote(info->term_volt_votable, "jeita");
	} else {
		vterm = 4400;
		iterm = 250;
	}

	if (info->fastcharge)
		force_iterm = 110 * iterm / 100;
	else if (info->lossless_recharge)
		force_iterm = iterm + (idx ? 12 : 13);
	else
		force_iterm = iterm + (idx ? 12 : 33);
	force_vterm = vterm + (info->self_equal[idx] ? -35 : -25);

	mca_log_info("fg_index[%d], vterm: %d, iterm: %d, force_iterm: %d, force_vterm: %d, dual_force_full: %d\n",
		     idx, vterm, iterm, force_iterm, force_vterm, info->par_force_full_sent[idx]);
	if (!info->power_present || p->temp > 469 || info->charging_done) {
		force_full_count[idx] = 0;
		info->par_force_full_sent[idx] = false;
		return;
	}

	if (-p->curr / 1000 >= force_iterm || p->volt <= force_vterm ||
	    info->par_force_full_sent[idx]) {
		force_full_count[idx] = 0;
		return;
	}

	force_full_count[idx]++;
	mca_log_info("force_full_count[%d] =  %d", idx, force_full_count[idx]);
	if (force_full_count[idx] < count_max)
		return;

	platform_fg_ops_set_force_report_full(idx);
	force_full_count[idx] = 0;
	info->par_force_full_sent[idx] = true;
	mca_log_info("start report full");
	if (info->self_equal[idx]) {
		info->self_equal_count[idx] = 1;
		if (info->self_equal_max_count <= 1) {
			info->self_equal[idx] = false;
			info->self_equal_count[idx] = 0;
		}
		mca_log_err("start equal report full, self_equal_count[fg_index]: %d", idx);
	} else {
		info->self_equal_count[idx] = 0;
	}
}

static int strategy_fg_fl4p0_cycle_index(int cycle)
{
	if (cycle <= 100)
		return 0;
	if (cycle <= 300)
		return 1;
	if (cycle <= 500)
		return 2;
	if (cycle <= 800)
		return 3;
	return 4;
}

static int strategy_fg_fl4p0_temp_index(int temp)
{
	if (temp < 200)
		return 0;
	if (temp < 250)
		return 1;
	if (temp < 300)
		return 2;
	if (temp < 350)
		return 3;
	if (temp < 400)
		return 4;
	if (temp < 450)
		return 5;
	return 6;
}

static void strategy_fg_set_fake_temp(struct strategy_fg *info, int temp)
{
	mca_log_err("set fake_temp: %d\n", temp);
	if (info->fake_temp == temp)
		return;

	info->fake_temp = temp;
	platform_fg_ops_set_temp(FG_MASTER, temp);
	if (info->fg_type == FG_TYPE_PARALLEL)
		platform_fg_ops_set_temp(FG_SLAVE, temp);
	cancel_delayed_work_sync(&info->monitor_work);
	mca_queue_delayed_work(&info->monitor_work, 0);
	mca_event_block_notify(MCA_EVENT_TYPE_BATT, MCA_EVENT_BATT_STATUS_CHANGED, NULL);
}

static void strategy_fg_reset_co_to_default(struct strategy_fg *info)
{
	if (info->co_set[FG_MASTER]) {
		platform_fg_ops_set_co(FG_MASTER, 0);
		info->co_set[FG_MASTER] = false;
	} else if (info->co_set[FG_SLAVE]) {
		platform_fg_ops_set_co(FG_SLAVE, 0);
		info->co_set[FG_SLAVE] = false;
	}
	info->soc_delt_saved = false;
	info->first_termination = false;
	info->co_reset = false;
	mca_vote_override(info->term_volt_votable, "para_term", false, 0);
	mca_vote_override(info->term_curr_votable, "para_term", false, 0);
	mca_vote(info->buck_fcc_votable, "losslessRec", false, 0);
	mca_vote(info->flip_fcc_votable, "losslessRec", false, 0);
}

static void mca_strategy_check_sigle_termination(struct strategy_fg *info)
{
	static int count;
	int wls = 0, state = 0, chg_status = 0, rate, iterm, vterm, soft_iterm, ibat, vbat;

	rate = info->support_pmic_vacc ? 105 : 115;
	mca_strategy_func_get_status(STRATEGY_CP, CP_STATUS_WLS, &wls);
	mca_strategy_func_get_status(wls ? STRATEGY_WIRELESS : STRATEGY_QUICKCHG, QC_STATUS_STATE,
				     &state);
	if (info->voter_ok) {
		iterm = mca_get_effective_result(info->term_curr_votable);
		vterm = mca_get_effective_result(info->term_volt_votable);
		if (iterm > 999)
			rate = 110;
	} else {
		iterm = 250;
		vterm = 4400;
	}
	soft_iterm = rate * iterm;

	if (!info->power_present || state == 1 || info->charging_done ||
	    vterm <= info->fg_hightemp_vterm || info->vacc.calculating)
		return;

	if (!mca_get_client_vote(info->chg_en_votable, "wls_qc_done") ||
	    !mca_get_client_vote(info->chg_en_votable, "cp_chg_done")) {
		mca_log_err("depolarizing, temporarily disallow termination");
		return;
	}

	platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &chg_status);
	if (chg_status == PMIC_STS_TERMINATION) {
		strategy_class_fg_ops_set_charging_done(1);
		mca_log_info("vterm: %d, iterm: %d, vbat: %d, ibat: %d, pvbat: %d, chgr_status: %d, charging_done: %d\n",
			     vterm, iterm, info->batt.volt, info->batt.curr, info->pack_vbat,
			     chg_status, info->charging_done);
		return;
	}

	ibat = info->batt.curr;
	soft_iterm /= 100;
	vterm -= info->vterm_delta;
	vbat = info->batt.volt;
	if (-ibat / 1000 >= soft_iterm || vbat < vterm) {
		info->soft_term_pending = false;
		count = 0;
		return;
	}

	info->soft_term_pending = true;
	if (count++ >= 5) {
		count = 0;
		strategy_class_fg_ops_set_charging_done(1);
		vbat = info->batt.volt;
		ibat = info->batt.curr;
	}
	mca_log_info("soft_vterm: %d, soft_iterm: %d, vbat: %d, ibat: %d, pvbat: %d, count: %d, charging_done: %d\n",
		     vterm, soft_iterm, vbat, ibat, info->pack_vbat, count, info->charging_done);
}

static void mca_strategy_start_recharging(struct strategy_fg *info)
{
	mca_log_info("start to recharging\n");
	strategy_class_fg_ops_set_charging_done(0);
	info->recharging = true;
	if (info->fastcharge) {
		strategy_class_fg_set_fastcharge(0);
		info->term_recharge_time = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	} else {
		mca_vote(info->chg_en_votable, "term_recharge", false, 0);
	}

	if (info->support_battery_safe_v1) {
		cancel_delayed_work_sync(&info->isc_detect_work);
		stop_isc_detect_work(&info->isc1);
	}
}

static int mca_strategy_get_fl4p0_iterm(struct strategy_fg *info)
{
	int cidx = strategy_fg_fl4p0_cycle_index(info->batt.cyclecount);
	int tidx = strategy_fg_fl4p0_temp_index(info->batt.temp);
	int safe_iterm, cal_iterm = 0;

	safe_iterm = info->fl4p0_ffc_safe_iterm[cidx][tidx];
	platform_fg_ops_get_calibration_ffc_iterm(FG_MASTER, &cal_iterm);
	mca_log_info("safe_item: %d, calibration_ffc_iterm: %d, iterm: %d\n", safe_iterm, cal_iterm,
		     max(safe_iterm, cal_iterm));

	return max(safe_iterm, cal_iterm);
}

static void fg_check_batt_auth(struct strategy_fg *info)
{
	static bool checked;
	int auth;
	s64 now;

	if (checked)
		return;

	now = ktime_get_coarse_boottime();
	if (now < BATT_AUTH_CHECK_NS)
		return;

	mca_log_err("check batt_auth: %d, time_now: %lld\n", info->authentic, now / NSEC_PER_SEC);
	checked = true;
	if (info->fg_type == FG_TYPE_PARALLEL) {
		if (!info->authentic) {
			auth = FG_MASTER;
			mca_charge_mievent_report(MIEVENT_BATT_AUTH_DUAL, &auth, 1);
		}
		mca_log_err("check slave batt auth: %d, time_now: %lld\n", info->slave_authentic,
			    now / NSEC_PER_SEC);
		if (!info->slave_authentic) {
			auth = FG_SLAVE;
			mca_charge_mievent_report(MIEVENT_BATT_AUTH_DUAL, &auth, 1);
		}
	} else if (!info->authentic) {
		mca_charge_mievent_report(MIEVENT_BATT_AUTH, NULL, 0);
	}
}

static void mca_strategy_single_force_fw_report_full(struct strategy_fg *info)
{
	static int force_full_count;
	int state = 0, qc = 0, role, iterm, vterm, force_iterm, force_vterm;

	if (!info->power_present || info->batt.rsoc < 85 || info->batt.rsoc == 100 ||
	    info->charging_done || (!info->fastcharge && !info->support_normal_force_full)) {
		force_full_count = 0;
		info->force_full_sent = false;
		return;
	}

	if (info->force_full_sent)
		return;

	mca_strategy_func_get_status(STRATEGY_CP, CP_STATUS_WLS, &qc);
	role = qc ? STRATEGY_WIRELESS : STRATEGY_QUICKCHG;
	mca_strategy_func_get_status(role, QC_STATUS_STATE, &state);
	if (info->voter_ok) {
		if (info->support_pmic_cp_dynamic) {
			iterm = mca_get_client_vote(info->term_curr_votable, "jeita");
			vterm = mca_get_client_vote(info->term_volt_votable, "jeita");
		} else {
			iterm = mca_get_effective_result(info->term_curr_votable);
			vterm = mca_get_effective_result(info->term_volt_votable);
		}
	} else {
		vterm = 4400;
		iterm = 250;
	}

	if (state == 1) {
		if (!info->fastcharge)
			return;
		force_vterm = vterm - 15;
		force_iterm = iterm + 500;
	} else {
		force_vterm = vterm - info->force_vterm_delta;
		if (info->fastcharge)
			force_iterm = 115 * iterm / 100;
		else
			force_iterm = info->normal_force_full_hys + iterm;
	}

	if (!mca_get_client_vote(info->chg_en_votable, "wls_qc_done") ||
	    !mca_get_client_vote(info->chg_en_votable, "cp_chg_done")) {
		mca_log_err("depolarizing, temporarily disallow force report full");
		return;
	}

	if (-info->batt.curr / 1000 < force_iterm && info->batt.volt >= force_vterm) {
		mca_log_info("force_iterm: %d, force_vterm: %d, force_full_count: %d/%d",
			     force_iterm,
			     force_vterm, force_full_count, FORCE_FULL_COUNT_MAX);
		info->force_full_pending = true;
		if (force_full_count++ >= FORCE_FULL_COUNT_MAX) {
			platform_fg_ops_set_force_report_full(FG_MASTER);
			force_full_count = 0;
			info->force_full_sent = true;
			mca_log_info("force fw report full");
			queue_delayed_work(system_wq, &info->force_report_full_work, 2000);
		}
	} else {
		force_full_count = 0;
		info->force_full_pending = false;
	}
}

static void strategy_fg_check_parallel_force_fw_report_full(struct strategy_fg *info)
{
	int m_cycle = info->par[PAR_MASTER].cyclecount;
	int s_cycle = info->par[PAR_SLAVE].cyclecount;
	int cycle_diff, soh_diff;
	bool master;

	if (m_cycle % 50 && s_cycle % 50)
		goto report;

	cycle_diff = m_cycle - s_cycle;
	soh_diff = info->par[PAR_MASTER].soh - info->par[PAR_SLAVE].soh;
	if (abs(soh_diff) < 5) {
		if (abs(cycle_diff) < 10)
			goto out;
		master = cycle_diff > 0;
	} else {
		master = soh_diff < 0;
	}
	info->self_equal[master ? FG_MASTER : FG_SLAVE] = true;

out:
	mca_log_info("soh_diff: %d, cycle_diff: %d", soh_diff, cycle_diff);
report:
	mca_strategy_parallel_force_fw_report_full(info, FG_MASTER);
	mca_strategy_parallel_force_fw_report_full(info, FG_SLAVE);
}

static void mca_strategy_parallel_first_termination(struct strategy_fg *info)
{
	static int soc_delt;
	int chg_status = 0, rsoc_m = 0, rsoc_s = 0, delt;
	u8 fc_m = 0, fc_s = 0;

	if (platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &chg_status)) {
		mca_log_err("get chg status fail");
		return;
	}

	platform_fg_ops_get_rsoc(FG_MASTER, &rsoc_m);
	platform_fg_ops_get_rsoc(FG_SLAVE, &rsoc_s);
	mca_log_err("fg_master_rsoc:%d, fg_slave_rsoc:%d", rsoc_m, rsoc_s);
	if (info->co_set[FG_MASTER] || info->co_set[FG_SLAVE] || info->co_reset) {
		delt = abs(rsoc_m - rsoc_s);
		if (delt <= 5) {
			if (!info->co_reset)
				info->soc_delt_saved = false;
			else if (delt != 5)
				info->co_reset = false;
		} else if (!info->co_reset) {
			if (!info->soc_delt_saved) {
				soc_delt = delt;
				info->soc_delt_saved = true;
			} else if (soc_delt < delt - 1) {
				strategy_fg_reset_co_to_default(info);
				info->co_reset = true;
				info->soc_delt_saved = false;
			} else {
				info->co_reset = false;
			}
		}
	}

	platform_fg_ops_get_fc(FG_MASTER, &fc_m);
	platform_fg_ops_get_fc(FG_SLAVE, &fc_s);
	mca_log_err("fc_master:%d, fc_slave:%d", fc_m, fc_s);
	if (info->co_set[FG_MASTER] || info->co_set[FG_SLAVE])
		return;

	if (info->lossless_recharge) {
		if (info->par_force_full_sent[FG_MASTER]) {
			platform_fg_ops_set_co(FG_MASTER, 1);
			info->co_set[FG_MASTER] = true;
			info->first_termination = false;
			mca_log_err("FG_MASTER lossless_recharge_full is 1");
		} else if (info->par_force_full_sent[FG_SLAVE]) {
			platform_fg_ops_set_co(FG_SLAVE, 1);
			info->co_set[FG_SLAVE] = true;
			info->first_termination = false;
			mca_log_err("FG_SLAVE lossless_recharge_full is 1");
		}
	} else if (fc_m == 1 && !info->co_reset) {
		platform_fg_ops_set_co(FG_MASTER, 1);
		info->co_set[FG_MASTER] = true;
		info->first_termination = true;
		mca_log_err("FG_MASTER FC is 1");
	} else if (fc_s == 1 && !info->co_reset) {
		platform_fg_ops_set_co(FG_SLAVE, 1);
		info->co_set[FG_SLAVE] = true;
		info->first_termination = true;
		mca_log_err("FG_SLAVE FC is 1");
	}
}

static int strategy_fg_get_term_current_new(struct strategy_fg *info, int index)
{
	static int last_temp_index[FG_NUM] = { -1, -1 };
	struct fg_iterm_para *tbl = info->iterm_para[index].para;
	int temp = info->par[index + 1].temp / 10;
	int i, last = last_temp_index[index];

	for (i = info->iterm_para[index].cnt - 1; i >= 0; i--) {
		if (tbl[i].temp <= temp)
			break;
	}
	i = max(i, 0);
	mca_log_info("fg[%d] temp_index %d, last_index %d", index, i, last);
	if (i < last && temp >= tbl[last].temp - tbl[last].hys)
		i = last;
	last_temp_index[index] = i;

	return info->fastcharge ? tbl[i].ffc_iterm : tbl[i].iterm;
}

static void strategy_fg_check_parallel_termination(struct strategy_fg *info)
{
	static bool last_first_termination;
	int vterm, target, final;
	u8 fc = 0;

	if (last_first_termination != info->first_termination) {
		last_first_termination = info->first_termination;
		if (info->first_termination) {
			vterm = mca_get_effective_result(info->term_volt_votable);
			if (info->co_set[FG_MASTER]) {
				mca_log_err("last_first_termination:vterm_target:%d", vterm);
			} else {
				if (info->co_set[FG_SLAVE]) {
					target = vterm;
					if (info->fastcharge)
						target += info->wls_online ? 20 : 50;
				} else {
					target = 0;
				}
				mca_log_err("last_first_termination:vterm_target:%d", target);
				if (target != vterm)
					mca_vote_override(info->term_volt_votable, "para_term",
							  true,
							  target);
			}
		} else {
			mca_log_err("last_first_termination: clean para_term");
			mca_vote_override(info->term_volt_votable, "para_term", false, 0);
		}
	}

	info->term_curr[FG_MASTER] = strategy_fg_get_term_current_new(info, FG_MASTER);
	mca_log_err("fg_index: %d, last_term: %d, dual_iterm :%d\n", FG_MASTER, 177,
		    info->term_curr[FG_MASTER]);
	info->term_curr[FG_SLAVE] = strategy_fg_get_term_current_new(info, FG_SLAVE);
	mca_log_err("fg_index: %d, last_term: %d, dual_iterm :%d\n", FG_SLAVE, 58,
		    info->term_curr[FG_SLAVE]);

	if (info->co_set[FG_SLAVE]) {
		final = info->co_set[FG_MASTER] ? 0 : info->term_curr[FG_MASTER];
	} else {
		final = info->term_curr[FG_SLAVE];
		if (!info->co_set[FG_MASTER] && !final)
			final = info->term_curr[FG_MASTER];
	}

	if (info->support_base_flip) {
		platform_fg_ops_get_fc(FG_MASTER, &fc);
		if (info->fastcharge && info->batt.temp > 400 && info->co_set[FG_SLAVE] && !fc)
			final = min(final, 200);
	}

	mca_log_info("final_term_curr:%d", final);
	if (final != info->last_para_term) {
		info->last_para_term = final;
		mca_vote(info->term_curr_votable, "para_term", true, final);
	}
}

static void mca_strategy_check_recharge(struct strategy_fg *info, s64 now)
{
	s64 dt;

	if (info && info->power_present && info->charging_done && !info->recharging) {
		dt = now - info->charging_done_time;
		if (dt < 30)
			return;

		if (info->is_eu_model) {
			if (info->recharge_once && dt >= info->lossless_rechg_rest_time) {
				mca_strategy_start_recharging(info);
				info->recharge_once = false;
				mca_log_info("eu recharge once, rsoc: %d\n", info->batt.rsoc);
			} else if (info->ui_soc <= 94) {
				mca_strategy_start_recharging(info);
				mca_log_info("eu start recharging ui_soc: %d rsoc:%d\n",
					     info->ui_soc,
					     info->batt.rsoc);
			}
		} else if (info->support_normal_early_done_rechg && info->recharge_once) {
			if (dt >= info->recharge_rest_time) {
				mca_strategy_start_recharging(info);
				info->recharge_once = false;
				mca_log_info("non eu recharge once, rsoc: %d, rest_time: %d\n",
					     info->batt.rsoc, info->recharge_rest_time);
			}
		} else if (info->batt.raw_soc <= info->report_full_rsoc) {
			mca_strategy_start_recharging(info);
			mca_log_info("ok to recharging, raw_soc: %d\n", info->batt.raw_soc);
		}
	} else if (info->term_recharge_time && now - info->term_recharge_time >= 5) {
		mca_log_info("jeita should already switch to normal, ok to enable charge\n");
		info->term_recharge_time = 0;
		mca_vote(info->chg_en_votable, "term_recharge", false, 0);
	}
}

static void mca_strategy_check_fast_mode_times(struct strategy_fg *info)
{
	int times = 0;
	bool en;

	if (!info || !info->fast_mode_en)
		return;

	platform_fg_ops_get_fast_mode_times(FG_MASTER, &times);
	en = !times && info->power_present;
	if (en || !info->power_present)
		platform_fg_ops_set_fast_mode_times(FG_MASTER, en ? FAST_MODE_TIMES : 0);
	mca_log_info("power_present: %d fast_mode_times: %d", info->power_present, times);
}

static void mca_strategy_check_fl4p0_status(struct strategy_fg *info)
{
	static int count;
	int energy = 0, iterm, vterm, ibat, vbat;

	if (info->fastcharge)
		mca_vote(info->term_curr_votable, "calibration", true,
			 info->fl4p0_ffc_safe_iterm
				[strategy_fg_fl4p0_cycle_index(info->batt.cyclecount)]
				[strategy_fg_fl4p0_temp_index(info->batt.temp)]);
	else
		mca_vote(info->term_curr_votable, "calibration", false, 0);

	if (!info || info->charging_done || info->recharging || !info->voter_ok ||
	    !info->fastcharge || info->fl4p0_cal_done)
		return;

	iterm = mca_strategy_get_fl4p0_iterm(info);
	vterm = mca_get_effective_result(info->term_volt_votable);
	ibat = info->batt.curr;
	if (-ibat / 1000 >= iterm || vterm < 4400 || info->batt.volt < vterm - 11 ||
	    info->fl4p0_cal_done) {
		count = 0;
	} else {
		vbat = info->batt.volt;
		if (count++ >= 2) {
			count = 0;
			info->fl4p0_cal_done = true;
		}
		mca_log_info("vterm: %d, iterm: %d, vbat: %d, ibat: %d", vterm, iterm, vbat, ibat);
	}

	if (!info->fl4p0_cal_done)
		return;

	info->fl4p0_cal_temp = info->batt.temp;
	platform_fg_ops_get_real_supplement_energy(FG_MASTER, &energy);
	if (energy == FL4P0_ENERGY_DONE) {
		mca_log_info("ok to calibration iterm");
		strategy_class_fg_ops_set_charging_done(1);
	} else {
		mca_log_info("continue calibration");
		queue_delayed_work(system_wq, &info->fl4p0_calibration_work, 0);
	}
}

static void mca_strategy_check_lossless_recharge(struct strategy_fg *info, s64 now)
{
	struct mca_votable *votable;
	int temp = 0;

	if (!info->charging_done)
		return;

	if (info->is_eu_model && info->batt.cyclecount <= 300) {
		info->lossless_recharge = false;
		mca_log_info("eu model CycleCount Too Low Disable\n");
		return;
	}

	votable = info->input_suspend_votable;
	if (!votable) {
		votable = mca_find_votable("input_suspend");
		info->input_suspend_votable = votable;
	}
	if (votable && mca_get_effective_result(votable)) {
		mca_log_info("set input_suspend, skip check_lossless_recharge\n");
		return;
	}

	strategy_class_fg_ops_get_temperature(&temp);
	temp /= 10;
	if (info->charging_done && info->once_lossless_recharge &&
	    (info->lossless_rechg_nor || info->fastcharge) &&
	    temp >= info->lossless_rechg_temp_low && temp <= info->lossless_rechg_temp_high &&
	    ktime_get_coarse_boottime() / NSEC_PER_SEC - info->charging_done_time >=
	    info->lossless_rechg_rest_time) {
		info->once_lossless_recharge = 0;
		info->lossless_recharge = true;
		if (info->support_base_flip) {
			mca_vote(info->buck_fcc_votable, "losslessRec", true, 600);
			mca_vote(info->flip_fcc_votable, "losslessRec", true, 150);
		}
	}
	mca_log_info("charging_done: %d, fast_charge: %d, temp: %d, once_lossless_recharge: %d, lossless_recharge: %d\n",
		     info->charging_done, info->fastcharge, temp, info->once_lossless_recharge,
		     info->lossless_recharge);
	if (info->lossless_recharge) {
		mca_strategy_start_recharging(info);
		mca_log_info("ok to lossless_recharge\n");
	}
}

static void charge_slowly_monitor_func(struct strategy_fg *info)
{
	int params[5] = { 0 };
	int type, soc, rm, apd;
	s64 now;

	if (!info->usb_online || !info->charger_type)
		return;

	now = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	type = info->charger_type;
	if (type == CHARGER_TYPE_XMPPS && info->ui_soc <= 80) {
		apd = info->apd_max_power;
		if (info->apd_update || !apd) {
			protocol_class_get_adapter_max_power(1, &info->apd_max_power);
			info->apd_update = false;
			mca_log_info("update apd_max_power = %d\n", info->apd_max_power);
			apd = info->apd_max_power;
		}
		if ((u32)apd <= 32 || info->dc < 420000)
			return;

		soc = info->ui_soc;
		rm = info->batt.rm / 1000;
		if (!info->xmpps_initialtime) {
			info->xmpps_initialtime = now;
			info->xmpps_initialrm = rm;
			info->xmpps_initialsoc = soc;
			return;
		}
		if (now - info->xmpps_initialtime < 600)
			return;

		mca_log_info("time_now: %d, xmpps_initialtime: %d, nrm: %d, initialrm: %d\n",
			     (int)now, (int)info->xmpps_initialtime, rm, info->xmpps_initialrm);
		if (soc - info->xmpps_initialsoc < 42000 / (info->dc / 1000 - 100)) {
			params[0] = info->apd_max_power;
			params[1] = info->xmpps_initialrm;
			params[2] = rm;
			params[3] = info->xmpps_initialsoc;
			params[4] = soc;
			mca_charge_mievent_report(MIEVENT_CHARGE_SLOWLY, params, 5);
		}
		info->xmpps_initialrm = rm;
		info->xmpps_initialsoc = soc;
		info->xmpps_initialtime = now;
	} else if (!info->slow_charger_reported && now - info->plugin_time > 60) {
		if (type <= 11) {
			params[0] = info->charger_type;
			mca_charge_mievent_report(MIEVENT_SLOW_CHARGER, params, 1);
		}
		info->slow_charger_reported = true;
	}
}

static void strategy_fg_monitor_workfunc(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg, monitor_work.work);
	static int vbat_check_cnt2;
	struct mca_hwid *hwid = mca_get_hwid_info();
	bool ok_m = false, ok_s = false;
	int fg_vendor = 0, ret, interval, vterm;
	s64 now;

	fg_check_batt_auth(info);
	if (!info->fg_init_ok) {
		ret = platform_fg_ops_probe_ok(FG_MASTER, &ok_m);
		info->fg_probe_ok[FG_MASTER] = ok_m;
		if (info->fg_type) {
			ret |= platform_fg_ops_probe_ok(FG_SLAVE, &ok_s);
			info->fg_probe_ok[FG_SLAVE] = ok_s;
		}
		if (ret) {
			mca_queue_delayed_work(&info->monitor_work, 250);
			return;
		}

		info->boot_update = true;
		strategy_fg_update_batt_info(info);
		info->fg_init_ok = info->fg_type ? ok_m & ok_s : ok_m;
		mca_bmd_force_detection();
		if (info->fg_init_ok) {
			mca_battery_shutdown_reparsing_for_second_supplier(info);
			platform_fg_ops_get_fg_vendor(FG_MASTER, &fg_vendor);
			if (hwid && !hwid->country_version && info->support_fl4p0)
				platform_fg_ops_fl4p0_enable_check(FG_MASTER);
			mca_log_info("fg init done, fg_vendor: %d, support_dod_vcutoff_v2: %d\n",
				     fg_vendor, info->support_dod_vcutoff_v2);
			if (info->support_dod_vcutoff_v2) {
				if (fg_vendor == FG_VENDOR_G2) {
					queue_delayed_work(system_wq,
							   &info->update_vcoutoff_v2_work,
							   1250);
				} else {
					info->support_dod_vcutoff = true;
					info->support_dod_vcutoff_v2 = false;
					mca_log_err("Not G2 fuelgauge, modify use dod_vcutoff_v1, fg_vendor:%d\n",
						    fg_vendor);
				}
			}
			if (fg_vendor == FG_VENDOR_G2) {
				info->fast_mode_en = true;
				queue_delayed_work(system_wq, &info->batt_abnormal_dfx_work, 17500);
			}
		}
	}

	if (!info->voter_ok)
		strategy_fg_init_voter(info);
	fg_update_status(info, !info->resume_update && !info->boot_update);

	if (info && info->fg_init_ok) {
		if (info->fg_type == FG_TYPE_PARALLEL)
			strategy_fg_check_parallel_force_fw_report_full(info);
		else if (info->fg_type == FG_TYPE_SINGLE)
			mca_strategy_single_force_fw_report_full(info);
	}

	if (info->fg_type == FG_TYPE_PARALLEL) {
		vterm = mca_get_effective_result(info->term_volt_votable);
		if (info->power_present && !info->charging_done && vterm >= 4400) {
			mca_strategy_parallel_first_termination(info);
			strategy_fg_check_parallel_termination(info);
			mca_strategy_check_sigle_termination(info);
		}
	} else if (info->fg_type == FG_TYPE_SINGLE) {
		mca_strategy_check_sigle_termination(info);
	}

	now = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	mca_strategy_check_recharge(info, now);
	if (info->support_battery_safe_v1)
		mca_strategy_check_li_plating(info);
	mca_strategy_check_fast_mode_times(info);
	if (hwid && !hwid->country_version && info->support_fl4p0)
		mca_strategy_check_fl4p0_status(info);
	if (info->support_lossless_rechg)
		mca_strategy_check_lossless_recharge(info, now);
	mca_strategy_check_batt_emerg(info);

	if (info->usb_online && info->support_pmic_vacc && info->vacc_mode == VACC_MODE_WAIT &&
	    !info->vacc.calculating) {
		mca_log_info("batt_voltage:%d, vbat_check_cnt2:%d\n", info->batt.volt,
			     vbat_check_cnt2);
		if (info->batt.volt >= 4400) {
			if (vbat_check_cnt2++ >= 3) {
				vbat_check_cnt2 = 0;
				info->vacc.calculating = true;
				mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_CAL_VACC,
						       NULL);
				queue_delayed_work(system_wq, &info->calculate_vacc_work, 500);
			}
		} else {
			vbat_check_cnt2 = 0;
		}
	} else {
		vbat_check_cnt2 = 0;
	}

	charge_slowly_monitor_func(info);

	if (info->support_battery_safe_v1) {
		if (info->isc1.running && !info->isc1.need_stop && info->batt.curr > 60999) {
			mca_log_info("ibat > 60ma, stop isc detect");
			info->isc1.need_stop = true;
		}
		if (info->batt.rsoc > 40 && !info->screen_on && !info->usb_online &&
		    !info->wls_online && !info->isc2.done_cnt && !info->isc2.running)
			mca_strategy_start_isc_detect_2_work(info);
	}

	if (info->update_period != -1) {
		interval = info->update_period;
		info->monitor_interval = interval;
		goto queue;
	}

	if (info->batt_status == POWER_SUPPLY_STATUS_CHARGING || info->recharging) {
		if (info->fastcharge || info->force_full_pending || info->soft_term_pending)
			interval = 1000;
		else
			interval = 5000;
	} else {
		interval = info->screen_on ? 10000 : 30000;
		info->monitor_interval = interval;
		if (info->batt.volt_mean < info->vcutoff_shutdown_delay + 200)
			interval = info->batt.temp >= 0 ? 5000 : 2000;
		else if (info->batt.temp < 0)
			interval = 5000;
		else
			goto check_low;
	}
	info->monitor_interval = interval;
check_low:
	if (info->batt.volt < info->vcutoff_sw + 50) {
		interval = 1000;
		info->monitor_interval = interval;
	}
queue:
	mca_queue_delayed_work(&info->monitor_work, msecs_to_jiffies(interval));
}

static void strategy_fg_record_curr_mean(struct strategy_fg *info)
{
	static int current_nums[CURR_MEAN_NUM];
	static u32 cur_num;
	int sum = 0, i;

	if (!info || !info->fg_init_ok)
		return;

	current_nums[cur_num % CURR_MEAN_NUM] = info->batt.curr;
	cur_num = cur_num >= CURR_MEAN_NUM - 1 ? 0 : cur_num + 1;
	mca_log_debug("record_i:%d, record_cur [0]= %d, [1]= %d, [2]= %d, [3]= %d, [4]= %d\n",
		      cur_num, current_nums[0], current_nums[1], current_nums[2], current_nums[3],
		      current_nums[4]);
	for (i = 0; i < CURR_MEAN_NUM; i++)
		sum += current_nums[i];
	info->batt.curr_mean = sum / CURR_MEAN_NUM;
}

static void strategy_fg_update_vcuttoff_voltage(struct strategy_fg *info)
{
	static int trigger_check_count, clear_check_count;
	struct mca_hwid *hwid = mca_get_hwid_info();
	int vcutoff = 0;

	if (hwid && hwid->platform_version - 1 <= 4) {
		if (info->vcutoff_increase) {
			if (info->batt.curr_mean >= 550000)
				clear_check_count++;
			else
				clear_check_count = 0;
			if (info->batt.temp >= 20 || info->ui_soc > 6 || clear_check_count >= 10) {
				mca_log_info("increase vcutoff reset\n");
				clear_check_count = 0;
				info->vcutoff_increase = false;
				if (!info->power_present && info->support_dod_vcutoff_v2)
					queue_delayed_work(system_wq,
							   &info->update_vcoutoff_v2_work, 0);
			}
		} else if (info->power_present || info->batt.temp >= 0 || info->ui_soc > 5 ||
			   (u32)(info->batt.curr_mean - 1) > 299998 ||
			   ktime_get_coarse_boottime() / NSEC_PER_SEC - info->unplug_time < 180) {
			trigger_check_count = 0;
		} else if (++trigger_check_count >= 5) {
			trigger_check_count = 0;
			info->vcutoff_increase = true;
			if (info->support_dod_vcutoff_v2)
				cancel_delayed_work_sync(&info->update_vcoutoff_v2_work);
			if (info->batt.temp >= -60) {
				info->vcutoff_fw = 3200;
				info->vcutoff_shutdown_delay = 3150;
				info->vcutoff_sw = 3050;
			} else {
				info->vcutoff_fw = 3300;
				info->vcutoff_shutdown_delay = 3200;
				info->vcutoff_sw = 3150;
			}
			mca_log_info("increase vcutoff trigger: %d/%d/%d\n", info->vcutoff_fw,
				     info->vcutoff_shutdown_delay, info->vcutoff_sw);
		}
	}

	if (!info->vcutoff_increase && info->support_dod_vcutoff &&
	    mca_battery_shutdown_update_vcutoff_para(info))
		return;

	platform_fg_ops_get_cutoff_voltage(FG_MASTER, &vcutoff);
	if (vcutoff == info->vcutoff_fw)
		return;

	platform_fg_ops_set_cutoff_voltage(FG_MASTER, info->vcutoff_fw);
	if (info->fg_type)
		platform_fg_ops_set_cutoff_voltage(FG_SLAVE, info->vcutoff_fw);
	mca_log_err("vcutoff_reg:%d, vcutoff_fw %d", vcutoff, info->vcutoff_fw);
}

static void strategy_fg_notify_mievent(struct strategy_fg *info, bool force)
{
	static int last_csd_flag, last_uisoc, last_rsoc, last_rm, last_fcc, last_batt_raw_soc;
	static int last_cov_count, last_hcov_count, last_occ_count, last_hocc_count;
	static bool init_flag;
	struct fg_batt_abnormal_info ab = { 0 };
	struct mca_event_uevent uevent;
	int params[10] = { 0 };
	int csd_flag = 0, fcc_default = 0, soc, rsoc, temp, thr;

	temp = info->batt.temp;
	if (temp < -100 || temp > 550) {
		params[0] = temp;
		params[2] = info->batt_status == POWER_SUPPLY_STATUS_CHARGING;
		params[3] = info->board_temp;
		if (temp < -100) {
			platform_fg_ops_get_temp_min(FG_MASTER, &params[1]);
			mca_charge_mievent_report(MIEVENT_BATT_TEMP_LOW, params, 4);
		} else {
			platform_fg_ops_get_temp_max(FG_MASTER, &params[1]);
			mca_charge_mievent_report(MIEVENT_BATT_TEMP_HIGH, params, 4);
		}
	}

	platform_fg_ops_get_csd_flag(FG_MASTER, &csd_flag);
	if (last_csd_flag != csd_flag) {
		if (csd_flag)
			mca_charge_mievent_report(MIEVENT_CSD, &csd_flag, 1);
		else
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_CSD);
		last_csd_flag = csd_flag;
	}

	soc = strategy_fg_ops_get_soc(info);
	rsoc = info->batt.rsoc;
	if ((last_uisoc >= 20 && !soc) || (last_rsoc >= 20 && !rsoc) ||
	    (soc > 20 && abs(soc - last_uisoc) > 1) ||
	    (rsoc != 100 && rsoc >= 11 && abs(rsoc - last_rsoc) > 5)) {
		if (!init_flag || !force)
			goto soc_jump_end;
	} else if (soc < 21 || rsoc == 100 || abs(soc - rsoc) < 7 || !init_flag || !force) {
		goto soc_jump_end;
	}

	memset(params, 0, sizeof(params));
	params[0] = last_uisoc;
	params[1] = last_rsoc;
	params[2] = soc;
	params[3] = rsoc;
	params[4] = info->batt.temp;
	params[5] = info->batt.volt;
	params[6] = info->power_present;
	params[7] = info->batt.curr;
	params[8] = info->batt.fcc;
	platform_fg_ops_get_batt_qmax(FG_MASTER, &params[9]);
	mca_charge_mievent_report(MIEVENT_SOC_JUMP, params, 10);
	goto soc_jump_done;

soc_jump_end:
	mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_SOC_JUMP);
soc_jump_done:
	memset(params, 0, sizeof(params));
	platform_fg_ops_get_batt_abnormal_info(FG_MASTER, &ab);
	if (init_flag) {
		if (last_cov_count != ab.cov.count || last_hcov_count != ab.cov.hcount) {
			params[0] = ab.cov.count;
			params[1] = ab.cov.data;
			params[2] = ab.cov.hcount;
			params[3] = ab.cov.hdata;
			params[4] = soc;
			params[5] = info->batt.volt;
			params[6] = info->batt.curr;
			params[7] = info->batt.temp;
			mca_charge_mievent_report(MIEVENT_BATT_COV, params, 8);
		}
		if (last_occ_count != ab.occ.count || last_hocc_count != ab.occ.hcount) {
			params[0] = ab.occ.count;
			params[1] = ab.occ.data;
			params[2] = ab.occ.hcount;
			params[3] = ab.occ.hdata;
			params[4] = soc;
			params[5] = info->batt.volt;
			params[6] = info->batt.curr;
			params[7] = info->batt.temp;
			mca_charge_mievent_report(MIEVENT_BATT_OCC, params, 8);
		}
	}

	platform_fg_ops_get_fcc_default(FG_MASTER, &fcc_default);
	if (info->authentic && !info->fg_error) {
		thr = 11 * info->dc / 10;
		if (info->batt.rm >= thr || info->batt.fcc <= 1000000 || info->batt.fcc >= thr ||
		    fcc_default == 1) {
			params[0] = info->batt.rsoc;
			params[1] = soc;
			params[2] = info->batt.volt;
			params[3] = info->batt.temp;
			params[4] = info->batt.rm;
			params[5] = last_rm;
			params[6] = info->batt.fcc;
			params[7] = last_fcc;
			mca_charge_mievent_report(MIEVENT_FCC_ABNORMAL, params, 8);
		}
	}

	if (init_flag && abs(info->batt.raw_soc - last_batt_raw_soc) > 3000) {
		uevent.msg = "BATTERY_RAW_SOC_JUMP=1";
		uevent.len = 22;
		mca_event_report_uevent(&uevent);
	}

	last_uisoc = soc;
	init_flag = true;
	last_hcov_count = ab.cov.hcount;
	last_cov_count = ab.cov.count;
	last_hocc_count = ab.occ.hcount;
	last_occ_count = ab.occ.count;
	last_rsoc = info->batt.rsoc;
	last_fcc = info->batt.fcc;
	last_rm = info->batt.rm;
	last_batt_raw_soc = info->batt.raw_soc;
}

static void fg_update_status(struct strategy_fg *info, bool force)
{
	static bool last_fg_error;
	union power_supply_propval val = { 0 };
	int health, ret;

	if (info->batt_psy) {
		power_supply_get_property(info->batt_psy, POWER_SUPPLY_PROP_STATUS, &val);
		info->batt_status = val.intval;
	} else {
		info->batt_psy = power_supply_get_by_name("battery");
	}

	ret = mca_strategy_update_fg_info(info);
	if (info->fg_error != last_fg_error) {
		mca_log_err("fg_error:%d\n", info->fg_error);
		last_fg_error = info->fg_error;
		mca_bmd_force_detection();
	}

	if (ret || info->fg_error) {
		mca_log_err("get batt info fail\n");
		return;
	}

	if (info->batt.temp >= 580)
		health = POWER_SUPPLY_HEALTH_OVERHEAT;
	else if (info->batt.temp >= 480)
		health = POWER_SUPPLY_HEALTH_WARM;
	else if (info->batt.temp >= 150)
		health = POWER_SUPPLY_HEALTH_GOOD;
	else if (info->batt.temp >= 0)
		health = POWER_SUPPLY_HEALTH_COOL;
	else
		health = POWER_SUPPLY_HEALTH_COLD;
	if (health != info->health) {
		info->health = health;
		mca_event_block_notify(MCA_EVENT_TYPE_BATT_INFO, MCA_EVENT_BATT_HEALTH, NULL);
	}

	strategy_fg_record_volt_mean(info);
	strategy_fg_record_curr_mean(info);
	strategy_fg_update_vcuttoff_voltage(info);
	if (info->fg_type == FG_TYPE_SINGLE) {
		platform_fg_ops_update_fw(FG_MASTER);
	} else if (info->fg_type == FG_TYPE_PARALLEL) {
		platform_fg_ops_update_fw(FG_MASTER);
		platform_fg_ops_update_fw(FG_SLAVE);
	}

	info->ui_soc = fg_ui_soc_smooth(info, force);
	strategy_fg_report_battery_status_changed(info);
	platform_class_buckchg_ops_get_pack_vbat(BUCK_MAIN, &info->pack_vbat);
	platform_class_buckchg_ops_get_pack_ibat(BUCK_MAIN, &info->pack_ibat);
	platform_class_buckchg_ops_get_pack_tbat(BUCK_MAIN, &info->pack_tbat);
	strategy_fg_notify_mievent(info, force);
	info->resume_update = false;
	info->boot_update = false;
	mca_log_err("UISOC:%d CURRENT:%d RSOC:%d VOLTAGE:%d TEMP:%d PVBAT:%d PIBAT:%d PTBAT:%d HEALTH:%d\n",
		    info->ui_soc, info->batt.curr, info->batt.rsoc, info->batt.volt,
		    info->batt.temp, info->pack_vbat, info->pack_ibat, info->pack_tbat,
		    info->health);
	mca_log_info("CC:%d S:%d RM:%d F:%d RAWSOC:%d, DODCOUNT:%d, TERMV:%d, MVBAT:%d, MIBAT:%d\n",
		     info->batt.cyclecount, info->batt.soh, info->batt.rm, info->batt.fcc,
		     info->batt.raw_soc, info->dod_count, info->vcutoff_fw, info->batt.volt_mean,
		     info->batt.curr_mean);
	mca_log_info("calculating_vacc:%d vacc_value:%d\n", info->vacc.calculating,
		     info->vacc_value);
}

static int strategy_parse_term_curr_para(struct device_node *np, const char *name,
					 struct strategy_fg_iterm_tbl *tbl)
{
	struct fg_iterm_para *para;
	const char *tmp = NULL;
	int count, i;

	count = mca_parse_dts_count_strings(np, name, ITERM_PARA_MAX, ITERM_PARA_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	tbl->cnt = count / ITERM_PARA_COLS;
	para = kmalloc_array(tbl->cnt, sizeof(*para), GFP_KERNEL);
	tbl->para = para;
	if (!para) {
		mca_log_err("iterm para no mem\n");
		return -1;
	}

	for (i = 0; i < count; i++) {
		int *val;

		if (mca_parse_dts_string_index(np, name, i, &tmp))
			return -1;
		switch (i % ITERM_PARA_COLS) {
		case 0:
			val = &para[i / ITERM_PARA_COLS].temp;
			break;
		case 1:
			val = &para[i / ITERM_PARA_COLS].hys;
			break;
		case 2:
			val = &para[i / ITERM_PARA_COLS].iterm;
			break;
		default:
			val = &para[i / ITERM_PARA_COLS].ffc_iterm;
			break;
		}
		if (kstrtoint(tmp, 10, val)) {
			kfree(para);
			return -1;
		}
	}

	for (i = 0; i < tbl->cnt; i++)
		mca_log_err("iterm para %d %d %d %d\n", para[i].temp, para[i].hys, para[i].iterm,
			    para[i].ffc_iterm);

	return 0;
}

static int strategy_term_curr_parse_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	const char *tmp = NULL;
	int count, idx = 0, i;

	count = mca_parse_dts_count_strings(np, "iterm_para", FG_NUM + 1, 2);
	if (count < 0) {
		mca_log_err("parse batt_para failed\n");
		return -1;
	}

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, "iterm_para", i, &tmp))
			return -1;
		if (i % 2 == 0) {
			if (kstrtoint(tmp, 10, &idx))
				return -1;
			if (idx > 1)
				i++;
		} else if (idx >= 0 && idx < FG_NUM) {
			if (strategy_parse_term_curr_para(np, tmp, &info->iterm_para[idx]))
				return -1;
		}
	}

	if (!info->iterm_para[FG_MASTER].para) {
		mca_log_err("parse master iterm para failed\n");
		return -1;
	}

	if (!info->iterm_para[FG_SLAVE].para) {
		mca_log_err("parse slave iterm para failed\n");
		return -1;
	}

	return 0;
}

static ssize_t strategy_fg_sysfs_show(struct device *dev, struct device_attribute *attr,
				      char *buf);
static ssize_t strategy_fg_sysfs_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count);

static struct mca_sysfs_attr_info strategy_fg_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_AUTHENTIC, authentic),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_SLAVE_AUTHENTIC, slave_authentic),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_VERIFY_SLAVE_FLAG, verify_slave_flag),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_VERIFY_DIGEST, verify_digest),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_BATT_POWER_MATCH, batt_power_match),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_FAST_CHARGE, fast_charge),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_SOC_DECIMAL, soc_decimal),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_SOC_DECIMAL_RATE, soc_decimal_rate),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_FAKE_SOC, fake_soc),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_FAKE_TEMP, fake_temp),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_BATTERY_NUM, battery_num),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_UPDATE_PERIOD, update_period),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_PACK_VBAT, pack_vbat),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_DOD_COUNT, dod_count),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_ENABLE_ROLLBACK, enable_rollback),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_SOH_NEW, soh_new),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_MASTER_SELF_EQUAL_COUNT,
			  master_self_equal_count),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_SLAVE_SELF_EQUAL_COUNT,
			  slave_self_equal_count),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_SELF_EQUAL_MAX_COUNT,
			  self_equal_max_count),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_PACK_TBAT, pack_tbat),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_RAW_SOC, raw_soc),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_CALC_RVALUE, calc_rvalue),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_BATT_EMERG, batt_emerg),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_I_AVER_GEAR, i_aver_gear),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_SILOSS_GEAR, siloss_gear),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_SOC_BOUNDARY, soc_boundary),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_SOC_TRANSFER, soc_transfer),
	mca_sysfs_attr_rw(strategy_fg_sysfs, 0664, FG_PROP_CLEAR_CYCLE, clear_cycle),
	mca_sysfs_attr_ro(strategy_fg_sysfs, 0440, FG_PROP_CLEAR_CYCLE_FLAG, clear_cycle_flag),
};

#define FG_SYSFS_ATTRS_SIZE	ARRAY_SIZE(strategy_fg_sysfs_field_tbl)

static struct attribute *strategy_fg_sysfs_attrs[FG_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group strategy_fg_sysfs_attr_group = {
	.attrs = strategy_fg_sysfs_attrs,
};

static void strateg_fg_ops_get_parallel_soh_new(int *soh)
{
	int soh_m = 0, soh_s = 0, cap_m = 0, cap_s = 0;

	platform_fg_ops_get_ui_soh(FG_MASTER, &soh_m);
	platform_fg_ops_get_ui_soh(FG_SLAVE, &soh_s);
	platform_fg_ops_get_full_design(FG_MASTER, &cap_m);
	platform_fg_ops_get_full_design(FG_SLAVE, &cap_s);
	cap_m /= 1000;
	cap_s /= 1000;
	if (cap_m < 1 || cap_m > 10000) {
		cap_m = 0;
		if (cap_s < 1 || cap_s > 10000) {
			cap_m = 3920;
			cap_s = 1235;
		}
	} else if (cap_s < 1 || cap_s > 10000) {
		cap_s = 0;
	}

	*soh = (soh_m * cap_m + soh_s * cap_s) / (cap_m + cap_s);
	mca_log_info("master_cap=%d, slave_cap=%d, master_ui_soh=%d, slave_ui_soh=%d, soh_new=%d\n",
		     cap_m, cap_s, soh_m, soh_s, *soh);
}

static void strategy_fg_get_soh_new(struct strategy_fg *info, int *soh)
{
	int val = 0;

	if (info->fg_type == FG_TYPE_PARALLEL) {
		strateg_fg_ops_get_parallel_soh_new(soh);
	} else if (info->fg_type == FG_TYPE_SINGLE) {
		platform_fg_ops_get_ui_soh(FG_MASTER, &val);
		*soh = val;
	}
}

static int strateg_fg_ops_get_parallel_calc_rvalue(void)
{
	int rvalue_m, rvalue_s, rvalue;

	rvalue_m = platform_fg_ops_get_calc_rvalue(FG_MASTER);
	rvalue_s = platform_fg_ops_get_calc_rvalue(FG_SLAVE);
	rvalue = max(rvalue_m, rvalue_s);
	mca_log_info("rvalue=%d, master_rvalue=%d, slave_rvalue=%d\n", rvalue, rvalue_m, rvalue_s);

	return rvalue;
}

static int strategy_fg_get_calc_rvalue(struct strategy_fg *info)
{
	switch (info->fg_type) {
	case FG_TYPE_SINGLE:
		return platform_fg_ops_get_calc_rvalue(FG_MASTER);
	case FG_TYPE_PARALLEL:
		return strateg_fg_ops_get_parallel_calc_rvalue();
	case FG_TYPE_NONE:
		return 0;
	default:
		return -1;
	}
}

static void strategy_fg_check_battery_adapt_power(struct strategy_fg *info, int *match)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	int power_m = 0, power_s = 0, power, val;

	if (info->fake_bap_match >= 0) {
		val = info->fake_bap_match;
		*match = val;
		goto out;
	}

	platform_fg_ops_get_adapt_power(FG_MASTER, &power_m);
	power = power_m;
	if (info->fg_type) {
		platform_fg_ops_get_adapt_power(FG_SLAVE, &power_s);
		if (info->support_base_flip) {
			if (power_m == 55 && power_s == 15)
				power = 67;
		} else if (power_m != power_s) {
			power = -1;
		}
	}
	mca_log_info("check battery adapt_power: %d, read value %d\n", info->adapt_power, power);
	val = info->adapt_power == power;
	*match = val;
	if (hwid && hwid->platform_version == 6) {
		val = power == 90 || power == 100;
		*match = val;
	}
out:
	mca_log_info("%s: fake_bap_match: %d, match %d\n", __func__, info->fake_bap_match, val);
}

static ssize_t strategy_fg_sysfs_show(struct device *dev, struct device_attribute *attr,
				      char *buf)
{
	struct strategy_fg *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0, rate = 0, flag = 0;
	int auth = 0;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_fg_sysfs_field_tbl,
					  FG_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case FG_PROP_AUTHENTIC:
	case FG_PROP_SLAVE_AUTHENTIC:
		platform_fg_ops_get_authentic(attr_info->sysfs_attr_name == FG_PROP_AUTHENTIC ?
					      FG_MASTER : FG_SLAVE, &auth);
		return scnprintf(buf, PAGE_SIZE, "%x\n", auth);
	case FG_PROP_VERIFY_SLAVE_FLAG:
		return scnprintf(buf, PAGE_SIZE, "%x\n", info->verify_slave_flag);
	case FG_PROP_VERIFY_DIGEST:
		return platform_fg_ops_get_verify_digest(info->verify_slave_flag, buf);
	case FG_PROP_BATT_POWER_MATCH:
		strategy_fg_check_battery_adapt_power(info, &val);
		return scnprintf(buf, PAGE_SIZE, "%x\n", val);
	case FG_PROP_FAST_CHARGE:
		val = info->fastcharge;
		break;
	case FG_PROP_SOC_DECIMAL:
		strategy_fg_ops_get_soc_decimal(info, &val, &rate);
		break;
	case FG_PROP_SOC_DECIMAL_RATE:
		strategy_fg_ops_get_soc_decimal(info, &rate, &val);
		break;
	case FG_PROP_FAKE_SOC:
		val = info->fake_soc;
		break;
	case FG_PROP_FAKE_TEMP:
		val = info->fake_temp;
		break;
	case FG_PROP_BATTERY_NUM:
		val = info->fg_type == FG_TYPE_PARALLEL;
		break;
	case FG_PROP_UPDATE_PERIOD:
		val = info->update_period;
		break;
	case FG_PROP_PACK_VBAT:
		platform_class_buckchg_ops_get_pack_vbat(BUCK_MAIN, &val);
		break;
	case FG_PROP_DOD_COUNT:
		strategy_fg_get_dod_count(info, &val);
		break;
	case FG_PROP_ENABLE_ROLLBACK:
		val = info->enable_rollback;
		break;
	case FG_PROP_SOH_NEW:
		strategy_fg_get_soh_new(info, &val);
		break;
	case FG_PROP_MASTER_SELF_EQUAL_COUNT:
		val = info->self_equal_count[FG_MASTER];
		break;
	case FG_PROP_SLAVE_SELF_EQUAL_COUNT:
		val = info->self_equal_count[FG_SLAVE];
		break;
	case FG_PROP_SELF_EQUAL_MAX_COUNT:
		val = info->self_equal_max_count;
		break;
	case FG_PROP_PACK_TBAT:
		platform_class_buckchg_ops_get_pack_tbat(BUCK_MAIN, &val);
		break;
	case FG_PROP_RAW_SOC:
		val = info->batt.raw_soc;
		break;
	case FG_PROP_CALC_RVALUE:
		return scnprintf(buf, PAGE_SIZE, "%lu\n",
				 (unsigned long)strategy_fg_get_calc_rvalue(info));
	case FG_PROP_BATT_EMERG:
		val = info->batt_emerg_level;
		break;
	case FG_PROP_CLEAR_CYCLE:
		val = info->batt.cyclecount;
		break;
	case FG_PROP_CLEAR_CYCLE_FLAG:
		if (info->fg_type) {
			val = -1;
		} else {
			platform_fg_ops_get_clear_cycle_flag(FG_MASTER, &flag);
			val = flag;
		}
		break;
	case FG_PROP_I_AVER_GEAR:
		val = info->dod_cfg.i_aver_gear;
		break;
	case FG_PROP_SILOSS_GEAR:
		val = info->dod_cfg.siloss_gear;
		break;
	case FG_PROP_SOC_BOUNDARY:
		val = info->batt.soc_boundary;
		break;
	case FG_PROP_SOC_TRANSFER:
		val = info->batt.soc_transfer;
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t strategy_fg_sysfs_store(struct device *dev, struct device_attribute *attr,
				       const char *buf, size_t count)
{
	struct strategy_fg *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0, match = 0, ret;

	if (!info)
		return -1;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, strategy_fg_sysfs_field_tbl,
					  FG_SYSFS_ATTRS_SIZE);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case FG_PROP_AUTHENTIC:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_fg_ops_set_authentic(FG_MASTER, val);
		info->authentic = val;
		strategy_fg_check_battery_adapt_power(info, &match);
		if (val && info->fg_type == FG_TYPE_SINGLE && match)
			mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_BATT_AUTH_PASS,
					       NULL);
		break;
	case FG_PROP_SLAVE_AUTHENTIC:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		platform_fg_ops_set_authentic(FG_SLAVE, val);
		info->slave_authentic = val;
		strategy_fg_check_battery_adapt_power(info, &match);
		if (info->authentic && info->slave_authentic && match)
			mca_event_block_notify(MCA_EVENT_TYPE_CHARGER, MCA_EVENT_BATT_AUTH_PASS,
					       NULL);
		break;
	case FG_PROP_VERIFY_SLAVE_FLAG:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		info->verify_slave_flag = val;
		break;
	case FG_PROP_VERIFY_DIGEST:
		platform_fg_ops_set_verify_digest(info->verify_slave_flag, buf);
		break;
	case FG_PROP_BATT_POWER_MATCH:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		info->fake_bap_match = val;
		mca_log_info("set fake_bap_match: %d\n", val);
		break;
	case FG_PROP_FAKE_SOC:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		strategy_fg_set_fake_soc(info, val);
		break;
	case FG_PROP_FAKE_TEMP:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		strategy_fg_set_fake_temp(info, val);
		break;
	case FG_PROP_UPDATE_PERIOD:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set fg update period: %d\n", val);
		if (val != info->update_period) {
			info->update_period = val;
			cancel_delayed_work_sync(&info->monitor_work);
			mca_queue_delayed_work(&info->monitor_work, 0);
			mca_event_block_notify(MCA_EVENT_TYPE_BATT, MCA_EVENT_BATT_STATUS_CHANGED,
					       NULL);
		}
		break;
	case FG_PROP_DOD_COUNT:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set fake_dod_count: %d\n", val);
		info->fake_dod_count = val;
		break;
	case FG_PROP_ENABLE_ROLLBACK:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set enable_rollback: %d\n", val);
		info->enable_rollback = !!val;
		break;
	case FG_PROP_SELF_EQUAL_MAX_COUNT:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set self_equal_count_max: %d\n", val);
		info->self_equal_max_count = val;
		break;
	case FG_PROP_BATT_EMERG:
		mca_log_info("set batt_emerg_sn buff: %s, count: %d, len: %d\n", buf, (int)count,
			     (int)strlen(buf));
		if (strlen(buf) == BATT_SN_LEN) {
			memset(info->batt_emerg_sn, 0, sizeof(info->batt_emerg_sn));
			memcpy(info->batt_emerg_sn, buf, BATT_SN_LEN);
			info->batt_emerg_check = true;
			charger_partition_write_batt_emerg_sn(info->batt_emerg_sn);
			mca_strategy_check_batt_emerg(info);
		}
		break;
	case FG_PROP_SOC_BOUNDARY:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set soc_boundary: %d\n", val);
		info->batt.soc_boundary = val;
		break;
	case FG_PROP_SOC_TRANSFER:
		if (kstrtoint(buf, 10, &val))
			return -EINVAL;
		mca_log_err("set soc_transfer: %d\n", val);
		info->batt.soc_transfer = val;
		break;
	case FG_PROP_CLEAR_CYCLE:
		mca_log_info("set clear_cycle: %s, count: %d, len: %d, cyclecount: %d\n", buf,
			     (int)count, (int)strlen(buf), info->batt.cyclecount);
		if ((u32)info->batt.cyclecount > 9 || !sysfs_streq(buf, "clrcls")) {
			if (info->batt.cyclecount < 10)
				mca_log_err("invalid clear_cycle parameters\n");
			else
				mca_log_err("clear_cycle not allowed when cyclecount >= 10\n");
			return -EINVAL;
		}
		if (!info->support_clear_cycle) {
			mca_log_err("clear_cycle not supported for this project\n");
			return -ENOTSUPP;
		}
		if (info->fg_type) {
			mca_log_err("clear_cycle not supported for multi-battery\n");
			return -ENOTSUPP;
		}
		ret = platform_fg_ops_set_clear_cycle(FG_MASTER);
		if (ret < 0) {
			mca_log_err("clear cycle failed, ret=%d\n", ret);
			return ret;
		}
		strategy_fg_update_cycle(info);
		break;
	default:
		break;
	}

	return count;
}

static int strategy_fg_set_fake_soc(struct strategy_fg *info, int soc)
{
	mca_log_err("set fake_soc: %d\n", soc);
	if ((u32)(soc + 1) > 101)
		return 0;
	if (info->fake_soc != soc) {
		info->fake_soc = soc;
		cancel_delayed_work_sync(&info->monitor_work);
		mca_queue_delayed_work(&info->monitor_work, 0);
		mca_event_block_notify(MCA_EVENT_TYPE_BATT, MCA_EVENT_BATT_STATUS_CHANGED, NULL);
	}

	return 0;
}

static int strategy_fg_process_event(int event, int value, void *data)
{
	struct strategy_fg *info = data;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d", event, value);
	switch (event) {
	case FG_EV_USB_CONNECT:
	case FG_EV_WLS_CONNECT:
		if (event == FG_EV_USB_CONNECT) {
			info->usb_online = true;
			info->power_present = true;
			info->once_lossless_recharge = 1;
			if (info->support_pmic_vacc) {
				info->vacc_mode = VACC_MODE_START;
				info->vacc2_done = false;
				info->vacc.calculating = true;
				info->vacc_value = 0;
				queue_delayed_work(system_wq, &info->calculate_vacc_work, 500);
				queue_delayed_work(system_wq, &info->calculate_vacc2_work, 500);
			}
		} else {
			info->power_present = true;
			info->wls_online = true;
			info->once_lossless_recharge = 1;
			if (info->support_pmic_vacc) {
				info->vacc2_done = false;
				queue_delayed_work(system_wq, &info->calculate_vacc2_work, 500);
			}
		}

		info->plugin_time = ktime_get_coarse_boottime() / NSEC_PER_SEC;
		if (info->is_eu_model && info->ui_soc <= 99) {
			mca_vote(info->chg_en_votable, "term_recharge", false, 0);
			info->charging_done = false;
			mca_log_info("usb connect clear charging_done\n");
		}
		mca_mod_delayed_work(&info->monitor_work, 250);
		cancel_delayed_work_sync(&info->delay_reset_full_flag_work);
		mca_log_info("plugin keep_full_flag: %d, plugin_time: %lld\n", info->keep_full_flag,
			     info->plugin_time);
		if (info->support_dod_vcutoff_v2 && !info->dod_cfg.init_update_siloss)
			cancel_delayed_work_sync(&info->update_vcoutoff_v2_work);
		if (info->support_dtpt)
			queue_delayed_work(system_wq, &info->dtpt_monitor_work, 1250);
		queue_delayed_work(system_wq, &info->batt_overvoltage_dfx_work, 250);
		if (info->support_battery_safe_v1) {
			info->li_plating.stopped = false;
			cancel_delayed_work_sync(&info->isc_detect_2_work);
			stop_isc_detect_2_work(&info->isc2);
		}
		break;
	case FG_EV_USB_DISCONNECT:
	case FG_EV_WLS_DISCONNECT:
		if (event == FG_EV_WLS_DISCONNECT) {
			info->wls_online = false;
			if (info->usb_online) {
				mca_log_info("wireless disocnnect usb present goto end\n");
				break;
			}
		} else {
			info->usb_online = false;
		}

		info->power_present = info->wls_online;
		if (!info->power_present) {
			info->recharge_rest_time = 0;
			info->recharge_once = false;
			info->recharge_once_eu = false;
			info->unplug_time = ktime_get_coarse_boottime() / NSEC_PER_SEC;
			cancel_delayed_work_sync(&info->soc_not_full_dfx_work);
			cancel_delayed_work_sync(&info->batt_overvoltage_dfx_work);
			memset(&info->ov, 0, sizeof(info->ov));
		}

		if (info->support_pmic_vacc) {
			if (event == FG_EV_USB_DISCONNECT) {
				info->vacc_mode = VACC_MODE_NONE;
				info->vacc2_done = false;
				info->vacc.calculating = false;
				info->vacc2.calculating = false;
				cancel_delayed_work_sync(&info->calculate_vacc2_work);
				cancel_delayed_work_sync(&info->calculate_vacc_work);
				strategy_calculate_vacc_reset_params(info);
			} else {
				info->vacc2_done = false;
				info->vacc2.calculating = false;
				cancel_delayed_work_sync(&info->calculate_vacc2_work);
			}
			memset(&info->vacc2, 0, sizeof(info->vacc2));
		}

		if (info->is_eu_model) {
			if (info->ui_soc <= 99) {
				mca_vote(info->chg_en_votable, "term_recharge", false, 0);
				info->charging_done = false;
				mca_log_info("usb disonnect clear charging_done\n");
			}
		} else {
			mca_vote(info->chg_en_votable, "term_recharge", false, 0);
			info->charging_done = false;
		}

		mca_vote(info->term_curr_votable, "calibration", false, 0);
		mca_vote(info->term_curr_votable, "para_term", false, 0);
		mca_vote_override(info->term_volt_votable, "para_term", false, 0);
		mca_vote(info->buck_fcc_votable, "losslessRec", false, 0);
		mca_vote(info->flip_fcc_votable, "losslessRec", false, 0);
		info->smooth_full = false;
		info->recharging = false;
		info->lossless_recharge = false;
		info->soc_not_full_count = 0;
		info->force_full_pending = false;
		info->soft_term_pending = false;
		info->last_para_term = 0;
		mca_log_info("plugout keep_full_flag = %d\n", info->keep_full_flag);
		if (info->keep_full_flag)
			queue_delayed_work(system_wq, &info->delay_reset_full_flag_work, 15000);
		if (info->support_dtpt)
			cancel_delayed_work_sync(&info->dtpt_monitor_work);
		if (info->support_dod_vcutoff_v2)
			queue_delayed_work(system_wq, &info->update_vcoutoff_v2_work, 750);
		if (info->fg_type) {
			info->co_set[FG_MASTER] = false;
			info->co_set[FG_SLAVE] = false;
			info->soc_delt_saved = false;
			info->first_termination = false;
			info->co_reset = false;
		}
		info->xmpps_initialtime = 0;
		info->slow_charger_reported = false;
		info->apd_max_power = 0;
		if (info->support_battery_safe_v1) {
			cancel_delayed_work_sync(&info->isc_detect_work);
			stop_isc_detect_work(&info->isc1);
			info->isc2.done_cnt = 0;
			cancel_delayed_work_sync(&info->li_plating_work);
			stop_li_plating_detect_work(&info->li_plating);
		}
		break;
	case FG_EV_CHARGER_TYPE:
		info->charger_type = value;
		break;
	case FG_EV_PD_VERIFY:
		info->apd_update = true;
		break;
	case FG_EV_BATT_EMERG:
		memset(info->batt_emerg_sn, 0, sizeof(info->batt_emerg_sn));
		charger_partition_read_batt_emerg_sn(info->batt_emerg_sn);
		mca_log_info("read batt_emerg_sn: %s, len: %d\n", info->batt_emerg_sn,
			     (int)strlen(info->batt_emerg_sn));
		if (strlen(info->batt_emerg_sn) == BATT_SN_LEN) {
			info->batt_emerg_check = true;
			mca_strategy_check_batt_emerg(info);
		}
		break;
	case FG_EV_STARTUP_SHUTDOWN:
		queue_delayed_work(system_wq, &info->startup_shutdown_work, 0);
		break;
	case FG_EV_EU_MODEL:
		if (info->is_eu_model == value)
			break;
		info->boot_update = true;
		info->is_eu_model = value;
		mca_mod_delayed_work(&info->monitor_work, 250);
		mca_log_info("is_eu_model[%d] update soc\n", info->is_eu_model);
		break;
	case FG_EV_FG_ERROR:
		info->fg_error = true;
		fg_update_status(info, true);
		break;
	case FG_EV_FAKE_SOC_1:
	case FG_EV_FAKE_SOC_2:
		strategy_fg_set_fake_soc(info, value ? 55 : -1);
		strategy_fg_set_fake_temp(info, value ? 500 : FAKE_TEMP_NONE);
		break;
	case FG_EV_FAKE_TEMP:
		strategy_fg_set_fake_temp(info, value ? 250 : FAKE_TEMP_NONE);
		break;
	default:
		break;
	}

	return 0;
}

static void delay_reset_full_flag_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						delay_reset_full_flag_work.work);

	if (info && info->fg_init_ok)
		info->keep_full_flag = false;
}

static void strategy_fg_init_voter(struct strategy_fg *info)
{
	info->voter_ok = false;
	info->chg_en_votable = mca_find_votable("chg_enable");
	if (!info->chg_en_votable)
		return;
	info->term_volt_votable = mca_find_votable("term_volt");
	if (!info->term_volt_votable)
		return;
	info->term_curr_votable = mca_find_votable("term_curr");
	if (!info->term_curr_votable)
		return;
	info->buck_fcc_votable = mca_find_votable("buck_charge_curr");
	if (!info->buck_fcc_votable)
		return;
	info->input_suspend_votable = mca_find_votable("input_suspend");
	if (!info->input_suspend_votable)
		return;
	info->flip_fcc_votable = mca_find_votable("flip_charge_curr");
	if (!info->flip_fcc_votable)
		return;
	info->voter_ok = true;
}

static void strategy_fg_dtpt_monitor_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						dtpt_monitor_work.work);
	static int last_dtpt_status;
	static int last_isc_alert;
	int isc_m = 0, isc_s = 0, soa_m = 0, soa_s = 0, dtpt_status;

	platform_fg_ops_get_isc_alert_level(FG_MASTER, &isc_m);
	platform_fg_ops_get_soa_alert_level(FG_MASTER, &soa_m);
	if (info->fg_type) {
		platform_fg_ops_get_isc_alert_level(FG_SLAVE, &isc_s);
		platform_fg_ops_get_soa_alert_level(FG_SLAVE, &soa_s);
	}
	isc_m = max(isc_m, isc_s);
	soa_m = max(soa_m, soa_s);
	mca_log_info("isc_alert = %d, soa_alert = %d\n", isc_m, soa_m);

	if (isc_m != last_isc_alert) {
		switch (isc_m) {
		case 0:
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_ISC_ALERT_1);
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_ISC_ALERT_2);
			mca_charge_mievent_set_state(MIEVENT_STATE_END, MIEVENT_ISC_ALERT_3);
			break;
		case 1:
			mca_charge_mievent_report(MIEVENT_ISC_ALERT_1, &isc_m, 1);
			break;
		case 2:
			mca_charge_mievent_report(MIEVENT_ISC_ALERT_2, &isc_m, 1);
			break;
		case 3:
			mca_charge_mievent_report(MIEVENT_ISC_ALERT_3, &isc_m, 1);
			break;
		default:
			break;
		}
		last_isc_alert = isc_m;
	}

	dtpt_status = isc_m == 3 || soa_m;
	if (last_dtpt_status != dtpt_status) {
		last_dtpt_status = dtpt_status;
		mca_event_block_notify(MCA_EVENT_TYPE_BATT_INFO, MCA_EVENT_DTPT_STATUS,
				       &dtpt_status);
	}

	queue_delayed_work(system_wq, &info->dtpt_monitor_work, 1250);
}

static void strategy_fl4p0_calibration_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						fl4p0_calibration_work.work);
	int supplement = 0, charge = 0;

	if (info->charging_done)
		return;

	platform_fg_ops_get_real_supplement_energy(FG_MASTER, &supplement);
	platform_fg_ops_get_calibration_charge_energy(FG_MASTER, &charge);
	mca_log_info("supplement_energy = %d, charge_energy = %d", supplement, charge);
	if (supplement == FL4P0_ENERGY_DONE || supplement >= charge ||
	    info->batt.temp < info->fl4p0_cal_temp - 50 ||
	    info->batt.temp > info->fl4p0_cal_temp + 50) {
		mca_log_info("ok to calibration iterm");
		strategy_class_fg_ops_set_charging_done(1);
	} else {
		queue_delayed_work(system_wq, &info->fl4p0_calibration_work, 1250);
	}
}

static void strategy_force_report_full_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						force_report_full_work.work);
	static int count;

	if (!info->power_present || !info->fastcharge || info->charging_done) {
		count = 0;
		return;
	}

	if (info->batt.rsoc == 100) {
		count = 0;
		mca_log_info("fg check report full ok");
		return;
	}

	platform_fg_ops_set_force_report_full(FG_MASTER);
	mca_log_info("fg not report full, send force_report_full cmd again...");
	if (++count < 2)
		queue_delayed_work(system_wq, &info->force_report_full_work, 2000);
	else
		count = 0;
}

static void strategy_fg_fill_abnormal_params(struct strategy_fg *info,
					     struct fg_abnormal_count *cnt, int *params)
{
	params[0] = cnt->count;
	params[1] = cnt->data[0];
	params[2] = cnt->hcount;
	params[3] = cnt->hdata[0];
	params[4] = info->ui_soc;
	params[5] = info->batt.volt;
	params[6] = info->batt.temp;
	params[7] = cnt->data[1];
	params[8] = cnt->data[2];
	params[9] = cnt->data[3];
	params[10] = cnt->hdata[1];
	params[11] = cnt->hdata[2];
	params[12] = cnt->hdata[3];
}

static void strategy_batt_abnormal_dfx_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						batt_abnormal_dfx_work.work);
	struct fg_batt_abnormal_info ab = { 0 };
	int last_ocd = 0, last_hocd = 0, last_cuv = 0, last_hcuv = 0, last_hscd = 0;
	int params[13] = { 0 };

	platform_fg_ops_get_batt_abnormal_info(FG_MASTER, &ab);
	charger_partition_read_ocd_count(&last_ocd, &last_hocd);
	charger_partition_read_cuv_count(&last_cuv, &last_hcuv);
	charger_partition_read_hscd_count(&last_hscd);
	mca_log_info("last_ocd_count:%d, last_hocd_count:%d, last_cuv_count:%d, last_hcuv_count:%d, last_hscd_count:%d\n",
		     last_ocd, last_hocd, last_cuv, last_hcuv, last_hscd);
	mca_log_info("ocd_count:%d, hocd_count:%d, cuv_count:%d, hcuv_count:%d, hscd_count:%d\n",
		     ab.ocd.count, ab.ocd.hcount, ab.cuv.count, ab.cuv.hcount, ab.hscd[0]);

	if (last_ocd != ab.ocd.count || last_hocd != ab.ocd.hcount) {
		strategy_fg_fill_abnormal_params(info, &ab.ocd, params);
		mca_charge_mievent_report(MIEVENT_BATT_OCD, params, 13);
		charger_partition_write_ocd_count(ab.ocd.count, ab.ocd.hcount);
	}

	if (last_cuv != ab.cuv.count || last_hcuv != ab.cuv.hcount) {
		strategy_fg_fill_abnormal_params(info, &ab.cuv, params);
		mca_charge_mievent_report(MIEVENT_BATT_CUV, params, 13);
		charger_partition_write_cuv_count(ab.cuv.count, ab.cuv.hcount);
	}

	if (last_hscd != ab.hscd[0]) {
		memcpy(params, ab.hscd, sizeof(ab.hscd));
		mca_charge_mievent_report(MIEVENT_BATT_HSCD, params, 5);
		charger_partition_write_hcsd_count(ab.hscd[0]);
	}
}

static void strategy_calculate_vacc_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						calculate_vacc_work.work);
	static int vbat_check_cnt;
	int jeita_fv, iterm, usb_type = 0, chg_status = 0, delay_ms = 1000, delta, val, ret;

	jeita_fv = mca_get_client_vote(info->term_volt_votable, "jeita");
	iterm = mca_get_effective_result(info->term_curr_votable);
	if (!info->vacc.calculating)
		goto fail;

	mca_strategy_func_get_status(STRATEGY_BUCKCHG, BUCK_STATUS_CHG_TYPE, &usb_type);
	if ((u32)(usb_type - 10) >= 3) {
		mca_log_err("usb type:%d not support\n", usb_type);
		goto fail;
	}

	ret = platform_fg_ops_set_fastcharge(FG_MASTER, false);
	if (info->fg_type)
		ret |= platform_fg_ops_set_fastcharge(FG_SLAVE, false);
	if (ret < 0) {
		mca_log_err("set fastcharge false fail\n");
		goto fail;
	}

	if (mca_strategy_update_fg_info(info)) {
		mca_log_err("get batt info fail\n");
		goto fail;
	}

	if (!info->vacc.started) {
		if (info->batt.volt >= jeita_fv - 10) {
			info->vacc_value = 0;
			mca_log_err("no need to calculate vacc\n");
			goto done;
		}

		mca_vote_override(info->input_suspend_votable, "cal_vacc", true, 1);
		mca_log_info("batt_voltage:%d, vbat_check_cnt:%d\n", info->batt.volt,
			     vbat_check_cnt);
		if (info->batt.volt < info->pmic_vacc_vol_hys_l) {
			if (info->vacc_mode == VACC_MODE_WAIT)
				info->vacc_mode = VACC_MODE_NONE;
			else if (info->vacc_mode == VACC_MODE_START)
				info->vacc_mode = VACC_MODE_WAIT;
			goto done;
		}

		if (++vbat_check_cnt >= 4) {
			vbat_check_cnt = 0;
			platform_class_buckchg_ops_get_hw_rechg_threshold(BUCK_MAIN,
									  &info->hw_rechg_thr);
			info->vacc.started = 1;
			info->vacc.temp_fv = info->batt.volt - 20;
			platform_class_buckchg_ops_set_hw_rechg_threshold(BUCK_MAIN,
									  info->batt.volt - 100);
			platform_class_buckchg_ops_set_usb_aicl_start_at_max(BUCK_MAIN, true);
			mca_vote_override(info->term_volt_votable, "cal_vacc", true,
					  info->vacc.temp_fv);
			mca_vote_override(info->input_suspend_votable, "cal_vacc", false, 0);
			platform_class_buckchg_ops_set_restart_aicl(BUCK_MAIN, true);
		}
		goto requeue;
	}

	platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &chg_status);
	mca_log_info("chgr_status:%d, vbat:%d, ibat:%d\n", chg_status, info->batt.volt,
		     info->batt.curr);
	if ((u32)(chg_status - PMIC_STS_TERMINATION) <= 2) {
		mca_log_info("pmic term:times:%d, increase fv\n", info->vacc.count_term);
		info->vacc.idx = 0;
		strategy_calculate_vacc_increase_fv(info);
	} else if ((u32)(chg_status - PMIC_STS_FAST) <= 1) {
		if (-info->batt.curr / 1000 <= iterm) {
			mca_log_err("ibat abnormal, re-input_suspend & increase fv\n");
			strategy_calculate_vacc_increase_fv(info);
			goto requeue;
		}
		if (!info->vacc.cc_cv_seen) {
			mca_log_info("first cc or cv, after 3s continue\n");
			info->vacc.cc_cv_seen = 1;
			delay_ms = 3000;
			goto requeue;
		}
		if (chg_status == PMIC_STS_FAST) {
			strategy_calculate_vacc_reduce_fv(info);
			delay_ms = 3000;
			goto requeue;
		}
		mca_log_info("delta fv(temp_fv - vbat) = %d\n",
			     info->vacc.temp_fv - info->batt.volt);
		delta = info->vacc.temp_fv - info->batt.volt;
		if (delta >= info->pmic_vacc_hys_h)
			val = info->pmic_vacc_hys_h;
		else
			val = max(delta, info->pmic_vacc_hys_l);
		info->vacc.temp[info->vacc.idx] = val;
		mca_log_info("vacc_temp[%d] = %d\n", info->vacc.idx,
			     info->vacc.temp[info->vacc.idx]);
		info->vacc.idx++;
	}

	if (info->vacc.idx >= VACC_SAMPLE_NUM) {
		info->vacc_value = min3(info->vacc.temp[0], info->vacc.temp[1], info->vacc.temp[2]);
		mca_log_info("vacc calculate success, value:%d\n", info->vacc_value);
		info->vacc_mode = VACC_MODE_NONE;
		goto done;
	}

requeue:
	if (info->vacc.count_term >= 15) {
		mca_log_err("vacc calculate fail, count_term:%d\n", info->vacc.count_term);
		if (info->vacc_mode == VACC_MODE_START)
			info->vacc_mode = VACC_MODE_WAIT;
		else if (info->vacc_mode == VACC_MODE_WAIT)
			info->vacc_mode = VACC_MODE_NONE;
		goto fail;
	}
	queue_delayed_work(system_wq, &info->calculate_vacc_work, msecs_to_jiffies(delay_ms));
	if (info->vacc.calculating)
		return;
	goto reset;

fail:
	info->vacc_value = 0;
done:
	vbat_check_cnt = 0;
reset:
	strategy_calculate_vacc_reset_params(info);
}

static void strategy_calculate_vacc2_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						calculate_vacc2_work.work);
	int vterm, chg_status = 0, delta, val, n;

	vterm = mca_get_effective_result(info->term_volt_votable);
	if (info->vacc2_done) {
		mca_log_err("vacc2 calculate done, exit\n");
		goto clear;
	}

	if (info->vacc.calculating) {
		mca_log_info("vacc is calculating, continue\n");
		goto requeue_5s;
	}

	platform_class_buckchg_ops_get_chg_status(BUCK_MAIN, &chg_status);
	if (chg_status != PMIC_STS_TAPER) {
		mca_log_info("chgr_status:%d, not in taper, clear all params, continue\n",
			     chg_status);
		memset(&info->vacc2, 0, sizeof(info->vacc2));
		goto requeue_5s;
	}

	info->vacc2.calculating = true;
	if (!info->vacc2.first) {
		mca_log_info("first cv, after 3s continue\n");
		info->vacc2.first = 1;
		queue_delayed_work(system_wq, &info->calculate_vacc2_work, msecs_to_jiffies(3000));
		return;
	}

	if (mca_strategy_update_fg_info(info)) {
		mca_log_err("get batt info fail\n");
		goto clear;
	}

	platform_class_buckchg_ops_get_term_volt(BUCK_MAIN, &vterm);
	delta = vterm - info->batt.volt;
	n = info->vacc2.count;
	if (delta >= info->pmic_vacc_hys_h)
		val = info->pmic_vacc_hys_h;
	else
		val = max(delta, info->pmic_vacc_hys_l);
	info->vacc2.count = n + 1;
	info->vacc2.temp[n] = val;
	mca_log_info("vterm:%d, vbat:%d, vacc2_temp[%d] = %d\n", vterm, info->batt.volt, n + 1,
		     info->vacc2.temp[n]);
	if (info->vacc2.count < VACC_SAMPLE_NUM) {
		queue_delayed_work(system_wq, &info->calculate_vacc2_work, msecs_to_jiffies(1000));
		return;
	}

	val = min3(info->vacc2.temp[0], info->vacc2.temp[1], info->vacc2.temp[2]);
	info->vacc_value = max(info->vacc_value, val);
	mca_log_info("vacc2 calculate success, vacc2_value:%d, final vacc_value:%d\n", val,
		     info->vacc_value);
	mca_rerun_election(info->term_volt_votable);
	info->vacc2_done = true;

clear:
	memset(&info->vacc2, 0, sizeof(info->vacc2));
	return;

requeue_5s:
	queue_delayed_work(system_wq, &info->calculate_vacc2_work, msecs_to_jiffies(5000));
}

static int strategy_fg_panel_notifier_cb(struct notifier_block *nb, unsigned long event,
					 void *data)
{
	struct strategy_fg *info = container_of(nb, struct strategy_fg, panel_nb);
	int screen_on;

	if (event != MCA_EVENT_PANEL_STATE)
		return 0;

	screen_on = *(int *)data;
	info->screen_on = screen_on;
	if (info->support_battery_safe_v1 && info->isc2.running && screen_on)
		info->isc2.need_stop = true;

	return 0;
}

static int strategy_fg_thermal_notifier_cb(struct notifier_block *nb, unsigned long event,
					   void *data)
{
	struct strategy_fg *info = container_of(nb, struct strategy_fg, thermal_nb);

	if (event == MCA_EVENT_BOARD_TEMP)
		info->board_temp = *(int *)data / 100;

	return 0;
}

static int strategy_fg_ops_get_rsoc(void *data, int *rsoc)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;

	switch (info->fg_type) {
	case FG_TYPE_SINGLE:
		return platform_fg_ops_get_rsoc(FG_MASTER, rsoc);
	case FG_TYPE_PARALLEL:
		return strategy_fg_get_parallel_rsoc(info, rsoc);
	case FG_TYPE_NONE:
		return 0;
	default:
		return -1;
	}
}

static int strategy_fg_ops_get_soc(void *data)
{
	struct strategy_fg *info = data;

	if (!info)
		return 15;
	if (info->fake_soc != -1)
		return info->fake_soc;
	if (!info->fg_init_ok)
		return 15;
	return info->ui_soc;
}

static int strategy_fg_ops_get_temp(void *data, int *temp)
{
	struct strategy_fg *info = data;

	*temp = (info && info->fg_init_ok) ? info->batt.temp : 250;
	return 0;
}

static int strategy_fg_ops_get_thermal_temp(void *data, int *temp)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		*temp = 250;
	else if (info->support_pnc)
		*temp = info->batt.original_temp;
	else
		*temp = info->batt.temp;
	return 0;
}

static int strategy_fg_ops_get_curr(void *data, int *curr)
{
	struct strategy_fg *info = data;
	int ret;

	if (!info || !info->fg_init_ok) {
		*curr = -500000;
		return 0;
	}

	switch (info->fg_type) {
	case FG_TYPE_SINGLE:
		return platform_fg_ops_get_curr(FG_MASTER, curr);
	case FG_TYPE_PARALLEL:
		ret = platform_fg_ops_get_curr(FG_SLAVE, &info->par[PAR_SLAVE].curr);
		ret |= platform_fg_ops_get_curr(FG_MASTER, &info->par[PAR_MASTER].curr);
		if (ret)
			return -1;
		*curr = info->par[PAR_MASTER].curr + info->par[PAR_SLAVE].curr;
		return 0;
	case FG_TYPE_NONE:
		return 0;
	default:
		return -1;
	}
}

static int strategy_fg_ops_get_volt(void *data, int *volt)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok) {
		*volt = 3700;
		return 0;
	}

	if (info->fg_type == FG_TYPE_PARALLEL) {
		platform_fg_ops_get_volt(FG_MASTER, &info->par[PAR_MASTER].volt);
		if (!platform_fg_ops_get_volt(FG_SLAVE, &info->par[PAR_SLAVE].volt))
			info->par[PAR_TOTAL].volt = max(info->par[PAR_MASTER].volt,
							info->par[PAR_SLAVE].volt);
	} else if (info->fg_type == FG_TYPE_SINGLE) {
		platform_fg_ops_get_volt(FG_MASTER, &info->batt.volt);
	}
	*volt = info->batt.volt;
	return 0;
}

#define STRATEGY_FG_OPS_GET(_name, _field)				\
static int strategy_fg_ops_get_##_name(void *data, int *val)		\
{									\
	struct strategy_fg *info = data;				\
									\
	if (!info || !info->fg_init_ok)					\
		return -1;						\
	*val = info->_field;						\
	return 0;							\
}

STRATEGY_FG_OPS_GET(cycle, batt.cyclecount)
STRATEGY_FG_OPS_GET(rm, batt.rm)

static int strategy_fg_ops_get_comp_rm(void *data, int *rm)
{
	struct strategy_fg *info = data;
	int fcc;

	if (!info || !info->fg_init_ok)
		return -1;

	fcc = info->dc;
	strategy_fg_ops_get_comp_fcc(info, &fcc);
	*rm = 1000 * (fcc / 1000 * info->batt.raw_soc / 10000);
	return 0;
}

static int strategy_fg_get_volt_mean(void *data, int *volt)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;
	*volt = info->batt.volt_mean;
	return 0;
}

static int strategy_fg_ops_get_soc_decimal(void *data, int *soc_decimal, int *rate)
{
	struct strategy_fg *info = data;
	int i, r = 10;

	if (!info)
		return -1;

	*rate = r;
	for (i = info->soc_decimal_len - 1; i >= 0 && i < SOC_DECIMAL_MAX; i--) {
		if (info->ui_soc > info->soc_decimal[i].soc) {
			r = info->soc_decimal[i].rate;
			*rate = r;
			break;
		}
	}
	*soc_decimal = (100 - r) * info->real_soc_decimal / 100 - 1;
	return 0;
}

static int strategy_fg_ops_get_real_soc_decimal(void *data)
{
	struct strategy_fg *info = data;

	if (!info)
		return -1;
	return info->real_soc_decimal;
}

static int strategy_fg_ops_get_charging_done(void *data, bool *done)
{
	struct strategy_fg *info = data;

	if (!info || !done || !info->fg_init_ok)
		return -1;
	*done = info->charging_done;
	return 0;
}

static int strategy_fg_ops_set_charging_done(void *data, bool done)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;

	mca_log_info("set charging_done: %d\n", done);
	if (!done) {
		info->charging_done = false;
		info->smooth_full = false;
		info->soc_not_full_count = 0;
		return 0;
	}

	mca_vote(info->chg_en_votable, "term_recharge", true, 0);
	info->charging_done = true;
	info->recharging = false;
	info->lossless_recharge = false;
	info->force_full_pending = false;
	info->soft_term_pending = false;
	info->fl4p0_cal_done = false;
	info->capa_comp_refresh = 1;
	info->charging_done_time = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	if (info->is_eu_model) {
		if (info->batt.rsoc > 99) {
			info->smooth_full = false;
			info->ui_soc = fg_ui_soc_smooth(info, true);
			strategy_fg_report_battery_status_changed(info);
			mca_log_info("charging_done stop en_smooth_full\n");
		} else if (info->recharge_once_eu) {
			info->smooth_full = true;
			mca_log_info("charging_done start en_smooth_full\n");
		} else {
			info->recharge_once = true;
			info->recharge_once_eu = true;
			mca_log_info("need recharge once, rsoc: %d\n", info->batt.rsoc);
		}
		info->keep_full_flag = false;
	} else {
		if (info->support_normal_early_done_rechg && !info->fastcharge &&
		    info->batt.rsoc > info->early_done_rechg_rsoc_min &&
		    info->batt.rsoc < info->early_done_rechg_rsoc_max && !info->recharge_once_eu) {
			info->recharge_rest_time = info->early_done_rechg_rest_time;
			info->recharge_once = true;
			info->recharge_once_eu = true;
			mca_log_info("normal early done need recharge once, rsoc: %d, rest_time: %d\n",
				     info->batt.rsoc, info->recharge_rest_time);
		}
		info->keep_full_flag = true;
	}

	if (info->fg_type)
		strategy_fg_reset_co_to_default(info);

	if (info->ui_soc != 100) {
		info->soc_not_full_count = 0;
		cancel_delayed_work_sync(&info->soc_not_full_dfx_work);
		queue_delayed_work(system_wq, &info->soc_not_full_dfx_work, 2500);
	}

	if (info->support_battery_safe_v1) {
		if (!info->isc1.running) {
			info->isc1.running = true;
			mca_log_info("charging_done start isc_detect_work");
			queue_delayed_work(system_wq, &info->isc_detect_work, 300000);
		}
		if (info->li_plating.running) {
			info->li_plating.full_count++;
			mca_log_info("li_plating_det full_count:%d\n", info->li_plating.full_count);
		}
		if (info->charging_done_time - info->plugin_time < 60) {
			cancel_delayed_work_sync(&info->li_plating_work);
			stop_li_plating_detect_work(&info->li_plating);
			mca_log_info("li_plating_det charge time too low, stop work");
		}
	}

	return 0;
}

static int strategy_fg_ops_get_model_name(void *data, const char **name)
{
	struct strategy_fg *info = data;
	struct mca_hwid *hwid = mca_get_hwid_info();

	if (!info || !info->fg_init_ok)
		return -1;

	if (hwid->country_version == HWID_COUNTRY_GL)
		*name = info->model_name_global;
	else if (hwid->country_version == HWID_COUNTRY_IN)
		*name = info->model_name_in;
	else
		*name = info->model_name;
	return 0;
}

static int strategy_fg_ops_set_fastcharge(void *data, bool en)
{
	struct strategy_fg *info = data;
	int ret;

	if (!info || !info->fg_init_ok)
		return -1;

	info->fastcharge_req = en;
	if (info->support_pmic_vacc && info->vacc.calculating) {
		mca_log_info("vacc calculating, set fastcharge: %d => false\n", en);
		en = false;
	}

	ret = platform_fg_ops_set_fastcharge(FG_MASTER, en);
	if (info->fg_type)
		ret |= platform_fg_ops_set_fastcharge(FG_SLAVE, en);
	return ret;
}

static int strategy_fg_ops_get_fastcharge(void *data)
{
	struct strategy_fg *info = data;
	int fc_m = 0, fc_s = 0;

	if (!info || !info->fg_init_ok)
		return 0;

	if (info->support_pmic_vacc && info->vacc.calculating) {
		mca_log_info("vacc calculating, fastcharge status: 0\n");
		return 0;
	}

	if (info->monitor_interval == 1000)
		return info->fastcharge;

	platform_fg_ops_get_fastcharge(FG_MASTER, &fc_m);
	if (!info->fg_type)
		return fc_m;
	platform_fg_ops_get_fastcharge(FG_SLAVE, &fc_s);
	return fc_m && fc_s;
}

static int strategy_fg_ops_get_authentic(void *data, bool *auth)
{
	struct strategy_fg *info = data;
	int auth_m = 1, auth_s = 1;
	int ret;

	if (!info || !info->fg_init_ok)
		return -1;

	ret = platform_fg_ops_get_authentic(FG_MASTER, &auth_m);
	if (info->fg_type)
		ret |= platform_fg_ops_get_authentic(FG_SLAVE, &auth_s);
	if (!ret)
		*auth = auth_m && auth_s;
	return ret;
}

STRATEGY_FG_OPS_GET(dc, dc)
STRATEGY_FG_OPS_GET(fcc, batt.fcc)

static int strategy_fg_calc_dynamic_capa_comp(struct strategy_fg *info)
{
	static u32 random_num;
	int soh = 100, fcc_delta, comp = 0;

	platform_fg_ops_get_ui_soh(FG_MASTER, &soh);
	fcc_delta = info->dc / 1000 * soh / 100 - info->batt.fcc / 1000;
	if (info->capa_comp_refresh) {
		random_num = fcc_delta % 50 > 0 ? get_random_u32_below(fcc_delta % 50) : 0;
		info->capa_comp_refresh = 0;
	}
	if (fcc_delta > 150 && random_num <= 50)
		comp = 1000 * (random_num + 50 * ((u32)fcc_delta / 50)) - 50000;
	mca_log_info("comp %d, fcc_delta %d, random_num %d", comp, fcc_delta, random_num);

	return comp;
}

static int strategy_fg_ops_get_comp_fcc(void *data, int *fcc)
{
	struct strategy_fg *info = data;
	int val;

	if (!info || !info->fg_init_ok)
		return -1;

	if (info->support_dynamic_capacity_comp)
		val = info->batt.fcc + strategy_fg_calc_dynamic_capa_comp(info);
	else
		val = info->capacity_comp + info->batt.fcc;
	*fcc = min(val, info->dc);
	return 0;
}

STRATEGY_FG_OPS_GET(health, health)
STRATEGY_FG_OPS_GET(soh, batt.soh)

static int strategy_fg_ops_get_first_termiation(void *data, int *val)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;
	*val = info->first_termination;
	return 0;
}

static int strategy_fg_ops_get_pack_vendor_id(void *data, int *val)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;
	platform_fg_ops_get_pack_vendor(FG_MASTER, val);
	return 0;
}

static int strategy_fg_ops_get_is_support_fast_mode(void *data, bool *val)
{
	struct strategy_fg *info = data;

	if (!info || !info->fg_init_ok)
		return -1;
	*val = info->fast_mode_en;
	return 0;
}

STRATEGY_FG_OPS_GET(vacc, vacc_value)

static int strategy_fg_ops_is_vacc_ok(void *data)
{
	struct strategy_fg *info = data;

	return !info->vacc.calculating;
}

static int strategy_fg_ops_is_vacc2_ok(void *data)
{
	struct strategy_fg *info = data;

	return !info->vacc2.calculating;
}

static struct strategy_fg_ops g_strategy_fg_ops = {
	.is_init_ok = strategy_fg_ops_is_init_ok,
	.is_chip_ok = strategy_fg_ops_is_chip_ok,
	.dual_ops_is_chip_ok = strategy_fg_dual_ops_is_chip_ok,
	.is_vacc_ok = strategy_fg_ops_is_vacc_ok,
	.is_vacc2_ok = strategy_fg_ops_is_vacc2_ok,
	.get_rsoc = strategy_fg_ops_get_rsoc,
	.get_soc = strategy_fg_ops_get_soc,
	.get_temp = strategy_fg_ops_get_temp,
	.get_thermal_temp = strategy_fg_ops_get_thermal_temp,
	.get_curr = strategy_fg_ops_get_curr,
	.get_volt = strategy_fg_ops_get_volt,
	.get_cycle = strategy_fg_ops_get_cycle,
	.get_rm = strategy_fg_ops_get_rm,
	.get_comp_rm = strategy_fg_ops_get_comp_rm,
	.get_volt_mean = strategy_fg_get_volt_mean,
	.get_soc_decimal = strategy_fg_ops_get_soc_decimal,
	.get_real_soc_decimal = strategy_fg_ops_get_real_soc_decimal,
	.get_charging_done = strategy_fg_ops_get_charging_done,
	.set_charging_done = strategy_fg_ops_set_charging_done,
	.get_model_name = strategy_fg_ops_get_model_name,
	.set_fastcharge = strategy_fg_ops_set_fastcharge,
	.get_fastcharge = strategy_fg_ops_get_fastcharge,
	.get_authentic = strategy_fg_ops_get_authentic,
	.get_dc = strategy_fg_ops_get_dc,
	.get_fcc = strategy_fg_ops_get_fcc,
	.get_comp_fcc = strategy_fg_ops_get_comp_fcc,
	.get_health = strategy_fg_ops_get_health,
	.get_soh = strategy_fg_ops_get_soh,
	.get_first_termiation = strategy_fg_ops_get_first_termiation,
	.get_pack_vendor_id = strategy_fg_ops_get_pack_vendor_id,
	.get_is_support_fast_mode = strategy_fg_ops_get_is_support_fast_mode,
	.get_vacc = strategy_fg_ops_get_vacc,
};

static int strategy_fg_parse_extreme_cold_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid;
	u32 para[EXTREME_COLD_PARA_MAX * 3] = { 0 };
	int len = 0, i;

	hwid = mca_get_hwid_info();
	mca_parse_dts_u32(np, "support_extreme_cold", &info->support_extreme_cold, 0);
	mca_log_info("support_extreme_cold=%d\n", info->support_extreme_cold);
	if (!info->support_extreme_cold)
		return 0;

	if (hwid && hwid->country_version)
		len = mca_parse_dts_string_array(np, "extreme_cold_temp_compemsation_global", para,
						 EXTREME_COLD_PARA_MAX, 3);
	if (!hwid || !hwid->country_version || len <= 0) {
		mca_log_info("parse extreme_cold_temp_compemsation_global failed or cn_model\n");
		len = mca_parse_dts_string_array(np, "extreme_cold_temp_compemsation", para,
						 EXTREME_COLD_PARA_MAX, 3);
		if (len < 0) {
			mca_log_err("parse extreme_cold_temp_compemsation failed\n");
			return -1;
		}
	}

	info->extreme_cold_cnt = len / 3;
	for (i = 0; i < info->extreme_cold_cnt && i < EXTREME_COLD_PARA_MAX; i++) {
		info->extreme_cold[i].cycle = para[i * 3];
		info->extreme_cold[i].temp = para[i * 3 + 1];
		info->extreme_cold[i].comp = para[i * 3 + 2];
		mca_log_info("extreme_cold_para[%d]: %d, %d, %d\n", i, info->extreme_cold[i].cycle,
			     info->extreme_cold[i].temp, info->extreme_cold[i].comp);
	}

	return 0;
}

static int strategy_fg_parse_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid = mca_get_hwid_info();
	u32 soc_decimal[SOC_DECIMAL_MAX * 2] = { 0 };
	u32 comp[2] = { 0 };
	int ret, len, i;

	if (!np) {
		mca_log_err("No DT data Failing Probe\n");
		return -EINVAL;
	}

	ret = mca_parse_dts_u32(np, "report-full-rsoc", &info->report_full_rsoc, 9700);
	ret |= mca_parse_dts_u32(np, "soc-proportion", &info->soc_proportion, 97);
	ret |= mca_parse_dts_u32(np, "soc-proportion-c", &info->soc_proportion_c, 96);
	ret |= mca_parse_dts_u32(np, "fg_type", &info->fg_type, 0);
	ret |= mca_parse_dts_u32(np, "adapt_power", &info->adapt_power, 0);
	ret |= mca_parse_dts_u32(np, "support_dtpt", &info->support_dtpt, 0);
	mca_parse_dts_u32(np, "cool_threshold", &info->cool_threshold, 150);
	mca_parse_dts_u32(np, "force_full_hys", &info->force_full_hys, 150);
	mca_parse_dts_u32(np, "force_full_high_hys", &info->force_full_high_hys, 150);
	mca_parse_dts_u32(np, "fg_hightemp_vterm", &info->fg_hightemp_vterm, 4400);
	mca_parse_dts_u32(np, "vterm_delta", &info->vterm_delta, 30);
	mca_parse_dts_u32(np, "force_vterm_delta", &info->force_vterm_delta, 30);
	mca_parse_dts_u32(np, "support_batt_xvdd_dfx", &info->support_batt_xvdd_dfx, 0);
	mca_parse_dts_u32(np, "support-normal-early-done-rechg",
			  &info->support_normal_early_done_rechg, 0);
	if (info->support_normal_early_done_rechg) {
		ret = mca_parse_dts_u32_index(np, "normal-early-done-rechg-cfg", 0,
					      &info->early_done_rechg_rsoc_min);
		ret |= mca_parse_dts_u32_index(np, "normal-early-done-rechg-cfg", 1,
					       &info->early_done_rechg_rsoc_max);
		ret |= mca_parse_dts_u32_index(np, "normal-early-done-rechg-cfg", 2,
					       &info->early_done_rechg_rest_time);
		if (ret < 0) {
			mca_log_err("parse normal-early-done-rechg-cfg failed, disable support_normal_early_done_rechg\n");
			ret = 0;
			info->support_normal_early_done_rechg = 0;
		} else {
			mca_log_info("normal_early_done_rechg_cfg: rsoc_min_thr=%d, rsoc_max_thr=%d, rest_time=%d\n",
				     info->early_done_rechg_rsoc_min,
				     info->early_done_rechg_rsoc_max,
				     info->early_done_rechg_rest_time);
		}
	}

	ret |= mca_parse_dts_u32(np, "clear_CC_per_hundred", &info->clear_cc_per_hundred, 1);
	mca_parse_dts_s32(np, "soc_boundary", &info->batt.soc_boundary, 0);
	mca_parse_dts_s32(np, "soc_transfer", &info->batt.soc_transfer, 0);
	info->show_model_by_country = !!of_find_property(np, "show-model-by-country-version", NULL);
	ret |= mca_parse_dts_string(np, "model-name", &info->model_name);
	ret |= mca_parse_dts_string(np, "model-name-global", &info->model_name_global);
	ret |= mca_parse_dts_string(np, "model-name-in", &info->model_name_in);
	info->support_normal_force_full = of_find_property(np, "support_normal_force_full", NULL);
	if (info->support_normal_force_full)
		ret |= mca_parse_dts_u32(np, "normal_force_full_hys", &info->normal_force_full_hys,
					 0);
	if (ret)
		mca_log_err("strategy fg parse dt failed, ret=%d\n", ret);

	mca_parse_dts_u32(np, "support_fl4p0", &info->support_fl4p0, 0);
	if (info->support_fl4p0) {
		len = mca_parse_dts_u32_count(np, "fl4p0_ffc_safe_iterm", FL4P0_CYCLE_MAX,
					      FL4P0_TEMP_MAX);
		if (len < 0) {
			mca_log_err("parse fl4p0_ffc_safe_iterm failed\n");
			return -1;
		}
		if (mca_parse_dts_u32_array(np, "fl4p0_ffc_safe_iterm",
					    &info->fl4p0_ffc_safe_iterm[0][0], len) < 0)
			return -1;
	}

	len = mca_parse_dts_u32_count(np, "soc_decimal", SOC_DECIMAL_MAX, 2);
	if (len < 0) {
		mca_log_err("parse soc_decimal len failed\n");
		return -1;
	}
	if (mca_parse_dts_u32_array(np, "soc_decimal", soc_decimal, len) < 0) {
		mca_log_err("parse soc_decimal cfg failed\n");
		return -1;
	}
	info->soc_decimal_len = (u32)len / 2;
	for (i = 0; i < info->soc_decimal_len && i < SOC_DECIMAL_MAX; i++) {
		info->soc_decimal[i].soc = soc_decimal[i * 2];
		info->soc_decimal[i].rate = soc_decimal[i * 2 + 1];
	}

	ret = mca_battery_shutdown_parse_dt(info);
	if (ret < 0) {
		mca_log_err("parse battery shutdown failed %d\n", ret);
		return ret;
	}

	ret = strategy_lossless_rechg_parse_dt(info);
	if (ret < 0) {
		mca_log_err("parse lossless recharging failed %d\n", ret);
		return 0;
	}

	strategy_full_design_parse_dt(info);

	ret = strategy_soc_smooth_parse_dt(info);
	if (ret < 0) {
		mca_log_err("parse soc smooth failed %d\n", ret);
		info->smooth.en = 0;
		return 0;
	}

	ret = strategy_fg_parse_extreme_cold_dt(info);
	if (ret) {
		mca_log_err("parse extreme cold dt failed %d\n", ret);
		return 0;
	}

	info->support_base_flip = !!of_find_property(np, "support-base-flip", NULL);
	if (info->fg_type) {
		ret = strategy_term_curr_parse_dt(info);
		if (ret < 0) {
			mca_log_err("parse iterm failed %d\n", ret);
			return 0;
		}
	}

	info->support_pnc = !!of_find_property(np, "support-pnc", NULL);
	mca_parse_dts_u32(np, "capacity_comp", &comp[1], 0);
	mca_parse_dts_u32(np, "capacity_comp_gl", &comp[0], 0);
	info->capacity_comp = (hwid && hwid->country_version) ? comp[0] : comp[1];
	info->support_dynamic_capacity_comp =
		!!of_find_property(np, "support_dynamic_capacity_comp", NULL);
	info->support_clear_cycle = of_find_property(np, "support_clear_cycle", NULL);
	info->support_battery_safe_v1 = of_find_property(np, "support_battery_safe_v1", NULL);
	info->support_pmic_vacc = of_find_property(np, "support_pmic_vacc", NULL);
	info->support_pmic_cp_dynamic = of_find_property(np, "support_pmic_cp_dynamic", NULL);
	if (!hwid || hwid->country_version) {
		info->support_pmic_vacc = of_find_property(np, "support_pmic_vacc_gl", NULL);
		info->support_pmic_cp_dynamic =
			of_find_property(np, "support_pmic_cp_dynamic_gl", NULL);
	}
	if (info->support_pmic_vacc) {
		mca_parse_dts_u32(np, "pmic_vacc_hys_h", &info->pmic_vacc_hys_h, 15);
		mca_parse_dts_s32(np, "pmic_vacc_hys_l", &info->pmic_vacc_hys_l, -20);
		mca_parse_dts_u32(np, "pmic_vacc_vol_hys_l", &info->pmic_vacc_vol_hys_l, 3700);
	}

	return 0;
}

static int strategy_fg_probe(struct platform_device *pdev)
{
	struct strategy_fg *info;
	int usb_online = 0, wls_online = 0;
	int ret;

	mca_log_info("%s probe_begin\n", __func__);
	info = devm_kmalloc(&pdev->dev, sizeof(*info), GFP_KERNEL | __GFP_ZERO);
	if (!info) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}
	platform_set_drvdata(pdev, info);
	info->dev = &pdev->dev;

	ret = strategy_fg_parse_dt(info);
	if (ret)
		return ret;

	info->batt_psy = power_supply_get_by_name("battery");
	charger_partition_get_eu_model(&info->is_eu_model);
	INIT_DELAYED_WORK(&info->monitor_work, strategy_fg_monitor_workfunc);
	ret = strategy_class_fg_ops_register(info, &g_strategy_fg_ops);
	mca_sysfs_init_attrs(strategy_fg_sysfs_attrs, strategy_fg_sysfs_field_tbl,
			     FG_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("fuelgauge", "strategy_fg", info->dev,
				    &strategy_fg_sysfs_attr_group);
	mca_strategy_ops_register(STRATEGY_FG, strategy_fg_process_event, NULL, NULL, info);
	INIT_DELAYED_WORK(&info->delay_reset_full_flag_work, delay_reset_full_flag_work);
	strategy_fg_init_voter(info);
	INIT_DELAYED_WORK(&info->dtpt_monitor_work, strategy_fg_dtpt_monitor_work);
	INIT_DELAYED_WORK(&info->fl4p0_calibration_work, strategy_fl4p0_calibration_work);
	INIT_DELAYED_WORK(&info->force_report_full_work, strategy_force_report_full_work);
	INIT_DELAYED_WORK(&info->batt_abnormal_dfx_work, strategy_batt_abnormal_dfx_work);
	INIT_DELAYED_WORK(&info->update_vcoutoff_v2_work, strategy_update_vcoutoff_v2_work);
	INIT_DELAYED_WORK(&info->startup_shutdown_work, strategy_startup_shutdown_work);
	INIT_DELAYED_WORK(&info->soc_not_full_dfx_work, strategy_soc_not_full_dfx_work);
	INIT_DELAYED_WORK(&info->batt_overvoltage_dfx_work, strategy_batt_overvoltage_dfx_work);
	INIT_DELAYED_WORK(&info->check_vbat_empty_work, strategy_check_vbat_empty_work);
	INIT_DELAYED_WORK(&info->calculate_vacc_work, strategy_calculate_vacc_work);
	INIT_DELAYED_WORK(&info->calculate_vacc2_work, strategy_calculate_vacc2_work);
	if (info->support_battery_safe_v1) {
		INIT_DELAYED_WORK(&info->isc_detect_work, strategy_isc_detect_work);
		INIT_DELAYED_WORK(&info->isc_detect_2_work, strategy_isc_detect_2_work);
		INIT_DELAYED_WORK(&info->li_plating_work, strategy_li_plating_work);
	}

	info->fake_bap_match = -1;
	info->fake_soc = -1;
	info->update_period = -1;
	info->self_equal_max_count = 15;
	info->fake_temp = FAKE_TEMP_NONE;
	info->health = POWER_SUPPLY_HEALTH_GOOD;
	info->last_para_term = 0;
	info->capa_comp_refresh = 1;

	info->panel_nb.notifier_call = strategy_fg_panel_notifier_cb;
	platform_class_buckchg_ops_get_online(BUCK_MAIN, &usb_online);
	if (usb_online) {
		info->power_present = true;
	} else {
		platform_class_wireless_is_present(WLS_MAIN, &wls_online);
		info->power_present = wls_online;
	}
	mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, &info->panel_nb);
	info->thermal_nb.notifier_call = strategy_fg_thermal_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_THERMAL, &info->thermal_nb);
	mca_queue_delayed_work(&info->monitor_work, 0);
	mca_log_info("probe ok, is_eu_model: %d, usb_online: %d, wls_online: %d, power_present: %d\n",
		     info->is_eu_model, usb_online, wls_online, info->power_present);

	return ret;
}

static void strategy_fg_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group("fuelgauge", "strategy_fg", &pdev->dev,
				    &strategy_fg_sysfs_attr_group);
}

static void strategy_fg_shutdown(struct platform_device *pdev)
{
	struct strategy_fg *info = platform_get_drvdata(pdev);

	mca_log_err("battery shutdown, soc: %d, rsoc: %d, vbat: %d, vbat_mean: %d, empty: %d\n",
		    info->ui_soc, info->batt.rsoc, info->batt.volt, info->batt.volt_mean,
		    info->vbatt_empty);
}

static int strategy_fg_suspend(struct platform_device *pdev, pm_message_t state)
{
	struct strategy_fg *info = platform_get_drvdata(pdev);
	s64 now = ktime_get_boottime();

	if (!info)
		return -1;

	if (now - info->suspend_time >= SUSPEND_RESUME_NS)
		info->suspend_time = now;
	cancel_delayed_work_sync(&info->monitor_work);

	return 0;
}

static int strategy_fg_resume(struct platform_device *pdev)
{
	struct strategy_fg *info = platform_get_drvdata(pdev);
	s64 delta;

	if (!info)
		return -1;

	delta = ktime_get_boottime() - info->suspend_time;
	info->resume_update = delta >= SUSPEND_RESUME_NS;
	mca_queue_delayed_work(&info->monitor_work,
			       msecs_to_jiffies(info->resume_update ? 0 : 10000));

	return 0;
}

static const struct of_device_id match_table[] = {
	{ .compatible = "xiaomi,strategy_fg" },
	{},
};

static struct platform_driver strategy_fg_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "strategy_fg",
		.of_match_table = match_table,
	},
	.probe = strategy_fg_probe,
	.remove = strategy_fg_remove,
	.shutdown = strategy_fg_shutdown,
	.suspend = strategy_fg_suspend,
	.resume = strategy_fg_resume,
};

static int __init strategy_fg_init(void)
{
	return platform_driver_register(&strategy_fg_driver);
}
module_init(strategy_fg_init);

static void __exit strategy_fg_exit(void)
{
	platform_driver_unregister(&strategy_fg_driver);
}
module_exit(strategy_fg_exit);

MODULE_DESCRIPTION("Strategy Fuel Gauge");
MODULE_AUTHOR("liweiwei9@xiaomi.com");
MODULE_LICENSE("GPL v2");
