// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charging thermal limits. Maps the wired and wireless thermal levels set by
 * userspace or the cooling device to input and charge current votes from
 * device tree tables, and lowers the charge current when the battery stays hot
 * while userspace applies no thermal limit.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/thermal.h>
#include <linux/timekeeping.h>
#include <linux/workqueue.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_thermal"

#define THERMAL_MAX_LEVEL		16
#define WIRED_THERMAL_COLS		10
#define WLS_THERMAL_COLS		11
#define FLIP_THERMAL_MAX_LEVEL		15
#define SIC_SELECT_MAX			3
#define SIC_INIT_LIST_SIZE		5

#define VOTER_RETRY_MS			1000
#define STRATEGY_START_MS		10000
#define STRATEGY_MONITOR_MS		5000
/* the first limit is applied again once userspace thermal is up */
#define RERUN_LIMIT_MS			63000
#define ZERO_SPEED_BOOT_SEC		60

/* battery thermal fallback, deci-degC and percent */
#define SOFT_LIMIT_TEMP			426
#define SOFT_LIMIT_HOT_TEMP		450
#define SOFT_RESTORE_TEMP		405
#define SOFT_LIMIT_SOC_MAX		89
#define SOFT_LIMIT_COUNT		2
#define SOFT_LIMIT_DIV			2000
#define SOFT_LIMIT_HOT_DIV		4000
#define SOFT_LIMIT_WIRED_MIN_MA		1200
#define SIC_DETECT_CURR_DEFAULT		6600
#define SIC_QC3_INIT_FCC		6000
#define SIC_PD_POWER_THRESHOLD		67

#define MCA_STRATEGY_QUICKCHG		1
#define MCA_STRATEGY_WLS_BASIC		2
#define MCA_STRATEGY_WLS_QUICK		3
#define MCA_STRATEGY_CHARGER_THERMAL	5
#define MCA_SMARTCHG_IF_THERMAL		5
#define MCA_CHARGE_LOG_THERMAL		1
#define QC_STATUS_POWER_MAX		9
#define WLS_EVENT_THERMAL_PHONE		17
#define ADAPTER_PORT_PD			1

enum charger_thermal_event {
	THERMAL_EVENT_USB_CONNECT = 0,
	THERMAL_EVENT_USB_ONLINE = 1,
	THERMAL_EVENT_WLS_CONNECT = 2,
	THERMAL_EVENT_WLS_ONLINE = 3,
	THERMAL_EVENT_CHARGE_TYPE = 5,
	THERMAL_EVENT_SIC_UPDATE = 6,
	THERMAL_EVENT_WLS_UPDATE = 14,
	THERMAL_EVENT_DOUBLE85 = 76,
	THERMAL_EVENT_MEMORY_TEST = 78,
};

enum charger_thermal_chg_type {
	CHG_TYPE_HVDCP3_18W = 6,
	CHG_TYPE_HVDCP3_27W = 7,
	CHG_TYPE_HVDCP3P5 = 8,
	CHG_TYPE_PD_PPS = 11,
	CHG_TYPE_PD_PPS_EX = 12,
};

enum charger_thermal_attr_list {
	CHARGER_THERMAL_WIRED_CHG_CURR,
	CHARGER_THERMAL_WIRED_CHG_CURR2,
	CHARGER_THERMAL_WIRED_CTRL_LIMIT,
	CHARGER_THERMAL_WIRED_THERMAL_REMOVE,
	CHARGER_THERMAL_WIRELESS_CHG_CURR,
	CHARGER_THERMAL_WIRELESS_CTRL_LIMIT,
	CHARGER_THERMAL_WLS_QUICK_CHG_CONTROL_LIMIT,
	CHARGER_THERMAL_WIRELESS_THERMAL_REMOVE,
};

/* the wired and flip voters use the first eight columns, wireless uses the rest */
enum wired_votable_index {
	WIRED_BUCK_5V_IN,
	WIRED_BUCK_9V_IN,
	WIRED_BUCK_5V_ICH,
	WIRED_BUCK_9V_ICH,
	WIRED_DIV1_SINGLE,
	WIRED_DIV1_MULTI,
	WIRED_DIV2_SINGLE,
	WIRED_DIV2_MULTI,
	WIRED_DIV4_SINGLE,
	WIRED_DIV4_MULTI,
};

enum wls_votable_index {
	WLS_BPP_IN,
	WLS_BPPQC2_IN,
	WLS_BPPQC3_IN,
	WLS_EPP_IN,
	WLS_AUTH_20W,
	WLS_AUTH_30W,
	WLS_AUTH_50W,
	WLS_AUTH_80W,
	WLS_AUTH_VOICE_BOX,
	WLS_AUTH_MAGNET_30W,
	WLS_AUTH_XIAOMI_CAR,
};

struct mca_votable;

struct mca_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

struct mca_smartchg_if_ops {
	int type;
	void *data;
	void *rsvd[5];
	int (*super_sts)(void *data, int sts);
	void *rsvd2[3];
};

struct sic_init_para {
	int power;
	int curr;
};

struct mca_thermal_para {
	int max_level;
	int voter_ok;
	int sic_chg_curr;
	int sic_init_fcc;
	int chg_curr;
	int limit_level;
	int quick_limit_level;
	int thermal_remove;
	int wls_thermal_remove;
	int sic_detect_curr;
	bool soft_limit;
};

struct charger_thermal_info {
	struct device *dev;
	struct thermal_cooling_device *tcd;
	struct delayed_work init_voter_work;
	struct delayed_work strategy_fail_work;
	struct delayed_work rerun_limit_work;
	u32 support_wireless;
	u32 wireless_phone_level;
	int support_base_flip;
	u32 wired_flip_thermal[THERMAL_MAX_LEVEL];
	int wired_thermal[THERMAL_MAX_LEVEL][WIRED_THERMAL_COLS];
	int wireless_thermal[THERMAL_MAX_LEVEL][WLS_THERMAL_COLS];
	struct mca_votable *wired_votable[WIRED_THERMAL_COLS];
	struct mca_votable *wls_votable[WLS_THERMAL_COLS];
	struct mca_votable *flip_votable;
	struct mca_thermal_para wired;
	struct mca_thermal_para wls;
	struct mca_thermal_para flip;
	int wls_super_sts;
	const char *batt_cell_name;
	u8 pad_2072[4];
	int sic_select_count;
	const char *wired_sic_select[SIC_SELECT_MAX];
	int online;
	int wls_online;
	int real_type;
};

