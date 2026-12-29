// SPDX-License-Identifier: GPL-2.0-only
/*
 * HL7603/HL7606 boost converter in bypass mode on the display supply.
 * The output threshold follows the panel HBM state.
 */

#define pr_fmt(fmt) "[boost_hl7603]%s:%d " fmt, __func__, __LINE__

#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/notifier.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#define HL7603_REG_ID		0x00
#define HL7603_REG_OCP		0x03
#define HL7603_REG_FSW		0x04
#define HL7603_REG_STATUS	0x05
#define HL7603_REG_VOUT		0x02
#define HL7606_REG_MODE		0x65
#define HL7606_REG_UNLOCK	0xa7

#define HL7603_ID_MASK		0xf0
#define HL7603_ID		0xb0
#define HL7606_ID		0xd0
#define HL7606B_ID		0x06

#define HL7603_FSW_CFG		0x2b
#define HL7603_OCP_CFG		0x08
#define HL7606_UNLOCK_KEY	0xf9
#define HL7606_LOCK_KEY		0x9f
#define HL7606_MODE_BYPASS	0x01
#define HL7606_MODE_AUTO	0x09
#define HL7606_PG_TRIES		3

#define HL7603_VOUT_MAX		5500
#define HL7603_VOUT_MIN		2850
#define HL7606_VOUT_MIN		2700
#define HL7603_VOUT_STEP	50
#define HL7603_VOUT_DEFAULT	3400

/* mca event block notifier: panel events. */
#define MCA_EVENT_TYPE_PANEL	7
#define MCA_EVENT_PANEL_SCREEN	65
#define MCA_EVENT_PANEL_HBM	66

enum hl7603_chip {
	CHIP_HL7603,
	CHIP_HL7606,
	CHIP_HL7606B,
};

