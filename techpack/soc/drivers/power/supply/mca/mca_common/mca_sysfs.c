// SPDX-License-Identifier: GPL-2.0-only
/*
 * Device classes, sysfs groups and debugfs files shared by the mca charging
 * modules. Devices live under the xm_power class, debugfs files under
 * charger_debug.
 */
#include <linux/module.h>
#include <linux/device.h>
#include <linux/debugfs.h>
#include <linux/uaccess.h>
#include <linux/mca/common/mca_sysfs.h>
#include <linux/mca/common/mca_debugfs.h>

#define MCA_SYSFS_CLASS_NAME	"xm_power"
#define MCA_SYSFS_DEV_NUM	5
#define MCA_DEBUGFS_BUF_SIZE	4096

struct mca_sysfs_class_node {
	struct list_head list;
	const char *name;
	struct class *cls;
	struct list_head dev_list;
};

struct mca_sysfs_dev_node {
	struct list_head list;
	const char *name;
	struct device *dev;
};

const char *g_mca_sysfs_dev_name_list[MCA_SYSFS_DEV_NUM] = {
	"charger", "fuelgauge", SYSFS_DEV_3, "battery", "hw_monitor",
};

static DEFINE_MUTEX(g_mca_sysfs_class_lock);
static LIST_HEAD(g_mca_sysfs_list_header);
static DEFINE_MUTEX(g_mca_debugfs_dir_lock);
static struct dentry *g_mca_dbg_dir;

static struct mca_sysfs_class_node *mca_sysfs_find_class(const char *name)
{
	struct mca_sysfs_class_node *node;

	list_for_each_entry(node, &g_mca_sysfs_list_header, list) {
		if (!strcmp(node->name, name))
			return node;
	}

	return NULL;
}

static struct mca_sysfs_dev_node *mca_sysfs_find_dev(const char *dev_name)
{
	struct mca_sysfs_class_node *cls_node;
	struct mca_sysfs_dev_node *node;

	cls_node = mca_sysfs_find_class(MCA_SYSFS_CLASS_NAME);
	if (!cls_node || !cls_node->cls)
		return NULL;

	list_for_each_entry(node, &cls_node->dev_list, list) {
		if (!strcmp(node->name, dev_name))
			return node;
	}

	return NULL;
}

static struct mca_sysfs_class_node *
mca_sysfs_get_or_create_class(const char *name)
{
	struct mca_sysfs_class_node *node;

	mutex_lock(&g_mca_sysfs_class_lock);
	node = mca_sysfs_find_class(name);
	if (!node) {
		node = kmalloc(sizeof(*node), GFP_KERNEL);
		if (node) {
			node->name = name;
			node->cls = class_create(name);
			if (node->cls) {
				INIT_LIST_HEAD(&node->dev_list);
				list_add_tail(&node->list, &g_mca_sysfs_list_header);
			} else {
				kfree(node);
				node = NULL;
			}
		}
	}
	mutex_unlock(&g_mca_sysfs_class_lock);

	return node;
}

struct device *mca_sysfs_create_group(const char *cls_name,
				      const char *dev_name,
				      const struct attribute_group *group)
{
	struct mca_sysfs_class_node *cls_node;
	struct mca_sysfs_dev_node *node;
	struct device *dev;

	if (!cls_name || !dev_name || !group)
		return NULL;

	cls_node = mca_sysfs_get_or_create_class(cls_name);
	if (!cls_node) {
		pr_err("can not find class %s", cls_name);
		return NULL;
	}

	dev = device_create(cls_node->cls, NULL, 0, NULL, "%s", dev_name);
	if (!dev) {
		pr_err("create device %s fai\n", dev_name);
		return NULL;
	}

	if (sysfs_create_group(&dev->kobj, group)) {
		pr_err("%s creat sys group fail\n", dev_name);
		goto err;
	}

	node = kmalloc(sizeof(*node), GFP_KERNEL);
	if (!node)
		goto err;

	node->name = dev_name;
	node->dev = dev;
	mutex_lock(&g_mca_sysfs_class_lock);
	list_add_tail(&node->list, &cls_node->dev_list);
	mutex_unlock(&g_mca_sysfs_class_lock);
	pr_info("group %s/%s create succ\n", cls_name, dev_name);

	return dev;

err:
	put_device(dev);
	device_unregister(dev);
	return NULL;
}
EXPORT_SYMBOL(mca_sysfs_create_group);

