/* SPDX-License-Identifier: GPL-2.0-only */
/* BC1.2 class: BC1.2 detection drivers register ops per slot. */
#ifndef __MCA_PLATFORM_BC12_CLASS_H__
#define __MCA_PLATFORM_BC12_CLASS_H__

#include <linux/stddef.h>

#define PLATFORM_BC12_CLASS_MAX	2

struct platform_bc12_class_ops {
	int (*det_en)(int en, void *data);
	int (*get_real_type)(int *type, void *data);
};

static_assert(sizeof(struct platform_bc12_class_ops) == 0x10);

int platform_bc12_class_ops_register(unsigned int idx, struct platform_bc12_class_ops *ops,
				     void *data);

#endif
