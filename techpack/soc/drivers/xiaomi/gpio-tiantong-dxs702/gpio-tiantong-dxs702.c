// SPDX-License-Identifier: GPL-2.0-only
/*
 * Power, reset and SIM routing control for the Tiantong satellite modem.
 * The satellite radio service drives the power sequences through the
 * ntn_chip character device and the sysfs files of the platform device.
 */

#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/interrupt.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeirq.h>
#include <linux/regulator/consumer.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

enum tt_gpio {
	TT_AP_SLEEP_BP,
	TT_BP_SLEEP_AP,
	TT_AP_STATUS_BP,
	TT_BP_STATUS_AP,
	TT_BBIC_RST,
	TT_PMIC_RST,
	TT_PMIC_IRQ,
	TT_SHIFTER_EN,
	TT_BOOT_MODE1,
	TT_LS_BOOT_SEL,
	TT_SAT_RXFEM_C0,
	TT_XW_SAFEIC_EN,
	TT_VDDIO_1P8_EN,
	TT_UIM_LS_TT_EN,
	TT_UIM1_LS_EN,
	TT_UIM2_LS_EN,
	TT_VDD_SIM1_QC_EN,
	TT_VDD_SIM1_TT_EN,
	TT_VDD_SIM2_QC_EN,
	TT_VDD_SIM2_TT_EN,
	TT_SIM_SWITCH1_EN,
	TT_SIM_SWITCH2_EN,
	TT_BD_SEL,
	TT_TTPRX_LNA_LDO_EN,
	TT_GPIO_MAX,
};

enum tt_reg {
	TT_LDO1_VDD_CORE_0P8,
	TT_LDO2_RF_AVDD_1P3,
	TT_LDO3_VDD_SIM_1P8,
	TT_LDO4_LNA_2P8,
	TT_LDO5_VDD_IO_1P8,
	TT_LDO6_VCC_FLASH_1P8,
	TT_LDO7_RF_1P8,
	TT_DCDC_PAVCC_4P6,
	/* Same supply as TT_LDO3_VDD_SIM_1P8, set to 3.0 V. */
	TT_LDO3_VDD_SIM_3P0,
	TT_REG_MAX,
};

enum tt_state {
	TT_STATE_OFF,
	TT_STATE_ON,
	TT_STATE_FLASH,
};

#define TT_IOC_MAGIC			'M'
#define TT_IOC_POWER_ON			_IOWR(TT_IOC_MAGIC, 0, struct tt_power_data)
#define TT_IOC_POWER_OFF		_IOWR(TT_IOC_MAGIC, 1, int)
#define TT_IOC_GET_STATE		_IOWR(TT_IOC_MAGIC, 2, int)
#define TT_IOC_SIM_VOLTAGE		_IOWR(TT_IOC_MAGIC, 3, int)
#define TT_IOC_POWER_FLASH		_IOWR(TT_IOC_MAGIC, 4, int)
#define TT_IOC_BOOT_MODE1		_IOW(TT_IOC_MAGIC, 5, int)
#define TT_IOC_BBIC_RST			_IOW(TT_IOC_MAGIC, 6, int)
#define TT_IOC_AP_SLEEP_BP		_IOW(TT_IOC_MAGIC, 7, int)
#define TT_IOC_VDD_IO_1P8		_IOW(TT_IOC_MAGIC, 8, int)
#define TT_IOC_VDDIO_1P8_EN		_IOW(TT_IOC_MAGIC, 9, int)
#define TT_IOC_GET_CHIP_TYPE		_IOWR(TT_IOC_MAGIC, 10, int)
#define TT_IOC_SET_GPIO			_IOWR(TT_IOC_MAGIC, 11, struct tt_gpio_data)
#define TT_IOC_GET_GPIO			_IOWR(TT_IOC_MAGIC, 12, struct tt_gpio_data)
#define TT_IOC_POWER_ON_BBIC		_IOWR(TT_IOC_MAGIC, 13, struct tt_power_data)
#define TT_IOC_POWER_ON_SIM_RFFE	_IOWR(TT_IOC_MAGIC, 14, struct tt_power_data)
#define TT_IOC_POWER_OFF_BBIC		_IOWR(TT_IOC_MAGIC, 15, int)
#define TT_IOC_POWER_OFF_SIM_RFFE	_IOWR(TT_IOC_MAGIC, 16, int)

#define TT_CHIP_TYPE			4
#define TT_DEFAULT_DEBOUNCE_MS		5

struct tt_power_data {
	u32 sub;	/* SIM slot routed to the modem, 1 or 2 */
	u32 band;
};

struct tt_gpio_data {
	u32 type;
	u8 value;
} __packed;

struct tt_gpio_info {
	int irq;
	int gpio;
	int value;
};

struct tiantong_data {
	struct device *dev;
	u32 debounce_ms;
	int irq;
	struct mutex lock;
	struct delayed_work debounce_work;
	struct tt_gpio_info *gpios;
	struct regulator *regs[TT_REG_MAX];
	dev_t devt;
	const struct class *class;
	struct device *chrdev;
	struct cdev cdev;
	struct fasync_struct *fasync;
	struct mutex ioctl_lock;
	int state;
	int chip_type;
};