void mca_sysfs_remove_group(const char *cls_name, struct device *dev,
			    const struct attribute_group *group)
{
	struct mca_sysfs_class_node *cls_node;
	struct mca_sysfs_dev_node *node, *tmp;

	if (!dev || !group)
		return;

	sysfs_remove_group(&dev->kobj, group);
	put_device(dev);

	cls_node = mca_sysfs_find_class(cls_name);
	if (cls_node) {
		list_for_each_entry_safe(node, tmp, &cls_node->dev_list, list) {
			if (node->dev == dev) {
				list_del(&node->list);
				kfree(node);
				break;
			}
		}
	}
	device_unregister(dev);
}
EXPORT_SYMBOL(mca_sysfs_remove_group);

int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				struct device *dev,
				const struct attribute_group *grp)
{
	struct mca_sysfs_dev_node *node;

	if (!dev_name || !link_name || !dev || !grp)
		return -1;

	node = mca_sysfs_find_dev(dev_name);
	if (!node || !node->dev)
		return -1;

	if (sysfs_create_group(&dev->kobj, grp))
		return -1;

	if (sysfs_create_link(&node->dev->kobj, &dev->kobj, link_name))
		return -1;

	pr_info("creat %s/%s success\n", dev_name, link_name);

	return 0;
}
EXPORT_SYMBOL(mca_sysfs_create_link_group);

void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
				 struct device *dev,
				 const struct attribute_group *grp)
{
	struct mca_sysfs_dev_node *node;

	if (!dev_name || !link_name || !dev || !grp)
		return;

	node = mca_sysfs_find_dev(dev_name);
	if (!node || !node->dev)
		return;

	sysfs_remove_link(&node->dev->kobj, link_name);
	sysfs_remove_group(&dev->kobj, grp);
}
EXPORT_SYMBOL(mca_sysfs_remove_link_group);

int mca_sysfs_create_files(const char *dev_name,
			   struct mca_sysfs_attr_info *attr_info, int size)
{
	struct mca_sysfs_dev_node *node;
	int i, ret = 0;

	if (!dev_name || !attr_info)
		return -1;

	node = mca_sysfs_find_dev(dev_name);
	if (!node || !node->dev)
		return -1;

	for (i = 0; i < size; i++) {
		ret = sysfs_create_file(&node->dev->kobj,
					&attr_info[i].attr.attr);
		if (ret) {
			pr_err("creat %s file failed\n",
			       attr_info[i].attr.attr.name);
			sysfs_remove_file(&node->dev->kobj,
					  &attr_info[i].attr.attr);
		}
	}

	return ret;
}
EXPORT_SYMBOL(mca_sysfs_create_files);

void mca_sysfs_init_attrs(struct attribute **attrs,
			  struct mca_sysfs_attr_info *attr_info, int size)
{
	int i;

	if (!attrs || !attr_info)
		return;

	for (i = 0; i < size; i++)
		attrs[i] = &attr_info[i].attr.attr;
	attrs[size] = NULL;
}
EXPORT_SYMBOL(mca_sysfs_init_attrs);

struct mca_sysfs_attr_info *
mca_sysfs_lookup_attr(const char *name, struct mca_sysfs_attr_info *attr_info,
		      int size)
{
	int i;

	if (!name || !attr_info)
		return NULL;

	for (i = 0; i < size; i++) {
		if (!strcmp(name, attr_info[i].attr.attr.name))
			return &attr_info[i];
	}

	return NULL;
}
EXPORT_SYMBOL(mca_sysfs_lookup_attr);

