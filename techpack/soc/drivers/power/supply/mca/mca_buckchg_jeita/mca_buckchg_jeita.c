// SPDX-License-Identifier: GPL-2.0-only
/*
 * Buck charger JEITA control. Selects the charge current, termination voltage and termination
 * current for the battery temperature and voltage from device tree tables and votes them to the
 * mca charging voters.
 */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_buckchg_jeita"

#define JEITA_MAX_ROWS			15
#define JEITA_COLS			8
#define JEITA_VOLT_MAX_ROWS		4
#define JEITA_VOLT_COLS			2
#define JEITA_NAME_LEN			50

#define JEITA_MONITOR_MS		3000
#define JEITA_VOTER_RETRY_MS		1000
#define JEITA_PROBE_RETRY_MAX		50
#define JEITA_PROBE_RETRY_MS		100

/* termination voltages above this are lowered by the smart charge delta */
#define JEITA_HIGH_VTERM_MV		4200
#define JEITA_HOT_RECHARGE_MV		150

#define MCA_STRATEGY_BUCKCHG		0
#define MCA_STRATEGY_WIRELESS		2
#define MCA_STRATEGY_BUCKCHG_JEITA	7
#define MCA_SMARTCHG_IF_JEITA		4
#define MCA_ADAPTER_PORT		5

enum jeita_event {
	JEITA_EVENT_USB_DISCONNECT = 0,
	JEITA_EVENT_USB_CONNECT = 1,
	JEITA_EVENT_WLS_DISCONNECT = 2,
	JEITA_EVENT_WLS_CONNECT = 3,
	JEITA_EVENT_CURR_REDUCE = 55,
};

enum jeita_status {
	JEITA_STATUS_FFC_ITERM = 14,
	JEITA_STATUS_NORMAL_VTERM = 15,
	JEITA_STATUS_VTERM = 16,
};

struct mca_hwid {
	u32 rsvd;
	u32 country_version;
};

struct mca_votable;

struct jeita_volt_para {
	int vbat;
	int curr;
};

struct jeita_para {
	int temp_low;
	int temp_high;
	int low_hys;
	int high_hys;
	int max_curr;
	int vterm;
	int iterm;
	int volt_cnt;
	struct jeita_volt_para *volt;
};

struct jeita_baa_para {
	int idx;
	int temp_low;
	int temp_high;
	int vterm;
	int iterm;
};

struct mca_smartchg_if_ops {
	int type;
	void *data;
	int (*set_delta_fv)(void *data, int delta);
	void *rsvd[6];
	int (*update_baa_para)(void *data, u8 *buf, int ffc_cnt, int cnt);
	void *rsvd2;
};

struct mca_buckchg_jeita {
	struct device *dev;
	int online;
	int usb_online;
	int wls_online;
	int voter_ok;
	int curr_reduce;
	u32 vbat_high_hyst;
	u32 vbat_low_hyst;
	u32 vbat_low_cold_hyst;
	u32 vterm_buffer;
	struct delayed_work monitor_work;
	struct mca_votable *chg_enable_votable;
	struct mca_votable *fcc_votable;
	struct mca_votable *vterm_votable;
	struct mca_votable *iterm_votable;
	int cur_index;
	int chg_curr;
	int jeita_cnt;
	int ffc_cnt;
	struct jeita_para *jeita;
	struct jeita_para *ffc;
	int delta_fv;
	bool baa_update;
	int last_hot_vterm;
	int jeita_vterm;
	u32 support_weak_chg_vterm;
	u32 weak_delta_vterm;
	u32 weak_iterm;
	int last_chg_curr;
	int last_fastcharge;
	int last_adapter_type;
};

extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows,
				       int cols) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx,
				      const char **str) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_smartchg_is_extreme_cold_enabled(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_voltage(int *volt) __weak;
extern int strategy_class_fg_get_fastcharge(void) __weak;
extern int protocol_class_get_adapter_type(int port, int *type) __weak;
extern int platform_fg_ops_get_device_name(int role, const char **name) __weak;
extern int platform_fg_ops_get_batt_cell_info(int role, const char **name) __weak;

static int jeita_find_index(struct jeita_para *tbl, int cnt, int temp)
{
	int i;

	for (i = 0; i < cnt; i++)
		if (temp >= tbl[i].temp_low && temp < tbl[i].temp_high)
			break;

	return i;
}

/*
 * Current limit for the battery voltage: the first step whose voltage is not below vbat, or the
 * lowest current of the table when vbat is above every step.
 */
static int jeita_volt_curr(struct jeita_para *para, int vbat, int *vbat_index)
{
	int curr = para->max_curr;
	int i;

	for (i = 0; i < para->volt_cnt; i++) {
		if (para->volt[i].vbat >= vbat) {
			*vbat_index = i;
			return para->volt[i].curr;
		}
		curr = min(curr, para->volt[i].curr);
	}

	return curr;
}

static void mca_buckchg_jeita_update(struct mca_buckchg_jeita *info)
{
	struct jeita_para *tbl, *para, *old;
	int temp = 0, vbat = 0, adapter_type = 0;
	int fastcharge, cnt, i, vbat_index = -1, curr, eff_curr, vterm, iterm, hyst, thr;
	bool hys_affect = false, update_index = true, changed;

	if (!info->jeita) {
		mca_log_err("jeita data not ready\n");
		return;
	}
	if (strategy_class_fg_ops_get_temperature(&temp)) {
		mca_log_err("get battery temp failed\n");
		return;
	}
	/* deci-degC to degC, negative values are rounded one degree further down */
	temp = temp < 0 ? -((unsigned int)-temp / 10) - 1 : temp / 10;

	fastcharge = strategy_class_fg_get_fastcharge();
	if (strategy_class_fg_ops_get_voltage(&vbat)) {
		mca_log_err("get battery volt failed\n");
		return;
	}

	tbl = fastcharge ? info->ffc : info->jeita;
	cnt = fastcharge ? info->ffc_cnt : info->jeita_cnt;
	i = jeita_find_index(tbl, cnt, temp);
	if (i == cnt) {
		if (fastcharge)
			mca_log_err("can not find jeita fcc para\n");
		else
			mca_log_err("can not find jeita para\n");
		return;
	}
	para = &tbl[i];

	if (info->cur_index == -1 || info->baa_update) {
		info->last_chg_curr = jeita_volt_curr(para, vbat, &vbat_index);
	} else if (info->cur_index != i && fastcharge == info->last_fastcharge) {
		old = &tbl[info->cur_index];
		mca_log_info("temp_low: %d, temp_high: %d, temp: %d\n",
			     old->temp_low - old->low_hys, old->temp_high + old->high_hys, temp);
		if (i <= info->cur_index) {
			thr = old->temp_low - old->low_hys;
			hys_affect = temp >= thr;
		} else if (info->cur_index || !mca_smartchg_is_extreme_cold_enabled()) {
			thr = old->temp_high + old->high_hys;
			hys_affect = temp < thr;
		}
		update_index = !hys_affect;
		if (hys_affect)
			para = old;
	}

	vbat_index = -1;
	curr = jeita_volt_curr(para, vbat, &vbat_index);
	info->chg_curr = curr;

	changed = false;
	if (info->baa_update) {
		info->baa_update = false;
		mca_log_info("BAA config data update\n");
		changed = true;
	} else if (!hys_affect && info->cur_index != i) {
		mca_log_info("jeita_index: cur_jeita_index:%d, i:%d, hys_affect:%d\n",
			     info->cur_index, i, 0);
		info->last_chg_curr = info->chg_curr;
		changed = true;
	} else if (curr < info->last_chg_curr && vbat_index != -1) {
		/* voltage rose past the previous step */
		if (vbat_index == 0 || vbat > para->volt[vbat_index - 1].vbat) {
			mca_log_info("vbat_thre[s->l]: max_chg_curr:%d, last_chg_curr:%d, vbat_index:%d\n",
				     curr, info->last_chg_curr, vbat_index);
			info->last_chg_curr = info->chg_curr;
			changed = true;
		}
	} else if (curr > info->last_chg_curr && vbat_index != -1) {
		/* voltage fell below this step by more than the hysteresis */
		hyst = (i == 1 || i == 2 || (i == 3 && hys_affect)) ?
		       info->vbat_low_cold_hyst : info->vbat_low_hyst;
		if (vbat < para->volt[vbat_index].vbat - hyst) {
			mca_log_info("vbat_thre[l->s]: max_chg_curr:%d, last_chg_curr:%d, vbat_index:%d, vbat:%d\n",
				     curr, info->last_chg_curr, vbat_index, vbat);
			info->last_chg_curr = info->chg_curr;
			changed = true;
		}
	}

	vterm = para->vterm;
	iterm = para->iterm;
	if (info->support_weak_chg_vterm) {
		protocol_class_get_adapter_type(MCA_ADAPTER_PORT, &adapter_type);
		if (adapter_type != info->last_adapter_type) {
			changed = true;
			info->last_adapter_type = adapter_type;
		}
		/* adapter types 1 to 4 are the weak standard chargers */
		if (adapter_type >= 1 && adapter_type <= 4 && para->iterm > info->weak_iterm) {
			iterm = info->weak_iterm;
			vterm = para->vterm - info->weak_delta_vterm;
		}
	}
	info->jeita_vterm = vterm;
	mca_log_info("current vfloat from batt spec is %d", vterm);

	if (vterm > JEITA_HIGH_VTERM_MV) {
		vterm -= info->delta_fv;
		mca_vote(info->chg_enable_votable, "jeita-hot", true, 1);
		if (vterm != info->last_hot_vterm) {
			mca_vote(info->vterm_votable, "jeita", true, vterm);
			info->last_hot_vterm = vterm;
		}
	} else if (vbat >= vterm - (int)info->vterm_buffer) {
		mca_vote(info->chg_enable_votable, "jeita-hot", true, 0);
	} else if (vbat < vterm - JEITA_HOT_RECHARGE_MV) {
		mca_vote(info->chg_enable_votable, "jeita-hot", true, 1);
	}

	eff_curr = info->chg_curr;
	if (info->curr_reduce)
		eff_curr = eff_curr * 8 / 10;
	mca_log_info("cur index %d/%d last_chg_curr %d chg_curr %d/%d fastcharge %d jeita_vterm %d jeita_iterm %d vterm %d delta_fv %d hys_affect %d, vterm_buffer %d\n",
		     i, info->cur_index, info->last_chg_curr, info->chg_curr, eff_curr, fastcharge,
		     para->vterm, para->iterm, vterm, info->delta_fv, hys_affect,
		     info->vterm_buffer);
	info->last_fastcharge = fastcharge;
	mca_vote(info->chg_enable_votable, "jeita", true, eff_curr != 0);
	if (!changed)
		return;

	if (update_index)
		info->cur_index = i;
	mca_vote(info->fcc_votable, "jeita", true, eff_curr);
	mca_vote(info->vterm_votable, "jeita", true, vterm);
	mca_vote(info->iterm_votable, "jeita", true, iterm);
}

static void mca_buckchg_jeita_init_voter(struct mca_buckchg_jeita *info)
{
	info->chg_enable_votable = mca_find_votable("chg_enable");
	if (!info->chg_enable_votable)
		return;
	info->fcc_votable = mca_find_votable("buck_charge_curr");
	if (!info->fcc_votable)
		return;
	info->vterm_votable = mca_find_votable("term_volt");
	if (!info->vterm_votable)
		return;
	info->iterm_votable = mca_find_votable("term_curr");
	if (!info->iterm_votable)
		return;
	info->voter_ok = 1;
}

static void mca_buckchg_jeita_monitor_work(struct work_struct *work)
{
	struct mca_buckchg_jeita *info = container_of(to_delayed_work(work),
						      struct mca_buckchg_jeita, monitor_work);
	unsigned int delay = JEITA_MONITOR_MS;

	if (!info->voter_ok) {
		mca_buckchg_jeita_init_voter(info);
		if (!info->voter_ok) {
			mca_log_info("voter not ok\n");
			delay = JEITA_VOTER_RETRY_MS;
			goto requeue;
		}
	}

	if (!info->online) {
		mca_log_info("adapter is plugout\n");
		return;
	}

	mca_buckchg_jeita_update(info);

requeue:
	schedule_delayed_work(&info->monitor_work, msecs_to_jiffies(delay));
}

static int mca_buckchg_jeita_process_event(int event, int value, void *data)
{
	struct mca_buckchg_jeita *info = data;
	int online;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);
	switch (event) {
	case JEITA_EVENT_USB_DISCONNECT:
		info->usb_online = 0;
		break;
	case JEITA_EVENT_USB_CONNECT:
		info->usb_online = 1;
		break;
	case JEITA_EVENT_WLS_DISCONNECT:
		info->wls_online = 0;
		break;
	case JEITA_EVENT_WLS_CONNECT:
		info->wls_online = 1;
		break;
	case JEITA_EVENT_CURR_REDUCE:
		info->curr_reduce = value;
		break;
	default:
		break;
	}

	online = info->usb_online || info->wls_online;
	if (info->online == online)
		return 0;

	info->online = online;
	if (!online) {
		cancel_delayed_work_sync(&info->monitor_work);
		return 0;
	}

	info->cur_index = -1;
	info->chg_curr = 0;
	cancel_delayed_work_sync(&info->monitor_work);
	schedule_delayed_work(&info->monitor_work, 0);

	return 0;
}