static const char * const tiantong_gpio_names[TT_GPIO_MAX] = {
	"gpio-ap-sleep-bp",
	"gpio-bp-sleep-ap",
	"gpio-ap-status-bp",
	"gpio-bp-status-ap",
	"gpio-bbic-rst",
	"gpio-pmic-rst",
	"gpio-pmic-irq",
	"gpio-tt-shifter-en",
	"gpio-boot-mode1",
	"gpio-ls-boot-sel",
	"gpio-sat-rxfem-c0",
	"gpio-xw-safeic-en",
	"gpio-tt-vddio-1p8-en",
	"gpio-uim-ls-tt-en",
	"gpio-uim1-ls-en",
	"gpio-uim2-ls-en",
	"gpio-vdd-sim1-qc-en",
	"gpio-vdd-sim1-tt-en",
	"gpio-vdd-sim2-qc-en",
	"gpio-vdd-sim2-tt-en",
	"gpio-sim-switch1-en",
	"gpio-sim-switch2-en",
	"gpio-tt-bd-sel",
	"gpio-ttprx-lna-ldo-en",
};

static const char * const tiantong_regulator_names[TT_REG_MAX] = {
	"ttvddcore0p8",
	"ttrfavdd1p3",
	"ttvddsim1p8",
	"ttlna2p8",
	"ttvddio1p8",
	"ttvccflash1p8",
	"ttrf1p8",
	"ttdcdcpavcc4p6",
	"ttvddsim3p0",
};

/* Voltage set before enable, and the upper limit kept after disable. */
static const int reg_voltage[TT_REG_MAX][2] = {
	{  800000,  700000 },
	{ 1300000,  800000 },
	{ 1800000, 1500000 },
	{ 2800000, 1500000 },
	{ 1800000, 1500000 },
	{ 1800000, 1500000 },
	{ 1800000, 1500000 },
	{ 4600000, 4600000 },
	{ 3000000, 1500000 },
};

/* These two inputs stay requested for their interrupts. */
static bool tt_gpio_is_irq(unsigned int type)
{
	return type == TT_BP_SLEEP_AP || type == TT_PMIC_IRQ;
}

static int tiantong_gpio_set(struct tiantong_data *tt, unsigned int type,
			     bool value)
{
	int gpio = tt->gpios[type].gpio;
	int rc;

	mutex_lock(&tt->lock);
	if (gpio < 0) {
		rc = -1;
	} else if (gpio_request(gpio, tiantong_gpio_names[type])) {
		dev_err(tt->dev, "tiantong %s: fail request %s\n", __func__,
			tiantong_gpio_names[type]);
		rc = -EBUSY;
	} else {
		rc = gpiod_direction_output_raw(gpio_to_desc(gpio), value);
		if (rc)
			dev_err(tt->dev, "tiantong %s: fail output %s %d\n",
				__func__, tiantong_gpio_names[type], value);
		gpio_free(gpio);
	}
	mutex_unlock(&tt->lock);

	return rc;
}

static int tiantong_gpio_read(struct tiantong_data *tt, unsigned int type,
			      int *value)
{
	int gpio = tt->gpios[type].gpio;
	int rc = 0;

	*value = -1;
	mutex_lock(&tt->lock);
	if (gpio < 0)
		goto out;

	if (!tt_gpio_is_irq(type) &&
	    gpio_request(gpio, tiantong_gpio_names[type])) {
		dev_err(tt->dev, "tiantong %s: fail request %s\n", __func__,
			tiantong_gpio_names[type]);
		rc = -EBUSY;
		goto out;
	}

	*value = gpiod_get_raw_value(gpio_to_desc(gpio));
	if (!tt_gpio_is_irq(type))
		gpio_free(gpio);
out:
	mutex_unlock(&tt->lock);
	return rc;
}

static int tiantong_pwr_ctl(struct tiantong_data *tt, unsigned int type,
			    bool enable)
{
	struct regulator *reg = tt->regs[type];
	int rc = -1;

	mutex_lock(&tt->lock);
	if (!reg) {
		dev_info(tt->dev, "%s, type: %d, enable: %d, reg is NULL\n",
			 __func__, type, enable);
		goto out;
	}

	if (enable) {
		if (regulator_is_enabled(reg)) {
			dev_info(tt->dev, "tiantong %s already enabled\n",
				 tiantong_regulator_names[type]);
			goto out;
		}
		regulator_set_voltage(reg, reg_voltage[type][0],
				      reg_voltage[type][0]);
		rc = regulator_enable(reg);
		if (rc < 0)
			dev_info(tt->dev, "%s: Failed to enable power regulator %d\n",
				 __func__, type);
	} else {
		if (!regulator_is_enabled(reg)) {
			dev_info(tt->dev, "tiantong %s already disabled\n",
				 tiantong_regulator_names[type]);
			goto out;
		}
		rc = regulator_disable(reg);
		regulator_set_voltage(reg, 0, reg_voltage[type][1]);
		dev_info(tt->dev, "tiantong disable %s ret %d.\n",
			 tiantong_regulator_names[type], rc);
	}
out:
	mutex_unlock(&tt->lock);
	return rc;
}

static ssize_t tt_gpio_show(struct device *dev, unsigned int type, char *buf)
{
	struct tiantong_data *tt = dev_get_drvdata(dev);
	int value;

	tiantong_gpio_read(tt, type, &value);
	return sysfs_emit(buf, "%d\n", value);
}

static ssize_t tt_gpio_store(struct device *dev, unsigned int type,
			     const char *buf, size_t count)
{
	struct tiantong_data *tt = dev_get_drvdata(dev);

	if (buf[0] != '0' && buf[0] != '1') {
		dev_err(dev, "%s: invalid value %s\n", __func__, buf);
		return count;
	}

	tiantong_gpio_set(tt, type, buf[0] == '1');
	return count;
}

