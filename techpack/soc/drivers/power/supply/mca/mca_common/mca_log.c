// SPDX-License-Identifier: GPL-2.0-only
/* Link-time stand-in for the prebuilt mca_log module. Not installed on the device. */
#include <linux/module.h>
#include <linux/mca/common/mca_log.h>

void __mca_log_err(const char *format, ...)
{
}
EXPORT_SYMBOL(__mca_log_err);

void __mca_log_info(const char *format, ...)
{
}
EXPORT_SYMBOL(__mca_log_info);

void __mca_log_debug(const char *format, ...)
{
}
EXPORT_SYMBOL(__mca_log_debug);

MODULE_DESCRIPTION("mca_log interface");
MODULE_LICENSE("GPL");
