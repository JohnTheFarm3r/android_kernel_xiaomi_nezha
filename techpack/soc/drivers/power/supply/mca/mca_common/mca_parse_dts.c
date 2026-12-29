// SPDX-License-Identifier: GPL-2.0-only
/*
 * Device tree property readers for the mca charging modules: each logs the
 * value read, or falls back to a default and logs the failure.
 */
#include <linux/module.h>
#include <linux/of.h>
#include <linux/rtc.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_parse_dts.h>

#define MCA_LOG_TAG "mca_dts"

int mca_parse_dts_u8(const struct device_node *np, const char *prop, u8 *data,
		     u8 default_value)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_u8(np, prop, data)) {
		*data = default_value;
		mca_log_err("prop %s read fail, set default %u\n", prop, default_value);
		return -EINVAL;
	}

	mca_log_debug("prop %s=%u\n", prop, *data);
	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_u8);

int mca_parse_dts_u32(const struct device_node *np, const char *prop, u32 *data,
		      u32 default_value)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_u32(np, prop, data)) {
		*data = default_value;
		mca_log_err("prop %s read fail, set default %u\n", prop, default_value);
		return -EINVAL;
	}

	mca_log_debug("prop %s=%u\n", prop, *data);
	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_u32);

int mca_parse_dts_s32(const struct device_node *np, const char *prop, s32 *data,
		      s32 default_value)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_s32(np, prop, data)) {
		*data = default_value;
		mca_log_err("prop %s read fail, set default %d\n", prop, default_value);
		return -EINVAL;
	}

	mca_log_debug("prop %s=%d\n", prop, *data);
	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_s32);

int mca_parse_dts_u8_array(const struct device_node *np, const char *prop, u8 *data,
			   u16 len)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_u8_array(np, prop, data, len)) {
		mca_log_err("prop %s read fail, array len %d\n", prop, len);
		return -EINVAL;
	}

	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_u8_array);

int mca_parse_dts_u32_array(const struct device_node *np, const char *prop, u32 *data,
			    u32 len)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_u32_array(np, prop, data, len)) {
		mca_log_err("prop %s read fail, array len %d\n", prop, len);
		return -EINVAL;
	}

	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_u32_array);

int mca_parse_dts_u8_count(const struct device_node *np, const char *prop,
			   u32 row, u32 col)
{
	int count;

	if (!np || !prop) {
		mca_log_err("np or prop is null\n");
		return -EINVAL;
	}

	count = of_property_count_u8_elems(np, prop);
	if (count < 1 || count > row * col || count % col) {
		mca_log_err("prop %s length read fail\n", prop);
		return -EINVAL;
	}

	mca_log_debug("prop %s length=%d\n", prop, count);
	return count;
}
EXPORT_SYMBOL(mca_parse_dts_u8_count);

int mca_parse_dts_u32_count(const struct device_node *np, const char *prop,
			    u32 row, u32 col)
{
	int count;

	if (!np || !prop) {
		mca_log_err("np or prop is null\n");
		return -EINVAL;
	}

	count = of_property_count_u32_elems(np, prop);
	if (count < 1 || count > row * col || count % col) {
		mca_log_err("prop %s length read fail\n", prop);
		return -EINVAL;
	}

	mca_log_debug("prop %s length=%d\n", prop, count);
	return count;
}
EXPORT_SYMBOL(mca_parse_dts_u32_count);

int mca_parse_dts_u32_index(const struct device_node *np, const char *prop, int index,
			    u32 *data)
{
	if (!np || !prop || !data) {
		mca_log_err("np or prop or data is null\n");
		return -EINVAL;
	}

	if (of_property_read_u32_index(np, prop, index, data)) {
		mca_log_err("prop %s[%d] read fail\n", prop, index);
		return -EINVAL;
	}

	mca_log_debug("prop %s[%d]=%u\n", prop, index, *data);
	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_u32_index);

int mca_parse_dts_string(const struct device_node *np, const char *prop,
			 const char **out)
{
	if (!np || !prop || !out) {
		mca_log_err(" np or prop or out is null\n");
		return -EINVAL;
	}

	if (of_property_read_string(np, prop, out)) {
		mca_log_err("prop %s read fail\n", prop);
		return -EINVAL;
	}

	mca_log_debug("prop %s=%s\n", prop, *out);
	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_string);

int mca_parse_dts_string_index(const struct device_node *np, const char *prop,
			       int index, const char **out)
{
	if (!np || !prop || !out) {
		mca_log_err("np or prop or out is null\n");
		return -EINVAL;
	}

	if (of_property_read_string_index(np, prop, index, out) < 0) {
		mca_log_err("prop %s[%d] read fail\n", prop, index);
		return -EINVAL;
	}

	return 0;
}
EXPORT_SYMBOL(mca_parse_dts_string_index);

int mca_parse_dts_count_strings(const struct device_node *np, const char *prop,
				u32 row, u32 col)
{
	int count;

	if (!np || !prop) {
		mca_log_err("np or prop is null\n");
		return -EINVAL;
	}

	count = of_property_count_strings(np, prop);
	if (count < 1 || count > row * col || count % col) {
		mca_log_err("prop %s length read fail\n", prop);
		return -EINVAL;
	}

	mca_log_debug("prop %s length=%d\n", prop, count);
	return count;
}
EXPORT_SYMBOL(mca_parse_dts_count_strings);

int mca_parse_dts_string_array(const struct device_node *np, const char *prop,
			       int *data, u32 row, u32 col)
{
	const char *str = NULL;
	int count, i;

	count = mca_parse_dts_count_strings(np, prop, row, col);
	if (count < 0)
		return -EINVAL;

	for (i = 0; i < count; i++) {
		if (mca_parse_dts_string_index(np, prop, i, &str))
			return -EINVAL;
		if (kstrtoint(str, 0, &data[i]))
			return -EINVAL;
	}

	return count;
}
EXPORT_SYMBOL(mca_parse_dts_string_array);

MODULE_DESCRIPTION("mca parse dts");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
