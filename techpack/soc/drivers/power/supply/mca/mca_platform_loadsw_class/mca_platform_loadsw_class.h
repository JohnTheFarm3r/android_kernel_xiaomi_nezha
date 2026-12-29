/* SPDX-License-Identifier: GPL-2.0-only */
/* Load switch class: load switch ICs register their ops per role. */
#ifndef __MCA_PLATFORM_LOADSW_CLASS_H__
#define __MCA_PLATFORM_LOADSW_CLASS_H__

#include <linux/stddef.h>
#include <linux/types.h>

#define LOADSW_ROLE_MASTER	0
#define LOADSW_ROLE_SLAVE	1
#define LOADSW_ROLE_MAX		2

struct platform_class_loadsw_ops {
	int (*loadsw_get_present)(bool *present, void *data);
	int (*loadsw_get_ibat_limit)(int *ibat_limit, void *data);
	int (*loadsw_set_ibat_limit)(int val, void *data);
	int (*loadsw_set_lowpower_mode)(bool mode, void *data);
	int (*loadsw_get_lowpower_mode)(bool *mode, void *data);
};

static_assert(sizeof(struct platform_class_loadsw_ops) == 0x28);

int platform_class_loadsw_register_ops(unsigned int role, struct platform_class_loadsw_ops *ops,
				       void *data);
int platform_class_loadsw_get_present(unsigned int role, bool *present);
int platform_class_loadsw_get_ibat_limit(unsigned int role, int *ibat_limit);
int platform_class_loadsw_set_ibat_limit(unsigned int role, int val);
int platform_class_loadsw_set_lowpower_mode(unsigned int role, bool mode);
int platform_class_loadsw_get_lowpower_mode(unsigned int role, bool *mode);

#endif