enum boost_debugfs_attr {
	BOOST_PROP_VOUT_THRESHOLD,
	BOOST_PROP_CHIP_ID,
	BOOST_PROP_ADDRESS,
	BOOST_PROP_COUNT,
	BOOST_PROP_DATA,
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

extern int mca_debugfs_create_group(const char *name,
				    struct mca_debugfs_attr_info *attrs,
				    int num, void *private) __weak;
extern int mca_event_block_notify_register(int type,
					   struct notifier_block *nb) __weak;
extern int mca_event_block_notify_unregister(int type,
					     struct notifier_block *nb) __weak;

struct hl7603_device {
	struct device *dev;
	struct i2c_client *client;
	struct notifier_block panel_nb;
	struct delayed_work pg_work;
	bool support_hbm;
	u32 vout_threshold;
	u32 hbm_vout_threshold;
	int address;
	int count;
	int chip;
	bool screen_on;
	bool support_get_sts;
};

static int hl7603_set_voltage_threshold(struct hl7603_device *bd, u32 mv)
{
	u32 min = bd->chip == CHIP_HL7606 || bd->chip == CHIP_HL7606B ?
		  HL7606_VOUT_MIN : HL7603_VOUT_MIN;
	int rc;

	if (mv > HL7603_VOUT_MAX || mv < min) {
		pr_err("vout_threshold no valid %d", bd->vout_threshold);
		return -1;
	}

	rc = i2c_smbus_write_byte_data(bd->client, HL7603_REG_VOUT,
				       (mv - min) / HL7603_VOUT_STEP);
	if (rc < 0)
		pr_err("i2c read reg 0x%02X faild\n", HL7603_REG_VOUT);

	return rc;
}

static bool hl7606_is_power_good(struct hl7603_device *bd)
{
	int i, val = 0;

	for (i = 0; i < HL7606_PG_TRIES; i++) {
		val = i2c_smbus_read_byte_data(bd->client, HL7603_REG_STATUS);
		if (val & 1)
			return true;
	}

	return false;
}

/* The mode register is behind an unlock key. */
static int hl7603_set_mode_switch_cfg(struct hl7603_device *bd, u8 mode)
{
	int rc;

	rc = i2c_smbus_write_byte_data(bd->client, HL7606_REG_UNLOCK,
				       HL7606_UNLOCK_KEY);
	if (rc < 0)
		goto err;
	rc = i2c_smbus_write_byte_data(bd->client, HL7606_REG_MODE, mode);
	if (rc < 0)
		goto err;
	rc = i2c_smbus_write_byte_data(bd->client, HL7606_REG_UNLOCK,
				       HL7606_LOCK_KEY);
	if (rc < 0)
		goto err;
	return 0;
err:
	pr_err("i2c write faild, ret=%d\n", rc);
	return rc;
}

/* HL7606 without power good is held in bypass mode. */
static int hl7603_check_mode_switch_cfg(struct hl7603_device *bd)
{
	int rc = 0;

	if (!hl7606_is_power_good(bd))
		rc = hl7603_set_mode_switch_cfg(bd, HL7606_MODE_BYPASS);
	else if (i2c_smbus_read_byte_data(bd->client, HL7606_REG_MODE) !=
		 HL7606_MODE_BYPASS)
		rc = hl7603_set_mode_switch_cfg(bd, HL7606_MODE_AUTO);

	pr_info("0x%02X=%02X, ret=%d\n", HL7606_REG_MODE,
		i2c_smbus_read_byte_data(bd->client, HL7606_REG_MODE), rc);
	return rc;
}

static void hl7606_check_power_good_work(struct work_struct *work)
{
	struct hl7603_device *bd = container_of(to_delayed_work(work),
						struct hl7603_device, pg_work);

	if (bd->chip == CHIP_HL7606 && !hl7606_is_power_good(bd))
		hl7603_set_mode_switch_cfg(bd, HL7606_MODE_BYPASS);
}

static int hl7603_panel_notifier_cb(struct notifier_block *nb,
				    unsigned long event, void *data)
{
	struct hl7603_device *bd = container_of(nb, struct hl7603_device,
						panel_nb);
	int val = *(int *)data;

	if (event == MCA_EVENT_PANEL_SCREEN && bd->support_get_sts) {
		if (bd->screen_on != !!val) {
			bd->screen_on = !!val;
			if (!val)
				schedule_delayed_work(&bd->pg_work, 0);
		}
	} else if (event == MCA_EVENT_PANEL_HBM && bd->support_hbm) {
		hl7603_set_voltage_threshold(bd, val ? bd->hbm_vout_threshold :
						 bd->vout_threshold);
	}

	return 0;
}

static ssize_t boost_debugfs_show(void *priv, char *buf)
{
	struct mca_debugfs_attr_data *data = priv;
	struct hl7603_device *bd = data->private;
	int i, n, len = 0;

	switch (data->attr->attr_id) {
	case BOOST_PROP_VOUT_THRESHOLD:
		return scnprintf(buf, PAGE_SIZE, "%x\n",
				 i2c_smbus_read_byte_data(bd->client,
							  HL7603_REG_VOUT) & 0xff);
	case BOOST_PROP_CHIP_ID:
		return scnprintf(buf, PAGE_SIZE, "%x\n",
				 i2c_smbus_read_byte_data(bd->client,
							  HL7603_REG_ID) & 0xff);
	case BOOST_PROP_ADDRESS:
		return scnprintf(buf, PAGE_SIZE, "%02x\n", bd->address);
	case BOOST_PROP_COUNT:
		return scnprintf(buf, PAGE_SIZE, "%d\n", bd->count);
	case BOOST_PROP_DATA:
		n = min(bd->count, 256 - bd->address);
		for (i = 0; i < n; i++)
			len += scnprintf(buf + len, PAGE_SIZE - len,
					 "%02x: %02x\n", bd->address + i,
					 i2c_smbus_read_byte_data(bd->client,
								  bd->address + i) & 0xff);
		return len;
	default:
		return 0;
	}
}

static ssize_t boost_debugfs_store(void *priv, const char *buf, size_t count)
{
	struct mca_debugfs_attr_data *data = priv;
	struct hl7603_device *bd = data->private;
	int val;

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;

	switch (data->attr->attr_id) {
	case BOOST_PROP_VOUT_THRESHOLD:
		if (hl7603_set_voltage_threshold(bd, val) < 0)
			pr_err("BOOST_PROP_VOUT_THRESHOLD store fail\n");
		break;
	case BOOST_PROP_ADDRESS:
		bd->address = val;
		break;
	case BOOST_PROP_COUNT:
		bd->count = val;
		break;
	case BOOST_PROP_DATA:
		if (bd->address <= 255)
			i2c_smbus_write_byte_data(bd->client, bd->address, val);
		break;
	default:
		break;
	}

	return count;
}

static struct mca_debugfs_attr_info boost_debugfs_field_tbl[] = {
	{ "vout", 0664, BOOST_PROP_VOUT_THRESHOLD, boost_debugfs_show, boost_debugfs_store },
	{ "chip_id", 0444, BOOST_PROP_CHIP_ID, boost_debugfs_show, boost_debugfs_store },
	{ "address", 0664, BOOST_PROP_ADDRESS, boost_debugfs_show, boost_debugfs_store },
	{ "count", 0664, BOOST_PROP_COUNT, boost_debugfs_show, boost_debugfs_store },
	{ "data", 0664, BOOST_PROP_DATA, boost_debugfs_show, boost_debugfs_store },
};

static int hl7603_parse_dt(struct hl7603_device *bd)
{
	struct device_node *np = bd->dev->of_node;

	if (!np) {
		pr_err("device tree info missing\n");
		return -1;
	}

	bd->vout_threshold = HL7603_VOUT_DEFAULT;
	of_property_read_u32(np, "vout_threshold", &bd->vout_threshold);
	bd->support_hbm = of_property_present(np, "support_hbm");
	if (bd->support_hbm) {
		bd->hbm_vout_threshold = HL7603_VOUT_DEFAULT;
		of_property_read_u32(np, "hbm_vout_threshold",
				     &bd->hbm_vout_threshold);
	}
	bd->support_get_sts = of_property_present(np, "support_get_sts");

	return 0;
}

/* Returns the configuration error, the chip type is left in bd->chip. */
static int hl7603_detect_device(struct hl7603_device *bd)
{
	int id = i2c_smbus_read_byte_data(bd->client, HL7603_REG_ID) & 0xff;
	int fsw, rc, ret;

	pr_info("i2c read reg [0x%02X]=[%d]\n", HL7603_REG_ID, id);
	if ((id & HL7603_ID_MASK) == HL7603_ID) {
		bd->chip = CHIP_HL7603;
		return 0;
	} else if ((id & HL7603_ID_MASK) == HL7606_ID) {
		bd->chip = CHIP_HL7606;
	} else if (id == HL7606B_ID) {
		bd->chip = CHIP_HL7606B;
	} else {
		pr_err("chip id no valid %d", id & HL7603_ID_MASK);
		return -1;
	}

	fsw = i2c_smbus_read_byte_data(bd->client, HL7603_REG_FSW);
	ret = i2c_smbus_write_byte_data(bd->client, HL7603_REG_FSW,
					fsw | HL7603_FSW_CFG);
	if (ret < 0)
		pr_err("i2c write reg 0x%02X faild\n", HL7603_REG_FSW);
	rc = i2c_smbus_write_byte_data(bd->client, HL7603_REG_OCP,
				       HL7603_OCP_CFG);
	if (rc < 0)
		pr_err("i2c write reg 0x%02X faild\n", HL7603_REG_OCP);

	return ret | rc;
}

static int hl7603_probe(struct i2c_client *client)
{
	struct hl7603_device *bd;
	int rc;

	bd = devm_kzalloc(&client->dev, sizeof(*bd), GFP_KERNEL);
	if (!bd)
		return -ENOMEM;

	bd->dev = &client->dev;
	bd->client = client;
	i2c_set_clientdata(client, bd);

	rc = hl7603_parse_dt(bd);
	rc |= hl7603_detect_device(bd);
	rc |= hl7603_set_voltage_threshold(bd, bd->vout_threshold);
	if (bd->chip == CHIP_HL7606)
		rc |= hl7603_check_mode_switch_cfg(bd);

	if (rc) {
		pr_err("failed to init %s\n", bd->chip ? "hl7606" : "hl7603");
		return rc;
	}

	mca_debugfs_create_group("hl7603", boost_debugfs_field_tbl,
				 ARRAY_SIZE(boost_debugfs_field_tbl), bd);
	INIT_DELAYED_WORK(&bd->pg_work, hl7606_check_power_good_work);
	bd->panel_nb.notifier_call = hl7603_panel_notifier_cb;
	mca_event_block_notify_register(MCA_EVENT_TYPE_PANEL, &bd->panel_nb);
	bd->count = 1;
	pr_info("%s probe success\n", bd->chip ? "hl7606" : "hl7603");

	return 0;
}

static void hl7603_remove(struct i2c_client *client)
{
	struct hl7603_device *bd = i2c_get_clientdata(client);

	mca_event_block_notify_unregister(MCA_EVENT_TYPE_PANEL, &bd->panel_nb);
	cancel_delayed_work_sync(&bd->pg_work);
}

static const struct of_device_id hl7603_of_match[] = {
	{ .compatible = "hl7603" },
	{ .compatible = "hl7606" },
	{ }
};
MODULE_DEVICE_TABLE(of, hl7603_of_match);

static struct i2c_driver hl7603_driver = {
	.driver = {
		.name = "hl7603_boost_bypass",
		.of_match_table = hl7603_of_match,
	},
	.probe = hl7603_probe,
	.remove = hl7603_remove,
};
module_i2c_driver(hl7603_driver);

MODULE_DESCRIPTION("hl7603 boot_bypass driver");
MODULE_LICENSE("GPL v2");
