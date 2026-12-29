// SPDX-License-Identifier: GPL-2.0-only
/*
 * mca_soc_smooth.c
 *
 * Displayed battery SOC mapping and smoothing.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/timekeeping.h>
#include <linux/mca/common/mca_log.h>
#include "mca_strategy_fg.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_soc_smooth"
#endif

#define SMOOTH_UNIT_TIME_MIN	10
#define SMOOTH_UNIT_TIME_MAX	500

int strategy_soc_smooth_parse_dt(struct strategy_fg *info)
{
	struct device_node *np = info->dev->of_node;
	struct strategy_fg_smooth *smooth = &info->smooth;
	int len;

	mca_parse_dts_u32(np, "suppot_RSOC_0_smooth", &smooth->en, 0);
	if (!smooth->en)
		return 0;

	if (mca_parse_dts_u32_array(np, "smooth_curr_unit", smooth->curr_unit,
				    SMOOTH_CURR_UNIT_NUM) < 0)
		return -1;
	if (mca_parse_dts_u32_array(np, "smooth_vol_offset", smooth->vol_offset,
				    SMOOTH_VOL_OFFSET_NUM) < 0)
		return -1;
	if (mca_parse_dts_u32_array(np, "smooth_temp_unit", smooth->temp_unit,
				    SMOOTH_TEMP_UNIT_NUM) < 0)
		return -1;

	len = mca_parse_dts_u32_count(np, "dischg_smooth_low_temp_unit", SMOOTH_VOL_OFFSET_NUM,
				      SMOOTH_CURR_UNIT_NUM);
	if (len < 0) {
		mca_log_err("parse dischg_smooth_low_temp_unit failed\n");
		return -1;
	}
	if (mca_parse_dts_u32_array(np, "dischg_smooth_low_temp_unit", &smooth->low_temp_unit[0][0],
				    len) < 0)
		return -1;

	len = mca_parse_dts_u32_count(np, "dischg_smooth_high_temp_unit", SMOOTH_VOL_OFFSET_NUM,
				      SMOOTH_CURR_UNIT_NUM);
	if (len < 0) {
		mca_log_err("parse dischg_smooth_high_temp_unit failed\n");
		return -1;
	}
	if (mca_parse_dts_u32_array(np, "dischg_smooth_high_temp_unit",
				    &smooth->high_temp_unit[0][0], len) < 0)
		return -1;

	return 0;
}

static void fg_update_mapped_soc(struct strategy_fg *info)
{
	int raw = info->batt.raw_soc, b, total, v;

	if (!info->is_eu_model) {
		v = raw;
		if (raw) {
			b = info->batt.soc_boundary;
			total = 100 * (info->batt.soc_transfer + b);
			if (total >= raw) {
				v = 100LL * b * (raw + (b ? total / b : 0) - 1) / total;
				if (v <= 100)
					v = 100;
			} else if (100 * info->soc_proportion_c >= raw) {
				v = 100LL * (100 - b) * (raw - total + 100) /
				    (100 * info->soc_proportion_c - total + 100) + 100 * b;
			} else {
				v = 10000;
			}
		}
		v = clamp(v, 0, 10000);
		info->mapped_soc = v / 100;
		info->mapped_soc_decimal = v % 100;
		goto out;
	}

	if (info->charging_done) {
		if (info->batt.rsoc == 100 && !info->recharge_once) {
			info->mapped_soc = 100;
			info->mapped_soc_decimal = 0;
			goto out;
		}
		if (info->smooth_full) {
			info->mapped_soc = 100;
			info->mapped_soc_decimal = 0;
			if (info->ui_soc == 100)
				info->smooth_full = false;
			goto out;
		}
	}

	if (info->lossless_recharge && info->batt.rsoc == 100) {
		info->mapped_soc = 100;
		info->mapped_soc_decimal = 0;
	} else if (info->batt_status != POWER_SUPPLY_STATUS_CHARGING) {
		info->mapped_soc = info->batt.rsoc;
		info->mapped_soc_decimal = (raw + 100) % 101;
	} else {
		info->mapped_soc = (raw + 100) / 101;
		info->mapped_soc_decimal = (raw + 100) % 101;
		if (raw + 100 >= 10100)
			info->mapped_soc = 99;
	}

out:
	mca_log_info("is_eu_model=%d, en_smooth_full=%d, mapped_soc=%d.%02d\n", info->is_eu_model,
		     info->smooth_full, info->mapped_soc, info->mapped_soc_decimal);
}

static int get_unit_time_low_soc(struct strategy_fg *info, int def)
{
	struct strategy_fg_smooth *smooth = &info->smooth;
	int (*tbl)[SMOOTH_CURR_UNIT_NUM];
	int unit = 0, row, col, curr;

	if (!smooth->en || info->batt.raw_soc || info->batt.curr < 1)
		return def;

	if (info->batt.temp >= smooth->temp_unit[0] && info->batt.temp >= smooth->temp_unit[1])
		tbl = smooth->high_temp_unit;
	else
		tbl = smooth->low_temp_unit;

	curr = info->batt.curr_mean;
	for (row = SMOOTH_VOL_OFFSET_NUM - 1; row >= 0; row--) {
		if (info->batt.volt_mean <= smooth->vol_offset[row] + info->vcutoff_shutdown_delay)
			continue;
		for (col = SMOOTH_CURR_UNIT_NUM - 1; col >= 0; col--) {
			if (curr > smooth->curr_unit[col])
				break;
		}
		if (col < 0)
			continue;
		unit = tbl[row][col];
		if (unit)
			break;
	}

	if (unit >= SMOOTH_UNIT_TIME_MIN && unit <= SMOOTH_UNIT_TIME_MAX)
		return unit;

	mca_log_info("data error unit_time:%d\n", unit);
	return def;
}

static bool fg_ui_soc_process_special_conditions(struct strategy_fg *info, int *ui_soc,
						 int last_ui_soc, bool prohibit_jump, s64 now)
{
	int soc = *ui_soc, limit_soc, duration;

	limit_soc = mca_smartchg_get_limit_soc();
	if (prohibit_jump) {
		if (soc > last_ui_soc) {
			if (!info->power_present ||
			    info->batt_status != POWER_SUPPLY_STATUS_CHARGING) {
				mca_log_info("WARNING: keep ui_soc constant by: power_present=%d, chg_status=%d, soc_limit=%d\n",
					     info->power_present, info->batt_status, limit_soc);
				goto keep;
			}
			if (limit_soc >= 1 && limit_soc <= last_ui_soc) {
				mca_log_info("WARNING: keep ui_soc constant by: power_present=%d, chg_status=%d, soc_limit=%d\n",
					     info->power_present, POWER_SUPPLY_STATUS_CHARGING,
					     limit_soc);
				goto keep;
			}
		}
	} else if (!soc) {
		mca_log_info("WARNING: not allow ui_soc jump to 0\n");
		last_ui_soc = 1;
	} else if (soc > last_ui_soc && info->resume_update) {
		mca_log_info("WARNING: not allow ui_soc increase when resume\n");
		soc = last_ui_soc;
		*ui_soc = soc;
	} else {
		mca_log_info("WARNING: allow ui_soc jump, boot_update_soc: %d, resume_update_soc: %d\n",
			     info->boot_update, info->resume_update);
		return false;
	}

	if (soc < last_ui_soc && info->batt.curr_mean < 0) {
		mca_log_info("WARNING: keep ui_soc constant by: batt_current_mean=%d\n",
			     info->batt.curr_mean);
		goto keep;
	}
	goto plugin;

keep:
	soc = last_ui_soc;
	*ui_soc = soc;
plugin:
	if (info->batt_status == POWER_SUPPLY_STATUS_CHARGING) {
		duration = info->charger_type == SMOOTH_CHARGER_TYPE_SLOW ? 70 : 30;
		if ((soc > last_ui_soc && now / NSEC_PER_SEC - info->plugin_time < 15) ||
		    (soc < last_ui_soc && now / NSEC_PER_SEC - info->plugin_time < duration)) {
			mca_log_info("WARNING: keep ui_soc constant by: plugin_time [down_update_duration][%d]\n",
				     duration);
			soc = last_ui_soc;
			*ui_soc = soc;
		}
	}

	if (last_ui_soc == 100 && soc <= 99 && info->keep_full_flag &&
	    info->batt.raw_soc > info->report_full_rsoc - 120) {
		mca_log_info("WARNING: set ui_soc to 100 by: keep_full_flag\n");
		*ui_soc = 100;
	} else if (last_ui_soc == 100 && soc <= 99 && info->is_eu_model &&
		   info->batt.raw_soc >= 9881 && info->batt_status == POWER_SUPPLY_STATUS_FULL) {
		mca_log_info("WARNING: set ui_soc to 100 by: POWER_SUPPLY_STATUS_FULL\n");
		*ui_soc = 100;
	}

	return true;
}

int fg_ui_soc_smooth(struct strategy_fg *info, bool prohibit_jump)
{
	static int last_ui_soc = -1;
	static s64 time_last;
	s64 now = ktime_get_coarse_boottime() / NSEC_PER_SEC;
	int ui_soc, delta, unit, def = 10, decimal;
	bool changed;

	fg_update_mapped_soc(info);
	ui_soc = info->mapped_soc;
	if (last_ui_soc == -1) {
		time_last = now;
		if (ui_soc <= 0)
			ui_soc = max(info->batt.rsoc, 1);
		last_ui_soc = ui_soc;
		return ui_soc;
	}

	if (info->smooth_full) {
		mca_log_info("start en_smooth_full soc increase per 30s\n");
		def = 30;
	}

	delta = abs(ui_soc - last_ui_soc);
	if (delta >= 1 && prohibit_jump) {
		unit = get_unit_time_low_soc(info, def);
		changed = (now - time_last) / unit > 0;
		if (ui_soc > last_ui_soc)
			ui_soc = last_ui_soc + changed;
		else if (ui_soc < last_ui_soc)
			ui_soc = last_ui_soc - changed;
		else
			ui_soc = last_ui_soc;
		mca_log_info("ui_soc: %d, last_ui_soc: %d, soc_delta: %d, soc_changed: %d, batt_mapped_soc:%d, is_eu_model=%d, soc_keep_time:%d\n",
			     ui_soc, last_ui_soc, delta, changed, info->mapped_soc,
			     info->is_eu_model, unit);
	}

	if (fg_ui_soc_process_special_conditions(info, &ui_soc, last_ui_soc, prohibit_jump,
						 ktime_get_coarse_boottime())) {
		if (info->vbatt_empty) {
			mca_log_info("WARNING: set ui_soc to 0 by: vbatt_empty\n");
			ui_soc = 0;
		} else {
			mca_battery_shutdown_check_shutdown_delay(info, &ui_soc);
			ui_soc = clamp(ui_soc, 0, 100);
		}
	}

	if (ui_soc == last_ui_soc && info->mapped_soc > ui_soc)
		decimal = 99;
	else if (ui_soc == last_ui_soc && info->mapped_soc < ui_soc)
		decimal = 0;
	else
		decimal = info->mapped_soc_decimal;
	info->real_soc_decimal = decimal;
	mca_log_info("ui_soc=%d->%d.%02d, time_now=%lld->%lld, prohibit_jump=%d\n", last_ui_soc,
		     ui_soc, decimal, time_last, now, prohibit_jump);
	if (ui_soc != last_ui_soc) {
		if (last_ui_soc == 100)
			info->keep_full_flag = false;
		time_last = now;
		last_ui_soc = ui_soc;
	}

	return ui_soc;
}

MODULE_DESCRIPTION("Strategy Fuel Gauge Smooth");
MODULE_AUTHOR("liweiwei9@xiaomi.com");
MODULE_LICENSE("GPL v2");
