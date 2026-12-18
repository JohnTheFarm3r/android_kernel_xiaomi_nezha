/* SPDX-License-Identifier: GPL-2.0-only */
/* Interface of the prebuilt mca_sysfs module */
#ifndef __MCA_SYSFS_H__
#define __MCA_SYSFS_H__

#include <linux/device.h>

#define SYSFS_DEV_3	"typec"

struct mca_sysfs_attr_info {
	struct device_attribute attr;
	int sysfs_attr_name;
};

#define mca_sysfs_attr_ro(_func, _mode, _type, _name) \
{ \
	.attr = __ATTR(_name, _mode, _func##_show, NULL), \
	.sysfs_attr_name = _type, \
}

#define mca_sysfs_attr_rw(_func, _mode, _type, _name) \
{ \
	.attr = __ATTR(_name, _mode, _func##_show, _func##_store), \
	.sysfs_attr_name = _type, \
}

int mca_sysfs_create_files(const char *dev_name,
			   struct mca_sysfs_attr_info *attr_info, int size);
struct mca_sysfs_attr_info *
mca_sysfs_lookup_attr(const char *name, struct mca_sysfs_attr_info *attr_info,
		      int size);

#endif
