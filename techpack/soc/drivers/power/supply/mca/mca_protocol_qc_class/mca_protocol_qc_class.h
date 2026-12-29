/* SPDX-License-Identifier: GPL-2.0-only */
/* QC protocol class: QC charger drivers register QC ops per slot. */
#ifndef __MCA_PROTOCOL_QC_CLASS_H__
#define __MCA_PROTOCOL_QC_CLASS_H__

#include <linux/stddef.h>

#define PROTOCOL_QC_CLASS_MAX	2

struct protocol_class_qc_ops {
	int (*get_qc_type)(int *type, void *data);
	int (*set_volt)(void *data, int volt);
	int (*set_volt_cmd)(void *data, int cmd);
	int (*qc3_check_class_type)(int *type, void *data);
};

static_assert(offsetof(struct protocol_class_qc_ops, qc3_check_class_type) == 0x18);
static_assert(sizeof(struct protocol_class_qc_ops) == 0x20);

int protocol_class_qc_register_ops(unsigned int idx, struct protocol_class_qc_ops *ops, void *data);
int protocol_class_qc3_check_class_type(unsigned int idx, int *type);
int protocol_class_qc_get_qc_type(unsigned int idx, int *type);
int protocol_class_qc_set_volt(unsigned int idx, int volt);
int protocol_class_qc_set_volt_cmd(unsigned int idx, int cmd);

#endif
