// SPDX-License-Identifier: GPL-2.0-only
/*
 * mca_battery_shutdown.c
 *
 * Battery cutoff voltage selection and low voltage shutdown delay.
 */

#include <linux/kernel.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include "mca_strategy_fg.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_battery_shutdown"
#endif

#define VCUTOFF_PARA_MAX		8
#define VCUTOFF_PARA_COLS		4
#define VCUTOFF_CFG_COLS		5
#define VCUTOFF_FW_DEFAULT		3050
#define VCUTOFF_DELAY_DEFAULT		3050
#define VCUTOFF_SW_DEFAULT		2900
#define VCUTOFF_VALID_MIN		2000
#define VCUTOFF_ROLLBACK_THR		2999
#define VCUTOFF_V2_ROOM_TEMP_ROW	3
#define IAVER_UP_GEAR_NS		(18LL * 3600 * NSEC_PER_SEC)
#define VPACK_LOW_SHUTDOWN_MV		3000
#define VPACK_LOW_COUNT_MAX		9
#define HEAVY_LOAD_CURR			2000000
#define HEAVY_LOAD_COUNT		3
#define SHUTDOWN_DELAY_CONFIRM_MAX	6

static int mca_battery_shutdown_parse_vcutoff_para(struct device_node *np, const char *name,
						   struct vcutoff_para_tbl *tbl)
{
	struct vcutoff_para *para;
	const char *tmp = NULL;
	int count, i;

	if (!strcmp(name, "null"))
		return 0;

	count = mca_parse_dts_count_strings(np, name, VCUTOFF_PARA_MAX, VCUTOFF_PARA_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	tbl->cnt = count / VCUTOFF_PARA_COLS;
	para = kcalloc(tbl->cnt, sizeof(*para), GFP_KERNEL);
	tbl->para = para;
	if (!para) {
		mca_log_err("vcutoff para no mem\n");
		return -ENOMEM;
	}

	mca_log_info("name: %s, vcutoff_para_size: %d\n", name, tbl->cnt);
	for (i = 0; i < count; i++) {
		int *val;

		if (mca_parse_dts_string_index(np, name, i, &tmp))
			return -1;
		switch (i % VCUTOFF_PARA_COLS) {
		case 0:
			val = &para[i / VCUTOFF_PARA_COLS].thr;
			break;
		case 1:
			val = &para[i / VCUTOFF_PARA_COLS].fw;
			break;
		case 2:
			val = &para[i / VCUTOFF_PARA_COLS].delay;
			break;
		default:
			val = &para[i / VCUTOFF_PARA_COLS].sw;
			break;
		}
		if (kstrtoint(tmp, 10, val)) {
			kfree(para);
			return -1;
		}
	}

	return 0;
}

static int mca_battery_shutdown_parse_temp_rows(struct device_node *np, const char *name,
						struct vcutoff_temp_para *rows, int count)
{
	const char *tmp = NULL;
	int i;

	for (i = 0; i < count; i++) {
		struct vcutoff_temp_para *row = &rows[i / VCUTOFF_CFG_COLS];
		int *val;

		if (mca_parse_dts_string_index(np, name, i, &tmp))
			return -1;
		switch (i % VCUTOFF_CFG_COLS) {
		case 0:
			val = &row->temp_low;
			break;
		case 1:
			val = &row->temp_high;
			break;
		case 2:
			val = &row->low_hys;
			break;
		case 3:
			val = &row->high_hys;
			break;
		default:
			if (mca_battery_shutdown_parse_vcutoff_para(np, tmp, &row->vcutoff)) {
				kfree(rows);
				return -1;
			}
			continue;
		}
		if (kstrtoint(tmp, 10, val)) {
			kfree(rows);
			return -1;
		}
	}

	return 0;
}

static int mca_battery_shutdown_parse_cc_dod_cfg(struct strategy_fg *info, struct device_node *np,
						 struct vcutoff_cfg *cc, struct vcutoff_cfg *dod)
{
	int ret, count;

	ret = mca_parse_dts_u32(np, "vcutoff_shutdown_delay", &info->vcutoff_shutdown_delay,
				VCUTOFF_DELAY_DEFAULT);
	ret |= mca_parse_dts_u32(np, "vcutoff_sw", &info->vcutoff_sw, VCUTOFF_SW_DEFAULT);
	ret |= mca_parse_dts_u32(np, "vcutoff_fw", &info->vcutoff_fw, VCUTOFF_FW_DEFAULT);
	if (ret) {
		mca_log_err(" normal vcutoff parse failed ret=%d\n", ret);
		return ret;
	}

