// SPDX-License-Identifier: GPL-2.0-only
/*
 * Log buffer of the mca charging modules. Messages get a local time stamp and
 * go to a ring of 4 KiB buffers that userspace reads from
 * /sys/class/xm_power/charge_log.
 */
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/rtc.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/mca/common/mca_charge_log.h>
#include <linux/mca/common/mca_event.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_LINE_SIZE	256
#define MCA_LOG_BUFF_SIZE	4096
#define MCA_LOG_BUFF_NUM	40
#define MCA_LOG_FULL_REPORT	4

enum mca_log_attr_list {
	MCA_LOG_PROP_LOG_LEVEL,
	MCA_LOG_PROP_LOG_ENABLE,
	MCA_LOG_PROP_LOG_INDEX,
	MCA_LOG_PROP_CUR_BUFF,
	MCA_LOG_PROP_MAX_BUFFER_NUM,
	MCA_LOG_PROP_DUMP_LOG_BUFF,
	MCA_LOG_PROP_CHARGE_LOG_HEAD,
	MCA_LOG_PROP_CHARGE_LOG_INFO,
	MCA_LOG_PROP_CONSOLE_LOG_LEVEL,
	MCA_LOG_PROP_WRITE_LOG,
	MCA_LOG_PROP_TIME_OFFSET,
};

struct mca_log_info {
	struct device *dev;
	int inited;
	int log_level;
	int console_log_level;
	int log_enable;
	int log_index;
	int cur_len;
	int cur_buff;
	int full_count;
	int max_buffer_num;
	int time_offset;
	char *buff[MCA_LOG_BUFF_NUM];
	char *cur;
};

struct mca_log_charge_log_data {
	struct mca_log_charge_log_ops *ops;
	void *data;
};

static uint charge_boot_mode;
module_param(charge_boot_mode, uint, 0444);
MODULE_PARM_DESC(charge_boot_mode, "charge_boot_mode");

static struct mca_log_info g_mca_log_info;
static struct mca_log_charge_log_data g_mca_charge_log_data[MCA_LOG_CHARGE_LOG_MAX];
static DEFINE_SPINLOCK(g_mca_log_lock);

static void mca_log_local_time(struct timespec64 *ts, struct rtc_time *tm)
{
	ktime_get_real_ts64(ts);
	ts->tv_sec = ts->tv_sec - sys_tz.tz_minuteswest * 60 +
		     g_mca_log_info.time_offset;
	rtc_time64_to_tm(ts->tv_sec, tm);
}

static void mca_log_proc_log_info(char *buf, int len)
{
	static int full_num;
	struct mca_log_info *info = &g_mca_log_info;
	struct mca_event_uevent uevent;
	unsigned long flags;
	int num;

	if (len > 0 && len < MCA_LOG_LINE_SIZE - 1 && buf[len - 1] != '\n')
		buf[len++] = '\n';
	if (len >= MCA_LOG_LINE_SIZE - 1) {
		len = MCA_LOG_LINE_SIZE - 1;
		buf[len - 1] = '\n';
		buf[len] = '\0';
	}

	spin_lock_irqsave(&g_mca_log_lock, flags);
	if (!info->cur) {
		info->cur = kzalloc(MCA_LOG_BUFF_SIZE, GFP_ATOMIC);
		if (!info->cur)
			goto unlock;
	}

	if ((u32)(info->cur_len + len) >= MCA_LOG_BUFF_SIZE - 1) {
		info->full_count++;
		full_num++;
		if (info->full_count >= info->max_buffer_num)
			info->full_count = info->max_buffer_num;
		kfree(info->buff[info->cur_buff]);
		info->buff[info->cur_buff++] = info->cur;
		info->cur = NULL;
		if (info->cur_buff == info->max_buffer_num) {
			info->cur_buff = 0;
			kfree(info->buff[0]);
			info->buff[0] = NULL;
		}
		info->cur_len = 0;
		info->cur = kzalloc(MCA_LOG_BUFF_SIZE, GFP_ATOMIC);
		if (!info->cur)
			goto unlock;
	}

	memcpy(info->cur + info->cur_len, buf, len);
	info->cur_len += len;
	num = full_num;
	spin_unlock_irqrestore(&g_mca_log_lock, flags);

	if (num >= MCA_LOG_FULL_REPORT && !in_interrupt()) {
		full_num = 0;
		if (info->log_enable) {
			uevent.msg = "MCA_LOG_FULL_EVENT";
			uevent.len = 18;
			mca_event_report_uevent(&uevent);
		}
	}
	return;

unlock:
	spin_unlock_irqrestore(&g_mca_log_lock, flags);
}