static_assert(sizeof(struct mca_thermal_para) == 44);
static_assert(sizeof(struct charger_thermal_info) == 2120);
static_assert(offsetof(struct charger_thermal_info, init_voter_work) == 16);
static_assert(offsetof(struct charger_thermal_info, strategy_fail_work) == 120);
static_assert(offsetof(struct charger_thermal_info, rerun_limit_work) == 224);
static_assert(offsetof(struct charger_thermal_info, support_wireless) == 328);
static_assert(offsetof(struct charger_thermal_info, support_base_flip) == 336);
static_assert(offsetof(struct charger_thermal_info, wired_flip_thermal) == 340);
static_assert(offsetof(struct charger_thermal_info, wired_thermal) == 404);
static_assert(offsetof(struct charger_thermal_info, wireless_thermal) == 1044);
static_assert(offsetof(struct charger_thermal_info, wired_votable) == 1752);
static_assert(offsetof(struct charger_thermal_info, wls_votable) == 1832);
static_assert(offsetof(struct charger_thermal_info, flip_votable) == 1920);
static_assert(offsetof(struct charger_thermal_info, wired) == 1928);
static_assert(offsetof(struct charger_thermal_info, wls) == 1972);
static_assert(offsetof(struct charger_thermal_info, flip) == 2016);
static_assert(offsetof(struct charger_thermal_info, wls_super_sts) == 2060);
static_assert(offsetof(struct charger_thermal_info, batt_cell_name) == 2064);
static_assert(offsetof(struct charger_thermal_info, sic_select_count) == 2076);
static_assert(offsetof(struct charger_thermal_info, wired_sic_select) == 2080);
static_assert(offsetof(struct charger_thermal_info, online) == 2104);
static_assert(offsetof(struct charger_thermal_info, real_type) == 2112);

extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val,
			     u32 def) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *val,
				   int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows,
				   int cols) __weak;
extern struct mca_votable *mca_find_votable(const char *name) __weak;
extern int mca_vote(struct mca_votable *votable, const char *client, bool enable,
		    int val) __weak;
extern int mca_rerun_election(struct mca_votable *votable) __weak;
extern int mca_strategy_ops_register(int type, int (*process_event)(int event, int value,
								      void *data),
				     int (*get_status)(int status, void *val, void *data),
				     void *set_config, void *data) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int mca_strategy_func_get_status(int type, int status, int *val) __weak;
