// SPDX-License-Identifier: GPL-2.0-only
#include <linux/ctype.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/workqueue.h>

#define bq_dbg(fmt, ...) __mca_log_debug("[fuelgauge_ic]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define bq_info(fmt, ...) __mca_log_info("[fuelgauge_ic]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define bq_err(fmt, ...) __mca_log_err("[fuelgauge_ic]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

enum bq_fg_reg_idx {
	BQ_FG_REG_CTRL, /* 0x00 */
	BQ_FG_REG_TEMP, /* 0x06 */
	BQ_FG_REG_VOLT, /* 0x08 */
	BQ_FG_REG_CN, /* 0x0C */
	BQ_FG_REG_AI, /* 0x14 */
	BQ_FG_REG_BATT_STATUS, /* 0x0A */
	BQ_FG_REG_X0E, /* 0x0E */
	BQ_FG_REG_X1A, /* 0x1A */
	BQ_FG_REG_X1E, /* 0x1E */
	BQ_FG_REG_TTE, /* 0x16 */
	BQ_FG_REG_TTF, /* 0x18 */
	BQ_FG_REG_FCC, /* 0x12 */
	BQ_FG_REG_RM, /* 0x10 */
	BQ_FG_REG_CC, /* 0x2A */
	BQ_FG_REG_SOC, /* 0x2C */
	BQ_FG_REG_SOH, /* 0x2E */
	BQ_FG_REG_CHG_VOL, /* 0x30 */
	BQ_FG_REG_CHG_CUR, /* 0x32 */
	BQ_FG_REG_DC, /* 0x3C */
	BQ_FG_REG_ALT_MAC, /* 0x3E */
	BQ_FG_REG_MAC_DATA, /* 0x40 */
	BQ_FG_REG_MAC_CHKSUM, /* 0x60 */
	BQ_FG_REG_MAC_DATA_LEN, /* 0x61 */
	BQ_FG_REG_X78, /* 0x78 */
	BQ_FG_REG_X79, /* 0x79 */
	BQ_FG_REG_X7B, /* 0x7B */
	BQ_FG_REG_X81, /* 0x81 */
	BQ_FG_REG_X83, /* 0x83 */
	BQ_FG_REG_X70, /* 0x70 */
	BQ_FG_REG_X71, /* 0x71 */
	BQ_FG_REG_X72, /* 0x72 */
	BQ_FG_REG_X85, /* 0x85 */
	BQ_FG_REG_X86, /* 0x86 */
	BQ_FG_REG_X87, /* 0x87 */
	BQ_FG_REG_X89, /* 0x89 */
	BQ_FG_REG_X8B, /* 0x8B */
	BQ_FG_REG_X8D, /* 0x8D */
	BQ_FG_REG_XA1, /* 0xA1 */
	BQ_FG_REG_XA3, /* 0xA3 */
	BQ_FG_REG_XA5, /* 0xA5 */
	BQ_FG_REG_XA7, /* 0xA7 */
	BQ_FG_REG_XA9, /* 0xA9 */
	BQ_FG_REG_X93, /* 0x93 */
	BQ_FG_REG_X94, /* 0x94 */
	BQ_FG_REG_X95, /* 0x95 */
	BQ_FG_REG_X97, /* 0x97 */
	BQ_FG_REG_X99, /* 0x99 */
	NUM_REGS,
};

struct mca_hwid {
	u32 rsvd;
	u32 country_version;
};

struct mca_log_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

struct mca_sysfs_attr_info {
	struct device_attribute attr;
	int sysfs_attr_name;
};

#define mca_sysfs_attr_ro(_func, _mode, _id, _name) \
	{ .attr = __ATTR(_name, _mode, _func##_show, NULL), .sysfs_attr_name = _id }
#define mca_sysfs_attr_rw(_func, _mode, _id, _name) \
	{ .attr = __ATTR(_name, _mode, _func##_show, _func##_store), .sysfs_attr_name = _id }

enum fg_attr_list {
	FG_PROP_CHIP_OK,
	FG_PROP_VBATT,
	FG_PROP_PACK_VBAT,
	FG_PROP_CO_STATUS,
	FG_PROP_IBATT,
	FG_PROP_RSOC,
	FG_PROP_TEMP,
	FG_PROP_ORIGINAL_TEMP,
	FG_PROP_CYCLECOUNT,
	FG_PROP_QMAX,
	FG_PROP_RM,
	FG_PROP_CHARGER_FULL,
	FG_PROP_SOH,
	FG_PROP_FCC_SOH,
	FG_PROP_FAST_CHARGE,
	FG_PROP_RESISTANCE_ID,
	FG_PROP_TSIM,
	FG_PROP_TAMBINET,
	FG_PROP_TREMQ,
	FG_PROP_TFULLCHGQ,
	FG_PROP_AVERCURRENT,
	FG_PROP_SEAL,
	FG_PROP_IF_SIG,
	FG_PROP_DF_CHECK,
	FG_PROP_CHEM_DF_SIGN,
	FG_PROP_VENDOR,
	FG_PROP_PACK_VENDOR,
	FG_PROP_CELL_VENDOR,
	FG_PROP_EEPROM_VERSION,
	FG_PROP_DESIGN_CAPACITY,
	FG_PROP_CALC_RVALUE,
	FG_PROP_AGED_FLAG,
	FG_PROP_UI_SOH,
	FG_PROP_BATT_SN,
	FG_PROP_MANUFACTURING_DATE,
	FG_PROP_FIRST_USAGE_DATE,
	FG_PROP_FAKE_FIRST_USAGE_DATE,
	FG_PROP_SOH_NEW,
	FG_PROP_DOD_COUNT,
	FG_PROP_COUNT_LEVEL1,
	FG_PROP_COUNT_LEVEL2,
	FG_PROP_COUNT_LEVEL3,
	FG_PROP_COUNT_LT,
	FG_PROP_CUTOFF_VOL,
	FG_PROP_DEVICE_NAME,
	FG_PROP_MAX_TEMP_OCCUR_TIME,
	FG_PROP_RUN_TIME,
	FG_PROP_MAX_TEMP_TIME,
	FG_PROP_TOTAL_FW_RUNTIME,
	FG_PROP_TEMP_MAX,
	FG_PROP_TIME_HT,
	FG_PROP_TIME_OT,
	FG_PROP_PEAK_FLAG,
	FG_PROP_ISC,
	FG_PROP_SOA,
	FG_PROP_CURRENT_DEVIATION,
	FG_PROP_POWER_DEVIATION,
	FG_PROP_AVERAGE_CURRENT,
	FG_PROP_AVERAGE_TEMPERATURE,
	FG_PROP_START_LEARNING,
	FG_PROP_STOP_LEARNING,
	FG_PROP_ACTION_POWER,
	FG_PROP_LEARNING_POWER,
	FG_PROP_LEARNING_POWER_DEV,
	FG_PROP_LEARNING_TIME_DEV,
	FG_PROP_CONSTANT_POWER,
	FG_PROP_REMAINING_TIME,
	FG_PROP_REFERANCE_POWER,
	FG_PROP_NVT_REFERANCE_POWER,
	FG_PROP_REFERANCE_CURRENT,
	FG_PROP_START_LEARNING_B,
	FG_PROP_STOP_LEARNING_B,
	FG_PROP_LEARNING_POWER_B,
	FG_PROP_ACTION_POWER_B,
	FG_PROP_LEARNING_POWER_DEV_B,
	FG_PROP_REL_SOH,
	FG_PROP_REL_SOH_CYCLECOUNT,
	FG_PROP_EIS_SOH,
	FG_PROP_EIS_SOH_CYCLECOUNT,
	FG_PROP_QMAX_CYCLECOUNT,
	FG_PROP_BATT_USE_ENVIRONMENT,
	FG_PROP_MAX_LIFE_VOL,
	FG_PROP_MIN_LIFE_VOL,
	FG_PROP_MAX_LIFE_TEMP,
	FG_PROP_MIN_LIFE_TEMP,
	FG_PROP_OVER_VOL_DURATION,
	FG_PROP_FC,
	FG_PROP_CSD_FLAG,
	FG_PROP_CSD_R1,
	FG_PROP_CSD_R2,
	FG_PROP_DCR_SLOPE1,
	FG_PROP_DCR_SLOPE2,
	FG_PROP_DCR_SLOPE3,
	FG_PROP_CHARGE_ABSOC,
	FG_PROP_MAX_DSG_CURRENT,
	FG_PROP_MIN_TEMP,
	FG_PROP_MIN_VOLTAGE,
	FG_PROP_CUV_COUNT,
	FG_PROP_CUV_LAST_CYCLE,
	FG_PROP_HCUV_COUNT,
	FG_PROP_HCUV_LAST_CYCLE,
	FG_PROP_OCD_COUNT,
	FG_PROP_OCD_LAST_CYCLE,
	FG_PROP_HOCD_COUNT,
	FG_PROP_HOCD_LAST_CYCLE,
	FG_PROP_HSCD_COUNT,
	FG_PROP_HSCD_LAST_CYCLE,
	FG_PROP_MIXFET_DELAY,
	FG_PROP_MIXFET_TIMEOUT,
	FG_PROP_MIXFET_ENABLE,
	FG_PROP_CO_AUTO_OPEN,
	FG_PROP_V_SILOSS,
	FG_PROP_I_AVER,
	FG_PROP_IM_QMAX,
	FG_PROP_IM_QMAX_CC,
	FG_PROP_IM_QMAX_DOD1,
	FG_PROP_IM_QMAX_DOD2,
	FG_PROP_SOH_LEARN1,
	FG_PROP_SOH_LEARN1_CC,
	FG_PROP_SOH_LEARN2,
	FG_PROP_SOH_LEARN2_CC,
	FG_PROP_SOH_LEARN3,
	FG_PROP_SOH_LEARN3_CC,
	FG_PROP_FW_VER,
	FG_PROP_LOCK_ADDR,
	FG_PROP_STANDARD_ADDR,
	FG_PROP_MAC_ADDR,
	FG_PROP_FREE_ADDR,
	FG_PROP_SUPPORT_BATT_MANAGER_4P0,
	FG_PROP_FAST_MODE_TIMES,
	FG_PROP_COMP_AVER_CURR,
	FG_PROP_UPGRADE_FW,
};

struct fg_batt_abnormal_info {
	int cuv_count;
	int cuv_last_cycle;
	int cuv_info1;
	int cuv_info2;
	int cuv_info3;
	int hcuv_count;
	int hcuv_last_cycle;
	int hcuv_info1;
	int hcuv_info2;
	int hcuv_info3;
	int ocd_count;
	int ocd_last_cycle;
	int ocd_info1;
	int ocd_info2;
	int ocd_info3;
	int hocd_count;
	int hocd_last_cycle;
	int hocd_info1;
	int hocd_info2;
	int hocd_info3;
	int hscd_count;
	int hscd_last_cycle;
	int hscd_info1;
	int hscd_info2;
	int hscd_info3;
	int ext1_count;
	int ext1_last_cycle;
	int ext2_count;
	int ext2_last_cycle;
	int ext3_count;
	int ext3_last_cycle;
	int ext4_count;
	int ext4_last_cycle;
};

struct bq_fw_upgrade_info {
	char vendor[20];
	char model[20];
	int fw_version;
	int ffc_cycle_cnt;
	int ffc_cycles[4];
	int normal_cycle_cnt;
	int normal_cycles[4];
	int ffc_volt_cnt;
	int ffc_volts[5];
	int normal_volt_cnt;
	int normal_volts[20];
	int delta_v;
	u8 pending;
	char input[256];
};
static_assert(sizeof(struct bq_fw_upgrade_info) == 456);

struct bq_fg_chip {
	struct device *dev;
	struct device *sysfs_dev;
	struct i2c_client *client;
	u8 rsvd_24[24];
	int ic_role;
	int charge_full_design;
	int soh_th;
	int cycle_th;
	int cycle_step;
	int resistance_id;
	struct mutex i2c_rw_lock;
	int suspended;
	int auth_busy;
	u8 rsvd_128[5];
	u8 regs[NUM_REGS];
	char chip_device_name[8];
	char fake_device_name[8];
	char device_name[6][8];
	int dt_device_name_cnt;
	int dt_fg_vendor;
	char fw_ver[12];
	u8 eeprom_version;
	u8 batt_fc;
	u8 batt_fd;
	u8 batt_dsg;
	u8 batt_rca;
	u8 gauge_fc;
	u8 gauge_fd;
	u8 gauge_tc;
	u8 gauge_td;
	u8 support_volt_record;
	u8 support_bm_4p0;
	u8 support_sn_v2026;
	u8 ota_version;
	u8 ota_start_addr;
	u8 ota_byte_len;
	u8 rsvd_279[1];
	u8 *record_voltage;
	u8 rsvd_288[16];
	int last_temp;
	int last_volt;
	int last_curr;
	int last_rm;
	int last_fcc;
	int last_rsoc;
	int last_cycle_count;
	int last_soh;
	u8 rsvd_336[8];
	u8 verify_digest[32];
	u8 rsvd_376[4];
	int authentic;
	u8 rsvd_384[4];
	u8 unseal_key[4];
	u8 rsvd_392[2];
	u8 chip_err;
	u8 rsvd_395[17];
	u8 fast_mode;
	u8 shutdown_flag;
	u8 rsvd_414[2];
	int lt_max_volt;
	int lt_min_volt;
	int lt_max_dsg_curr;
	int lt_max_temp;
	int lt_min_temp;
	int lt_run_time;
	int lt_time_lt;
	int lt_time_ht;
	int lt_time_ot;
	u8 rsvd_452[4];
	const char *cell_vendor;
	int fg_vendor;
	int pack_vendor;
	int fake_cycle_count;
	int fake_temp;
	int fake_isc;
	int fake_csd_flag;
	int adapt_power;
	int aged_flag;
	int ui_soh;
	int dod_count_l1;
	int dod_count_l2;
	int dod_count_l3;
	int dod_count_lt;
	int fake_count_l1;
	int fake_count_l2;
	int fake_count_l3;
	int fake_count_lt;
	int ota_state;
	int fake_soh;
	int max_dsg_current;
	int min_temp;
	int min_voltage;
	struct fg_batt_abnormal_info abn;
	int mixfet_delay;
	int mixfet_timeout;
	int mixfet_enable;
	int original_temp;
	int fake_vsiloss;
	int fake_iaver;
	int lock_addr;
	int standard_addr;
	u8 mac_addr_buf[36];
	u8 free_addr_buf[260];
	u8 adapt_power_valid;
	u8 device_name_valid;
	u8 rsvd_1014[2];
	int base_termv;
	int delta_soh_cnt;
	struct { int a; int b; } delta_soh[16];
	u8 fcc_default;
	u8 rsvd_1153[3];
	int fake_fcc;
	int fake_rm;
	struct bq_fw_upgrade_info fw_info;
	u8 rsvd_1620[4];
	struct delayed_work fw_upgrade_work;
	u8 is_g2_new_version;
	u8 rsvd_1729[7];
};

static_assert(sizeof(struct bq_fg_chip) == 1736);
static_assert(offsetof(struct bq_fg_chip, dev) == 0);
static_assert(offsetof(struct bq_fg_chip, sysfs_dev) == 8);
static_assert(offsetof(struct bq_fg_chip, client) == 16);
static_assert(offsetof(struct bq_fg_chip, ic_role) == 48);
static_assert(offsetof(struct bq_fg_chip, charge_full_design) == 52);
static_assert(offsetof(struct bq_fg_chip, soh_th) == 56);
static_assert(offsetof(struct bq_fg_chip, cycle_th) == 60);
static_assert(offsetof(struct bq_fg_chip, cycle_step) == 64);
static_assert(offsetof(struct bq_fg_chip, resistance_id) == 68);
static_assert(offsetof(struct bq_fg_chip, i2c_rw_lock) == 72);
static_assert(offsetof(struct bq_fg_chip, suspended) == 120);
static_assert(offsetof(struct bq_fg_chip, auth_busy) == 124);
static_assert(offsetof(struct bq_fg_chip, regs) == 133);
static_assert(offsetof(struct bq_fg_chip, chip_device_name) == 180);
static_assert(offsetof(struct bq_fg_chip, fake_device_name) == 188);
static_assert(offsetof(struct bq_fg_chip, device_name) == 196);
static_assert(offsetof(struct bq_fg_chip, dt_device_name_cnt) == 244);
static_assert(offsetof(struct bq_fg_chip, dt_fg_vendor) == 248);
static_assert(offsetof(struct bq_fg_chip, fw_ver) == 252);
static_assert(offsetof(struct bq_fg_chip, eeprom_version) == 264);
static_assert(offsetof(struct bq_fg_chip, batt_fc) == 265);
static_assert(offsetof(struct bq_fg_chip, batt_fd) == 266);
static_assert(offsetof(struct bq_fg_chip, batt_dsg) == 267);
static_assert(offsetof(struct bq_fg_chip, batt_rca) == 268);
static_assert(offsetof(struct bq_fg_chip, gauge_fc) == 269);
static_assert(offsetof(struct bq_fg_chip, gauge_fd) == 270);
static_assert(offsetof(struct bq_fg_chip, gauge_tc) == 271);
static_assert(offsetof(struct bq_fg_chip, gauge_td) == 272);
static_assert(offsetof(struct bq_fg_chip, support_volt_record) == 273);
static_assert(offsetof(struct bq_fg_chip, support_bm_4p0) == 274);
static_assert(offsetof(struct bq_fg_chip, support_sn_v2026) == 275);
static_assert(offsetof(struct bq_fg_chip, ota_version) == 276);
static_assert(offsetof(struct bq_fg_chip, ota_start_addr) == 277);
static_assert(offsetof(struct bq_fg_chip, ota_byte_len) == 278);
static_assert(offsetof(struct bq_fg_chip, record_voltage) == 280);
static_assert(offsetof(struct bq_fg_chip, last_temp) == 304);
static_assert(offsetof(struct bq_fg_chip, last_volt) == 308);
static_assert(offsetof(struct bq_fg_chip, last_curr) == 312);
static_assert(offsetof(struct bq_fg_chip, last_rm) == 316);
static_assert(offsetof(struct bq_fg_chip, last_fcc) == 320);
static_assert(offsetof(struct bq_fg_chip, last_rsoc) == 324);
static_assert(offsetof(struct bq_fg_chip, last_cycle_count) == 328);
static_assert(offsetof(struct bq_fg_chip, last_soh) == 332);
static_assert(offsetof(struct bq_fg_chip, verify_digest) == 344);
static_assert(offsetof(struct bq_fg_chip, authentic) == 380);
static_assert(offsetof(struct bq_fg_chip, unseal_key) == 388);
static_assert(offsetof(struct bq_fg_chip, chip_err) == 394);
static_assert(offsetof(struct bq_fg_chip, fast_mode) == 412);
static_assert(offsetof(struct bq_fg_chip, shutdown_flag) == 413);
static_assert(offsetof(struct bq_fg_chip, lt_max_volt) == 416);
static_assert(offsetof(struct bq_fg_chip, lt_min_volt) == 420);
static_assert(offsetof(struct bq_fg_chip, lt_max_dsg_curr) == 424);
static_assert(offsetof(struct bq_fg_chip, lt_max_temp) == 428);
static_assert(offsetof(struct bq_fg_chip, lt_min_temp) == 432);
static_assert(offsetof(struct bq_fg_chip, lt_run_time) == 436);
static_assert(offsetof(struct bq_fg_chip, lt_time_lt) == 440);
static_assert(offsetof(struct bq_fg_chip, lt_time_ht) == 444);
static_assert(offsetof(struct bq_fg_chip, lt_time_ot) == 448);
static_assert(offsetof(struct bq_fg_chip, cell_vendor) == 456);
static_assert(offsetof(struct bq_fg_chip, fg_vendor) == 464);
static_assert(offsetof(struct bq_fg_chip, pack_vendor) == 468);
static_assert(offsetof(struct bq_fg_chip, fake_cycle_count) == 472);
static_assert(offsetof(struct bq_fg_chip, fake_temp) == 476);
static_assert(offsetof(struct bq_fg_chip, fake_isc) == 480);
static_assert(offsetof(struct bq_fg_chip, fake_csd_flag) == 484);
static_assert(offsetof(struct bq_fg_chip, adapt_power) == 488);
static_assert(offsetof(struct bq_fg_chip, aged_flag) == 492);
static_assert(offsetof(struct bq_fg_chip, ui_soh) == 496);
static_assert(offsetof(struct bq_fg_chip, dod_count_l1) == 500);
static_assert(offsetof(struct bq_fg_chip, dod_count_l2) == 504);
static_assert(offsetof(struct bq_fg_chip, dod_count_l3) == 508);
static_assert(offsetof(struct bq_fg_chip, dod_count_lt) == 512);
static_assert(offsetof(struct bq_fg_chip, fake_count_l1) == 516);
static_assert(offsetof(struct bq_fg_chip, fake_count_l2) == 520);
static_assert(offsetof(struct bq_fg_chip, fake_count_l3) == 524);
static_assert(offsetof(struct bq_fg_chip, fake_count_lt) == 528);
static_assert(offsetof(struct bq_fg_chip, ota_state) == 532);
static_assert(offsetof(struct bq_fg_chip, fake_soh) == 536);
static_assert(offsetof(struct bq_fg_chip, max_dsg_current) == 540);
static_assert(offsetof(struct bq_fg_chip, min_temp) == 544);
static_assert(offsetof(struct bq_fg_chip, min_voltage) == 548);
static_assert(offsetof(struct bq_fg_chip, abn) == 552);
static_assert(offsetof(struct bq_fg_chip, mixfet_delay) == 684);
static_assert(offsetof(struct bq_fg_chip, mixfet_timeout) == 688);
static_assert(offsetof(struct bq_fg_chip, mixfet_enable) == 692);
static_assert(offsetof(struct bq_fg_chip, original_temp) == 696);
static_assert(offsetof(struct bq_fg_chip, fake_vsiloss) == 700);
static_assert(offsetof(struct bq_fg_chip, fake_iaver) == 704);
static_assert(offsetof(struct bq_fg_chip, lock_addr) == 708);
static_assert(offsetof(struct bq_fg_chip, standard_addr) == 712);
static_assert(offsetof(struct bq_fg_chip, mac_addr_buf) == 716);
static_assert(offsetof(struct bq_fg_chip, free_addr_buf) == 752);
static_assert(offsetof(struct bq_fg_chip, adapt_power_valid) == 1012);
static_assert(offsetof(struct bq_fg_chip, device_name_valid) == 1013);
static_assert(offsetof(struct bq_fg_chip, base_termv) == 1016);
static_assert(offsetof(struct bq_fg_chip, delta_soh_cnt) == 1020);
static_assert(offsetof(struct bq_fg_chip, delta_soh) == 1024);
static_assert(offsetof(struct bq_fg_chip, fcc_default) == 1152);
static_assert(offsetof(struct bq_fg_chip, fake_fcc) == 1156);
static_assert(offsetof(struct bq_fg_chip, fake_rm) == 1160);
static_assert(offsetof(struct bq_fg_chip, fw_info) == 1164);
static_assert(offsetof(struct bq_fg_chip, fw_upgrade_work) == 1624);
static_assert(offsetof(struct bq_fg_chip, is_g2_new_version) == 1728);

struct fg_batt_info_data {
	int curr;
	int volt;
	int temp;
	int original_temp;
	int rsoc;
	int rm;
	int fcc;
	int cycle_count;
	int soh;
};

struct platform_fg_ic_ops {
	int (*read_probe_ok)(void *data, char *buf);
	int (*read_batt_info)(void *data, void *info);
	void *rsvd2;
	int (*read_rsoc)(void *data, int *val);
	int (*read_current)(void *data, int *val);
	int (*read_volt)(void *data, int *val);
	int (*set_temperature)(void *data, int val);
	int (*read_temperature)(void *data, int *val);
	int (*read_original_temperature)(void *data, int *val);
	void *rsvd9;
	int (*read_status)(void *data);
	int (*read_rm)(void *data, int *val);
	int (*get_fastcharge_mode)(void *data, int *val);
	int (*set_fastcharge_mode)(void *data, u8 val);
	int (*read_charging_voltage)(void *data, int *val);
	int (*get_chip_ok)(void *data, int *val);
	int (*read_cyclecount)(void *data, int *val);
	void *rsvd17;
	int (*read_tte)(void *data, int *val);
	int (*read_ttf)(void *data, int *val);
	int (*read_fcc)(void *data, int *val);
	int (*read_dc)(void *data, int *val);
	int (*read_soh)(void *data, int *val);
	int (*get_temp_max)(void *data, int *val);
	int (*get_time_ot)(void *data, int *val);
	int (*get_batt_cell_info)(void *data, const char **val);
	int (*set_verify_digest)(void *data, char *buf);
	int (*get_verify_digest)(void *data, char *buf);
	int (*set_authentic)(void *data, int val);
	int (*get_authentic)(void *data, int *val);
	int (*get_error_state)(void *data, char *buf);
	int (*get_cutoff_voltage)(void *data, int *val);
	int (*set_cutoff_voltage)(void *data, int val);
	int (*get_dod_count)(void *data);
	int (*get_count_level1)(void *data, int *val);
	int (*get_count_level2)(void *data, int *val);
	int (*get_count_level3)(void *data, int *val);
	int (*get_vsiloss)(void *data, int *val);
	int (*get_iaver)(void *data, int *val);
	int (*get_count_lowtemp)(void *data, int *val);
	int (*set_clear_count_data)(void *data);
	int (*get_adapt_power)(void *data, int *val);
	int (*get_aged_flag)(void *data, int *val);
	int (*get_isc_alert_level)(void *data, int *val);
	int (*get_soa_alert_level)(void *data, int *val);
	int (*get_raw_soc)(void *data, int *val);
	void (*update_data_work)(void *data);
	int (*get_device_name)(void *data, const char **val);
	int (*get_temp_min)(void *data, int *val);
	void (*set_force_report_full)(void *data);
	int (*read_fc)(void *data, char *buf);
	int (*set_co)(void *data, u8 val);
	int (*get_calibration_ffc_iterm)(void *data, int *val);
	int (*get_real_supplement_energy)(void *data, int *val);
	int (*get_calibration_charge_energy)(void *data, int *val);
	void (*fl4p0_enable_check)(void *data);
	void (*get_ui_soh)(void *data, int *val);
	void (*get_pack_vendor)(void *data, int *val);
	unsigned long (*get_calc_rvalue)(void *data);
	int (*get_batt_sn)(void *data, char *buf);
	void (*get_batt_abnormal_info)(void *data, void *info);
	int (*get_csd_flag)(void *data, int *val);
	int (*get_batt_qmax)(void *data, int *val);
	int (*get_fg_vendor)(void *data, int *val);
	int (*set_reboot_vol_thr)(void *data, u8 val);
	int (*get_fast_mode_times)(void *data, int *val);
	int (*set_fast_mode_times)(void *data, int val);
	int (*get_cc_coulomb_integral)(void *data, int *val);
	int (*set_clear_cycle)(void *data);
	int (*get_clear_cycle_flag)(void *data, int *val);
	int (*get_fcc_default)(void *data, char *buf);
};
static_assert(sizeof(struct platform_fg_ic_ops) == 0x238);

extern __printf(1, 2) void __mca_log_debug(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_info(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_err(const char *fmt, ...) __weak;
extern struct mca_hwid *mca_get_hwid_info(void) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name, u32 *val, u32 def) __weak;
extern int mca_parse_dts_u8(struct device_node *np, const char *name, u8 *val, u8 def) __weak;
extern int mca_parse_dts_u8_array(struct device_node *np, const char *name, u8 *arr, int len) __weak;
extern int mca_parse_dts_u32_count(struct device_node *np, const char *name, int max_rows, int row_len) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name, u32 *arr, int len) __weak;
extern int mca_parse_dts_count_strings(struct device_node *np, const char *name, int max_rows, int row_len) __weak;
extern int mca_parse_dts_string_index(struct device_node *np, const char *name, int idx, const char **out) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl, int len) __weak;
extern struct mca_sysfs_attr_info *mca_sysfs_lookup_attr(const char *name, struct mca_sysfs_attr_info *tbl, int count) __weak;
extern struct device *mca_sysfs_create_group(const char *cls, const char *name, const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_group(const char *cls, struct device *dev, const struct attribute_group *grp) __weak;
extern int mca_log_charge_log_register(int type, struct mca_log_charge_log_ops *ops, void *data) __weak;
extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int platform_fg_ic_ops_register(int role, void *data, struct platform_fg_ic_ops *ops) __weak;
extern int platform_class_buckchg_ops_get_online(int role, int *online) __weak;
extern int platform_class_wireless_is_present(int role, int *present) __weak;

static ssize_t fg_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t fg_sysfs_store(struct device *dev, struct device_attribute *attr, const char *buf, size_t count);
static u8 checksum(u8 *data, u8 len);
static int fg_mac_read_block(struct bq_fg_chip *bq, u16 cmd, u8 *buf, u8 len);
static int fg_get_cutoff_voltage(struct bq_fg_chip *bq, int *val);
static int __fg_read_word(struct i2c_client *client, u8 reg, u16 *val);
static int __fg_read_block(struct i2c_client *client, u8 reg, u8 *buf, int len);
static int __fg_write_block(struct i2c_client *client, u8 reg, const u8 *data, int len);
static int fg_read_byte(struct bq_fg_chip *bq, u8 reg, u8 *val);
static int fg_read_status(struct bq_fg_chip *bq);
static void fg_unseal_send_key_for_ti(struct bq_fg_chip *bq);
static int fg_write_word(struct bq_fg_chip *bq, u8 reg, u16 val);
static int fg_mac_write_block(struct bq_fg_chip *bq, u16 cmd, u8 *data, u8 len);
static int __fg_mac_write_block(struct bq_fg_chip *bq, u16 cmd, u8 *data, u8 len);
static int fg_write_byte(struct bq_fg_chip *bq, u8 reg);
static int fg_parse_int_array(char **buf, int *arr, int max);
static void fg_G2_new_version_cloude_modify_fw_info(struct bq_fg_chip *bq);
static void fg_G2_cloude_modify_fw_info(struct bq_fg_chip *bq);
static int get_verify_digest(struct bq_fg_chip *bq, char *buf);
static int fg_toggle_co(struct bq_fg_chip *bq, u8 cmd, int open, u8 *key);
static int fg_read_clrcls(struct bq_fg_chip *bq, u8 *flag);
static int fg_set_seal_new(struct bq_fg_chip *bq, int unseal);

static const int days_in_month[13] = {
	0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
};

static bool yyyymmdd_valid(const char *date)
{
	int year, month, day, max_day, i;

	if (!date || strnlen(date, 8) != 8)
		return false;
	if (date[8] != '\n' && date[8] != '\0')
		return false;
	for (i = 0; i < 8; i++)
		if (!isdigit(date[i]))
			return false;

	year = (date[0] - '0') * 1000 + (date[1] - '0') * 100 + (date[2] - '0') * 10 + (date[3] - '0');
	month = (date[4] - '0') * 10 + (date[5] - '0');
	day = (date[6] - '0') * 10 + (date[7] - '0');
	if (year < 2000 || month < 1 || month > 12)
		return false;

	if (month == 2 && ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0))
		max_day = 29;
	else
		max_day = days_in_month[month];

	return day > 0 && day <= max_day;
}

static const char * const fg_pack_vendor_str[] = {
	"BYD", "COSLIGHT", "SUNWODA", "NVT", "SCUD", "TWS", "LISHEN", "DESAY",
};

static int fg_read_word(struct bq_fg_chip *bq, u8 reg, u16 *val)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag == 1) {
		mutex_unlock(&bq->i2c_rw_lock);
		return 0;
	}
	ret = __fg_read_word(bq->client, reg, val);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static void fg_get_chip_ok(struct bq_fg_chip *bq, int *val)
{
	int retry = 5;
	u16 data = 0;
	int ret;

	while (retry--) {
		ret = fg_read_word(bq, bq->regs[BQ_FG_REG_VOLT], &data);
		if (ret < 0) {
			bq->chip_err = 1;
			break;
		}
		if (data) {
			bq->chip_err = 0;
			break;
		}
		if (!retry)
			bq->chip_err = 1;
		usleep_range(30000, 31000);
	}

	*val = !bq->chip_err;
}

static void fg_convert_bytes_to_volt(struct bq_fg_chip *bq, u16 data)
{
	int volt = data;

	if (volt > 5000) {
		bq_err("volt out of range: %d\n", volt);
		volt = bq->last_volt;
	}
	if (!volt && bq->last_volt > 0)
		volt = bq->last_volt;
	bq->last_volt = volt;
	bq_dbg("volt: %d\n", volt);
}

static int fg_read_volt(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->chip_err)
		return 3700;

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_VOLT], &data);
	if (ret < 0) {
		bq_err("could not read volt ret = %d\n", ret);
		return ret;
	}

	fg_convert_bytes_to_volt(bq, data);
	*val = bq->last_volt;

	return 0;
}

