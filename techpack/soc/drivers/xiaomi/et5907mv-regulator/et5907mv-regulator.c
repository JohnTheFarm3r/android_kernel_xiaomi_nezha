// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) "et5907mv: " fmt

#include <linux/cdev.h>
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/pinctrl/consumer.h>
#include <linux/regmap.h>
#include <linux/regulator/driver.h>
#include <linux/regulator/machine.h>
#include <linux/regulator/of_regulator.h>
#include <linux/slab.h>

#define ET5907MV_REG_PID	0x00
#define ET5907MV_REG_ENABLE	0x03
#define ET5907MV_REG_VSET(n)	(0x04 + (n))
#define ET5907MV_NUM_REGS	31
#define ET5907MV_I2C_ADDR	0x35
#define ET5907MV_MAX_DEVS	5
#define ET5907MV_PID_TRIES	4

/* LDO1 and LDO2 are low voltage rails, LDO3 to LDO7 high voltage rails. */
#define LV_MIN_UV		600000
#define LV_STEP_UV		6000
#define HV_MIN_UV		1200000
#define HV_STEP_UV		10000

struct et5907mv_ldo_data {
	int default_uv;
	int min_dropout_uv;
	int iout_ua;
};

/*
 * Per regulator name (l1 to l7): voltage reported for VSET 0, parent supply
 * headroom and output current.
 */
static const struct et5907mv_ldo_data reg_data[] = {
	{ 1200000, 80000, 800000 },
	{ 1200000, 80000, 800000 },
	{ 3400000, 85000, 300000 },
	{ 1800000, 85000, 300000 },
	{ 1800000, 85000, 300000 },
	{ 1800000, 85000, 300000 },
	{ 2800000, 85000, 300000 },
};

static const char * const ldo_names[] = {
	"et5907mv-regulator-l1",
	"et5907mv-regulator-l2",
	"et5907mv-regulator-l3",
	"et5907mv-regulator-l4",
	"et5907mv-regulator-l5",
	"et5907mv-regulator-l6",
	"et5907mv-regulator-l7",
};

struct et5907mv_ldo {
	struct device *dev;
	struct regmap *regmap;
	struct regulator_desc desc;
	struct regulator_dev *rdev;
	struct regulator *parent;
	struct device_node *of_node;
	u16 offset;
	int min_dropout_uv;
	int iout_ua;
	u32 index;
};

static const struct regmap_config et5907mv_regmap_config = {
	.reg_bits = 8,
	.val_bits = 8,
};

static const struct class *et5907mv_class;

static int et5907mv_write_voltage(struct et5907mv_ldo *ldo, int min_uv,
				  int max_uv)
{
	u8 vset;
	int rc;

	if (min_uv > max_uv) {
		pr_err("%s requested voltage above maximum limit\n",
		       ldo->desc.name);
		return -EINVAL;
	}

	if (ldo->offset < 2)
		vset = DIV_ROUND_UP(min_uv - LV_MIN_UV, LV_STEP_UV);
	else
		vset = DIV_ROUND_UP(min_uv - HV_MIN_UV, HV_STEP_UV);

	rc = regmap_bulk_write(ldo->regmap, ET5907MV_REG_VSET(ldo->offset),
			       &vset, 1);
	if (rc < 0)
		pr_err("%s failed to write voltage rc = %d\n", ldo->desc.name, rc);

	return rc;
}

static int et5907mv_regulator_set_voltage(struct regulator_dev *rdev,
					  int min_uv, int max_uv,
					  unsigned int *selector)
{
	struct et5907mv_ldo *ldo = rdev_get_drvdata(rdev);
	int rc;

	if (ldo->parent) {
		rc = regulator_set_voltage(ldo->parent,
					   min_uv + ldo->min_dropout_uv, INT_MAX);
		if (rc < 0) {
			pr_err("%s failed to request parent supply voltage rc=%d\n",
			       ldo->desc.name, rc);
			return rc;
		}
	}

	rc = et5907mv_write_voltage(ldo, min_uv, max_uv);
	if (rc < 0 && ldo->parent)
		regulator_set_voltage(ldo->parent, 0, INT_MAX);

	return rc;
}