extern int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops) __weak;
extern int mca_log_charge_log_register(int type, struct mca_charge_log_ops *ops,
				       void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int mca_qcom_smem_is_zero_speed(void) __weak;
extern int strategy_class_fg_ops_get_soc(void) __weak;
extern int strategy_class_fg_ops_get_temperature(int *temp) __weak;
extern int strategy_class_fg_ops_get_current(int *curr) __weak;
extern int platform_fg_ops_get_batt_cell_info(int role, const char **name) __weak;
extern int protocol_class_get_adapter_max_power(int port, int *power) __weak;
extern int protocol_class_get_adapter_pwr_max_power(int port, int *power) __weak;

/* SIC initial charge current for the PD adapter power, first entry not below it */
struct sic_init_para sic_init_list[SIC_INIT_LIST_SIZE] = {
	{ 33, 6600 },
	{ 67, 12400 },
	{ 90, 15600 },
	{ 100, 18400 },
	{ 120, 22000 },
};

static struct charger_thermal_info *g_wlscharger_thermal_info;

/* a zero table entry means no limit of its own, a zero cap means no cap */
static int mca_charger_thermal_limit(int curr, int cap)
{
	if (!curr)
		return cap;
	if (!cap)
		return curr;

	return min(curr, cap);
}

static bool mca_charger_thermal_early_boot(void)
{
	struct timespec64 ts = ktime_to_timespec64(ktime_get_boottime());

	return (u64)ts.tv_sec < ZERO_SPEED_BOOT_SEC;
}

static void mca_wireless_charger_thermal_handle_limit(struct mca_thermal_para *para,
						      int (*tbl)[WLS_THERMAL_COLS],
						      struct mca_votable **votable)
{
	struct charger_thermal_info *info = g_wlscharger_thermal_info;
	int curr[WLS_THERMAL_COLS] = { 0 };
	static bool count;
	int level, cap, i;
	bool phone_limit;

	if (!info) {
		mca_log_err("thermal info is NULL\n");
		return;
	}
	if (!para->voter_ok) {
		mca_log_err("voter is not ready\n");
		return;
	}

	level = info->wls_super_sts ? para->quick_limit_level : para->limit_level;
	if (level > para->max_level || level < 0) {
		mca_log_err("thermal level invalid\n");
		return;
	}

	phone_limit = level > (int)info->wireless_phone_level;
	mca_strategy_func_process(MCA_STRATEGY_WLS_QUICK, WLS_EVENT_THERMAL_PHONE, phone_limit);
	mca_strategy_func_process(MCA_STRATEGY_WLS_BASIC, WLS_EVENT_THERMAL_PHONE, phone_limit);

	if (!info->wls_online) {
		mca_log_info("charger is not online\n");
		return;
	}

	cap = para->chg_curr;
	if (level) {
		/* input limits without a table entry are not voted */
		for (i = WLS_BPP_IN; i <= WLS_EPP_IN; i++)
			if (tbl[level - 1][i])
				curr[i] = mca_charger_thermal_limit(tbl[level - 1][i], cap);
		for (i = WLS_AUTH_20W; i < WLS_THERMAL_COLS; i++)
			curr[i] = mca_charger_thermal_limit(tbl[level - 1][i], cap);
	} else {
		for (i = WLS_AUTH_20W; i < WLS_THERMAL_COLS; i++)
			curr[i] = cap;
	}

	if (para->wls_thermal_remove) {
		if (!count) {
			for (i = 0; i < WLS_THERMAL_COLS; i++)
				mca_vote(votable[i], "mca_wireless_thermal", false, curr[i]);
			count = true;
		}
		mca_log_err("set disable vote %d\n", count);
		return;
	}

	count = false;
	mca_log_err("set disable vote %d\n", count);
	for (i = 0; i < WLS_THERMAL_COLS; i++) {
		mca_vote(votable[i], "mca_wireless_thermal", curr[i] != 0, curr[i]);
		mca_rerun_election(votable[i]);
	}
}

int mca_set_wls_charger_thermal_remove(bool wls_thermal_remove)
{
	struct charger_thermal_info *info = g_wlscharger_thermal_info;

	if (!info)
		return -1;

	info->wls.wls_thermal_remove = wls_thermal_remove;
	mca_wireless_charger_thermal_handle_limit(&info->wls, info->wireless_thermal,
						  info->wls_votable);
	mca_log_err("set wireless thermal remove %d\n", info->wls.wls_thermal_remove);

	return 0;
}
EXPORT_SYMBOL(mca_set_wls_charger_thermal_remove);

int mca_get_wls_charger_thermal_remove(bool *wls_thermal_remove)
{
	struct charger_thermal_info *info = g_wlscharger_thermal_info;

	if (!info)
		return -1;

	*wls_thermal_remove = !!info->wls.wls_thermal_remove;

	return 0;
}
EXPORT_SYMBOL(mca_get_wls_charger_thermal_remove);

static void mca_charger_thermal_handle_limit(struct mca_thermal_para *para,
					     int (*tbl)[WIRED_THERMAL_COLS],
					     struct mca_votable **votable)
{
	struct charger_thermal_info *info = g_wlscharger_thermal_info;
	int curr[WIRED_THERMAL_COLS] = { 0 };
	static bool thermal_removed;
	int level, cap, i;
	bool skip_buck_in;

	if (!info) {
		mca_log_err("thermal info is NULL\n");
		return;
	}
	if (!para->voter_ok) {
		mca_log_err("voter is not ready\n");
		return;
	}
	if (!info->online) {
		mca_log_err("charger is not online\n");
		return;
	}

	level = para->limit_level;
	if (level > para->max_level || level < 0) {
		mca_log_err("thermal level invalid\n");
		return;
	}

	cap = para->chg_curr;
	for (i = WIRED_BUCK_5V_ICH; i < WIRED_THERMAL_COLS; i++)
		curr[i] = level ? mca_charger_thermal_limit(tbl[level - 1][i], cap) : cap;

	if (para->thermal_remove) {
		if (!thermal_removed) {
			for (i = 0; i < WIRED_THERMAL_COLS; i++)
				mca_vote(votable[i], "mca_thermal", false, curr[i]);
			thermal_removed = true;
			mca_log_err("wired thermal_removed: %d\n", thermal_removed);
		}
		return;
	}

	if (thermal_removed) {
		thermal_removed = false;
		mca_log_err("wired thermal_removed: %d\n", thermal_removed);
	}
	for (i = WIRED_BUCK_5V_ICH; i < WIRED_THERMAL_COLS; i++)
		mca_vote(votable[i], "mca_thermal", curr[i] != 0, curr[i]);

	/* the buck input limit does not apply to these adapters */
	skip_buck_in = !level || info->real_type == CHG_TYPE_HVDCP3_27W ||
		       info->real_type == CHG_TYPE_HVDCP3P5 || info->real_type == CHG_TYPE_PD_PPS ||
		       info->real_type == CHG_TYPE_PD_PPS_EX;

	if (mca_charger_thermal_early_boot() && mca_qcom_smem_is_zero_speed()) {
		mca_log_err("zero speed start, ignore thermal...cancel_iin_limit\n");
	} else if (!skip_buck_in) {
		for (i = WIRED_BUCK_5V_IN; i <= WIRED_BUCK_9V_IN; i++)
			mca_vote(votable[i], "mca_thermal", tbl[level - 1][i] != 0,
				 tbl[level - 1][i]);
		return;
	}

	mca_log_info("real_type = %d wired remove thermal for buck_in\n", info->real_type);
	mca_vote(votable[WIRED_BUCK_5V_IN], "mca_thermal", false, 0);
	mca_vote(votable[WIRED_BUCK_9V_IN], "mca_thermal", false, 0);
}

static void mca_charger_thermal_flip_handle_limit(struct mca_thermal_para *para, u32 *tbl,
						  struct mca_votable *votable)
{
	struct charger_thermal_info *info = g_wlscharger_thermal_info;
	static bool thermal_removed;
	int level = para->limit_level;
	int ret;

	if (mca_charger_thermal_early_boot()) {
		ret = mca_qcom_smem_is_zero_speed();
		if (ret) {
			mca_log_err("is_zero_speed = %d, ignore thermal...\n", ret);
			return;
		}
	}
	if (!info) {
		mca_log_err("thermal info is NULL\n");
		return;
	}
	if (!para->voter_ok) {
		mca_log_err("voter is not ready\n");
		return;
	}
	if (!info->online) {
		mca_log_err("charger is not online\n");
		return;
	}
	if (level > para->max_level || level < 0) {
		mca_log_err("thermal level invalid\n");
		return;
	}

	if (para->thermal_remove) {
		if (!thermal_removed) {
			mca_vote(votable, "mca_thermal", false, tbl[level]);
			thermal_removed = true;
			mca_log_err("wired flip thermal_removed: %d\n", thermal_removed);
		}
		return;
	}

	if (thermal_removed) {
		thermal_removed = false;
		mca_log_err("wired flip thermal_removed: %d\n", thermal_removed);
	}
	mca_vote(votable, "mca_thermal", true, tbl[level]);
}

static int mca_charger_thermal_init_wired_voter(struct charger_thermal_info *info)
{
	static const char * const names[WIRED_THERMAL_COLS] = {
		[WIRED_BUCK_5V_IN] = "buck_5v_in",
		[WIRED_BUCK_9V_IN] = "buck_9v_in",
		[WIRED_BUCK_5V_ICH] = "buck_5v_ich",
		[WIRED_BUCK_9V_ICH] = "buck_9v_ich",
		[WIRED_DIV1_SINGLE] = "div1_single",
		[WIRED_DIV1_MULTI] = "div1_multi",
		[WIRED_DIV2_SINGLE] = "div2_single",
		[WIRED_DIV2_MULTI] = "div2_multi",
		[WIRED_DIV4_SINGLE] = "div4_single",
		[WIRED_DIV4_MULTI] = "div4_multi",
	};
	/* lookup order of the votables */
	static const u8 order[WIRED_THERMAL_COLS] = {
		WIRED_BUCK_5V_IN, WIRED_BUCK_5V_ICH, WIRED_BUCK_9V_IN, WIRED_BUCK_9V_ICH,
		WIRED_DIV1_SINGLE, WIRED_DIV1_MULTI, WIRED_DIV2_SINGLE, WIRED_DIV2_MULTI,
		WIRED_DIV4_SINGLE, WIRED_DIV4_MULTI,
	};
	int i;

	if (info->wired.voter_ok)
		return 0;

	for (i = 0; i < WIRED_THERMAL_COLS; i++) {
		info->wired_votable[order[i]] = mca_find_votable(names[order[i]]);
		if (!info->wired_votable[order[i]]) {
			mca_log_info("init wire voter failed\n");
			return -1;
		}
	}
	info->wired.voter_ok = 1;

	return 0;
}

static int mca_charger_thermal_init_wireless_voter(struct charger_thermal_info *info)
{
	static const char * const names[WLS_THERMAL_COLS] = {
		[WLS_BPP_IN] = "wireless_bpp_in",
		[WLS_BPPQC2_IN] = "wireless_bppqc2_in",
		[WLS_BPPQC3_IN] = "wireless_bppqc3_in",
		[WLS_EPP_IN] = "wireless_epp_in",
		[WLS_AUTH_20W] = "wireless_auth_20w",
		[WLS_AUTH_30W] = "wireless_auth_30w",
		[WLS_AUTH_50W] = "wireless_auth_50w",
		[WLS_AUTH_80W] = "wireless_auth_80w",
		[WLS_AUTH_VOICE_BOX] = "wireless_auth_voice_box",
		[WLS_AUTH_MAGNET_30W] = "wireless_auth_magnet_30w",
		[WLS_AUTH_XIAOMI_CAR] = "wireless_auth_xiaomi_car",
	};
	int i;

	if (info->wls.voter_ok)
		return 0;

	for (i = 0; i < WLS_THERMAL_COLS; i++) {
		info->wls_votable[i] = mca_find_votable(names[i]);
		if (!info->wls_votable[i]) {
			mca_log_info("init wireless voter failed\n");
			return -1;
		}
	}
	info->wls.voter_ok = 1;

	return 0;
}

static int mca_charger_thermal_init_flip_voter(struct charger_thermal_info *info)
{
	info->flip_votable = mca_find_votable("thermal_flip");
	if (!info->flip_votable) {
		mca_log_err("init flip voter failed\n");
		return -1;
	}
	info->flip.voter_ok = 1;

	return 0;
}

static void mca_charger_thermal_init_voter_work(struct work_struct *work)
{
	struct charger_thermal_info *info = container_of(to_delayed_work(work),
							 struct charger_thermal_info,
							 init_voter_work);
	int ret = 0;

	if (!info->wired.voter_ok) {
		ret = mca_charger_thermal_init_wired_voter(info);
		if (!ret)
			mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
							 info->wired_votable);
	}

	if (info->support_wireless && !info->wls.voter_ok) {
		ret |= mca_charger_thermal_init_wireless_voter(info);
		if (!ret)
			mca_wireless_charger_thermal_handle_limit(&info->wls,
								  info->wireless_thermal,
								  info->wls_votable);
	}

	if (info->support_base_flip) {
		if (info->flip.voter_ok)
			return;
		ret |= mca_charger_thermal_init_flip_voter(info);
		if (!ret) {
			mca_charger_thermal_flip_handle_limit(&info->flip, info->wired_flip_thermal,
							      info->flip_votable);
			return;
		}
	}

	if (ret)
		schedule_delayed_work(&info->init_voter_work, msecs_to_jiffies(VOTER_RETRY_MS));
}

