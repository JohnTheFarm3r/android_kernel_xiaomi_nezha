// SPDX-License-Identifier: GPL-2.0-only
/*
 * USB port moisture detection. Exposes the liquid detection state of the
 * buck charger under hw_monitor/lpd and lets the charger core limit charging
 * while liquid is detected.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "mca_lpd_detect"

enum lpd_attr_list {
	LPD_ENABLE,
	LPD_STATUS,
	LPD_SBU1,
	LPD_SBU2,
	LPD_CC1,
	LPD_CC2,
	LPD_DP,
	LPD_DM,
	LPD_CHARGING,
	LPD_CONTROL,
	LPD_UART_CONTROL,
};

struct mca_lpd {
	struct device *dev;
	int charging_limit;
};

extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;
extern int platform_class_buckchg_ops_get_lpd_enable(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_status(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_sbu1(int role, int *val) __weak;
extern int platform_class_buckchg_ops_set_lpd_sbu1(int role, int val) __weak;
extern int platform_class_buckchg_ops_get_lpd_sbu2(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_cc1(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_cc2(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_dp(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_dm(int role, int *val) __weak;
extern int platform_class_buckchg_ops_get_lpd_control(int role, int *val) __weak;
extern int platform_class_buckchg_ops_set_lpd_control(int role, int val) __weak;
extern int platform_class_buckchg_ops_get_lpd_uart_control(int role, int *val) __weak;
extern int platform_class_buckchg_ops_set_lpd_uart_control(int role, int val) __weak;

static struct mca_lpd *g_lpd;

bool lpd_is_charging_limit(void)
{
	return g_lpd && g_lpd->charging_limit;
}
EXPORT_SYMBOL(lpd_is_charging_limit);

static ssize_t lpd_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf);
static ssize_t lpd_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count);

static struct mca_sysfs_attr_info lpd_sysfs_field_tbl[] = {
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_ENABLE, enable),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_STATUS, lpd_status),
	mca_sysfs_attr_rw(lpd_sysfs, 0664, LPD_SBU1, sbu1),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_SBU2, sbu2),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_CC1, cc1),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_CC2, cc2),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_DP, dp),
	mca_sysfs_attr_ro(lpd_sysfs, 0440, LPD_DM, dm),
	mca_sysfs_attr_rw(lpd_sysfs, 0664, LPD_CHARGING, lpd_charging),
	mca_sysfs_attr_rw(lpd_sysfs, 0664, LPD_CONTROL, lpd_control),
	mca_sysfs_attr_rw(lpd_sysfs, 0664, LPD_UART_CONTROL, uart_control),
};

#define LPD_SYSFS_ATTRS_SIZE ARRAY_SIZE(lpd_sysfs_field_tbl)

static struct attribute *lpd_sysfs_attrs[LPD_SYSFS_ATTRS_SIZE + 1];

static const struct attribute_group lpd_sysfs_attr_group = {
	.attrs = lpd_sysfs_attrs,
};

static ssize_t lpd_sysfs_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct mca_lpd *lpd = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int val = 0;

	info = mca_sysfs_lookup_attr(attr->attr.name, lpd_sysfs_field_tbl, LPD_SYSFS_ATTRS_SIZE);
	if (!info)
		return -1;

	switch (info->sysfs_attr_name) {
	case LPD_ENABLE:
		platform_class_buckchg_ops_get_lpd_enable(0, &val);
		break;
	case LPD_STATUS:
		platform_class_buckchg_ops_get_lpd_status(0, &val);
		break;
	case LPD_SBU1:
		platform_class_buckchg_ops_get_lpd_sbu1(0, &val);
		break;
	case LPD_SBU2:
		platform_class_buckchg_ops_get_lpd_sbu2(0, &val);
		break;
	case LPD_CC1:
		platform_class_buckchg_ops_get_lpd_cc1(0, &val);
		break;
	case LPD_CC2:
		platform_class_buckchg_ops_get_lpd_cc2(0, &val);
		break;
	case LPD_DP:
		platform_class_buckchg_ops_get_lpd_dp(0, &val);
		break;
	case LPD_DM:
		platform_class_buckchg_ops_get_lpd_dm(0, &val);
		break;
	case LPD_CHARGING:
		val = lpd->charging_limit;
		break;
	case LPD_CONTROL:
		platform_class_buckchg_ops_get_lpd_control(0, &val);
		break;
	case LPD_UART_CONTROL:
		platform_class_buckchg_ops_get_lpd_uart_control(0, &val);
		break;
	default:
		return 0;
	}

	return scnprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t lpd_sysfs_store(struct device *dev, struct device_attribute *attr,
			       const char *buf, size_t count)
{
	struct mca_lpd *lpd = dev_get_drvdata(dev);
	struct mca_sysfs_attr_info *info;
	int val;

	info = mca_sysfs_lookup_attr(attr->attr.name, lpd_sysfs_field_tbl, LPD_SYSFS_ATTRS_SIZE);
	if (!info)
		return -1;

	if (!lpd) {
		mca_log_err("%s dev_driverdata is null\n", __func__);
		return -1;
	}

	if (kstrtoint(buf, 10, &val))
		return -EINVAL;

	switch (info->sysfs_attr_name) {
	case LPD_SBU1:
		platform_class_buckchg_ops_set_lpd_sbu1(0, val);
		break;
	case LPD_CHARGING:
		lpd->charging_limit = val;
		break;
	case LPD_CONTROL:
		platform_class_buckchg_ops_set_lpd_control(0, val);
		break;
	case LPD_UART_CONTROL:
		platform_class_buckchg_ops_set_lpd_uart_control(0, val);
		break;
	default:
		break;
	}

	mca_log_info("set the %d ntc = %d\n", info->sysfs_attr_name, val);

	return count;
}

static int mca_lpd_detect_probe(struct platform_device *pdev)
{
	struct mca_lpd *lpd;

	lpd = devm_kzalloc(&pdev->dev, sizeof(*lpd), GFP_KERNEL);
	if (!lpd)
		return -ENOMEM;

	lpd->dev = &pdev->dev;
	platform_set_drvdata(pdev, lpd);
	g_lpd = lpd;

	mca_sysfs_init_attrs(lpd_sysfs_attrs, lpd_sysfs_field_tbl, LPD_SYSFS_ATTRS_SIZE);
	mca_sysfs_create_link_group("hw_monitor", "lpd", lpd->dev, &lpd_sysfs_attr_group);

	mca_log_err("%s success\n", __func__);

	return 0;
}

static void mca_lpd_detect_remove(struct platform_device *pdev)
{
	mca_sysfs_remove_link_group("hw_monitor", "lpd", &pdev->dev, &lpd_sysfs_attr_group);
	g_lpd = NULL;
}

static const struct of_device_id match_table[] = {
	{ .compatible = "mca,lpd_detect" },
	{ }
};
MODULE_DEVICE_TABLE(of, match_table);

static struct platform_driver mca_lpd_detect_driver = {
	.driver = {
		.name = "mca_lpd_detect",
		.of_match_table = match_table,
	},
	.probe = mca_lpd_detect_probe,
	.remove = mca_lpd_detect_remove,
};
module_platform_driver(mca_lpd_detect_driver);

MODULE_DESCRIPTION("usb moisture detection");
MODULE_AUTHOR("zhouhongfei@xiaomi.com");
MODULE_LICENSE("GPL v2");