static int et5907mv_regulator_get_voltage(struct regulator_dev *rdev)
{
	struct et5907mv_ldo *ldo = rdev_get_drvdata(rdev);
	u8 vset = 0;
	int rc;

	rc = regmap_bulk_read(ldo->regmap, ET5907MV_REG_VSET(ldo->offset),
			      &vset, 1);
	if (rc < 0) {
		pr_err("%s failed to read regulator voltage rc = %d\n",
		       ldo->desc.name, rc);
		return rc;
	}

	if (!vset)
		return reg_data[ldo->offset].default_uv;

	if (ldo->offset < 2)
		return vset * LV_STEP_UV + LV_MIN_UV;
	return vset * HV_STEP_UV + HV_MIN_UV;
}

static int et5907mv_regulator_enable(struct regulator_dev *rdev)
{
	struct et5907mv_ldo *ldo = rdev_get_drvdata(rdev);
	u8 mask = BIT(ldo->offset);
	int rc;

	if (ldo->parent) {
		rc = regulator_enable(ldo->parent);
		if (rc < 0) {
			pr_err("%s failed to enable parent rc=%d\n",
			       ldo->desc.name, rc);
			return rc;
		}
	}

	rc = regmap_update_bits(ldo->regmap, ET5907MV_REG_ENABLE, mask, mask);
	if (rc < 0) {
		pr_err("%s failed to enable regulator rc=%d\n", ldo->desc.name, rc);
		if (!ldo->parent || regulator_disable(ldo->parent) < 0)
			pr_err("%s failed to disable parent regulator\n",
			       ldo->desc.name);
		return -ETIME;
	}

	return 0;
}

static int et5907mv_regulator_disable(struct regulator_dev *rdev)
{
	struct et5907mv_ldo *ldo = rdev_get_drvdata(rdev);
	int rc;

	rc = regmap_update_bits(ldo->regmap, ET5907MV_REG_ENABLE,
				BIT(ldo->offset), 0);
	if (rc < 0) {
		pr_err("%s failed to disable regulator rc=%d\n", ldo->desc.name, rc);
		return rc;
	}

	if (ldo->parent) {
		rc = regulator_set_voltage(ldo->parent, 0, INT_MAX);
		if (rc < 0) {
			pr_err("%s failed to remove parent voltage rc=%d\n",
			       ldo->desc.name, rc);
			return rc;
		}
		rc = regulator_disable(ldo->parent);
		if (rc < 0) {
			pr_err("%s failed to disable parent rc=%d\n",
			       ldo->desc.name, rc);
			return rc;
		}
	}

	return 0;
}

static int et5907mv_regulator_is_enabled(struct regulator_dev *rdev)
{
	struct et5907mv_ldo *ldo = rdev_get_drvdata(rdev);
	u8 val = 0;
	int rc;

	rc = regmap_bulk_read(ldo->regmap, ET5907MV_REG_ENABLE, &val, 1);
	if (rc < 0) {
		pr_err("%s failed to read enable reg rc = %d\n", ldo->desc.name, rc);
		return rc;
	}

	return (val >> ldo->offset) & 1;
}

static const struct regulator_ops et5907mv_regulator_ops = {
	.set_voltage = et5907mv_regulator_set_voltage,
	.get_voltage = et5907mv_regulator_get_voltage,
	.enable = et5907mv_regulator_enable,
	.disable = et5907mv_regulator_disable,
	.is_enabled = et5907mv_regulator_is_enabled,
};