static ssize_t tt_reg_show(struct device *dev, unsigned int type, char *buf)
{
	struct tiantong_data *tt = dev_get_drvdata(dev);
	int uv = -1;

	mutex_lock(&tt->lock);
	if (tt->regs[type]) {
		uv = regulator_get_voltage(tt->regs[type]);
		if (uv < 0)
			dev_info(dev, "%s: Failed to get voltage for regulator %d, vol = %d\n",
				 __func__, type, uv);
	}
	mutex_unlock(&tt->lock);

	return sysfs_emit(buf, "%d\n", uv);
}

static ssize_t tt_reg_store(struct device *dev, unsigned int type,
			    const char *buf, size_t count)
{
	struct tiantong_data *tt = dev_get_drvdata(dev);

	tiantong_pwr_ctl(tt, type, buf[0] == '1');
	return count;
}

#define TT_GPIO_ATTR(_name, _type)					\
static ssize_t _name##_show(struct device *dev,				\
			    struct device_attribute *attr, char *buf)	\
{									\
	return tt_gpio_show(dev, _type, buf);				\
}									\
static ssize_t _name##_store(struct device *dev,			\
			     struct device_attribute *attr,		\
			     const char *buf, size_t count)		\
{									\
	return tt_gpio_store(dev, _type, buf, count);			\
}									\
static DEVICE_ATTR(_name, 0664, _name##_show, _name##_store)

#define TT_REG_ATTR(_name, _type)					\
static ssize_t _name##_show(struct device *dev,				\
			    struct device_attribute *attr, char *buf)	\
{									\
	return tt_reg_show(dev, _type, buf);				\
}									\
static ssize_t _name##_store(struct device *dev,			\
			     struct device_attribute *attr,		\
			     const char *buf, size_t count)		\
{									\
	return tt_reg_store(dev, _type, buf, count);			\
}									\
static DEVICE_ATTR(_name, 0664, _name##_show, _name##_store)

TT_GPIO_ATTR(ap_sleep_bp, TT_AP_SLEEP_BP);
TT_GPIO_ATTR(bp_sleep_ap, TT_BP_SLEEP_AP);
TT_GPIO_ATTR(ap_status_bp, TT_AP_STATUS_BP);
TT_GPIO_ATTR(bp_status_ap, TT_BP_STATUS_AP);
TT_GPIO_ATTR(bbic_rst, TT_BBIC_RST);
TT_GPIO_ATTR(pmic_rst, TT_PMIC_RST);
TT_GPIO_ATTR(pmic_irq, TT_PMIC_IRQ);
TT_GPIO_ATTR(tt_shifter_en, TT_SHIFTER_EN);
TT_GPIO_ATTR(boot_mode1, TT_BOOT_MODE1);
TT_GPIO_ATTR(ls_boot_sel, TT_LS_BOOT_SEL);
TT_GPIO_ATTR(sat_rxfem_c0, TT_SAT_RXFEM_C0);
TT_GPIO_ATTR(xw_safeic_en, TT_XW_SAFEIC_EN);
TT_GPIO_ATTR(tt_vddio_1p8_en, TT_VDDIO_1P8_EN);
TT_GPIO_ATTR(uim_ls_tt_en, TT_UIM_LS_TT_EN);
TT_GPIO_ATTR(uim1_ls_en, TT_UIM1_LS_EN);
TT_GPIO_ATTR(uim2_ls_en, TT_UIM2_LS_EN);
TT_GPIO_ATTR(vdd_sim1_qc_en, TT_VDD_SIM1_QC_EN);
TT_GPIO_ATTR(vdd_sim1_tt_en, TT_VDD_SIM1_TT_EN);
TT_GPIO_ATTR(vdd_sim2_qc_en, TT_VDD_SIM2_QC_EN);
TT_GPIO_ATTR(vdd_sim2_tt_en, TT_VDD_SIM2_TT_EN);
TT_GPIO_ATTR(sim_switch1_en, TT_SIM_SWITCH1_EN);
TT_GPIO_ATTR(sim_switch2_en, TT_SIM_SWITCH2_EN);
TT_GPIO_ATTR(tt_bd_sel, TT_BD_SEL);
TT_GPIO_ATTR(ttprx_lna_ldo_en, TT_TTPRX_LNA_LDO_EN);
TT_REG_ATTR(ldo1_vdd_core_0p8, TT_LDO1_VDD_CORE_0P8);
TT_REG_ATTR(ldo2_rf_avdd_1p3, TT_LDO2_RF_AVDD_1P3);
TT_REG_ATTR(ldo3_vdd_sim_1p8, TT_LDO3_VDD_SIM_1P8);
TT_REG_ATTR(ldo4_lna_2P8, TT_LDO4_LNA_2P8);
TT_REG_ATTR(ldo5_vdd_io_1p8, TT_LDO5_VDD_IO_1P8);
TT_REG_ATTR(ldo6_vcc_flash_1p8, TT_LDO6_VCC_FLASH_1P8);
TT_REG_ATTR(ldo7_rf_1p8, TT_LDO7_RF_1P8);
TT_REG_ATTR(dcdc_pavcc_4p6, TT_DCDC_PAVCC_4P6);
TT_REG_ATTR(ldo3_vdd_sim_3p0, TT_LDO3_VDD_SIM_3P0);

static struct attribute *tiantong_attrs[] = {
	&dev_attr_ap_sleep_bp.attr,
	&dev_attr_bp_sleep_ap.attr,
	&dev_attr_ap_status_bp.attr,
	&dev_attr_bp_status_ap.attr,
	&dev_attr_bbic_rst.attr,
	&dev_attr_pmic_rst.attr,
	&dev_attr_pmic_irq.attr,
	&dev_attr_tt_shifter_en.attr,
	&dev_attr_boot_mode1.attr,
	&dev_attr_ls_boot_sel.attr,
	&dev_attr_sat_rxfem_c0.attr,
	&dev_attr_xw_safeic_en.attr,
	&dev_attr_tt_vddio_1p8_en.attr,
	&dev_attr_uim_ls_tt_en.attr,
	&dev_attr_uim1_ls_en.attr,
	&dev_attr_uim2_ls_en.attr,
	&dev_attr_vdd_sim1_qc_en.attr,
	&dev_attr_vdd_sim1_tt_en.attr,
	&dev_attr_vdd_sim2_qc_en.attr,
	&dev_attr_vdd_sim2_tt_en.attr,
	&dev_attr_sim_switch1_en.attr,
	&dev_attr_sim_switch2_en.attr,
	&dev_attr_tt_bd_sel.attr,
	&dev_attr_ttprx_lna_ldo_en.attr,
	&dev_attr_ldo1_vdd_core_0p8.attr,
	&dev_attr_ldo2_rf_avdd_1p3.attr,
	&dev_attr_ldo3_vdd_sim_1p8.attr,
	&dev_attr_ldo4_lna_2P8.attr,
	&dev_attr_ldo5_vdd_io_1p8.attr,
	&dev_attr_ldo6_vcc_flash_1p8.attr,
	&dev_attr_ldo7_rf_1p8.attr,
	&dev_attr_dcdc_pavcc_4p6.attr,
	&dev_attr_ldo3_vdd_sim_3p0.attr,
	NULL,
};

static const struct attribute_group tiantong_attr_group = {
	.attrs = tiantong_attrs,
};

/* SIM slot sub (1 or 2) goes to the modem, the other slot stays on the AP. */
static void tiantong_route_sim(struct tiantong_data *tt, u32 sub)
{
	bool sim1 = sub == 1;

	tiantong_gpio_set(tt, TT_UIM1_LS_EN, 0);
	tiantong_gpio_set(tt, TT_UIM2_LS_EN, 0);
	tiantong_gpio_set(tt, TT_VDD_SIM1_QC_EN, 0);
	tiantong_gpio_set(tt, TT_VDD_SIM2_QC_EN, 0);
	msleep(1);
	tiantong_gpio_set(tt, TT_VDD_SIM1_TT_EN, sim1);
	tiantong_gpio_set(tt, TT_VDD_SIM2_TT_EN, !sim1);
	tiantong_gpio_set(tt, TT_SIM_SWITCH1_EN, sim1);
	tiantong_gpio_set(tt, TT_SIM_SWITCH2_EN, !sim1);
	tiantong_gpio_set(tt, TT_UIM_LS_TT_EN, 1);
}

/* Both SIM slots back to the AP. */
static void tiantong_release_sim(struct tiantong_data *tt)
{
	tiantong_gpio_set(tt, TT_SIM_SWITCH1_EN, 0);
	tiantong_gpio_set(tt, TT_SIM_SWITCH2_EN, 0);
	tiantong_gpio_set(tt, TT_UIM_LS_TT_EN, 0);
	tiantong_gpio_set(tt, TT_VDD_SIM1_TT_EN, 0);
	tiantong_gpio_set(tt, TT_VDD_SIM2_TT_EN, 0);
	msleep(1);
	tiantong_gpio_set(tt, TT_VDD_SIM1_QC_EN, 1);
	tiantong_gpio_set(tt, TT_VDD_SIM2_QC_EN, 1);
	tiantong_gpio_set(tt, TT_UIM1_LS_EN, 1);
	tiantong_gpio_set(tt, TT_UIM2_LS_EN, 1);
}

static void tiantong_bbic_supplies_on(struct tiantong_data *tt)
{
	tiantong_pwr_ctl(tt, TT_LDO5_VDD_IO_1P8, 1);
	tiantong_pwr_ctl(tt, TT_LDO6_VCC_FLASH_1P8, 1);
	tiantong_pwr_ctl(tt, TT_LDO7_RF_1P8, 1);
}

/* Releases the baseband reset; band 1 needs one second before XW_SAFEIC_EN. */
static void tiantong_bbic_start(struct tiantong_data *tt, u32 band)
{
	tiantong_gpio_set(tt, TT_SHIFTER_EN, 1);
	tiantong_gpio_set(tt, TT_BBIC_RST, 0);
	msleep(2);
	tiantong_gpio_set(tt, TT_BBIC_RST, 1);
	msleep(2);
	if (band == 1) {
		msleep(1000);
		tiantong_gpio_set(tt, TT_XW_SAFEIC_EN, 1);
	}
	tiantong_gpio_set(tt, TT_AP_SLEEP_BP, 0);
	tiantong_gpio_set(tt, TT_AP_STATUS_BP, 1);
}

static void tiantong_bbic_stop(struct tiantong_data *tt)
{
	tiantong_gpio_set(tt, TT_BBIC_RST, 0);
	tiantong_gpio_set(tt, TT_AP_STATUS_BP, 0);
	msleep(5);
	tiantong_pwr_ctl(tt, TT_LDO6_VCC_FLASH_1P8, 0);
	tiantong_pwr_ctl(tt, TT_LDO5_VDD_IO_1P8, 0);
	tiantong_pwr_ctl(tt, TT_LDO6_VCC_FLASH_1P8, 0);
	tiantong_pwr_ctl(tt, TT_LDO7_RF_1P8, 0);
}

static int tiantong_power_on(struct tiantong_data *tt, struct tt_power_data *pd)
{
	if (pd->sub < 1 || pd->sub > 2 || pd->band > 1)
		return -EINVAL;

	tiantong_route_sim(tt, pd->sub);
	tiantong_gpio_set(tt, TT_BOOT_MODE1, 1);
	tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, 1);
	msleep(5);
	tiantong_gpio_set(tt, TT_LS_BOOT_SEL, pd->band);
	tiantong_gpio_set(tt, TT_PMIC_RST, 1);
	tiantong_bbic_supplies_on(tt);
	tiantong_pwr_ctl(tt, TT_LDO3_VDD_SIM_1P8, 1);
	msleep(3);
	tiantong_pwr_ctl(tt, TT_LDO1_VDD_CORE_0P8, 1);
	tiantong_pwr_ctl(tt, TT_LDO2_RF_AVDD_1P3, 1);
	msleep(1);
	tiantong_pwr_ctl(tt, TT_LDO4_LNA_2P8, 1);
	tiantong_pwr_ctl(tt, TT_DCDC_PAVCC_4P6, 1);
	tiantong_gpio_set(tt, TT_BD_SEL, 0);
	tiantong_gpio_set(tt, TT_SAT_RXFEM_C0, 1);
	tiantong_bbic_start(tt, pd->band);
	tt->state = TT_STATE_ON;

	return 0;
}