static void mca_charger_thermal_strategy_fail_work(struct work_struct *work)
{
	struct charger_thermal_info *info = container_of(to_delayed_work(work),
							 struct charger_thermal_info,
							 strategy_fail_work);
	static int count;
	int level = info->wls_super_sts ? info->wls.quick_limit_level : info->wls.limit_level;
	int ibat = 0, tbat = 0, soc, curr, fcc, i;
	bool wired_thermal, wls_thermal;

	if (info->support_base_flip)
		return;

	if (!info->online && (!info->support_wireless || !info->wls_online)) {
		mca_log_info("thermal software strategy exit:online:%d wls_online:%d\n",
			     info->online, info->wls_online);
		return;
	}

	if (info->wired.thermal_remove || info->wls.wls_thermal_remove) {
		mca_log_info("thermal software strategy exit:wired_thermal_remove:%d wls_thermal_remove:%d\n",
			     info->wired.thermal_remove, info->wls.wls_thermal_remove);
		goto requeue;
	}

	if (!info->wired.sic_detect_curr)
		info->wired.sic_detect_curr = SIC_DETECT_CURR_DEFAULT;

	/* a userspace limit is active: a level or a SIC current below the detect current */
	wired_thermal = !info->wired.voter_ok || info->wired.limit_level ||
			(info->wired.sic_chg_curr > 0 &&
			 info->wired.sic_chg_curr < info->wired.sic_detect_curr);
	wls_thermal = !info->support_wireless || !info->wls.voter_ok || level ||
		      info->wls.chg_curr;

	soc = strategy_class_fg_ops_get_soc();
	strategy_class_fg_ops_get_temperature(&tbat);
	strategy_class_fg_ops_get_current(&ibat);
	curr = -ibat;
	ibat = curr / 1000;

	if (!wired_thermal && info->online && soc <= SOFT_LIMIT_SOC_MAX &&
	    !info->wired.soft_limit) {
		if (tbat >= SOFT_LIMIT_TEMP && count >= SOFT_LIMIT_COUNT) {
			fcc = curr / (tbat > SOFT_LIMIT_HOT_TEMP ? SOFT_LIMIT_HOT_DIV :
								       SOFT_LIMIT_DIV);
			fcc = max(fcc, SOFT_LIMIT_WIRED_MIN_MA);
			for (i = WIRED_BUCK_5V_ICH; i < WIRED_THERMAL_COLS; i++)
				mca_vote(info->wired_votable[i], "mca_thermal_fail", true, fcc);
			info->wired.soft_limit = true;
			count = 0;
			mca_log_info("wired thermal software strategy execute:tbat:%d ibat:%d fcc:%d limit_level:%d sic_chg_curr:%d\n",
				     tbat, ibat, fcc, info->wired.limit_level,
				     info->wired.sic_chg_curr);
		} else if (tbat >= SOFT_LIMIT_TEMP) {
			count++;
		} else {
			count = 0;
		}
	} else if (!wls_thermal && info->wls_online && soc <= SOFT_LIMIT_SOC_MAX &&
		   !info->wls.soft_limit) {
		if (tbat >= SOFT_LIMIT_TEMP && count >= SOFT_LIMIT_COUNT) {
			fcc = curr / (tbat > SOFT_LIMIT_HOT_TEMP ? SOFT_LIMIT_HOT_DIV :
								       SOFT_LIMIT_DIV);
			for (i = WLS_AUTH_20W; i < WLS_THERMAL_COLS; i++)
				mca_vote(info->wls_votable[i], "mca_thermal_fail", true, fcc);
			info->wls.soft_limit = true;
			count = 0;
			mca_log_info("wls thermal software strategy execute:tbat:%d ibat:%d fcc:%d limit_level:%d sic_chg_curr:%d\n",
				     tbat, ibat, fcc, level, info->wls.chg_curr);
		} else if (tbat >= SOFT_LIMIT_TEMP) {
			count++;
		} else {
			count = 0;
		}
	} else if (info->wired.soft_limit &&
		   (soc > SOFT_LIMIT_SOC_MAX || wired_thermal || tbat <= SOFT_RESTORE_TEMP)) {
		for (i = WIRED_BUCK_5V_ICH; i < WIRED_THERMAL_COLS; i++)
			mca_vote(info->wired_votable[i], "mca_thermal_fail", false, 0);
		info->wired.soft_limit = false;
		count = 0;
		mca_log_info("wired thermal strategy restore\n");
	} else if (info->wls.soft_limit &&
		   (soc > SOFT_LIMIT_SOC_MAX || wls_thermal || tbat <= SOFT_RESTORE_TEMP)) {
		for (i = WLS_AUTH_20W; i < WLS_THERMAL_COLS; i++)
			mca_vote(info->wls_votable[i], "mca_thermal_fail", false, 0);
		info->wls.soft_limit = false;
		count = 0;
		mca_log_info("wls thermal strategy restore\n");
	} else {
		count = 0;
		mca_log_info("wired idle:tbat:%d ibat:%d limit_level:%d sic_chg_curr:%d sic_detect_curr:%d\n",
			     tbat, ibat, info->wired.limit_level, info->wired.sic_chg_curr,
			     info->wired.sic_detect_curr);
		mca_log_info("wls idle:level:%d quick_limit_level:%d limit_level:%d chg_curr:%d\n",
			     level, info->wls.quick_limit_level, info->wls.limit_level,
			     info->wls.chg_curr);
	}
	mca_log_info("wired thermal: %d wireless thermal: %d\n", wired_thermal, wls_thermal);

requeue:
	schedule_delayed_work(&info->strategy_fail_work, msecs_to_jiffies(STRATEGY_MONITOR_MS));
}

