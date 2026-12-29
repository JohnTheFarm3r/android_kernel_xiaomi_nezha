/* SPDX-License-Identifier: GPL-2.0-only */
/* Interface of the mca_hwid module */
#ifndef __MCA_HWID_H__
#define __MCA_HWID_H__

#include <linux/types.h>

/*
 * Member names and types are part of the mca_get_hwid_info symbol version.
 * product_adc holds the project ADC value.
 */
struct mca_hwid {
	uint32_t platform_version;
	uint32_t country_version;
	uint32_t major_version;
	uint32_t minor_version;
	uint32_t build_version;
	uint32_t build_adc;
	uint32_t product_adc;
	uint32_t hwid_value;
	const char *product_name;
};

const struct mca_hwid *mca_get_hwid_info(void);

#endif