static int mca_log_vformat(char *buf, const char *stamp, const char *format,
			   va_list args)
{
	struct timespec64 ts;
	struct rtc_time tm;
	int len;

	mca_log_local_time(&ts, &tm);
	len = snprintf(buf, MCA_LOG_LINE_SIZE - 1, stamp, tm.tm_hour,
		       tm.tm_min, tm.tm_sec, ts.tv_nsec / NSEC_PER_MSEC,
		       current->pid);

	return len + vsnprintf(buf + len, MCA_LOG_LINE_SIZE - 1 - len, format,
			       args);
}

void __mca_log_err(const char *format, ...)
{
	char buf[MCA_LOG_LINE_SIZE] = { 0 };
	va_list args;
	int len;

	va_start(args, format);
	if (!g_mca_log_info.inited) {
		vsnprintf(buf, MCA_LOG_LINE_SIZE - 1, format, args);
		va_end(args);
		buf[MCA_LOG_LINE_SIZE - 1] = '\0';
		pr_err("%s\n", buf);
		return;
	}

	len = mca_log_vformat(buf, "[%02d:%02d:%02d:%03ld-E][%5d]", format,
			      args);
	va_end(args);
	pr_err("%s", buf);
	mca_log_proc_log_info(buf, len);
}
EXPORT_SYMBOL(__mca_log_err);

void __mca_log_info(const char *format, ...)
{
	char buf[MCA_LOG_LINE_SIZE] = { 0 };
	va_list args;
	int len;

	if (!g_mca_log_info.inited)
		return;

	va_start(args, format);
	len = mca_log_vformat(buf, "[%02d:%02d:%02d:%03ld-I][%5d]", format,
			      args);
	va_end(args);
	if (g_mca_log_info.console_log_level > 0 || charge_boot_mode)
		pr_info("%s", buf);
	if (g_mca_log_info.log_level >= 1)
		mca_log_proc_log_info(buf, len);
}
EXPORT_SYMBOL(__mca_log_info);

void __mca_log_debug(const char *format, ...)
{
	char buf[MCA_LOG_LINE_SIZE] = { 0 };
	va_list args;
	int len;

	if (!g_mca_log_info.inited || g_mca_log_info.log_level < 2)
		return;

	va_start(args, format);
	len = mca_log_vformat(buf, "[%02d:%02d:%02d:%03ld-D][%5d]", format,
			      args);
	va_end(args);
	if (g_mca_log_info.console_log_level == 2)
		pr_info("%s", buf);
	if (g_mca_log_info.log_level >= 2)
		mca_log_proc_log_info(buf, len);
}
EXPORT_SYMBOL(__mca_log_debug);

void mca_log_get_rtc_time(struct rtc_time *tm)
{
	struct timespec64 ts;
	struct rtc_time local = { 0 };

	mca_log_local_time(&ts, &local);
	*tm = local;
}
EXPORT_SYMBOL(mca_log_get_rtc_time);

int mca_log_get_charge_boot_mode(void)
{
	return charge_boot_mode;
}
EXPORT_SYMBOL(mca_log_get_charge_boot_mode);

void mca_log_charge_log_register(int type, struct mca_log_charge_log_ops *ops,
				 void *data)
{
	if (type < 0 || type >= MCA_LOG_CHARGE_LOG_MAX)
		return;

	g_mca_charge_log_data[type].ops = ops;
	g_mca_charge_log_data[type].data = data;
}
EXPORT_SYMBOL(mca_log_charge_log_register);

static ssize_t mca_log_sysfs_show(struct device *dev,
				  struct device_attribute *attr, char *buf);
static ssize_t mca_log_sysfs_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count);