static void fg_read_packvolt(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->chip_err)
		return;

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X0E], &data);
	if (ret < 0) {
		bq_err("could not read volt ret = %d\n", ret);
		return;
	}

	fg_convert_bytes_to_volt(bq, data);
	*val = bq->last_volt;
}

static void fg_read_co_status(struct bq_fg_chip *bq, int *val)
{
	u8 data = 0;

	if (fg_mac_read_block(bq, 84, &data, 1) < 0)
		bq_err("Failed to read CO state\n");

	*val = !!(data & 0x04);
}

static void fg_convert_bytes_to_curr(struct bq_fg_chip *bq, u16 data)
{
	int curr;

	if (data > 0x8000)
		curr = 0x10000 - data;
	else
		curr = -data;

	if (curr > 16000 || curr < -25000) {
		bq_err("current out of range: %d\n", curr);
		curr = bq->last_curr / 1000;
	}
	bq->last_curr = curr * 1000;
	bq_dbg("temp_curr: %d, curr: %d\n", data, curr * 1000);
}

static int fg_read_current(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->chip_err) {
		*val = -500000;
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_CN], &data);
	if (ret < 0) {
		bq_err("could not read current, ret = %d\n", ret);
		*val = 0;
		return ret;
	}

	fg_convert_bytes_to_curr(bq, data);
	*val = bq->last_curr;

	return 0;
}

static int fg_read_rsoc(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_SOC], &data);
	if (ret < 0) {
		bq_info("could not read RSOC, ret = %d\n", ret);
		return ret;
	}

	bq->last_rsoc = data;
	*val = data;

	return 0;
}

static int fg_convert_bytes_to_temp(struct bq_fg_chip *bq, u16 data)
{
	int temp = data - 2730;

	if (temp > 1280 || temp < -1280) {
		bq_err("temperature out of range: %d\n", temp);
		temp = bq->last_temp;
	}
	if (bq->fake_temp != -999)
		temp = bq->fake_temp;
	bq->last_temp = temp;

	return temp;
}

static int fg_read_temperature(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->fake_temp != -999) {
		*val = bq->fake_temp;
		return 0;
	}
	if (bq->chip_err == 1) {
		*val = 250;
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_TEMP], &data);
	if (ret < 0) {
		bq_info("could not read temperature, ret = %d\n", ret);
		return ret;
	}

	*val = fg_convert_bytes_to_temp(bq, data);

	return 0;
}

static void fg_convert_bytes_to_original_temp(struct bq_fg_chip *bq, u16 data)
{
	int temp = data - 2730;

	if (temp > 1280 || temp < -1280) {
		bq_err("temperature out of range: %d\n", temp);
		temp = bq->original_temp;
	}
	if (bq->fake_temp != -999)
		temp = bq->fake_temp;
	bq->original_temp = temp;
	bq_info("temperature: %d\n", temp);
}

static int fg_read_original_temperature(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->chip_err == 1) {
		*val = 250;
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X1E], &data);
	if (ret < 0) {
		bq_info("could not read temperature, ret = %d\n", ret);
		return ret;
	}

	fg_convert_bytes_to_original_temp(bq, data);
	*val = bq->original_temp;

	return 0;
}

static int fg_read_cyclecount(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int cc, ret;

	if (bq->fake_cycle_count) {
		*val = bq->fake_cycle_count;
		return 0;
	}

	if (bq->regs[BQ_FG_REG_CC] == 0xFF) {
		bq_info("Cycle Count not supported!\n");
		return -1;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_CC], &data);
	if (ret < 0) {
		bq_info("could not read Cycle Count, ret=%d\n", ret);
		return ret;
	}

	cc = data;
	if (bq->fake_cycle_count)
		cc = bq->fake_cycle_count;
	bq->last_cycle_count = cc;
	*val = cc;

	return 0;
}

static int fg_read_qmax(struct bq_fg_chip *bq, int *val)
{
	u16 data[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 113, (u8 *)data, 10);
	if (ret < 0)
		return ret;

	*val = data[4];
	if (!data[4]) {
		ret = fg_mac_read_block(bq, 117, (u8 *)data, 2);
		if (ret >= 0)
			*val = data[0];
	}

	return ret;
}

static int fg_convert_bytes_to_rm(struct bq_fg_chip *bq, u16 data)
{
	int rm;

	if (data > 15000) {
		bq_err("rm out of range: %d\n", data);
		rm = bq->last_rm;
	} else {
		rm = data * 1000;
		if (!data && bq->last_rm > 2500999)
			rm = bq->last_rm;
	}
	bq->last_rm = rm;

	return rm;
}

static int fg_read_rm(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_RM] == 0xFF) {
		bq_info("RemainingCapacity command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_RM], &data);
	if (ret < 0) {
		bq_info("could not read DC, ret=%d\n", ret);
		return ret;
	}

	if (bq->fake_rm)
		*val = bq->fake_rm;
	else
		*val = fg_convert_bytes_to_rm(bq, data);

	return 0;
}

static int fg_convert_bytes_to_fcc(struct bq_fg_chip *bq, u16 data)
{
	int fcc;

	if (data > 15000) {
		bq_err("fcc out of range: %d\n", data);
		fcc = bq->last_fcc;
		bq->fcc_default = 0;
	} else {
		bq->fcc_default = 0;
		fcc = data * 1000;
		if (!data) {
			if (bq->last_fcc > 0) {
				fcc = bq->last_fcc;
			} else if (!bq->last_fcc) {
				bq->fcc_default = 1;
				fcc = 2500000;
			}
		}
	}
	bq->last_fcc = fcc;

	return fcc;
}

static int fg_read_fcc(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_FCC] == 0xFF) {
		bq_info("FCC command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_FCC], &data);
	if (ret < 0) {
		bq_info("could not read FCC ret %d\n", ret);
		return ret;
	}

	if (bq->fake_fcc)
		*val = bq->fake_fcc;
	else
		*val = fg_convert_bytes_to_fcc(bq, data);

	return 0;
}

static int fg_read_soh(struct bq_fg_chip *bq, int *val)
{
	u16 soh = 0;
	int cutoff = 0;
	int delta, i, ret;

	if (bq->fake_soh != -1) {
		*val = bq->fake_soh;
		return 0;
	}

	if (bq->regs[BQ_FG_REG_SOH] == 0xFF) {
		bq_info("SOH command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_SOH], &soh);
	if (ret < 0) {
		bq_info("could not read SOH, ret=%d\n", ret);
		return ret;
	}

	if (bq->base_termv) {
		fg_get_cutoff_voltage(bq, &cutoff);
		delta = cutoff - bq->base_termv;
		for (i = bq->delta_soh_cnt - 1; i >= 0; i--) {
			if (delta > bq->delta_soh[i].a) {
				soh += bq->delta_soh[i].b;
				if (soh >= 100)
					soh = 100;
				break;
			}
		}
	}

	*val = soh;

	return 0;
}

static void fg_read_fcc_soh(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = { 0 };
	int ret;

	if (bq->fg_vendor)
		return;

	ret = fg_mac_read_block(bq, 119, data, 2);
	if (ret < 0)
		bq_info("could not read FCC_SOH, ret=%d\n", ret);
	else
		*val = (data[0] << 8) | data[1];
}

static int fg_read_tsim(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 115, data, 36);
	if (ret < 0)
		return ret;

	if (bq->fg_vendor)
		*val = data[16] | (data[17] << 8);
	else
		*val = data[12] | (data[13] << 8);

	return ret;
}

static int fg_read_tambient(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 115, data, 36);
	if (ret < 0)
		return ret;

	if (bq->fg_vendor)
		*val = data[8] | (data[9] << 8);
	else
		*val = data[14] | (data[15] << 8);

	return ret;
}

static int fg_read_tremq(struct bq_fg_chip *bq, int *val)
{
	u16 data[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 115, (u8 *)data, 36);
	if (ret >= 0)
		*val = data[0];

	return ret;
}

static int fg_read_tfullchgq(struct bq_fg_chip *bq, int *val)
{
	u16 data[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 115, (u8 *)data, 36);
	if (ret >= 0)
		*val = data[1];

	return ret;
}

static void fg_read_avercurrent(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_AI], &data);
	if (ret < 0)
		return;

	if (data > 0x8000)
		*val = (0x10000 - data) * 1000;
	else
		*val = -1000 * data;
}

static int fg_get_seal(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 84, data, 32);
	if (ret >= 0)
		*val = data[1] & 0x03;

	return ret;
}

static int fg_write_block(struct bq_fg_chip *bq, u8 reg, u8 *buf, u8 len)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag == 1) {
		mutex_unlock(&bq->i2c_rw_lock);
		return 0;
	}
	ret = __fg_write_block(bq->client, reg, buf, len);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int fg_read_block(struct bq_fg_chip *bq, u8 reg, u8 *buf, u8 len)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag) {
		mutex_unlock(&bq->i2c_rw_lock);
		return 0;
	}
	ret = __fg_read_block(bq->client, reg, buf, len);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static void fg_get_app_checksum(struct bq_fg_chip *bq, int *val)
{
	u8 data[4] = { 0x04, 0x00, 0x00, 0x00 };
	int ret;

	if (bq->fg_vendor != 4) {
		*val = 0xFFFF;
		bq_err("fg_vendor=%d not support get app checksum\n", bq->fg_vendor);
		return;
	}

	ret = fg_write_block(bq, bq->regs[BQ_FG_REG_ALT_MAC], data, 2);
	if (ret < 0) {
		bq_err("write if_sig failed, ret=%d\n", ret);
		return;
	}

	bq->shutdown_flag = 1;
	msleep(1100);
	bq->shutdown_flag = 0;

	ret = fg_read_block(bq, bq->regs[BQ_FG_REG_ALT_MAC], data, 4);
	if (ret < 0) {
		bq_err("read if_sig failed, ret=%d\n", ret);
		return;
	}

	bq_err("app checksum: %02X %02X %02X %02X\n", data[0], data[1], data[2], data[3]);
	if (data[0] == 0x04 && data[1] == 0x00)
		*val = (data[2] << 8) | data[3];
	else
		*val = 0xFFFF;
}

static int fg_read_df_check(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 5, data, 32);
	if (ret >= 0)
		*val = (data[0] << 8) | data[1];

	return ret;
}

static int fg_read_chem_df_sign(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 8, data, 32);
	if (ret >= 0)
		*val = (data[0] << 8) | data[1];

	return ret;
}

static void fg_read_eeprom_version(struct bq_fg_chip *bq)
{
	u8 data[4] = { 0 };

	if (fg_mac_read_block(bq, 75, data, 4) < 0) {
		bq_info("failed to get MANE NAME\n");
		return;
	}

	bq_info("%c", data[3]);
	bq->eeprom_version = data[3];
}

static void fg_read_max_temp_occur_time(struct bq_fg_chip *bq, int *val)
{
	u32 data[8] = { 0 };

	if (fg_mac_read_block(bq, 98, (u8 *)data, 32) < 0)
		return;

	*val = data[5];
	bq_info("%d", *val);
}

static int fg_read_dc(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_DC] == 0xFF) {
		bq_info("DesignCapacity command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_DC], &data);
	if (ret < 0) {
		bq_info("could not read DC, ret=%d\n", ret);
		return -1;
	}

	*val = data * 1000;

	return 0;
}

static unsigned long fg_get_calc_rvalue(struct bq_fg_chip *bq)
{
	u16 data[16] = { 0 };
	u32 k5, k8, k9, k12, k13, k14;
	unsigned long rvalue;

	if (fg_mac_read_block(bq, bq->fg_vendor == 4 ? 0x1030 : 0x66, (u8 *)data, 32) < 0)
		return 0;

	if (bq->fg_vendor == 4 && bq->support_bm_4p0) {
		k5 = 53;
		k8 = 65;
		k9 = 48;
		k12 = 148;
		k13 = 91;
		k14 = 62;
	} else {
		k5 = 45;
		k8 = 70;
		k9 = 45;
		k12 = 100;
		k13 = 70;
		k14 = 45;
	}

	rvalue = (45 * data[2] + k5 * data[5] + k8 * data[8] + k9 * data[9] +
		  k12 * data[12] + k13 * data[13] + k14 * data[14]) / 10;
	bq_info("[%u]calr_rvalue=%lu\n", bq->ic_role, rvalue);

	return rvalue;
}

static void fg_print_buf(const char *msg, u8 *buf, u8 len)
{
	static char strbuf[128];
	int i, idx = 0;

	for (i = 0; i < len; i++)
		idx += sprintf(&strbuf[idx], "%02X ", buf[i]);

	bq_dbg("%s %s\n", msg, strbuf);
}

static u8 checksum(u8 *data, u8 len)
{
	u8 sum = 0;
	int i;

	for (i = 0; i < len; i++)
		sum += data[i];

	return ~sum;
}

static int __fg_mac_read_block(struct bq_fg_chip *bq, u16 cmd, u8 *buf, u8 len)
{
	u8 reg = bq->regs[BQ_FG_REG_ALT_MAC];
	u8 t_buf[40] = { 0 };
	u8 cksum_calc, cksum, t_len;
	int ret, i;

	t_buf[0] = cmd & 0xFF;
	t_buf[1] = cmd >> 8;
	ret = __fg_write_block(bq->client, reg, t_buf, 2);
	if (ret >= 0) {
		usleep_range(4000, 4100);
		ret |= __fg_read_block(bq->client, reg, t_buf, 36);
	}
	if (ret < 0) {
		bq_err("mac write read fail, ret: %d\n", ret);
		return ret;
	}

	if (t_buf[0] != (cmd & 0xFF) || t_buf[1] != (cmd >> 8)) {
		bq_err("mac read wrong, read: %02x%02x, out: %02x%02x\n",
		       cmd & 0xFF, cmd >> 8, t_buf[0], t_buf[1]);
		return -1;
	}

	if (cmd == 0x0060)
		fg_print_buf("mac_read_block FG_MAC_CMD_LIFETIME1: ", t_buf, 36);
	else if (cmd == 0x0062)
		fg_print_buf("mac_read_block FG_MAC_CMD_LIFETIME3: ", t_buf, 36);

	cksum = t_buf[34];
	t_len = t_buf[35];
	if (t_len > 42) {
		bq_err("cksum: %d, t_len err: %d.\n", cksum, t_len);
		t_len = 42;
	} else if (t_len < 2) {
		bq_err("cksum: %d, t_len err: %d.\n", cksum, t_len);
		t_len = 2;
	}

	cksum_calc = checksum(t_buf, t_len - 2);
	if (cksum != cksum_calc) {
		bq_info("cmd: %d, cksum: %d:%d, t_len: %d.\n", cmd, cksum_calc, cksum, t_len);
		return -1;
	}

	for (i = 0; i < len; i++)
		buf[i] = t_buf[i + 2];

	return ret;
}

static int fg_mac_read_block(struct bq_fg_chip *bq, u16 cmd, u8 *buf, u8 len)
{
	int ret = 0;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (!bq->shutdown_flag)
		ret = __fg_mac_read_block(bq, cmd, buf, len);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int fg_read_manufacturing_date_new(struct bq_fg_chip *bq, char *buf)
{
	static const char year_tbl[] = "FGHJKLMNPRSTVWXY";
	static const char day_tbl[] = "ABCDEFGHJKLMNPRSTVWXY";
	u8 data[64] = {0};
	u8 raw_year, raw_month, raw_day;
	char m_hi, m_lo, d_hi, d_lo;
	const char *p;
	int year_off, year;
	int ret;

	if (!buf)
		return -EINVAL;

	ret = fg_mac_read_block(bq, 0x70, data, 32);
	if (ret < 0) {
		bq_info("failed to get BATT_SN\n");
		return ret;
	}

	raw_year = data[6];
	raw_month = data[7];
	raw_day = data[8];

	p = (raw_year >= 'A' && raw_year <= 'Z') ? strchr(year_tbl, raw_year) : NULL;
	if (p)
		year_off = p - year_tbl;
	else if (raw_year >= '1' && raw_year <= '9')
		year_off = raw_year - '1' + 16;
	else if (raw_year >= 'A' && raw_year <= 'E')
		year_off = raw_year - 'A' + 25;
	else
		year_off = 0;
	year = year_off + 2025;

	if (raw_month >= '1' && raw_month <= '9') {
		m_hi = '0';
		m_lo = raw_month;
	} else if (raw_month >= 'A' && raw_month <= 'C') {
		m_hi = '1';
		m_lo = raw_month - 'A' + '0';
	} else {
		bq_info("invalid data BATT_SN raw_month\n");
		m_hi = '0';
		m_lo = '1';
	}

	p = (raw_day >= 'A' && raw_day <= 'Z') ? strchr(day_tbl, raw_day) : NULL;
	if (p) {
		d_hi = (p - day_tbl) / 10 + '1';
		d_lo = (p - day_tbl) % 10 + '0';
	} else if (raw_day >= '1' && raw_day <= '9') {
		d_hi = '0';
		d_lo = raw_day;
	} else if (raw_day == '0') {
		d_hi = '3';
		d_lo = '1';
	} else {
		bq_info("invalid data BATT_SN raw_day\n");
		d_hi = '0';
		d_lo = '1';
	}

	buf[0] = year / 1000 + '0';
	buf[1] = year / 100 % 10 + '0';
	buf[2] = year / 10 % 10 + '0';
	buf[3] = year % 10 + '0';
	buf[4] = m_hi;
	buf[5] = m_lo;
	buf[6] = d_hi;
	buf[7] = d_lo;

	bq_err("%s: manufacturing_date=%c%c%c%c%c%c%c%c, raw_year=0x%02x, raw_month=0x%02x, raw_day=0x%02x\n",
	       __func__, buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7],
	       raw_year, raw_month, raw_day);

	return 0;
}

static int fg_read_manufacturing_date(struct bq_fg_chip *bq, char *buf)
{
	u8 data[64] = {0};
	char year, m_hi, m_lo, d_hi, d_lo;
	int ret;

	ret = fg_mac_read_block(bq, 0x70, data, 32);
	if (ret < 0) {
		bq_info("failed to get BATT_SN\n");
		return ret;
	}

	year = (data[6] & 0x0F) | '0';
	if (data[7] >= 'A' && data[7] <= 'C') {
		m_hi = '1';
		m_lo = data[7] - 'A' + '0';
	} else {
		m_hi = '0';
		m_lo = (data[7] & 0x0F) | '0';
	}
	d_hi = (data[8] & 0x0F) | '0';
	d_lo = (data[9] & 0x0F) | '0';

	bq_err("read manufacturing_date=%c,%c,%c,%c,%c,len=%d\n", year, m_hi, m_lo, d_hi, d_lo, 8);

	buf[0] = '2';
	buf[1] = '0';
	buf[2] = '2';
	buf[3] = year;
	buf[4] = m_hi;
	buf[5] = m_lo;
	buf[6] = d_hi;
	buf[7] = d_lo;

	return 0;
}

static void fg_read_first_usage_date(struct bq_fg_chip *bq, char *buf)
{
	u8 data[32] = {0};
	u8 year, month, day;

	if (fg_mac_read_block(bq, 0x7B, data, 32) < 0) {
		strscpy(buf, "99999999", 9);
		bq_err("read failed %s\n", buf);
		return;
	}

	year = data[11];
	month = data[12];
	day = data[13];

	buf[0] = '2';
	buf[1] = '0';
	buf[2] = year / 10 + '0';
	buf[3] = year % 10 + '0';
	buf[4] = month / 10 + '0';
	buf[5] = month % 10 + '0';
	buf[6] = day / 10 + '0';
	buf[7] = day % 10 + '0';
	buf[8] = '\0';

	if (!strncmp(buf + 2, "000000", 6)) {
		strscpy(buf, "00000000", 9);
		bq_err("usage_date init %s\n", buf);
	} else if (yyyymmdd_valid(buf)) {
		bq_err("read success = %s\n", buf);
	} else {
		bq_info("invalid date: %s\n", buf);
		strscpy(buf, "99999999", 9);
	}
}

static int fg_get_dod_count(struct bq_fg_chip *bq)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2001, data, 32);
	if (ret < 0) {
		bq_err("could not read dod_count = %d\n", ret);
		return ret;
	}

	bq->dod_count_l1 = data[8] | (data[9] << 8);
	bq->dod_count_l2 = data[10] | (data[11] << 8);
	bq->dod_count_l3 = data[12] | (data[13] << 8);
	bq->dod_count_lt = data[20] | (data[21] << 8);
	bq_info("dod_count: %d, %d, %d, %d\n", bq->dod_count_l1, bq->dod_count_l2, bq->dod_count_l3, bq->dod_count_lt);

	return 0;
}