static void mca_charger_thermal_rerun_limit_work(struct work_struct *work)
{
	struct charger_thermal_info *info = container_of(to_delayed_work(work),
							 struct charger_thermal_info,
							 rerun_limit_work);

	mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal, info->wired_votable);
	if (info->support_base_flip)
		mca_charger_thermal_flip_handle_limit(&info->flip, info->wired_flip_thermal,
						      info->flip_votable);
	mca_log_info("boot time exceeds 60s, rerun thermal handle limit\n");
}

static void mca_charger_thermal_update_chg_curr(struct charger_thermal_info *info)
{
	int sic_chg_curr = info->wired.sic_chg_curr;
	int sic_init_fcc = info->wired.sic_init_fcc;

	if (!sic_chg_curr && !sic_init_fcc) {
		mca_log_info("invalid chg_curr\n");
		return;
	}

	info->wired.chg_curr = mca_charger_thermal_limit(sic_init_fcc, sic_chg_curr);
	mca_log_info("chg_curr = %d, sic_init_fcc = %d sic_chg_curr = %d\n",
		     info->wired.chg_curr, sic_init_fcc, sic_chg_curr);
}

static void mca_charger_thermal_poweroff_clear_voter(struct charger_thermal_info *info)
{
	int i;

	mca_log_info("usb disconnect, clear voter\n");
	if (info->online)
		return;

	info->wired.chg_curr = 0;
	info->wired.sic_chg_curr = 0;
	info->wired.sic_init_fcc = 0;
	info->wired.sic_detect_curr = 0;
	info->real_type = 0;
	for (i = 0; i < WIRED_THERMAL_COLS; i++)
		mca_vote(info->wired_votable[i], "mca_thermal", false, 0);
	if (info->support_base_flip)
		mca_vote(info->flip_votable, "mca_thermal", false, 0);
}

static void mca_wireless_charger_thermal_poweroff_clear_voter(struct charger_thermal_info *info)
{
	int i;

	mca_log_info("wireless disconnect, clear voter\n");
	if (info->wls_online)
		return;

	for (i = 0; i < WLS_THERMAL_COLS; i++)
		mca_vote(info->wls_votable[i], "mca_wireless_thermal", false, 0);
}

static void thermal_wire_soft_strategy_reset(struct charger_thermal_info *info)
{
	int i;

	mca_log_info("usb disconnect, reset voter\n");
	info->wired.soft_limit = false;
	for (i = WIRED_BUCK_5V_ICH; i < WIRED_THERMAL_COLS; i++)
		mca_vote(info->wired_votable[i], "mca_thermal_fail", false, 0);
}

static void thermal_wireless_soft_strategy_reset(struct charger_thermal_info *info)
{
	int i;

	mca_log_info("wireless disconnect, reset voter\n");
	info->wls.soft_limit = false;
	for (i = WLS_AUTH_20W; i < WLS_THERMAL_COLS; i++)
		mca_vote(info->wls_votable[i], "mca_thermal_fail", false, 0);
}

static void mca_charger_thermal_sic_initial_chg_curr(struct charger_thermal_info *info)
{
	int qc_power = 0, adapter_power = 0;
	int i;

	switch (info->real_type) {
	case CHG_TYPE_HVDCP3_18W:
	case CHG_TYPE_HVDCP3_27W:
	case CHG_TYPE_HVDCP3P5:
		info->wired.sic_init_fcc = SIC_QC3_INIT_FCC;
		info->wired.sic_detect_curr = SIC_QC3_INIT_FCC;
		mca_charger_thermal_update_chg_curr(info);
		if (info->online)
			mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
							 info->wired_votable);
		mca_log_info("QC3.0 sic_init_fcc %d\n", info->wired.sic_init_fcc);
		return;
	case CHG_TYPE_PD_PPS:
	case CHG_TYPE_PD_PPS_EX:
		break;
	default:
		mca_log_info("not support type %d\n", info->real_type);
		return;
	}

	mca_strategy_func_get_status(MCA_STRATEGY_QUICKCHG, QC_STATUS_POWER_MAX, &qc_power);
	if (qc_power > SIC_PD_POWER_THRESHOLD)
		protocol_class_get_adapter_max_power(ADAPTER_PORT_PD, &adapter_power);
	else
		protocol_class_get_adapter_pwr_max_power(ADAPTER_PORT_PD, &adapter_power);

	for (i = 0; i < SIC_INIT_LIST_SIZE; i++) {
		if (adapter_power <= sic_init_list[i].power) {
			info->wired.sic_init_fcc = sic_init_list[i].curr;
			info->wired.sic_detect_curr = sic_init_list[i].curr;
			mca_charger_thermal_update_chg_curr(info);
			break;
		}
	}

	if (info->online)
		mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
						 info->wired_votable);
}