static int tiantong_power_on_bbic(struct tiantong_data *tt,
				  struct tt_power_data *pd)
{
	if (pd->band > 1)
		return -EINVAL;

	tiantong_gpio_set(tt, TT_BOOT_MODE1, 1);
	tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, 1);
	msleep(5);
	tiantong_gpio_set(tt, TT_LS_BOOT_SEL, pd->band);
	tiantong_gpio_set(tt, TT_PMIC_RST, 1);
	tiantong_bbic_supplies_on(tt);
	msleep(3);
	tiantong_pwr_ctl(tt, TT_LDO1_VDD_CORE_0P8, 1);
	tiantong_pwr_ctl(tt, TT_LDO2_RF_AVDD_1P3, 1);
	msleep(1);
	tiantong_bbic_start(tt, pd->band);
	tt->state = TT_STATE_ON;

	return 0;
}

static int tiantong_power_on_sim_and_rffe(struct tiantong_data *tt,
					  struct tt_power_data *pd)
{
	if (pd->sub < 1 || pd->sub > 2)
		return -EINVAL;

	tiantong_route_sim(tt, pd->sub);
	tiantong_pwr_ctl(tt, TT_LDO3_VDD_SIM_1P8, 1);
	msleep(3);
	tiantong_pwr_ctl(tt, TT_LDO4_LNA_2P8, 1);
	tiantong_pwr_ctl(tt, TT_DCDC_PAVCC_4P6, 1);
	msleep(3);
	tiantong_gpio_set(tt, TT_BD_SEL, 0);
	tiantong_gpio_set(tt, TT_SAT_RXFEM_C0, 1);

