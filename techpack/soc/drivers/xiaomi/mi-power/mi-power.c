// SPDX-License-Identifier: GPL-2.0-only

#include <linux/device/class.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/sysfs.h>

#define TEMP_AWARE_MAX		9
#define TEMP_AWARE_UNSET	10

static u8 temp_aware = TEMP_AWARE_UNSET;

static ssize_t temp_aware_show(const struct class *class,
			       const struct class_attribute *attr, char *buf)
{
	return sysfs_emit(buf, "%d\n", READ_ONCE(temp_aware));
}

/* Values above the maximum are accepted and ignored. */
static ssize_t temp_aware_store(const struct class *class,
				const struct class_attribute *attr,
				const char *buf, size_t count)
{
	unsigned long long val;

	if (kstrtoull(buf, 10, &val))
		return -EINVAL;

	if (val <= TEMP_AWARE_MAX)
		WRITE_ONCE(temp_aware, val);

	return count;
}
static CLASS_ATTR_RW(temp_aware);

static struct attribute *power_debug_attrs[] = {
	&class_attr_temp_aware.attr,
	NULL
};
ATTRIBUTE_GROUPS(power_debug);

static const struct class power_debug_class = {
	.name = "power_debug",
	.class_groups = power_debug_groups,
};

static int __init mi_power_init(void)
{
	return class_register(&power_debug_class);
}
module_init(mi_power_init);

static void __exit mi_power_exit(void)
{
	class_unregister(&power_debug_class);
}
module_exit(mi_power_exit);

MODULE_DESCRIPTION("Temperature awareness level for vendor services");
MODULE_LICENSE("GPL");