static int et5907mv_register_ldo(struct et5907mv_ldo *ldo, const char *name)
{
	struct regulator_config config = {};
	struct regulator_init_data *init_data;
	struct device_node *node = ldo->of_node;
	struct device *dev = ldo->dev;
	int i, rc, init_uv = -EINVAL;

	for (i = 0; i < ARRAY_SIZE(ldo_names); i++)
		if (!strcmp(ldo_names[i], name))
			break;
	if (i == ARRAY_SIZE(ldo_names)) {
		pr_err("Invalid regulator name %s\n", name);
		return -EINVAL;
	}

	rc = of_property_read_u16(node, "offset", &ldo->offset);
	if (rc < 0) {
		pr_err("%s: failed to get regulator offset rc = %d\n", name, rc);
		return rc;
	}
	if (ldo->offset >= ARRAY_SIZE(reg_data))
		return -EINVAL;

	ldo->min_dropout_uv = reg_data[i].min_dropout_uv;
	of_property_read_u32(node, "min-dropout-voltage", &ldo->min_dropout_uv);
	ldo->iout_ua = reg_data[i].iout_ua;
	of_property_read_u32(node, "iout_ua", &ldo->iout_ua);
	of_property_read_u32(node, "init-voltage", &init_uv);

	if (of_property_present(dev->of_node, "none-supply")) {
		ldo->parent = devm_regulator_get(dev, "none");
		if (IS_ERR(ldo->parent)) {
			rc = PTR_ERR(ldo->parent);
			pr_err("%s: failed to get parent regulator rc = %d\n",
			       name, rc);
			return rc;
		}
	}

	init_data = of_get_regulator_init_data(dev, node, &ldo->desc);
	if (!init_data) {
		pr_err("%s: failed to get regulator data\n", name);
		return -ENODATA;
	}
	if (!init_data->constraints.name) {
		pr_err("%s: regulator name missing\n", name);
		return -EINVAL;
	}

	if (init_uv > 0 &&
	    et5907mv_write_voltage(ldo, init_uv, init_data->constraints.max_uV) < 0)
		pr_err("%s: failed to set initial voltage\n", name);

	init_data->constraints.valid_ops_mask |= REGULATOR_CHANGE_VOLTAGE |
						 REGULATOR_CHANGE_STATUS;
	init_data->constraints.input_uV = init_data->constraints.max_uV;

	ldo->desc.type = REGULATOR_VOLTAGE;
	ldo->desc.owner = THIS_MODULE;
	ldo->desc.ops = &et5907mv_regulator_ops;
	ldo->desc.name = init_data->constraints.name;
	ldo->desc.n_voltages = 1;

	config.dev = dev;
	config.init_data = init_data;
	config.driver_data = ldo;
	config.of_node = node;

	ldo->rdev = devm_regulator_register(dev, &ldo->desc, &config);
	if (IS_ERR(ldo->rdev)) {
		rc = PTR_ERR(ldo->rdev);
		pr_err("%s: failed to register regulator rc = %d\n", name, rc);
		return rc;
	}

	/* All outputs start off. */
	if (et5907mv_regulator_disable(ldo->rdev) < 0)
		pr_err("%s: regulator disable failed\n", name);

	return 0;
}

static int et5907mv_parse_regulator(struct regmap *regmap, struct device *dev)
{
	struct device_node *child;
	struct et5907mv_ldo *ldo;
	const char *name;
	u32 index = 0;
	int rc;

	of_property_read_u32(dev->of_node, "index", &index);

	for_each_available_child_of_node(dev->of_node, child) {
		ldo = devm_kzalloc(dev, sizeof(*ldo), GFP_KERNEL);
		if (!ldo) {
			of_node_put(child);
			return -ENOMEM;
		}

		ldo->dev = dev;
		ldo->regmap = regmap;
		ldo->of_node = child;
		ldo->index = index;

		if (of_property_read_string(child, "regulator-name", &name))
			continue;

		rc = et5907mv_register_ldo(ldo, name);
		if (rc < 0) {
			pr_err("failed to parse device tree rc=%d\n", rc);
			of_node_put(child);
			return rc;
		}
	}

	return 0;
}