	return 0;
}

/* Boots the modem into its download mode. */
static void tiantong_power_flash(struct tiantong_data *tt)
{
	tiantong_gpio_set(tt, TT_BOOT_MODE1, 0);
	tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, 1);
	msleep(5);
	tiantong_gpio_set(tt, TT_PMIC_RST, 1);
	tiantong_bbic_supplies_on(tt);
	msleep(2);
	tiantong_pwr_ctl(tt, TT_LDO1_VDD_CORE_0P8, 1);
	tiantong_pwr_ctl(tt, TT_LDO2_RF_AVDD_1P3, 1);
	msleep(2);
	tiantong_gpio_set(tt, TT_SHIFTER_EN, 1);
	tiantong_gpio_set(tt, TT_BBIC_RST, 0);
	msleep(5);
	tiantong_gpio_set(tt, TT_BBIC_RST, 1);
	msleep(1000);
	tiantong_gpio_set(tt, TT_AP_STATUS_BP, 1);
	tt->state = TT_STATE_FLASH;
}

static void tiantong_power_off_sim_and_rffe(struct tiantong_data *tt)
{
	tiantong_pwr_ctl(tt, TT_LDO3_VDD_SIM_1P8, 0);
	msleep(3);
	tiantong_pwr_ctl(tt, TT_LDO4_LNA_2P8, 0);
	tiantong_pwr_ctl(tt, TT_DCDC_PAVCC_4P6, 0);
	msleep(3);
	tiantong_gpio_set(tt, TT_SAT_RXFEM_C0, 0);
	tiantong_release_sim(tt);
}

static void tiantong_power_off_bbic(struct tiantong_data *tt)
{
	tiantong_bbic_stop(tt);
	msleep(2);
	tiantong_pwr_ctl(tt, TT_LDO1_VDD_CORE_0P8, 0);
	tiantong_pwr_ctl(tt, TT_LDO2_RF_AVDD_1P3, 0);
	msleep(2);
	tiantong_gpio_set(tt, TT_SHIFTER_EN, 0);
	tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, 0);
	tiantong_gpio_set(tt, TT_XW_SAFEIC_EN, 0);
	tt->state = TT_STATE_OFF;
}

static void tiantong_power_off(struct tiantong_data *tt)
{
	tiantong_bbic_stop(tt);
	tiantong_pwr_ctl(tt, TT_LDO3_VDD_SIM_1P8, 0);
	msleep(2);
	tiantong_pwr_ctl(tt, TT_LDO1_VDD_CORE_0P8, 0);
	tiantong_pwr_ctl(tt, TT_LDO2_RF_AVDD_1P3, 0);
	msleep(2);
	tiantong_pwr_ctl(tt, TT_LDO4_LNA_2P8, 0);
	tiantong_pwr_ctl(tt, TT_DCDC_PAVCC_4P6, 0);
	tiantong_gpio_set(tt, TT_SAT_RXFEM_C0, 0);
	tiantong_gpio_set(tt, TT_SHIFTER_EN, 0);
	tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, 0);
	tiantong_gpio_set(tt, TT_XW_SAFEIC_EN, 0);
	tiantong_release_sim(tt);
	tt->state = TT_STATE_OFF;
}