static int jeita_get_temp(int *temp)
{
	if (strategy_class_fg_ops_get_temperature(temp))
		return -1;
	*temp /= 10;

	return 0;
}

static int mca_strategy_buckchg_jeita_get_status(int status, void *value, void *data)
{
	struct mca_buckchg_jeita *info = data;
	int *val = value;
	int temp = 0, i;

	if (!val || !info)
		return -1;

	switch (status) {
	case JEITA_STATUS_VTERM:
		*val = info->jeita_vterm;
		return 0;
	case JEITA_STATUS_NORMAL_VTERM:
		*val = 0;
		if (jeita_get_temp(&temp)) {
			mca_log_err("get battery temp failed\n");
			return 0;
		}
		i = jeita_find_index(info->jeita, info->jeita_cnt, temp);
		if (i == info->jeita_cnt)
			mca_log_err("can not find jeita para\n");
		else
			*val = info->jeita[i].vterm;
		return 0;
	case JEITA_STATUS_FFC_ITERM:
		*val = 0;
		if (jeita_get_temp(&temp)) {
			mca_log_err("get battery temp failed\n");
			return 0;
		}
		i = jeita_find_index(info->ffc, info->ffc_cnt, temp);
		if (i == info->ffc_cnt)
			mca_log_err("can not find jeita fcc para\n");
		else
			*val = info->ffc[i].iterm;
		return 0;
	default:
		return -1;
	}
}

