// SPDX-License-Identifier: GPL-2.0-only
/*
 * Southchip SC8581/SC8585 charge pump. Registers with the mca charge pump
 * class; the charging strategy drives it through the ops table.
 */

#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/pm_wakeup.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define SC8581_REG_BAT_OVP		0x01
#define SC8581_REG_IBAT_OCP		0x02
#define SC8581_REG_USB_OVP		0x03
#define SC8581_REG_WPC_OVP		0x04
#define SC8581_REG_BUS_OVP		0x05
#define SC8581_REG_BUS_OCP		0x06
#define SC8581_REG_BUS_UCP		0x07
#define SC8581_REG_PMID2OUT_OVP		0x08
#define SC8581_REG_PMID2OUT_UVP		0x09
#define SC8581_REG_CONVERTER_STAT	0x0a
#define SC8581_REG_CTRL1		0x0b
#define SC8581_REG_CTRL2		0x0c
#define SC8581_REG_TIMEOUT		0x0d
#define SC8581_REG_MODE			0x0e
#define SC8581_REG_OVPGATE_STAT		0x0f
#define SC8581_REG_INT_STAT		0x10
#define SC8581_REG_FLAG		0x13
#define SC8581_REG_ADC_CTRL		0x15
#define SC8581_REG_ADC_FN_DIS		0x16
#define SC8581_REG_ADC_BASE		0x17
#define SC8581_REG_TDIE_H		0x27
#define SC8581_REG_TDIE_L		0x28
#define SC8581_REG_RCP			0x40
#define SC8581_REG_FSW_CFG		0x42
#define SC8581_REG_BAT_OVP_ALM		0x6c
#define SC8581_REG_BUS_OCP_ALM		0x6d
#define SC8581_REG_DEVICE_ID		0x6e
#define SC8581_REG_KEY			0x76
#define SC8581_REG_VOUT2OUT_UVP		0x84

#define SC8581_CTRL1_CHG_EN		BIT(7)
#define SC8581_CTRL1_QB_EN		BIT(6)
#define SC8581_CTRL1_ACDRV_MANUAL	BIT(5)
#define SC8581_CTRL1_WPCGATE_EN		BIT(4)
#define SC8581_CTRL1_OVPGATE_EN		BIT(3)
#define SC8581_ADC_EN			BIT(7)
#define SC8581_MODE_MASK		0x07

#define SC8581_ID_SC8581		0x61
#define SC8581_ID_SC8571		0x81
#define SC8581_ID_SC8585		0x85

#define SC8581_DETECT_TRIES		5
#define SC8581_INIT_TRIES		5
#define SC8581_REVCHG_TRIES		10
#define SC8581_OVPGATE_TRIES		10
#define SC8581_KEY_TRIES		10
#define SC8581_REG_COUNT_MAX		66
#define SC8581_FSW_DEFAULT		600

