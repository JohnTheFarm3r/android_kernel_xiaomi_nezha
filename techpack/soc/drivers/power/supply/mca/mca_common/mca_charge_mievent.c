// SPDX-License-Identifier: GPL-2.0-only
/*
 * Charging fault and status reports to the MiSight event service. Each event
 * is sent at most a fixed number of times per charger plug in, or at most
 * once per interval, until its reporter ends it.
 */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/mca/common/mca_event.h>
#include <linux/mca/common/mca_log.h>
#include <miev/mievent.h>

#define MCA_LOG_TAG "mca_charge_mievent"

#define MIEVENT_NAME_LEN		30
#define MIEVENT_PARAM_MAX		16
#define MIEVENT_STR_VALUE_MAX		128
#define MIEVENT_INFO_MAX		66
#define MIEVENT_PLUG_INFO_MAX		58
#define MIEVENT_TIME_INFO_MAX		8

enum mievent_state {
	MIEVENT_STATE_PLUG,
	MIEVENT_STATE_END,
};

enum mievent_upload_type {
	MIEVENT_UPLOAD_PLUG,
	MIEVENT_UPLOAD_TIME,
};

enum mievent_data_type {
	MIEVENT_DATA_INT,
	MIEVENT_DATA_STR,
	MIEVENT_DATA_NONE,
};

struct mievent_plug_info {
	int max_count;
	int count;
};

struct mievent_time_info {
	time64_t last_time;
	int interval;
	int count;
};

struct mievent_info {
	u32 event_id;
	char type[MIEVENT_NAME_LEN];
	char name[MIEVENT_NAME_LEN];
	u32 upload_type;
	u32 upload_index;
	u32 data_type;
	int param_num;
	char param[MIEVENT_PARAM_MAX][MIEVENT_NAME_LEN];
};

static_assert(offsetof(struct mievent_info, upload_type) == 0x40);
static_assert(offsetof(struct mievent_info, param) == 0x50);
static_assert(sizeof(struct mievent_info) == 560);
static_assert(sizeof(struct mievent_time_info) == 16);

#define MIEVENT_INFO(_id, _type, _name, _upload, _index, _data, _num, ...) \
{ \
	.event_id = _id, \
	.type = _type, \
	.name = _name, \
	.upload_type = _upload, \
	.upload_index = _index, \
	.data_type = _data, \
	.param_num = _num, \
	.param = { __VA_ARGS__ }, \
}

static struct mievent_plug_info g_upload_type_plug_info[MIEVENT_PLUG_INFO_MAX] = {
	{ .max_count = 1 }, { .max_count = 3 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 3 }, { .max_count = 3 }, { .max_count = 3 },
	{ .max_count = 3 }, { .max_count = 3 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 3 },
	{ .max_count = 3 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 3 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 5 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 }, { .max_count = 1 },
	{ .max_count = 1 }, { .max_count = 1 },
};

static struct mievent_time_info g_upload_type_time_info[MIEVENT_TIME_INFO_MAX] = {
	{ .interval = 604800 },
	{ .interval = 600 },
	{ .interval = 600 },
	{ .interval = 300 },
	{ .interval = 300 },
	{ .interval = 300 },
	{ .interval = 300 },
	{ .interval = 604800 },
};