static int mca_charger_thermal_process_event(int event, int value, void *data)
{
	struct charger_thermal_info *info = data;

	if (!info)
		return -1;

	mca_log_info("receive event %d, value %d\n", event, value);
	switch (event) {
	case THERMAL_EVENT_USB_CONNECT:
	case THERMAL_EVENT_USB_ONLINE:
		info->online = value;
		if (!value) {
			cancel_delayed_work_sync(&info->strategy_fail_work);
			thermal_wire_soft_strategy_reset(info);
			mca_charger_thermal_poweroff_clear_voter(info);
			break;
		}
		mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
						 info->wired_votable);
		if (info->support_base_flip)
			mca_charger_thermal_flip_handle_limit(&info->flip, info->wired_flip_thermal,
							      info->flip_votable);
		schedule_delayed_work(&info->strategy_fail_work,
				      msecs_to_jiffies(STRATEGY_START_MS));
		break;
	case THERMAL_EVENT_WLS_CONNECT:
	case THERMAL_EVENT_WLS_ONLINE:
		info->wls_online = value;
		if (!value) {
			cancel_delayed_work_sync(&info->strategy_fail_work);
			thermal_wireless_soft_strategy_reset(info);
			mca_wireless_charger_thermal_poweroff_clear_voter(info);
			break;
		}
		schedule_delayed_work(&info->strategy_fail_work,
				      msecs_to_jiffies(STRATEGY_START_MS));
		break;
	case THERMAL_EVENT_CHARGE_TYPE:
		info->real_type = value;
		fallthrough;
	case THERMAL_EVENT_SIC_UPDATE:
		mca_charger_thermal_sic_initial_chg_curr(info);
		break;
	case THERMAL_EVENT_WLS_UPDATE:
		if (info->wls_online)
			mca_wireless_charger_thermal_handle_limit(&info->wls,
								  info->wireless_thermal,
								  info->wls_votable);
		break;
	case THERMAL_EVENT_DOUBLE85:
	case THERMAL_EVENT_MEMORY_TEST:
		mca_log_info("double85/memory_test remove thermal limit: %d\n", value);
		if (!value) {
			info->wired.thermal_remove = 0;
			info->wls.wls_thermal_remove = 0;
			break;
		}
		info->wired.thermal_remove = 1;
		info->wls.wls_thermal_remove = 1;
		mca_charger_thermal_poweroff_clear_voter(info);
		mca_wireless_charger_thermal_poweroff_clear_voter(info);
		break;
	default:
		break;
	}

	return 0;
}

static int mca_charger_thermal_get_max_level(struct thermal_cooling_device *tcd,
					     unsigned long *state)
{
	struct charger_thermal_info *info = tcd->devdata;

	if (!info)
		return -1;

	*state = info->wired.max_level + 1;

	return 0;
}

static int mca_charger_thermal_get_cur_level(struct thermal_cooling_device *tcd,
					     unsigned long *state)
{
	struct charger_thermal_info *info = tcd->devdata;

	if (!info)
		return -1;

	*state = info->wired.limit_level;

	return 0;
}

static int mca_charger_thermal_set_cur_level(struct thermal_cooling_device *tcd,
					     unsigned long state)
{
	struct charger_thermal_info *info = tcd->devdata;

	if (!info)
		return -1;

	info->wired.limit_level = state;
	mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal, info->wired_votable);
	if (info->support_base_flip) {
		info->flip.limit_level = state;
		mca_charger_thermal_flip_handle_limit(&info->flip, info->wired_flip_thermal,
						      info->flip_votable);
	}
	mca_log_info("tcd set wired level %lu\n", state);

	return 0;
}

static const struct thermal_cooling_device_ops g_mca_charger_tcd_ops = {
	.get_max_state = mca_charger_thermal_get_max_level,
	.get_cur_state = mca_charger_thermal_get_cur_level,
	.set_cur_state = mca_charger_thermal_set_cur_level,
};

static ssize_t mca_charger_thermal_sysfs_show(struct device *dev, struct device_attribute *attr,
					      char *buf);
static ssize_t mca_charger_thermal_sysfs_store(struct device *dev, struct device_attribute *attr,
					       const char *buf, size_t count);

static struct mca_sysfs_attr_info mca_charger_thermal_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRED_CHG_CURR,
			  wired_chg_curr),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRED_CHG_CURR2,
			  wired_chg_curr2),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRED_CTRL_LIMIT,
			  wired_ctrl_limit),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRED_THERMAL_REMOVE,
			  wired_thermal_remove),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRELESS_CHG_CURR,
			  wireless_chg_curr),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664, CHARGER_THERMAL_WIRELESS_CTRL_LIMIT,
			  wireless_ctrl_limit),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664,
			  CHARGER_THERMAL_WLS_QUICK_CHG_CONTROL_LIMIT, wls_quick_chg_control_limit),
	mca_sysfs_attr_rw(mca_charger_thermal_sysfs, 0664,
			  CHARGER_THERMAL_WIRELESS_THERMAL_REMOVE, wireless_thermal_remove),
};

#define CHARGER_THERMAL_SYSFS_ATTRS_SIZE ARRAY_SIZE(mca_charger_thermal_sysfs_field_tbl)

static struct attribute *mca_charger_thermal_sysfs_attrs[CHARGER_THERMAL_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group mca_charger_thermal_sysfs_attr_group = {
	.attrs = mca_charger_thermal_sysfs_attrs,
};

static ssize_t mca_charger_thermal_sysfs_show(struct device *dev, struct device_attribute *attr,
					      char *buf)
{
	struct charger_thermal_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, mca_charger_thermal_sysfs_field_tbl,
					  CHARGER_THERMAL_SYSFS_ATTRS_SIZE);
	if (!attr_info || !info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case CHARGER_THERMAL_WIRED_CHG_CURR:
	case CHARGER_THERMAL_WIRED_CHG_CURR2:
		val = info->wired.chg_curr * 1000;
		break;
	case CHARGER_THERMAL_WIRED_CTRL_LIMIT:
		val = info->wired.limit_level;
		break;
	case CHARGER_THERMAL_WIRED_THERMAL_REMOVE:
		val = info->wired.thermal_remove;
		break;
	case CHARGER_THERMAL_WIRELESS_CHG_CURR:
		val = info->wls.chg_curr;
		break;
	case CHARGER_THERMAL_WIRELESS_CTRL_LIMIT:
		val = info->wls.limit_level;
		break;
	case CHARGER_THERMAL_WLS_QUICK_CHG_CONTROL_LIMIT:
		val = info->wls.quick_limit_level;
		break;
	case CHARGER_THERMAL_WIRELESS_THERMAL_REMOVE:
		val = info->wls.wls_thermal_remove;
		break;
	default:
		return 0;
	}

	return snprintf(buf, PAGE_SIZE, "%d\n", val);
}

/* the SIC current applies only to the battery cell named for this attribute in device tree */
static bool mca_charger_thermal_sic_cell_match(struct charger_thermal_info *info, int idx)
{
	const char *select = info->wired_sic_select[idx];

	if (info->sic_select_count < idx + 1 || !select || !info->batt_cell_name)
		return idx == 0;

	return !strncmp(select, info->batt_cell_name, strlen(select));
}