#define cp_info(fmt, ...) \
	__mca_log_info("[cp_sc8581]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define cp_err(fmt, ...) \
	__mca_log_err("[cp_sc8581]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

/* mca event block notifier: charge pump events. */
#define MCA_EVENT_TYPE_CP		3
#define MCA_EVENT_USB_CONNECT		22
#define MCA_EVENT_USB_DISCONNECT	23
#define MCA_EVENT_CP_VUSB_OVP		24
#define MCA_EVENT_CP_VBAT_OVP		25
#define MCA_EVENT_CP_VBUS_OVP		26
#define MCA_EVENT_CP_VWPC_OVP		27
#define MCA_EVENT_CP_PMID2OUT_OVP	28
#define MCA_EVENT_CP_PMID2OUT_UVP	29
#define MCA_EVENT_CP_IBAT_OCP		30
#define MCA_EVENT_CP_IBUS_OCP		31
#define MCA_EVENT_CP_IBUS_UCP		32
#define MCA_EVENT_CP_CBOOT_FAIL		33
#define MCA_EVENT_CP_VOUT_UVLO		34
#define MCA_EVENT_CP_POR		35
#define MCA_EVENT_CP_TSHUT		36

#define MCA_CHARGE_LOG_CP		5

enum sc8581_vendor {
	SC8581_VENDOR_SC8581 = 2,
	SC8581_VENDOR_SC8571,
	SC8581_VENDOR_SC8585,
};

enum sc8581_adc_channel {
	ADC_IBUS,
	ADC_VBUS,
	ADC_VUSB,
	ADC_VWPC,
	ADC_VOUT,
	ADC_VBAT,
	ADC_IBAT,
	ADC_TSBAT,
	ADC_TDIE,
};

enum sc8581_int_type {
	CP_INT_VBUS_PRESENT_FALL,
	CP_INT_VBUS_PRESENT_RISE,
	CP_INT_VOUT_OK,
	CP_INT_VWPC_PRESENT,
	CP_INT_VUSB_PRESENT,
	CP_INT_VBUS_PRESENT,
};

enum cp_debugfs_attr {
	CP_DEBUGFS_ADDRESS,
	CP_DEBUGFS_COUNT,
	CP_DEBUGFS_DATA,
};

/* show() and store() take a struct mca_debugfs_attr_data *. */
struct mca_debugfs_attr_info {
	const char *name;
	u16 mode;
	int attr_id;
	ssize_t (*show)(void *data, char *buf);
	ssize_t (*store)(void *data, const char *buf, size_t count);
};

struct mca_debugfs_attr_data {
	const struct mca_debugfs_attr_info *attr;
	void *private;
};

struct platform_class_cp_ops {
	int (*cp_set_enable)(bool en, void *data);
	int (*cp_get_enabled)(bool *en, void *data);
	int (*cp_set_present)(bool present, void *data);
	int (*cp_get_present)(bool *present, void *data);
	int (*cp_get_vbus_present)(bool *present, void *data);
	int (*cp_get_battery_voltage)(u32 *val, void *data);
	int (*cp_get_battery_current)(u32 *val, void *data);
	int (*cp_get_battery_temperature)(u32 *val, void *data);
	int (*cp_get_battery_present)(bool *present, void *data);
	int (*cp_get_bus_voltage)(u32 *val, void *data);
	int (*cp_get_bus_current)(u32 *val, void *data);
	int (*cp_get_bus_temperature)(int *val, void *data);
	int (*cp_get_die_temperature)(int *val, void *data);
	int (*cp_get_alarm_status)(int *val, void *data);
	int (*cp_get_fault_status)(int *val, void *data);
	int (*cp_get_bus_error_status)(int *val, void *data);
	int (*cp_get_reg_status)(int *val, void *data);
	int (*cp_enable_wpcgate)(bool en, void *data);
	int (*cp_enable_ovpgate)(bool en, void *data);
	int (*cp_enable_ovpgate_with_check)(int type, bool en, void *data);
	int (*cp_get_ovpgate_status)(bool *en, void *data);
	int (*cp_get_usb_voltage)(u32 *val, void *data);
	int (*cp_set_mode)(int mode, void *data);
	int (*cp_get_mode)(int *mode, void *data);
	int (*cp_device_init)(int value, void *data);
	int (*cp_enable_adc)(bool en, void *data);
	int (*cp_get_bypass_support)(bool *support, void *data);
	int (*cp_dump_register)(void *data);
	int (*cp_get_chip_vendor)(int *vendor, void *data);
	int (*cp_enable_acdrv_manual)(bool en, void *data);
	int (*cp_set_adjustadble_timeout)(int value, void *data);
	int (*cp_get_int_stat)(int type, bool *stat, void *data);
	int (*cp_get_errorhl_stat)(int *stat, void *data);
	int (*cp_enable_busucp)(bool en, void *data);
	int (*cp_set_fsw)(int fsw, void *data);
	int (*cp_set_default_fsw)(void *data);
	int (*cp_get_fsw)(int *fsw, void *data);
	int (*cp_get_fsw_step)(int *step, void *data);
	int (*cp_get_tdie)(int *tdie, void *data);
	int (*cp_set_qb)(bool en, void *data);
	int (*cp_set_pmid2outuvp_th)(int mode, void *data);
	int (*cp_set_vout2out_uvp)(bool en, void *data);
	int (*cp_set_rcp)(bool en, void *data);
	int (*cp_set_revchg)(bool en, void *data);
	int (*cp_get_probe_ok)(void *data);
	int (*cp_set_manual_revchg_mode)(bool en, void *data);
	int (*cp_set_batovp_th)(int th, void *data);
	int (*cp_get_batovp_th)(int *th, void *data);
};

struct mca_log_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

extern __printf(1, 2) void __mca_log_info(const char *fmt, ...) __weak;
extern __printf(1, 2) void __mca_log_err(const char *fmt, ...) __weak;
extern int mca_parse_dts_u32(struct device_node *np, const char *name,
			     u32 *val, u32 default_val) __weak;
extern int mca_parse_dts_u32_array(struct device_node *np, const char *name,
				   u32 *val, int count) __weak;
extern int mca_debugfs_create_group(const char *name,
				    struct mca_debugfs_attr_info *attrs,
				    int num, void *private) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern int platform_class_cp_register_ops(int role,
					  struct platform_class_cp_ops *ops,
					  void *data) __weak;
extern int mca_log_charge_log_register(int type,
				       struct mca_log_charge_log_ops *ops,
				       void *data) __weak;

struct sc8581_device {
	struct i2c_client *client;
	struct device *dev;
	int bat_ovp_th;
	int bat_ovp_alarm_th;
	int wpc_ovp_th;
	int out_ovp_th;
	int pmid2_uvp_th[3];
	int pmid2_ovp_th;
	int bus_ovp_th[3];
	int usb_ovp_th[3];
	int bus_ocp_th[3];
	int ucp_fall_dg;
	int fsw_max;
	int fsw_min;
	int fsw_step;
	bool present;
	char log_tag[8];
	int ovp_idx;
	int work_mode;
	int chip_vendor;
	u32 ic_role;
	struct delayed_work irq_work;
	int irq_gpio;
	int irq;
	int nlpm_gpio;
	bool ovpgate_en;
	bool i2c_ready;
	bool shutdown;
	struct mutex i2c_rw_lock;
};

static int cp_reg_addr;
static int cp_reg_count;

/* Index of the bus/usb/ocp threshold set and MODE register value per mode. */
static const u8 sc8581_mode_idx[] = { 0, 1, 2, 2, 0, 1, 2, 2 };
static const u8 sc8581_mode_reg[] = { 0, 1, 2, 2, 4, 5, 6, 6 };

static const int sc8581_busovp_min[2][3] = {
	{ 14000, 7000, 3500 },
	{ 15000, 7500, 3750 },
};

static const int sc8581_busovp_max[3] = { 22000, 13300, 5500 };

/* Bus OVP code base and step per threshold set, by vendor SC8581/SC8571/SC8585. */
static const int sc8581_busovp_base[3][3] = {
	{ 14000, 14000, 15000 },
	{ 7000, 7000, 7500 },
	{ 3500, 3500, 3750 },
};

static const int sc8581_busovp_step[3][3] = {
	{ 200, 200, 800 },
	{ 100, 100, 400 },
	{ 50, 50, 200 },
};

static int cp_read_byte(struct sc8581_device *chip, u8 reg, u8 *data)
{
	int ret = 0;

	mutex_lock(&chip->i2c_rw_lock);
	if (!chip->shutdown) {
		ret = i2c_smbus_read_byte_data(chip->client, reg);
		if (ret < 0)
			cp_info("i2c read byte fail: can't read from reg 0x%02X, errcode=%d\n",
				reg, ret);
		else
			*data = ret;
	}
	mutex_unlock(&chip->i2c_rw_lock);

	return ret < 0 ? ret : 0;
}

static int cp_write_byte(struct sc8581_device *chip, u8 reg, u8 data)
{
	int ret = 0;

	mutex_lock(&chip->i2c_rw_lock);
	if (!chip->shutdown) {
		ret = i2c_smbus_write_byte_data(chip->client, reg, data);
		if (ret < 0)
			cp_info("i2c write byte fail: can't write to reg 0x%02X, errcode=%d\n",
				reg, ret);
	}
	mutex_unlock(&chip->i2c_rw_lock);

	return ret < 0 ? ret : 0;
}

static int cp_read_word(struct sc8581_device *chip, u8 reg, u16 *data)
{
	int ret = 0;

	mutex_lock(&chip->i2c_rw_lock);
	if (!chip->shutdown) {
		ret = i2c_smbus_read_word_data(chip->client, reg);
		if (ret < 0)
			cp_info("i2c read word fail: can't read from reg 0x%02X, errcode=%d\n",
				reg, ret);
		else
			*data = ret;
	}
	mutex_unlock(&chip->i2c_rw_lock);

	return ret < 0 ? ret : 0;
}

static void cp_update_bits(struct sc8581_device *chip, u8 reg, u8 mask, u8 val)
{
	u8 tmp = 0;

	cp_read_byte(chip, reg, &tmp);
	cp_write_byte(chip, reg, (tmp & ~mask) | (val & mask));
}

static int cp_read_i2c_block_data(struct sc8581_device *chip, u8 reg, u8 len,
				  u8 *buf)
{
	int ret;

	if (!chip || !buf) {
		cp_err("null pointer read\n");
		return -EINVAL;
	}

	mutex_lock(&chip->i2c_rw_lock);
	if (chip->shutdown) {
		ret = -1;
	} else {
		ret = i2c_smbus_read_i2c_block_data(chip->client, reg, len, buf);
		if (ret < 0)
			cp_err("I2C SMBus read failed, ret=%d\n", ret);
	}
	mutex_unlock(&chip->i2c_rw_lock);

	return ret;
}

static int sc8581_get_adc_data(struct sc8581_device *chip, int channel,
			       u32 *result)
{
	u8 ctrl = 0, fn_dis = 0;
	u16 raw = 0;
	u32 val;
	int ret;

	cp_read_byte(chip, SC8581_REG_ADC_CTRL, &ctrl);
	cp_read_byte(chip, SC8581_REG_ADC_FN_DIS, &fn_dis);
	ret = cp_read_word(chip, SC8581_REG_ADC_BASE + 2 * channel, &raw);
	if (ret) {
		cp_info("adc read error");
		return ret;
	}

	/* ADC words are big endian. */
	val = swab16(raw);
	switch (channel) {
	case ADC_IBUS:
		if (chip->chip_vendor == SC8581_VENDOR_SC8585)
			val = val * 1875 / 1000;
		else
			val = val * 15625 / 10000;
		break;
	case ADC_VBUS:
	case ADC_VUSB:
	case ADC_VWPC:
		val = val * 625 / 100;
		break;
	case ADC_VOUT:
	case ADC_VBAT:
		val = val * 125 / 100;
		break;
	case ADC_IBAT:
		val = val * 3125 / 1000;
		break;
	case ADC_TSBAT:
		val = val * 9766 / 100000;
		break;
	default:
		val >>= 1;
		break;
	}

	*result = (u16)val;
	cp_info("%s channel %d, REG_15: %d, REG_16: %d, adc: %x, result: %d\n",
		chip->log_tag, channel, ctrl, fn_dis, raw, (u16)val);

	return 0;
}

static int cp_get_adc_data(struct sc8581_device *chip, int channel, u32 *val)
{
	int ret;

	ret = sc8581_get_adc_data(chip, channel, val);
	if (ret)
		cp_info(" %s failed get ADC value\n", chip->log_tag);

	return ret;
}

static void sc8581_enable_ovpgate(struct sc8581_device *chip, bool en)
{
	u8 mask = en ? SC8581_CTRL1_OVPGATE_EN : 0;
	bool penable = true;
	u8 val = 0;
	int i;

	chip->ovpgate_en = en;
	if (!chip->i2c_ready)
		msleep(30);

	cp_update_bits(chip, SC8581_REG_CTRL1, SC8581_CTRL1_OVPGATE_EN, mask);
	for (i = 0; i < SC8581_OVPGATE_TRIES; i++) {
		if (!cp_read_byte(chip, SC8581_REG_CTRL1, &val)) {
			penable = val & SC8581_CTRL1_OVPGATE_EN;
			if (chip->ovpgate_en == penable)
				break;
		}
		cp_info("%s count %d, ovpgate_en %d, penable %d\n", chip->log_tag,
			i, chip->ovpgate_en, penable);
		cp_update_bits(chip, SC8581_REG_CTRL1, SC8581_CTRL1_OVPGATE_EN,
			       mask);
		usleep_range(10000, 10100);
	}

	cp_err("%s enable %d\n", chip->log_tag, en);
}

static void sc8581_set_pmid2outuvp_th(struct sc8581_device *chip, int mode)
{
	int th, val;

	if (mode == 4)
		th = chip->pmid2_uvp_th[0];
	else if (mode == 5)
		th = chip->pmid2_uvp_th[1];
	else
		th = chip->pmid2_uvp_th[2];
	th = max(th, 50);
	val = (th - 50) / 50;

	cp_update_bits(chip, SC8581_REG_PMID2OUT_UVP, 0x07, val);
	cp_info("cp set pmid2out uvp mode:%d, th:%d, val:0x%x\n", mode, th,
		(u8)val);
}

static void sc8581_set_busovp_th(struct sc8581_device *chip)
{
	int idx = chip->ovp_idx;
	int min, max, th, v, val;
	u8 mask;

	min = sc8581_busovp_min[chip->chip_vendor == SC8581_VENDOR_SC8585][idx];
	max = sc8581_busovp_max[idx];
	th = chip->bus_ovp_th[idx];
	cp_info("%s threshold= %d, min = %d, max =%d\n", chip->log_tag, th, min,
		max);
	th = clamp(th, min, max);

	if (chip->chip_vendor < SC8581_VENDOR_SC8581 ||
	    chip->chip_vendor > SC8581_VENDOR_SC8585) {
		cp_info("%s chip_vendor =%x no valid\n", chip->log_tag,
			chip->chip_vendor);
		return;
	}

	v = chip->chip_vendor - SC8581_VENDOR_SC8581;
	val = (th - sc8581_busovp_base[idx][v]) / sc8581_busovp_step[idx][v];
	mask = chip->chip_vendor == SC8581_VENDOR_SC8585 ? 0x3c : 0xfc;
	cp_info("%s bus_ovpth= %d, val = %d\n", chip->log_tag, th, (u8)val);
	cp_update_bits(chip, SC8581_REG_BUS_OVP, mask, val << 2);
}

static int sc8581_ovp_code(struct sc8581_device *chip, int th)
{
	int fixed = chip->chip_vendor == SC8581_VENDOR_SC8585 ? 7500 : 6500;

	if (th == fixed)
		return 15;

	return (th - 11000) / 1000;
}

static int sc8581_set_operation_mode(struct sc8581_device *chip,
				     unsigned int mode)
{
	bool sc8585 = chip->chip_vendor == SC8581_VENDOR_SC8585;
	int th, idx;

	if (mode >= ARRAY_SIZE(sc8581_mode_reg)) {
		cp_info("%s operation mode error%d\n", chip->log_tag, mode);
		return -1;
	}

	idx = sc8581_mode_idx[mode];
	chip->ovp_idx = idx;
	chip->work_mode = sc8581_mode_reg[mode];

	cp_update_bits(chip, SC8581_REG_BAT_OVP, 0x80, 0);
	if (!sc8585)
		cp_update_bits(chip, SC8581_REG_IBAT_OCP, 0x80, 0x80);
	cp_update_bits(chip, SC8581_REG_BUS_OCP, 0x80, 0);
	cp_update_bits(chip, SC8581_REG_BUS_UCP, 0x80, 0);
	cp_update_bits(chip, SC8581_REG_BUS_UCP, 0x02, 0);
	cp_update_bits(chip, SC8581_REG_BUS_UCP, 0x08, 0);
	cp_update_bits(chip, SC8581_REG_PMID2OUT_OVP, 0x80, 0);
	cp_update_bits(chip, SC8581_REG_PMID2OUT_UVP, 0x80, 0);
	cp_update_bits(chip, SC8581_REG_BAT_OVP_ALM, 0x80, 0);
	cp_update_bits(chip, SC8581_REG_BUS_OCP_ALM, 0x80, 0);

	th = max(chip->bat_ovp_th, 4450);
	cp_update_bits(chip, SC8581_REG_BAT_OVP, 0x1f, (th - 4450) / 25);
	if (!sc8585)
		cp_update_bits(chip, SC8581_REG_IBAT_OCP, 0x0f, 4);
	th = max(chip->bat_ovp_alarm_th, 4450);
	cp_update_bits(chip, SC8581_REG_BAT_OVP_ALM, 0x1f, (th - 4450) / 25);

	sc8581_set_busovp_th(chip);

	cp_update_bits(chip, SC8581_REG_USB_OVP, 0x0f,
		       sc8581_ovp_code(chip, chip->usb_ovp_th[idx]));

	th = chip->bus_ocp_th[idx];
	if (sc8585)
		th = (max(th, 2100) - 2100) / 150;
	else
		th = (max(th, 2500) - 2500) / 125;
	cp_update_bits(chip, SC8581_REG_BUS_OCP, 0x1f, th);

	cp_update_bits(chip, SC8581_REG_WPC_OVP, 0x0f,
		       sc8581_ovp_code(chip, chip->wpc_ovp_th));
	cp_update_bits(chip, SC8581_REG_BUS_OVP, 0x03,
		       (max(chip->out_ovp_th, 4800) - 4800) / 200);
	cp_update_bits(chip, SC8581_REG_PMID2OUT_OVP, 0x07,
		       (max(chip->pmid2_ovp_th, 200) - 200) / 100);
	sc8581_set_pmid2outuvp_th(chip, chip->work_mode);

	cp_info("%s set operation mode %d reg %d work_mode %d\n", chip->log_tag,
		mode, chip->work_mode, chip->ovp_idx);
	cp_update_bits(chip, SC8581_REG_MODE, SC8581_MODE_MASK, chip->work_mode);

	return 0;
}

static int sc8581_get_operation_mode(struct sc8581_device *chip, int *mode)
{
	u8 val = 0;
	int ret;

	ret = cp_read_byte(chip, SC8581_REG_MODE, &val);
	if (ret)
		cp_info("%s get operation mode fail\n", chip->log_tag);
	*mode = val & SC8581_MODE_MASK;

	return ret;
}

static void sc8581_set_fsw(struct sc8581_device *chip, int fsw)
{
	u8 mask = chip->chip_vendor == SC8581_VENDOR_SC8585 ? 0x78 : 0xf8;
	int val;

	fsw = clamp(fsw, chip->fsw_min, chip->fsw_max);
	val = (fsw - chip->fsw_min) / chip->fsw_step;
	cp_info("%s fsw: %d, val: %d\n", chip->log_tag, fsw, val);
	cp_update_bits(chip, SC8581_REG_CTRL2, mask, val << 3);
}

static void sc8581_enable_charge(struct sc8581_device *chip, bool en)
{
	cp_update_bits(chip, SC8581_REG_CTRL1, SC8581_CTRL1_CHG_EN,
		       en ? SC8581_CTRL1_CHG_EN : 0);
	cp_info("%s enable cp: %d\n", chip->log_tag, en);
}

static void sc8581_enable_qb(struct sc8581_device *chip, bool en)
{
	cp_update_bits(chip, SC8581_REG_CTRL1, SC8581_CTRL1_QB_EN,
		       en ? SC8581_CTRL1_QB_EN : 0);
	cp_info("%s enable qb: %d\n", chip->log_tag, en);
}

/* Registers above 0x80 are behind a key sequence written to 0x76. */
static void sc8581_set_key(struct sc8581_device *chip, bool enter)
{
	static const u8 key[] = { 0x44, 0x41, 0x47, 0x41, 0x4d, 0x41 };
	u8 val = 0;
	int i, j;

	for (i = 0; i < SC8581_KEY_TRIES; i++) {
		cp_read_byte(chip, SC8581_REG_KEY, &val);
		cp_info("%s register 0x76 = 0x%x\n", chip->log_tag, val);
		if ((val & 1) && enter) {
			cp_info("enter key mode\n");
			return;
		}
		if (!(val & 1) && !enter) {
			cp_info("exit key mode\n");
			return;
		}
		for (j = 0; j < ARRAY_SIZE(key); j++)
			cp_write_byte(chip, SC8581_REG_KEY, key[j]);
	}
}

static void sc8581_dump_important_regs(struct sc8581_device *chip)
{
	static int cp_cboot_short;
	u8 r[16] = { 0 };
	u8 bat_ovp = 0, ibat_ocp = 0, usb_ovp = 0, wpc_ovp = 0, bus_ocp = 0;
	u8 bus_ucp = 0, pmid2out_ovp = 0, pmid2out_uvp = 0, conv_stat = 0;
	u8 int_stat = 0, flag = 0;
	u32 tdie = 0;

	if (cp_read_i2c_block_data(chip, 0x00, 16, r) < 0) {
		cp_err("dump registers failed, base_addr: 0x%02X\n", 0x00);
	} else {
		bat_ovp = r[1];
		ibat_ocp = r[2];
		usb_ovp = r[3];
		wpc_ovp = r[4];
		bus_ocp = r[6];
		bus_ucp = r[7];
		pmid2out_ovp = r[8];
		pmid2out_uvp = r[9];
		conv_stat = r[10];
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X",
			chip->log_tag, 0, r[0], 1, r[1], 2, r[2], 3, r[3],
			4, r[4], 5, r[5], 6, r[6], 7, r[7]);
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X",
			chip->log_tag, 8, r[8], 9, r[9], 10, r[10], 11, r[11],
			12, r[12], 13, r[13], 14, r[14], 15, r[15]);
	}

	if (!!(r[SC8581_REG_CTRL1] & SC8581_CTRL1_OVPGATE_EN) != chip->ovpgate_en) {
		cp_info("set cp ovpgate not effective, repeat set ovpgate\n");
		sc8581_enable_ovpgate(chip, chip->ovpgate_en);
	}

	if (cp_read_i2c_block_data(chip, 0x10, 16, r) < 0) {
		cp_err("dump registers failed, base_addr: 0x%02X\n", 0x10);
	} else {
		int_stat = r[0];
		flag = r[3];
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X\n",
			chip->log_tag, 16, r[0], 17, r[1], 18, r[2], 19, r[3],
			20, r[4], 21, r[5], 22, r[6], 23, r[7]);
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X\n",
			chip->log_tag, 24, r[8], 25, r[9], 26, r[10], 27, r[11],
			28, r[12], 29, r[13], 30, r[14], 31, r[15]);
	}

	if (cp_read_i2c_block_data(chip, SC8581_REG_RCP, 4, r) < 0)
		cp_err("dump registers failed, base_addr: 0x%02X\n",
		       SC8581_REG_RCP);
	else
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X",
			chip->log_tag, 64, r[0], 65, r[1], 66, r[2], 67, r[3]);

	if (cp_read_i2c_block_data(chip, SC8581_REG_DEVICE_ID, 4, r) < 0)
		cp_err("dump registers failed, base_addr: 0x%02X\n",
		       SC8581_REG_DEVICE_ID);
	else
		cp_info("%s: [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X, [0x%02X]=0x%02X",
			chip->log_tag, 110, r[0], 111, r[1], 112, r[2],
			113, r[3]);

	/* Switching still active. */
	if (conv_stat & BIT(1))
		return;

	cp_info("%s cp switching stop, enter abnormal charging judge\n",
		chip->log_tag);

	if (!(int_stat & BIT(3))) {
		cp_info("VOUT UVLO\n");
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_VOUT_UVLO,
				       NULL);
	}
	if ((~int_stat & 0x3f) != 0)
		cp_info("%s VIN have problem\n", chip->log_tag);
	if (conv_stat & BIT(3))
		cp_info("%s VBUS_ERRORHI_STAT\n", chip->log_tag);
	if (conv_stat & BIT(4))
		cp_info("%sVBUS_ERRORLO_STAT\n", chip->log_tag);

	if (conv_stat & BIT(0)) {
		cp_info("%s CBOOT SHORT/OPEN 111\n", chip->log_tag);
		if (!cp_cboot_short) {
			cp_cboot_short = 1;
			mca_event_block_notify(MCA_EVENT_TYPE_CP,
					       MCA_EVENT_CP_CBOOT_FAIL,
					       &cp_cboot_short);
		}
	} else if (cp_cboot_short) {
		cp_info("%s CBOOT SHORT/OPEN 000\n", chip->log_tag);
		cp_cboot_short = 0;
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_CBOOT_FAIL,
				       &cp_cboot_short);
	}

	if (bat_ovp & BIT(5)) {
		cp_info("%s VBAT_OVP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_VBAT_OVP,
				       NULL);
	}
	if (chip->chip_vendor != SC8581_VENDOR_SC8585 && (ibat_ocp & BIT(4))) {
		cp_info("%s IBAT_OCP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_IBAT_OCP,
				       NULL);
	}
	if (usb_ovp & BIT(5)) {
		cp_info("%s VUSB_OVP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_VUSB_OVP,
				       NULL);
	}
	if (wpc_ovp & BIT(5)) {
		cp_info("%s VWPC_OVP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_VWPC_OVP,
				       NULL);
	}
	if (bus_ocp & BIT(5)) {
		cp_info("%s IBUS_OCP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_IBUS_OCP,
				       NULL);
	}
	if (bus_ucp & BIT(0)) {
		cp_info("%s IBUS_UCP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_IBUS_UCP,
				       NULL);
	}
	if (pmid2out_ovp & BIT(3)) {
		cp_info("%s PMID2OUT_OVP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP,
				       MCA_EVENT_CP_PMID2OUT_OVP, NULL);
	}
	if (pmid2out_uvp & BIT(3)) {
		cp_info("%s PMID2OUT_UVP\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP,
				       MCA_EVENT_CP_PMID2OUT_UVP, NULL);
	}
	if (conv_stat & BIT(7)) {
		cp_info("%s POR_FLAG\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_POR, NULL);
	}
	if (flag & BIT(6)) {
		cp_info("%s TSHUT\n", chip->log_tag);
		cp_get_adc_data(chip, ADC_TDIE, &tdie);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_TSHUT,
				       &tdie);
	}
	if (flag & BIT(1)) {
		cp_info("%s vbus ovp\n", chip->log_tag);
		mca_event_block_notify(MCA_EVENT_TYPE_CP, MCA_EVENT_CP_VBUS_OVP,
				       NULL);
	}
}