/* Slot 0 selects the 1.8 V SIM supply, slot 1 the 3.0 V one. */
static int tiantong_power_sim_voltage(struct tiantong_data *tt, u32 sel)
{
	if (sel > 1) {
		dev_err(tt->dev, "%s unsupport sim power %d\n", __func__, sel);
		return -EINVAL;
	}

	tiantong_pwr_ctl(tt, sel ? TT_LDO3_VDD_SIM_1P8 : TT_LDO3_VDD_SIM_3P0, 0);
	tiantong_pwr_ctl(tt, sel ? TT_LDO3_VDD_SIM_3P0 : TT_LDO3_VDD_SIM_1P8, 1);
	return 0;
}

static int tiantong_gpio_set_value(struct tiantong_data *tt,
				   struct tt_gpio_data *gd)
{
	if (gd->type >= TT_GPIO_MAX || gd->type == TT_BP_SLEEP_AP ||
	    gd->type == TT_BP_STATUS_AP || gd->type == TT_PMIC_IRQ) {
		dev_err(tt->dev, "%s gpio_data %d %d is invalid\n", __func__,
			gd->type, gd->value);
		return -EINVAL;
	}

	return tiantong_gpio_set(tt, gd->type, gd->value & 1);
}

static int tiantong_gpio_get_value(struct tiantong_data *tt,
				   struct tt_gpio_data *gd)
{
	int value, rc;

	if (gd->type >= TT_GPIO_MAX) {
		dev_err(tt->dev, "%s gpio_data %d is invalid\n", __func__,
			gd->type);
		return -EINVAL;
	}

	rc = tiantong_gpio_read(tt, gd->type, &value);
	gd->value = value > 0;
	return rc;
}

static long tiantong_dxs702_gpio_fops_ioctl(struct file *file,
					    unsigned int cmd, unsigned long arg)
{
	struct tiantong_data *tt = container_of(file_inode(file)->i_cdev,
						struct tiantong_data, cdev);
	void __user *uarg = (void __user *)arg;
	struct tt_power_data pd = {};
	struct tt_gpio_data gd = {};
	int val = 0;
	long rc = 0;

	mutex_lock(&tt->ioctl_lock);
	switch (cmd) {
	case TT_IOC_POWER_ON:
	case TT_IOC_POWER_ON_BBIC:
	case TT_IOC_POWER_ON_SIM_RFFE:
		if (copy_from_user(&pd, uarg, sizeof(pd))) {
			rc = -EINVAL;
			break;
		}
		if (cmd == TT_IOC_POWER_ON_SIM_RFFE) {
			rc = tt->state == TT_STATE_ON ?
			     tiantong_power_on_sim_and_rffe(tt, &pd) : -1;
		} else if (tt->state != TT_STATE_OFF) {
			rc = -EBUSY;
		} else if (cmd == TT_IOC_POWER_ON) {
			rc = tiantong_power_on(tt, &pd);
		} else {
			rc = tiantong_power_on_bbic(tt, &pd);
		}
		break;
	case TT_IOC_POWER_FLASH:
		if (tt->state != TT_STATE_OFF)
			rc = -EBUSY;
		else
			tiantong_power_flash(tt);
		break;
	case TT_IOC_POWER_OFF:
	case TT_IOC_POWER_OFF_BBIC:
		if (tt->state != TT_STATE_ON && tt->state != TT_STATE_FLASH)
			rc = -1;
		else if (cmd == TT_IOC_POWER_OFF)
			tiantong_power_off(tt);
		else
			tiantong_power_off_bbic(tt);
		break;
	case TT_IOC_POWER_OFF_SIM_RFFE:
		if (tt->state != TT_STATE_ON)
			rc = -1;
		else
			tiantong_power_off_sim_and_rffe(tt);
		break;
	case TT_IOC_SIM_VOLTAGE:
		if (copy_from_user(&val, uarg, sizeof(val)))
			rc = -EINVAL;
		else if (tt->state != TT_STATE_ON)
			rc = -1;
		else
			rc = tiantong_power_sim_voltage(tt, val);
		break;
	case TT_IOC_GET_STATE:
		if (copy_to_user(uarg, &tt->state, sizeof(tt->state)))
			rc = -EFAULT;
		break;
	case TT_IOC_GET_CHIP_TYPE:
		tt->chip_type = TT_CHIP_TYPE;
		if (copy_to_user(uarg, &tt->chip_type, sizeof(tt->chip_type)))
			rc = -EFAULT;
		break;
	case TT_IOC_SET_GPIO:
		if (copy_from_user(&gd, uarg, sizeof(gd)))
			rc = -EINVAL;
		else if (tt->state != TT_STATE_ON)
			rc = -1;
		else
			rc = tiantong_gpio_set_value(tt, &gd);
		break;
	case TT_IOC_GET_GPIO:
		if (copy_from_user(&gd, uarg, sizeof(gd)))
			rc = -EINVAL;
		else if (tiantong_gpio_get_value(tt, &gd))
			rc = -ENOTTY;
		else if (copy_to_user(uarg, &gd, sizeof(gd)))
			rc = -EFAULT;
		break;
	case TT_IOC_BOOT_MODE1:
	case TT_IOC_BBIC_RST:
	case TT_IOC_AP_SLEEP_BP:
	case TT_IOC_VDD_IO_1P8:
	case TT_IOC_VDDIO_1P8_EN:
		if (get_user(val, (int __user *)uarg))
			val = 0;
		if (cmd == TT_IOC_BOOT_MODE1)
			tiantong_gpio_set(tt, TT_BOOT_MODE1, val);
		else if (cmd == TT_IOC_BBIC_RST)
			tiantong_gpio_set(tt, TT_BBIC_RST, val);
		else if (cmd == TT_IOC_AP_SLEEP_BP)
			tiantong_gpio_set(tt, TT_AP_SLEEP_BP, val);
		else if (cmd == TT_IOC_VDD_IO_1P8)
			tiantong_pwr_ctl(tt, TT_LDO5_VDD_IO_1P8, val);
		else
			tiantong_gpio_set(tt, TT_VDDIO_1P8_EN, val);
		break;
	default:
		rc = -EINVAL;
		break;
	}
	mutex_unlock(&tt->ioctl_lock);

	return rc;
}

