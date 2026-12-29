// SPDX-License-Identifier: GPL-2.0-only

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <soc/qcom/socinfo.h>
#include "hwid.h"

/* Set by the bootloader through bootconfig (hwid.<name>=). */
static uint project;
module_param(project, uint, 0444);
MODULE_PARM_DESC(project, "xiaomi project serial num predefine");

static uint hwid_value;
module_param(hwid_value, uint, 0444);
MODULE_PARM_DESC(hwid_value, "xiaomi hwid value correspondingly different build");

static uint project_adc;
module_param(project_adc, uint, 0444);
MODULE_PARM_DESC(project_adc, "xiaomi adc value of project resistance");

static uint build_adc;
module_param(build_adc, uint, 0444);
MODULE_PARM_DESC(build_adc, "xiaomi adc value of build resistance");

/* Product names indexed by project - 1, per SoC id. */
static const char * const soc457_names[] = {
	"zeus", "cupid", "katyusha", "ingres", "zizhan", "thor", "loki",
	"unicorn", "ziyi", "diting", "caiwei", "mayfly",
};

static const char * const soc519_names[] = {
	"nuwa", "fuxi", "wangshu", "socrates", "ishtar", "babylon",
};

static const char * const soc557_names[] = {
	"shennong", "houji", "manet", "aurora", "suiren", "ruyi", "goku",
};

static const char * const soc618_names[] = {
	"haotian", "dada", "miro", "xuanyuan", "bixi", "nirvana", "onyx",
	"luming",
};

static const char * const soc660_names[] = {
	"popsicle", "pudding", "pandora", "myron", "nezha", "pecan", "pixiu",
	"byron", "athens", "shuntian", "songyuan",
};

static const struct {
	int soc_id;
	const char * const *names;
	unsigned int count;
} hwid_products[] = {
	{ 457, soc457_names, ARRAY_SIZE(soc457_names) },
	{ 519, soc519_names, ARRAY_SIZE(soc519_names) },
	{ 557, soc557_names, ARRAY_SIZE(soc557_names) },
	{ 618, soc618_names, ARRAY_SIZE(soc618_names) },
	{ 660, soc660_names, ARRAY_SIZE(soc660_names) },
};

const char *product_name_get(void)
{
	int id = socinfo_get_id();
	int i;

	for (i = 0; i < ARRAY_SIZE(hwid_products); i++)
		if (hwid_products[i].soc_id == id &&
		    project - 1 < hwid_products[i].count)
			return hwid_products[i].names[project - 1];

	return "unknown";
}
EXPORT_SYMBOL(product_name_get);

uint32_t get_hw_project_adc(void)
{
	return project_adc;
}
EXPORT_SYMBOL(get_hw_project_adc);

uint32_t get_hw_build_adc(void)
{
	return build_adc;
}
EXPORT_SYMBOL(get_hw_build_adc);

uint32_t get_hw_version_platform(void)
{
	return project;
}
EXPORT_SYMBOL(get_hw_version_platform);

uint32_t get_hw_id_value(void)
{
	return hwid_value;
}
EXPORT_SYMBOL(get_hw_id_value);

/* hwid_value: country [31:20], major [31:16], build [19:16], minor [15:0]. */
uint32_t get_hw_country_version(void)
{
	return hwid_value >> 20;
}
EXPORT_SYMBOL(get_hw_country_version);

uint32_t get_hw_version_major(void)
{
	return hwid_value >> 16;
}
EXPORT_SYMBOL(get_hw_version_major);

uint32_t get_hw_version_minor(void)
{
	return hwid_value & 0xffff;
}
EXPORT_SYMBOL(get_hw_version_minor);

uint32_t get_hw_version_build(void)
{
	return (hwid_value >> 16) & 0xf;
}
EXPORT_SYMBOL(get_hw_version_build);

MODULE_DESCRIPTION("Hardware ID values passed by the bootloader");
MODULE_LICENSE("GPL");