static int sc8581_init_int_src(struct sc8581_device *chip)
{
	u8 val = 0;
	int ret;

	/* The alarm mask registers are read back and rewritten unchanged. */
	ret = cp_read_byte(chip, SC8581_REG_BAT_OVP_ALM, &val);
	if (!ret)
		ret = cp_write_byte(chip, SC8581_REG_BAT_OVP_ALM, val);
	if (ret) {
		cp_info(" %s failed to set alarm mask:%d\n", chip->log_tag, ret);
		return ret;
	}

	val = 0;
	ret = cp_read_byte(chip, SC8581_REG_BUS_OCP_ALM, &val);
	if (!ret)
		ret = cp_write_byte(chip, SC8581_REG_BUS_OCP_ALM, val);
	if (ret)
		cp_info("%s failed to set alarm mask:%d\n", chip->log_tag, ret);

	return ret;
}

static int sc8581_init_device(struct sc8581_device *chip)
{
	bool sc8585;
	int ret = 0, i;
	u8 dg;

	cp_update_bits(chip, SC8581_REG_MODE, 0x08, 0x08);
	cp_update_bits(chip, SC8581_REG_MODE, 0x80, 0);

	for (i = 0; i < SC8581_INIT_TRIES; i++) {
		sc8585 = chip->chip_vendor == SC8581_VENDOR_SC8585;

		cp_update_bits(chip, SC8581_REG_CTRL1, 0x38, 0x38);
		cp_update_bits(chip, SC8581_REG_TIMEOUT, 0x38, 0x28);

		switch (chip->ucp_fall_dg) {
		case 8:
			dg = 0x00;
			break;
		case 4000:
			dg = 0x10;
			break;
		case 512000:
			dg = 0x30;
			break;
		default:
			dg = 0x20;
			break;
		}
		cp_update_bits(chip, SC8581_REG_BUS_UCP, 0x30, dg);

		if (!sc8585) {
			cp_update_bits(chip, 0x7c, 0x08, 0x08);
			cp_update_bits(chip, SC8581_REG_MODE, 0x10, 0);
			cp_update_bits(chip, 0x70, 0x08, 0);
		}
		cp_update_bits(chip, SC8581_REG_CTRL2, 0x03, 0x03);
		cp_update_bits(chip, SC8581_REG_USB_OVP, 0x80, 0);
		cp_update_bits(chip, SC8581_REG_ADC_CTRL, 0x40, 0);
		cp_update_bits(chip, SC8581_REG_ADC_CTRL, 0x01, 0);
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x80, 0);
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x40, 0);
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x20, 0);
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x10, 0);
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x08, 0);
		if (!sc8585) {
			cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x04, 0);
			cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x02, 0);
		}
		cp_update_bits(chip, SC8581_REG_ADC_FN_DIS, 0x01, 0);
		cp_update_bits(chip, SC8581_REG_ADC_CTRL, SC8581_ADC_EN, 0);

		ret |= sc8581_init_int_src(chip);
		ret |= sc8581_set_operation_mode(chip, 1);

		if (chip->chip_vendor == SC8581_VENDOR_SC8571) {
			cp_update_bits(chip, SC8581_REG_OVPGATE_STAT, 0x20, 0x20);
			cp_update_bits(chip, 0x7c, 0x01, 0x01);
		}
		if (chip->chip_vendor == SC8581_VENDOR_SC8585) {
			chip->fsw_max = 1080;
			chip->fsw_min = 180;
			chip->fsw_step = 60;
			cp_write_byte(chip, SC8581_REG_FSW_CFG, 0x82);
		} else {
			chip->fsw_max = 1075;
			chip->fsw_min = 300;
			chip->fsw_step = 25;
		}
		sc8581_set_fsw(chip, SC8581_FSW_DEFAULT);

		if (ret >= 0) {
			cp_err("%s success to init CP device\n", chip->log_tag);
			break;
		}
	}

	return ret;
}