static int fg_get_cutoff_voltage(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret;

	ret = fg_mac_read_block(bq, bq->fg_vendor == 4 ? 0x4F : 0x50, (u8 *)&data, 2);
	if (ret < 0) {
		bq_err("could not read cutoff_voltage = %d\n", ret);
		return ret;
	}

	*val = data;

	return 0;
}

static char *fg_get_device_name(struct bq_fg_chip *bq)
{
	char data[16] = {0};
	char *start, *end;
	int ret;

	if (bq->fake_device_name[0])
		return bq->fake_device_name;

	if (bq->device_name_valid == 1)
		return bq->chip_device_name;

	ret = fg_mac_read_block(bq, 0x4A, (u8 *)data, 16);
	if (ret < 0) {
		bq_err("could not read device_name, ret=%d\n", ret);
		strscpy_pad(bq->chip_device_name, "NULL", sizeof(bq->chip_device_name));
		return bq->chip_device_name;
	}

	memset(bq->chip_device_name, 0, sizeof(bq->chip_device_name));
	start = strchr(data, '@');
	end = strchr(data, '#');
	if (start && start < end) {
		strscpy(bq->chip_device_name, start + 1,
			min_t(size_t, end - start, sizeof(bq->chip_device_name)));
		bq->device_name_valid = 1;
	}
	bq_info("0x004A: %s, device_name: %s\n", data, bq->chip_device_name);

	return bq->chip_device_name;
}

static void fg_read_run_time(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};

	if (fg_mac_read_block(bq, 0x73, data, 32) < 0)
		return;

	*val = data[20] | (data[21] << 8) | (data[22] << 16) | (data[23] << 24);
	bq_info("%d", *val);
}

static void fg_read_max_temp_time(struct bq_fg_chip *bq, int *val)
{
	int occur_time = 0;
	int run_time = 0;

	fg_read_max_temp_occur_time(bq, &occur_time);
	fg_read_run_time(bq, &run_time);

	if (run_time > occur_time)
		*val = (run_time - occur_time) / 60;
	else
		*val = 0;
}

static void fg_read_total_fw_runtime(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};

	if (fg_mac_read_block(bq, 0x4441, data, 32) < 0)
		return;

	*val = data[8] | (data[9] << 8);
	bq_info("%d", *val);
}

static int fg_get_temp_max(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int temp_max = 0;
	int retry;
	int ret;

	for (retry = 1; retry <= 2; retry++) {
		ret = fg_mac_read_block(bq, 0x60, data, 32);
		if (ret >= 0)
			break;
		bq_err("the address FG_MAC_CMD_LIFETIME1 is error, retry: %d\n", retry);
	}
	if (ret >= 0)
		temp_max = data[6];

	if (temp_max < 20 || temp_max > 60) {
		if (fg_mac_read_block(bq, 0x60, data, 32) < 0)
			bq_err("failed to get FG_MAC_CMD_LIFETIME1\n");
		else
			temp_max = data[6];
	}

	*val = temp_max;
	bq_info("fg get temperature max is: %d\n", temp_max);

	return 0;
}

static int fg_get_one_temp_max(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	return fg_get_temp_max(bq, val);
}

static int fg_read_time_ht(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x62, data, 32);
	if (ret < 0)
		return ret;

	if (bq->fg_vendor >= 1 && bq->fg_vendor <= 4)
		*val = data[12] | (data[13] << 8);
	else if (bq->fg_vendor == 0)
		*val = (data[18] | (data[19] << 8)) * 2;

	return ret;
}

static int fg_read_time_ot(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x62, data, 32);
	if (ret < 0)
		return ret;

	if (bq->fg_vendor >= 1 && bq->fg_vendor <= 4)
		*val = data[14] | (data[15] << 8);
	else if (bq->fg_vendor == 0)
		*val = (data[20] | (data[21] << 8)) * 2;

	return ret;
}

static int fg_get_over_peak_flag(struct bq_fg_chip *bq)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X78] == 0xFF) {
		bq_info("OVER_PEAK command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X78], &data);
	if (ret < 0)
		bq_info("could not read OVER_PEAK, ret=%d\n", ret);

	return data;
}

static void fg_get_isc_alert_level(struct bq_fg_chip *bq, int *val)
{
	u8 data = 0;
	int ret;

	if (bq->fake_isc) {
		*val = bq->fake_isc;
		return;
	}

	if (bq->regs[BQ_FG_REG_X72] == 0xFF) {
		bq_info("ISC command not supported!\n");
		return;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X72], &data);
	if (ret < 0)
		bq_info("could not read ISC, ret=%d\n", ret);
	*val = data;
}

static int fg_get_soa_alert_level(struct bq_fg_chip *bq, int *val)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X70] == 0xFF) {
		bq_info("SOA command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X70], &data);
	if (ret < 0) {
		bq_info("could not read SOA, ret=%d\n", ret);
		return ret;
	}

	*val = data;

	return 0;
}

static int fg_get_current_dev(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X79] == 0xFF) {
		bq_info("CURR_DEV command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X79], &data);
	if (ret < 0)
		bq_info("could not read CURR_DEV, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_power_dev(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X7B] == 0xFF) {
		bq_info("POW_DEV command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X7B], &data);
	if (ret < 0)
		bq_info("could not read POW_DEV, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_average_current(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X81] == 0xFF) {
		bq_info("AVE_CUR command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X81], &data);
	if (ret < 0)
		bq_info("could not read AVE_CUR, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_average_temp(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X83] == 0xFF) {
		bq_info("AVE_TEMP command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X83], &data);
	if (ret < 0)
		bq_info("could not read AVE_TEMP, ret=%d\n", ret);

	return (u16)(data - 2730);
}

static int fg_get_start_learning(struct bq_fg_chip *bq)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X85] == 0xFF) {
		bq_info("START_LEARNING command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X85], &data);
	if (ret < 0)
		bq_info("could not read START_LEARNING, ret=%d\n", ret);

	return data;
}

static int fg_get_stop_learning(struct bq_fg_chip *bq)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X86] == 0xFF) {
		bq_info("STOP_LEARNING command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X86], &data);
	if (ret < 0)
		bq_info("could not read STOP_LEARNING, ret=%d\n", ret);

	return data;
}

static int fg_get_actual_power(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X89] == 0xFF) {
		bq_info("ACT_POWER command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X89], &data);
	if (ret < 0)
		bq_info("could not read ACT_POWER, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_learning_power(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X87] == 0xFF) {
		bq_info("EST_POWER command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X87], &data);
	if (ret < 0)
		bq_info("could not read EST_POWER, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_learning_power_dev(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X8B] == 0xFF) {
		bq_info("POWER_DEV command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X8B], &data);
	if (ret < 0)
		bq_info("could not read POWER_DEV, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_learning_time_dev(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X8D] == 0xFF) {
		bq_info("TIME_DEV command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X8D], &data);
	if (ret < 0)
		bq_info("could not read TIME_DEV, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_constant_power(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_XA1] == 0xFF) {
		bq_info("CONST_POWER command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_XA1], &data);
	if (ret < 0)
		bq_info("could not read CONST_POWER, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_remaining_time(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_XA3] == 0xFF) {
		bq_info("POWER_TM command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_XA3], &data);
	if (ret < 0)
		bq_info("could not read POWER_TM, ret=%d\n", ret);

	return data;
}

static int fg_get_referance_power(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_XA5] == 0xFF) {
		bq_info("REF_POWER command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_XA5], &data);
	if (ret < 0)
		bq_info("could not read REF_POWER, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_nvt_referance_power(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_XA9] == 0xFF) {
		bq_info("NVT_REF_CURR command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_XA9], &data);
	if (ret < 0)
		bq_info("could not read NVT_REF_CURR, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_referance_current(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_XA7] == 0xFF) {
		bq_info("REF_CURR command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_XA7], &data);
	if (ret < 0)
		bq_info("could not read REF_CURR, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_start_learning_b(struct bq_fg_chip *bq)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X93] == 0xFF) {
		bq_info("START_LEARNING_B command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X93], &data);
	if (ret < 0)
		bq_info("could not read START_LEARNING_B, ret=%d\n", ret);

	return data;
}

static int fg_get_stop_learning_b(struct bq_fg_chip *bq)
{
	u8 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X94] == 0xFF) {
		bq_info("STOP_LEARNING_B command not supported!\n");
		return 0;
	}

	ret = fg_read_byte(bq, bq->regs[BQ_FG_REG_X94], &data);
	if (ret < 0)
		bq_info("could not read STOP_LEARNING_B, ret=%d\n", ret);

	return data;
}

static int fg_get_learning_power_b(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X95] == 0xFF) {
		bq_info("EST_POWER_B command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X95], &data);
	if (ret < 0)
		bq_info("could not read EST_POWER_B, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_actual_power_b(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X97] == 0xFF) {
		bq_info("ACT_POWER_B command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X97], &data);
	if (ret < 0)
		bq_info("could not read ACT_POWER_B, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_learning_power_dev_b(struct bq_fg_chip *bq)
{
	u16 data = 0;
	int ret;

	if (bq->regs[BQ_FG_REG_X99] == 0xFF) {
		bq_info("POWER_DEV_B command not supported!\n");
		return 0;
	}

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_X99], &data);
	if (ret < 0)
		bq_info("could not read POWER_DEV_B, ret=%d\n", ret);

	return (u16)-data;
}

static int fg_get_rel_soh(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x69, data, 2);
	if (ret >= 0)
		*val = data[0] | (data[1] << 8);

	return ret;
}

static int fg_get_rel_soh_cyclecount(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x69, data, 4);
	if (ret >= 0)
		*val = data[2] | (data[3] << 8);

	return ret;
}

static int fg_get_eis_soh(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x9D, data, 4);
	if (ret >= 0)
		*val = data[0] | (data[1] << 8);

	return ret;
}

static int fg_get_eis_soh_cyclecount(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x9D, data, 4);
	if (ret >= 0)
		*val = data[2] | (data[3] << 8);

	return ret;
}

static int fg_get_qmax_cyclecount(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x71, data, 12);
	if (ret >= 0)
		*val = data[10] | (data[11] << 8);

	return ret;
}

static int fg_get_batt_use_environment(struct bq_fg_chip *bq, u8 *buf)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, bq->fg_vendor == 4 ? 0x1030 : 0x66, data, 32);
	if (ret < 0)
		return ret;
	memcpy(buf, data, 32);

	ret = fg_mac_read_block(bq, bq->fg_vendor == 4 ? 0x1031 : 0x67, data, 6);
	if (ret < 0)
		return ret;
	memcpy(buf + 32, data, 6);

	return 0;
}

static int fg_get_max_life_vol(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x60, data, 2);
	if (ret >= 0)
		*val = data[0] | (data[1] << 8);

	return ret;
}

static int fg_get_min_life_vol(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x62, data, 20);
	if (ret >= 0)
		*val = data[18] | (data[19] << 8);

	return ret;
}

static int fg_get_over_vol_duration(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, bq->fg_vendor == 4 ? 0x1031 : 0x67, data, 12);
	if (ret >= 0)
		*val = data[8] | (data[9] << 8) | (data[10] << 16) | (data[11] << 24);

	return ret;
}

static int fg_read_one_fc(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;
	int ret;

	ret = fg_read_status(bq);
	*buf = bq->batt_fc;

	return ret;
}

static int fg_get_csd_flag(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	if (bq->fake_csd_flag) {
		*val = bq->fake_csd_flag;
		return 0;
	}

	ret = fg_mac_read_block(bq, 0x10A2, data, 8);
	if (ret >= 0)
		*val = data[1];

	return ret;
}

static int fg_get_csd_r1(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x10A2, data, 8);
	if (ret >= 0)
		*val = data[2] | (data[3] << 8);

	return ret;
}

static int fg_get_csd_r2(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x10A2, data, 8);
	if (ret >= 0)
		*val = data[4] | (data[5] << 8);

	return ret;
}

static int fg_get_dcr_slope1(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x10A0, data, 12);
	if (ret >= 0)
		*val = data[4] | (data[5] << 8);

	return ret;
}

static int fg_get_dcr_slope2(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x10A0, data, 12);
	if (ret >= 0)
		*val = data[6] | (data[7] << 8);

	return ret;
}

static int fg_get_dcr_slope3(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x10A0, data, 12);
	if (ret >= 0)
		*val = data[8] | (data[9] << 8);

	return ret;
}

static int fg_get_charge_absoc(struct bq_fg_chip *bq, int *val)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x71, data, 8);
	if (ret >= 0)
		*val = data[2] | (data[3] << 8);

	return ret;
}

static int fg_get_max_dsg_current(struct bq_fg_chip *bq)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x60, data, 8);
	if (ret >= 0)
		bq->max_dsg_current = (s16)((data[5] << 8) | data[4]);

	return ret;
}

static int fg_get_min_temp(struct bq_fg_chip *bq)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x60, data, 8);
	if (ret >= 0)
		bq->min_temp = data[7];

	return ret;
}

static int fg_get_min_voltage(struct bq_fg_chip *bq)
{
	u8 data[64] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x1031, data, 8);
	if (ret >= 0)
		bq->min_voltage = data[6] | (data[7] << 8);

	return ret;
}

static void fg_read_co_auto_open(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;

	if (fg_mac_read_block(bq, 0x57, (u8 *)&data, 2) < 0)
		bq_err("Failed to read Co Atuo Open\n");

	*val = !!(data & 0x400);
}

static int fg_get_vsiloss(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	if (bq->fake_vsiloss) {
		*val = bq->fake_vsiloss;
		return 0;
	}

	ret = fg_mac_read_block(bq, 0xF0, data, 32);
	if (ret < 0) {
		bq_err("could not read vsiloss = %d\n", ret);
		return ret;
	}

	*val = data[0] | (data[1] << 8);

	return 0;
}

static int fg_get_iaver(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	if (bq->fake_iaver) {
		*val = bq->fake_iaver;
		return 0;
	}

	ret = fg_mac_read_block(bq, 0xD8, data, 32);
	if (ret < 0) {
		bq_err("could not read i_aver = %d\n", ret);
		return ret;
	}

	*val = (s16)((data[3] << 8) | data[2]);

	return 0;
}

static void fg_get_im_qmax(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2005, data, 32);
	if (ret < 0)
		bq_err("could not read qmax_info = %d\n", ret);
	else
		*val = data[2] | (data[3] << 8);
}

static void fg_get_im_qmax_cc(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2005, data, 32);
	if (ret < 0)
		bq_err("could not read qmax_info = %d\n", ret);
	else
		*val = data[4] | (data[5] << 8);
}

static void fg_get_im_qmax_dod1(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2005, data, 32);
	if (ret < 0)
		bq_err("could not read qmax_info = %d\n", ret);
	else
		*val = data[6] | (data[7] << 8);
}

static void fg_get_im_qmax_dod2(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2005, data, 32);
	if (ret < 0)
		bq_err("could not read qmax_info = %d\n", ret);
	else
		*val = data[8] | (data[9] << 8);
}

static void fg_get_soh_learn1(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, data, 32);
	if (ret < 0)
		bq_err("could not read soh_info = %d\n", ret);
	else
		*val = data[12] | (data[13] << 8);
}

static void fg_get_soh_learn1_cc(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, data, 32);
	if (ret < 0)
		bq_err("could not read soh_info = %d\n", ret);
	else
		*val = data[6] | (data[7] << 8);
}

static void fg_get_soh_learn2(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, data, 32);
	if (ret < 0)
		bq_err("could not read soh_info = %d\n", ret);
	else
		*val = data[14] | (data[15] << 8);
}

static void fg_get_soh_learn2_cc(struct bq_fg_chip *bq, int *val)
{
	u8 data[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, data, 32);
	if (ret < 0)
		bq_err("could not read soh_info = %d\n", ret);
	else
		*val = data[8] | (data[9] << 8);
}

static int fg_get_soh_learn3(struct bq_fg_chip *bq, int *val)
{
	u8 buf[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, buf, 32);
	if (ret < 0) {
		bq_err("could not read soh_info = %d\n", ret);
		return ret;
	}

	*val = buf[16] | (buf[17] << 8);

	return ret;
}

static int fg_get_soh_learn3_cc(struct bq_fg_chip *bq, int *val)
{
	u8 buf[32] = {0};
	int ret;

	ret = fg_mac_read_block(bq, 0x2002, buf, 32);
	if (ret < 0) {
		bq_err("could not read soh_info = %d\n", ret);
		return ret;
	}

	*val = buf[10] | (buf[11] << 8);

	return ret;
}

static int __fg_read_word(struct i2c_client *client, u8 reg, u16 *val)
{
	int ret;
	int i;

	for (i = 1; i <= 5; i++) {
		ret = i2c_smbus_read_word_data(client, reg);
		if (ret >= 0) {
			*val = (u16)ret;
			return ret;
		}
		bq_info("fail read reg 0x%02X, ret:%d, cnt:%d\n", reg, ret, i);
		usleep_range(10000, 11000);
	}

	return ret;
}

static int fg_write_read_block(struct bq_fg_chip *bq, u8 reg, u8 *buf)
{
	int ret;

	ret = __fg_write_block(bq->client, reg, buf, 2);
	if (ret < 0)
		return ret;

	usleep_range(4000, 4100);

	return __fg_read_block(bq->client, reg, buf, 36);
}

static int __fg_read_block(struct i2c_client *client, u8 reg, u8 *buf, int len)
{
	struct i2c_msg msg[2];
	int ret;

	if (!buf)
		return -EINVAL;

	if (!client || !client->adapter)
		return -ENODEV;

	msg[0].addr = client->addr;
	msg[0].flags = 0;
	msg[0].len = 1;
	msg[0].buf = &reg;

	msg[1].addr = client->addr;
	msg[1].flags = I2C_M_RD;
	msg[1].len = len;
	msg[1].buf = buf;

	ret = i2c_transfer(client->adapter, msg, 2);
	if (ret < 0)
		bq_err("I2C transfer failed, ret=%d\n", ret);

	return ret;
}

static int fg_get_fast_mode_times(struct bq_fg_chip *bq, int *val)
{
	u8 buf[32] = {0};
	int ret;

	if (bq->fg_vendor != 4)
		return 0;

	ret = fg_mac_read_block(bq, 0xE5, buf, 32);
	if (ret < 0) {
		bq_err("could not read fast_mode_times = %d\n", ret);
		return ret;
	}

	*val = buf[0] | (buf[1] << 8);

	return ret;
}

static int fg_get_comp_aver_curr(struct bq_fg_chip *bq)
{
	u8 reg = bq->regs[BQ_FG_REG_X1A];
	u16 val = 0;
	int ret;

	if (reg == 0xFF) {
		bq_info("BQ_FG_REG_NTC_COMP_AVER_CURRENT command not supported!\n");
		return 0;
	}

	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (bq->shutdown_flag) {
			mutex_unlock(&bq->i2c_rw_lock);
		} else {
			ret = __fg_read_word(bq->client, reg, &val);
			mutex_unlock(&bq->i2c_rw_lock);
			if (ret < 0)
				bq_info("could not read BQ_FG_REG_NTC_COMP_AVER_CURRENT, ret=%d\n", ret);
		}
	}

	return val;
}

static int __fg_write_block(struct i2c_client *client, u8 reg, const u8 *data, int len)
{
	struct i2c_msg msg;
	u8 *buf;
	int ret;

	if (!data)
		return -EINVAL;

	if (!client || !client->adapter)
		return -ENODEV;

	msg.addr = client->addr;
	msg.flags = 0;
	msg.len = len + 1;
	buf = kmalloc(len + 1, GFP_KERNEL);
	msg.buf = buf;
	if (!buf)
		return -ENOMEM;

	buf[0] = reg;
	memcpy(&buf[1], data, len);

	ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret < 0)
		bq_err("I2C transfer failed, ret=%d\n", ret);

	kfree(msg.buf);

	return ret;
}

static int __fg_read_byte(struct i2c_client *client, u8 reg, u8 *val)
{
	int ret;
	int i;

	for (i = 1; i <= 5; i++) {
		ret = i2c_smbus_read_byte_data(client, reg);
		if (ret >= 0) {
			*val = (u8)ret;
			return ret;
		}
		bq_info("fail read reg 0x%02X, ret:%d, cnt:%d", reg, ret, i);
		usleep_range(10000, 11000);
	}

	return ret;
}

static int fg_read_byte(struct bq_fg_chip *bq, u8 reg, u8 *val)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag)
		ret = 0;
	else
		ret = __fg_read_byte(bq->client, reg, val);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int fg_read_status(struct bq_fg_chip *bq)
{
	u16 flags = 0;
	int ret;

	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (bq->shutdown_flag) {
			mutex_unlock(&bq->i2c_rw_lock);
		} else {
			ret = __fg_read_word(bq->client, bq->regs[BQ_FG_REG_BATT_STATUS], &flags);
			mutex_unlock(&bq->i2c_rw_lock);
			if (ret < 0)
				return ret;
		}
	}

	bq->batt_rca = !!(flags & 0x200);
	bq->batt_fc = !!(flags & 0x20);
	bq->batt_fd = !!(flags & 0x10);
	bq->batt_dsg = !!(flags & 0x40);

	return 0;
}

static int fg_unseal_send_key_for_nvt(struct bq_fg_chip *bq)
{
	int ret;

	ret = fg_write_word(bq, 0x3E, bq->unseal_key[0] | (bq->unseal_key[1] << 8));
	if (ret < 0) {
		bq_err(" step 1 first word write fail");
		return ret;
	}

	msleep(300);

	ret = fg_write_word(bq, 0x3E, bq->unseal_key[2] | (bq->unseal_key[3] << 8));
	if (ret < 0) {
		bq_err(" step 2 second word write fail");
		return ret;
	}

	msleep(300);
	bq_err("fg unseal success");

	return 0;
}

static int fg_set_seal(struct bq_fg_chip *bq, int unseal)
{
	u8 buf[64];
	int sec = 0;
	int ret;
	int i;

	if (unseal) {
		memset(buf, 0, sizeof(buf));
		ret = fg_mac_read_block(bq, 0x54, buf, 32);
		if (ret >= 0)
			sec = buf[1] & 0x03;

		if (sec == 1 || sec == 2) {
			bq_info("FG is unsealed");
			return 0;
		}

		for (i = 0; i < 3; i++) {
			if (bq->fg_vendor >= 1 && bq->fg_vendor <= 4) {
				fg_unseal_send_key_for_nvt(bq);
			} else if (bq->fg_vendor == 0) {
				fg_unseal_send_key_for_ti(bq);
			} else {
				bq_info("unseal don't support for venddor %d\n", bq->fg_vendor);
				return ret;
			}

			memset(buf, 0, sizeof(buf));
			ret = fg_mac_read_block(bq, 0x54, buf, 32);
			if (ret >= 0)
				sec = buf[1] & 0x03;

			if (sec == 1 || sec == 2) {
				bq_info("FG is unsealed");
				return ret;
			}

			msleep(100);
		}

		return ret;
	}

	for (i = 0; i < 3; i++) {
		if (fg_write_word(bq, bq->regs[BQ_FG_REG_ALT_MAC], 0x0030) < 0)
			bq_err("Failed to send seal command");

		memset(buf, 0, sizeof(buf));
		ret = fg_mac_read_block(bq, 0x54, buf, 32);
		if (ret >= 0 && (buf[1] & 0x03) == 0x03) {
			bq_info("FG is sealed");
			return ret;
		}

		msleep(100);
	}

	return ret;
}

static void fg_store_ui_soh(struct bq_fg_chip *bq, const char *buf, size_t count)
{
	u8 data[32] = {0};
	u8 rbuf[32] = {0};
	unsigned int val = 0;
	char *tmp, *str, *tok;
	int ret;
	int i;

	tmp = kzalloc(count + 1, GFP_KERNEL);
	if (!tmp)
		return;

	str = tmp;
	strscpy(tmp, buf, count + 1);
	bq_info("%s\n", str);

	for (i = 0; i < 11; i++) {
		tok = strsep(&str, " ");
		if (!tok)
			break;

		if (kstrtouint(tok, 0, &val)) {
			bq_err("pchar cover to int fail\n");
			break;
		}

		data[i] = val;
		bq_info("data_uisoh[%d]=%d\n", i, data[i]);
	}

	kfree(tmp);

	bq->ui_soh = data[0];

	ret = fg_mac_read_block(bq, 0x7B, rbuf, 32);
	if (ret < 0) {
		bq_info("failed to get first_usage\n");
		return;
	}

	memcpy(rbuf, data, 11);

	ret = fg_mac_write_block(bq, 0x7B, rbuf, 32);
	if (ret)
		bq_err("write ui_soh failed\n");
}

static void fg_write_first_usage_date(struct bq_fg_chip *bq, const char *buf, size_t count)
{
	u8 data[32] = {0};
	u8 rbuf[32];
	u8 year, month, day;
	int i;

	if (!bq || !buf || count < 8) {
		bq_err("invalid param\n");
		return;
	}

	if (fg_mac_read_block(bq, 0x7B, data, 32) < 0) {
		bq_err("failed to get first_usage\n");
		return;
	}

	year = (buf[2] - '0') * 10 + (buf[3] - '0');
	month = (buf[4] - '0') * 10 + (buf[5] - '0');
	day = (buf[6] - '0') * 10 + (buf[7] - '0');
	data[11] = year;
	data[12] = month;
	data[13] = day;

	for (i = 0; i < 3; i++) {
		if (fg_mac_write_block(bq, 0x7B, data, 32) < 0) {
			msleep(100);
			continue;
		}

		msleep(100);
		memset(rbuf, 0, sizeof(rbuf));
		if (fg_mac_read_block(bq, 0x7B, rbuf, 32) < 0) {
			bq_info("failed to read first_usage_date\n");
			continue;
		}

		if (year == rbuf[11] && month == rbuf[12] && day == rbuf[13]) {
			bq_err("write first_usage_date success\n");
			return;
		}

		bq_err("write fail Updata[%d][%d][%d] = Reg[%d][%d][%d]\n",
		       year, month, day, rbuf[11], rbuf[12], rbuf[13]);
	}

	data[11] = 0;
	data[12] = 0;
	data[13] = 0;

	for (i = 0; i < 3; i++) {
		if (fg_mac_write_block(bq, 0x7B, data, 32) < 0) {
			msleep(100);
			continue;
		}

		msleep(100);
		memset(rbuf, 0xFF, sizeof(rbuf));
		fg_mac_read_block(bq, 0x7B, rbuf, 32);
		if (!rbuf[11] && !rbuf[12] && !rbuf[13]) {
			bq_err("reset success\n");
			return;
		}

		bq_err("reset fail Reg[%d][%d][%d]\n", rbuf[11], rbuf[12], rbuf[13]);
	}
}