static int mca_jeita_smartchg_delta_fv_callback(void *data, int delta)
{
	struct mca_buckchg_jeita *info = data;

	if (!info)
		return -1;

	info->delta_fv = delta;
	mca_log_err("effective_result: %d\n", delta);

	return 0;
}

static void jeita_baa_update_para(struct jeita_para *para, struct jeita_baa_para *baa)
{
	mca_log_info("jeita_term_para idx: %d, temp: %d:%d => %d:%d, vterm: %d => %d, iterm: %d => %d\n",
		     baa->idx, baa->temp_low, baa->temp_high, para->temp_low, para->temp_high,
		     para->vterm, baa->vterm, para->iterm, baa->iterm);
	para->vterm = baa->vterm;
	para->iterm = baa->iterm;
	if (para->volt_cnt < 1)
		return;

	/* the last voltage step ends at the termination voltage */
	mca_log_info("volt_data[%d].voltage: %d => %d\n", para->volt_cnt - 1,
		     para->volt[para->volt_cnt - 1].vbat, para->vterm);
	para->volt[para->volt_cnt - 1].vbat = para->vterm;
}

/* buf holds ffc_cnt entries for the fast charge table followed by cnt for the normal table */
static int mca_buckchg_jeita_smartchg_update_baa_para(void *data, u8 *buf, int ffc_cnt, int cnt)
{
	struct jeita_baa_para *para = (struct jeita_baa_para *)buf;
	struct mca_buckchg_jeita *info = data;
	int i;

	if (!info || !para) {
		mca_log_err("data or baa_para is NULL\n");
		return -1;
	}

	for (i = 0; i < ffc_cnt; i++, para++) {
		if (para->idx < 0 || para->idx >= info->ffc_cnt)
			mca_log_err("jeita_para.fcc_size: %d, invalid idx: %d\n", info->ffc_cnt,
				    para->idx);
		else
			jeita_baa_update_para(&info->ffc[para->idx], para);
	}
	for (i = 0; i < cnt; i++, para++) {
		if (para->idx < 0 || para->idx >= info->jeita_cnt)
			mca_log_err("jeita_para.size: %d, invalid idx: %d\n", info->jeita_cnt,
				    para->idx);
		else
			jeita_baa_update_para(&info->jeita[para->idx], para);
	}
	info->baa_update = true;

	return 0;
}

