/* SPDX-License-Identifier: GPL-2.0-only */
/* Interface of the prebuilt mca_log module */
#ifndef __MCA_LOG_H__
#define __MCA_LOG_H__

#include <linux/types.h>

__printf(1, 2) void __mca_log_err(const char *format, ...);
__printf(1, 2) void __mca_log_info(const char *format, ...);
__printf(1, 2) void __mca_log_debug(const char *format, ...);

#define mca_log_err(fmt, ...) \
	__mca_log_err("[" MCA_LOG_TAG "]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define mca_log_info(fmt, ...) \
	__mca_log_info("[" MCA_LOG_TAG "]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)
#define mca_log_debug(fmt, ...) \
	__mca_log_debug("[" MCA_LOG_TAG "]%s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

#endif