static int ops_cp_enable_charge(bool en, void *data)
{
	sc8581_enable_charge(data, en);
	return 0;
}

static int ops_cp_get_charge_enable(bool *en, void *data)
{
	struct sc8581_device *chip = data;
	u8 val = 0;
	int ret;

	ret = cp_read_byte(chip, SC8581_REG_CTRL1, &val);
	if (ret)
		cp_err("%s failed get enable cp charge status ret =%d\n",
		       chip->log_tag, ret);
	*en = val & SC8581_CTRL1_CHG_EN;

	return 0;
}

static int ops_cp_get_present(bool *present, void *data)
{
	struct sc8581_device *chip = data;

	*present = chip->present;
	return 0;
}

static int ops_cp_get_vbatt(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_VBAT, val);
}

static int ops_cp_get_ibatt(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_IBAT, val);
}

static int ops_cp_get_battery_temperature(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_TSBAT, val);
}

static int ops_cp_get_battery_present(bool *present, void *data)
{
	u8 val = 0;
	int ret;

	ret = cp_read_byte(data, SC8581_REG_INT_STAT, &val);
	*present = val & BIT(3);

	return ret;
}

static int ops_cp_get_vbus(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_VBUS, val);
}

static int ops_cp_get_ibus(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_IBUS, val);
}

