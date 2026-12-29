// SPDX-License-Identifier: GPL-2.0-only
/*
 * mca_battery_safe.c
 *
 * Battery internal short and lithium plating data collection.
 */

#include <linux/kernel.h>
#include <linux/delay.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include "mca_strategy_fg.h"

#ifndef MCA_LOG_TAG
#define MCA_LOG_TAG "mca_battery_safe"
#endif

#define ISC_UEVENT_LEN			500
#define ISC_START_COUNT			20
#define ISC2_START_COUNT		1
#define ISC2_RESTART_COUNT		4
#define ISC2_DELTA_CURR_MAX		29
#define ISC2_DELTA_TEMP_MAX		9
#define ISC2_RESAMPLE_MAX		2
#define ISC2_POINT_DONE_MAX		3
#define LI_PLATING_REPORT_PARTS		3
#define LI_PLATING_CURR_HIGH		100999

void stop_isc_detect_work(struct isc_detect_info *isc)
{
	if (!isc->running)
		return;

	isc->running = false;
	isc->need_stop = false;
	isc->reserved = 0;
	isc->sample_index = 0;
	isc->count = 0;
	isc->state = 0;
	mca_log_info("stop isc detect work");
}

static void isc_do_point_sample(struct isc_detect_info *isc)
{
	struct isc_sample *s;
	int curr = 0, volt = 0, temp = 0, ret, row, col;

	ret = platform_fg_ops_get_curr(FG_MASTER, &curr);
	ret |= platform_fg_ops_get_volt(FG_MASTER, &volt);
	ret |= platform_fg_ops_get_temp(FG_MASTER, &temp);
	if (ret) {
		temp = 0;
		volt = 0;
		curr = 0;
		mca_log_err("get curr/volt/temp failed");
	}

	row = isc->sample_index / ISC_SAMPLE_COLS;
	col = isc->sample_index % ISC_SAMPLE_COLS;
	isc->sample_index++;
	s = &isc->samples[row][col];
	s->volt = volt;
	s->curr = curr / 1000;
	s->temp = temp / 10;
	mca_log_info("sample [%d][%d] collected: temp=%d, volt=%d, curr=%d", row, col, s->temp,
		     s->volt, s->curr);
}

static void report_isc_data(struct isc_detect_info *isc)
{
	struct mca_event_uevent uevent;
	char buf[ISC_UEVENT_LEN];
	int row, col, len;

	for (row = 0; row < ISC_SAMPLE_ROWS; row++) {
		memset(buf, 0, sizeof(buf));
		len = scnprintf(buf, sizeof(buf), "%s:%d-%d:", "BATTERY_SAFE_REPORT=ISC_det", row,
				1);
		for (col = 0; col < ISC_SAMPLE_COLS; col++)
			len += scnprintf(buf + len, sizeof(buf) - len, "p=%d,t=%d,v=%d,i=%d,", col,
					 isc->samples[row][col].temp, isc->samples[row][col].volt,
					 isc->samples[row][col].curr);
		buf[len - 1] = 0;
		uevent.msg = buf;
		uevent.len = len;
		mca_event_report_uevent(&uevent);
		mca_log_info("%s", buf);
	}
}

void strategy_isc_detect_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg, isc_detect_work.work);
	struct isc_detect_info *isc = &info->isc1;
	static bool interval_ms;

	if (!info->usb_online && !info->wls_online) {
		isc->need_stop = true;
		mca_log_info("adapter not present, stop work");
		goto out;
	}

	if (isc->need_stop) {
		mca_log_info("need_stop flag set, stop work");
		goto out;
	}

	mca_log_info("count:%d, state:%d", isc->count, isc->state);
	switch (isc->state) {
	case ISC_STATE_WAIT:
		if (isc->count >= ISC_START_COUNT) {
			isc->count = 0;
			isc->state = ISC_STATE_SAMPLE;
			interval_ms = true;
			mca_log_info("start to sample");
			goto out;
		}
		break;
	case ISC_STATE_SAMPLE:
		if (isc->count > 4 || !isc->count) {
			isc->count = 0;
			if (isc->sample_index >= ISC_SAMPLE_ROWS * ISC_SAMPLE_COLS) {
				isc->need_stop = true;
				goto out;
			}
			isc_do_point_sample(isc);
			if (isc->sample_index >= 1 && !(isc->sample_index % ISC_SAMPLE_COLS)) {
				if (isc->sample_index < ISC_SAMPLE_ROWS * ISC_SAMPLE_COLS) {
					isc->state = ISC_STATE_WAIT;
					interval_ms = false;
					mca_log_info("new average point [%d] started",
						     isc->sample_index > 4);
				} else {
					isc->need_stop = true;
					report_isc_data(isc);
					mca_log_info("all samples collected. Stopping.");
				}
			}
		}
		break;
	default:
		mca_log_info("invalid state %d", isc->state);
		isc->need_stop = true;
		goto out;
	}
	isc->count++;