	info->support_cc_vcutoff = !!of_find_property(np, "support-cc-vcutoff", NULL);
	if (info->support_cc_vcutoff) {
		count = mca_parse_dts_count_strings(np, "cc_vcutoff_cfg", VCUTOFF_PARA_MAX,
						    VCUTOFF_CFG_COLS);
		if (count < 0) {
			mca_log_err("parse cc_vcutoff_cfg failed\n");
			return -1;
		}
		cc->temp_para_size = count / VCUTOFF_CFG_COLS;
		cc->temp_para = kcalloc(cc->temp_para_size, sizeof(*cc->temp_para),
					GFP_KERNEL);
		if (!cc->temp_para) {
			mca_log_err("vcutoff_para_info->temp_para no mem\n");
			return -ENOMEM;
		}
		if (mca_battery_shutdown_parse_temp_rows(np, "cc_vcutoff_cfg", cc->temp_para,
							 count))
			return -1;
	}

	info->support_dod_vcutoff = !!of_find_property(np, "support-dod-vcutoff", NULL);
	info->support_dod_vcutoff_v2 = !!of_find_property(np, "support-dod-vcutoff-v2", NULL);
	if (info->support_dod_vcutoff || info->support_dod_vcutoff_v2) {
		count = mca_parse_dts_count_strings(np, "dod_vcutoff_cfg", VCUTOFF_PARA_MAX,
						    VCUTOFF_CFG_COLS);
		if (count < 0) {
			mca_log_err("parse dod_vcutoff_cfg failed\n");
			return -1;
		}
		dod->temp_para_size = count / VCUTOFF_CFG_COLS;
		dod->temp_para = kcalloc(dod->temp_para_size, sizeof(*dod->temp_para),
					 GFP_KERNEL);
		if (!dod->temp_para) {
			mca_log_err("batt_para_info->temp_para no mem\n");
			return -ENOMEM;
		}
		if (mca_battery_shutdown_parse_temp_rows(np, "dod_vcutoff_cfg", dod->temp_para,
							 count))
			return -1;
		dod->vcutoff_para_size = dod->temp_para[0].vcutoff.cnt;
		dod->init_update_siloss = 1;
		mca_parse_dts_u32_array(np, "weight", info->dod_weight, DOD_WEIGHT_NUM);
	}

