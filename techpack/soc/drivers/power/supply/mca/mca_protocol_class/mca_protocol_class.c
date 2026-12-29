// SPDX-License-Identifier: GPL-2.0-only
/*
 * Adapter protocol class. Protocol drivers register a struct adapter_protocol_class_ops
 * and their private data per protocol slot, charging strategies query and set
 * the adapter through the exported calls by slot.
 */
#include <linux/module.h>
#include <linux/platform_device.h>

#include "mca_protocol_class.h"

struct protocol_class_data {
	struct adapter_protocol_class_ops *ops;
	void *data;
};

static struct protocol_class_data g_protocol_class_data[PROTOCOL_CLASS_MAX];

static struct protocol_class_data *protocol_class_get_data(unsigned int protocol)
{
	if (protocol >= PROTOCOL_CLASS_MAX)
		return NULL;

	return &g_protocol_class_data[protocol];
}

int protocol_class_register_ops(unsigned int protocol, struct adapter_protocol_class_ops *ops,
				void *data)
{
	if (protocol >= PROTOCOL_CLASS_MAX || !ops)
		return -1;

	g_protocol_class_data[protocol].ops = ops;
	g_protocol_class_data[protocol].data = data;

	return 0;
}
EXPORT_SYMBOL(protocol_class_register_ops);

int protocol_class_set_adapter_verified(unsigned int protocol, int verified)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->set_adapter_verified)
		return -1;

	return pdata->ops->set_adapter_verified(pdata->data, verified);
}
EXPORT_SYMBOL(protocol_class_set_adapter_verified);

int protocol_class_get_adapter_verified(unsigned int protocol, int *verified)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_verified)
		return -1;

	return pdata->ops->get_adapter_verified(pdata->data, verified);
}
EXPORT_SYMBOL(protocol_class_get_adapter_verified);

int protocol_class_get_adapter_max_power(unsigned int protocol, unsigned int *max_power)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_max_power)
		return -1;

	return pdata->ops->get_adapter_max_power(pdata->data, max_power);
}
EXPORT_SYMBOL(protocol_class_get_adapter_max_power);

int protocol_class_get_adapter_pwr_max_power(unsigned int protocol, unsigned int *max_power)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_pwr_max_power)
		return -1;

	return pdata->ops->get_adapter_pwr_max_power(pdata->data, max_power);
}
EXPORT_SYMBOL(protocol_class_get_adapter_pwr_max_power);

int protocol_class_det_adapter_type(unsigned int protocol, int en)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->det_adapter_type)
		return -1;

	return pdata->ops->det_adapter_type(pdata->data, en);
}
EXPORT_SYMBOL(protocol_class_det_adapter_type);

int protocol_class_get_adapter_type(unsigned int protocol, unsigned int *value)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_type)
		return -1;

	return pdata->ops->get_adapter_type(pdata->data, (int *)value);
}
EXPORT_SYMBOL(protocol_class_get_adapter_type);

int protocol_class_get_adapter_power_cap(unsigned int protocol, struct adapter_power_cap_info *cap)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_power_cap)
		return -1;

	return pdata->ops->get_adapter_power_cap(pdata->data, cap);
}
EXPORT_SYMBOL(protocol_class_get_adapter_power_cap);

int protocol_class_set_adapter_volt_and_curr(unsigned int protocol, int volt, int curr)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->set_adapter_volt_and_curr)
		return -1;

	return pdata->ops->set_adapter_volt_and_curr(pdata->data, volt, curr);
}
EXPORT_SYMBOL(protocol_class_set_adapter_volt_and_curr);

int protocol_class_get_adapter_volt_and_curr(unsigned int protocol, int *volt, int *curr)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_volt_and_curr)
		return -1;

	return pdata->ops->get_adapter_volt_and_curr(pdata->data, volt, curr);
}
EXPORT_SYMBOL(protocol_class_get_adapter_volt_and_curr);

int protocol_class_get_adapter_pps_ptf(unsigned int protocol, int *pps_ptf)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_pps_ptf)
		return -1;

	return pdata->ops->get_adapter_pps_ptf(pdata->data, pps_ptf);
}
EXPORT_SYMBOL(protocol_class_get_adapter_pps_ptf);

int protocol_class_get_adapter_info(unsigned int protocol, struct adapter_vendor_info *info)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_info)
		return -1;

	return pdata->ops->get_adapter_info(pdata->data, info);
}
EXPORT_SYMBOL(protocol_class_get_adapter_info);

int protocol_class_get_adapter_power_curve(unsigned int protocol, struct adapter_power_curve *curve)
{
	struct protocol_class_data *pdata = protocol_class_get_data(protocol);

	if (!pdata || !pdata->ops || !pdata->ops->get_adapter_power_curve)
		return -1;

	return pdata->ops->get_adapter_power_curve(pdata->data, curve);
}
EXPORT_SYMBOL(protocol_class_get_adapter_power_curve);

static struct platform_driver protocol_class_driver = {
	.driver = {
		.name = "protocol_class",
	},
};

module_platform_driver(protocol_class_driver);

MODULE_DESCRIPTION("mca protocol class");
MODULE_AUTHOR("getian@xiaomi.com");
MODULE_LICENSE("GPL v2");