static void fg_set_start_learning(struct bq_fg_chip *bq)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X85] == 0xFF) {
		bq_info("START_LEARNING command not supported!\n");
		return;
	}

	ret = fg_write_byte(bq, bq->regs[BQ_FG_REG_X85]);
	if (ret < 0)
		bq_info("could not write START_LEARNING, ret=%d\n", ret);
}

static void fg_set_stop_learning(struct bq_fg_chip *bq)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X86] == 0xFF) {
		bq_info("STOP_LEARNING command not supported!\n");
		return;
	}

	ret = fg_write_byte(bq, bq->regs[BQ_FG_REG_X86]);
	if (ret < 0)
		bq_info("could not write STOP_LEARNING, ret=%d\n", ret);
}

static void fg_set_learning_power(struct bq_fg_chip *bq, int val)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X87] == 0xFF) {
		bq_info("EST_POWER command not supported!\n");
		return;
	}

	ret = fg_write_word(bq, bq->regs[BQ_FG_REG_X87], -min(val, 0x7FFF));
	if (ret < 0)
		bq_info("could not write EST_POWER, ret=%d\n", ret);
}

static void fg_set_constant_power(struct bq_fg_chip *bq, int val)
{
	int ret;

	if (bq->regs[BQ_FG_REG_XA1] == 0xFF) {
		bq_info("CONST_POWER command not supported!\n");
		return;
	}

	ret = fg_write_word(bq, bq->regs[BQ_FG_REG_XA1], -min(val, 0x7FFF));
	if (ret < 0)
		bq_info("could not write CONST_POWER, ret=%d\n", ret);
}

static void fg_set_referance_power(struct bq_fg_chip *bq, int val)
{
	int ret;

	if (bq->regs[BQ_FG_REG_XA5] == 0xFF) {
		bq_info("REF_POWER command not supported!\n");
		return;
	}

	ret = fg_write_word(bq, bq->regs[BQ_FG_REG_XA5], -min(val, 0x7FFF));
	if (ret < 0)
		bq_info("could not write REF_POWER, ret=%d\n", ret);
}

static void fg_set_start_learning_b(struct bq_fg_chip *bq)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X93] == 0xFF) {
		bq_info("START_LEARNING_B command not supported!\n");
		return;
	}

	ret = fg_write_byte(bq, bq->regs[BQ_FG_REG_X93]);
	if (ret < 0)
		bq_info("could not write START_LEARNING_B, ret=%d\n", ret);
}

static void fg_set_stop_learning_b(struct bq_fg_chip *bq)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X94] == 0xFF) {
		bq_info("STOP_LEARNING_B command not supported!\n");
		return;
	}

	ret = fg_write_byte(bq, bq->regs[BQ_FG_REG_X94]);
	if (ret < 0)
		bq_info("could not write STOP_LEARNING_B, ret=%d\n", ret);
}

static void fg_set_learning_power_b(struct bq_fg_chip *bq, int val)
{
	int ret;

	if (bq->regs[BQ_FG_REG_X95] == 0xFF) {
		bq_info("EST_POWER_B command not supported!\n");
		return;
	}

	ret = fg_write_word(bq, bq->regs[BQ_FG_REG_X95], -min(val, 0x7FFF));
	if (ret < 0)
		bq_info("could not write EST_POWER_B, ret=%d\n", ret);
}

static void fg_set_mixfet_enable(struct bq_fg_chip *bq, int enable)
{
	u8 buf[36] = {0};
	int ret;

	bq->mixfet_enable = !!enable;
	bq_info("mixfet_delay = %d, mixfet_timeout = %d, mixfet_enable = %d\n",
		bq->mixfet_delay, bq->mixfet_timeout, !!enable);

	if (enable) {
		buf[0] = bq->mixfet_delay & 0xFF;
		buf[1] = (bq->mixfet_delay >> 8) & 0xFF;
		buf[2] = bq->mixfet_timeout & 0xFF;
		buf[3] = (bq->mixfet_timeout >> 8) & 0xFF;
		buf[4] = 0xA1;
		buf[5] = 0xB2;
		buf[6] = 0xC3;
		buf[7] = 0xD4;

		ret = fg_mac_write_block(bq, 0xB1, buf, 8);
		if (ret < 0) {
			bq_err("could not write mixfet_testmode_enable ret = %d\n", ret);
			return;
		}
		bq_info("write mixfet_testmode_enable success\n");
	} else {
		ret = fg_mac_write_block(bq, 0xB6, buf, 0);
		if (ret < 0) {
			bq_err("could not write mixfet_testmode_disable = %d\n", ret);
			return;
		}
		bq_info("write mixfet_testmode_disable success\n");
	}
}

static void fg_parse_mac_addr_para(struct bq_fg_chip *bq, const char *buf)
{
	char str[128] = {0};
	char *dup, *p, *tok;
	int val = 0;
	int i, cnt = 0;

	dup = kstrdup(buf, GFP_KERNEL);
	if (!dup)
		return;
	p = dup;

	bq_info("input buf: %s\n", p);

	while (cnt < ARRAY_SIZE(bq->mac_addr_buf) && (tok = strsep(&p, " "))) {
		if (kstrtoint(tok, 0, &val)) {
			bq_info("input mac addr error");
			goto out;
		}
		bq->mac_addr_buf[cnt] = val;
		sprintf(&str[cnt * 3], "%02x ", val & 0xFF);
		cnt++;
	}

	bq_info("mac_addr_data: %s\n", str);

	if (cnt >= 3) {
		for (i = 0; i < 3; i++) {
			if (__fg_mac_write_block(bq, bq->mac_addr_buf[0] | (bq->mac_addr_buf[1] << 8),
						 &bq->mac_addr_buf[2], 32) >= 0)
				break;
		}
	}

out:
	kfree(dup);
}

static void fg_parse_free_addr_para(struct bq_fg_chip *bq, const char *buf)
{
	char str[781] = {0};
	char *dup, *p, *tok;
	int val = 0;
	int i, cnt = 0;

	dup = kstrdup(buf, GFP_KERNEL);
	if (!dup)
		return;
	p = dup;

	bq_info("input buf: %s\n", p);

	while (cnt < ARRAY_SIZE(bq->free_addr_buf) && (tok = strsep(&p, " "))) {
		if (kstrtoint(tok, 0, &val)) {
			bq_info("input free addr error");
			goto out;
		}
		bq->free_addr_buf[cnt] = val;
		sprintf(&str[cnt * 3], "%02x ", (u8)val);
		cnt++;
	}

	if (bq->free_addr_buf[0] + 2 != cnt) {
		bq_err("input err, number: %d\n", cnt);
		goto out;
	}

	bq_info("free_addr_data: %s\n", str);

	if (bq->free_addr_buf[0] && cnt >= 4) {
		for (i = 0; i < 3; i++) {
			if (__fg_write_block(bq->client, bq->free_addr_buf[2], &bq->free_addr_buf[3],
					     cnt - 3) >= 0)
				break;
		}
	}

out:
	kfree(dup);
}

static int fg_set_fast_mode_times(struct bq_fg_chip *bq, int times)
{
	u16 data = times;
	int ret;

	if (bq->fg_vendor != 4)
		return -1;

	ret = fg_mac_write_block(bq, 0xE5, (u8 *)&data, 2);
	if (ret < 0) {
		bq_err("could not set fast_mode_times = %d\n", ret);
		return ret;
	}

	return 0;
}

static void fg_handle_fw_upgrade(struct bq_fg_chip *bq, const char *buf)
{
	struct bq_fw_upgrade_info *info;
	char *tmp, *str, *tok;
	int count, ret, sum, tokens;

	if (!bq || !buf)
		return;

	tmp = kstrdup(buf, GFP_KERNEL);
	str = tmp;
	if (!tmp)
		return;

	tmp[strcspn(tmp, "\n")] = 0;
	bq_info("fw_upgrade input: %s", tmp);

	info = &bq->fw_info;
	memset(info, 0, sizeof(*info));
	strscpy(info->input, buf, sizeof(info->input));

	tok = strsep(&str, ":");
	if (!tok) {
		bq_info("parse battery_field_count failed");
		goto err;
	}

	if (kstrtoint(tok, 10, &count) || count != 2) {
		bq_info("invalid battery_field_count: %d", count);
		goto err;
	}

	tok = strsep(&str, ":");
	if (!tok || !*tok) {
		bq_info("parse vendor failed");
		goto err;
	}
	strscpy(info->vendor, tok, sizeof(info->vendor));

	tok = strsep(&str, ":");
	if (!tok || !*tok) {
		bq_info("parse model failed");
		goto err;
	}
	strscpy(info->model, tok, sizeof(info->model));

	if (strncmp(fg_pack_vendor_str[bq->pack_vendor], info->vendor,
		    strlen(fg_pack_vendor_str[bq->pack_vendor]))) {
		bq_info("vendor check fail");
		goto err;
	}

	tok = strsep(&str, ":");
	if (!tok || !*tok) {
		bq_info("parse fw_version failed");
		goto err;
	}
	info->fw_version = (u8)tok[0];

	ret = fg_parse_int_array(&str, info->ffc_cycles, 4);
	if (ret < 0) {
		bq_info("parse ffc_cycles failed");
		goto err;
	}
	info->ffc_cycle_cnt = ret;

	ret = fg_parse_int_array(&str, info->normal_cycles, 4);
	if (ret < 0) {
		bq_info("parse normal_cycles failed");
		goto err;
	}
	info->normal_cycle_cnt = ret;

	ret = fg_parse_int_array(&str, info->ffc_volts, 5);
	if (ret < 0) {
		bq_info("parse ffc_voltages failed");
		goto err;
	}
	info->ffc_volt_cnt = ret;

	ret = fg_parse_int_array(&str, info->normal_volts, 20);
	if (ret < 0) {
		bq_info("parse normal_voltages failed");
		goto err;
	}
	info->normal_volt_cnt = ret;

	tok = strsep(&str, ":");
	if (!tok) {
		bq_info("parse delta_v failed");
		goto err;
	}

	if (kstrtoint(tok, 10, &info->delta_v)) {
		bq_info("invalid delta_v: %s", tok);
		goto err;
	}

	sum = info->ffc_cycle_cnt + info->normal_cycle_cnt + info->ffc_volt_cnt +
	      info->normal_volt_cnt;
	tokens = sum + 4;

	if ((bq->fg_vendor == 3 && !bq->is_g2_new_version && sum != 26) ||
	    (bq->fg_vendor == 4 && tokens != (bq->is_g2_new_version ? 37 : 18))) {
		bq_info("invalid tokens: %d", tokens);
		goto err;
	}

	info->pending = 1;
	bq_info("vendor:%s, model:%s, fw_version:0x%x, ffc_cycle:%d, normal_cycle:%d, ffc_volt:%d, normal_volt:%d, delta_v:%d",
		info->vendor, info->model, info->fw_version, info->ffc_cycle_cnt,
		info->normal_cycle_cnt, info->ffc_volt_cnt, info->normal_volt_cnt,
		info->delta_v);
	kfree(tmp);
	queue_delayed_work(system_wq, &bq->fw_upgrade_work, 750);
	return;

err:
	bq_info("fw_upgrade parse failed");
	kfree(tmp);
}

static void fg_unseal_send_key_for_ti(struct bq_fg_chip *bq)
{
	u16 key_hi = (bq->unseal_key[2] << 8) | bq->unseal_key[3];
	u16 key_lo = (bq->unseal_key[0] << 8) | bq->unseal_key[1];
	u8 flush[2] = { 0x2E, 0x00 };
	int ret, ret2;

	ret = fg_write_word(bq, 0x3E, key_hi);
	if (ret < 0) {
		bq_err(" step 1 first word write fail");
		return;
	}

	msleep(4000);

	ret |= fg_write_word(bq, 0x3E, key_hi);
	if (ret < 0) {
		bq_err("step 2 first word write fail");
		return;
	}

	usleep_range(5000, 5100);

	ret = fg_write_word(bq, 0x3E, key_lo);
	if (ret < 0) {
		bq_err(" step 3 second word write fail");
		return;
	}

	ret |= fg_write_word(bq, 0x3E, key_lo);
	if (ret < 0) {
		bq_err("step 4 second word write fail");
		return;
	}

	msleep(200);
	bq_err("fg sunseal success");

	if (bq->lock_addr)
		return;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag)
		ret2 = 0;
	else
		ret2 = __fg_write_block(bq->client, 0x3E, flush, 2);
	mutex_unlock(&bq->i2c_rw_lock);

	if ((ret2 | ret) < 0)
		bq_err("step 5 data flush failed,");
}

static int __fg_write_word(struct i2c_client *client, u8 reg, u16 val)
{
	int ret;
	int i;

	for (i = 1; i <= 5; i++) {
		ret = i2c_smbus_write_word_data(client, reg, val);
		if (ret >= 0)
			return ret;
		bq_info("fail write reg 0x%02X, ret:%d, cnt:%d\n", reg, ret, i);
		usleep_range(10000, 11000);
	}

	return ret;
}

static int fg_write_word(struct bq_fg_chip *bq, u8 reg, u16 val)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag)
		ret = 0;
	else
		ret = __fg_write_word(bq->client, reg, val);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int fg_mac_write_block(struct bq_fg_chip *bq, u16 cmd, u8 *data, u8 len)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag)
		ret = 0;
	else
		ret = __fg_mac_write_block(bq, cmd, data, len);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int __fg_mac_write_block(struct bq_fg_chip *bq, u16 cmd, u8 *data, u8 len)
{
	u8 buf[40] = {0};
	u8 cksum = 0;
	int ret;
	int i;

	buf[0] = cmd & 0xFF;
	buf[1] = cmd >> 8;
	memcpy(&buf[2], data, len);

	ret = __fg_write_block(bq->client, bq->regs[BQ_FG_REG_ALT_MAC], buf, len + 2);
	if (ret < 0) {
		bq_err("wirte block failed %d %d\n", buf[0], buf[1]);
		return ret;
	}

	for (i = 0; i < len + 2; i++)
		cksum += buf[i];

	buf[0] = ~cksum;
	buf[1] = len + 4;

	ret = __fg_write_block(bq->client, bq->regs[BQ_FG_REG_MAC_CHKSUM], buf, 2);
	msleep(100);

	return ret;
}

static int __fg_write_byte(struct i2c_client *client, u8 reg, u8 val)
{
	int ret;
	int i;

	for (i = 1; i <= 5; i++) {
		ret = i2c_smbus_write_byte_data(client, reg, val);
		if (ret >= 0)
			return ret;
		bq_info("fail write reg 0x%02X, ret:%d, cnt:%d\n", reg, ret, i);
		usleep_range(10000, 11000);
	}

	return ret;
}

static int fg_write_byte(struct bq_fg_chip *bq, u8 reg)
{
	int ret;

	if (bq->lock_addr)
		return 0;

	mutex_lock(&bq->i2c_rw_lock);
	if (bq->shutdown_flag)
		ret = 0;
	else
		ret = __fg_write_byte(bq->client, reg, 1);
	mutex_unlock(&bq->i2c_rw_lock);

	return ret;
}

static int fg_parse_int_array(char **buf, int *arr, int max)
{
	char *tok;
	int count, i;

	tok = strsep(buf, ":");
	if (!tok)
		return -EINVAL;

	if (kstrtoint(tok, 10, &count) || count < 0 || count > max) {
		bq_info("invalid array count: %d (max %d)", count, max);
		return -EINVAL;
	}

	for (i = 0; i < count; i++) {
		tok = strsep(buf, ":");
		if (!tok)
			return -EINVAL;
		if (kstrtoint(tok, 10, &arr[i]))
			return -EINVAL;
	}

	return count;
}

static const u8 bq_fg_regs[NUM_REGS] = {
	0x00, 0x06, 0x08, 0x0C, 0x14, 0x0A, 0x0E, 0x1A,
	0x1E, 0x16, 0x18, 0x12, 0x10, 0x2A, 0x2C, 0x2E,
	0x30, 0x32, 0x3C, 0x3E, 0x40, 0x60, 0x61, 0x78,
	0x79, 0x7B, 0x81, 0x83, 0x70, 0x71, 0x72, 0x85,
	0x86, 0x87, 0x89, 0x8B, 0x8D, 0xA1, 0xA3, 0xA5,
	0xA7, 0xA9, 0x93, 0x94, 0x95, 0x97, 0x99,
};

static int bq_parse_dt(struct bq_fg_chip *bq)
{
	struct device_node *node = bq->dev->of_node;
	u32 delta_soh_cfg[32] = { 0 };
	u32 base_termv_gl = 0;
	u32 base_termv = 0;
	struct mca_hwid *hwid;
	const char *name = NULL;
	const char *prop;
	int count, ret, i;

	hwid = mca_get_hwid_info();

	mca_parse_dts_u32(node, "bq,charge-full-design", &bq->charge_full_design, 5000);
	mca_parse_dts_u32(node, "ic_role", &bq->ic_role, 0);
	mca_parse_dts_u32(node, "soh_th", &bq->soh_th, 92);
	mca_parse_dts_u32(node, "cycle_th", &bq->cycle_th, 400);
	mca_parse_dts_u32(node, "cycle_step", &bq->cycle_step, 50);
	mca_parse_dts_u32(node, "resistance-id", &bq->resistance_id, 100000);
	mca_parse_dts_u8_array(node, "unseal_key", bq->unseal_key, 4);
	bq_err("0x%x,0x%x,0x%x,0x%x\n", bq->unseal_key[0], bq->unseal_key[1],
	       bq->unseal_key[2], bq->unseal_key[3]);

	bq->support_volt_record = of_property_read_bool(node, "support-voltage-record-level");
	bq->support_bm_4p0 = of_property_read_bool(node, "support_batt_manager_4p0");
	bq->support_sn_v2026 = of_property_read_bool(node, "support-batt-sn-v2026");

	if (bq->support_volt_record) {
		mca_parse_dts_u8(node, "version_number", &bq->ota_version, 0);
		mca_parse_dts_u8(node, "start_byte_address", &bq->ota_start_addr, 0);
		mca_parse_dts_u8(node, "byte_length", &bq->ota_byte_len, 0);

		count = of_property_count_u8_elems(node, "record_voltage");
		if (count < 0) {
			bq_err("record_voltage is not exist\n");
			bq->ota_state = 3;
		} else {
			bq_info("record_voltage size %d, reg_length %d\n", count, bq->ota_byte_len);
			bq->record_voltage = devm_kzalloc(bq->dev, count, GFP_KERNEL);
			if (!bq->record_voltage)
				bq->ota_state = 3;
			else
				mca_parse_dts_u8_array(node, "record_voltage", bq->record_voltage, count);
		}

		if (!bq->ota_version || !bq->ota_start_addr || !bq->ota_byte_len) {
			bq->ota_state = 3;
			bq_err("OTA INFO ERROR [0x%x][0x%x][0x%x]\n", bq->ota_version, bq->ota_start_addr, bq->ota_byte_len);
		}
	}

	mca_parse_dts_u32(node, "base_termv", &base_termv, 0);
	mca_parse_dts_u32(node, "base_termv_gl", &base_termv_gl, 0);

	if (hwid && hwid->country_version) {
		prop = "delta_soh_compesation_gl";
		bq->base_termv = base_termv_gl;
	} else {
		prop = "delta_soh_compesation";
		bq->base_termv = base_termv;
	}

	if (bq->base_termv) {
		count = mca_parse_dts_u32_count(node, prop, 16, 2);
		if (count < 0) {
			bq_err("parse %s size failed\n", prop);
			return count;
		}

		ret = mca_parse_dts_u32_array(node, prop, delta_soh_cfg, count);
		if (ret < 0) {
			bq_err("parse %s cfg failed\n", prop);
			return ret;
		}

		bq->delta_soh_cnt = count / 2;
		for (i = 0; i < count / 2; i++) {
			bq->delta_soh[i].a = delta_soh_cfg[2 * i];
			bq->delta_soh[i].b = delta_soh_cfg[2 * i + 1];
		}
	}

	mca_parse_dts_u32(node, "fg_vendor", &bq->dt_fg_vendor, 0);
	bq->dt_device_name_cnt = mca_parse_dts_count_strings(node, "device_name", 6, 1);
	for (i = 0; i < bq->dt_device_name_cnt; i++) {
		if (mca_parse_dts_string_index(node, "device_name", i, &name))
			continue;
		strscpy(bq->device_name[i], name, sizeof(bq->device_name[i]));
		bq_info("dt device_name[%d]: %s", i, bq->device_name[i]);
	}

	return 0;
}

static int fg_get_manu_info(u8 val, int base, int step)
{
	int index = 0;

	bq_info("val:%d, '0':%d, 'A':%d, 'a':%d\n", val, '0', 'A', 'a');

	if (val > '0' && val < '9')
		index = val - '0';
	else if (val > 'A' && val < 'Z')
		index = val - 'A' + 10;
	else if (val > 'a' && val < 'z')
		index = val - 'a' + 36;

	bq_info("base:%d, index:%d, step:%d\n", base, index, step);

	return base + index * step;
}

static void fg_get_manufacture_data(struct bq_fg_chip *bq)
{
	struct {
		int pos;
		int base;
		int step;
		int data;
	} manu_info[] = {
		{ 6, 30, 5, 0 },
		{ 7, 4200, 5, 0 },
		{ 8, 400, 20, 0 },
		{ 3, 12, 1, 0 },
	};
	u8 buf[32] = { 0 };
	int i;

	if (fg_mac_read_block(bq, 0x4C, buf, 32) < 0) {
		bq_info("failed to get MANE NAME\n");
		return;
	}

	if (buf[0] != 'M' || buf[1] != 'I') {
		bq_info("Can not get MI battery data\n");
		return;
	}

	for (i = 0; i < ARRAY_SIZE(manu_info); i++) {
		manu_info[i].data = fg_get_manu_info(buf[manu_info[i].pos], manu_info[i].base,
						     manu_info[i].step);
		bq_info("manu_info[%d].data %d\n", i, manu_info[i].data);
	}
}

static int fg_read_pack_vendor(struct bq_fg_chip *bq)
{
	u8 buf[4] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 0x4B, buf, 4);
	if (ret < 0) {
		bq_info("failed to get MANE NAME\n");
		return ret;
	}

	bq_info("%c\n", buf[2]);

	switch (buf[2]) {
	case 'B':
		bq->pack_vendor = 0;
		break;
	case 'C':
		bq->pack_vendor = 1;
		break;
	case 'S':
		bq->pack_vendor = 2;
		break;
	case 'U':
		bq->pack_vendor = 4;
		break;
	case 'T':
		bq->pack_vendor = 5;
		break;
	case 'I':
		bq->pack_vendor = 6;
		break;
	case 'K':
		bq->pack_vendor = 7;
		break;
	default:
		bq->pack_vendor = 3;
		break;
	}

	return 0;
}

static int fg_read_vendor(struct bq_fg_chip *bq)
{
	u8 buf[32] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 0x4C, buf, 32);
	if (ret < 0)
		return ret;

	bq_info("fg_vendor = %d", buf[2]);

	switch (buf[2]) {
	case '4':
		bq->fg_vendor = 2;
		break;
	case '5':
		bq->fg_vendor = 1;
		break;
	case '6':
		bq->fg_vendor = 3;
		break;
	case '7':
		bq->fg_vendor = 4;
		break;
	case '8':
		bq->fg_vendor = 5;
		break;
	case 'C':
		bq->fg_vendor = 0;
		break;
	case 'D':
		bq->fg_vendor = 6;
		break;
	case 'E':
		bq->fg_vendor = 7;
		break;
	case 'F':
		bq->fg_vendor = 8;
		break;
	case 'G':
		bq->fg_vendor = 9;
		break;
	case 'H':
		bq->fg_vendor = 10;
		break;
	case 'I':
		bq->fg_vendor = 11;
		break;
	case 'J':
		bq->fg_vendor = 12;
		break;
	case 'K':
		bq->fg_vendor = 13;
		break;
	case 'L':
		bq->fg_vendor = 14;
		break;
	default:
		bq->fg_vendor = 15;
		break;
	}

	return 0;
}

static int fg_read_fw_version(struct bq_fg_chip *bq)
{
	u8 buf[32] = { 0 };
	int ret;

	memset(bq->fw_ver, 0, sizeof(bq->fw_ver));

	ret = fg_mac_read_block(bq, 0x02, buf, 32);
	if (ret < 0)
		return ret;

	if (bq->fg_vendor == 4)
		bq->is_g2_new_version = buf[0] > 1 || (buf[0] == 1 && (buf[1] > 0 || buf[2] > 1));
	else
		bq->is_g2_new_version = 0;

	buf[0] += '0';
	buf[1] += '0';
	buf[2] += '0';
	memcpy(bq->fw_ver, buf, sizeof(bq->fw_ver) - 1);
	bq->fw_ver[sizeof(bq->fw_ver) - 1] = '\0';
	bq_info("fw_ver: %s\n", bq->fw_ver);

	return 0;
}

static void fg_dump_battery_abnormal_info(struct bq_fg_chip *bq)
{
	u8 buf[64];

	fg_get_max_dsg_current(bq);
	fg_get_min_temp(bq);
	fg_get_min_voltage(bq);

	memset(buf, 0, sizeof(buf));
	if (fg_mac_read_block(bq, 0x5E, buf, 32) >= 0) {
		bq->abn.cuv_count = buf[16] | (buf[17] << 8);
		bq->abn.ext1_last_cycle = buf[18] | (buf[19] << 8);
		bq->abn.ocd_count = buf[28] | (buf[29] << 8);
		bq->abn.ocd_last_cycle = buf[30] | (buf[31] << 8);
	}

	memset(buf, 0, sizeof(buf));
	if (fg_mac_read_block(bq, 0x5F, buf, 32) >= 0) {
		bq->abn.hcuv_count = buf[4] | (buf[5] << 8);
		bq->abn.hcuv_last_cycle = buf[6] | (buf[7] << 8);
		bq->abn.hocd_count = buf[12] | (buf[13] << 8);
		bq->abn.hocd_last_cycle = buf[14] | (buf[15] << 8);
		bq->abn.hscd_count = buf[16] | (buf[17] << 8);
		bq->abn.hscd_last_cycle = buf[18] | (buf[19] << 8);
	}

	memset(buf, 0, sizeof(buf));
	if (fg_mac_read_block(bq, 0xF5, buf, 32) >= 0) {
		bq->abn.hocd_info1 = buf[0] | (buf[1] << 8);
		bq->abn.hocd_info2 = buf[2] | (buf[3] << 8);
		bq->abn.hocd_info3 = buf[4] | (buf[5] << 8);
		bq->abn.ocd_info1 = buf[6] | (buf[7] << 8);
		bq->abn.ocd_info2 = buf[8] | (buf[9] << 8);
		bq->abn.ocd_info3 = buf[10] | (buf[11] << 8);
		bq->abn.hscd_info1 = buf[12] | (buf[13] << 8);
		bq->abn.hscd_info2 = buf[14] | (buf[15] << 8);
		bq->abn.hscd_info3 = buf[16] | (buf[17] << 8);
		bq->abn.hcuv_info1 = buf[18] | (buf[19] << 8);
		bq->abn.hcuv_info2 = buf[20] | (buf[21] << 8);
		bq->abn.hcuv_info3 = buf[22] | (buf[23] << 8);
		bq->abn.cuv_info1 = buf[24] | (buf[25] << 8);
		bq->abn.cuv_info2 = buf[26] | (buf[27] << 8);
		bq->abn.cuv_info3 = buf[28] | (buf[29] << 8);
	}

	bq_info("max_dsg_current = %d, min_temp = %d, min_voltage = %d, cuv_count = %d, cuv_last_cycle = %d, hscd_count=%d, hscd_last_cycle=%d\n",
		bq->max_dsg_current, bq->min_temp, bq->min_voltage, bq->abn.cuv_count, bq->abn.cuv_last_cycle, bq->abn.hscd_count, bq->abn.hscd_last_cycle);
	bq_info("hcuv_count = %d, hcuv_last_cycle = %d, ocd_count = %d, ocd_last_cycle = %d, hocd_count = %d, hocd_last_cycle = %d\n",
		bq->abn.hcuv_count, bq->abn.hcuv_last_cycle, bq->abn.ocd_count, bq->abn.ocd_last_cycle, bq->abn.hocd_count, bq->abn.hocd_last_cycle);
}