static int ops_cp_enable_wpcgate(bool en, void *data)
{
	cp_update_bits(data, SC8581_REG_CTRL1, SC8581_CTRL1_WPCGATE_EN,
		       en ? SC8581_CTRL1_WPCGATE_EN : 0);
	return 0;
}

static int ops_cp_enable_ovpgate(bool en, void *data)
{
	sc8581_enable_ovpgate(data, en);
	return 0;
}

/* Each caller type holds the gate off; it opens when no type holds it. */
static int ops_cp_enable_ovpgate_with_check(int type, bool en, void *data)
{
	static u32 ovp_type;
	static bool ovp_enable_flag = true;

	if (en) {
		ovp_type &= ~BIT(type);
		if (!ovp_type) {
			if (ovp_enable_flag)
				return 0;
			goto set;
		}
	} else {
		ovp_type |= BIT(type);
	}

	if (!ovp_enable_flag)
		return 0;
set:
	ovp_enable_flag = en;
	sc8581_enable_ovpgate(data, en);

	return 0;
}

static int ops_cp_get_ovpgate_status(bool *en, void *data)
{
	struct sc8581_device *chip = data;
	u8 val = 0;
	int ret;

	ret = cp_read_byte(chip, SC8581_REG_OVPGATE_STAT, &val);
	cp_info("%s ovpgate_status SC8581_REG_0F=0x%x\n", chip->log_tag, val);
	if (ret) {
		cp_info("%s get ovpgate status fail\n", chip->log_tag);
		cp_info("%s failed get cp ovpgate status\n", chip->log_tag);
	} else {
		*en = val & BIT(7);
	}

	return ret;
}

static int ops_cp_get_vusb(u32 *val, void *data)
{
	return cp_get_adc_data(data, ADC_VUSB, val);
}

static int ops_cp_set_mode(int mode, void *data)
{
	struct sc8581_device *chip = data;
	int ret;

	ret = sc8581_set_operation_mode(chip, mode);
	if (ret)
		cp_err("%s failed set cp charge mode\n", chip->log_tag);

	return ret;
}

static int ops_cp_get_mode(int *mode, void *data)
{
	struct sc8581_device *chip = data;

	if (sc8581_get_operation_mode(chip, mode))
		cp_err("%s failed to get div_mode\n", chip->log_tag);

	return 0;
}

static int ops_cp_device_init(int value, void *data)
{
	struct sc8581_device *chip = data;
	int ret;

	ret = sc8581_init_device(chip);
	if (ret)
		cp_err("%s failed init cp init device\n", chip->log_tag);

	return ret;
}

static int ops_cp_enable_adc(bool en, void *data)
{
	cp_update_bits(data, SC8581_REG_ADC_CTRL, SC8581_ADC_EN,
		       en ? SC8581_ADC_EN : 0);
	return 0;
}

static int ops_cp_get_bypass_support(bool *support, void *data)
{
	*support = true;
	cp_info("%s %d\n", __func__, 1);
	return 0;
}

static int ops_cp_dump_register(void *data)
{
	sc8581_dump_important_regs(data);
	return 0;
}

static int ops_cp_get_chip_vendor(int *vendor, void *data)
{
	struct sc8581_device *chip = data;

	*vendor = chip->chip_vendor;
	return 0;
}

static int ops_enable_acdrv_manual(bool en, void *data)
{
	cp_update_bits(data, SC8581_REG_CTRL1, SC8581_CTRL1_ACDRV_MANUAL,
		       en ? SC8581_CTRL1_ACDRV_MANUAL : 0);
	return 0;
}

static int ops_cp_set_adjustadble_timeout(int value, void *data)
{
	cp_update_bits(data, SC8581_REG_TIMEOUT, 0xff, value);
	return 0;
}

static int ops_cp_get_int_stat(int type, bool *stat, void *data)
{
	static const u8 bits[] = {
		[CP_INT_VBUS_PRESENT_FALL] = BIT(5),
		[CP_INT_VBUS_PRESENT_RISE] = BIT(4),
		[CP_INT_VOUT_OK] = BIT(3),
		[CP_INT_VWPC_PRESENT] = BIT(2),
		[CP_INT_VUSB_PRESENT] = BIT(1),
		[CP_INT_VBUS_PRESENT] = BIT(0),
	};
	u8 val = 0;
	int ret;

	ret = cp_read_byte(data, SC8581_REG_INT_STAT, &val);
	*stat = type >= 0 && type < ARRAY_SIZE(bits) && (val & bits[type]);
	if (ret)
		cp_info("failed get int stat %d\n", type);

	return ret;
}