static int tiantong_dxs702_gpio_fops_open(struct inode *inode,
					  struct file *file)
{
	struct tiantong_data *tt = container_of(inode->i_cdev,
						struct tiantong_data, cdev);

	get_device(tt->chrdev);
	return 0;
}

static int tiantong_dxs702_gpio_fops_release(struct inode *inode,
					     struct file *file)
{
	struct tiantong_data *tt = container_of(inode->i_cdev,
						struct tiantong_data, cdev);

	put_device(tt->chrdev);
	return 0;
}

static int tiantong_fasync(int fd, struct file *file, int on)
{
	struct tiantong_data *tt = container_of(file_inode(file)->i_cdev,
						struct tiantong_data, cdev);

	return fasync_helper(fd, file, on, &tt->fasync);
}

static const struct file_operations tiantong_dxs702_gpio_fops = {
	.owner = THIS_MODULE,
	.open = tiantong_dxs702_gpio_fops_open,
	.release = tiantong_dxs702_gpio_fops_release,
	.unlocked_ioctl = tiantong_dxs702_gpio_fops_ioctl,
	.fasync = tiantong_fasync,
};

/*
 * Reports a modem sleep or PMIC line change to userspace once the line is
 * stable for the debounce time, then signals the ntn_chip readers.
 */
static void gpio_debounce_work(struct work_struct *work)
{
	struct tiantong_data *tt = container_of(to_delayed_work(work),
						struct tiantong_data,
						debounce_work);
	struct tt_gpio_info *bp = &tt->gpios[TT_BP_SLEEP_AP];
	struct tt_gpio_info *pmic = &tt->gpios[TT_PMIC_IRQ];
	char status[20] = {};
	char *envp[] = { status, NULL };
	int value;

	if (tt->irq == bp->irq) {
		value = gpiod_get_raw_value(gpio_to_desc(bp->gpio));
		if (value == bp->value) {
			snprintf(status, sizeof(status), "STATUS=%d", value);
			dev_info(tt->dev, "Update BP_SLEEP_AP status: %d\n", value);
			kobject_uevent_env(&tt->dev->kobj, KOBJ_CHANGE, envp);
		}
	} else if (tt->irq == pmic->irq) {
		value = gpiod_get_raw_value(gpio_to_desc(pmic->gpio));
		if (value == pmic->value) {
			snprintf(status, sizeof(status), "PMIC_STATUS=%d", value);
			dev_info(tt->dev, "Update PMIC_STATUS status: %d\n", value);
			kobject_uevent_env(&tt->dev->kobj, KOBJ_CHANGE, envp);
		}
	} else {
		dev_err(tt->dev, "unknow irq %d\n", tt->irq);
	}

	if (tt->fasync)
		kill_fasync(&tt->fasync, SIGUSR2, POLL_IN);
}

static irqreturn_t gpio_tiantong_threaded_irq_handler(int irq, void *data)
{
	struct tiantong_data *tt = data;
	struct tt_gpio_info *info;

	if (irq == tt->gpios[TT_BP_SLEEP_AP].irq)
		info = &tt->gpios[TT_BP_SLEEP_AP];
	else if (irq == tt->gpios[TT_PMIC_IRQ].irq)
		info = &tt->gpios[TT_PMIC_IRQ];
	else
		info = NULL;

	if (info)
		info->value = gpiod_get_raw_value(gpio_to_desc(info->gpio));
	else
		dev_err(tt->dev, "unknow irq [%d]\n", irq);

	tt->irq = irq;
	mod_delayed_work(system_wq, &tt->debounce_work,
			 msecs_to_jiffies(tt->debounce_ms));

	return IRQ_HANDLED;
}

static int tiantong_setup_irq(struct tiantong_data *tt, unsigned int type,
			      const char *name)
{
	struct tt_gpio_info *info = &tt->gpios[type];
	struct gpio_desc *desc = gpio_to_desc(info->gpio);
	int rc;

	gpiod_direction_input(desc);
	info->irq = gpiod_to_irq(desc);
	info->value = gpiod_get_raw_value(desc);

	rc = devm_request_threaded_irq(tt->dev, info->irq, NULL,
				       gpio_tiantong_threaded_irq_handler,
				       IRQF_TRIGGER_RISING | IRQF_TRIGGER_FALLING |
				       IRQF_ONESHOT, name, tt);
	if (rc < 0)
		dev_err(tt->dev, "Failed to request irq.\n");

	return rc;
}