static struct mievent_info g_charge_mievent_info[MIEVENT_INFO_MAX] = {
	MIEVENT_INFO(909001004, "chgErrInfo", "PdAuthFail", MIEVENT_UPLOAD_PLUG, 0,
		     MIEVENT_DATA_INT, 1, "adapterId"),
	MIEVENT_INFO(909001005, "chgErrInfo", "CpEnFail", MIEVENT_UPLOAD_PLUG, 1, MIEVENT_DATA_INT,
		     1, "cpId"),
	MIEVENT_INFO(909002001, "chgErrInfo", "NoneStandartChg", MIEVENT_UPLOAD_PLUG, 2,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002002, "chgErrInfo", "CorrosionDischarge", MIEVENT_UPLOAD_PLUG, 3,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002003, "chgErrInfo", "LpdDetected", MIEVENT_UPLOAD_PLUG, 4,
		     MIEVENT_DATA_INT, 1, "lpdFlag"),
	MIEVENT_INFO(909002004, "chgErrInfo", "CpVbusOvp", MIEVENT_UPLOAD_PLUG, 5,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002005, "chgErrInfo", "CpIbusOcp", MIEVENT_UPLOAD_PLUG, 6,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002006, "chgErrInfo", "CpVbatOvp", MIEVENT_UPLOAD_PLUG, 7,
		     MIEVENT_DATA_INT, 2, "vbat", "vbatMax"),
	MIEVENT_INFO(909002007, "chgErrInfo", "CpIbatOcp", MIEVENT_UPLOAD_PLUG, 8,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002008, "chgErrInfo", "CpVacOvp", MIEVENT_UPLOAD_PLUG, 9,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909002012, "chgStatInfo", "AntiBurnTirg", MIEVENT_UPLOAD_PLUG, 10,
		     MIEVENT_DATA_INT, 1, "tconn"),
	MIEVENT_INFO(909002013, "chgErrInfo", "ChgBroken", MIEVENT_UPLOAD_PLUG, 11,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909003002, "chgErrInfo", "SocNotFull", MIEVENT_UPLOAD_PLUG, 12,
		     MIEVENT_DATA_INT, 3, "vbat", "soc", "rsoc"),
	MIEVENT_INFO(909003004, "chgStatInfo", "SmartEnduraTrig", MIEVENT_UPLOAD_PLUG, 13,
		     MIEVENT_DATA_INT, 1, "soc"),
	MIEVENT_INFO(909003006, "chgStatInfo", "SmartNaviTrig", MIEVENT_UPLOAD_PLUG, 14,
		     MIEVENT_DATA_INT, 1, "soc"),
	MIEVENT_INFO(909001008, "chgStatInfo", "SmartBypassActive", MIEVENT_UPLOAD_PLUG, 15,
		     MIEVENT_DATA_INT, 3, "scene", "curr_lmt", "board_temp"),
	MIEVENT_INFO(909003016, "chgStatInfo", "SocLimitActive", MIEVENT_UPLOAD_PLUG, 16,
		     MIEVENT_DATA_INT, 3, "strategy", "soc_limit", "soc"),
	MIEVENT_INFO(909003007, "chgStatInfo", "IspLevelOne", MIEVENT_UPLOAD_PLUG, 17,
		     MIEVENT_DATA_INT, 1, "ispLevel"),
	MIEVENT_INFO(909003008, "chgStatInfo", "IspLevelTwo", MIEVENT_UPLOAD_PLUG, 18,
		     MIEVENT_DATA_INT, 1, "ispLevel"),
	MIEVENT_INFO(909003009, "chgErrInfo", "IspLevelThree", MIEVENT_UPLOAD_PLUG, 19,
		     MIEVENT_DATA_INT, 1, "ispLevel"),
	MIEVENT_INFO(909003010, "chgErrInfo", "csdFlag", MIEVENT_UPLOAD_PLUG, 20, MIEVENT_DATA_INT,
		     1, "csdFlag"),
	MIEVENT_INFO(909003011, "chgStatInfo", "VbatOvSecureCurr", MIEVENT_UPLOAD_PLUG, 21,
		     MIEVENT_DATA_NONE, 1, "cycleCount"),
	MIEVENT_INFO(909004001, "chgErrInfo", "socJump", MIEVENT_UPLOAD_PLUG, 22, MIEVENT_DATA_INT,
		     10, "preUIsoc", "preRsoc", "uisoc", "rsoc", "temp", "vbat", "online",
		     "current", "fcc", "qmax"),
	MIEVENT_INFO(909004002, "chgStatInfo", "vbatMeanShutdown", MIEVENT_UPLOAD_PLUG, 23,
		     MIEVENT_DATA_INT, 3, "vbat_mean", "current", "temp"),
	MIEVENT_INFO(909005003, "chgErrInfo", "BattLinkerAbsent", MIEVENT_UPLOAD_PLUG, 24,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909005004, "chgStatInfo", "CpTdieHot", MIEVENT_UPLOAD_PLUG, 25,
		     MIEVENT_DATA_INT, 2, "masterTdie", "slaveTdie"),
	MIEVENT_INFO(909005005, "chgErrInfo", "VbusUvlo", MIEVENT_UPLOAD_PLUG, 26,
		     MIEVENT_DATA_INT, 3, "vbat", "vbus", "aicl"),
	MIEVENT_INFO(909005007, "chgErrInfo", "NotChgInLowTemp", MIEVENT_UPLOAD_PLUG, 27,
		     MIEVENT_DATA_INT, 1, "tbat"),
	MIEVENT_INFO(909005008, "chgErrInfo", "NotChgInHighTemp", MIEVENT_UPLOAD_PLUG, 28,
		     MIEVENT_DATA_INT, 1, "tbat"),
	MIEVENT_INFO(909005009, "chgErrInfo", "DualBattLinkerAbsent", MIEVENT_UPLOAD_PLUG, 29,
		     MIEVENT_DATA_INT, 1, "status"),
	MIEVENT_INFO(909006010, "chgErrInfo", "SmartEnduraSocErr", MIEVENT_UPLOAD_PLUG, 30,
		     MIEVENT_DATA_INT, 1, "soc"),
	MIEVENT_INFO(909006011, "chgErrInfo", "SmartNaviSocErr", MIEVENT_UPLOAD_PLUG, 31,
		     MIEVENT_DATA_INT, 1, "soc"),
	MIEVENT_INFO(909007001, "chgErrInfo", "BattAuthFail", MIEVENT_UPLOAD_PLUG, 32,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909007002, "chgErrInfo", "ChgBattAuthFail", MIEVENT_UPLOAD_PLUG, 33,
		     MIEVENT_DATA_INT, 1, "status"),
	MIEVENT_INFO(909009003, "chgErrInfo", "AntiFail", MIEVENT_UPLOAD_PLUG, 34,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909010001, "chgStatInfo", "SoftCidTrigger", MIEVENT_UPLOAD_PLUG, 35,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909010002, "chgErrInfo", "BatteryOverVoltage", MIEVENT_UPLOAD_PLUG, 36,
		     MIEVENT_DATA_INT, 7, "targetVoltage", "vbat", "cycleCnt", "chgMode", "vacc",
		     "inParallelChg", "cpVbatOvpValue"),
	MIEVENT_INFO(909011001, "chgErrInfo", "WlsFastChgFail", MIEVENT_UPLOAD_PLUG, 37,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909011002, "chgErrInfo", "WlsQLow", MIEVENT_UPLOAD_PLUG, 38, MIEVENT_DATA_INT,
		     2, "chgQbase", "chgQreal"),
	MIEVENT_INFO(909012001, "chgErrInfo", "WlsRxOTP", MIEVENT_UPLOAD_PLUG, 39,
		     MIEVENT_DATA_INT, 1, "chgRxtemp"),
	MIEVENT_INFO(909012002, "chgErrInfo", "WlsRxOVP", MIEVENT_UPLOAD_PLUG, 40,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909012003, "chgErrInfo", "WlsRxOCP", MIEVENT_UPLOAD_PLUG, 41,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909012004, "chgErrInfo", "WlsTrxFod", MIEVENT_UPLOAD_PLUG, 42,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909012005, "chgErrInfo", "WlsTrxOCP", MIEVENT_UPLOAD_PLUG, 43,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909012006, "chgErrInfo", "WlsTrxUVLO", MIEVENT_UPLOAD_PLUG, 44,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909013001, "chgErrInfo", "WlsTrxI2cErr", MIEVENT_UPLOAD_PLUG, 45,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909013004, "chgErrInfo", "WlsRxI2cErr", MIEVENT_UPLOAD_PLUG, 46,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909007003, "chgErrInfo", "LoadSwitchI2cErr", MIEVENT_UPLOAD_PLUG, 47,
		     MIEVENT_DATA_NONE, 0),
	MIEVENT_INFO(909013002, "chgErrInfo", "WlsFwUpgradeErr", MIEVENT_UPLOAD_PLUG, 48,
		     MIEVENT_DATA_STR, 1, "errReason"),
	MIEVENT_INFO(909001006, "chgStatInfo", "ChargeSlowly", MIEVENT_UPLOAD_PLUG, 49,
		     MIEVENT_DATA_INT, 5, "maxPower", "initialRm", "endRm", "initialSoc",
		     "endSoc"),
	MIEVENT_INFO(909001007, "chgStatInfo", "NonStandardCharger", MIEVENT_UPLOAD_PLUG, 50,
		     MIEVENT_DATA_INT, 1, "chgType"),
	MIEVENT_INFO(909014003, "chgErrInfo", "BatteryOcd", MIEVENT_UPLOAD_PLUG, 51,
		     MIEVENT_DATA_INT, 13, "ocdCount", "ocdLastCycle", "hocdCount",
		     "hocdLastCycle", "uiSoc", "voltage", "temp", "LastOcdVoltage",
		     "LastOcdCurrent", "LastOcdTemp", "LastHocdVoltage", "LastHocdCurrent",
		     "LastHocdTemp"),
	MIEVENT_INFO(909014004, "chgErrInfo", "BatteryCuv", MIEVENT_UPLOAD_PLUG, 52,
		     MIEVENT_DATA_INT, 13, "cuvCount", "cuvLastCycle", "hcuvCount",
		     "hcuvLastCycle", "uiSoc", "voltage", "temp", "LastCuvVoltage",
		     "LastCuvCurrent", "LastCuvTemp", "LastHcuvVoltage", "LastHcuvCurrent",
		     "LastHcuvTemp"),
	MIEVENT_INFO(909014005, "chgErrInfo", "BatteryScd", MIEVENT_UPLOAD_PLUG, 53,
		     MIEVENT_DATA_INT, 5, "hscdCount", "hscdLastCycle", "LastHscdVoltage",
		     "LastHscdCurrent", "LastHscdTemp"),
	MIEVENT_INFO(909014006, "chgErrInfo", "BatteryCov", MIEVENT_UPLOAD_PLUG, 54,
		     MIEVENT_DATA_INT, 8, "covCount", "covLastCycle", "hcovCount", "hcovLastCycle",
		     "uiSoc", "voltage", "current", "temp"),
	MIEVENT_INFO(909014007, "chgErrInfo", "BatteryOcc", MIEVENT_UPLOAD_PLUG, 55,
		     MIEVENT_DATA_INT, 8, "occCount", "occLastCycle", "hoccCount", "hoccLastCycle",
		     "uiSoc", "voltage", "current", "temp"),
	MIEVENT_INFO(909014026, "chgStatInfo", "securityLevel", MIEVENT_UPLOAD_PLUG, 56,
		     MIEVENT_DATA_INT, 4, "Level", "controlSoc", "controlFv", "controlFcc"),
	MIEVENT_INFO(909014027, "chgErrInfo", "BattCapacityErr", MIEVENT_UPLOAD_PLUG, 57,
		     MIEVENT_DATA_INT, 8, "rsoc", "uiSoc", "vbat", "temp", "rm", "lastRm", "fcc",
		     "lastFcc"),
	MIEVENT_INFO(909003001, "chgStatInfo", "chgBattCycle", MIEVENT_UPLOAD_TIME, 0,
		     MIEVENT_DATA_INT, 1, "cycleCnt"),
	MIEVENT_INFO(909005001, "chgErrInfo", "FgI2cErr", MIEVENT_UPLOAD_TIME, 1, MIEVENT_DATA_INT,
		     1, "soc"),
	MIEVENT_INFO(909005002, "chgErrInfo", "CpI2cErr", MIEVENT_UPLOAD_TIME, 2, MIEVENT_DATA_INT,
		     2, "masterOk", "slaveOk"),
	MIEVENT_INFO(909006001, "chgErrInfo", "VbatSocNotMatch", MIEVENT_UPLOAD_TIME, 3,
		     MIEVENT_DATA_INT, 3, "vbat", "soc", "cycleCnt"),
	MIEVENT_INFO(909009001, "chgStatInfo", "TbatHot", MIEVENT_UPLOAD_TIME, 4, MIEVENT_DATA_INT,
		     4, "tbat", "tbatMax", "isCharging", "tboard"),
	MIEVENT_INFO(909009002, "chgStatInfo", "TbatCold", MIEVENT_UPLOAD_TIME, 5,
		     MIEVENT_DATA_INT, 4, "tbat", "tbatMin", "isCharging", "tboard"),
	MIEVENT_INFO(909014002, "chgErrInfo", "DualVbatDiff", MIEVENT_UPLOAD_TIME, 6,
		     MIEVENT_DATA_INT, 2, "chgBaseBattVol", "chgFlipBattVol"),
	MIEVENT_INFO(909011003, "chgStatInfo", "WlsMagCaseAttach", MIEVENT_UPLOAD_TIME, 7,
		     MIEVENT_DATA_NONE, 0),
};