static int ops_cp_get_errorhl_stat(int *stat, void *data)
{
	struct sc8581_device *chip = data;
	u8 val = 0;

	if (cp_read_byte(chip, SC8581_REG_CONVERTER_STAT, &val))
		cp_err("%s get pmid error stat fail\n", chip->log_tag);

	if (val & BIT(4))
		*stat = 1;
	else if (val & BIT(3))
		*stat = 2;
	else
		*stat = 0;
	cp_info("%s val: 0x%02x, stat: %d", chip->log_tag, val, *stat);

	return 0;
}

static int ops_cp_enable_busucp(bool en, void *data)
{
	cp_update_bits(data, SC8581_REG_BUS_UCP, 0x80, en ? 0 : 0x80);
	cp_update_bits(data, SC8581_REG_BUS_UCP, 0x02, en ? 0 : 0x02);
	cp_update_bits(data, SC8581_REG_BUS_UCP, 0x08, en ? 0 : 0x08);
	return 0;
}

static int ops_cp_set_fsw(int fsw, void *data)
{
	sc8581_set_fsw(data, fsw);
	return 0;
}

static int ops_cp_set_default_fsw(void *data)
{
	sc8581_set_fsw(data, SC8581_FSW_DEFAULT);
	return 0;
}

static int ops_cp_get_fsw(int *fsw, void *data)
{
	struct sc8581_device *chip = data;
	u8 val = 0;
	int ret, code;

	ret = cp_read_byte(chip, SC8581_REG_CTRL2, &val);
	if (chip->chip_vendor == SC8581_VENDOR_SC8585)
		code = (val >> 3) & 0x0f;
	else
		code = val >> 3;
	*fsw = chip->fsw_min + chip->fsw_step * code;
	cp_info("%s byte: %02x, val: %d, fsw: %d\n", chip->log_tag, val, code,
		*fsw);

	return ret;
}

static int ops_cp_get_fsw_step(int *step, void *data)
{
	struct sc8581_device *chip = data;

	*step = chip ? chip->fsw_step : SC8581_FSW_DEFAULT;
	return 0;
}

static int ops_cp_get_tdie(int *tdie, void *data)
{
	struct sc8581_device *chip = data;
	u8 h = 0, l = 0;
	int ret;

	*tdie = 0;
	if (chip->chip_vendor == SC8581_VENDOR_SC8585) {
		ret = cp_read_byte(chip, SC8581_REG_TDIE_H, &h);
		ret |= cp_read_byte(chip, SC8581_REG_TDIE_L, &l);
		if (ret) {
			cp_err("read tdie adc failed, ret=%d\n", ret);
			return 0;
		}
	}

	*tdie = 5 * l;
	cp_info("%s byte_h: %02x, byte_l: %02x, val: %d, tdie: %d\n",
		chip->log_tag, h, l, l, *tdie);

	return 0;
}

static int ops_cp_enable_qb(bool en, void *data)
{
	sc8581_enable_qb(data, en);
	return 0;
}

static int ops_cp_set_pmid2outuvp_th(int mode, void *data)
{
	sc8581_set_pmid2outuvp_th(data, mode);
	return 0;
}

static int ops_cp_set_vout2out_uvp(bool en, void *data)
{
	struct sc8581_device *chip = data;

	sc8581_set_key(chip, true);
	cp_write_byte(chip, SC8581_REG_VOUT2OUT_UVP, en ? 3 : 0);
	sc8581_set_key(chip, false);
	cp_info("cp set vout2out uvp high: %d\n", en);

	return 0;
}

static int ops_cp_set_rcp(bool en, void *data)
{
	struct sc8581_device *chip = data;

	cp_update_bits(chip, SC8581_REG_RCP, 0x80, en ? 0x80 : 0);
	cp_info("%s disable rcp: %d\n", chip->log_tag, en ? 0x80 : 0);

	return 0;
}

static bool sc8581_get_ovpgate_enable(struct sc8581_device *chip)
{
	u8 val = 0;
	int ret;

	ret = cp_read_byte(chip, SC8581_REG_CTRL1, &val);
	cp_info("%s ovpgate_status SC8581_REG_0B=0x%x\n", chip->log_tag, val);
	if (ret) {
		cp_info("%s get ovpgate enable fail\n", chip->log_tag);
		return false;
	}

	return val & SC8581_CTRL1_OVPGATE_EN;
}

static int ops_cp_set_revchg(bool en, void *data)
{
	struct sc8581_device *chip = data;
	bool status;
	u8 val;
	int i, mode;

	for (i = 0; i < SC8581_REVCHG_TRIES; i++) {
		if (en) {
			sc8581_set_operation_mode(chip, 5);
			sc8581_enable_ovpgate(chip, true);
			status = sc8581_get_ovpgate_enable(chip);
			sc8581_get_operation_mode(chip, &mode);
			cp_info("cp mode: %d, ovpgate_enable status: %d", mode,
				status);
			if (mode == 5 && status)
				return 0;
		} else {
			sc8581_enable_charge(chip, false);
			sc8581_enable_qb(chip, false);
			sc8581_set_operation_mode(chip, 1);
			sc8581_get_operation_mode(chip, &mode);
			val = 0;
			cp_read_byte(chip, SC8581_REG_CTRL1, &val);
			status = val & SC8581_CTRL1_CHG_EN;
			cp_info("cp mode: %d, charging_enable: %d", mode, status);
			if (mode == 1 && !status)
				return 0;
		}

		cp_info("%s failed set revchg, retry: %d\n", chip->log_tag, i);
		msleep(20);
	}

	return -1;
}

static int ops_cp_set_batovp_th(int th, void *data)
{
	struct sc8581_device *chip = data;

	if (th <= 0)
		th = chip->bat_ovp_th;
	th = max(th, 4450);
	cp_update_bits(chip, SC8581_REG_BAT_OVP, 0x1f, (th - 4450) / 25);

	return 0;
}

static int ops_cp_get_batovp_th(int *th, void *data)
{
	struct sc8581_device *chip = data;
	u8 val = 0;

	if (cp_read_byte(chip, SC8581_REG_BAT_OVP, &val))
		cp_info("%s failed get cp batovp_th\n", chip->log_tag);
	*th = 25 * (val & 0x1f) + 4450;

	return 0;
}

static struct platform_class_cp_ops sc8581_chg_ops = {
	.cp_set_enable = ops_cp_enable_charge,
	.cp_get_enabled = ops_cp_get_charge_enable,
	.cp_get_present = ops_cp_get_present,
	.cp_get_battery_voltage = ops_cp_get_vbatt,
	.cp_get_battery_current = ops_cp_get_ibatt,
	.cp_get_battery_temperature = ops_cp_get_battery_temperature,
	.cp_get_battery_present = ops_cp_get_battery_present,
	.cp_get_bus_voltage = ops_cp_get_vbus,
	.cp_get_bus_current = ops_cp_get_ibus,
	.cp_enable_wpcgate = ops_cp_enable_wpcgate,
	.cp_enable_ovpgate = ops_cp_enable_ovpgate,
	.cp_enable_ovpgate_with_check = ops_cp_enable_ovpgate_with_check,
	.cp_get_ovpgate_status = ops_cp_get_ovpgate_status,
	.cp_get_usb_voltage = ops_cp_get_vusb,
	.cp_set_mode = ops_cp_set_mode,
	.cp_get_mode = ops_cp_get_mode,
	.cp_device_init = ops_cp_device_init,
	.cp_enable_adc = ops_cp_enable_adc,
	.cp_get_bypass_support = ops_cp_get_bypass_support,
	.cp_dump_register = ops_cp_dump_register,
	.cp_get_chip_vendor = ops_cp_get_chip_vendor,
	.cp_enable_acdrv_manual = ops_enable_acdrv_manual,
	.cp_set_adjustadble_timeout = ops_cp_set_adjustadble_timeout,
	.cp_get_int_stat = ops_cp_get_int_stat,
	.cp_get_errorhl_stat = ops_cp_get_errorhl_stat,
	.cp_enable_busucp = ops_cp_enable_busucp,
	.cp_set_fsw = ops_cp_set_fsw,
	.cp_set_default_fsw = ops_cp_set_default_fsw,
	.cp_get_fsw = ops_cp_get_fsw,
	.cp_get_fsw_step = ops_cp_get_fsw_step,
	.cp_get_tdie = ops_cp_get_tdie,
	.cp_set_qb = ops_cp_enable_qb,
	.cp_set_pmid2outuvp_th = ops_cp_set_pmid2outuvp_th,
	.cp_set_vout2out_uvp = ops_cp_set_vout2out_uvp,
	.cp_set_rcp = ops_cp_set_rcp,
	.cp_set_revchg = ops_cp_set_revchg,
	.cp_set_batovp_th = ops_cp_set_batovp_th,
	.cp_get_batovp_th = ops_cp_get_batovp_th,
};