static ssize_t mca_charger_thermal_sysfs_store(struct device *dev, struct device_attribute *attr,
					       const char *buf, size_t count)
{
	struct charger_thermal_info *info = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int *flip_val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, mca_charger_thermal_sysfs_field_tbl,
					  CHARGER_THERMAL_SYSFS_ATTRS_SIZE);
	if (!attr_info || !info)
		return -1;

	if (!info->batt_cell_name) {
		platform_fg_ops_get_batt_cell_info(0, &info->batt_cell_name);
		mca_log_info("batt_cell_name: %s\n", info->batt_cell_name);
	}

	switch (attr_info->sysfs_attr_name) {
	case CHARGER_THERMAL_WIRED_CHG_CURR:
		if (!mca_charger_thermal_sic_cell_match(info, 0))
			return count;
		if (sscanf(buf, "%d\n", &info->wired.sic_chg_curr) != 1)
			return -1;
		info->wired.sic_chg_curr /= 1000;
		mca_log_info("set wired_chg_curr: %d\n", info->wired.sic_chg_curr);
		/* the written value also goes to the flip level */
		flip_val = &info->flip.limit_level;
		break;
	case CHARGER_THERMAL_WIRED_CHG_CURR2:
		if (!mca_charger_thermal_sic_cell_match(info, 1))
			return count;
		if (sscanf(buf, "%d\n", &info->wired.sic_chg_curr) != 1)
			return -1;
		info->wired.sic_chg_curr /= 1000;
		mca_log_info("set wired_chg_curr2: %d\n", info->wired.sic_chg_curr);
		flip_val = &info->flip.thermal_remove;
		break;
	case CHARGER_THERMAL_WIRED_CTRL_LIMIT:
		if (sscanf(buf, "%d\n", &info->wired.limit_level) != 1)
			return -1;
		mca_log_info("set wired limit level %d\n", info->wired.limit_level);
		mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
						 info->wired_votable);
		return count;
	case CHARGER_THERMAL_WIRED_THERMAL_REMOVE:
		if (sscanf(buf, "%d\n", &info->wired.thermal_remove) != 1)
			return -1;
		mca_log_err("set wired thermal remove: %d\n", info->wired.thermal_remove);
		mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal,
						 info->wired_votable);
		return count;
	case CHARGER_THERMAL_WIRELESS_CHG_CURR:
		if (sscanf(buf, "%d\n", &info->wls.chg_curr) != 1)
			return -1;
		info->wls.chg_curr /= 1000;
		mca_log_info("set wireless chg cur %d\n", info->wls.chg_curr);
		goto wls_limit;
	case CHARGER_THERMAL_WIRELESS_CTRL_LIMIT:
		if (sscanf(buf, "%d\n", &info->wls.limit_level) != 1)
			return -1;
		mca_log_info("set wireless limit level %d\n", info->wls.limit_level);
		goto wls_limit;
	case CHARGER_THERMAL_WLS_QUICK_CHG_CONTROL_LIMIT:
		if (sscanf(buf, "%d\n", &info->wls.quick_limit_level) != 1)
			return -1;
		mca_log_info("set super wireless limit level %d\n", info->wls.quick_limit_level);
		goto wls_limit;
	case CHARGER_THERMAL_WIRELESS_THERMAL_REMOVE:
		if (sscanf(buf, "%d\n", &info->wls.wls_thermal_remove) != 1)
			return -1;
		mca_log_err("set wireless thermal remove: %d\n", info->wls.wls_thermal_remove);
		goto wls_limit;
	default:
		return count;
	}

	mca_charger_thermal_update_chg_curr(info);
	mca_charger_thermal_handle_limit(&info->wired, info->wired_thermal, info->wired_votable);
	if (!info->support_base_flip)
		return count;
	if (sscanf(buf, "%d\n", flip_val) != 1)
		return -1;
	mca_charger_thermal_flip_handle_limit(&info->flip, info->wired_flip_thermal,
					      info->flip_votable);

	return count;

wls_limit:
	mca_wireless_charger_thermal_handle_limit(&info->wls, info->wireless_thermal,
						  info->wls_votable);

	return count;
}

static int mca_charger_thermal_wls_super_sts_callback(void *data, int sts)
{
	struct charger_thermal_info *info = data;

	if (!info)
		return -1;

	info->wls_super_sts = sts;
	mca_wireless_charger_thermal_handle_limit(&info->wls, info->wireless_thermal,
						  info->wls_votable);
	mca_log_info("effective_result: %d\n", sts);

	return 0;
}

static struct mca_smartchg_if_ops g_thermal_smartchg_if_ops = {
	.type = MCA_SMARTCHG_IF_THERMAL,
	.super_sts = mca_charger_thermal_wls_super_sts_callback,
};

static int mca_charge_thermal_dump_log_head(void *data, char *buf, int size)
{
	return snprintf(buf, size, "W_TL W_SIC   WL_TL WL_STL WL_SIC   ");
}

static int mca_charge_thermal_dump_log_context(void *data, char *buf, int size)
{
	struct charger_thermal_info *info = data;

	if (!info)
		return snprintf(buf, size, "%-5d%-8d%-6d%-7d%-9d", -1, -1, -1, -1, -1);

	return snprintf(buf, size, "%-5d%-8d%-6d%-7d%-9d", info->wired.limit_level,
			info->wired.chg_curr, info->wls.limit_level, info->wls.quick_limit_level,
			info->wls.chg_curr);
}

static struct mca_charge_log_ops g_mca_thermal_log_ops = {
	.dump_log_head = mca_charge_thermal_dump_log_head,
	.dump_log_context = mca_charge_thermal_dump_log_context,
};

static int mca_charger_thermal_parse_data(struct charger_thermal_info *info,
					  struct device_node *np)
{
	u32 data[THERMAL_MAX_LEVEL * WIRED_THERMAL_COLS] = { 0 };
	const char *name = "wired_thermal";
	int count, rows, i, j;
	int *row;

	count = mca_parse_dts_u32_count(np, name, THERMAL_MAX_LEVEL, WIRED_THERMAL_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed", name);
		return -1;
	}
	if (mca_parse_dts_u32_array(np, name, data, count)) {
		mca_log_err("parse %s data failed", name);
		return -1;
	}