static ssize_t status_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct regmap *regmap = dev_get_drvdata(dev);
	unsigned int val;

	if (regmap_read(regmap, ET5907MV_REG_PID, &val) < 0)
		return sysfs_emit(buf, "fail\n");
	return sysfs_emit(buf, "success\n");
}
static DEVICE_ATTR_ADMIN_RO(status);

static ssize_t info_show(struct device *dev, struct device_attribute *attr,
			 char *buf)
{
	struct regmap *regmap = dev_get_drvdata(dev);
	unsigned int reg, val;
	int len = 0;

	for (reg = 0; reg < ET5907MV_NUM_REGS; reg++) {
		if (regmap_read(regmap, reg, &val) < 0)
			len += sysfs_emit_at(buf, len, "read 0x%02x ==> fail\n", reg);
		else
			len += sysfs_emit_at(buf, len, "read 0x%02x ==> 0x%02x\n",
					     reg, val);
	}

	return len;
}
static DEVICE_ATTR_ADMIN_RO(info);

static ssize_t enable_show(struct device *dev, struct device_attribute *attr,
			   char *buf)
{
	struct regmap *regmap = dev_get_drvdata(dev);
	unsigned int val;

	if (regmap_read(regmap, ET5907MV_REG_ENABLE, &val) < 0)
		return sysfs_emit(buf, "read 0x%02x ==> fail\n", ET5907MV_REG_ENABLE);
	return sysfs_emit(buf, "read 0x%02x ==> 0x%x\n", ET5907MV_REG_ENABLE, val);
}

static ssize_t enable_store(struct device *dev, struct device_attribute *attr,
			    const char *buf, size_t count)
{
	struct regmap *regmap = dev_get_drvdata(dev);
	u8 val;

	val = simple_strtoul(buf, NULL, buf[0] == '0' && buf[1] == 'x' ? 16 : 10);
	if (regmap_bulk_write(regmap, ET5907MV_REG_ENABLE, &val, 1) < 0)
		pr_err("failed to write 0x%02x to 0x%02x\n", val,
		       ET5907MV_REG_ENABLE);

	return count;
}
static DEVICE_ATTR_ADMIN_RW(enable);

static int et5907mv_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int et5907mv_release(struct inode *inode, struct file *file)
{
	return 0;
}

static long et5907mv_ioctl(struct file *file, unsigned int cmd,
			   unsigned long arg)
{
	return 0;
}

static const struct file_operations et5907mv_file_operations = {
	.owner = THIS_MODULE,
	.open = et5907mv_open,
	.release = et5907mv_release,
	.unlocked_ioctl = et5907mv_ioctl,
};

/* Character device and sysfs files under /sys/class/satellite_ldo. */
static void et5907mv_driver_register(struct regmap *regmap, u32 index)
{
	struct device *dev;
	struct cdev *cdev;
	char name[64];
	dev_t devt;

	snprintf(name, sizeof(name), "et5907mv%u", index);
	if (alloc_chrdev_region(&devt, 0, 1, name)) {
		pr_err("Allocate device no failed\n");
		return;
	}

	cdev = cdev_alloc();
	if (!cdev) {
		unregister_chrdev_region(devt, 1);
		pr_err("Allocate mem for kobject failed\n");
		return;
	}
	cdev_init(cdev, &et5907mv_file_operations);
	cdev->owner = THIS_MODULE;
	if (cdev_add(cdev, devt, 1)) {
		pr_err("Attatch file operation failed\n");
		unregister_chrdev_region(devt, 1);
		return;
	}

	if (!et5907mv_class) {
		et5907mv_class = class_create("satellite_ldo");
		if (IS_ERR(et5907mv_class)) {
			pr_err("Unable to create class, err = %ld\n",
			       PTR_ERR(et5907mv_class));
			et5907mv_class = NULL;
			return;
		}
	}

	dev = device_create(et5907mv_class, NULL, devt, regmap, "%s", name);
	if (IS_ERR(dev)) {
		pr_err("device_create failed, err = %ld\n", PTR_ERR(dev));
		return;
	}
	device_create_file(dev, &dev_attr_status);
	device_create_file(dev, &dev_attr_info);
	device_create_file(dev, &dev_attr_enable);
}