static int sc8581_dump_log_head(void *data, char *buf, int size)
{
	struct sc8581_device *chip = data;

	if (!chip)
		return 0;

	if (chip->ic_role)
		return snprintf(buf, size,
				"cp_vusb1 cp_vbus1 cp_ibus1 cp_ibat1 cp_vbat1 cp_vout1 ");

	return snprintf(buf, size, "cp_vusb cp_vbus cp_ibus cp_ibat cp_vbat cp_vout ");
}

static int sc8581_dump_log_context(void *data, char *buf, int size)
{
	struct sc8581_device *chip = data;
	u32 vbus = 0, vusb = 0, ibus = 0, ibat = 0, vbat = 0, vout = 0;

	if (!chip)
		return snprintf(buf, size, "%-8d%-8d%-8d%-8d%-8d%-8d", -1, -1, -1,
				-1, -1, -1);

	cp_get_adc_data(chip, ADC_VBUS, &vbus);
	cp_get_adc_data(chip, ADC_VUSB, &vusb);
	cp_get_adc_data(chip, ADC_IBUS, &ibus);
	cp_get_adc_data(chip, ADC_IBAT, &ibat);
	cp_get_adc_data(chip, ADC_VBAT, &vbat);
	cp_get_adc_data(chip, ADC_VOUT, &vout);

	if (chip->ic_role)
		return snprintf(buf, size, "%-9u%-9u%-9u%-9u%-9u%-9u", vusb, vbus,
				ibus, ibat, vbat, vout);

	return snprintf(buf, size, "%-8u%-8u%-8u%-8u%-8u%-8u", vusb, vbus, ibus,
			ibat, vbat, vout);
}

static struct mca_log_charge_log_ops g_sc8581_log_ops = {
	.dump_log_head = sc8581_dump_log_head,
	.dump_log_context = sc8581_dump_log_context,
};

static ssize_t cp_debugfs_show(void *priv, char *buf)
{
	struct mca_debugfs_attr_data *data = priv;
	struct sc8581_device *chip = data->private;
	ssize_t len = 0;
	u8 val = 0;
	int i;

	if (!chip || !data->attr) {
		cp_err("null pointer show\n");
		return 0;
	}

	switch (data->attr->attr_id) {
	case CP_DEBUGFS_ADDRESS:
		return scnprintf(buf, PAGE_SIZE, "%02x\n", cp_reg_addr);
	case CP_DEBUGFS_COUNT:
		return scnprintf(buf, PAGE_SIZE, "%x\n", cp_reg_count);
	case CP_DEBUGFS_DATA:
		for (i = 0; i < cp_reg_count; i++) {
			cp_read_byte(chip, cp_reg_addr + i, &val);
			len += scnprintf(buf + len, PAGE_SIZE - len,
					 "%02x: %02x\n", cp_reg_addr + i, val);
		}
		return len;
	default:
		return 0;
	}
}

static ssize_t cp_debugfs_store(void *priv, const char *buf, size_t count)
{
	struct mca_debugfs_attr_data *data = priv;
	struct sc8581_device *chip = data->private;
	int val = 0;

	if (!chip || !data->attr) {
		cp_err("null pointer store\n");
		return count;
	}

	if (kstrtoint(buf, 16, &val))
		return -EINVAL;

	switch (data->attr->attr_id) {
	case CP_DEBUGFS_ADDRESS:
		cp_reg_addr = val;
		break;
	case CP_DEBUGFS_COUNT:
		if (val > SC8581_REG_COUNT_MAX)
			cp_reg_count = SC8581_REG_COUNT_MAX;
		else
			cp_reg_count = cp_reg_count > 0 ? val : 1;
		break;
	case CP_DEBUGFS_DATA:
		cp_write_byte(chip, cp_reg_addr, val);
		break;
	default:
		break;
	}

	return count;
}

static struct mca_debugfs_attr_info cp_debugfs_field_tbl[] = {
	{ "address", 0664, CP_DEBUGFS_ADDRESS, cp_debugfs_show, cp_debugfs_store },
	{ "count", 0664, CP_DEBUGFS_COUNT, cp_debugfs_show, cp_debugfs_store },
	{ "data", 0600, CP_DEBUGFS_DATA, cp_debugfs_show, cp_debugfs_store },
};

static void sc8581_irq_handler(struct work_struct *work)
{
	static bool last_usb_present;
	struct sc8581_device *chip = container_of(work, struct sc8581_device,
						  irq_work.work);
	bool present;
	u8 val = 0;

	present = !cp_read_byte(chip, SC8581_REG_INT_STAT, &val) && (val & 1);
	if (present != last_usb_present) {
		mca_event_block_notify(MCA_EVENT_TYPE_CP,
				       present ? MCA_EVENT_USB_CONNECT :
						 MCA_EVENT_USB_DISCONNECT,
				       NULL);
		last_usb_present = present;
	}

	cp_info("%s handler\n", chip->log_tag);
	if (chip->i2c_ready)
		sc8581_dump_important_regs(chip);
}

static irqreturn_t sc8581_int_isr(int irq, void *data)
{
	struct sc8581_device *chip = data;

	cp_info("%s %s\n", chip->log_tag, __func__);
	pm_wakeup_dev_event(chip->dev, 500, true);
	queue_delayed_work(system_wq, &chip->irq_work, 0);

	return IRQ_HANDLED;
}

static int sc8581_parse_dt(struct sc8581_device *chip)
{
	struct device_node *np = chip->dev->of_node;

	if (!np) {
		cp_err("device tree info missing\n");
		return -1;
	}

	mca_parse_dts_u32(np, "ic_role", &chip->ic_role, 0);
	strscpy(chip->log_tag, chip->ic_role == 1 ? "[1]" : "[0]",
		sizeof(chip->log_tag));

	chip->irq_gpio = of_get_named_gpio(np, "cp-int", 0);
	if (chip->irq_gpio < 0) {
		cp_err("%s failed to parse irq_gpio\n", chip->log_tag);
		return -1;
	}

	chip->nlpm_gpio = of_get_named_gpio(np, "cp-nlpm-gpio", 0);
	if (chip->nlpm_gpio < 0) {
		cp_err("%s failed to parse  sc858_nlpm_gpio\n", chip->log_tag);
		return -1;
	}

	mca_parse_dts_u32(np, "bat-ovp-threshold", &chip->bat_ovp_th, 4500);
	mca_parse_dts_u32(np, "bat-ovp-alarm-threshold",
			  &chip->bat_ovp_alarm_th, 4400);
	mca_parse_dts_u32_array(np, "bus-ovp-threshold", chip->bus_ovp_th, 3);
	cp_info("%s bus_ovp [%d,%d,%d]\n", chip->log_tag, chip->bus_ovp_th[0],
		chip->bus_ovp_th[1], chip->bus_ovp_th[2]);
	mca_parse_dts_u32_array(np, "usb-ovp-threshold", chip->usb_ovp_th, 3);
	cp_info("%s usb_ovp [%d,%d,%d]\n", chip->log_tag, chip->usb_ovp_th[0],
		chip->usb_ovp_th[1], chip->usb_ovp_th[2]);
	mca_parse_dts_u32_array(np, "bus-ocp-threshold", chip->bus_ocp_th, 3);
	cp_info("%s bus_ocp [%d,%d,%d]\n", chip->log_tag, chip->bus_ocp_th[0],
		chip->bus_ocp_th[1], chip->bus_ocp_th[2]);
	mca_parse_dts_u32(np, "wpc-ovp-threshold", &chip->wpc_ovp_th, 22000);
	mca_parse_dts_u32(np, "out-ovp-threshold", &chip->out_ovp_th, 5000);
	mca_parse_dts_u32_array(np, "pmid2-uvp-threshold", chip->pmid2_uvp_th,
				3);
	cp_info("%s pmid2-uvp [%d,%d,%d]\n", chip->log_tag,
		chip->pmid2_uvp_th[0], chip->pmid2_uvp_th[1],
		chip->pmid2_uvp_th[2]);
	mca_parse_dts_u32(np, "pmid2-ovp-threshold", &chip->pmid2_ovp_th, 600);
	mca_parse_dts_u32(np, "ucp-fall-dg", &chip->ucp_fall_dg, 4000);

	return 0;
}