/* Missing supplies leave every regulator unset, the GPIO controls still work. */
static void tiantong_request_regulators(struct tiantong_data *tt)
{
	int i;

	for (i = 0; i < TT_LDO3_VDD_SIM_3P0; i++) {
		tt->regs[i] = regulator_get(tt->dev, tiantong_regulator_names[i]);
		if (IS_ERR(tt->regs[i])) {
			dev_info(tt->dev, "%s: Failed to get power regulator %s\n",
				 __func__, tiantong_regulator_names[i]);
			tt->regs[i] = NULL;
			while (--i >= 0) {
				regulator_put(tt->regs[i]);
				tt->regs[i] = NULL;
			}
			return;
		}
	}
	tt->regs[TT_LDO3_VDD_SIM_3P0] = tt->regs[TT_LDO3_VDD_SIM_1P8];

	for (i = 0; i < TT_LDO3_VDD_SIM_3P0; i++) {
		if (regulator_is_enabled(tt->regs[i]))
			dev_info(tt->dev, "init tiantong disable %s ret %d.\n",
				 tiantong_regulator_names[i],
				 regulator_disable(tt->regs[i]));
	}
}

static void tiantong_reg_chrdev(struct tiantong_data *tt)
{
	const char *name = "ntn_chip";
	int rc;

	rc = alloc_chrdev_region(&tt->devt, 0, 1, name);
	if (rc < 0) {
		pr_err("%s alloc_chr_dev_region failed ret : %d\n", __func__, rc);
		return;
	}

	tt->class = class_create(name);
	if (IS_ERR(tt->class)) {
		pr_err("%s class create failed. ret : %ld\n", __func__,
		       PTR_ERR(tt->class));
		goto err_region;
	}

	tt->chrdev = device_create(tt->class, NULL, tt->devt, NULL, name);
	if (IS_ERR(tt->chrdev)) {
		pr_err("%s device create failed ret : %ld\n", __func__,
		       PTR_ERR(tt->chrdev));
		goto err_class;
	}

	cdev_init(&tt->cdev, &tiantong_dxs702_gpio_fops);
	rc = cdev_add(&tt->cdev, tt->devt, 1);
	if (rc) {
		pr_err("%s cdev add failed, ret : %d\n", __func__, rc);
		device_destroy(tt->class, tt->devt);
		goto err_class;
	}
	return;

err_class:
	class_destroy(tt->class);
err_region:
	unregister_chrdev_region(tt->devt, 1);
}

static int gpio_tiantong_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	struct tiantong_data *tt;
	int i, gpio, rc;

	tt = devm_kzalloc(dev, sizeof(*tt), GFP_KERNEL);
	if (!tt)
		return -ENOMEM;
	tt->gpios = devm_kcalloc(dev, TT_GPIO_MAX, sizeof(*tt->gpios),
				 GFP_KERNEL);
	if (!tt->gpios)
		return -ENOMEM;

	mutex_init(&tt->lock);
	mutex_init(&tt->ioctl_lock);
	tt->dev = dev;
	platform_set_drvdata(pdev, tt);

	/*
	 * Only the two interrupt inputs stay requested. The outputs are
	 * requested around each access, their level is kept after gpio_free().
	 */
	for (i = 0; i < TT_GPIO_MAX; i++) {
		tt->gpios[i].gpio = -ENOENT;
		gpio = of_get_named_gpio(np, tiantong_gpio_names[i], 0);
		if (gpio < 0) {
			dev_err(dev, "Failed to get gpio %s, error: %d.\n",
				tiantong_gpio_names[i], gpio);
			continue;
		}
		rc = gpio_request(gpio, tiantong_gpio_names[i]);
		if (rc) {
			dev_err(dev, "Request gpio failed %s, error: %d.\n",
				tiantong_gpio_names[i], rc);
			continue;
		}
		tt->gpios[i].gpio = gpio;

		if (i == TT_BP_SLEEP_AP) {
			if (!tiantong_setup_irq(tt, i, "gpio_tiantong"))
				dev_pm_set_wake_irq(dev, tt->gpios[i].irq);
		} else if (i == TT_PMIC_IRQ) {
			tiantong_setup_irq(tt, i, "gpio_tiantong_pmic");
		} else {
			gpio_free(gpio);
		}
	}

	tiantong_request_regulators(tt);

	rc = sysfs_create_group(&dev->kobj, &tiantong_attr_group);
	if (rc < 0) {
		dev_err(dev, "Failed to create sysfs node.\n");
		return -EINVAL;
	}

	if (of_property_read_u32(np, "debounce-time", &tt->debounce_ms)) {
		dev_info(dev, "Failed to get debounce-time, use default.\n");
		tt->debounce_ms = TT_DEFAULT_DEBOUNCE_MS;
	}

	device_set_wakeup_capable(dev, true);
	device_wakeup_enable(dev);
	INIT_DELAYED_WORK(&tt->debounce_work, gpio_debounce_work);

	tiantong_reg_chrdev(tt);

	return 0;
}

static void gpio_tiantong_remove(struct platform_device *pdev)
{
	struct tiantong_data *tt = platform_get_drvdata(pdev);

	sysfs_remove_group(&pdev->dev.kobj, &tiantong_attr_group);
	cancel_delayed_work_sync(&tt->debounce_work);
	dev_pm_clear_wake_irq(tt->dev);
}

static const struct of_device_id gpio_tiantong_dxs702_of_match[] = {
	{ .compatible = "mdm,gpio-tiantong-dxs702" },
	{ }
};

static struct platform_driver gpio_tiantong_dxs702_driver = {
	.driver = {
		.name = "gpio-tiantong-dxs702",
		.of_match_table = gpio_tiantong_dxs702_of_match,
	},
	.probe = gpio_tiantong_probe,
	.remove = gpio_tiantong_remove,
};
module_platform_driver(gpio_tiantong_dxs702_driver);

MODULE_DESCRIPTION("Driver for tiantong GPIO control");
MODULE_LICENSE("GPL");