	mca_log_info("temp_para_size: %d %d\n", cc->temp_para_size, dod->temp_para_size);
	return 0;
}

int mca_battery_shutdown_reparsing_for_second_supplier(void *data)
{
	struct strategy_fg *info = data;
	struct mca_hwid *hwid = mca_get_hwid_info();
	struct vcutoff_cfg cc = { 0 }, dod = { 0 };
	struct device_node *np;
	const char *name = NULL;
	int ret;

	if (!info->has_second_supplier_para || !hwid || hwid->country_version)
		return 0;

	platform_fg_ops_get_batt_cell_info(FG_MASTER, &name);
	if (!name) {
		mca_log_err("cell name not ready, use default cfg\n");
		return 0;
	}

	mca_log_info("main_cell_name: %s\n", name);
	if (strcmp("lwn", name))
		return 0;

	np = of_find_node_by_name(NULL, "strategy_fg_shutdown_para_lwn");
	if (!np) {
		mca_log_err("strategy_fg_shutdown_para_lwn node not found\n");
		return 0;
	}

	ret = mca_battery_shutdown_parse_cc_dod_cfg(info, np, &cc, &dod);
	if (ret) {
		mca_log_err("re-parse cc/dod cfg failed for lwn\n");
		return ret;
	}

	kfree(info->cc_cfg.temp_para);
	kfree(info->dod_cfg.temp_para);
	info->cc_cfg = cc;
	info->dod_cfg = dod;
	mca_log_info("second supplier battery cfg re-parsed, temp_para_size: %d %d\n",
		     info->cc_cfg.temp_para_size, info->dod_cfg.temp_para_size);
	return 0;
}

int mca_battery_shutdown_parse_dt(void *data)
{
	struct strategy_fg *info = data;
	struct device_node *np = info->dev->of_node;
	struct mca_hwid *hwid = mca_get_hwid_info();
	int ret;

	info->support_vpack_low_shutdown = !!of_find_property(np, "support-vpack-low-shutdown",
							      NULL);
	info->has_second_supplier_para = !!of_find_property(np, "has_second_supplier_para", NULL);
	if (of_find_property(np, "has_global_shutdown_para", NULL) && hwid &&
	    hwid->country_version)
		np = of_find_node_by_name(NULL, "strategy_fg_shutdown_para_global");

	ret = mca_battery_shutdown_parse_cc_dod_cfg(info, np, &info->cc_cfg, &info->dod_cfg);
	if (ret)
		mca_log_err("parse cc/dod cfg failed!\n");

	return ret;
}

static int mca_battery_shutdown_select_temp_row(struct vcutoff_cfg *cfg, int temp, int *cur)
{
	struct vcutoff_temp_para *row;
	int i, last;

	for (i = 0; i < cfg->temp_para_size; i++) {
		if (temp < cfg->temp_para[i].temp_high && temp >= cfg->temp_para[i].temp_low)
			break;
	}
	*cur = i < cfg->temp_para_size ? i : -1;
	if (*cur < 0)
		return -1;

	last = cfg->last_temp_index;
	row = &cfg->temp_para[last];
	if (last < i) {
		if (temp >= row->temp_high + row->high_hys)
			cfg->last_temp_index = i;
	} else if (last > i && temp < row->temp_low - row->low_hys) {
		cfg->last_temp_index = i;
	}

	return cfg->last_temp_index;
}

int mca_battery_shutdown_update_cc_para(void *data, int *fw, int *delay, int *sw)
{
	static int last_temp_index;
	struct strategy_fg *info = data;
	struct vcutoff_cfg *cfg = &info->cc_cfg;
	struct vcutoff_para_tbl *tbl;
	int temp, cur = -1, idx, i;

	if (!info->support_cc_vcutoff)
		return 0;

	temp = info->batt.temp / 10;
	mca_log_info("batt_health_para.temp_para_size: %d\n", cfg->temp_para_size);
	idx = mca_battery_shutdown_select_temp_row(cfg, temp, &cur);
	if (idx < 0) {
		mca_log_err("temp over range invalid\n");
		return -1;
	}

	tbl = &cfg->temp_para[idx].vcutoff;
	if (info->support_dod_vcutoff_v2) {
		if (info->dod_cfg.init_update_siloss)
			last_temp_index = idx;
		if (info->batt.rsoc > 9 || idx <= last_temp_index)
			last_temp_index = idx;
		else
			tbl = &cfg->temp_para[last_temp_index].vcutoff;
	}

	mca_log_info("vcutoff_para_size: %d\n", tbl->cnt);
	for (i = 0; i < tbl->cnt; i++) {
		if (info->batt.cyclecount <= tbl->para[i].thr)
			break;
	}
	if (i >= tbl->cnt) {
		mca_log_err("cyclecount over range invalid\n");
		return -1;
	}

	*fw = tbl->para[i].fw;
	*delay = tbl->para[i].delay;
	*sw = tbl->para[i].sw;
	mca_log_info("BatteryHealth:cur_temp_index[%d], last_temp_index[%d] cur_vcuttoff_index[%d]\n",
		     cur, cfg->last_temp_index, i);
	return 0;
}

int mca_battery_shutdown_update_vcutoff_para(void *data)
{
	struct strategy_fg *info = data;
	struct vcutoff_cfg *cfg = &info->dod_cfg;
	struct vcutoff_para_tbl *tbl;
	int fw[2] = { 0 }, delay[2] = { 0 }, sw[2] = { 0 };
	int temp = info->batt.temp / 10, cur = -1, idx, i, s, new_fw, new_delay, new_sw;

	if (!info->support_cc_vcutoff && !info->support_dod_vcutoff)
		return -1;

	mca_battery_shutdown_update_cc_para(info, &fw[0], &delay[0], &sw[0]);
	if (info->support_dod_vcutoff) {
		for (i = 0; i < cfg->temp_para_size; i++) {
			mca_log_debug("temp_para_size:%d, temp: %d, high: %d, low: %d\n",
				      cfg->temp_para_size, temp, cfg->temp_para[i].temp_high,
				      cfg->temp_para[i].temp_low);
			if (temp < cfg->temp_para[i].temp_high &&
			    temp >= cfg->temp_para[i].temp_low)
				break;
		}
		if (i >= cfg->temp_para_size) {
			mca_log_err("temp over range invalid, current:%d\n", -1);
			return -1;
		}
		idx = mca_battery_shutdown_select_temp_row(cfg, temp, &cur);
		tbl = &cfg->temp_para[idx].vcutoff;
		for (i = 0; i < tbl->cnt; i++) {
			if (info->dod_count < tbl->para[i].thr)
				break;
		}
		if (i >= tbl->cnt) {
			mca_log_err("dod_count over range invalid\n");
			return -1;
		}
		fw[1] = tbl->para[i].fw;
		delay[1] = tbl->para[i].delay;
		sw[1] = tbl->para[i].sw;
		mca_log_debug("BatterySpec:cur_temp_index[%d], last_temp_index[%d] cur_vcuttoff_index[%d]\n",
			      cur, idx, i);
	}

	for (i = 0; i < 2; i++)
		mca_log_debug("Max-Strategy[%d], vcutoff_fw %d, vcutoff_shutdown_delay %d vcutoff_sw %d\n",
			      i, fw[i], delay[i], sw[i]);

	s = max(delay[0], 0) < delay[1];
	if (info->enable_rollback && delay[s] < VCUTOFF_ROLLBACK_THR + 1) {
		new_fw = VCUTOFF_FW_DEFAULT;
		new_delay = VCUTOFF_DELAY_DEFAULT;
		new_sw = VCUTOFF_SW_DEFAULT;
		mca_log_info("[Enable_Rollback][%d] vcutoff_fw[%d], vcutoff_shutdown_delay[%d], vcutoff_sw[%d]\n",
			     s, new_fw, new_delay, new_sw);
	} else {
		new_fw = fw[s] <= VCUTOFF_VALID_MIN ? VCUTOFF_FW_DEFAULT : fw[s];
		new_delay = delay[s] <= VCUTOFF_VALID_MIN ? VCUTOFF_DELAY_DEFAULT : delay[s];
		if (info->support_base_flip)
			new_sw = min(sw[s], VCUTOFF_SW_DEFAULT);
		else
			new_sw = sw[s] <= VCUTOFF_VALID_MIN ? VCUTOFF_SW_DEFAULT : sw[s];
	}

	if (new_fw == info->vcutoff_fw && new_delay == info->vcutoff_shutdown_delay &&
	    new_sw == info->vcutoff_sw)
		return 0;

	mca_log_info("Strategy[%d]: vcutoff_fw: %d->%d, vcutoff_shutdown_delay: %d->%d, vcutoff_sw: %d->%d\n",
		     s, info->vcutoff_fw, new_fw, info->vcutoff_shutdown_delay, new_delay,
		     info->vcutoff_sw, new_sw);
	info->vcutoff_fw = new_fw;
	info->vcutoff_shutdown_delay = new_delay;
	info->vcutoff_sw = new_sw;
	return 0;
}

void strategy_update_vcoutoff_v2_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg,
						update_vcoutoff_v2_work.work);
	static int last_vcuttoff_index, last_temp_index;
	static bool iaver_time_flag;
	static s64 iaver_time;
	static int cyclecount;
	struct vcutoff_cfg *cfg = &info->dod_cfg;
	struct vcutoff_para_tbl *rt = &cfg->temp_para[VCUTOFF_V2_ROOM_TEMP_ROW].vcutoff;
	int v_rt = 0, v_siloss = 0, target, delta, idx, best, best_diff, diff;
	struct vcutoff_para_tbl *tbl;
	struct vcutoff_para *para;
	int fw = 0, delay = 0, sw = 0, iaver = 0, temp, cur = -1, vidx, tidx, i, delay_ms;
	bool allow_up = false;

	temp = info->batt.temp;
	if (!info->support_dod_vcutoff_v2 || temp > 599 || info->vcutoff_increase)
		return;

	mca_battery_shutdown_update_cc_para(info, &fw, &delay, &sw);
	if (!info->power_present)
		info->dod_cfg.i_aver_gear = 0;

	if (cyclecount != info->batt.cyclecount || cfg->init_update_siloss) {
		cyclecount = info->batt.cyclecount;
		mca_log_info("cyclecount: %d, init_update_siloss: %d, vcutoff_para_size: %d\n",
			     info->batt.cyclecount, cfg->init_update_siloss, rt->cnt);
		for (idx = 0; idx < rt->cnt; idx++) {
			if (info->dod_count < rt->para[idx].thr)
				break;
		}
		if (idx < rt->cnt)
			v_rt = rt->para[idx].fw;
		else
			idx = -1;

		platform_fg_ops_get_vsiloss(FG_MASTER, &v_siloss);
		target = (v_siloss + v_rt) / 2;
		delta = target - v_rt;
		mca_log_info("V_Rt:%d, V_siloss:%d, delta_v:%d", v_rt, v_siloss, delta);
		cfg->cur_vcutoff_index = idx;
		if (idx >= 0 && (u32)delta <= 100 && idx + 1 < rt->cnt) {
			best = idx;
			best_diff = abs(rt->para[idx].fw - target);
			for (i = idx + 1; i < rt->cnt; i++) {
				diff = abs(rt->para[i].fw - target);
				if (diff < best_diff) {
					best = i;
					best_diff = diff;
				}
				info->dod_cfg.siloss_gear = best - idx;
			}
		}
	}
	vidx = min(info->dod_cfg.siloss_gear + cfg->cur_vcutoff_index, cfg->vcutoff_para_size - 1);
	vidx = max(vidx, 0);
	mca_log_info("cur_vcuttoff_index:%d, siloss_gear:%d", cfg->cur_vcutoff_index,
		     info->dod_cfg.siloss_gear);

	temp /= 10;
	for (i = 0; i < cfg->temp_para_size; i++) {
		mca_log_info("temp_para_size:%d, temp: %d, high: %d, low: %d\n",
			     cfg->temp_para_size, temp, cfg->temp_para[i].temp_high,
			     cfg->temp_para[i].temp_low);
		if (temp < cfg->temp_para[i].temp_high && temp >= cfg->temp_para[i].temp_low)
			break;
	}
	if (i >= cfg->temp_para_size) {
		mca_log_err("temp over range invalid, current:%d\n", -1);
		return;
	}
	tidx = mca_battery_shutdown_select_temp_row(cfg, temp, &cur);
	tbl = &cfg->temp_para[tidx].vcutoff;
	if (cfg->init_update_siloss) {
		cfg->init_update_siloss = 0;
		last_vcuttoff_index = vidx;
		last_temp_index = tidx;
	}

	platform_fg_ops_get_iaver(FG_MASTER, &iaver);
	if (iaver && (u32)iaver < (u32)-300) {
		iaver_time_flag = false;
	} else {
		if (!iaver_time_flag) {
			iaver_time_flag = true;
			iaver_time = ktime_get_boottime();
		}
		if (ktime_get_boottime() - iaver_time >= IAVER_UP_GEAR_NS) {
			mca_log_info("allow i_aver up gear");
			allow_up = true;
		}
	}
	mca_log_info("I_aver: %d, iaver_time_flag: %d", iaver, iaver_time_flag);

	delay_ms = 30000;
	if (info->batt.rsoc >= 51) {
		last_temp_index = cfg->last_temp_index;
		delay_ms = 600000;
	} else if (info->batt.rsoc < 10) {
		vidx = last_vcuttoff_index;
		if (cfg->last_temp_index > last_temp_index)
			tbl = &cfg->temp_para[last_temp_index].vcutoff;
		else
			last_temp_index = cfg->last_temp_index;
	} else {
		if (allow_up && !info->dod_cfg.i_aver_gear) {
			info->dod_cfg.i_aver_gear = 1;
			vidx = min(vidx + 1, cfg->vcutoff_para_size - 1);
		}
		last_temp_index = cfg->last_temp_index;
	}

	para = &tbl->para[vidx];
	last_vcuttoff_index = vidx;
	info->vcutoff_fw = max(fw, para->fw);
	info->vcutoff_shutdown_delay = max(delay, para->delay);
	info->vcutoff_sw = max(sw, para->sw);
	mca_log_info("i_aver_gear:%d, vcutoff_fw:%d, vcutoff_shutdown_delay:%d, vcutoff_sw:%d\n",
		     info->dod_cfg.i_aver_gear, info->vcutoff_fw, info->vcutoff_shutdown_delay,
		     info->vcutoff_sw);
	if (!info->power_present)
		queue_delayed_work(system_wq, &info->update_vcoutoff_v2_work,
				   msecs_to_jiffies(delay_ms));
}

