/* SPDX-License-Identifier: GPL-2.0-only */
/* Interface of the mca_event module */
#ifndef __MCA_EVENT_H__
#define __MCA_EVENT_H__

#include <linux/notifier.h>

#define MCA_EVENT_TYPE_MAX	10

/* Member names and types are part of the exported symbol versions. */
struct mca_event_uevent {
	char *msg;
	int len;
};

void mca_event_block_notify(unsigned int type, unsigned long event, void *data);
int mca_event_block_notify_register(unsigned int type, struct notifier_block *nb);
int mca_event_block_notify_unregister(unsigned int type, struct notifier_block *nb);
void mca_event_report_uevent(struct mca_event_uevent *uevent);
void mca_event_report_multiple_uevent(struct mca_event_uevent *uevent, int num);

#endif
