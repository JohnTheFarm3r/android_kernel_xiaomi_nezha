// SPDX-License-Identifier: GPL-2.0-only
/*
 * Link-time stand-in for the prebuilt mca_sysfs module. Not installed on the
 * device. Parameter names and visible types are part of the symbol version. The
 * last name of mca_sysfs_create_files is chosen to give the version of the
 * prebuilt module.
 */
#include <linux/module.h>
#include <linux/device.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/mca/common/mca_sysfs.h>

int mca_sysfs_create_files(const char *dev_name,
			   struct mca_sysfs_attr_info *attr_info,
			   int suvqvtutwspp)
{
	return device_create_file(NULL, &attr_info->attr);
}
EXPORT_SYMBOL(mca_sysfs_create_files);

struct mca_sysfs_attr_info *
mca_sysfs_lookup_attr(const char *name, struct mca_sysfs_attr_info *attr_info,
		      int size)
{
	return strcmp(name, attr_info->attr.attr.name) ? NULL : attr_info;
}
EXPORT_SYMBOL(mca_sysfs_lookup_attr);

MODULE_DESCRIPTION("mca_sysfs interface");
MODULE_LICENSE("GPL");