	rows = count / WIRED_THERMAL_COLS;
	for (i = 0; i < rows; i++) {
		row = info->wired_thermal[i];
		for (j = 0; j < WIRED_THERMAL_COLS; j++)
			row[j] = data[i * WIRED_THERMAL_COLS + j];
		mca_log_debug("[%s]level-%d %d %d %d %d %d %d %d %d %d %d\n", name, i, row[0],
			      row[1], row[2], row[3], row[4], row[5], row[6], row[7], row[8],
			      row[9]);
	}
	info->wired.max_level = rows;

	return 0;
}

static int mca_wireless_charger_thermal_parse_data(struct charger_thermal_info *info,
						   struct device_node *np)
{
	u32 data[THERMAL_MAX_LEVEL * WLS_THERMAL_COLS] = { 0 };
	const char *name = "wireless_thermal";
	int count, rows, i, j;
	int *row;

	count = mca_parse_dts_u32_count(np, name, THERMAL_MAX_LEVEL, WLS_THERMAL_COLS);
	if (count < 0) {
		mca_log_err("parse %s failed", name);
		return -1;
	}
	if (mca_parse_dts_u32_array(np, name, data, count)) {
		mca_log_err("parse %s data failed", name);
		return -1;
	}

	rows = count / WLS_THERMAL_COLS;
	for (i = 0; i < rows; i++) {
		row = info->wireless_thermal[i];
		for (j = 0; j < WLS_THERMAL_COLS; j++)
			row[j] = data[i * WLS_THERMAL_COLS + j];
		mca_log_debug("[%s]level-%d %d %d %d %d %d %d %d %d %d %d %d\n", name, i,
			      row[0], row[1], row[2], row[3], row[4], row[5], row[6], row[7],
			      row[8], row[9], row[10]);
	}
	info->wls.max_level = rows;

	return 0;
}

static void mca_charger_thermal_flip_parse_data(struct charger_thermal_info *info,
						struct device_node *np)
{
	int i;

	mca_parse_dts_u32_array(np, "wired_flip_thermal", info->wired_flip_thermal,
				THERMAL_MAX_LEVEL);
	for (i = 0; i < THERMAL_MAX_LEVEL; i++)
		mca_log_err("thermal:%d flip curr:%d", i, info->wired_flip_thermal[i]);
	info->flip.max_level = FLIP_THERMAL_MAX_LEVEL;
}

static int mca_charger_thermal_parse_dt(struct charger_thermal_info *info,
					struct device_node *np)
{
	int i;

	mca_parse_dts_u32(np, "support_wireless", &info->support_wireless, 0);
	mca_parse_dts_u32(np, "wireless_phone_level", &info->wireless_phone_level, 12);
	info->support_base_flip = of_property_read_bool(np, "support-base-flip");

	if (mca_charger_thermal_parse_data(info, np)) {
		mca_log_err("parse wire thermal failed\n");
		return -1;
	}

	if (info->support_wireless && mca_wireless_charger_thermal_parse_data(info, np)) {
		mca_log_err("parse wireless thermal failed\n");
		return -1;
	}

	if (info->support_base_flip)
		mca_charger_thermal_flip_parse_data(info, np);

	info->sic_select_count =
		of_property_read_string_array(np, "wired_sic_select", info->wired_sic_select,
					      SIC_SELECT_MAX);
	if (info->sic_select_count < 0) {
		mca_log_err("get wired_sic_select count failed\n");
		return -1;
	}
	for (i = 0; i < info->sic_select_count; i++)
		mca_log_err("wired_sic_select[%d] = %s\n", i, info->wired_sic_select[i]);

	return 0;
}

static int mca_charger_thermal_probe(struct platform_device *pdev)
{
	struct charger_thermal_info *info;
	struct device_node *np;
	int ret;

	mca_log_info("probe begin\n");
	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}

	np = pdev->dev.of_node;
	info->dev = &pdev->dev;
	platform_set_drvdata(pdev, info);
	if (np)
		mca_charger_thermal_parse_dt(info, np);

	INIT_DELAYED_WORK(&info->init_voter_work, mca_charger_thermal_init_voter_work);
	INIT_DELAYED_WORK(&info->strategy_fail_work, mca_charger_thermal_strategy_fail_work);
	INIT_DELAYED_WORK(&info->rerun_limit_work, mca_charger_thermal_rerun_limit_work);

	mca_sysfs_init_attrs(mca_charger_thermal_sysfs_attrs, mca_charger_thermal_sysfs_field_tbl,
			     CHARGER_THERMAL_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("charger", "charger_thermal", info->dev,
				    &mca_charger_thermal_sysfs_attr_group);
	mca_strategy_ops_register(MCA_STRATEGY_CHARGER_THERMAL, mca_charger_thermal_process_event,
				  NULL, NULL, info);

	ret = mca_charger_thermal_init_wired_voter(info);
	if (info->support_wireless)
		ret |= mca_charger_thermal_init_wireless_voter(info);
	if (ret)
		schedule_delayed_work(&info->init_voter_work, msecs_to_jiffies(VOTER_RETRY_MS));
	schedule_delayed_work(&info->rerun_limit_work, msecs_to_jiffies(RERUN_LIMIT_MS));

	info->tcd = devm_thermal_of_cooling_device_register(info->dev, info->dev->of_node,
							    "battery", info,
							    &g_mca_charger_tcd_ops);
	if (IS_ERR_OR_NULL(info->tcd)) {
		mca_log_err("register cooling device failed\n");
		return -1;
	}

	g_thermal_smartchg_if_ops.data = info;
	mca_smartchg_if_ops_register(&g_thermal_smartchg_if_ops);
	g_wlscharger_thermal_info = info;
	mca_log_charge_log_register(MCA_CHARGE_LOG_THERMAL, &g_mca_thermal_log_ops, info);
	mca_log_err("probe end\n");

	return 0;
}

static void mca_charger_thermal_remove(struct platform_device *pdev)
{
	struct charger_thermal_info *info = platform_get_drvdata(pdev);

	mca_sysfs_remove_link_group("charger", "charger_thermal", &pdev->dev,
				    &mca_charger_thermal_sysfs_attr_group);
	cancel_delayed_work_sync(&info->strategy_fail_work);
}

static void mca_charger_thermal_shutdown(struct platform_device *pdev)
{
	struct charger_thermal_info *info = platform_get_drvdata(pdev);

	cancel_delayed_work_sync(&info->strategy_fail_work);
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca_charger_thermal" },
	{ }
};

static struct platform_driver mca_charger_thermal_driver = {
	.driver = {
		.name = "mca_charger_thermal",
		.of_match_table = match_table,
	},
	.probe = mca_charger_thermal_probe,
	.remove = mca_charger_thermal_remove,
	.shutdown = mca_charger_thermal_shutdown,
};
module_platform_driver(mca_charger_thermal_driver);

MODULE_DESCRIPTION("charge thermal");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