#define mca_log_sysfs_attr_wo(_mode, _type, _name) \
{ \
	.attr = __ATTR(_name, _mode, NULL, mca_log_sysfs_store), \
	.sysfs_attr_name = _type, \
}

static struct mca_sysfs_attr_info mca_log_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(mca_log_sysfs, 0660, MCA_LOG_PROP_LOG_LEVEL, log_level),
	mca_sysfs_attr_rw(mca_log_sysfs, 0660, MCA_LOG_PROP_LOG_ENABLE, log_enable),
	mca_log_sysfs_attr_wo(0220, MCA_LOG_PROP_LOG_INDEX, log_index),
	mca_sysfs_attr_ro(mca_log_sysfs, 0440, MCA_LOG_PROP_CUR_BUFF, cur_buff),
	mca_sysfs_attr_ro(mca_log_sysfs, 0440, MCA_LOG_PROP_MAX_BUFFER_NUM, max_buffer_num),
	mca_sysfs_attr_ro(mca_log_sysfs, 0440, MCA_LOG_PROP_DUMP_LOG_BUFF, dump_log_buff),
	mca_sysfs_attr_ro(mca_log_sysfs, 0440, MCA_LOG_PROP_CHARGE_LOG_HEAD, charge_log_head),
	mca_sysfs_attr_ro(mca_log_sysfs, 0440, MCA_LOG_PROP_CHARGE_LOG_INFO, charge_log_info),
	mca_sysfs_attr_rw(mca_log_sysfs, 0660, MCA_LOG_PROP_CONSOLE_LOG_LEVEL, console_log_level),
	mca_log_sysfs_attr_wo(0220, MCA_LOG_PROP_WRITE_LOG, write_log),
	mca_sysfs_attr_rw(mca_log_sysfs, 0660, MCA_LOG_PROP_TIME_OFFSET, time_offset),
};

#define MCA_LOG_ATTRS_SIZE	ARRAY_SIZE(mca_log_sysfs_field_tbl)

static struct attribute *mca_log_sysfs_attrs[MCA_LOG_ATTRS_SIZE + 1];

static const struct attribute_group mca_log_sysfs_attr_group = {
	.attrs = mca_log_sysfs_attrs,
};

static ssize_t mca_log_dump_buff(char *buf)
{
	struct mca_log_info *info = &g_mca_log_info;
	unsigned long flags;
	ssize_t len = 0;
	int idx;

	spin_lock_irqsave(&g_mca_log_lock, flags);
	if (!info->cur)
		goto out;

	idx = info->log_index;
	if (idx == MCA_LOG_BUFF_NUM) {
		memcpy(buf, info->cur, MCA_LOG_BUFF_SIZE - 1);
		len = strlen(buf);
		memset(info->cur, 0, MCA_LOG_BUFF_SIZE);
		info->cur_len = 0;
	} else if (info->buff[idx]) {
		info->full_count = max(info->full_count - 1, 0);
		memcpy(buf, info->buff[idx], MCA_LOG_BUFF_SIZE - 1);
		len = strlen(buf);
		kfree(info->buff[idx]);
		info->buff[idx] = NULL;
	}

out:
	spin_unlock_irqrestore(&g_mca_log_lock, flags);
	return len;
}

static ssize_t mca_log_dump_charge_log(char *buf, bool head)
{
	struct mca_log_charge_log_ops *ops;
	void *data;
	int i, len = 0;

	for (i = 0; i < MCA_LOG_CHARGE_LOG_MAX; i++) {
		ops = g_mca_charge_log_data[i].ops;
		data = g_mca_charge_log_data[i].data;
		/* A source is listed only when it has a head dumper. */
		if (!ops || !ops->dump_log_head)
			continue;
		if (head)
			len += ops->dump_log_head(data, buf + len,
						  MCA_LOG_BUFF_SIZE - len);
		else if (ops->dump_log_context)
			len += ops->dump_log_context(data, buf + len,
						     MCA_LOG_BUFF_SIZE - len);
	}
	buf[min_t(u32, len, MCA_LOG_BUFF_SIZE - 1)] = '\n';

	return len;
}