static int mca_debugfs_template_show(struct seq_file *m, void *v)
{
	struct mca_debugfs_attr_data *data = m->private;
	char *buf;
	ssize_t len;

	if (!data || !data->attr->show) {
		pr_err("invalid show\n");
		return -EINVAL;
	}

	buf = kzalloc(MCA_DEBUGFS_BUF_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	len = data->attr->show(data, buf);
	seq_write(m, buf, len);
	kfree(buf);
	pr_err("show:%s ret=%d\n", data->attr->name, (int)len);

	return 0;
}

static int mca_debugfs_template_open(struct inode *inode, struct file *file)
{
	return single_open(file, mca_debugfs_template_show, inode->i_private);
}

static ssize_t mca_debugfs_template_write(struct file *file,
					  const char __user *user_buf,
					  size_t count, loff_t *ppos)
{
	struct seq_file *m = file->private_data;
	struct mca_debugfs_attr_data *data = m->private;
	char *buf;
	ssize_t ret;

	if (!data || !data->attr->store) {
		pr_err("invalid store\n");
		return -EINVAL;
	}

	buf = kzalloc(MCA_DEBUGFS_BUF_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;

	if (count >= MCA_DEBUGFS_BUF_SIZE) {
		pr_err("input too long\n");
		kfree(buf);
		return -ENOMEM;
	}

	if (copy_from_user(buf, user_buf, count)) {
		pr_err("can not copy data form user to kernel\n");
		kfree(buf);
		return -ENOSPC;
	}

	buf[count] = '\0';
	ret = data->attr->store(data, buf, count);
	kfree(buf);
	pr_err("store: %s ret=%d\n", data->attr->name, (int)ret);

	return ret;
}

static const struct file_operations mca_debugfs_template_fops = {
	.open = mca_debugfs_template_open,
	.read = seq_read,
	.write = mca_debugfs_template_write,
	.release = single_release,
};

int mca_debugfs_create_group(const char *name,
			     struct mca_debugfs_attr_info *attr_info,
			     int size,
			     /* Name keeps the symbol version of prebuilt sc7601 and sc8531. */
			     void *data_stwqvqtvpwpp)
{
	struct mca_debugfs_attr_data *attr_data;
	struct dentry *dir;
	int i;

	if (!g_mca_dbg_dir) {
		pr_err("root directory is null");
		return -1;
	}

	mutex_lock(&g_mca_debugfs_dir_lock);
	dir = debugfs_lookup(name, g_mca_dbg_dir);
	if (IS_ERR_OR_NULL(dir))
		dir = debugfs_create_dir(name, g_mca_dbg_dir);
	if (IS_ERR_OR_NULL(dir)) {
		pr_err("%s dir create fail", name);
		mutex_unlock(&g_mca_debugfs_dir_lock);
		return -1;
	}
	mutex_unlock(&g_mca_debugfs_dir_lock);

	attr_data = kcalloc(size, sizeof(*attr_data), GFP_KERNEL);
	if (!attr_data)
		return -1;

	for (i = 0; i < size; i++) {
		attr_data[i].attr = &attr_info[i];
		attr_data[i].private = data_stwqvqtvpwpp;
		if (!debugfs_create_file(attr_info[i].name, attr_info[i].mode,
					 dir, &attr_data[i],
					 &mca_debugfs_template_fops)) {
			pr_err("%s file create fail", attr_info[i].name);
			kfree(attr_data);
			return -1;
		}
	}

	return 0;
}
EXPORT_SYMBOL(mca_debugfs_create_group);

static int __init mca_sysfs_init(void)
{
	struct mca_sysfs_class_node *cls_node;
	struct mca_sysfs_dev_node *node = NULL;
	int i;

	g_mca_dbg_dir = debugfs_create_dir("charger_debug", NULL);
	if (IS_ERR(g_mca_dbg_dir))
		pr_err("Failed to create charger debugfs root directory: %d\n",
		       (int)PTR_ERR(g_mca_dbg_dir));

	cls_node = mca_sysfs_get_or_create_class(MCA_SYSFS_CLASS_NAME);
	if (!cls_node)
		return 0;

	for (i = 0; i < MCA_SYSFS_DEV_NUM; i++) {
		if (!node) {
			node = kmalloc(sizeof(*node), GFP_KERNEL);
			if (!node)
				return 0;
		}

		node->name = g_mca_sysfs_dev_name_list[i];
		node->dev = device_create(cls_node->cls, NULL, 0, NULL, "%s",
					  node->name);
		if (!node->dev) {
			pr_err("create device %s fail\n", node->name);
			continue;
		}

		mutex_lock(&g_mca_sysfs_class_lock);
		list_add_tail(&node->list, &cls_node->dev_list);
		mutex_unlock(&g_mca_sysfs_class_lock);
		node = NULL;
	}
	kfree(node);

	return 0;
}

static void __exit mca_sysfs_exit(void)
{
	debugfs_remove(g_mca_dbg_dir);
}

module_init(mca_sysfs_init);
module_exit(mca_sysfs_exit);

MODULE_LICENSE("GPL v2");
MODULE_DESCRIPTION("sysfs for xiaomi power driver");
MODULE_AUTHOR("liyuze1@xiaomi.com");
