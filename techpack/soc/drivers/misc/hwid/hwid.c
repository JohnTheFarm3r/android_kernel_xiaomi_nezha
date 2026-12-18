// SPDX-License-Identifier: GPL-2.0-only
/* Link-time stand-in for the prebuilt hwid module. Not installed on the device. */
#include <linux/module.h>
#include "hwid.h"

uint32_t get_hw_version_platform(void)
{
	return 0;
}
EXPORT_SYMBOL(get_hw_version_platform);

uint32_t get_hw_version_major(void)
{
	return 0;
}
EXPORT_SYMBOL(get_hw_version_major);

uint32_t get_hw_version_minor(void)
{
	return 0;
}
EXPORT_SYMBOL(get_hw_version_minor);

uint32_t get_hw_country_version(void)
{
	return CountryCN;
}
EXPORT_SYMBOL(get_hw_country_version);

MODULE_DESCRIPTION("hwid interface");
MODULE_LICENSE("GPL");
