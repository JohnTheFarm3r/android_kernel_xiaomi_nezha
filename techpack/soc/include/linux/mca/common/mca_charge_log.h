/* SPDX-License-Identifier: GPL-2.0-only */
/* Charge log hooks and time helpers of the mca_log module */
#ifndef __MCA_CHARGE_LOG_H__
#define __MCA_CHARGE_LOG_H__

#include <linux/types.h>

#define MCA_LOG_CHARGE_LOG_MAX	8

struct rtc_time;

/* Member names and types are part of the exported symbol versions. */
struct mca_log_charge_log_ops {
	int (*dump_log_head)(void *data, char *buf, int size);
	int (*dump_log_context)(void *data, char *buf, int size);
};

void mca_log_charge_log_register(int type, struct mca_log_charge_log_ops *ops,
				 void *data);
int mca_log_get_charge_boot_mode(void);
void mca_log_get_rtc_time(struct rtc_time *tm);

#endif