out:
	if (isc->need_stop)
		stop_isc_detect_work(isc);
	else
		queue_delayed_work(system_wq, &info->isc_detect_work,
				   msecs_to_jiffies(interval_ms ? 1000 : 60000));
}

void mca_strategy_start_isc_detect_2_work(void *data)
{
	struct strategy_fg *info = data;

	if (info->screen_on) {
		mca_log_info("screen_on stop isc_detect_2 work");
		return;
	}

	info->isc2.running = true;
	info->isc2.count++;
	mca_log_info("start isc_detect_2 work");
	queue_delayed_work(system_wq, &info->isc_detect_2_work, msecs_to_jiffies(1800000));
}

void stop_isc_detect_2_work(struct isc_detect_info *isc)
{
	if (!isc->running)
		return;

	isc->running = false;
	isc->need_stop = false;
	isc->reserved = 0;
	isc->sample_index = 0;
	isc->count = 0;
	isc->state = 0;
	mca_log_info("stop isc_detect_2 work");
}

static void isc_do_point_sample_2(struct isc_detect_info *isc)
{
	struct isc_sample *s;
	int curr = 0, volt = 0, temp = 0, ret, row, col, idx, i, cnt;
	int avg_curr[ISC_SAMPLE_ROWS] = { 0 }, avg_temp[ISC_SAMPLE_ROWS] = { 0 };
	int delta_i, delta_t;
	s64 now;

	ret = platform_fg_ops_get_curr(FG_MASTER, &curr);
	ret |= platform_fg_ops_get_volt(FG_MASTER, &volt);
	ret |= platform_fg_ops_get_temp(FG_MASTER, &temp);
	if (ret) {
		mca_log_err("get curr/volt/temp failed\n");
		curr = 0;
		temp = 0;
		volt = 0;
	}

	idx = isc->sample_index;
	row = idx / ISC_SAMPLE_COLS;
	col = idx % ISC_SAMPLE_COLS;
	now = ktime_get_coarse_boottime();
	s = &isc->samples[row][col];
	s->temp = temp / 10;
	s->volt = volt;
	s->curr = curr / 1000;
	s->time = now / NSEC_PER_SEC;
	isc->sample_index++;
	if (col != ISC_SAMPLE_COLS - 1)
		goto done;

	platform_fg_ops_get_cc_coulomb_integral(FG_MASTER, &s->cc);
	if (row != 1)
		goto done;

	for (i = 0; i < ISC_SAMPLE_ROWS; i++) {
		int sum_t = 0, sum_i = 0, j;

		for (j = 0; j < ISC_SAMPLE_COLS; j++) {
			sum_t += isc->samples[i][j].temp;
			sum_i += isc->samples[i][j].curr;
		}
		avg_temp[i] = sum_t / ISC_SAMPLE_COLS;
		avg_curr[i] = sum_i / ISC_SAMPLE_COLS;
		mca_log_info("avg_curr[%d]=%d, avg_temp[%d]=%d", i, avg_curr[i], i, avg_temp[i]);
	}

	delta_i = abs(avg_curr[1] - avg_curr[0]);
	delta_t = abs(avg_temp[1] - avg_temp[0]);
	if (delta_i <= ISC2_DELTA_CURR_MAX && delta_t <= ISC2_DELTA_TEMP_MAX)
		goto done;

	mca_log_info("average_point_done_cnt %d", isc->done_cnt);
	cnt = isc->done_cnt;
	if (cnt >= ISC2_RESAMPLE_MAX) {
		isc->need_stop = true;
		mca_log_info("sample not satisfy condition, exit");
		cnt = isc->done_cnt;
	}
	isc->done_cnt = cnt + 1;
	mca_log_info("ave point 2 need resample, average_point_done_cnt:%d, delta_i:%d delta_t:%d",
		     cnt + 1, delta_i, delta_t);
	isc->sample_index = ISC_SAMPLE_COLS;
	memcpy(isc->samples[0], isc->samples[1], sizeof(isc->samples[0]));
	memset(isc->samples[1], 0, sizeof(isc->samples[1]));
	return;

done:
	if (!(isc->sample_index % ISC_SAMPLE_COLS))
		isc->done_cnt++;
	mca_log_info("average_point_done_cnt %d, sample_index %d", isc->done_cnt,
		     isc->sample_index);
	mca_log_info("sample [%d][%d] collected: time=%d, temp=%d, volt=%d, curr=%d", row, col,
		     (int)s->time, s->temp, s->volt, s->curr);
}