static bool mca_shutdown_due_to_vpack_low_of_vpack_inside_fg_absent(struct strategy_fg *info)
{
	static int count;
	int vpack = info->pack_vbat;

	if (strategy_class_fg_is_chip_ok() || count > VPACK_LOW_COUNT_MAX ||
	    vpack > VPACK_LOW_SHUTDOWN_MV) {
		count = 0;
		return false;
	}

	mca_log_info("vpack_vol_now_mv: %d, count: %d\n", vpack, count);
	return ++count > VPACK_LOW_COUNT_MAX;
}

static int mca_battery_shutdown_heavy_load_check(struct strategy_fg *info)
{
	static int heavy_load_count;

	if (info->batt.volt_mean >= info->vcutoff_shutdown_delay + 50 ||
	    info->batt.curr <= HEAVY_LOAD_CURR)
		heavy_load_count = 0;
	else
		heavy_load_count++;
	mca_log_info("heavy_load_count: %d\n", heavy_load_count);

	return heavy_load_count;
}

int mca_battery_shutdown_check_shutdown_delay(void *data, int *ui_soc)
{
	static bool shutdown_delay, last_shutdown_delay;
	struct strategy_fg *info = data;
	union power_supply_propval val = { 0 };
	struct mca_event_uevent uevent;
	char buf[SHUTDOWN_DELAY_UEVENT_LEN] = { 0 };
	int soc = *ui_soc, status = 0, count;
	bool allow = true;

	if (info->batt_psy) {
		power_supply_get_property(info->batt_psy, POWER_SUPPLY_PROP_STATUS, &val);
		status = val.intval;
		if (status == POWER_SUPPLY_STATUS_CHARGING)
			allow = false;
	}

	if (allow && info->support_vpack_low_shutdown &&
	    mca_shutdown_due_to_vpack_low_of_vpack_inside_fg_absent(info)) {
		shutdown_delay = true;
		goto out;
	}

	if (soc >= 2) {
		shutdown_delay = false;
		return 0;
	}

	count = mca_battery_shutdown_heavy_load_check(info);
	if (info->batt.volt_mean <= info->vcutoff_shutdown_delay && count < HEAVY_LOAD_COUNT &&
	    allow) {
		if (!info->shutdown_delay_en) {
			cancel_delayed_work_sync(&info->check_vbat_empty_work);
			queue_delayed_work(system_wq, &info->check_vbat_empty_work, 50);
			info->shutdown_delay_en = true;
		}
		if (info->shutdown_delay_confirm_count <= SHUTDOWN_DELAY_CONFIRM_MAX) {
			allow = shutdown_delay;
			goto out;
		}
		mca_log_info("shutdown_delay_confirm_count: %d\n",
			     info->shutdown_delay_confirm_count);
		info->shutdown_delay_confirm_count = 0;
	} else if (info->batt.volt_mean >= info->vcutoff_shutdown_delay - 50 ||
		   count < HEAVY_LOAD_COUNT || !allow) {
		if (status == POWER_SUPPLY_STATUS_CHARGING) {
			if (shutdown_delay) {
				shutdown_delay = false;
				if (info->shutdown_delay_en) {
					info->shutdown_delay_en = false;
					info->shutdown_delay_confirm_count = 0;
				}
			}
		} else {
			shutdown_delay = false;
		}
		allow = false;
		goto out;
	}

	allow = true;
	shutdown_delay = true;
out:
	mca_log_info("ui_soc: %d, soc: %d, last_shutdown_delay: %d, shutdown_delay: %d\n", *ui_soc,
		     1, last_shutdown_delay, allow);
	*ui_soc = 1;
	if (last_shutdown_delay != shutdown_delay && info->fake_soc == -1) {
		mca_log_err("shutdown_delay changed: %d => %d\n", last_shutdown_delay,
			    shutdown_delay);
		uevent.len = snprintf(buf, sizeof(buf), "POWER_SUPPLY_SHUTDOWN_DELAY=%u\n",
				      shutdown_delay);
		uevent.msg = buf;
		mca_event_report_uevent(&uevent);
		last_shutdown_delay = shutdown_delay;
	}

	return 0;
}