static bool fg_fw_update_condition_check(struct bq_fg_chip *bq)
{
	u8 chem_name[6] = { 0 };
	u8 manu_name[32] = { 0 };
	char device_name[32] = { 0 };
	bool matched = false;
	char *p;
	int len, i;

	if (fg_mac_read_block(bq, 0x4B, chem_name, 6) < 0) {
		bq_err("failed to get CHEM_NAME");
		return false;
	}

	bq_info("chem_name: 0x%x:0x%x:0x%x:0x%x:0x%x:0x%x", chem_name[0], chem_name[1],
		chem_name[2], chem_name[3], chem_name[4], chem_name[5]);

	if (bq->fw_info.fw_version <= chem_name[3]) {
		bq_info("current version >= target version, skip");
		return false;
	}

	if (fg_mac_read_block(bq, 0x4C, manu_name, 32) < 0) {
		bq_err("failed to get manu_name");
		return false;
	}

	bq_info("manu_name: %s", (char *)manu_name);

	if (manu_name[0] != 'M' || manu_name[1] != 'I') {
		bq_info("not XM product, skip");
		return false;
	}

	if (manu_name[3] >= '3') {
		if (fg_mac_read_block(bq, 0x4A, (u8 *)device_name, 32) < 0) {
			bq_err("failed to get device_name");
			return false;
		}

		device_name[31] = '\0';
		p = strchr(device_name, '@');
		len = p ? p - device_name : strlen(device_name);
		device_name[len] = '\0';

		for (i = 0; i < bq->dt_device_name_cnt; i++) {
			if (strstr(device_name, bq->device_name[i])) {
				matched = true;
				break;
			}
		}

		if (!matched) {
			bq_info("device_name not match any dt_device_names");
			return false;
		}
	}

	if (bq->dt_fg_vendor != manu_name[2]) {
		bq_info("not target fg");
		return false;
	}

	return true;
}

static void fg_cloude_modify_fw_info(struct bq_fg_chip *bq)
{
	u8 buf[32] = { 0 };
	u8 data[32];
	u8 ver;
	int ret, i;

	ret = fg_mac_read_block(bq, 0x4414, buf, 32);
	if (ret < 0) {
		bq_err("failed to read FFC_REPORT_FULL_VOLT");
		return;
	}

	memcpy(data, buf, sizeof(data));
	data[0] = bq->fw_info.ffc_cycles[0] & 0xFF;
	data[1] = (bq->fw_info.ffc_cycles[0] >> 8) & 0xFF;
	data[2] = bq->fw_info.ffc_cycles[1] & 0xFF;
	data[3] = (bq->fw_info.ffc_cycles[1] >> 8) & 0xFF;
	data[4] = bq->fw_info.ffc_cycles[2] & 0xFF;
	data[5] = (bq->fw_info.ffc_cycles[2] >> 8) & 0xFF;
	data[12] = bq->fw_info.ffc_volts[0];
	data[13] = bq->fw_info.ffc_volts[1];
	data[14] = bq->fw_info.ffc_volts[2];
	data[15] = bq->fw_info.ffc_volts[3];

	for (i = 0; i < 3; i++) {
		memcpy(buf, data, sizeof(buf));
		ret = fg_mac_write_block(bq, 0x4414, buf, 32);
		if (ret < 0) {
			bq_err("failed to write FFC_REPORT_FULL_VOLT");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4414, buf, 32);
		if (ret < 0) {
			bq_err("failed to read FFC_REPORT_FULL_VOLT");
			return;
		}
		if (!memcmp(buf, data, sizeof(buf)))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("ffc vterm modify failed");
		return;
	}
	bq_info("ffc vterm modify success");

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x448B, buf, 32);
	if (ret < 0) {
		bq_err("failed to read NORMAL_REPORT_FULL_VOLT");
		return;
	}

	memcpy(data, buf, sizeof(data));
	data[10] = bq->fw_info.normal_cycles[0] & 0xFF;
	data[11] = (bq->fw_info.normal_cycles[0] >> 8) & 0xFF;
	data[12] = bq->fw_info.normal_cycles[1] & 0xFF;
	data[13] = (bq->fw_info.normal_cycles[1] >> 8) & 0xFF;
	data[14] = bq->fw_info.normal_cycles[2] & 0xFF;
	data[15] = (bq->fw_info.normal_cycles[2] >> 8) & 0xFF;
	data[16] = bq->fw_info.normal_volts[0];
	data[17] = bq->fw_info.normal_volts[1];
	data[18] = bq->fw_info.normal_volts[2];
	data[19] = bq->fw_info.normal_volts[3];
	data[20] = bq->fw_info.normal_volts[4];
	data[21] = bq->fw_info.normal_volts[5];
	data[22] = bq->fw_info.normal_volts[6];
	data[23] = bq->fw_info.normal_volts[7];
	data[24] = bq->fw_info.normal_volts[8];
	data[25] = bq->fw_info.normal_volts[9];
	data[26] = bq->fw_info.normal_volts[10];
	data[27] = bq->fw_info.normal_volts[11];
	data[28] = bq->fw_info.normal_volts[12];
	data[29] = bq->fw_info.normal_volts[13];
	data[30] = bq->fw_info.normal_volts[14];
	data[31] = bq->fw_info.normal_volts[15];

	for (i = 0; i < 3; i++) {
		memcpy(buf, data, sizeof(buf));
		ret = fg_mac_write_block(bq, 0x448B, buf, 32);
		if (ret < 0) {
			bq_err("failed to write NORMAL_REPORT_FULL_VOLT");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x448B, buf, 32);
		if (ret < 0) {
			bq_err("failed to read NORMAL_REPORT_FULL_VOLT");
			return;
		}
		if (!memcmp(buf, data, sizeof(buf)))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("normal vterm modify failed");
		return;
	}
	bq_info("normal vterm modify success");

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x4417, buf, 32);
	if (ret < 0) {
		bq_err("failed to read REPORT_FULL_VOLT_DELTA");
		return;
	}

	memcpy(data, buf, sizeof(data));
	data[14] = bq->fw_info.delta_v & 0xFF;
	data[15] = (bq->fw_info.delta_v >> 8) & 0xFF;

	for (i = 0; i < 3; i++) {
		memcpy(buf, data, sizeof(buf));
		ret = fg_mac_write_block(bq, 0x4417, buf, 32);
		if (ret < 0) {
			bq_err("failed to write REPORT_FULL_VOLT_DELTA");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4417, buf, 32);
		if (ret < 0) {
			bq_err("failed to read REPORT_FULL_VOLT_DELTA");
			return;
		}
		if (!memcmp(buf, data, sizeof(buf)))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("delta_v modify failed");
		return;
	}
	bq_info("delta_v modify success");

	ret = fg_mac_read_block(bq, 0x440C, buf, 32);
	if (ret < 0) {
		bq_err("failed to read version");
		return;
	}

	ver = bq->fw_info.fw_version;
	for (i = 0; i < 3; i++) {
		buf[3] = ver;
		ret = fg_mac_write_block(bq, 0x440C, buf, 32);
		if (ret < 0) {
			bq_err("failed to write version");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x440C, buf, 32);
		if (ret < 0) {
			bq_err("failed to read version");
			return;
		}
		if (buf[3] == ver)
			break;
	}
	if (i == 3) {
		bq_err("version modify failed");
		return;
	}
	bq_info("version modify success");
}

static void fw_upgrade_workfunc(struct work_struct *work)
{
	struct bq_fg_chip *bq = container_of(to_delayed_work(work), struct bq_fg_chip,
					     fw_upgrade_work);

	if (!bq)
		return;

	bq_info("start fw upgrade, is_G2_new_version: %d", bq->is_g2_new_version);

	if (!bq->fw_info.pending) {
		bq_err("fw_upgrade_params not parsed, return");
		return;
	}

	if (!fg_fw_update_condition_check(bq)) {
		bq_err("condition check fail, return");
		return;
	}

	if (fg_set_seal(bq, 1) < 0) {
		bq_err("failed to unseal, return");
		return;
	}

	if (bq->fg_vendor == 4) {
		if (bq->is_g2_new_version == 1)
			fg_G2_new_version_cloude_modify_fw_info(bq);
		else
			fg_G2_cloude_modify_fw_info(bq);
	} else if (bq->fg_vendor == 3) {
		fg_cloude_modify_fw_info(bq);
	} else {
		bq_err("not match fg_vendor");
	}

	fg_set_seal(bq, 0);
	bq_info("complete fw upgrade");
}

static int fg_set_fastcharge_mode(struct bq_fg_chip *bq, bool enable)
{
	u8 data[2] = { 0 };
	int ret;

	if (bq->fast_mode == enable)
		return 0;

	if (bq->auth_busy) {
		bq_info("wait fg auth to be done\n");
		return 0;
	}

	data[0] = enable;
	bq_info("set fastcharge mode: enable: %d\n", enable);

	if (enable) {
		ret = fg_mac_write_block(bq, 0x3E, data, 2);
		if (ret < 0) {
			bq_info("could not write fastcharge = %d\n", ret);
			return ret;
		}
	} else {
		ret = fg_mac_write_block(bq, 0x3F, data, 2);
		if (ret < 0) {
			bq_info("could not write fastcharge = %d\n", ret);
			return ret;
		}
	}

	bq->fast_mode = enable;

	return ret;
}

static int fg_read_cell_vendor(struct bq_fg_chip *bq)
{
	u8 buf[40] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 0x4B, buf, 4);
	if (ret < 0) {
		bq_info("failed to get MANE NAME\n");
		return ret;
	}

	bq_info("%s\n", (char *)buf);

	switch (buf[1]) {
	case 'A':
		bq->cell_vendor = "samsung";
		break;
	case 'B':
		bq->cell_vendor = "sony";
		break;
	case 'C':
		bq->cell_vendor = "sanyo";
		break;
	case 'D':
		bq->cell_vendor = "lg";
		break;
	case 'E':
		bq->cell_vendor = "panasonic";
		break;
	case 'F':
		bq->cell_vendor = "atl";
		break;
	case 'G':
		bq->cell_vendor = "byd";
		break;
	case 'H':
		bq->cell_vendor = "tws";
		break;
	case 'I':
		bq->cell_vendor = "lishen";
		break;
	case 'J':
		bq->cell_vendor = "coslight";
		break;
	case 'L':
		bq->cell_vendor = "lwn";
		break;
	default:
		bq->cell_vendor = "default";
		break;
	}

	return 0;
}

