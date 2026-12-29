/* SPDX-License-Identifier: GPL-2.0-only */
/* Operations a charging strategy registers with mca_charge_interface */
#ifndef __MCA_CHARGE_INTERFACE_H__
#define __MCA_CHARGE_INTERFACE_H__

#include <linux/build_bug.h>
#include <linux/stddef.h>

struct mca_charge_if_ops {
	const char *type_name;
	void *data;
	int (*set_input_suspend)(const char *user, char *value, void *data);
	int (*get_input_suspend)(char *buf, void *data);
	int (*set_chg_en)(const char *user, unsigned int value, void *data);
	int (*get_chg_en)(char *buf, void *data);
	int (*set_input_cur)(const char *user, char *value, void *data);
	int (*get_input_cur)(char *buf, void *data);
	int (*set_chg_cur)(const char *user, char *value, void *data);
	int (*get_chg_cur)(char *buf, void *data);
	int (*set_power_limit)(const char *user, unsigned int value, void *data);
	int (*get_power_limit)(char *buf, void *data);
	int (*set_ship_mode)(const char *user, unsigned int value, void *data);
	int (*get_ship_mode)(char *buf, void *data);
};

static_assert(offsetof(struct mca_charge_if_ops, get_ship_mode) == 0x68);
static_assert(sizeof(struct mca_charge_if_ops) == 0x70);

int mca_charge_if_ops_register(struct mca_charge_if_ops *ops);

#endif
