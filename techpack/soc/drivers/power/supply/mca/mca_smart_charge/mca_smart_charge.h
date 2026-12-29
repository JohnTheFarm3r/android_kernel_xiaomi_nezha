/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Interface between the smart charging policy and the charging strategies that
 * apply its limits.
 */
#ifndef __MCA_SMART_CHARGE_H__
#define __MCA_SMART_CHARGE_H__

#include <linux/types.h>

enum mca_smartchg_if_type {
	MCA_SMARTCHG_IF_BUCK,
	MCA_SMARTCHG_IF_WLS_BUCK,
	MCA_SMARTCHG_IF_QUICK,
	MCA_SMARTCHG_IF_WLS_QUICK,
	MCA_SMARTCHG_IF_JEITA,
	MCA_SMARTCHG_IF_THERMAL,
	MCA_SMARTCHG_IF_MAX,
};

struct mca_smartchg_if_ops {
	int type;
	void *data;
	int (*set_delta_fv)(void *data, int fv);
	int (*set_delta_ichg)(void *data, int ichg);
	int (*set_fcc)(void *data, int fcc);
	int (*soc_limit_sts)(void *data, int sts);
	int (*pwr_boost_sts)(void *data, int sts);
	int (*super_sts)(void *data, int sts);
	int (*quiet_sts)(void *data, int sts);
	int (*update_baa_para)(void *data, u8 *para, int wired_cnt, int wls_cnt);
	void *reserved;
};

struct smart_charge_info;

int mca_smartchg_if_ops_register(struct mca_smartchg_if_ops *ops);
void mca_smartchg_set_scene(int scene);
int mca_smartchg_get_scene(void);
void mca_smartchg_set_board_temp(int board_temp);
int mca_smartchg_get_board_temp(void);
int mca_smartchg_is_extreme_cold_enabled(void);
int mca_smartchg_get_limit_soc(void);
int mca_smartchg_set_batt_emerg_soc_limit(int soc);
void start_smart_bypass_hold_timer(struct smart_charge_info *info);

#endif /* __MCA_SMART_CHARGE_H__ */