static void report_isc_data_2(struct isc_detect_info *isc)
{
	struct mca_event_uevent uevent;
	char buf[ISC_UEVENT_LEN] = { 0 };
	int qmax = 0, row, col, len;

	platform_fg_ops_get_batt_qmax(FG_MASTER, &qmax);
	len = scnprintf(buf, sizeof(buf), "%s:%d-%d:", "BATTERY_SAFE_REPORT=ISC_det_2", 0, 2);
	len += scnprintf(buf + len, sizeof(buf) - len, "qmax=%d,d_t=%d,", qmax,
			 (int)(isc->samples[1][0].time - isc->samples[0][0].time));
	len += scnprintf(buf + len, sizeof(buf) - len, "p=%d,cc=%d,", 0,
			 isc->samples[0][ISC_SAMPLE_COLS - 1].cc);
	len += scnprintf(buf + len, sizeof(buf) - len, "p=%d,cc=%d,", 1,
			 isc->samples[1][ISC_SAMPLE_COLS - 1].cc);
	uevent.msg = buf;
	uevent.len = len;
	mca_event_report_uevent(&uevent);
	mca_log_info("%s", buf);

	for (row = 0; row < ISC_SAMPLE_ROWS; row++) {
		memset(buf, 0, sizeof(buf));
		len = scnprintf(buf, sizeof(buf), "%s:%d-%d:", "BATTERY_SAFE_REPORT=ISC_det_2",
				row + 1, 2);
		for (col = 0; col < ISC_SAMPLE_COLS; col++)
			len += scnprintf(buf + len, sizeof(buf) - len, "p=%d,t=%d,v=%d,i=%d,", col,
					 isc->samples[row][col].temp, isc->samples[row][col].volt,
					 isc->samples[row][col].curr);
		buf[len - 1] = 0;
		uevent.msg = buf;
		uevent.len = len;
		mca_event_report_uevent(&uevent);
		mca_log_info("%s", buf);
	}
}

void strategy_isc_detect_2_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg, isc_detect_2_work.work);
	struct isc_detect_info *isc = &info->isc2;
	static bool interval_ms;
	int idx;

	if (info->usb_online || info->wls_online) {
		isc->need_stop = true;
		mca_log_info("power present, stop work");
		goto out;
	}

	if (isc->need_stop) {
		mca_log_info("need_stop set, stop work");
		goto out;
	}

	mca_log_info("count:%d, state:%d", isc->count, isc->state);
	switch (isc->state) {
	case ISC_STATE_WAIT:
		if (isc->count >= (isc->done_cnt ? ISC2_RESTART_COUNT : ISC2_START_COUNT)) {
			isc->count = 0;
			isc->state = ISC_STATE_SAMPLE;
			interval_ms = true;
			mca_log_info("start to sample");
			goto out;
		}
		break;
	case ISC_STATE_SAMPLE:
		if (isc->count > 4 || !isc->count) {
			isc->count = 0;
			if (isc->sample_index >= ISC_SAMPLE_ROWS * ISC_SAMPLE_COLS) {
				isc->need_stop = true;
				goto out;
			}
			isc_do_point_sample_2(isc);
			idx = isc->sample_index;
			if (idx >= 1 && !(idx % ISC_SAMPLE_COLS) && !isc->need_stop) {
				if (idx <= 9 && isc->done_cnt < ISC2_POINT_DONE_MAX) {
					isc->state = ISC_STATE_WAIT;
					interval_ms = false;
					mca_log_info("new average point [%d] start", idx > 4);
				} else {
					isc->need_stop = true;
					report_isc_data_2(isc);
					mca_log_info("all samples collected. Stopping. ave point cnt:%d",
						     isc->done_cnt);
				}
			}
		}
		break;
	default:
		mca_log_info("invalid state %d", isc->state);
		isc->need_stop = true;
		goto out;
	}
	isc->count++;

out:
	if (isc->need_stop)
		stop_isc_detect_2_work(isc);
	else
		queue_delayed_work(system_wq, &info->isc_detect_2_work,
				   msecs_to_jiffies(interval_ms ? 1000 : 1800000));
}

int mca_strategy_check_li_plating(void *data)
{
	struct strategy_fg *info = data;
	struct li_plating_info *li = &info->li_plating;
	int temp = info->batt.temp, wls = 0, state = 0;

	mca_strategy_func_get_status(STRATEGY_CP, CP_STATUS_WLS, &wls);
	mca_strategy_func_get_status(wls ? STRATEGY_WIRELESS : STRATEGY_QUICKCHG, QC_STATUS_STATE,
				     &state);
	if (li->running || temp < 150 || info->fastcharge || state == 1 || li->stopped)
		return 0;

	mca_log_info("cc:%d, detecting:%d, full_cnt:%d, temp:%d, rsoc:%d", info->batt.cyclecount,
		     0, li->full_count, temp / 10, info->batt.rsoc);
	if (!li->running && !li->full_count && temp >= 160 && info->batt.rsoc >= 96) {
		li->state = 0;
		li->count = 0;
		li->running = true;
		memset(li->samples1, 0, sizeof(li->samples1));
		memset(li->samples2, 0, sizeof(li->samples2));
		queue_delayed_work(system_wq, &info->li_plating_work, 250);
		mca_log_info("li_plating_det start detect work");
	}

	return 0;
}