static void sc8581_init_gpio(struct sc8581_device *chip)
{
	if (devm_gpio_request(chip->dev, chip->nlpm_gpio, dev_name(chip->dev))) {
		cp_info("%s unable to request nlpm gpio [%d]\n", chip->log_tag,
			chip->nlpm_gpio);
		return;
	}

	if (gpio_direction_output(chip->nlpm_gpio, 1))
		cp_info("%s unable to set direction for nlpm gpio[%d]\n",
			chip->log_tag, chip->nlpm_gpio);
	/* Power up time after leaving low power mode. */
	msleep(400);
}

static int cp_charge_detect_device(struct sc8581_device *chip)
{
	u8 id = 0;
	int ret, i;

	for (i = 0; i < SC8581_DETECT_TRIES; i++) {
		ret = cp_read_byte(chip, SC8581_REG_DEVICE_ID, &id);
		if (!ret)
			break;
		msleep(100);
		cp_info(" %s failed to read device id, retry count = %d\n",
			chip->log_tag, i + 1);
	}
	if (ret) {
		cp_info("%s failed to detect CP device. retry %d times\n",
			chip->log_tag, SC8581_DETECT_TRIES);
		return ret;
	}

	cp_info("%s sucess read device id = %x\n", chip->log_tag, id);
	switch (id) {
	case SC8581_ID_SC8581:
		chip->chip_vendor = SC8581_VENDOR_SC8581;
		break;
	case SC8581_ID_SC8571:
		chip->chip_vendor = SC8581_VENDOR_SC8571;
		break;
	case SC8581_ID_SC8585:
		chip->chip_vendor = SC8581_VENDOR_SC8585;
		break;
	default:
		cp_info("%s device_id is invalid\n", chip->log_tag);
		return -1;
	}

	return 0;
}

static int sc8581_register_irq(struct sc8581_device *chip)
{
	int ret;

	ret = devm_gpio_request(chip->dev, chip->irq_gpio, dev_name(chip->dev));
	if (ret < 0) {
		cp_info(" %s failed to master request gpio\n", chip->log_tag);
		return ret;
	}

	chip->irq = gpio_to_irq(chip->irq_gpio);
	if (chip->irq < 0) {
		cp_info("%s failed to master get gpio_irq\n", chip->log_tag);
		return chip->irq;
	}

	ret = devm_request_threaded_irq(chip->dev, chip->irq, sc8581_int_isr,
					NULL,
					IRQF_TRIGGER_FALLING | IRQF_ONESHOT |
					IRQF_COND_ONESHOT,
					dev_name(chip->dev), chip);
	if (ret < 0) {
		cp_info("%s failed to master request irq\n", chip->log_tag);
		return ret;
	}

	enable_irq_wake(chip->irq);

	return 0;
}

static int sc8581_probe(struct i2c_client *client)
{
	struct sc8581_device *chip;
	int ret;

	chip = devm_kzalloc(&client->dev, sizeof(*chip), GFP_KERNEL);
	if (!chip)
		return -ENOMEM;

	chip->client = client;
	chip->dev = &client->dev;
	i2c_set_clientdata(client, chip);
	mutex_init(&chip->i2c_rw_lock);

	if (sc8581_parse_dt(chip)) {
		cp_err(" %s failed to parse DTS\n", chip->log_tag);
		return -1;
	}

	if (!chip->ic_role)
		sc8581_init_gpio(chip);

	ret = cp_charge_detect_device(chip);
	if (ret) {
		cp_err("%s failed to detect device\n", chip->log_tag);
		return ret;
	}

	INIT_DELAYED_WORK(&chip->irq_work, sc8581_irq_handler);
	if (sc8581_register_irq(chip)) {
		cp_err("%s failed to int irq\n", chip->log_tag);
		return -1;
	}

	ret = sc8581_init_device(chip);
	if (ret) {
		cp_err("%s failed to init sc8581\n", chip->log_tag);
		return ret;
	}

	queue_delayed_work(system_wq, &chip->irq_work, 0);
	chip->ovpgate_en = true;
	chip->i2c_ready = true;
	cp_reg_addr = 0;
	chip->present = true;
	cp_reg_count = 1;

	mca_debugfs_create_group(chip->ic_role == 1 ? "sc85xx_01" : "sc85xx_00",
				 cp_debugfs_field_tbl,
				 ARRAY_SIZE(cp_debugfs_field_tbl), chip);
	platform_class_cp_register_ops(chip->ic_role, &sc8581_chg_ops, chip);
	mca_log_charge_log_register(MCA_CHARGE_LOG_CP, &g_sc8581_log_ops, chip);

	device_set_wakeup_capable(chip->dev, true);
	device_wakeup_enable(chip->dev);
	cp_err("%s probe success %d\n", chip->log_tag, 0);

	return 0;
}

static void sc8581_remove(struct i2c_client *client)
{
	struct sc8581_device *chip = i2c_get_clientdata(client);

	cp_update_bits(chip, SC8581_REG_ADC_CTRL, SC8581_ADC_EN, 0);
	cancel_delayed_work_sync(&chip->irq_work);
}

static void sc8581_shutdown(struct i2c_client *client)
{
	struct sc8581_device *chip = i2c_get_clientdata(client);

	cp_update_bits(chip, SC8581_REG_ADC_CTRL, SC8581_ADC_EN, 0);
	cp_update_bits(chip, SC8581_REG_MODE, 0x08, 0x08);

	mutex_lock(&chip->i2c_rw_lock);
	chip->shutdown = true;
	mutex_unlock(&chip->i2c_rw_lock);

	if (gpio_direction_output(chip->nlpm_gpio, 0))
		cp_err("%s unable to reset adc and nlpm fail\n", chip->log_tag);
	cp_info("%s sc8581 shutdown!\n", chip->log_tag);
}

static void sc8581_i2c_complete(struct device *dev)
{
	struct sc8581_device *chip = dev_get_drvdata(dev);

	if (!chip)
		return;

	chip->i2c_ready = true;
	cp_info("%s sc8581 i2c complete!\n", chip->log_tag);
}

static int sc8581_suspend(struct device *dev)
{
	struct sc8581_device *chip = dev_get_drvdata(dev);

	cp_info("%s sc8581 suspend!\n", chip->log_tag);
	cp_update_bits(chip, SC8581_REG_ADC_CTRL, SC8581_ADC_EN, 0);
	chip->i2c_ready = false;

	return 0;
}

static int sc8581_resume(struct device *dev)
{
	return 0;
}

static const struct dev_pm_ops sc8581_pm_ops = {
	.complete = sc8581_i2c_complete,
	.suspend = sc8581_suspend,
	.resume = sc8581_resume,
};

static const struct of_device_id sc8581_of_match[] = {
	{ .compatible = "sc8581" },
	{ .compatible = "sc8585_master" },
	{ .compatible = "sc8585_slave" },
	{ }
};
MODULE_DEVICE_TABLE(of, sc8581_of_match);

static struct i2c_driver sc8581_driver = {
	.driver = {
		.name = "sc8581_charger_pump",
		.of_match_table = sc8581_of_match,
		.pm = &sc8581_pm_ops,
	},
	.probe = sc8581_probe,
	.remove = sc8581_remove,
	.shutdown = sc8581_shutdown,
};
module_i2c_driver(sc8581_driver);

MODULE_DESCRIPTION("southchip SC8581 driver");
MODULE_LICENSE("GPL v2");
