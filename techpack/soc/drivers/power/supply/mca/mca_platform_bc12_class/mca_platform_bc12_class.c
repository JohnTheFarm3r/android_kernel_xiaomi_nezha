// SPDX-License-Identifier: GPL-2.0-only
/*
 * BC1.2 class. BC1.2 detection drivers register their ops per slot; the class
 * is the BC1.2 adapter in protocol slot 5. With support-multi-bc12 the second
 * slot serves while a PD contract is active.
 */
#include <linux/device.h>
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/mca/common/mca_log.h>

#include "../mca_protocol_class/mca_protocol_class.h"
#include "mca_platform_bc12_class.h"

#define MCA_LOG_TAG "platform_bc12_class"

#define PROTOCOL_CLASS_BC12	5
#define PD_ACTIVE_PORT		1

struct platform_bc12_data {
	struct platform_bc12_class_ops *ops;
	void *data;
};

struct platform_bc12_info {
	struct device *dev;
	bool support_multi_bc12;
};

static_assert(offsetof(struct platform_bc12_info, support_multi_bc12) == 0x8);
static_assert(sizeof(struct platform_bc12_info) == 0x10);

extern int protocol_class_register_ops(unsigned int protocol,
				       struct adapter_protocol_class_ops *ops, void *data) __weak;
extern int protocol_class_pd_get_pd_active(int port, int *val) __weak;

static struct platform_bc12_data g_bc12_ops_data[PLATFORM_BC12_CLASS_MAX];

int platform_bc12_class_ops_register(unsigned int idx, struct platform_bc12_class_ops *ops,
				     void *data)
{
	if (idx >= PLATFORM_BC12_CLASS_MAX || !ops)
		return -1;

	g_bc12_ops_data[idx].data = data;
	g_bc12_ops_data[idx].ops = ops;

	return 0;
}
EXPORT_SYMBOL(platform_bc12_class_ops_register);

static struct platform_bc12_data *platform_class_bc12_get_data(struct platform_bc12_info *info)
{
	int pd_active = 0;
	unsigned int idx = 0;

	if (info->support_multi_bc12) {
		protocol_class_pd_get_pd_active(PD_ACTIVE_PORT, &pd_active);
		idx = !!pd_active;
	}

	return &g_bc12_ops_data[idx];
}

static int platform_class_bc12_det_en(void *data, int en)
{
	struct platform_bc12_data *bc12;

	if (!data)
		return -1;

	bc12 = platform_class_bc12_get_data(data);
	if (!bc12 || !bc12->ops || !bc12->ops->det_en)
		return -1;

	return bc12->ops->det_en(en, bc12->data);
}

static int platform_class_bc12_get_real_type(void *data, int *type)
{
	struct platform_bc12_data *bc12;

	if (!data)
		return -1;

	bc12 = platform_class_bc12_get_data(data);
	if (!bc12 || !bc12->ops || !bc12->ops->get_real_type)
		return -1;

	return bc12->ops->get_real_type(type, bc12->data);
}

static struct adapter_protocol_class_ops g_bc12_ops = {
	.det_adapter_type = platform_class_bc12_det_en,
	.get_adapter_type = platform_class_bc12_get_real_type,
};

static int platform_class_bc12_probe(struct platform_device *pdev)
{
	struct platform_bc12_info *info;

	info = devm_kzalloc(&pdev->dev, sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;

	info->dev = &pdev->dev;
	info->support_multi_bc12 = of_property_read_bool(pdev->dev.of_node, "support-multi-bc12");
	protocol_class_register_ops(PROTOCOL_CLASS_BC12, &g_bc12_ops, info);
	platform_set_drvdata(pdev, info);
	mca_log_err("probe ok\n");

	return 0;
}

static void platform_class_bc12_remove(struct platform_device *pdev)
{
}

static void platform_class_bc12_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,bc12_class" },
	{ },
};

static struct platform_driver platform_bc12_class_driver = {
	.driver = {
		.name = "platform_bc12_class",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = platform_class_bc12_probe,
	.remove = platform_class_bc12_remove,
	.shutdown = platform_class_bc12_shutdown,
};

module_platform_driver(platform_bc12_class_driver);

MODULE_DESCRIPTION("mca protocol class");
MODULE_AUTHOR("liyuze@xiaomi.com");
MODULE_LICENSE("GPL v2");
