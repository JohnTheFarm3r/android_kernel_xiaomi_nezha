// SPDX-License-Identifier: GPL-2.0-only

#include <linux/bitops.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/string.h>
#include <linux/sysfs.h>

#define REASON_LEN	64

/* PMIC power-on and power-off reason registers, passed by the bootloader as hex strings */
static char powerup_reason[REASON_LEN];
module_param_string(pureason, powerup_reason, sizeof(powerup_reason), 0644);
static char powerdown_reason[REASON_LEN];
module_param_string(pdreason, powerdown_reason, sizeof(powerdown_reason), 0644);

static unsigned int pu_reason;
static unsigned int pd_reason;
static char current_pu_reason_str[REASON_LEN];
static struct kobject *bootinfo_kobj;

/* Indexed by the lowest set bit of the upper half of pu_reason */
static const char * const reset_reasons[] = {
	"wdog", "kpanic", "reboot", "other", "dm_verity_enforcing", "dm_verity_logging",
	"dm_verity_keysclear", "fastboot_reboot",
};

enum {
	PU_HW_RESET, PU_SMPL, PU_RTC, PU_DC_CHG, PU_USB_CHG, PU_PON1, PU_CABLE, PU_KEYPAD,
	PU_LONG_POWER_KEY = 9,
};

static const char * const powerup_reasons[] = {
	[PU_HW_RESET] = "hw_reset", [PU_SMPL] = "smpl", [PU_RTC] = "rtc", [PU_DC_CHG] = "dc_chg",
	[PU_USB_CHG] = "usb_chg", [PU_PON1] = "pon1", [PU_CABLE] = "cable", [PU_KEYPAD] = "keypad",
	[PU_LONG_POWER_KEY] = "long_power_key",
};

static const char * const powerdown_reasons[] = {
	"soft", "ps_hold", "pmic_wd", "gp2", "gp1", "kpd_and_resin", "resin", "long_power_key",
};

static void get_powerup_reason(void)
{
	if (!powerup_reason[0])
		pr_err("%s: pu_reason is null, powerup_reason:%s\n", __func__, powerup_reason);
	else if (kstrtouint(powerup_reason, 16, &pu_reason))
		pr_err("%s: invalid powerup_reason:%s\n", __func__, powerup_reason);
}

static void get_powerdown_reason(void)
{
	if (!powerdown_reason[0])
		pr_err("%s: pd_reason is null, powerdown_reason:%s\n", __func__, powerdown_reason);
	else if (kstrtouint(powerdown_reason, 16, &pd_reason))
		pr_err("%s: invalid powerdown_reason:%s\n", __func__, powerdown_reason);
}

static const char *decode_powerup_reason(void)
{
	unsigned int reset;

	/*
	 * Bits 16 and up hold the reset reason of a warm reset. They count when
	 * bit 8 is set, or for a hard reset (bit 0) after a PS_HOLD power-off.
	 */
	if (pu_reason >= BIT(16) &&
	    ((pu_reason & BIT(8)) || ((pu_reason & BIT(0)) && (pd_reason & BIT(1))))) {
		reset = __ffs(pu_reason >> 16);
		if (reset < ARRAY_SIZE(reset_reasons))
			return reset_reasons[reset == 7 ? 2 : reset];
	}

	if (pd_reason & BIT(7))
		return powerup_reasons[PU_LONG_POWER_KEY];
	if (pu_reason & BIT(0))
		return powerup_reasons[PU_HW_RESET];
	if (pu_reason & BIT(1))
		return powerup_reasons[PU_SMPL];
	if (pu_reason & BIT(2))
		return powerup_reasons[PU_RTC];
	if (pu_reason & BIT(4))
		return powerup_reasons[PU_USB_CHG];
	if (pu_reason & BIT(3))
		return powerup_reasons[PU_DC_CHG];
	if (pu_reason & BIT(7))
		return powerup_reasons[PU_KEYPAD];
	if (pu_reason & BIT(5))
		return powerup_reasons[PU_PON1];
	return "unknown reboot";
}

static ssize_t powerup_reason_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	if (!current_pu_reason_str[0]) {
		get_powerup_reason();
		get_powerdown_reason();
		strscpy(current_pu_reason_str, decode_powerup_reason(),
			sizeof(current_pu_reason_str));
	}

	return sysfs_emit(buf, "%s\n", current_pu_reason_str);
}

static ssize_t powerup_reason_store(struct kobject *kobj, struct kobj_attribute *attr,
				    const char *buf, size_t count)
{
	if (sscanf(buf, "%63s", current_pu_reason_str) != 1)
		return -EINVAL;
	return count;
}

static ssize_t powerup_reason_details_show(struct kobject *kobj, struct kobj_attribute *attr,
					   char *buf)
{
	get_powerup_reason();
	return sysfs_emit(buf, "0x%x\n", pu_reason);
}

static ssize_t poweroff_reason_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	get_powerdown_reason();
	if (!(pd_reason & 0xff))
		return sysfs_emit(buf, "unknown reboot\n");

	return sysfs_emit(buf, "%s\n", powerdown_reasons[__ffs(pd_reason & 0xff)]);
}

static ssize_t poweroff_reason_details_show(struct kobject *kobj, struct kobj_attribute *attr,
					    char *buf)
{
	get_powerdown_reason();
	return sysfs_emit(buf, "0x%x\n", pd_reason);
}

static struct kobj_attribute powerup_reason_attr = __ATTR_RW(powerup_reason);
static struct kobj_attribute powerup_reason_details_attr =
	__ATTR(powerup_reason_details, 0644, powerup_reason_details_show, NULL);
static struct kobj_attribute poweroff_reason_attr =
	__ATTR(poweroff_reason, 0644, poweroff_reason_show, NULL);
static struct kobj_attribute poweroff_reason_details_attr =
	__ATTR(poweroff_reason_details, 0644, poweroff_reason_details_show, NULL);

static struct attribute *bootinfo_attrs[] = {
	&powerup_reason_attr.attr,
	&powerup_reason_details_attr.attr,
	&poweroff_reason_attr.attr,
	&poweroff_reason_details_attr.attr,
	NULL,
};

static const struct attribute_group attr_group = {
	.attrs = bootinfo_attrs,
};

static int __init bootinfo_init(void)
{
	int ret;

	bootinfo_kobj = kobject_create_and_add("bootinfo", NULL);
	if (!bootinfo_kobj) {
		pr_err("%s: subsystem_register failed\n", __func__);
		return -ENOMEM;
	}

	ret = sysfs_create_group(bootinfo_kobj, &attr_group);
	if (ret) {
		pr_err("%s: subsystem_register failed\n", __func__);
		kobject_put(bootinfo_kobj);
	}

	return ret;
}

static void __exit bootinfo_exit(void)
{
	sysfs_remove_group(bootinfo_kobj, &attr_group);
	kobject_put(bootinfo_kobj);
}

module_init(bootinfo_init);
module_exit(bootinfo_exit);

MODULE_DESCRIPTION("Power-up and power-off reasons in /sys/bootinfo");
MODULE_LICENSE("GPL");
