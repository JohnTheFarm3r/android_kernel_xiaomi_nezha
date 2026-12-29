// SPDX-License-Identifier: GPL-2.0-only
/*
 * Hardware id for the mca charging modules: the values of the hwid module,
 * read on the first call and kept for later calls.
 */
#include <linux/module.h>
#include <linux/slab.h>
#include <linux/mca/common/mca_hwid.h>
#include <linux/mca/common/mca_log.h>
#include "hwid.h"

#define MCA_LOG_TAG "mca_hwid"

static struct mca_hwid *phwid;

const struct mca_hwid *mca_get_hwid_info(void)
{
	if (phwid)
		return phwid;

	phwid = kzalloc(sizeof(*phwid), GFP_KERNEL);
	if (!phwid) {
		mca_log_err("kzalloc phwid failed\n");
		return NULL;
	}

	phwid->platform_version = get_hw_version_platform();
	phwid->country_version = get_hw_country_version();
	phwid->major_version = get_hw_version_major();
	phwid->minor_version = get_hw_version_minor();
	phwid->build_version = get_hw_version_build();
	phwid->product_adc = get_hw_project_adc();
	phwid->build_adc = get_hw_build_adc();
	phwid->hwid_value = get_hw_id_value();
	phwid->product_name = product_name_get();

	mca_log_info("platform_version: %d, country_version: %d, major_version: %d, minor_version: %d, build_version: %d",
		     phwid->platform_version, phwid->country_version, phwid->major_version,
		     phwid->minor_version, phwid->build_version);

	return phwid;
}
EXPORT_SYMBOL(mca_get_hwid_info);

MODULE_DESCRIPTION("mca get hwid info");
MODULE_AUTHOR("wangyun5@xiaomi.com");
MODULE_LICENSE("GPL v2");
