// SPDX-License-Identifier: GPL-2.0-only

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/kobject.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <asm/memory.h>
#include <soc/qcom/minidump.h>

#define HWINFO_BUF_SIZE		4096
#define HWINFO_ENTRY_MAX	256

static char *hwinfo_buf;
static struct kobject *hwinfo_kobj;
static DEFINE_MUTEX(hwinfo_mutex);

/* The buffer is in the minidump, so the hardware info appears in crash dumps. */
static struct md_region hwinfo_md = {
	.name = "HARDW_INFO",
	.size = HWINFO_BUF_SIZE,
};

static ssize_t hardw_info_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	ssize_t ret;

	mutex_lock(&hwinfo_mutex);
	ret = sysfs_emit(buf, "%s\n", hwinfo_buf);
	mutex_unlock(&hwinfo_mutex);

	return ret;
}

/* Each write appends one entry of at most HWINFO_ENTRY_MAX - 1 bytes. */
static ssize_t hardw_info_store(struct kobject *kobj, struct kobj_attribute *attr,
				const char *buf, size_t count)
{
	size_t len, used;
	ssize_t ret = count;

	len = strnlen(buf, min_t(size_t, count, HWINFO_ENTRY_MAX - 1));
	if (!len)
		return -EINVAL;

	mutex_lock(&hwinfo_mutex);
	used = strlen(hwinfo_buf);
	if (len >= HWINFO_BUF_SIZE - used) {
		pr_err("no space for %.*s\n", (int)len, buf);
		ret = -ENOSPC;
	} else {
		memcpy(hwinfo_buf + used, buf, len);
	}
	mutex_unlock(&hwinfo_mutex);

	return ret;
}

static struct kobj_attribute hardw_info_attr = __ATTR(hardw_info, 0600, hardw_info_show,
						      hardw_info_store);

static struct attribute *hwinfo_attrs[] = {
	&hardw_info_attr.attr,
	NULL,
};

static const struct attribute_group hwinfo_group = {
	.attrs = hwinfo_attrs,
};

static int __init hardwareinfo_init(void)
{
	int ret;

	hwinfo_buf = kzalloc(HWINFO_BUF_SIZE, GFP_KERNEL);
	if (!hwinfo_buf)
		return -ENOMEM;

	hwinfo_md.virt_addr = (u64)hwinfo_buf;
	hwinfo_md.phys_addr = virt_to_phys(hwinfo_buf);
	ret = msm_minidump_add_region(&hwinfo_md);
	if (ret < 0) {
		pr_err("failed to add minidump region: %d\n", ret);
		goto free_buf;
	}

	hwinfo_kobj = kobject_create_and_add("hardware_info_to_dump", kernel_kobj);
	if (!hwinfo_kobj) {
		ret = -ENOMEM;
		goto remove_md;
	}

	ret = sysfs_create_group(hwinfo_kobj, &hwinfo_group);
	if (ret) {
		pr_err("failed to create sysfs group: %d\n", ret);
		goto put_kobj;
	}

	return 0;

put_kobj:
	kobject_put(hwinfo_kobj);
remove_md:
	msm_minidump_remove_region(&hwinfo_md);
free_buf:
	kfree(hwinfo_buf);
	return ret;
}

static void __exit hardwareinfo_exit(void)
{
	sysfs_remove_group(hwinfo_kobj, &hwinfo_group);
	kobject_put(hwinfo_kobj);
	msm_minidump_remove_region(&hwinfo_md);
	kfree(hwinfo_buf);
}

module_init(hardwareinfo_init);
module_exit(hardwareinfo_exit);

MODULE_DESCRIPTION("Hardware information buffer for crash dumps");
MODULE_LICENSE("GPL");
