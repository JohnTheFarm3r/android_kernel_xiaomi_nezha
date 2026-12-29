// SPDX-License-Identifier: GPL-2.0-only
/*
 * QC protocol class. A QC charger driver registers its QC ops per slot, slot 0
 * is also exposed to the protocol class as the QC adapter in protocol slot 3.
 */
#include <linux/mod_devicetable.h>
#include <linux/module.h>
#include <linux/platform_device.h>

#include "../mca_protocol_class/mca_protocol_class.h"
#include "mca_protocol_qc_class.h"

#define PROTOCOL_CLASS_QC	3

struct protocol_qc_data {
	void *data;
	struct protocol_class_qc_ops *ops;
};

extern int protocol_class_register_ops(unsigned int protocol,
				       struct adapter_protocol_class_ops *ops, void *data) __weak;

static struct protocol_qc_data g_protocol_qc_data[PROTOCOL_QC_CLASS_MAX];

int protocol_class_qc3_check_class_type(unsigned int idx, int *type)
{
	struct protocol_qc_data *qc;

	if (idx >= PROTOCOL_QC_CLASS_MAX)
		return -1;

	qc = &g_protocol_qc_data[idx];
	if (!qc || !qc->ops || !qc->ops->qc3_check_class_type)
		return -1;

	return qc->ops->qc3_check_class_type(type, qc->data);
}
EXPORT_SYMBOL(protocol_class_qc3_check_class_type);

int protocol_class_qc_get_qc_type(unsigned int idx, int *type)
{
	struct protocol_qc_data *qc;

	if (idx >= PROTOCOL_QC_CLASS_MAX)
		return -1;

	qc = &g_protocol_qc_data[idx];
	if (!qc || !qc->ops || !qc->ops->get_qc_type)
		return -1;

	return qc->ops->get_qc_type(type, qc->data);
}
EXPORT_SYMBOL(protocol_class_qc_get_qc_type);

int protocol_class_qc_set_volt(unsigned int idx, int volt)
{
	struct protocol_qc_data *qc;

	if (idx >= PROTOCOL_QC_CLASS_MAX)
		return -1;

	qc = &g_protocol_qc_data[idx];
	if (!qc || !qc->ops || !qc->ops->set_volt)
		return -1;

	return qc->ops->set_volt(qc->data, volt);
}
EXPORT_SYMBOL(protocol_class_qc_set_volt);

int protocol_class_qc_set_volt_cmd(unsigned int idx, int cmd)
{
	struct protocol_qc_data *qc;

	if (idx >= PROTOCOL_QC_CLASS_MAX)
		return -1;

	qc = &g_protocol_qc_data[idx];
	if (!qc || !qc->ops || !qc->ops->set_volt_cmd)
		return -1;

	return qc->ops->set_volt_cmd(qc->data, cmd);
}
EXPORT_SYMBOL(protocol_class_qc_set_volt_cmd);

int protocol_class_qc_register_ops(unsigned int idx, struct protocol_class_qc_ops *ops, void *data)
{
	if (idx >= PROTOCOL_QC_CLASS_MAX || !ops)
		return -1;

	g_protocol_qc_data[idx].ops = ops;
	g_protocol_qc_data[idx].data = data;

	return 0;
}
EXPORT_SYMBOL(protocol_class_qc_register_ops);

static int protocol_class_qc_get_adapter_type(void *data, int *type)
{
	struct protocol_qc_data *qc = &g_protocol_qc_data[0];

	if (!qc->ops || !qc->ops->get_qc_type)
		return -1;

	return qc->ops->get_qc_type(type, qc->data);
}

/* QC adapters only take a voltage request, the current is not passed on. */
static int protocol_class_qc_set_volt_and_curr(void *data, int volt, int curr)
{
	struct protocol_qc_data *qc = &g_protocol_qc_data[0];

	if (!qc->ops || !qc->ops->set_volt)
		return -1;

	return qc->ops->set_volt(qc->data, volt);
}

struct adapter_protocol_class_ops g_protocol_qc_ops = {
	.get_adapter_type = protocol_class_qc_get_adapter_type,
	.set_adapter_volt_and_curr = protocol_class_qc_set_volt_and_curr,
};

static int protocol_qc_class_probe(struct platform_device *pdev)
{
	return protocol_class_register_ops(PROTOCOL_CLASS_QC, &g_protocol_qc_ops, NULL);
}

static void protocol_qc_class_remove(struct platform_device *pdev)
{
}

static void protocol_qc_class_shutdown(struct platform_device *pdev)
{
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,protocol_qc" },
	{ },
};

static struct platform_driver protocol_qc_class_driver = {
	.driver = {
		.name = "protocol_qc_class",
		.owner = THIS_MODULE,
		.of_match_table = match_table,
	},
	.probe = protocol_qc_class_probe,
	.remove = protocol_qc_class_remove,
	.shutdown = protocol_qc_class_shutdown,
};

module_platform_driver(protocol_qc_class_driver);

MODULE_DESCRIPTION("protocol qc class");
MODULE_AUTHOR("muxinyi1@xiaomi.com");
MODULE_LICENSE("GPL v2");
