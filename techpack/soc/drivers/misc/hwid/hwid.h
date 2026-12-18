/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Interface of the prebuilt hwid module. The values match the prebuilt
 * vendor modules.
 */
#ifndef __HWID_H__
#define __HWID_H__

#include <linux/types.h>

#define HARDWARE_PROJECT_P2	1
#define HARDWARE_PROJECT_P3	2
#define HARDWARE_PROJECT_Q200	3
#define HARDWARE_PROJECT_P11U	4
#define HARDWARE_PROJECT_P1	5
#define HARDWARE_PROJECT_BSP4001	6
#define HARDWARE_PROJECT_P8	7
#define HARDWARE_PROJECT_BYRON	8
#define HARDWARE_PROJECT_Q11	9
#define HARDWARE_PROJECT_SONGYUAN	11

enum hw_country_version {
	CountryCN = 0,
	CountryGlobal = 1,
	CountryIndia = 2,
};

uint32_t get_hw_version_platform(void);
uint32_t get_hw_version_major(void);
uint32_t get_hw_version_minor(void);
uint32_t get_hw_country_version(void);

#endif