void stop_li_plating_detect_work(struct li_plating_info *li)
{
	if (!li->running)
		return;

	li->state = 0;
	li->before_full_index = 0;
	li->running = false;
	li->full_count = 0;
	li->count = 0;
	li->stopped = true;
	memset(li->samples1, 0, sizeof(li->samples1));
	memset(li->samples2, 0, sizeof(li->samples2));
	mca_log_info("stop li_plating_detect work");
}

static void report_li_plating_data(struct li_plating_info *li)
{
	struct mca_event_uevent uevent;
	struct isc_sample *s = &li->samples1[li->before_full_index];
	char buf[ISC_UEVENT_LEN] = { 0 };
	int len = 0, part = 1, i;

	uevent.len = snprintf(buf, sizeof(buf), "%s:%d-%d:t=%d,v=%d,i=%d",
			      "BATTERY_SAFE_REPORT=Li_plating", 0, LI_PLATING_REPORT_PARTS,
			      s->temp, s->volt, s->curr);
	uevent.msg = buf;
	mca_event_report_uevent(&uevent);
	mca_log_info("%s", buf);
	memset(buf, 0, sizeof(buf));
	msleep(100);

	for (i = 0; i < LI_PLATING_SAMPLES2; i++) {
		if (!(i % 10))
			len = scnprintf(buf, sizeof(buf), "%s:%d-%d:",
					"BATTERY_SAFE_REPORT=Li_plating", part++,
					LI_PLATING_REPORT_PARTS);
		len += scnprintf(buf + len, sizeof(buf) - len, "p=%d,t=%d,v=%d,i=%d,", i,
				 li->samples2[i].temp, li->samples2[i].volt, li->samples2[i].curr);
		if ((i + 1) % 10)
			continue;
		if (len >= 1 && buf[len - 1] == ',') {
			len--;
			buf[len] = 0;
		}
		uevent.msg = buf;
		uevent.len = len;
		mca_event_report_uevent(&uevent);
		mca_log_info("%s", buf);
		msleep(100);
	}
}

void strategy_li_plating_work(struct work_struct *work)
{
	struct strategy_fg *info = container_of(work, struct strategy_fg, li_plating_work.work);
	struct li_plating_info *li = &info->li_plating;
	struct isc_sample *s;
	int curr = 0, volt = 0, temp = 0, ret, idx;

	if (!info->usb_online && !info->wls_online) {
		mca_log_info("no power present, stop work");
		goto stop;
	}

	mca_log_info("full_cnt:%d, state:%d, before_full_index:%d", li->full_count, li->state,
		     li->before_full_index);
	if (li->full_count == 1 && li->state == 0) {
		li->count = 0;
		li->state = 1;
	}

	ret = platform_fg_ops_get_curr(FG_MASTER, &curr);
	ret |= platform_fg_ops_get_volt(FG_MASTER, &volt);
	ret |= platform_fg_ops_get_temp(FG_MASTER, &temp);
	if (ret) {
		temp = 0;
		volt = 0;
		curr = 0;
		mca_log_err("get curr/volt/temp failed");
	}

	if (li->state == 1) {
		idx = li->count;
		if (idx >= LI_PLATING_SAMPLES2)
			goto stop;
		s = &li->samples2[idx];
		s->volt = volt;
		s->temp = temp / 10;
		s->curr = curr / 1000;
		mca_log_info("p2=%d, t=%d, v=%d, i=%d", idx, s->temp, s->volt, s->curr);
	} else if (li->state == 0) {
		idx = li->count % LI_PLATING_SAMPLES1;
		li->before_full_index = idx;
		s = &li->samples1[idx];
		s->volt = volt;
		s->temp = temp / 10;
		s->curr = curr / 1000;
		mca_log_info("p1=%d, t=%d, v=%d, i=%d", idx, s->temp, s->volt, s->curr);
	}

	li->count++;
	if (li->state == 1 && li->count >= LI_PLATING_SAMPLES2) {
		report_li_plating_data(li);
		mca_log_info("data collected done, stop work");
	} else if (li->state != 1 || curr <= LI_PLATING_CURR_HIGH) {
		queue_delayed_work(system_wq, &info->li_plating_work, 250);
		return;
	}

	if (li->state == 1 && curr > LI_PLATING_CURR_HIGH)
		mca_log_info("curr high, stop and clear data");
stop:
	stop_li_plating_detect_work(li);
}