static struct mca_smartchg_if_ops jeita_smartchg_if_ops = {
	.type = MCA_SMARTCHG_IF_JEITA,
	.set_delta_fv = mca_jeita_smartchg_delta_fv_callback,
	.update_baa_para = mca_buckchg_jeita_smartchg_update_baa_para,
};

static int mca_buckchg_parse_volt_para(struct device *dev, struct device_node *np,
				       const char *name, struct jeita_para *para)
{
	const char *str;
	int count, i, *val;

	if (!strcmp(name, "null"))
		return 0;

	count = mca_parse_dts_count_strings(np, name, JEITA_VOLT_MAX_ROWS, JEITA_VOLT_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed\n", name);
		return -1;
	}

	para->volt_cnt = count / JEITA_VOLT_COLS;
	para->volt = devm_kcalloc(dev, para->volt_cnt, sizeof(*para->volt), GFP_KERNEL);
	if (!para->volt)
		return -ENOMEM;

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;
		val = i % JEITA_VOLT_COLS ? &para->volt[i / JEITA_VOLT_COLS].curr :
					    &para->volt[i / JEITA_VOLT_COLS].vbat;
		if (kstrtoint(str, 10, val))
			return -1;
	}

	for (i = 0; i < para->volt_cnt; i++)
		mca_log_debug("volt_para %d %d\n", para->volt[i].vbat, para->volt[i].curr);

	return 0;
}

static int mca_buckchg_jeita_parse_table(struct device *dev, struct device_node *np,
					 const char *name, struct jeita_para **out, int *out_cnt)
{
	struct jeita_para *tbl, *p;
	const char *str;
	int count, cnt, i, ret, *field;

	count = mca_parse_dts_count_strings(np, name, JEITA_MAX_ROWS, JEITA_COLS);
	if (count < 0)
		return -1;

	cnt = count / JEITA_COLS;
	tbl = devm_kcalloc(dev, cnt, sizeof(*tbl), GFP_KERNEL);
	if (!tbl) {
		mca_log_err("temp para no mem\n");
		return -ENOMEM;
	}

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, name, i, &str))
			return -1;

		p = &tbl[i / JEITA_COLS];
		switch (i % JEITA_COLS) {
		case 0:
			field = &p->temp_low;
			break;
		case 1:
			field = &p->temp_high;
			break;
		case 2:
			field = &p->low_hys;
			break;
		case 3:
			field = &p->high_hys;
			break;
		case 4:
			field = &p->max_curr;
			break;
		case 5:
			field = &p->vterm;
			break;
		case 6:
			field = &p->iterm;
			break;
		default:
			ret = mca_buckchg_parse_volt_para(dev, np, str, p);
			if (ret)
				return -1;
			continue;
		}
		if (kstrtoint(str, 10, field))
			return -1;
	}

	*out = tbl;
	*out_cnt = cnt;

	return 0;
}

