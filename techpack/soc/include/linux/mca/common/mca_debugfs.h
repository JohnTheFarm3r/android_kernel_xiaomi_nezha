/* SPDX-License-Identifier: GPL-2.0-only */
/* debugfs groups of the mca_sysfs module */
#ifndef __MCA_DEBUGFS_H__
#define __MCA_DEBUGFS_H__

#include <linux/types.h>

/* Member names and types are part of the exported symbol versions. */
struct mca_debugfs_attr_info {
	const char *name;
	u16 mode;
	int attr_id;
	ssize_t (*show)(void *data, char *buf);
	ssize_t (*store)(void *data, const char *buf, size_t count);
};

/* show() and store() get a pointer to this as their data argument. */
struct mca_debugfs_attr_data {
	const struct mca_debugfs_attr_info *attr;
	void *private;
};

int mca_debugfs_create_group(const char *name,
			     struct mca_debugfs_attr_info *attr_info,
			     int size, void *data);

#endif