void mca_charge_mievent_report(int event_index, void *data, int size)
{
	struct mca_event_uevent uevent = { 0 };
	struct misight_mievent *mievent;
	struct mievent_info *info;
	int i;

	if (event_index < 0 || event_index >= MIEVENT_INFO_MAX) {
		mca_log_err("event_index[%d] invalid", event_index);
		return;
	}

	info = &g_charge_mievent_info[event_index];
	if (info->param_num != size) {
		mca_log_err("data_type is int param size invalid\n");
		return;
	}

	if (!data && size) {
		mca_log_err("data_type is int param null invalid\n");
		return;
	}

	if (!strcmp(info->type, "chgErrInfo"))
		__mca_log_err("[ARCH-TF-CHARGER][" MCA_LOG_TAG "]%s:%d %s %s\n", __func__, __LINE__,
			      info->type, info->name);

	if (info->upload_type == MIEVENT_UPLOAD_PLUG) {
		struct mievent_plug_info *plug = &g_upload_type_plug_info[info->upload_index];

		if (plug->count >= plug->max_count) {
			plug->count++;
			return;
		}
		mca_log_err("event_code[%d][%s] must report fault\n", info->event_id, info->name);
		plug->count++;
	} else {
		time64_t now = ktime_get_coarse_boottime() / NSEC_PER_SEC;
		struct mievent_time_info *time = &g_upload_type_time_info[info->upload_index];

		if (time->count && now - time->last_time < time->interval) {
			time->count++;
			return;
		}
		mca_log_err("event_code[%d] must report fault\n", info->event_id);
		time->last_time = now;
		time->count++;
	}

	uevent.msg = "MCA_LOG_FULL_EVENT";
	uevent.len = strlen(uevent.msg);
	mca_event_report_uevent(&uevent);

	mievent = cdev_tevent_alloc(info->event_id);
	if (!mievent) {
		mca_log_err("cdev_tevent_alloc failed");
		return;
	}

	cdev_tevent_add_str(mievent, info->type, info->name);
	mca_log_err("[%d] [%s] [%s]\n", info->event_id, info->type, info->name);

	switch (info->data_type) {
	case MIEVENT_DATA_INT:
		for (i = 0; i < info->param_num; i++) {
			int *value = data;

			cdev_tevent_add_int(mievent, info->param[i], value[i]);
			mca_log_err("[%s] [%d]\n", info->param[i], value[i]);
		}
		break;
	case MIEVENT_DATA_STR:
		for (i = 0; i < info->param_num; i++) {
			char **value = data;

			if (strlen(value[i]) >= MIEVENT_STR_VALUE_MAX) {
				mca_log_err("[%s] [%s] String Len overflow\n", info->param[i],
					    value[i]);
				continue;
			}
			cdev_tevent_add_str(mievent, info->param[i], value[i]);
			mca_log_err("[%s] [%s]\n", info->param[i], value[i]);
		}
		break;
	default:
		break;
	}

	cdev_tevent_write(mievent);
	cdev_tevent_destroy(mievent);
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_report);