static void fg_G2_new_version_cloude_modify_fw_info(struct bq_fg_chip *bq)
{
	u8 data[32] = { 0 };
	u8 buf[32] = { 0 };
	u8 ver;
	int ret, i;

	data[0] = bq->fw_info.ffc_cycles[0] & 0xFF;
	data[1] = (bq->fw_info.ffc_cycles[0] >> 8) & 0xFF;
	data[2] = bq->fw_info.ffc_cycles[1] & 0xFF;
	data[3] = (bq->fw_info.ffc_cycles[1] >> 8) & 0xFF;
	data[4] = bq->fw_info.ffc_cycles[2] & 0xFF;
	data[5] = (bq->fw_info.ffc_cycles[2] >> 8) & 0xFF;
	data[6] = bq->fw_info.ffc_cycles[3] & 0xFF;
	data[7] = (bq->fw_info.ffc_cycles[3] >> 8) & 0xFF;
	data[8] = bq->fw_info.normal_cycles[0] & 0xFF;
	data[9] = (bq->fw_info.normal_cycles[0] >> 8) & 0xFF;
	data[10] = bq->fw_info.normal_cycles[1] & 0xFF;
	data[11] = (bq->fw_info.normal_cycles[1] >> 8) & 0xFF;
	data[12] = bq->fw_info.normal_cycles[2] & 0xFF;
	data[13] = (bq->fw_info.normal_cycles[2] >> 8) & 0xFF;
	data[14] = bq->fw_info.normal_cycles[3] & 0xFF;
	data[15] = (bq->fw_info.normal_cycles[3] >> 8) & 0xFF;
	data[16] = bq->fw_info.ffc_volts[0];
	data[17] = bq->fw_info.ffc_volts[1];
	data[18] = bq->fw_info.ffc_volts[2];
	data[19] = bq->fw_info.ffc_volts[3];
	data[20] = bq->fw_info.ffc_volts[4];

	/* Data goes to offset 10 of the block that 0x4640 reads back. */
	for (i = 0; i < 3; i++) {
		ret = fg_mac_write_block(bq, 0x464A, data, 21);
		if (ret < 0) {
			bq_err("failed to write FFC_REPORT_FULL_VOLT_G2_NEW_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4640, buf, 32);
		if (ret < 0) {
			bq_err("failed to read FFC_REPORT_FULL_VOLT_G2_NEW_R");
			return;
		}
		if (!memcmp(&buf[10], data, 21))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("ffc vterm modify failed");
		return;
	}
	bq_info("ffc vterm modify success");

	memset(data, 0, sizeof(data));
	memset(buf, 0, sizeof(buf));
	data[0] = bq->fw_info.normal_volts[0];
	data[1] = bq->fw_info.normal_volts[1];
	data[2] = bq->fw_info.normal_volts[2];
	data[3] = bq->fw_info.normal_volts[3];
	data[4] = bq->fw_info.normal_volts[4];
	data[5] = bq->fw_info.normal_volts[5];
	data[6] = bq->fw_info.normal_volts[6];
	data[7] = bq->fw_info.normal_volts[7];
	data[8] = bq->fw_info.normal_volts[8];
	data[9] = bq->fw_info.normal_volts[9];
	data[10] = bq->fw_info.normal_volts[10];
	data[11] = bq->fw_info.normal_volts[11];
	data[12] = bq->fw_info.normal_volts[12];
	data[13] = bq->fw_info.normal_volts[13];
	data[14] = bq->fw_info.normal_volts[14];
	data[15] = bq->fw_info.normal_volts[15];
	data[16] = bq->fw_info.normal_volts[16];
	data[17] = bq->fw_info.normal_volts[17];
	data[18] = bq->fw_info.normal_volts[18];
	data[19] = bq->fw_info.normal_volts[19];

	for (i = 0; i < 3; i++) {
		ret = fg_mac_write_block(bq, 0x434A, data, 20);
		if (ret < 0) {
			bq_err("failed to write NORMAL_REPORT_FULL_VOLT_G2_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4340, buf, 32);
		if (ret < 0) {
			bq_err("failed to read NORMAL_REPORT_FULL_VOLT_G2_R");
			return;
		}
		if (!memcmp(&buf[10], data, 20))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("normal vterm modify failed");
		return;
	}
	bq_info("normal vterm modify success");

	memset(data, 0, sizeof(data));
	memset(buf, 0, sizeof(buf));
	data[0] = bq->fw_info.delta_v & 0xFF;
	data[1] = (bq->fw_info.delta_v >> 8) & 0xFF;

	for (i = 0; i < 3; i++) {
		ret = fg_mac_write_block(bq, 0x4882, data, 2);
		if (ret < 0) {
			bq_err("failed to write REPORT_FULL_VOLT_DELTA_G2_NEW_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4880, buf, 32);
		if (ret < 0) {
			bq_err("failed to read REPORT_FULL_VOLT_DELTA_G2_NEW_R");
			return;
		}
		if (!memcmp(&buf[2], data, 2))
			break;
		msleep(100);
	}
	if (i == 3) {
		bq_err("delta_v modify failed");
		return;
	}
	bq_info("delta_v modify success");

	ver = bq->fw_info.fw_version;
	memset(data, 0, sizeof(data));
	memset(buf, 0, sizeof(buf));

	for (i = 0; i < 3; i++) {
		data[0] = ver;
		ret = fg_mac_write_block(bq, 0x4063, data, 1);
		if (ret < 0) {
			bq_err("failed to write VERSION_G2_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4060, buf, 6);
		if (ret < 0) {
			bq_err("failed to read VERSION_G2_R");
			return;
		}
		if (buf[3] == ver)
			break;
	}
	if (i == 3) {
		bq_err("version modify failed");
		return;
	}
	bq_info("version modify success");
}

static void fg_G2_cloude_modify_fw_info(struct bq_fg_chip *bq)
{
	u8 wbuf[32] = { 0 };
	u8 rbuf[32] = { 0 };
	int retry, ret, i;

	ret = fg_mac_read_block(bq, 0x4680, rbuf, 32);
	if (ret < 0) {
		bq_err("failed to read FFC_REPORT_FULL_VOLT_G2");
		return;
	}

	memcpy(wbuf, rbuf, sizeof(wbuf));
	wbuf[0] = bq->fw_info.ffc_cycles[0] & 0xFF;
	wbuf[1] = (bq->fw_info.ffc_cycles[0] >> 8) & 0xFF;
	wbuf[2] = bq->fw_info.ffc_cycles[1] & 0xFF;
	wbuf[3] = (bq->fw_info.ffc_cycles[1] >> 8) & 0xFF;
	wbuf[4] = bq->fw_info.ffc_cycles[2] & 0xFF;
	wbuf[5] = (bq->fw_info.ffc_cycles[2] >> 8) & 0xFF;
	memset(&wbuf[6], 0, 6);
	wbuf[12] = bq->fw_info.ffc_volts[0];
	wbuf[13] = bq->fw_info.ffc_volts[1];
	wbuf[14] = bq->fw_info.ffc_volts[2];
	wbuf[15] = bq->fw_info.ffc_volts[3];

	retry = 3;
	while (1) {
		ret = fg_mac_write_block(bq, 0x4680, wbuf, 16);
		if (ret < 0) {
			bq_err("failed to write FFC_REPORT_FULL_VOLT_G2");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4680, rbuf, 16);
		if (ret < 0) {
			bq_err("failed to read FFC_REPORT_FULL_VOLT_G2");
			return;
		}
		if (!memcmp(rbuf, wbuf, 16))
			break;
		msleep(100);
		if (--retry == 0) {
			bq_err("ffc vterm modify failed");
			return;
		}
	}
	bq_info("ffc vterm modify success");

	memset(rbuf, 0, sizeof(rbuf));
	memset(wbuf, 0, sizeof(wbuf));
	wbuf[0] = bq->fw_info.normal_cycles[0] & 0xFF;
	wbuf[1] = (bq->fw_info.normal_cycles[0] >> 8) & 0xFF;
	wbuf[2] = bq->fw_info.normal_cycles[1] & 0xFF;
	wbuf[3] = (bq->fw_info.normal_cycles[1] >> 8) & 0xFF;
	wbuf[4] = bq->fw_info.normal_cycles[2] & 0xFF;
	wbuf[5] = (bq->fw_info.normal_cycles[2] >> 8) & 0xFF;
	for (i = 0; i < 4; i++) {
		wbuf[6 + 4 * i] = bq->fw_info.normal_volts[0];
		wbuf[7 + 4 * i] = bq->fw_info.normal_volts[1];
		wbuf[8 + 4 * i] = bq->fw_info.normal_volts[2];
		wbuf[9 + 4 * i] = bq->fw_info.normal_volts[3];
	}

	/* the write command 0x434A addresses offset 10 of the 0x4340 read block */
	retry = 3;
	while (1) {
		ret = fg_mac_write_block(bq, 0x434A, wbuf, 22);
		if (ret < 0) {
			bq_err("failed to write NORMAL_REPORT_FULL_VOLT_G2_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4340, rbuf, 32);
		if (ret < 0) {
			bq_err("failed to read NORMAL_REPORT_FULL_VOLT_G2_R");
			return;
		}
		if (!memcmp(&rbuf[10], wbuf, 22))
			break;
		msleep(100);
		if (--retry == 0) {
			bq_err("normal vterm modify failed");
			return;
		}
	}
	bq_info("normal vterm modify success");

	memset(rbuf, 0, sizeof(rbuf));
	memset(wbuf, 0, sizeof(wbuf));
	wbuf[0] = bq->fw_info.delta_v & 0xFF;
	wbuf[1] = (bq->fw_info.delta_v >> 8) & 0xFF;

	/* the write command 0x46EE addresses offset 14 of the 0x46E0 read block */
	retry = 3;
	while (1) {
		ret = fg_mac_write_block(bq, 0x46EE, wbuf, 2);
		if (ret < 0) {
			bq_err("failed to write REPORT_FULL_VOLT_DELTA_G2_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x46E0, rbuf, 32);
		if (ret < 0) {
			bq_err("failed to read REPORT_FULL_VOLT_DELTA_G2_R");
			return;
		}
		if (rbuf[14] == wbuf[0] && rbuf[15] == wbuf[1])
			break;
		msleep(100);
		if (--retry == 0) {
			bq_err("delta_v modify failed");
			return;
		}
	}
	bq_info("delta_v modify success");

	memset(rbuf, 0, sizeof(rbuf));
	memset(wbuf, 0, sizeof(wbuf));
	wbuf[0] = bq->fw_info.fw_version;

	/* the write command 0x4063 addresses offset 3 of the 0x4060 read block */
	retry = 3;
	while (1) {
		ret = fg_mac_write_block(bq, 0x4063, wbuf, 1);
		if (ret < 0) {
			bq_err("failed to write VERSION_G2_W");
			return;
		}
		msleep(100);
		ret = fg_mac_read_block(bq, 0x4060, rbuf, 6);
		if (ret < 0) {
			bq_err("failed to read VERSION_G2_R");
			return;
		}
		if (rbuf[3] == bq->fw_info.fw_version)
			break;
		if (--retry == 0) {
			bq_err("version modify failed");
			return;
		}
	}
	bq_info("version modify success");
}

static int fg_read_one_probe_ok(void *data, char *buf)
{
	*buf = 1;
	return 0;
}

static int fg_get_batt_info(struct bq_fg_chip *bq, struct fg_batt_info_data *info)
{
	u8 buf[32] = { 0 };
	int retry = 0;
	int ret, i;

	while (retry < 5 && bq->suspended) {
		bq_info("wait resume\n");
		msleep(30);
		retry++;
	}

	/* 0x06..0x25: temp, volt, status, current, ..., rm, fcc, ..., original temp */
	memset(buf, 0, sizeof(buf));
	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (!bq->shutdown_flag) {
			ret = __fg_read_block(bq->client, 0x06, buf, 32);
			if (ret < 0) {
				mutex_unlock(&bq->i2c_rw_lock);
				bq_err("could not read batt data, reg=0x%02x, ret=%d\n", 0x06, ret);
				return ret;
			}
		}
		mutex_unlock(&bq->i2c_rw_lock);
	}

	for (i = 0; i < 32; i += 8)
		bq_dbg("%02x regs[%d] = %02x%02x%02x%02x %02x%02x%02x%02x\n", 0x06, i,
		       buf[i], buf[i + 1], buf[i + 2], buf[i + 3],
		       buf[i + 4], buf[i + 5], buf[i + 6], buf[i + 7]);

	fg_convert_bytes_to_curr(bq, buf[6] | (buf[7] << 8));
	info->curr = bq->last_curr;

	fg_convert_bytes_to_volt(bq, buf[2] | (buf[3] << 8));
	info->volt = bq->last_volt;

	fg_convert_bytes_to_temp(bq, buf[0] | (buf[1] << 8));
	info->temp = bq->last_temp;

	fg_convert_bytes_to_original_temp(bq, buf[24] | (buf[25] << 8));
	info->original_temp = bq->original_temp;

	if (!bq->fake_rm) {
		fg_convert_bytes_to_rm(bq, buf[10] | (buf[11] << 8));
		info->rm = bq->last_rm;
	} else {
		info->rm = bq->fake_rm;
	}

	if (!bq->fake_fcc) {
		fg_convert_bytes_to_fcc(bq, buf[12] | (buf[13] << 8));
		info->fcc = bq->last_fcc;
	} else {
		info->fcc = bq->fake_fcc;
	}

	/* 0x2A..0x31: cycle count, rsoc, soh */
	memset(buf, 0, sizeof(buf));
	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (!bq->shutdown_flag) {
			ret = __fg_read_block(bq->client, 0x2A, buf, 8);
			if (ret < 0) {
				mutex_unlock(&bq->i2c_rw_lock);
				bq_err("could not read batt data, reg=0x%02x, ret=%d\n", 0x2A, ret);
				return ret;
			}
		}
		mutex_unlock(&bq->i2c_rw_lock);
	}

	bq_dbg("%02x regs[%d] = %02x%02x%02x%02x %02x%02x%02x%02x\n", 0x2A, 0,
	       buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);

	if (bq->fake_cycle_count)
		bq->last_cycle_count = bq->fake_cycle_count;
	else
		bq->last_cycle_count = buf[0] | (buf[1] << 8);
	info->cycle_count = bq->last_cycle_count;

	bq->last_rsoc = buf[2] | (buf[3] << 8);
	info->rsoc = bq->last_rsoc;

	if (bq->fake_soh == -1)
		bq->last_soh = buf[4] | (buf[5] << 8);
	else
		bq->last_soh = bq->fake_soh;
	info->soh = bq->last_soh;

	bq_dbg("curr: %d, volt: %d, temp: %d, rsoc: %d, rm: %d, fcc: %d, cycle_count: %d, soh: %d, original_temp: %d\n",
	       info->curr, info->volt, info->temp, info->rsoc, info->rm, info->fcc,
	       info->cycle_count, info->soh, info->original_temp);

	return 0;
}

static int fg_read_batt_info(void *data, void *info)
{
	return fg_get_batt_info(data, info);
}

static int fg_read_one_rsoc(void *data, int *val)
{
	return fg_read_rsoc(data, val);
}

static int fg_read_one_current(void *data, int *val)
{
	return fg_read_current(data, val);
}

static int fg_read_one_volt(void *data, int *val)
{
	return fg_read_volt(data, val);
}

static int fg_set_temperature(void *data, int val)
{
	struct bq_fg_chip *bq = data;

	if (bq) {
		bq->fake_temp = val;
		bq_err("set fake_temp: %d\n", val);
	}
	return 0;
}

static int fg_read_one_temperature(void *data, int *val)
{
	return fg_read_temperature(data, val);
}

static int fg_read_one_original_temperature(void *data, int *val)
{
	return fg_read_original_temperature(data, val);
}

static int fg_read_one_status(void *data)
{
	return fg_read_status(data);
}

static int fg_read_one_rm(void *data, int *val)
{
	return fg_read_rm(data, val);
}

static int fg_get_one_fastcharge_mode(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fast_mode;
	return 0;
}

static int fg_set_one_fastcharge_mode(void *data, u8 val)
{
	return fg_set_fastcharge_mode(data, val);
}

static int fg_read_charging_voltage(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret = 0;

	if (bq->regs[BQ_FG_REG_CHG_VOL] == 0xFF) {
		bq_info(" not supported!\n");
		return -1;
	}

	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (!bq->shutdown_flag)
			ret = __fg_read_word(bq->client, bq->regs[BQ_FG_REG_CHG_VOL], &data);
		mutex_unlock(&bq->i2c_rw_lock);
		if (ret < 0) {
			bq_info("could not read Time To Empty, ret=%d\n", ret);
			return ret;
		}
		if (ret == 0xFFFF)
			return -ENODATA;
	}

	*val = data;
	return 0;
}

static int fg_read_one_charging_voltage(void *data, int *val)
{
	return fg_read_charging_voltage(data, val);
}

static int fg_get_one_chip_ok(void *data, int *val)
{
	fg_get_chip_ok(data, val);
	return 0;
}

static int fg_read_one_cyclecount(void *data, int *val)
{
	return fg_read_cyclecount(data, val);
}

static int fg_read_tte(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret = 0;

	if (bq->regs[BQ_FG_REG_TTE] == 0xFF) {
		bq_info("Time To Empty not supported!\n");
		return -1;
	}

	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (!bq->shutdown_flag)
			ret = __fg_read_word(bq->client, bq->regs[BQ_FG_REG_TTE], &data);
		mutex_unlock(&bq->i2c_rw_lock);
		if (ret < 0) {
			bq_info("could not read Time To Empty, ret=%d\n", ret);
			return ret;
		}
		if (ret == 0xFFFF)
			return -ENODATA;
	}

	*val = data;
	return 0;
}

static int fg_read_one_tte(void *data, int *val)
{
	return fg_read_tte(data, val);
}

static int fg_read_ttf(struct bq_fg_chip *bq, int *val)
{
	u16 data = 0;
	int ret = 0;

	if (bq->regs[BQ_FG_REG_TTE] == 0xFF) {
		bq_info("Time To Empty not supported!\n");
		return -1;
	}

	if (!bq->lock_addr) {
		mutex_lock(&bq->i2c_rw_lock);
		if (!bq->shutdown_flag)
			ret = __fg_read_word(bq->client, bq->regs[BQ_FG_REG_TTF], &data);
		mutex_unlock(&bq->i2c_rw_lock);
		if (ret < 0) {
			bq_info("could not read Time To Empty, ret=%d\n", ret);
			return ret;
		}
		if (ret == 0xFFFF)
			return -ENODATA;
	}

	*val = data;
	return 0;
}

static int fg_read_one_ttf(void *data, int *val)
{
	return fg_read_ttf(data, val);
}

static int fg_read_one_fcc(void *data, int *val)
{
	return fg_read_fcc(data, val);
}

static int fg_read_one_dc(void *data, int *val)
{
	return fg_read_dc(data, val);
}

static int fg_read_one_soh(void *data, int *val)
{
	return fg_read_soh(data, val);
}

static int fg_get_one_time_ot(void *data, int *val)
{
	return fg_read_time_ot(data, val);
}

static int fg_get_one_batt_cell_info(void *data, const char **val)
{
	struct bq_fg_chip *bq = data;
	int ret = 0;

	if (!bq->cell_vendor) {
		ret = fg_read_cell_vendor(bq);
		if (!bq->cell_vendor)
			return ret;
	}
	*val = bq->cell_vendor;
	return ret;
}

static int string_to_hex(const char *str, u8 *out)
{
	const char *p = str;
	int len = strlen(str);
	int cnt = 0;
	char high, low;

	while (cnt < len / 2) {
		high = (*p > '9' && *p <= 'f') ? *p - 55 : *p - 48;
		p++;
		low = (*p > '9' && *p <= 'f') ? *p - 55 : *p - 48;
		p++;
		out[cnt] = ((high & 0x0F) << 4) | (low & 0x0F);
		cnt++;
	}
	if (len % 2)
		out[cnt] = (*p > '9' && *p <= 'f') ? *p - 55 : *p - 48;

	return len / 2 + len % 2;
}

static void fg_sha256_auth(struct bq_fg_chip *bq, const u8 *challenge, int length)
{
	u8 t_buf[36] = { 0 };
	u8 cksum = 0;
	int ret = 0;
	int i;

	/* MAC command 0x0000 followed by the challenge, checksum and length */
	memcpy(&t_buf[2], challenge, length);
	for (i = 0; i < length; i++)
		cksum += challenge[i];
	t_buf[34] = ~cksum;
	t_buf[35] = 36;

	bq->auth_busy = 1;

	if (bq->fg_vendor == 3) {
		mutex_lock(&bq->i2c_rw_lock);
		if (bq->shutdown_flag || bq->lock_addr) {
			mutex_unlock(&bq->i2c_rw_lock);
			bq_err("batt_auth blocked by shutdown or lock_addr\n");
			goto out;
		}
		ret = __fg_write_block(bq->client, bq->regs[BQ_FG_REG_ALT_MAC], t_buf, 36);
		if (ret < 0) {
			mutex_unlock(&bq->i2c_rw_lock);
			bq_err("batt_auth write BQ_FG_REG_ALT_MAC fail\n");
			goto out;
		}
		msleep(400);
		if (bq->shutdown_flag || bq->lock_addr) {
			mutex_unlock(&bq->i2c_rw_lock);
			bq_err("batt_auth blocked by shutdown or lock_addr after delay\n");
			goto out;
		}
		ret = __fg_read_block(bq->client, bq->regs[BQ_FG_REG_MAC_DATA], bq->verify_digest, 32);
		mutex_unlock(&bq->i2c_rw_lock);
	} else {
		if (!bq->lock_addr) {
			mutex_lock(&bq->i2c_rw_lock);
			if (!bq->shutdown_flag)
				ret = __fg_write_block(bq->client, bq->regs[BQ_FG_REG_ALT_MAC],
						       t_buf, 36);
			mutex_unlock(&bq->i2c_rw_lock);
			if (ret < 0) {
				bq_err("batt_auth write BQ_FG_REG_ALT_MAC fail\n");
				goto out;
			}
		}
		msleep(400);
		if (bq->lock_addr)
			goto out;
		mutex_lock(&bq->i2c_rw_lock);
		if (bq->shutdown_flag) {
			mutex_unlock(&bq->i2c_rw_lock);
			goto out;
		}
		ret = __fg_read_block(bq->client, bq->regs[BQ_FG_REG_MAC_DATA], bq->verify_digest, 32);
		mutex_unlock(&bq->i2c_rw_lock);
	}

	if (ret < 0)
		bq_err("batt_auth read verify_digest fail\n");
out:
	bq->auth_busy = 0;
}

static int fg_set_verify_digest(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;
	u8 random[32] = { 0 };
	char kbuf[65] = { 0 };

	if (!bq)
		return 0;

	strscpy(kbuf, buf, sizeof(kbuf));
	string_to_hex(kbuf, random);
	fg_sha256_auth(bq, random, 32);

	return 0;
}

static int get_verify_digest(struct bq_fg_chip *bq, char *buf)
{
	char tmp[4];
	int i;

	for (i = 0; i < 32; i++) {
		memset(tmp, 0, sizeof(tmp));
		snprintf(tmp, 3, "%02x", bq->verify_digest[i]);
		strlcat(buf, tmp, 65);
	}
	buf[strlen(buf)] = '\0';
	bq_info("buf = %s\n", buf);

	return strlen(buf) + 1;
}

static int fg_get_verify_digest(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;

	if (!bq)
		return 0;

	return get_verify_digest(bq, buf);
}

static int fg_set_authentic(void *data, int val)
{
	struct bq_fg_chip *bq = data;

	bq->authentic = val;
	return 0;
}

static int fg_get_authentic(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->authentic;
	return 0;
}

static int fg_get_error_state(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;
	int chip_ok;

	fg_get_chip_ok(bq, &chip_ok);
	*buf = bq->chip_err;
	return 0;
}

static int fg_get_one_cutoff_voltage(void *data, int *val)
{
	return fg_get_cutoff_voltage(data, val);
}

static int fg_set_cutoff_voltage(struct bq_fg_chip *bq, int val)
{
	u8 data[2];
	int ret;

	data[0] = val & 0xFF;
	data[1] = (val >> 8) & 0xFF;
	bq_info("data[0] = %d, data[1] = %d, value = %d", data[0], data[1], val);

	ret = fg_mac_write_block(bq, bq->fg_vendor == 4 ? 0x4F : 0x50, data, 2);
	if (ret < 0)
		bq_err("could not write term_voltage = %d\n", ret);

	return ret;
}

static int fg_set_one_cutoff_voltage(void *data, int val)
{
	return fg_set_cutoff_voltage(data, val);
}

static int fg_get_one_dod_count(void *data)
{
	return fg_get_dod_count(data);
}

static int fg_get_one_count_level1(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fake_count_l1 ? bq->fake_count_l1 : bq->dod_count_l1;
	return 0;
}

static int fg_get_one_count_level2(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fake_count_l2 ? bq->fake_count_l2 : bq->dod_count_l2;
	return 0;
}

static int fg_get_one_count_level3(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fake_count_l3 ? bq->fake_count_l3 : bq->dod_count_l3;
	return 0;
}

static int fg_get_one_vsiloss(void *data, int *val)
{
	return fg_get_vsiloss(data, val);
}

static int fg_get_one_iaver(void *data, int *val)
{
	return fg_get_iaver(data, val);
}

static int fg_get_one_count_lowtemp(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fake_count_lt ? bq->fake_count_lt : bq->dod_count_lt;
	return 0;
}

static int fg_clear_count_data(struct bq_fg_chip *bq)
{
	u8 data[4] = { 0xD3, 0xC2, 0xB1, 0xA0 };
	int ret;

	ret = fg_mac_write_block(bq, 0x1054, data, 4);
	if (ret < 0) {
		bq_err("could not write clear_cout_data = %d\n", ret);
		return ret;
	}
	return 0;
}

static int fg_set_one_clear_count_data(void *data)
{
	return fg_clear_count_data(data);
}

static int fg_get_adapt_power(struct bq_fg_chip *bq, int *val)
{
	u8 buf[5] = { 0 };
	int power;
	int ret;
	char ch;

	if (bq->adapt_power_valid == 1) {
		*val = bq->adapt_power;
		return 0;
	}

	ret = fg_mac_read_block(bq, 0x4C, buf, 5);
	if (ret < 0) {
		bq_err("failed to get adapt power = %d\n", ret);
		return ret;
	}

	ch = buf[4];
	switch (ch) {
	case '0':
		power = 10;
		break;
	case '1':
		power = 15;
		break;
	case '2':
		power = 18;
		break;
	case '3':
		power = 25;
		break;
	case '4':
		power = 33;
		break;
	case '5':
		power = 35;
		break;
	case '6':
		power = 40;
		break;
	case '7':
		power = 55;
		break;
	case '8':
		power = 60;
		break;
	case '9':
		power = 67;
		break;
	case 'A':
		power = 80;
		break;
	case 'B':
		power = 90;
		break;
	case 'C':
		power = 100;
		break;
	case 'D':
		power = 120;
		break;
	case 'E':
		power = 140;
		break;
	case 'F':
		power = 160;
		break;
	case 'G':
		power = 180;
		break;
	case 'H':
		power = 200;
		break;
	case 'I':
		power = 220;
		break;
	case 'J':
		power = 240;
		break;
	default:
		power = 0;
		break;
	}
	bq->adapt_power = power;
	bq_info("ch: %c, adapt_power: %d\n", ch, power);
	*val = bq->adapt_power;
	bq->adapt_power_valid = 1;

	return ret;
}

static int fg_get_one_adapt_power(void *data, int *val)
{
	return fg_get_adapt_power(data, val);
}

static int fg_get_aged_flag(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	if (!bq)
		return -1;

	*val = bq->aged_flag;
	return 0;
}

static int fg_get_one_isc_alert_level(void *data, int *val)
{
	fg_get_isc_alert_level(data, val);
	return 0;
}

static int fg_get_one_soa_alert_level(void *data, int *val)
{
	return fg_get_soa_alert_level(data, val);
}

static int fg_get_one_raw_soc(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	int rm = 0, fcc = 0;
	int ret;

	ret = fg_read_rm(bq, &rm);
	ret |= fg_read_fcc(bq, &fcc);
	if (ret)
		return -1;

	*val = 10000 * (rm / 1000) / (fcc / 1000);
	return 0;
}

static void fg_update_lifetime_data(struct bq_fg_chip *bq)
{
	u8 buf[40] = { 0 };
	int retry, ret;

	for (retry = 1; retry <= 2; retry++) {
		ret = fg_mac_read_block(bq, 0x60, buf, 32);
		if (ret >= 0)
			break;
		bq_info("the address FG_MAC_CMD_LIFETIME1 is error, retry:%d.\n", retry);
	}
	if (ret < 0)
		return;

	bq->lt_max_volt = buf[0] | (buf[1] << 8);
	bq->lt_min_volt = buf[2] | (buf[3] << 8);
	bq->lt_max_dsg_curr = (s16)((buf[5] << 8) | buf[4]);
	bq->lt_max_temp = buf[6];
	bq->lt_min_temp = buf[7];

	memset(buf, 0, sizeof(buf));
	for (retry = 1; retry <= 2; retry++) {
		ret = fg_mac_read_block(bq, 0x62, buf, 32);
		if (ret >= 0)
			break;
		bq_info("the address FG_MAC_CMD_LIFETIME3 is error, retry:%d.\n", retry);
	}
	if (ret < 0)
		return;

	bq->lt_run_time = buf[0] | (buf[1] << 8);
	bq->lt_time_lt = buf[4] | (buf[5] << 8);
	bq->lt_time_ht = buf[12] | (buf[13] << 8);
	bq->lt_time_ot = buf[14] | (buf[15] << 8);
}

static void fg_get_gague_mode(struct bq_fg_chip *bq)
{
	u8 buf[4] = { 0 };
	int ret;

	ret = fg_mac_read_block(bq, 0x56, buf, 4);
	if (ret < 0) {
		bq_info("could not write fastcharge = %d\n", ret);
		return;
	}

	bq->gauge_fd = buf[0] & 0x01;
	bq->gauge_fc = !!(buf[0] & 0x02);
	bq->gauge_td = !!(buf[0] & 0x04);
	bq->gauge_tc = !!(buf[0] & 0x08);
}

static void fg_update_record_voltage_level(struct bq_fg_chip *bq)
{
	u8 t_buf[36] = { 0 };
	u8 status[64] = { 0 };
	int offset, retry, ret, i;

	if (bq->support_volt_record != 1 || bq->fg_vendor != 3) {
		bq_err("can't support ota\n");
		bq->ota_state = 3;
		return;
	}

	offset = bq->ota_start_addr;
	fg_mac_read_block(bq, 0x4B, t_buf, 6);
	if (t_buf[3] >= bq->ota_version) {
		bq_info("it has been upteded version_number[0x%x][0x%x]\n", t_buf[3], bq->ota_version);
		bq->ota_state = 2;
		return;
	}

	fg_set_seal(bq, 1);
	/* OperationStatus SEC bits: 1 full access, 2 unsealed, 3 sealed */
	ret = fg_mac_read_block(bq, 0x54, status, 32);
	if (ret < 0 || (status[1] & 0x03) == 0 || (status[1] & 0x03) == 3) {
		bq_info("Fg Unseal Failed\n");
		bq->ota_state = 1;
		return;
	}

	for (retry = 1; retry < 4; retry++) {
		memset(t_buf, 0, sizeof(t_buf));
		ret = fg_mac_read_block(bq, 0x448A, t_buf, 32);
		if (ret < 0) {
			bq_err("could not read record_voltage_level, ret=%d\n", ret);
			goto retry_level;
		}

		for (i = 0; i < bq->ota_byte_len; i++) {
			t_buf[offset + i] = bq->record_voltage[i];
			bq_info("Reg:t_buf[%d]=[0x%x]\n", offset + i, t_buf[offset + i]);
		}

		ret = fg_mac_write_block(bq, 0x448A, t_buf, 32);
		if (ret < 0) {
			bq_err("could not write record_voltage_level, ret=%d\n", ret);
			goto retry_level;
		}

		msleep(100);
		memset(t_buf, 0, sizeof(t_buf));
		ret = fg_mac_read_block(bq, 0x448A, t_buf, 32);
		if (ret < 0) {
			bq_err("could not read record_voltage_level, ret=%d\n", ret);
			goto retry_level;
		}

		for (i = 0; i < bq->ota_byte_len; i++) {
			if (t_buf[offset + i] != bq->record_voltage[i])
				break;
			bq_info("Update:t_buf[%d]=[0x%x]\n", offset + i, t_buf[offset + i]);
		}
		if (i < bq->ota_byte_len) {
			bq_err("Modify record_voltage_level Error\n");
			goto retry_level;
		}

		bq_info("Modify record_voltage_level Suceess\n");
		break;
retry_level:
		msleep(100);
	}
	if (retry > 2) {
		bq->ota_state = 1;
		goto reseal;
	}

	for (retry = 1; retry < 4; retry++) {
		memset(t_buf, 0, sizeof(t_buf));
		fg_mac_read_block(bq, 0x440C, t_buf, 32);
		t_buf[3] = bq->ota_version;
		ret = fg_mac_write_block(bq, 0x440C, t_buf, 32);
		if (ret < 0) {
			bq_err("could not write update_version, ret=%d\n", ret);
			goto retry_version;
		}

		memset(t_buf, 0, sizeof(t_buf));
		ret = fg_mac_read_block(bq, 0x440C, t_buf, 32);
		if (ret < 0) {
			bq_err("could not read update_version, ret=%d\n", ret);
			goto retry_version;
		}

		if (t_buf[3] != bq->ota_version) {
			bq_err("Modify update_version Error\n");
			goto retry_version;
		}

		bq_info("Modify update_version Sucess\n");
		break;
retry_version:
		msleep(100);
	}
	bq->ota_state = retry > 2 ? 1 : 2;

reseal:
	fg_set_seal(bq, 0);
}

static void fg_update_data_work(void *data)
{
	struct bq_fg_chip *bq = data;
	int chip_ok = 0;
	int cycle = 0;

	fg_get_chip_ok(bq, &chip_ok);
	if (!chip_ok)
		return;

	fg_read_cyclecount(bq, &cycle);
	if (cycle > bq->cycle_th) {
		bq->aged_flag = 0;
		bq->soh_th--;
		bq->cycle_th += bq->cycle_step;
	}
	if ((unsigned int)bq->ui_soh < (unsigned int)bq->soh_th)
		bq->aged_flag = 1;

	fg_update_lifetime_data(bq);
	fg_get_gague_mode(bq);
	if (!bq->ota_state)
		fg_update_record_voltage_level(bq);

	bq_info("ui_soh %d soh_th %d, gague status FD=%d, FC=%d, TD=%d, TC=%d\n",
		bq->ui_soh, bq->soh_th, bq->gauge_fd, bq->gauge_fc, bq->gauge_td, bq->gauge_tc);
}

static int fg_get_one_device_name(void *data, const char **val)
{
	struct bq_fg_chip *bq = data;

	if (!bq || !val)
		return -1;

	*val = fg_get_device_name(bq);
	if (!*val)
		return -1;

	return 0;
}

static int fg_get_one_temp_min(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x60, buf, 36);
	if (ret >= 0)
		*val = buf[7];

	return ret;
}

static void fg_set_force_report_full(void *data)
{
	struct bq_fg_chip *bq = data;
	u8 buf[2] = { 0x31, 0x00 };
	u8 reg;
	int ret;

	if (!bq->lock_addr) {
		reg = bq->regs[BQ_FG_REG_ALT_MAC];
		mutex_lock(&bq->i2c_rw_lock);
		if (bq->shutdown_flag) {
			mutex_unlock(&bq->i2c_rw_lock);
		} else {
			ret = __fg_write_block(bq->client, reg, buf, 2);
			mutex_unlock(&bq->i2c_rw_lock);
			if (ret < 0) {
				bq_err("set force_report_full fail\n");
				return;
			}
		}
	}

	bq_info("set force_report_full success\n");
}

static int fg_set_co(struct bq_fg_chip *bq, u8 val)
{
	u8 key[4] = { 0xa1, 0xb2, 0xc3, 0xd4 };

	if (val & 1) {
		if (fg_toggle_co(bq, 0xc9, 0, key) < 0) {
			bq_err("Failed to close CO on first attempt\n");
			if (fg_toggle_co(bq, 0xc9, 0, key) < 0) {
				bq_err("Failed to close CO on second attempt\n");
				return -1;
			}
		}
	} else {
		if (fg_toggle_co(bq, 0xcc, 1, key) < 0) {
			bq_err("Failed to open CO on first attempt\n");
			if (fg_toggle_co(bq, 0xcc, 1, key) < 0) {
				bq_err("Failed to open CO on second attempt\n");
				return -1;
			}
		}
	}

	return 0;
}

static int fg_set_one_co(void *data, u8 val)
{
	return fg_set_co(data, val);
}

static int fg_get_one_calibration_ffc_iterm(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int idx, ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0xd1, buf, 36);
	if (ret < 0)
		return ret;

	if (bq->last_temp < 200)
		idx = 0;
	else if (bq->last_temp < 250)
		idx = 4;
	else if (bq->last_temp < 300)
		idx = 8;
	else if (bq->last_temp < 350)
		idx = 12;
	else if (bq->last_temp < 400)
		idx = 16;
	else if (bq->last_temp < 450)
		idx = 20;
	else if (bq->last_temp < 480)
		idx = 24;
	else
		idx = 28;

	*val = buf[idx] | (buf[idx + 1] << 8);

	return ret;
}

static int fg_get_one_real_supplement_energy(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0xd4, buf, 36);
	if (ret >= 0)
		*val = buf[1] | (buf[2] << 8);

	return ret;
}

static int fg_get_one_calibration_charge_energy(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int idx, ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0xd2, buf, 36);
	if (ret < 0)
		return ret;

	if (bq->last_temp < 200)
		idx = 2;
	else if (bq->last_temp < 250)
		idx = 6;
	else if (bq->last_temp < 300)
		idx = 10;
	else if (bq->last_temp < 350)
		idx = 14;
	else if (bq->last_temp < 400)
		idx = 18;
	else if (bq->last_temp < 450)
		idx = 22;
	else if (bq->last_temp < 480)
		idx = 26;
	else
		idx = 30;

	*val = buf[idx] | (buf[idx + 1] << 8);

	return ret;
}

static void fg_fl4p0_enable_check(void *data)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int ret, i;

	fg_set_seal(bq, 1);

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x54, buf, 32);
	if (ret < 0 || ((buf[1] & 0x03) != 1 && (buf[1] & 0x03) != 2)) {
		bq_err("Fg Unseal Failed");
		return;
	}

	for (i = 0; i < 3; i++) {
		memset(buf, 0, 36);
		ret = fg_mac_read_block(bq, 0x40e0, buf, 32);
		if (ret < 0) {
			bq_err("could not read feature_info, ret=%d", ret);
		} else {
			buf[0] = 0x78;
			buf[1] = 0x00;
			ret = fg_mac_write_block(bq, 0x40e0, buf, 32);
			if (ret >= 0) {
				bq_err("write feature_info success");
				break;
			}
			bq_err("could not write feature_info, ret=%d", ret);
		}
		msleep(100);
	}

	for (i = 0; i < 3; i++) {
		memset(buf, 0, 36);
		ret = fg_mac_read_block(bq, 0x40e0, buf, 32);
		if (ret < 0) {
			bq_err("could not read feature_info, ret=%d", ret);
		} else {
			if (buf[0] == 0x78 && buf[1] == 0x00) {
				bq_err("Enable FL4P0 Sucess");
				break;
			}
			bq_err("Enable FL4P0 failed");
		}
		msleep(100);
	}

	fg_set_seal(bq, 0);
}

static void fg_get_ui_soh(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->ui_soh;
}

static void fg_get_pack_vendor(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->pack_vendor;
}

static unsigned long fg_get_one_calc_rvalue(void *data)
{
	return fg_get_calc_rvalue(data);
}

static int fg_get_one_batt_sn(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;

	if (!buf)
		return -1;

	return fg_mac_read_block(bq, 0x70, (u8 *)buf, 32) < 0 ? -1 : 0;
}

static void fg_get_batt_abnormal_info(void *data, void *info)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];

	memset(buf, 0, sizeof(buf));
	if (fg_mac_read_block(bq, 0x5e, buf, 32) >= 0) {
		bq->abn.ext1_count = buf[20] | (buf[21] << 8);
		bq->abn.ext1_last_cycle = buf[22] | (buf[23] << 8);
		bq->abn.ext3_count = buf[24] | (buf[25] << 8);
		bq->abn.ext3_last_cycle = buf[26] | (buf[27] << 8);
	}

	memset(buf, 0, sizeof(buf));
	if (fg_mac_read_block(bq, 0x5f, buf, 32) >= 0) {
		bq->abn.ext2_count = buf[4] | (buf[5] << 8);
		bq->abn.ext2_last_cycle = buf[6] | (buf[7] << 8);
		bq->abn.ext4_count = buf[8] | (buf[9] << 8);
		bq->abn.ext4_last_cycle = buf[10] | (buf[11] << 8);
	}

	memcpy(info, &bq->abn.cuv_count, 132);
}

