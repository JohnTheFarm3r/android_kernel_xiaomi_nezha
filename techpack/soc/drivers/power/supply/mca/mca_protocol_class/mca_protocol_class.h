/* SPDX-License-Identifier: GPL-2.0-only */
/* Adapter protocol class: protocol drivers register adapter ops per protocol slot. */
#ifndef __MCA_PROTOCOL_CLASS_H__
#define __MCA_PROTOCOL_CLASS_H__

#include <linux/stddef.h>

#define PROTOCOL_CLASS_MAX	6

struct adapter_power_cap_info;
struct adapter_vendor_info;
struct adapter_power_curve;

struct adapter_protocol_class_ops {
	int (*det_adapter_type)(void *data, int en);
	int (*set_adapter_verified)(void *data, int verified);
	int (*get_adapter_verified)(void *data, int *verified);
	int (*get_adapter_type)(void *data, int *type);
	int (*get_adapter_max_power)(void *data, unsigned int *max_power);
	int (*get_adapter_power_cap)(void *data, struct adapter_power_cap_info *cap);
	int (*set_adapter_volt_and_curr)(void *data, int volt, int curr);
	int (*get_adapter_volt_and_curr)(void *data, int *volt, int *curr);
	int (*get_adapter_pps_ptf)(void *data, int *pps_ptf);
	int (*get_adapter_info)(void *data, struct adapter_vendor_info *info);
	int (*get_adapter_power_curve)(void *data, struct adapter_power_curve *curve);
	int (*get_adapter_pwr_max_power)(void *data, unsigned int *max_power);
};

static_assert(offsetof(struct adapter_protocol_class_ops, get_adapter_power_cap) == 0x28);
static_assert(offsetof(struct adapter_protocol_class_ops, get_adapter_pwr_max_power) == 0x58);
static_assert(sizeof(struct adapter_protocol_class_ops) == 0x60);

int protocol_class_register_ops(unsigned int protocol, struct adapter_protocol_class_ops *ops,
				void *data);
int protocol_class_det_adapter_type(unsigned int protocol, int en);
int protocol_class_set_adapter_verified(unsigned int protocol, int verified);
int protocol_class_get_adapter_verified(unsigned int protocol, int *verified);
int protocol_class_get_adapter_type(unsigned int protocol, unsigned int *value);
int protocol_class_get_adapter_max_power(unsigned int protocol, unsigned int *max_power);
int protocol_class_get_adapter_power_cap(unsigned int protocol, struct adapter_power_cap_info *cap);
int protocol_class_set_adapter_volt_and_curr(unsigned int protocol, int volt, int curr);
int protocol_class_get_adapter_volt_and_curr(unsigned int protocol, int *volt, int *curr);
int protocol_class_get_adapter_pps_ptf(unsigned int protocol, int *pps_ptf);
int protocol_class_get_adapter_info(unsigned int protocol, struct adapter_vendor_info *info);
int protocol_class_get_adapter_power_curve(unsigned int protocol,
					   struct adapter_power_curve *curve);
int protocol_class_get_adapter_pwr_max_power(unsigned int protocol, unsigned int *max_power);

#endif
