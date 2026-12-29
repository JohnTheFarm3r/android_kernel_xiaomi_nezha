// SPDX-License-Identifier: GPL-2.0-only

#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

/*
 * Bit-banged JTAG to the T2 FPGA. Reading /proc/t2_jtag_proc shifts out the
 * IDCODE, enters configuration mode to read the USERCODE and leaves it again.
 */

enum { PIN_TMS, PIN_TCK, PIN_TDO, PIN_TDI, PIN_NUM };

static const char * const t2_jtag_pin_names[PIN_NUM] = {
	"mi-t2-jtag-TMS", "mi-t2-jtag-TCK", "mi-t2-jtag-TDO", "mi-t2-jtag-TDI",
};

enum {
	TAP_RESET,
	TAP_IDLE,
	TAP_PAUSE_IR,
	TAP_PAUSE_DR,
	TAP_SHIFT_IR,
	TAP_SHIFT_DR,
	TAP_CAPTURE_DR,
};

#define IR_IDCODE	0xe0
#define IR_ISC_ENABLE	0x74
#define IR_USERCODE	0xc0
#define IR_ISC_DISABLE	0x26
#define IR_BYPASS	0xff

/* TMS bits are sent MSB first, one TCK pulse each. */
struct tap_move {
	u8 from;
	u8 to;
	u8 tms;
	u8 count;
};

static const struct tap_move tap_moves[] = {
	{ TAP_PAUSE_DR, TAP_SHIFT_DR, 0x80, 2 },
	{ TAP_PAUSE_IR, TAP_SHIFT_IR, 0x80, 2 },
	{ TAP_SHIFT_IR, TAP_PAUSE_IR, 0x80, 2 },
	{ TAP_SHIFT_DR, TAP_PAUSE_DR, 0x80, 2 },
	{ TAP_PAUSE_DR, TAP_IDLE, 0xc0, 3 },
	{ TAP_PAUSE_IR, TAP_IDLE, 0xc0, 3 },
	{ TAP_RESET, TAP_IDLE, 0x00, 1 },
	{ TAP_RESET, TAP_PAUSE_DR, 0x50, 5 },
	{ TAP_RESET, TAP_PAUSE_IR, 0x68, 6 },
	{ TAP_IDLE, TAP_RESET, 0xe0, 3 },
	{ TAP_IDLE, TAP_PAUSE_DR, 0xa0, 4 },
	{ TAP_IDLE, TAP_PAUSE_IR, 0xd0, 5 },
	{ TAP_PAUSE_DR, TAP_RESET, 0xf8, 5 },
	{ TAP_PAUSE_DR, TAP_PAUSE_IR, 0xf4, 7 },
	{ TAP_PAUSE_DR, TAP_PAUSE_DR, 0xe8, 6 },
	{ TAP_PAUSE_IR, TAP_RESET, 0xf8, 5 },
	{ TAP_PAUSE_IR, TAP_PAUSE_DR, 0xe8, 6 },
	{ TAP_PAUSE_IR, TAP_SHIFT_DR, 0xe0, 5 },
	{ TAP_SHIFT_IR, TAP_IDLE, 0xc0, 3 },
	{ TAP_SHIFT_DR, TAP_IDLE, 0xc0, 3 },
	{ TAP_RESET, TAP_RESET, 0xfc, 6 },
	{ TAP_PAUSE_DR, TAP_CAPTURE_DR, 0xe0, 4 },
	{ TAP_CAPTURE_DR, TAP_PAUSE_DR, 0x80, 2 },
	{ TAP_IDLE, TAP_CAPTURE_DR, 0x80, 2 },
	{ TAP_PAUSE_IR, TAP_CAPTURE_DR, 0xe0, 4 },
};

struct t2_jtag {
	struct device *dev;
	struct mutex lock;
	struct gpio_desc *pin[PIN_NUM];
	u8 state;
};

static void t2_jtag_set(struct t2_jtag *t, int pin, int value)
{
	if (t->pin[pin])
		gpiod_set_raw_value(t->pin[pin], value);
}

static int t2_jtag_tdo(struct t2_jtag *t)
{
	return t->pin[PIN_TDO] ? gpiod_get_raw_value(t->pin[PIN_TDO]) != 0 : 0;
}

static void t2_jtag_clock(struct t2_jtag *t)
{
	t2_jtag_set(t, PIN_TCK, 1);
	t2_jtag_set(t, PIN_TCK, 0);
}

static void t2_jtag_goto(struct t2_jtag *t, u8 to)
{
	const struct tap_move *m = NULL;
	u8 tms;
	int i;

	/* Reset is always driven again, any other state only when it changes. */
	if (t->state == to && to != TAP_RESET)
		return;

	for (i = 0; i < ARRAY_SIZE(tap_moves); i++) {
		if (tap_moves[i].from == t->state && tap_moves[i].to == to) {
			m = &tap_moves[i];
			break;
		}
	}
	if (WARN_ON_ONCE(!m))
		return;

	t->state = to;
	for (tms = m->tms, i = 0; i < m->count; i++, tms <<= 1) {
		t2_jtag_set(t, PIN_TMS, !!(tms & 0x80));
		t2_jtag_clock(t);
	}
	t2_jtag_set(t, PIN_TDI, 0);
	t2_jtag_set(t, PIN_TMS, 0);
}