static int fg_get_one_csd_flag(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int ret;

	memset(buf, 0, sizeof(buf));
	if (bq->fake_csd_flag) {
		*val = bq->fake_csd_flag;
		return 0;
	}

	ret = fg_mac_read_block(bq, 0x10a2, buf, 8);
	if (ret >= 0)
		*val = buf[1];

	return ret;
}

static int fg_get_one_batt_qmax(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64];
	int ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x71, buf, 10);
	if (ret < 0)
		return ret;

	*val = buf[8] | (buf[9] << 8);
	if (!*val) {
		ret = fg_mac_read_block(bq, 0x75, buf, 2);
		if (ret >= 0)
			*val = buf[0] | (buf[1] << 8);
	}

	return ret;
}

static int fg_get_one_fg_vendor(void *data, int *val)
{
	struct bq_fg_chip *bq = data;

	*val = bq->fg_vendor;

	return 0;
}

static int fg_set_reboot_vol_thr(void *data, u8 val)
{
	struct bq_fg_chip *bq = data;
	u8 buf[10] = { 0x01, 0xfe, val };

	fg_mac_write_block(bq, 0x85, buf, 10);

	return 0;
}

static int fg_get_one_fast_mode_times(void *data, int *val)
{
	return fg_get_fast_mode_times(data, val);
}

static int fg_set_one_fast_mode_times(void *data, int val)
{
	return fg_set_fast_mode_times(data, val);
}

static int fg_get_cc_coulomb_integral(struct bq_fg_chip *bq, int *val)
{
	u8 buf[32];
	int ret;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x71, buf, 32);
	if (ret < 0) {
		bq_err("could not read cc_coulomb_integral = %d\n", ret);
		return ret;
	}

	*val = buf[20] | (buf[21] << 8) | (buf[22] << 16) | (buf[23] << 24);

	return 0;
}

static int fg_get_one_cc_coulomb_integral(void *data, int *val)
{
	return fg_get_cc_coulomb_integral(data, val);
}

static int fg_do_clear_cycle_g1(struct bq_fg_chip *bq)
{
	u8 buf[32], orig[32];
	int ret, i;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x4440, buf, 32);
	if (ret < 0) {
		bq_err("G1 clear cycle read block failed, ret=%d\n", ret);
		return ret;
	}

	memcpy(orig, buf, sizeof(orig));
	/* Bytes 14 and 15 hold the cycle count. */
	buf[14] = 0;
	buf[15] = 0;

	ret = fg_mac_write_block(bq, 0x4440, buf, 32);
	if (ret < 0) {
		bq_err("G1 clear cycle write failed, ret=%d\n", ret);
		return ret;
	}

	ret = fg_mac_read_block(bq, 0x4440, buf, 32);
	if (ret < 0) {
		bq_err("G1 clear cycle read-back failed, ret=%d\n", ret);
		return ret;
	}

	for (i = 0; i < 32; i++) {
		if (i == 14 || i == 15) {
			if (buf[i]) {
				bq_err("G1 clear cycle verification failed, byte[%d] not zero: 0x%02x\n",
				       i, buf[i]);
				return -EIO;
			}
		} else if (buf[i] != orig[i]) {
			bq_err("G1 clear cycle verification failed, byte[%d] changed: 0x%02x -> 0x%02x\n",
			       i, orig[i], buf[i]);
			return -EIO;
		}
	}

	bq_info("G1 clear cycle success, data[14]=0x%02x, data[15]=0x%02x\n", buf[14], buf[15]);

	return 0;
}

static int fg_do_clear_cycle_g2(struct bq_fg_chip *bq)
{
	u8 buf[36], orig[36];
	u8 zero[32];
	int ret, i;

	memset(buf, 0, sizeof(buf));
	memset(orig, 0, sizeof(orig));
	memset(zero, 0, sizeof(zero));

	ret = fg_mac_read_block(bq, 0x5400, orig, 32);
	if (ret < 0) {
		bq_err("G2 clear cycle read original data failed, ret=%d\n", ret);
		return ret;
	}

	/* 0x540E is the cycle count word, bytes 14 and 15 of block 0x5400. */
	ret = fg_mac_write_block(bq, 0x540e, zero, 2);
	if (ret < 0) {
		bq_err("G2 clear cycle write failed, ret=%d\n", ret);
		return ret;
	}

	ret = fg_mac_read_block(bq, 0x5400, buf, 32);
	if (ret < 0) {
		bq_err("G2 clear cycle read failed, ret=%d\n", ret);
		return ret;
	}

	for (i = 0; i < 32; i++) {
		if (i == 14 || i == 15) {
			if (buf[i]) {
				bq_err("G2 clear cycle verification failed, byte[%d] not zero: 0x%02x\n",
				       i, buf[i]);
				return -EIO;
			}
		} else if (buf[i] != orig[i]) {
			bq_err("G2 clear cycle verification failed, byte[%d] changed: 0x%02x -> 0x%02x\n",
			       i, orig[i], buf[i]);
			return -EIO;
		}
	}

	bq_info("G2 clear cycle success, data[14]=0x%02x, data[15]=0x%02x\n", buf[14], buf[15]);

	return 0;
}

static int fg_set_one_clear_cycle(void *data)
{
	struct bq_fg_chip *bq = data;
	u8 buf[64], rbuf[32];
	u8 flag = 0;
	int ret, status, retry, i;
	bool mismatch;

	if (!bq)
		return -EINVAL;

	ret = fg_read_clrcls(bq, &flag);
	if (ret < 0) {
		bq_err("read clear cycle flag failed, ret=%d", ret);
		return ret;
	}

	if (flag == 1) {
		bq_info("clear cycle flag already set, skip");
		return -EINVAL;
	}

	ret = fg_set_seal_new(bq, 1);
	if (ret < 0) {
		bq_err("unseal command failed, ret=%d", ret);
		return ret;
	}

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x54, buf, 32);
	status = ret < 0 ? 0 : buf[1] & 0x03;
	if (status != 2) {
		bq_err("unseal failed, seal_status=%d, ret=%d", status, ret);
		return -EIO;
	}

	for (retry = 0; ; ) {
		if (bq->fg_vendor == 4)
			ret = fg_do_clear_cycle_g2(bq);
		else
			ret = fg_do_clear_cycle_g1(bq);
		if (ret >= 0)
			break;

		bq_err("clear cycle operation failed, ret=%d, retry=%d", ret, retry);
		msleep(100);
		if (++retry == 3) {
			bq_err("clear cycle failed after 3 retries");
			fg_set_seal_new(bq, 0);
			return -EIO;
		}
	}

	fg_set_seal_new(bq, 0);

	for (retry = 0; retry < 3; retry++) {
		memset(buf, 0, 32);
		memset(rbuf, 0, sizeof(rbuf));
		ret = fg_mac_read_block(bq, 0x7b, buf, 32);
		if (ret < 0) {
			bq_err("read before write failed, ret=%d, retry=%d", ret, retry);
			goto next;
		}

		buf[14] = 1;
		ret = fg_mac_write_block(bq, 0x7b, buf, 32);
		if (ret < 0) {
			bq_err("write clrcls failed, ret=%d, retry=%d", ret, retry);
			goto next;
		}

		ret = fg_mac_read_block(bq, 0x7b, rbuf, 32);
		if (ret < 0) {
			bq_err("readback failed, ret=%d, retry=%d", ret, retry);
			goto next;
		}

		mismatch = false;
		for (i = 0; i < 32; i++) {
			if (rbuf[i] != buf[i]) {
				bq_err("byte[%d] mismatch: write=0x%02x, read=0x%02x, retry=%d",
				       i, buf[i], rbuf[i], retry);
				mismatch = true;
			}
		}

		if (!mismatch) {
			bq_info("clear cycle flag verified, retry=%d", retry);
			bq_info("clear cycle success!");
			return 0;
		}
next:
		msleep(100);
	}

	bq_err("set clear cycle flag failed after 3 retries");
	fg_set_seal_new(bq, 0);

	return -EIO;
}

static int fg_get_one_clear_cycle_flag(void *data, int *val)
{
	struct bq_fg_chip *bq = data;
	u8 flag = 0;
	int ret;

	if (!bq || !val)
		return -EINVAL;

	ret = fg_read_clrcls(bq, &flag);
	if (ret < 0) {
		bq_err("read clear cycle flag failed, ret=%d", ret);
		return ret;
	}

	*val = flag;

	return 0;
}

static int fg_get_one_fcc_default(void *data, char *buf)
{
	struct bq_fg_chip *bq = data;

	*buf = bq->fcc_default;

	return 0;
}

static int fg_toggle_co(struct bq_fg_chip *bq, u8 cmd, int open, u8 *key)
{
	u8 status = 0;
	int co, want, retry;

	if (fg_mac_write_block(bq, cmd, key, 4) < 0)
		bq_err("CO command: 0x%x failed\n", cmd);

	msleep(1100);
	if (fg_mac_read_block(bq, 0x54, &status, 1) < 0)
		bq_err("Failed to read CO state\n");

	co = (status >> 2) & 1;
	bq_err("CO command: 0x%x, bit2: %d\n", cmd, co);

	want = open & 1;
	if (co != want) {
		for (retry = 0; retry < 3; retry++) {
			msleep(100);
			if (fg_mac_read_block(bq, 0x54, &status, 1) < 0) {
				bq_info("Failed to read CO state during retry\n");
				continue;
			}
			co = (status >> 2) & 1;
			if (co == want) {
				bq_err("CO command: 0x%x success, retry count: %d\n", cmd, retry);
				break;
			}
		}
	}

	return co != want ? -1 : 0;
}

static int fg_read_clrcls(struct bq_fg_chip *bq, u8 *flag)
{
	u8 buf[32];
	int ret, i;

	memset(buf, 0, sizeof(buf));
	ret = fg_mac_read_block(bq, 0x7b, buf, 32);
	if (ret < 0) {
		bq_err("read clrcls failed, ret=%d\n", ret);
		return ret;
	}

	*flag = buf[14];
	for (i = 0; i < 32; i += 8)
		bq_info("read clrcls: %02x %02x %02x %02x, %02x %02x %02x %02x\n",
			buf[i], buf[i + 1], buf[i + 2], buf[i + 3],
			buf[i + 4], buf[i + 5], buf[i + 6], buf[i + 7]);
	bq_info("read clrcls success: %d\n", *flag);

	return 0;
}

static int fg_unseal_send_key_for_nvt_new(struct bq_fg_chip *bq)
{
	int ret;

	ret = fg_write_word(bq, 0x3e, bq->unseal_key[0] | (bq->unseal_key[1] << 8));
	if (ret < 0) {
		bq_err(" step 1 first word write fail");
		return ret;
	}

	ret = fg_write_word(bq, 0x3e, bq->unseal_key[2] | (bq->unseal_key[3] << 8));
	if (ret < 0) {
		bq_err(" step 2 second word write fail");
		return ret;
	}

	msleep(300);
	bq_err("fg unseal success");

	return 0;
}

static int fg_set_seal_new(struct bq_fg_chip *bq, int unseal)
{
	u8 buf[64];
	int ret, status = 0, retry;

	if (unseal) {
		memset(buf, 0, sizeof(buf));
		ret = fg_mac_read_block(bq, 0x54, buf, 32);
		if (ret >= 0)
			status = buf[1] & 0x03;
		if (status == 1 || status == 2) {
			bq_info("FG is unsealed");
			return 0;
		}

		for (retry = 3; retry > 0; retry--) {
			if (bq->fg_vendor >= 1 && bq->fg_vendor <= 4) {
				fg_unseal_send_key_for_nvt_new(bq);
			} else if (bq->fg_vendor == 0) {
				fg_unseal_send_key_for_ti(bq);
			} else {
				bq_info("unseal don't support for venddor %d\n", bq->fg_vendor);
				return ret;
			}

			memset(buf, 0, sizeof(buf));
			ret = fg_mac_read_block(bq, 0x54, buf, 32);
			if (ret >= 0)
				status = buf[1] & 0x03;
			if (status == 1 || status == 2) {
				bq_info("FG is unsealed");
				return ret;
			}
			msleep(100);
		}

		return ret;
	}

	for (retry = 0; retry < 3; retry++) {
		if (fg_write_word(bq, bq->regs[BQ_FG_REG_ALT_MAC], 0x30) < 0)
			bq_err("Failed to send seal command");
		msleep(250);

		memset(buf, 0, sizeof(buf));
		ret = fg_mac_read_block(bq, 0x54, buf, 32);
		if (ret >= 0 && (buf[1] & 0x03) == 0x03) {
			bq_info("FG is sealed");
			return ret;
		}
		msleep(100);
	}

	return ret;
}

static int bq27z561_dump_log_head(void *data, char *buf, int len)
{
	struct bq_fg_chip *bq = data;

	if (!bq)
		return 0;

	if (bq->ic_role)
		return snprintf(buf, len,
				"fg_type1 Cell1     RSoc1 Soh1 Volt1 Curr1   RM1   FCC1  Qmax1 Temp1 SOA1 ");

	return snprintf(buf, len,
			"fg_type Cell      RSoc Soh Volt Curr    RM    FCC   Qmax  Temp SOA ");
}

static int bq27z561_dump_log_context(void *data, char *buf, int len)
{
	struct bq_fg_chip *bq = data;
	int rsoc = 0, soh = 0, volt = 0, curr = 0, rm = 0, fcc = 0;
	int qmax = 0, temp = 0, soa = 0;

	if (!bq)
		return 0;

	fg_read_rsoc(bq, &rsoc);
	fg_read_soh(bq, &soh);
	fg_read_volt(bq, &volt);
	fg_read_current(bq, &curr);
	fg_read_rm(bq, &rm);
	fg_read_fcc(bq, &fcc);
	fg_get_one_batt_qmax(bq, &qmax);
	fg_read_temperature(bq, &temp);
	fg_get_soa_alert_level(bq, &soa);

	return snprintf(buf, len,
			bq->ic_role ? "%-9d%-10s%-6d%-5d%-6d%-8d%-6d%-6d%-6d%-6d%-5d" :
				  "%-8d%-10s%-5d%-4d%-5d%-8d%-6d%-6d%-6d%-5d%-4d",
			bq->fg_vendor, bq->cell_vendor, rsoc, soh, volt, curr / 1000, rm / 1000,
			fcc / 1000, qmax, temp, soa);
}

static struct mca_sysfs_attr_info fg_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CHIP_OK, chip_ok),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_VBATT, vbatt),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_PACK_VBAT, pack_vbat),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CO_STATUS, co_status),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_IBATT, ibatt),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_RSOC, rsoc),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TEMP, temp),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_ORIGINAL_TEMP, original_temp),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_CYCLECOUNT, cyclecount),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_QMAX, qmax),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_RM, rm),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_CHARGER_FULL, charger_full),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_SOH, soh),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_FCC_SOH, fcc_soh),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_FAST_CHARGE, fast_charge),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_RESISTANCE_ID, resistance_id),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TSIM, tsim),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TAMBINET, tambinet),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TREMQ, tremq),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TFULLCHGQ, tfullchgq),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_AVERAGE_CURRENT, avercurrent),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_SEAL, seal),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_IF_SIG, if_sig),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_DF_CHECK, df_check),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CHEM_DF_SIGN, chem_df_sign),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_VENDOR, vendor),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_PACK_VENDOR, pack_vendor),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CELL_VENDOR, cell_vendor),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_EEPROM_VERSION, eeprom_version),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_DESIGN_CAPACITY, design_capacity),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CALC_RVALUE, calc_rvalue),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_AGED_FLAG, aged_flag),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_UI_SOH, ui_soh),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_BATT_SN, batt_sn),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MANUFACTURING_DATE, manufacturing_date),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_FIRST_USAGE_DATE, first_usage_date),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_FAKE_FIRST_USAGE_DATE, fake_first_usage_date),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_SOH_NEW, soh_new),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_DOD_COUNT, dod_count),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_COUNT_LEVEL1, count_level1),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_COUNT_LEVEL2, count_level2),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_COUNT_LEVEL3, count_level3),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_COUNT_LT, count_lt),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CUTOFF_VOL, cutoff_vol),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_DEVICE_NAME, device_name),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MAX_TEMP_OCCUR_TIME, max_temp_occur_time),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_RUN_TIME, run_time),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MAX_TEMP_TIME, max_temp_time),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TOTAL_FW_RUNTIME, total_fw_runtime),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TEMP_MAX, temp_max),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TIME_HT, time_ht),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_TIME_OT, time_ot),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_PEAK_FLAG, peak_flag),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_ISC, isc),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_SOA, soa),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CURRENT_DEVIATION, current_deviation),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_POWER_DEVIATION, power_deviation),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_AVERAGE_CURRENT, average_current),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_AVERAGE_TEMPERATURE, average_temperature),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_START_LEARNING, start_learning),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_STOP_LEARNING, stop_learning),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_ACTION_POWER, action_power),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_LEARNING_POWER, learning_power),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_LEARNING_POWER_DEV, learning_power_dev),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_LEARNING_TIME_DEV, learning_time_dev),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_CONSTANT_POWER, constant_power),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_REMAINING_TIME, remaining_time),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_REFERANCE_POWER, referance_power),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_NVT_REFERANCE_POWER, nvt_referance_power),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_REFERANCE_CURRENT, referance_current),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_START_LEARNING_B, start_learning_b),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_STOP_LEARNING_B, stop_learning_b),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_LEARNING_POWER_B, learning_power_b),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_ACTION_POWER_B, action_power_b),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_LEARNING_POWER_DEV_B, learning_power_dev_b),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_REL_SOH, rel_soh),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_REL_SOH_CYCLECOUNT, rel_soh_cyclecount),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_EIS_SOH, eis_soh),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_EIS_SOH_CYCLECOUNT, eis_soh_cyclecount),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_QMAX_CYCLECOUNT, qmax_cyclecount),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_BATT_USE_ENVIRONMENT, batt_use_environment),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MAX_LIFE_VOL, max_life_vol),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MIN_LIFE_VOL, min_life_vol),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MAX_LIFE_TEMP, max_life_temp),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_MIN_LIFE_TEMP, min_life_temp),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_OVER_VOL_DURATION, over_vol_duration),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_FC, fc),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_CSD_FLAG, csd_flag),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CSD_R1, csd_r1),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CSD_R2, csd_r2),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_DCR_SLOPE1, dcr_slope1),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_DCR_SLOPE2, dcr_slope2),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_DCR_SLOPE3, dcr_slope3),
	mca_sysfs_attr_ro(fg_sysfs, 0440, FG_PROP_CHARGE_ABSOC, charge_absoc),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_MAX_DSG_CURRENT, max_dsg_current),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_MIN_TEMP, min_temp),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_MIN_VOLTAGE, min_voltage),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_CUV_COUNT, cuv_count),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_CUV_LAST_CYCLE, cuv_last_cycle),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HCUV_COUNT, hcuv_count),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HCUV_LAST_CYCLE, hcuv_last_cycle),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_OCD_COUNT, ocd_count),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_OCD_LAST_CYCLE, ocd_last_cycle),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HOCD_COUNT, hocd_count),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HOCD_LAST_CYCLE, hocd_last_cycle),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HSCD_COUNT, hscd_count),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_HSCD_LAST_CYCLE, hscd_last_cycle),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_MIXFET_DELAY, mixfet_delay),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_MIXFET_TIMEOUT, mixfet_timeout),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_MIXFET_ENABLE, mixfet_enable),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_CO_AUTO_OPEN, co_auto_open),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_V_SILOSS, v_siloss),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_I_AVER, i_aver),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_IM_QMAX, im_qmax),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_IM_QMAX_CC, im_qmax_cc),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_IM_QMAX_DOD1, im_qmax_dod1),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_IM_QMAX_DOD2, im_qmax_dod2),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN1, soh_learn1),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN1_CC, soh_learn1_cc),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN2, soh_learn2),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN2_CC, soh_learn2_cc),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN3, soh_learn3),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SOH_LEARN3_CC, soh_learn3_cc),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_FW_VER, fw_ver),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_LOCK_ADDR, lock_addr),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_STANDARD_ADDR, standard_addr),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_MAC_ADDR, mac_addr),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_FREE_ADDR, free_addr),
	mca_sysfs_attr_ro(fg_sysfs, 0444, FG_PROP_SUPPORT_BATT_MANAGER_4P0, support_batt_manager_4p0),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_FAST_MODE_TIMES, fast_mode_times),
	mca_sysfs_attr_rw(fg_sysfs, 0444, FG_PROP_COMP_AVER_CURR, comp_aver_curr),
	mca_sysfs_attr_rw(fg_sysfs, 0664, FG_PROP_UPGRADE_FW, upgrade_fw),
};

#define FG_SYSFS_ATTRS_SIZE ARRAY_SIZE(fg_sysfs_field_tbl)