static int mca_buckchg_jeita_parse_para(struct mca_buckchg_jeita *info, struct device_node *np,
					const char *name)
{
	char ffc_name[JEITA_NAME_LEN];
	struct jeita_para *p;
	int ret, i;

	ret = mca_buckchg_jeita_parse_table(info->dev, np, name, &info->jeita, &info->jeita_cnt);
	if (ret) {
		if (ret != -ENOMEM)
			mca_log_err("parse jeita failed\n");
		return ret;
	}
	for (i = 0; i < info->jeita_cnt; i++) {
		p = &info->jeita[i];
		mca_log_info("jeita para %d %d %d %d %d %d %d %d\n", p->temp_low, p->temp_high,
			     p->low_hys, p->high_hys, p->max_curr, p->vterm, p->iterm,
			     p->volt_cnt);
	}

	snprintf(ffc_name, sizeof(ffc_name), "%s_ffc", name);
	mca_log_info("new name:%s\n", ffc_name);
	ret = mca_buckchg_jeita_parse_table(info->dev, np, ffc_name, &info->ffc, &info->ffc_cnt);
	if (ret) {
		if (ret != -ENOMEM)
			mca_log_err("parse jeita para ffc failed\n");
		return ret;
	}
	for (i = 0; i < info->ffc_cnt; i++) {
		p = &info->ffc[i];
		mca_log_info("jeita ffc para %d %d %d %d %d %d %d %d\n", p->temp_low, p->temp_high,
			     p->low_hys, p->high_hys, p->max_curr, p->vterm, p->iterm,
			     p->volt_cnt);
	}

	return 0;
}

static int mca_buckchg_jeita_parse_dt(struct mca_buckchg_jeita *info, struct device_node *np)
{
	struct mca_hwid *hwid = mca_get_hwid_info();
	const char *name = NULL;
	u32 weak_cfg[2] = { 0 };
	int ret;

	mca_parse_dts_u32(np, "vbat_high_hyst", &info->vbat_high_hyst, 50);
	mca_parse_dts_u32(np, "vterm_buffer", &info->vterm_buffer, 20);
	mca_parse_dts_u32(np, "vbat_low_hyst", &info->vbat_low_hyst, 50);
	mca_parse_dts_u32(np, "vbat_low_cold_hyst", &info->vbat_low_cold_hyst, 50);

	if (hwid && hwid->country_version && of_property_read_bool(np, "has-global-batt-para"))
		np = of_find_node_by_name(NULL, "mca_buckchg_jeita_gbl_para");
	if (!np) {
		mca_log_err("node in null\n");
		return -1;
	}

	mca_parse_dts_u32(np, "support_weak_chg_vterm", &info->support_weak_chg_vterm, 0);
	if (info->support_weak_chg_vterm) {
		ret = mca_parse_dts_u32_array(np, "weak_chg_vterm_cfg", weak_cfg, 2);
		if (ret < 0) {
			mca_log_err("parse weak_chg_vterm_cfg failed %d\n", ret);
			info->support_weak_chg_vterm = 0;
		} else {
			info->weak_delta_vterm = weak_cfg[0];
			info->weak_iterm = weak_cfg[1];
			mca_log_info("weak_chg_vterm: delta_vterm=%d, iterm=%d\n", weak_cfg[0],
				     weak_cfg[1]);
		}
	}

	if (of_property_read_bool(np, "has-tmp-batt-para")) {
		platform_fg_ops_get_device_name(0, &name);
		if (!name) {
			mca_log_err("get device name fail, wait for it\n");
			return -EINVAL;
		}
		mca_log_err("device name: %s\n", name);
		if (!strcmp(name, "2@BP")) {
			np = of_find_node_by_name(NULL, "mca_buckchg_jeita_tmp_para");
			if (!np) {
				mca_log_err("has-tmp-batt-para node in null\n");
				return -1;
			}
		}
	}

	if (of_property_read_bool(np, "has-second-batt-para")) {
		name = NULL;
		platform_fg_ops_get_batt_cell_info(0, &name);
		if (!name) {
			mca_log_err("get main cell name fail\n");
			return -EINVAL;
		}
		mca_log_err("main_cell_name %s\n", name);
		if (!strcmp(name, "lwn")) {
			np = of_find_node_by_name(NULL, "mca_buckchg_jeita_second_para");
			if (!np) {
				mca_log_err("has-second-batt-para node in null\n");
				return -1;
			}
		}
	}

	return mca_buckchg_jeita_parse_para(info, np, "jeita_para");
}