static int et5907mv_regulator_probe(struct i2c_client *client)
{
	struct pinctrl_state *pin_enable, *pin_disable;
	struct device *dev = &client->dev;
	struct pinctrl *pinctrl;
	struct regmap *regmap;
	unsigned int pid;
	u32 index = 0;
	int i, rc;

	pinctrl = devm_pinctrl_get(dev);
	if (IS_ERR_OR_NULL(pinctrl)) {
		pr_err("failed to get pinctrl\n");
		return -ENODEV;
	}

	pin_enable = pinctrl_lookup_state(pinctrl, "et5907mv_enable");
	if (IS_ERR_OR_NULL(pin_enable)) {
		pr_err("failed to get et5907mv enabled pinctrl\n");
		return -EINVAL;
	}
	pin_disable = pinctrl_lookup_state(pinctrl, "et5907mv_disable");
	if (IS_ERR_OR_NULL(pin_disable)) {
		pr_err("failed to get et5907mv disabled pinctrl\n");
		return -EINVAL;
	}

	/* Reset the chip through its enable pin before talking to it. */
	rc = pinctrl_select_state(pinctrl, pin_disable);
	if (rc)
		pr_err("failed to set et5907mv pin to disable rc = %d\n", rc);
	msleep(25);
	rc = pinctrl_select_state(pinctrl, pin_enable);
	if (rc)
		pr_err("failed to set et5907mv pin to enable rc = %d\n", rc);
	msleep(25);

	/* The device tree address is not used, the chip answers at 0x35. */
	client->addr = ET5907MV_I2C_ADDR;

	rc = of_property_read_u32(dev->of_node, "index", &index);
	if (rc < 0) {
		pr_err("failed to read index\n");
		return rc;
	}
	if (index >= ET5907MV_MAX_DEVS)
		return -EINVAL;

	regmap = devm_regmap_init_i2c(client, &et5907mv_regmap_config);
	if (IS_ERR(regmap)) {
		pr_err("failed to allocate regmap\n");
		return PTR_ERR(regmap);
	}

	et5907mv_driver_register(regmap, index);

	for (i = 0; i < ET5907MV_PID_TRIES; i++) {
		rc = regmap_read(regmap, ET5907MV_REG_PID, &pid);
		if (rc >= 0)
			break;
		pr_err("failed to get PID at %d time\n", i);
		msleep(1);
	}
	if (rc < 0)
		return -ENODEV;

	rc = et5907mv_parse_regulator(regmap, dev);
	if (rc < 0) {
		pr_err("failed to parse device tree rc=%d\n", rc);
		return -ENODEV;
	}

	rc = pinctrl_select_state(pinctrl, pin_disable);
	if (rc)
		pr_err("failed to set et5907mv pin to disable rc = %d\n", rc);

	return 0;
}

static const struct of_device_id et5907mv_dt_ids[] = {
	{ .compatible = "etek,et5907mv" },
	{ }
};
MODULE_DEVICE_TABLE(of, et5907mv_dt_ids);

static const struct i2c_device_id et5907mv_id[] = {
	{ "et5907mv-i2c" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, et5907mv_id);

static struct i2c_driver et5907mv_regulator_driver = {
	.driver = {
		.name = "et5907mv-regulator",
		.of_match_table = et5907mv_dt_ids,
	},
	.probe = et5907mv_regulator_probe,
	.id_table = et5907mv_id,
};
module_i2c_driver(et5907mv_regulator_driver);

MODULE_LICENSE("GPL v2");