static ssize_t mca_log_sysfs_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct mca_log_info *info = &g_mca_log_info;
	struct mca_sysfs_attr_info *attr_info;
	int val;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
					  mca_log_sysfs_field_tbl,
					  MCA_LOG_ATTRS_SIZE);
	if (!attr_info)
		return -EINVAL;

	switch (attr_info->sysfs_attr_name) {
	case MCA_LOG_PROP_LOG_LEVEL:
		val = info->log_level;
		break;
	case MCA_LOG_PROP_LOG_ENABLE:
		val = info->log_enable;
		break;
	case MCA_LOG_PROP_CUR_BUFF:
		val = info->cur_buff;
		break;
	case MCA_LOG_PROP_MAX_BUFFER_NUM:
		val = info->max_buffer_num;
		break;
	case MCA_LOG_PROP_CONSOLE_LOG_LEVEL:
		val = info->console_log_level;
		break;
	case MCA_LOG_PROP_TIME_OFFSET:
		val = info->time_offset;
		break;
	case MCA_LOG_PROP_DUMP_LOG_BUFF:
		return mca_log_dump_buff(buf);
	case MCA_LOG_PROP_CHARGE_LOG_HEAD:
		return mca_log_dump_charge_log(buf, true);
	case MCA_LOG_PROP_CHARGE_LOG_INFO:
		return mca_log_dump_charge_log(buf, false);
	default:
		return 0;
	}

	return snprintf(buf, PAGE_SIZE, "%d\n", val);
}

static ssize_t mca_log_sysfs_store(struct device *dev,
				   struct device_attribute *attr,
				   const char *buf, size_t count)
{
	struct mca_log_info *info = &g_mca_log_info;
	struct mca_sysfs_attr_info *attr_info;
	int val = 0;

	attr_info = mca_sysfs_lookup_attr(attr->attr.name,
					  mca_log_sysfs_field_tbl,
					  MCA_LOG_ATTRS_SIZE);
	if (!attr_info)
		return -EINVAL;

	/* A value that does not parse is stored as 0. */
	(void)kstrtoint(buf, 0, &val);

	switch (attr_info->sysfs_attr_name) {
	case MCA_LOG_PROP_LOG_LEVEL:
		info->log_level = val;
		break;
	case MCA_LOG_PROP_LOG_ENABLE:
		info->log_enable = val;
		break;
	case MCA_LOG_PROP_LOG_INDEX:
		if ((u32)val > MCA_LOG_BUFF_NUM)
			return -1;
		info->log_index = val;
		break;
	case MCA_LOG_PROP_CONSOLE_LOG_LEVEL:
		info->console_log_level = val;
		pr_err("console level is %d\n", val);
		break;
	case MCA_LOG_PROP_WRITE_LOG:
		__mca_log_info("[write_log] %s", buf);
		break;
	case MCA_LOG_PROP_TIME_OFFSET:
		__mca_log_err("update time offset: %s", buf);
		info->time_offset = val;
		break;
	default:
		break;
	}

	return count;
}

static int __init mca_log_init(void)
{
	struct mca_log_info *info = &g_mca_log_info;

	info->cur = kzalloc(MCA_LOG_BUFF_SIZE, GFP_KERNEL);
	if (!info->cur)
		return -ENOMEM;

	mca_sysfs_init_attrs(mca_log_sysfs_attrs, mca_log_sysfs_field_tbl,
			     MCA_LOG_ATTRS_SIZE);
	info->dev = mca_sysfs_create_group("xm_power", "charge_log",
					   &mca_log_sysfs_attr_group);
	info->max_buffer_num = MCA_LOG_BUFF_NUM;
	info->inited = 1;
	info->log_level = 1;
	info->console_log_level = 0;
	info->log_enable = 1;
	pr_err("charge_boot_mode %d\n", charge_boot_mode);

	return 0;
}

static void __exit mca_log_exit(void)
{
	mca_sysfs_remove_group("xm_power", g_mca_log_info.dev,
			       &mca_log_sysfs_attr_group);
}

module_init(mca_log_init);
module_exit(mca_log_exit);

MODULE_DESCRIPTION("strategy buckchg class");
MODULE_AUTHOR("liyuze1@xiaomi.com");
MODULE_LICENSE("GPL v2");