static int mca_buckchg_jeita_probe(struct platform_device *pdev)
{
	static int parse_dt_cnt;
	struct mca_buckchg_jeita *info;
	int ret;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);

	ret = mca_buckchg_jeita_parse_dt(info, pdev->dev.of_node);
	if (ret) {
		mca_log_err("parse dts failed, ret: %d\n", ret);
		/* without tables the driver still runs and reports missing data */
		if (ret != -1) {
			parse_dt_cnt++;
			dev_err(&pdev->dev, "%s buckchg_jeita parse_dt_cnt = %d\n", __func__,
				parse_dt_cnt);
			msleep(JEITA_PROBE_RETRY_MS);
			return parse_dt_cnt >= JEITA_PROBE_RETRY_MAX ? -EPERM : -EPROBE_DEFER;
		}
	}

	INIT_DELAYED_WORK(&info->monitor_work, mca_buckchg_jeita_monitor_work);
	mca_buckchg_jeita_init_voter(info);
	mca_strategy_ops_register(MCA_STRATEGY_BUCKCHG_JEITA, mca_buckchg_jeita_process_event,
				  mca_strategy_buckchg_jeita_get_status, NULL, info);
	jeita_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&jeita_smartchg_if_ops);

	mca_strategy_func_get_status(MCA_STRATEGY_BUCKCHG, 0, &info->usb_online);
	mca_strategy_func_get_status(MCA_STRATEGY_WIRELESS, 0, &info->wls_online);
	info->online = info->usb_online || info->wls_online;
	if (info->online)
		schedule_delayed_work(&info->monitor_work, 0);
	else if (!info->voter_ok)
		schedule_delayed_work(&info->monitor_work, msecs_to_jiffies(JEITA_VOTER_RETRY_MS));

	mca_log_err("probe ok\n");

	return 0;
}

static void mca_buckchg_jeita_remove(struct platform_device *pdev)
{
	struct mca_buckchg_jeita *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->monitor_work);
}

static void mca_buckchg_jeita_shutdown(struct platform_device *pdev)
{
	struct mca_buckchg_jeita *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->monitor_work);
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,buckchg_jeita" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver mca_buckchg_jeita_driver = {
	.driver = {
		.name = "mca_buckchg_jeita",
		.of_match_table = match_table,
	},
	.probe = mca_buckchg_jeita_probe,
	.remove = mca_buckchg_jeita_remove,
	.shutdown = mca_buckchg_jeita_shutdown,
};
module_platform_driver(mca_buckchg_jeita_driver);

MODULE_DESCRIPTION("buckchg jeita");
MODULE_LICENSE("GPL v2");