void mca_charge_mievent_set_state(int state, int event_index)
{
	struct mievent_info *info;
	int i;

	switch (state) {
	case MIEVENT_STATE_PLUG:
		if (event_index) {
			mca_log_info("don't plug out can't reset fault status");
			return;
		}
		for (i = 0; i < MIEVENT_PLUG_INFO_MAX; i++)
			g_upload_type_plug_info[i].count = 0;
		break;
	case MIEVENT_STATE_END:
		if (event_index < 0 || event_index >= MIEVENT_INFO_MAX) {
			mca_log_err("event_index[%d] invalid", event_index);
			return;
		}
		info = &g_charge_mievent_info[event_index];
		if (info->upload_type == MIEVENT_UPLOAD_TIME) {
			g_upload_type_time_info[info->upload_index].last_time = 0;
			g_upload_type_time_info[info->upload_index].count = 0;
		} else if (info->upload_type == MIEVENT_UPLOAD_PLUG) {
			g_upload_type_plug_info[info->upload_index].count = 0;
		}
		break;
	default:
		break;
	}
}
EXPORT_SYMBOL_GPL(mca_charge_mievent_set_state);

MODULE_DESCRIPTION("mca charge mievent");
MODULE_AUTHOR("lvxiaofeng@xiaomi.com");
MODULE_LICENSE("GPL v2");
