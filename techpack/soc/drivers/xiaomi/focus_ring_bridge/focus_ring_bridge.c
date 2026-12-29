// SPDX-License-Identifier: GPL-2.0-only

#include <linux/input.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>

/*
 * The ADSP decodes the focus ring and raises one interrupt per event. Each
 * interrupt is reported as a number of REL_WHEEL steps.
 */
struct focus_ring_irq {
	const char *name;
	int value;
	int repeat;
};

static const struct focus_ring_irq focus_ring_irqs[] = {
	{ "add_one_irq", 1, 1 },
	{ "add_two_irq", 1, 2 },
	{ "add_three_irq", 1, 3 },
	{ "sub_one_irq", -1, 1 },
	{ "sub_two_irq", -1, 2 },
	{ "sub_three_irq", -1, 3 },
	{ "rotation_irq", 60, 1 },
	{ "motion_ping_irq", 6, 1 },
	{ "motion_pang_irq", 6, 1 },
};

struct focus_ring {
	struct input_dev *input;
	int irq[ARRAY_SIZE(focus_ring_irqs)];
};

static irqreturn_t focus_ring_irq_thread(int irq, void *data)
{
	struct focus_ring *ring = data;
	int i, n;

	for (i = 0; i < ARRAY_SIZE(focus_ring_irqs); i++) {
		if (ring->irq[i] != irq)
			continue;
		for (n = 0; n < focus_ring_irqs[i].repeat; n++) {
			input_report_rel(ring->input, REL_WHEEL,
					 focus_ring_irqs[i].value);
			input_sync(ring->input);
		}
		break;
	}

	return IRQ_HANDLED;
}

static int focus_ring_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct focus_ring *ring;
	int i, ret;

	ring = devm_kzalloc(dev, sizeof(*ring), GFP_KERNEL);
	if (!ring)
		return -ENOMEM;

	for (i = 0; i < ARRAY_SIZE(focus_ring_irqs); i++) {
		ring->irq[i] = of_irq_get_byname(dev->of_node,
						 focus_ring_irqs[i].name);
		if (ring->irq[i] < 0)
			return dev_err_probe(dev, ring->irq[i], "no %s\n",
					     focus_ring_irqs[i].name);
	}

	ring->input = devm_input_allocate_device(dev);
	if (!ring->input)
		return -ENOMEM;

	ring->input->name = "maxic, focus_ring_bridge";
	ring->input->id.vendor = 0x9120;
	ring->input->id.product = 0x9126;
	input_set_capability(ring->input, EV_REL, REL_WHEEL);
	input_set_drvdata(ring->input, ring);

	for (i = 0; i < ARRAY_SIZE(focus_ring_irqs); i++) {
		ret = devm_request_threaded_irq(dev, ring->irq[i], NULL,
						focus_ring_irq_thread,
						IRQF_TRIGGER_RISING | IRQF_ONESHOT,
						focus_ring_irqs[i].name, ring);
		if (ret)
			return dev_err_probe(dev, ret, "request %s\n",
					     focus_ring_irqs[i].name);
	}

	ret = input_register_device(ring->input);
	if (ret)
		return dev_err_probe(dev, ret, "register input\n");

	platform_set_drvdata(pdev, ring);
	return 0;
}

static const struct of_device_id focus_ring_of_match[] = {
	{ .compatible = "xiaomi-focus-ring" },
	{ }
};
MODULE_DEVICE_TABLE(of, focus_ring_of_match);

static struct platform_driver focus_ring_driver = {
	.probe = focus_ring_probe,
	.driver = {
		.name = "focus_ring_bridge",
		.of_match_table = focus_ring_of_match,
	},
};
module_platform_driver(focus_ring_driver);

MODULE_DESCRIPTION("focus_ring_bridge driver");
MODULE_LICENSE("GPL v2");