static void t2_jtag_reset(struct t2_jtag *t)
{
	t->state = TAP_RESET;
	t2_jtag_goto(t, TAP_RESET);
	t2_jtag_goto(t, TAP_IDLE);
}

/* The last bit is clocked by the TMS transition out of the shift state. */
static void t2_jtag_ir(struct t2_jtag *t, u8 ir)
{
	int i;

	t2_jtag_goto(t, TAP_PAUSE_IR);
	t2_jtag_goto(t, TAP_SHIFT_IR);
	for (i = 0; i < 8; i++) {
		t2_jtag_set(t, PIN_TDI, (ir >> i) & 1);
		if (i < 7)
			t2_jtag_clock(t);
	}
	t2_jtag_goto(t, TAP_PAUSE_IR);
}

static void t2_jtag_dr(struct t2_jtag *t, int bits, const u8 *tdi, u8 *tdo)
{
	int i;

	t2_jtag_goto(t, TAP_PAUSE_DR);
	t2_jtag_goto(t, TAP_SHIFT_DR);
	if (tdo)
		memset(tdo, 0, DIV_ROUND_UP(bits, 8));
	for (i = 0; i < bits; i++) {
		t2_jtag_set(t, PIN_TDI, tdi ? (tdi[i / 8] >> (i % 8)) & 1 : 0);
		if (tdo)
			tdo[i / 8] |= t2_jtag_tdo(t) << (i % 8);
		if (i < bits - 1)
			t2_jtag_clock(t);
	}
	t2_jtag_goto(t, TAP_PAUSE_DR);
}

static void t2_jtag_run(struct t2_jtag *t, unsigned int ms)
{
	t2_jtag_goto(t, TAP_IDLE);
	t2_jtag_clock(t);
	msleep(ms);
}

static int t2_jtag_show(struct seq_file *m, void *v)
{
	struct t2_jtag *t = m->private;
	static const u8 isc_enable = 0x08;
	u8 id[4], user[4];

	mutex_lock(&t->lock);

	t2_jtag_reset(t);
	t2_jtag_ir(t, IR_IDCODE);
	t2_jtag_dr(t, 32, NULL, id);

	t2_jtag_reset(t);
	t2_jtag_ir(t, IR_ISC_ENABLE);
	t2_jtag_dr(t, 8, &isc_enable, NULL);
	t2_jtag_run(t, 1);

	t2_jtag_ir(t, IR_USERCODE);
	t2_jtag_run(t, 1);
	t2_jtag_dr(t, 32, NULL, user);

	t2_jtag_ir(t, IR_ISC_DISABLE);
	t2_jtag_run(t, 1000);
	t2_jtag_ir(t, IR_BYPASS);
	t2_jtag_run(t, 100);

	mutex_unlock(&t->lock);

	seq_printf(m, "ChipID Code: 0x%02X%02X%02X%02X\n", id[3], id[2], id[1], id[0]);
	seq_printf(m, "User Code: 0x%02X%02X%02X%02X\n", user[3], user[2], user[1], user[0]);
	return 0;
}

static void t2_jtag_proc_remove(void *data)
{
	remove_proc_entry("t2_jtag_proc", NULL);
}

static int t2_jtag_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct t2_jtag *t;
	u32 count = PIN_NUM;
	int i, gpio, ret;

	t = devm_kzalloc(dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;
	t->dev = dev;
	mutex_init(&t->lock);

	of_property_read_u32(dev->of_node, "gpio-count", &count);
	count = min_t(u32, count, PIN_NUM);

	for (i = 0; i < count; i++) {
		const char *name = t2_jtag_pin_names[i];

		gpio = of_get_named_gpio(dev->of_node, name, 0);
		if (gpio < 0)
			return dev_err_probe(dev, gpio, "no %s\n", name);
		ret = devm_gpio_request(dev, gpio, name);
		if (ret)
			return dev_err_probe(dev, ret, "request %s\n", name);
		t->pin[i] = gpio_to_desc(gpio);
		if (i == PIN_TDO)
			ret = gpiod_direction_input(t->pin[i]);
		else
			ret = gpiod_direction_output_raw(t->pin[i], 0);
		if (ret)
			return dev_err_probe(dev, ret, "direction %s\n", name);
	}

	if (!proc_create_single_data("t2_jtag_proc", 0444, NULL, t2_jtag_show, t))
		return -ENOMEM;

	return devm_add_action_or_reset(dev, t2_jtag_proc_remove, NULL);
}

static const struct of_device_id t2_jtag_of_match[] = {
	{ .compatible = "mdm,mi_t2_jtag" },
	{ }
};
MODULE_DEVICE_TABLE(of, t2_jtag_of_match);

static struct platform_driver t2_jtag_driver = {
	.probe = t2_jtag_probe,
	.driver = {
		.name = "t2-jtag-gpio-driver",
		.of_match_table = t2_jtag_of_match,
	},
};
module_platform_driver(t2_jtag_driver);

MODULE_DESCRIPTION("Driver for mi t2 jtag GPIO control");
MODULE_LICENSE("GPL v2");