static struct attribute *fg_sysfs_attrs[FG_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group fg_sysfs_attr_group = {
	.attrs = fg_sysfs_attrs,
};

static struct platform_fg_ic_ops g_bq_fg_ops = {
	.read_probe_ok = fg_read_one_probe_ok,
	.read_batt_info = fg_read_batt_info,
	.read_rsoc = fg_read_one_rsoc,
	.read_current = fg_read_one_current,
	.read_volt = fg_read_one_volt,
	.set_temperature = fg_set_temperature,
	.read_temperature = fg_read_one_temperature,
	.read_original_temperature = fg_read_one_original_temperature,
	.read_status = fg_read_one_status,
	.read_rm = fg_read_one_rm,
	.get_fastcharge_mode = fg_get_one_fastcharge_mode,
	.set_fastcharge_mode = fg_set_one_fastcharge_mode,
	.read_charging_voltage = fg_read_one_charging_voltage,
	.get_chip_ok = fg_get_one_chip_ok,
	.read_cyclecount = fg_read_one_cyclecount,
	.read_tte = fg_read_one_tte,
	.read_ttf = fg_read_one_ttf,
	.read_fcc = fg_read_one_fcc,
	.read_dc = fg_read_one_dc,
	.read_soh = fg_read_one_soh,
	.get_temp_max = fg_get_one_temp_max,
	.get_time_ot = fg_get_one_time_ot,
	.get_batt_cell_info = fg_get_one_batt_cell_info,
	.set_verify_digest = fg_set_verify_digest,
	.get_verify_digest = fg_get_verify_digest,
	.set_authentic = fg_set_authentic,
	.get_authentic = fg_get_authentic,
	.get_error_state = fg_get_error_state,
	.get_cutoff_voltage = fg_get_one_cutoff_voltage,
	.set_cutoff_voltage = fg_set_one_cutoff_voltage,
	.get_dod_count = fg_get_one_dod_count,
	.get_count_level1 = fg_get_one_count_level1,
	.get_count_level2 = fg_get_one_count_level2,
	.get_count_level3 = fg_get_one_count_level3,
	.get_vsiloss = fg_get_one_vsiloss,
	.get_iaver = fg_get_one_iaver,
	.get_count_lowtemp = fg_get_one_count_lowtemp,
	.set_clear_count_data = fg_set_one_clear_count_data,
	.get_adapt_power = fg_get_one_adapt_power,
	.get_aged_flag = fg_get_aged_flag,
	.get_isc_alert_level = fg_get_one_isc_alert_level,
	.get_soa_alert_level = fg_get_one_soa_alert_level,
	.get_raw_soc = fg_get_one_raw_soc,
	.update_data_work = fg_update_data_work,
	.get_device_name = fg_get_one_device_name,
	.get_temp_min = fg_get_one_temp_min,
	.set_force_report_full = fg_set_force_report_full,
	.read_fc = fg_read_one_fc,
	.set_co = fg_set_one_co,
	.get_calibration_ffc_iterm = fg_get_one_calibration_ffc_iterm,
	.get_real_supplement_energy = fg_get_one_real_supplement_energy,
	.get_calibration_charge_energy = fg_get_one_calibration_charge_energy,
	.fl4p0_enable_check = fg_fl4p0_enable_check,
	.get_ui_soh = fg_get_ui_soh,
	.get_pack_vendor = fg_get_pack_vendor,
	.get_calc_rvalue = fg_get_one_calc_rvalue,
	.get_batt_sn = fg_get_one_batt_sn,
	.get_batt_abnormal_info = fg_get_batt_abnormal_info,
	.get_csd_flag = fg_get_one_csd_flag,
	.get_batt_qmax = fg_get_one_batt_qmax,
	.get_fg_vendor = fg_get_one_fg_vendor,
	.set_reboot_vol_thr = fg_set_reboot_vol_thr,
	.get_fast_mode_times = fg_get_one_fast_mode_times,
	.set_fast_mode_times = fg_set_one_fast_mode_times,
	.get_cc_coulomb_integral = fg_get_one_cc_coulomb_integral,
	.set_clear_cycle = fg_set_one_clear_cycle,
	.get_clear_cycle_flag = fg_get_one_clear_cycle_flag,
	.get_fcc_default = fg_get_one_fcc_default,
};

static struct mca_log_charge_log_ops g_bq27z516_log_ops = {
	.dump_log_head = bq27z561_dump_log_head,
	.dump_log_context = bq27z561_dump_log_context,
};

static ssize_t fg_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct bq_fg_chip *bq = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	u16 data[130] = { 0 };
	char str[781] = { 0 };
	u8 *bytes = (u8 *)data;
	u16 word = 0;
	int val = 0;
	int ret, i;

	if (!bq) {
		bq_err("info is null\n");
		return -1;
	}

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, fg_sysfs_field_tbl, 132);
	if (!attr_info)
		return -1;

	switch (attr_info->sysfs_attr_name) {
	case FG_PROP_CHIP_OK:
		fg_get_chip_ok(bq, &val);
		break;
	case FG_PROP_VBATT:
		fg_read_volt(bq, &val);
		break;
	case FG_PROP_PACK_VBAT:
		fg_read_packvolt(bq, &val);
		break;
	case FG_PROP_CO_STATUS:
		fg_read_co_status(bq, &val);
		break;
	case FG_PROP_IBATT:
		fg_read_current(bq, &val);
		break;
	case FG_PROP_RSOC:
		fg_read_rsoc(bq, &val);
		break;
	case FG_PROP_TEMP:
		fg_read_temperature(bq, &val);
		break;
	case FG_PROP_ORIGINAL_TEMP:
		fg_read_original_temperature(bq, &val);
		break;
	case FG_PROP_CYCLECOUNT:
		fg_read_cyclecount(bq, &val);
		break;
	case FG_PROP_QMAX:
		fg_read_qmax(bq, &val);
		break;
	case FG_PROP_RM:
		fg_read_rm(bq, &val);
		break;
	case FG_PROP_CHARGER_FULL:
		fg_read_fcc(bq, &val);
		break;
	case FG_PROP_SOH:
		fg_read_soh(bq, &val);
		break;
	case FG_PROP_FCC_SOH:
		fg_read_fcc_soh(bq, &val);
		break;
	case FG_PROP_FAST_CHARGE:
		val = bq->fast_mode;
		break;
	case FG_PROP_RESISTANCE_ID:
		val = bq->resistance_id;
		break;
	case FG_PROP_TSIM:
		fg_read_tsim(bq, &val);
		break;
	case FG_PROP_TAMBINET:
		fg_read_tambient(bq, &val);
		break;
	case FG_PROP_TREMQ:
		fg_read_tremq(bq, &val);
		break;
	case FG_PROP_TFULLCHGQ:
		fg_read_tfullchgq(bq, &val);
		break;
	case FG_PROP_AVERCURRENT:
		fg_read_avercurrent(bq, &val);
		break;
	case FG_PROP_SEAL:
		fg_get_seal(bq, &val);
		break;
	case FG_PROP_IF_SIG:
		fg_get_app_checksum(bq, &val);
		return scnprintf(buf, PAGE_SIZE, "%04X\n", val);
	case FG_PROP_DF_CHECK:
		fg_read_df_check(bq, &val);
		return scnprintf(buf, PAGE_SIZE, "%x\n", val);
	case FG_PROP_CHEM_DF_SIGN:
		fg_read_chem_df_sign(bq, &val);
		return scnprintf(buf, PAGE_SIZE, "%x\n", val);
	case FG_PROP_VENDOR:
		val = bq->fg_vendor;
		break;
	case FG_PROP_PACK_VENDOR:
		val = bq->pack_vendor;
		break;
	case FG_PROP_CELL_VENDOR:
		return scnprintf(buf, PAGE_SIZE, "%s\n", bq->cell_vendor);
	case FG_PROP_EEPROM_VERSION:
		fg_read_eeprom_version(bq);
		return scnprintf(buf, PAGE_SIZE, "%c\n", bq->eeprom_version);
	case FG_PROP_DESIGN_CAPACITY:
		fg_read_dc(bq, &val);
		break;
	case FG_PROP_CALC_RVALUE:
		return scnprintf(buf, PAGE_SIZE, "%lu\n", fg_get_calc_rvalue(bq));
	case FG_PROP_AGED_FLAG:
		val = bq->aged_flag;
		break;
	case FG_PROP_UI_SOH:
		if (fg_mac_read_block(bq, 123, bytes, 11) < 0)
			return -1;
		return scnprintf(buf, PAGE_SIZE, "%u %u %u %u %u %u %u %u %u %u %u\n",
				 bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5],
				 bytes[6], bytes[7], bytes[8], bytes[9], bytes[10]);
	case FG_PROP_BATT_SN:
		if (fg_mac_read_block(bq, 112, bytes, 32) < 0)
			return -1;
		return scnprintf(buf, PAGE_SIZE, "%s\n", (char *)data);
	case FG_PROP_MANUFACTURING_DATE:
		if (bq->support_sn_v2026 == 1) {
			if (fg_read_manufacturing_date_new(bq, (char *)data))
				return -1;
		} else if (fg_read_manufacturing_date(bq, (char *)data)) {
			return -1;
		}
		return scnprintf(buf, PAGE_SIZE, "%s\n", (char *)data);
	case FG_PROP_FIRST_USAGE_DATE:
	case FG_PROP_FAKE_FIRST_USAGE_DATE:
		fg_read_first_usage_date(bq, (char *)data);
		return scnprintf(buf, PAGE_SIZE, "%s\n", (char *)data);
	case FG_PROP_SOH_NEW:
		val = bq->ui_soh;
		break;
	case FG_PROP_DOD_COUNT:
		val = fg_get_dod_count(bq);
		break;
	case FG_PROP_COUNT_LEVEL1:
		val = bq->fake_count_l1 ? bq->fake_count_l1 : bq->dod_count_l1;
		break;
	case FG_PROP_COUNT_LEVEL2:
		val = bq->fake_count_l2 ? bq->fake_count_l2 : bq->dod_count_l2;
		break;
	case FG_PROP_COUNT_LEVEL3:
		val = bq->fake_count_l3 ? bq->fake_count_l3 : bq->dod_count_l3;
		break;
	case FG_PROP_COUNT_LT:
		val = bq->fake_count_lt ? bq->fake_count_lt : bq->dod_count_lt;
		break;
	case FG_PROP_CUTOFF_VOL:
		fg_get_cutoff_voltage(bq, &val);
		break;
	case FG_PROP_DEVICE_NAME:
		return scnprintf(buf, PAGE_SIZE, "%s", fg_get_device_name(bq));
	case FG_PROP_MAX_TEMP_OCCUR_TIME:
		fg_read_max_temp_occur_time(bq, &val);
		break;
	case FG_PROP_RUN_TIME:
		fg_read_run_time(bq, &val);
		break;
	case FG_PROP_MAX_TEMP_TIME:
		fg_read_max_temp_time(bq, &val);
		break;
	case FG_PROP_TOTAL_FW_RUNTIME:
		fg_read_total_fw_runtime(bq, &val);
		break;
	case FG_PROP_TEMP_MAX:
		fg_get_one_temp_max(bq, &val);
		break;
	case FG_PROP_TIME_HT:
		fg_read_time_ht(bq, &val);
		break;
	case FG_PROP_TIME_OT:
		fg_read_time_ot(bq, &val);
		break;
	case FG_PROP_PEAK_FLAG:
		val = fg_get_over_peak_flag(bq);
		break;
	case FG_PROP_ISC:
		fg_get_isc_alert_level(bq, &val);
		break;
	case FG_PROP_SOA:
		fg_get_soa_alert_level(bq, &val);
		break;
	case FG_PROP_CURRENT_DEVIATION:
		val = fg_get_current_dev(bq);
		break;
	case FG_PROP_POWER_DEVIATION:
		val = fg_get_power_dev(bq);
		break;
	case FG_PROP_AVERAGE_CURRENT:
		val = fg_get_average_current(bq);
		break;
	case FG_PROP_AVERAGE_TEMPERATURE:
		val = fg_get_average_temp(bq);
		break;
	case FG_PROP_START_LEARNING:
		val = fg_get_start_learning(bq);
		break;
	case FG_PROP_STOP_LEARNING:
		val = fg_get_stop_learning(bq);
		break;
	case FG_PROP_ACTION_POWER:
		val = fg_get_actual_power(bq);
		break;
	case FG_PROP_LEARNING_POWER:
		val = fg_get_learning_power(bq);
		break;
	case FG_PROP_LEARNING_POWER_DEV:
		val = fg_get_learning_power_dev(bq);
		break;
	case FG_PROP_LEARNING_TIME_DEV:
		val = fg_get_learning_time_dev(bq);
		break;
	case FG_PROP_CONSTANT_POWER:
		val = fg_get_constant_power(bq);
		break;
	case FG_PROP_REMAINING_TIME:
		val = fg_get_remaining_time(bq);
		break;
	case FG_PROP_REFERANCE_POWER:
		val = fg_get_referance_power(bq);
		break;
	case FG_PROP_NVT_REFERANCE_POWER:
		val = fg_get_nvt_referance_power(bq);
		break;
	case FG_PROP_REFERANCE_CURRENT:
		val = fg_get_referance_current(bq);
		break;
	case FG_PROP_START_LEARNING_B:
		val = fg_get_start_learning_b(bq);
		break;
	case FG_PROP_STOP_LEARNING_B:
		val = fg_get_stop_learning_b(bq);
		break;
	case FG_PROP_LEARNING_POWER_B:
		val = fg_get_learning_power_b(bq);
		break;
	case FG_PROP_ACTION_POWER_B:
		val = fg_get_actual_power_b(bq);
		break;
	case FG_PROP_LEARNING_POWER_DEV_B:
		val = fg_get_learning_power_dev_b(bq);
		break;
	case FG_PROP_REL_SOH:
		fg_get_rel_soh(bq, &val);
		break;
	case FG_PROP_REL_SOH_CYCLECOUNT:
		fg_get_rel_soh_cyclecount(bq, &val);
		break;
	case FG_PROP_EIS_SOH:
		fg_get_eis_soh(bq, &val);
		break;
	case FG_PROP_EIS_SOH_CYCLECOUNT:
		fg_get_eis_soh_cyclecount(bq, &val);
		break;
	case FG_PROP_QMAX_CYCLECOUNT:
		fg_get_qmax_cyclecount(bq, &val);
		break;
	case FG_PROP_BATT_USE_ENVIRONMENT:
		if (fg_get_batt_use_environment(bq, bytes))
			return -1;
		return scnprintf(buf, PAGE_SIZE,
				 "%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
				 data[0], data[1], data[2], data[3], data[4], data[5], data[6],
				 data[7], data[8], data[9], data[10], data[11], data[12], data[13],
				 data[14], data[15], data[16], data[17], data[18]);
	case FG_PROP_MAX_LIFE_VOL:
		fg_get_max_life_vol(bq, &val);
		break;
	case FG_PROP_MIN_LIFE_VOL:
		fg_get_min_life_vol(bq, &val);
		break;
	case FG_PROP_MAX_LIFE_TEMP: {
		u8 lifetime[64] = { 0 };

		ret = fg_mac_read_block(bq, 96, lifetime, 8);
		val = ret < 0 ? 0 : lifetime[6];
		break;
	}
	case FG_PROP_MIN_LIFE_TEMP: {
		u8 lifetime[64] = { 0 };

		ret = fg_mac_read_block(bq, 96, lifetime, 8);
		val = ret < 0 ? 0 : lifetime[7];
		break;
	}
	case FG_PROP_OVER_VOL_DURATION:
		fg_get_over_vol_duration(bq, &val);
		break;
	case FG_PROP_FC:
		fg_read_status(bq);
		val = bq->batt_fc;
		break;
	case FG_PROP_CSD_FLAG:
		fg_get_csd_flag(bq, &val);
		break;
	case FG_PROP_CSD_R1:
		fg_get_csd_r1(bq, &val);
		break;
	case FG_PROP_CSD_R2:
		fg_get_csd_r2(bq, &val);
		break;
	case FG_PROP_DCR_SLOPE1:
		fg_get_dcr_slope1(bq, &val);
		break;
	case FG_PROP_DCR_SLOPE2:
		fg_get_dcr_slope2(bq, &val);
		break;
	case FG_PROP_DCR_SLOPE3:
		fg_get_dcr_slope3(bq, &val);
		break;
	case FG_PROP_CHARGE_ABSOC:
		fg_get_charge_absoc(bq, &val);
		break;
	case FG_PROP_MAX_DSG_CURRENT:
		fg_get_max_dsg_current(bq);
		return scnprintf(buf, PAGE_SIZE, "%hd\n", bq->max_dsg_current);
	case FG_PROP_MIN_TEMP:
		fg_get_min_temp(bq);
		val = bq->min_temp;
		break;
	case FG_PROP_MIN_VOLTAGE:
		fg_get_min_voltage(bq);
		val = bq->min_voltage;
		break;
	case FG_PROP_CUV_COUNT:
		val = bq->abn.cuv_count;
		break;
	case FG_PROP_CUV_LAST_CYCLE:
		val = bq->abn.cuv_last_cycle;
		break;
	case FG_PROP_HCUV_COUNT:
		val = bq->abn.hcuv_count;
		break;
	case FG_PROP_HCUV_LAST_CYCLE:
		val = bq->abn.hcuv_last_cycle;
		break;
	case FG_PROP_OCD_COUNT:
		val = bq->abn.ocd_count;
		break;
	case FG_PROP_OCD_LAST_CYCLE:
		val = bq->abn.ocd_last_cycle;
		break;
	case FG_PROP_HOCD_COUNT:
		val = bq->abn.hocd_count;
		break;
	case FG_PROP_HOCD_LAST_CYCLE:
		val = bq->abn.hocd_last_cycle;
		break;
	case FG_PROP_HSCD_COUNT:
		val = bq->abn.hscd_count;
		break;
	case FG_PROP_HSCD_LAST_CYCLE:
		val = bq->abn.hscd_last_cycle;
		break;
	case FG_PROP_MIXFET_DELAY:
		val = bq->mixfet_delay;
		break;
	case FG_PROP_MIXFET_TIMEOUT:
		val = bq->mixfet_timeout;
		break;
	case FG_PROP_MIXFET_ENABLE:
		val = bq->mixfet_enable;
		break;
	case FG_PROP_CO_AUTO_OPEN:
		fg_read_co_auto_open(bq, &val);
		break;
	case FG_PROP_V_SILOSS:
		fg_get_vsiloss(bq, &val);
		break;
	case FG_PROP_I_AVER:
		fg_get_iaver(bq, &val);
		break;
	case FG_PROP_IM_QMAX:
		fg_get_im_qmax(bq, &val);
		break;
	case FG_PROP_IM_QMAX_CC:
		fg_get_im_qmax_cc(bq, &val);
		break;
	case FG_PROP_IM_QMAX_DOD1:
		fg_get_im_qmax_dod1(bq, &val);
		break;
	case FG_PROP_IM_QMAX_DOD2:
		fg_get_im_qmax_dod2(bq, &val);
		break;
	case FG_PROP_SOH_LEARN1:
		fg_get_soh_learn1(bq, &val);
		break;
	case FG_PROP_SOH_LEARN1_CC:
		fg_get_soh_learn1_cc(bq, &val);
		break;
	case FG_PROP_SOH_LEARN2:
		fg_get_soh_learn2(bq, &val);
		break;
	case FG_PROP_SOH_LEARN2_CC:
		fg_get_soh_learn2_cc(bq, &val);
		break;
	case FG_PROP_SOH_LEARN3:
		fg_get_soh_learn3(bq, &val);
		break;
	case FG_PROP_SOH_LEARN3_CC:
		fg_get_soh_learn3_cc(bq, &val);
		break;
	case FG_PROP_FW_VER:
		return scnprintf(buf, PAGE_SIZE, "%s", bq->fw_ver);
	case FG_PROP_LOCK_ADDR:
		val = bq->lock_addr;
		break;
	case FG_PROP_STANDARD_ADDR:
		__fg_read_word(bq->client, bq->standard_addr, &word);
		val = word;
		break;
	case FG_PROP_MAC_ADDR:
		memcpy(data, bq->mac_addr_buf, sizeof(u16));
		fg_write_read_block(bq, bq->regs[BQ_FG_REG_ALT_MAC], bytes);
		for (i = 0; i < 36; i++)
			sprintf(&str[i * 3], "%02x ", bytes[i]);
		return scnprintf(buf, PAGE_SIZE, "%s\n", str);
	case FG_PROP_FREE_ADDR:
		__fg_read_block(bq->client, bq->free_addr_buf[2], bytes, bq->free_addr_buf[1]);
		for (i = 0; i < bq->free_addr_buf[1]; i++)
			sprintf(&str[i * 3], "%02x ", bytes[i]);
		return scnprintf(buf, PAGE_SIZE, "%s\n", str);
	case FG_PROP_SUPPORT_BATT_MANAGER_4P0:
		val = bq->fg_vendor == 4 ? bq->support_bm_4p0 : 0;
		break;
	case FG_PROP_FAST_MODE_TIMES:
		fg_get_fast_mode_times(bq, &val);
		break;
	case FG_PROP_COMP_AVER_CURR:
		val = fg_get_comp_aver_curr(bq);
		break;
	case FG_PROP_UPGRADE_FW:
		return scnprintf(buf, PAGE_SIZE, "%s::%s\n", bq->fw_info.pending ? "success" : "fail",
				 bq->fw_info.input);
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static void fg_set_cyclecount(struct bq_fg_chip *bq, int val)
{
	bq->fake_cycle_count = val;
	bq_info("set fake cyclecount:: %d\n", val);
}

static void fg_set_fake_soh(struct bq_fg_chip *bq, int val)
{
	bq->fake_soh = val;
	bq_info("set fake soh:: %d\n", val);
}

static void fg_set_isc_alert_level(struct bq_fg_chip *bq, int val)
{
	bq->fake_isc = val;
	bq_info("set fake isc:: %d\n", val);
}

static ssize_t fg_sysfs_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t count)
{
	struct bq_fg_chip *bq = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;
	int ret;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name, fg_sysfs_field_tbl, 132);
	if (!attr_info)
		return -1;

	ret = kstrtoint(buf, 10, &val);

	switch (attr_info->sysfs_attr_name) {
	case FG_PROP_CYCLECOUNT:
		fg_set_cyclecount(bq, val);
		break;
	case FG_PROP_RM:
		bq->fake_rm = val;
		break;
	case FG_PROP_CHARGER_FULL:
		bq->fake_fcc = val;
		break;
	case FG_PROP_SOH:
		fg_set_fake_soh(bq, val);
		break;
	case FG_PROP_SEAL:
		fg_set_seal(bq, val);
		break;
	case FG_PROP_UI_SOH:
		fg_store_ui_soh(bq, buf, count);
		break;
	case FG_PROP_FIRST_USAGE_DATE:
		bq_err("write first_usage_date=%.*s\n", 9, buf);
		if (yyyymmdd_valid(buf) || !strncmp(buf, "00000000", 8))
			fg_write_first_usage_date(bq, buf, count);
		break;
	case FG_PROP_FAKE_FIRST_USAGE_DATE:
		bq_err("write fake_first_usage_date=%.*s\n", 9, buf);
		fg_write_first_usage_date(bq, buf, count);
		break;
	case FG_PROP_COUNT_LEVEL1:
		bq->fake_count_l1 = val;
		break;
	case FG_PROP_COUNT_LEVEL2:
		bq->fake_count_l2 = val;
		break;
	case FG_PROP_COUNT_LEVEL3:
		bq->fake_count_l3 = val;
		break;
	case FG_PROP_COUNT_LT:
		bq->dod_count_lt = val;
		break;
	case FG_PROP_DEVICE_NAME:
		strscpy(bq->fake_device_name, buf);
		break;
	case FG_PROP_ISC:
		fg_set_isc_alert_level(bq, val);
		break;
	case FG_PROP_START_LEARNING:
		fg_set_start_learning(bq);
		break;
	case FG_PROP_STOP_LEARNING:
		fg_set_stop_learning(bq);
		break;
	case FG_PROP_LEARNING_POWER:
		fg_set_learning_power(bq, val);
		break;
	case FG_PROP_CONSTANT_POWER:
		fg_set_constant_power(bq, val);
		break;
	case FG_PROP_REFERANCE_POWER:
		fg_set_referance_power(bq, val);
		break;
	case FG_PROP_START_LEARNING_B:
		fg_set_start_learning_b(bq);
		break;
	case FG_PROP_STOP_LEARNING_B:
		fg_set_stop_learning_b(bq);
		break;
	case FG_PROP_LEARNING_POWER_B:
		fg_set_learning_power_b(bq, val);
		break;
	case FG_PROP_CSD_FLAG:
		bq->fake_csd_flag = val;
		break;
	case FG_PROP_MIXFET_DELAY:
		bq->mixfet_delay = val;
		break;
	case FG_PROP_MIXFET_TIMEOUT:
		bq->mixfet_timeout = val;
		break;
	case FG_PROP_MIXFET_ENABLE:
		fg_set_mixfet_enable(bq, val);
		break;
	case FG_PROP_V_SILOSS:
		bq->fake_vsiloss = val;
		break;
	case FG_PROP_I_AVER:
		bq->fake_iaver = val;
		break;
	case FG_PROP_LOCK_ADDR:
		bq->lock_addr = val;
		break;
	case FG_PROP_STANDARD_ADDR:
		ret = kstrtoint(buf, 0, &val);
		bq->standard_addr = (u8)val;
		break;
	case FG_PROP_MAC_ADDR:
		fg_parse_mac_addr_para(bq, buf);
		break;
	case FG_PROP_FREE_ADDR:
		fg_parse_free_addr_para(bq, buf);
		break;
	case FG_PROP_FAST_MODE_TIMES:
		fg_set_fast_mode_times(bq, val);
		break;
	case FG_PROP_UPGRADE_FW:
		fg_handle_fw_upgrade(bq, buf);
		break;
	default:
		break;
	}

	return count;
}

static int fg_sysfs_create_group(struct bq_fg_chip *bq)
{
	mca_sysfs_init_attrs(fg_sysfs_attrs, fg_sysfs_field_tbl, 132);

	if (bq->ic_role == 1)
		bq->sysfs_dev = mca_sysfs_create_group("xm_power", "fg_slave",
							&fg_sysfs_attr_group);
	else if (bq->ic_role == 0)
		bq->sysfs_dev = mca_sysfs_create_group("xm_power", "fg_master",
							&fg_sysfs_attr_group);
	else
		bq_info("invalid device");

	if (!bq->sysfs_dev)
		return -ENOMEM;

	dev_set_drvdata(bq->sysfs_dev, bq);
	bq_err("create fg sysfs success\n");

	return 0;
}

static int bq_fg_probe(struct i2c_client *client)
{
	static int probe_cnt;
	struct bq_fg_chip *bq;
	bool over_probe_cnt = false;
	u16 flags = 0;
	int ret;

	bq_info("probe_cnt = %d\n", ++probe_cnt);

	bq = devm_kzalloc(&client->dev, sizeof(*bq), GFP_KERNEL);
	if (!bq)
		return -ENOMEM;

	bq->dev = &client->dev;
	bq->ui_soh = 100;
	bq->fake_temp = -999;
	bq->client = client;
	bq->last_fcc = 2500000;
	bq->fake_soh = -1;
	bq->shutdown_flag = 0;
	i2c_set_clientdata(client, bq);
	bq->lock_addr = 0;
	bq->standard_addr = 0;
	mutex_init(&bq->i2c_rw_lock);
	bq->suspended = 0;
	bq->auth_busy = 0;
	bq->ota_state = 0;
	memset(bq->fake_device_name, 0, sizeof(bq->fake_device_name));

	bq_parse_dt(bq);

	memcpy(bq->regs, bq_fg_regs, NUM_REGS);
	INIT_DELAYED_WORK(&bq->fw_upgrade_work, fw_upgrade_workfunc);

	ret = fg_read_word(bq, bq->regs[BQ_FG_REG_BATT_STATUS], &flags);
	if (ret < 0) {
		bq_err("fg device found: %d, probe_cnt: %d\n", ret, probe_cnt);
		if (probe_cnt > 49) {
			over_probe_cnt = true;
			goto create_sysfs;
		}
		if (probe_cnt == 20)
			mca_strategy_func_process(6, 68, 0);
		return -EPROBE_DEFER;
	}

	device_init_wakeup(bq->dev, true);

	fg_get_manufacture_data(bq);
	fg_set_fastcharge_mode(bq, false);
	fg_read_cell_vendor(bq);
	fg_read_pack_vendor(bq);
	fg_read_vendor(bq);
	fg_read_fw_version(bq);
	fg_read_eeprom_version(bq);

	ret = platform_fg_ic_ops_register(bq->ic_role, bq, &g_bq_fg_ops);
	if (ret) {
		bq_err("reg ops fail, role = %u\n", bq->ic_role);
		over_probe_cnt = ret == -EPROBE_DEFER;
	} else {
		if (bq->fg_vendor == 4)
			fg_dump_battery_abnormal_info(bq);
		bq_err("FuelGaugw probe successfully, role = %u\n", bq->ic_role);
	}

create_sysfs:
	fg_sysfs_create_group(bq);
	i2c_set_clientdata(client, bq);
	mca_log_charge_log_register(bq->ic_role ? 3 : 4, &g_bq27z516_log_ops, bq);

	if (over_probe_cnt)
		mca_strategy_func_process(6, 68, 0);
	bq_err("%s !!\n", over_probe_cnt ? "Over probe cnt max" : "OK");

	return 0;
}

static void bq_fg_remove(struct i2c_client *client)
{
	struct bq_fg_chip *bq = i2c_get_clientdata(client);

	mca_sysfs_remove_group("xm_power", bq->sysfs_dev, &fg_sysfs_attr_group);
}

static void fg_store_startup_shutdown_flag(struct bq_fg_chip *bq)
{
	u8 data[10] = { 0 };
	int usb_online = 0;
	int wls_online = 0;
	ktime_t time;

	platform_class_buckchg_ops_get_online(0, &usb_online);
	platform_class_wireless_is_present(0, &wls_online);
	time = ktime_get_coarse_boottime();
	bq_err("usb online:%d ,wireless online:%d, time:%d\n", usb_online, wls_online,
	       (int)(time / NSEC_PER_SEC));

	/* Shutdown with a charger attached within 60 s of boot. */
	if (time < 60 * NSEC_PER_SEC && (usb_online || wls_online)) {
		data[0] = 0x01;
		data[1] = 0xFE;
		data[2] = 0xE5;
		fg_mac_write_block(bq, 0x85, data, 10);
	}
}

static void bq_fg_shutdown(struct i2c_client *client)
{
	struct bq_fg_chip *bq = i2c_get_clientdata(client);

	fg_store_startup_shutdown_flag(bq);

	mutex_lock(&bq->i2c_rw_lock);
	bq->shutdown_flag = 1;
	mutex_unlock(&bq->i2c_rw_lock);

	bq_info("bq fuel gauge driver shutdown!\n");
}

static int bq_fg_suspend(struct device *dev)
{
	struct bq_fg_chip *bq = dev_get_drvdata(dev);

	if (bq) {
		bq_info("suspend\n");
		bq->suspended = 1;
	}

	return 0;
}

static int bq_fg_resume(struct device *dev)
{
	struct bq_fg_chip *bq = dev_get_drvdata(dev);

	if (bq) {
		bq_info("resume\n");
		bq->suspended = 0;
	}

	return 0;
}

static const struct dev_pm_ops bq_fg_pm_ops = {
	.suspend = bq_fg_suspend,
	.resume = bq_fg_resume,
};

static const struct i2c_device_id bq_fg_id[] = {
	{ "bq27z561_master", 0 },
	{ "bq27z561_slave", 1 },
	{ "bq28z610", 2 },
	{ }
};
MODULE_DEVICE_TABLE(i2c, bq_fg_id);

static const struct of_device_id bq_fg_match_table[] = {
	{ .compatible = "ti,bq27z561_master" },
	{ .compatible = "ti,bq27z561_slave" },
	{ .compatible = "ti,bq28z610" },
	{ }
};
MODULE_DEVICE_TABLE(of, bq_fg_match_table);

static struct i2c_driver bq_fg_driver = {
	.driver = {
		.name = "bq27z561",
		.of_match_table = bq_fg_match_table,
		.pm = &bq_fg_pm_ops,
	},
	.id_table = bq_fg_id,
	.probe = bq_fg_probe,
	.remove = bq_fg_remove,
	.shutdown = bq_fg_shutdown,
};
module_i2c_driver(bq_fg_driver);

MODULE_DESCRIPTION("TI BQ27Z561 Driver");
MODULE_AUTHOR("Texas Instruments");
MODULE_LICENSE("GPL v2");
