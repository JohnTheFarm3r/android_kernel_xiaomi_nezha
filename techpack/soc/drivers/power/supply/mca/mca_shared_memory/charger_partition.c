// SPDX-License-Identifier: GPL-2.0-only
/*
 * Persistent charging records in the "charger" partition of the UFS device. The partition is
 * accessed with raw READ(10)/WRITE(10) commands of one 4 KiB block: block 0 holds a header with
 * an availability flag used as a lock, block 1 and 2 hold the info_1 and info_2 records.
 */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>
#include <linux/blkdev.h>
#include <scsi/scsi_cmnd.h>
#include <scsi/scsi_device.h>
#include <scsi/scsi_host.h>
#include <scsi/scsi_proto.h>
#include <linux/mca/common/mca_log.h>
#include <linux/mca/common/mca_sysfs.h>

#define MCA_LOG_TAG "charger_partition"

#define CHARGER_PARTITION_BLOCK_SIZE	4096
#define CHARGER_PARTITION_MAGIC		0x20240725
#define CHARGER_PARTITION_LUN_MAX	6
#define CHARGER_PARTITION_RETRY_MAX	20
#define CHARGER_PARTITION_RETRY_MS	5000
#define CHARGER_PARTITION_DEALLOC_RETRY	3

#define STRATEGY_FG			6
#define FG_EV_BATT_EMERG		40
#define MCA_EVENT_TYPE_CHG_STATUS	5
#define EV_EU_MODEL			58

extern int mca_strategy_func_process(int type, int event, int value) __weak;
extern int mca_event_block_notify(int type, int event, void *data) __weak;
extern void mca_sysfs_init_attrs(struct attribute **attrs, struct mca_sysfs_attr_info *tbl,
				 int len) __weak;
extern int mca_sysfs_create_link_group(const char *dev_name, const char *link_name,
				       struct device *dev,
				       const struct attribute_group *grp) __weak;
extern void mca_sysfs_remove_link_group(const char *dev_name, const char *link_name,
					struct device *dev,
					const struct attribute_group *grp) __weak;

enum charger_partition_host_type {
	CHARGER_PARTITION_HOST_UFS = 4,
	CHARGER_PARTITION_HOST_TYPE_MAX = 8,
};

/* block index inside the partition */
enum charger_partition_info_type {
	CHARGER_PARTITION_INFO_1 = 1,
	CHARGER_PARTITION_INFO_2 = 2,
	CHARGER_PARTITION_INFO_TYPE_MAX = 11,
};

struct charger_partition_header {
	u32 magic;
	u32 version;
	u32 initialized;
	u32 available;
};

struct charger_partition_info_1 {
	u32 power_off_mode;
	u32 zero_speed_mode;
	u32 mishow;
	u32 double85;
	u32 remove_temp_limit;
	int soc_limit;
	u32 memory_test;
	u32 batt_missing_time;
	u32 batt_missing_count;
	u16 batt_safe_vlim;
	u16 batt_safe_ilim;
	/* cleared on every boot */
	u32 rsvd;
	char batt_emerg_sn[32];
};

struct charger_partition_info_2 {
	u32 eu_mode;
	int ocd_count;
	int hocd_count;
	int cuv_count;
	int hcuv_count;
	int hscd_count;
	u32 rsvd[2];
};

struct charger_partition_dev {
	struct device *dev;
	struct scsi_device *sdev;
	struct delayed_work work;
	u32 part_number;
	const char *disk_name;
	struct charger_partition_info_1 info_1;
	struct charger_partition_info_2 info_2;
	u8 rsvd[32];
	bool ready;
	bool first_run;
};

/* Leading members of struct scsi_disk in drivers/scsi/sd.h, which is not exported to modules. */
struct charger_scsi_disk {
	struct scsi_device *device;
	struct device disk_dev;
	struct gendisk *disk;
};

static_assert(offsetof(struct charger_scsi_disk, disk) == 920);
static_assert(sizeof(struct charger_partition_header) == 16);
static_assert(sizeof(struct charger_partition_info_1) == 76);
static_assert(offsetof(struct charger_partition_info_1, batt_safe_vlim) == 36);
static_assert(offsetof(struct charger_partition_info_1, batt_emerg_sn) == 44);
static_assert(sizeof(struct charger_partition_info_2) == 32);
static_assert(offsetof(struct charger_partition_dev, sdev) == 8);
static_assert(offsetof(struct charger_partition_dev, work) == 16);
static_assert(offsetof(struct charger_partition_dev, work.timer) == 48);
static_assert(offsetof(struct charger_partition_dev, part_number) == 120);
static_assert(offsetof(struct charger_partition_dev, disk_name) == 128);
static_assert(offsetof(struct charger_partition_dev, info_1) == 136);
static_assert(offsetof(struct charger_partition_dev, info_2) == 212);
static_assert(offsetof(struct charger_partition_dev, ready) == 276);
static_assert(offsetof(struct charger_partition_dev, first_run) == 277);
static_assert(sizeof(struct charger_partition_dev) == 280);

enum charger_partition_attr {
	CHARGER_PARTITION_PROP_MISHOW,
	CHARGER_PARTITION_PROP_POWEROFFMODE,
	CHARGER_PARTITION_PROP_EU_MODE,
};

static struct charger_partition_dev *charger_partition;
static u8 *rw_buf;
/* in 4 KiB blocks */
static struct {
	u64 start;
	u64 size;
} part_info;
static DEFINE_MUTEX(charger_partition_rmw_lock);
static DEFINE_MUTEX(charger_partition_info_lock);

static bool charger_partition_rdy(void)
{
	return charger_partition && charger_partition->ready;
}

static int charger_scsi_read_partition(struct scsi_device *sdev, void *buf, u32 lba)
{
	struct scsi_sense_hdr sshdr = {};
	const struct scsi_exec_args args = { .sshdr = &sshdr };
	u8 cmd[16] = { READ_10, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, 0, 1 };
	unsigned long flags;
	int ret;

	spin_lock_irqsave(sdev->host->host_lock, flags);
	ret = scsi_device_get(sdev);
	if (!ret && !scsi_device_online(sdev)) {
		scsi_device_put(sdev);
		mca_log_err("get device fail\n");
		ret = -ENODEV;
	}
	spin_unlock_irqrestore(sdev->host->host_lock, flags);
	if (ret) {
		mca_log_err("failed to get scsi device\n");
		return ret;
	}

	sdev->host->eh_noresume = 1;
	ret = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_IN, buf, CHARGER_PARTITION_BLOCK_SIZE,
			       15 * HZ, 3, &args);
	if (ret)
		mca_log_err("read error %d\n", ret);
	scsi_device_put(sdev);
	sdev->host->eh_noresume = 0;

	return ret;
}

static int charger_scsi_write_partition(struct scsi_device *sdev, void *buf, u32 lba)
{
	struct scsi_sense_hdr sshdr = {};
	const struct scsi_exec_args args = { .sshdr = &sshdr };
	u8 cmd[16] = { WRITE_10, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, 0, 1 };
	unsigned long flags;
	int ret;

	spin_lock_irqsave(sdev->host->host_lock, flags);
	ret = scsi_device_get(sdev);
	if (!ret && !scsi_device_online(sdev)) {
		scsi_device_put(sdev);
		mca_log_err("get device fail\n");
		ret = -ENODEV;
	}
	spin_unlock_irqrestore(sdev->host->host_lock, flags);
	if (ret) {
		mca_log_err("get scsi fail\n");
		return ret;
	}

	sdev->host->eh_noresume = 1;
	ret = scsi_execute_cmd(sdev, cmd, REQ_OP_DRV_OUT, buf, CHARGER_PARTITION_BLOCK_SIZE,
			       15 * HZ, 3, &args);
	if (ret)
		mca_log_err("write error %d\n", ret);
	scsi_device_put(sdev);
	sdev->host->eh_noresume = 0;

	return ret;
}

/* Takes the partition lock: clears the availability flag in the header. */
int charger_partition_alloc(enum charger_partition_host_type host_type,
			    enum charger_partition_info_type info_type, unsigned int size)
{
	struct charger_partition_header *hdr;
	int ret;

	if (!charger_partition_rdy()) {
		mca_log_err("charger partition not rdy, can't do rw!");
		return -1;
	}
	if (host_type >= CHARGER_PARTITION_HOST_TYPE_MAX) {
		mca_log_err("host_type not support!");
		return -1;
	}
	if (info_type >= CHARGER_PARTITION_INFO_TYPE_MAX) {
		mca_log_err("info_type not support!");
		return -1;
	}
	if (size >= CHARGER_PARTITION_BLOCK_SIZE) {
		mca_log_err("read %u size not support!", size);
		return -1;
	}

	if (!rw_buf) {
		rw_buf = kzalloc(CHARGER_PARTITION_BLOCK_SIZE, GFP_KERNEL);
		if (!rw_buf) {
			mca_log_err("malloc buf error!\n");
			return -1;
		}
	}
	memset(rw_buf, 0, CHARGER_PARTITION_BLOCK_SIZE);

	ret = charger_scsi_read_partition(charger_partition->sdev, rw_buf, part_info.start);
	if (ret) {
		mca_log_err("charger read error %d\n", ret);
		return -1;
	}

	hdr = (struct charger_partition_header *)rw_buf;
	if (!hdr->available) {
		mca_log_err("not avaliable, can't do rw now!\n");
		return -1;
	}
	hdr->available = 0;

	ret = charger_scsi_write_partition(charger_partition->sdev, rw_buf, part_info.start);
	if (ret) {
		mca_log_err("charger write error %d\n", ret);
		return -1;
	}

	return 0;
}
EXPORT_SYMBOL(charger_partition_alloc);

/* Releases the partition lock: sets the availability flag in the header. */
int charger_partition_dealloc(enum charger_partition_host_type host_type,
			      enum charger_partition_info_type info_type, unsigned int size)
{
	struct charger_partition_header *hdr;
	int ret;

	if (!charger_partition_rdy()) {
		mca_log_err("charger partition not rdy, can't do rw!");
		return -1;
	}
	if (host_type >= CHARGER_PARTITION_HOST_TYPE_MAX) {
		mca_log_err("host_type not support!");
		return -1;
	}
	if (info_type >= CHARGER_PARTITION_INFO_TYPE_MAX) {
		mca_log_err("info_type not support!");
		return -1;
	}
	if (size >= CHARGER_PARTITION_BLOCK_SIZE) {
		mca_log_err("read %u size not support!", size);
		return -1;
	}
	if (!rw_buf) {
		mca_log_err("rw_buf null, please alloc first!");
		return -1;
	}

	memset(rw_buf, 0, CHARGER_PARTITION_BLOCK_SIZE);
	ret = charger_scsi_read_partition(charger_partition->sdev, rw_buf, part_info.start);
	if (ret) {
		mca_log_err("charger read error %d\n", ret);
		return -1;
	}

	hdr = (struct charger_partition_header *)rw_buf;
	hdr->available = 1;

	ret = charger_scsi_write_partition(charger_partition->sdev, rw_buf, part_info.start);
	if (ret) {
		mca_log_err("charger write error %d\n", ret);
		return -1;
	}

	return 0;
}
EXPORT_SYMBOL(charger_partition_dealloc);

/* Returns the shared block buffer holding the info_type block. */
void *charger_partition_read(enum charger_partition_host_type host_type,
			     enum charger_partition_info_type info_type, unsigned int size)
{
	int ret;

	if (!charger_partition_rdy()) {
		mca_log_err("charger partition not rdy, can't do read!");
		return NULL;
	}
	if (!rw_buf) {
		mca_log_err("rw_buf null, please alloc first!");
		return NULL;
	}
	if (host_type >= CHARGER_PARTITION_HOST_TYPE_MAX) {
		mca_log_err("host_type not support!");
		return NULL;
	}
	if (info_type >= CHARGER_PARTITION_INFO_TYPE_MAX || info_type >= part_info.size) {
		mca_log_err("info_type not support!");
		return NULL;
	}
	if (size >= CHARGER_PARTITION_BLOCK_SIZE) {
		mca_log_err("read %u size not support!", size);
		return NULL;
	}

	memset(rw_buf, 0, CHARGER_PARTITION_BLOCK_SIZE);
	ret = charger_scsi_read_partition(charger_partition->sdev, rw_buf,
					  part_info.start + info_type);
	if (ret) {
		mca_log_err("charger read error %d\n", ret);
		return NULL;
	}

	return rw_buf;
}
EXPORT_SYMBOL(charger_partition_read);

/* Rewrites the info_type block with size bytes of buf at its start. */
int charger_partition_write(enum charger_partition_host_type host_type,
			    enum charger_partition_info_type info_type, void *buf, unsigned int size)
{
	int ret;

	if (!charger_partition_rdy()) {
		mca_log_err("charger partition not rdy, can't do read!");
		return -1;
	}
	if (!rw_buf) {
		mca_log_err("rw_buf null, please alloc first!");
		return -1;
	}
	if (host_type >= CHARGER_PARTITION_HOST_TYPE_MAX) {
		mca_log_err("host_type not support!");
		return -1;
	}
	if (info_type >= CHARGER_PARTITION_INFO_TYPE_MAX || info_type >= part_info.size) {
		mca_log_err("info_type not support!");
		return -1;
	}
	if (size >= CHARGER_PARTITION_BLOCK_SIZE) {
		mca_log_err("read %u size not support!", size);
		return -1;
	}

	memset(rw_buf, 0, CHARGER_PARTITION_BLOCK_SIZE);
	ret = charger_scsi_read_partition(charger_partition->sdev, rw_buf,
					  part_info.start + info_type);
	if (ret) {
		mca_log_err("charger read error %d\n", ret);
		return -1;
	}

	memcpy(rw_buf, buf, size);
	ret = charger_scsi_write_partition(charger_partition->sdev, rw_buf,
					   part_info.start + info_type);
	if (ret) {
		mca_log_err("charger write error %d\n", ret);
		return -1;
	}

	return 0;
}
EXPORT_SYMBOL(charger_partition_write);

static void charger_partition_get_info_2(void)
{
	struct charger_partition_info_2 *info;
	int ret, i;

	mutex_lock(&charger_partition_info_lock);
	ret = charger_partition_alloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_2,
				      sizeof(*info));
	if (ret < 0) {
		mca_log_err("failed to alloc\n");
		for (i = 1; i <= CHARGER_PARTITION_DEALLOC_RETRY; i++) {
			if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
						      CHARGER_PARTITION_INFO_2, sizeof(*info)) >= 0)
				break;
			mca_log_err("[ChgPartition] failed to dealloc after alloc failure, retry %d\n",
				    i);
		}
		goto out;
	}

	info = charger_partition_read(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_2,
				      sizeof(*info));
	if (!info) {
		mca_log_err("failed to read\n");
		for (i = 1; i <= CHARGER_PARTITION_DEALLOC_RETRY; i++) {
			if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
						      CHARGER_PARTITION_INFO_2, sizeof(*info)) >= 0)
				break;
			mca_log_err("[ChgPartition] failed to dealloc, retry %d\n", i);
		}
		if (i > CHARGER_PARTITION_DEALLOC_RETRY)
			mca_log_err("[ChgPartition] failed to dealloc after retries\n");
		goto out;
	}

	charger_partition->info_2 = *info;
	mca_log_err("ret: %d, info_2->eu_mode: %u\n", ret, info->eu_mode);
	if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_2,
				      sizeof(*info)) < 0)
		mca_log_err("[ChgPartition] failed to dealloc\n");
out:
	mutex_unlock(&charger_partition_info_lock);
}

static void charger_partition_set_info_2(void)
{
	struct charger_partition_info_2 *info = &charger_partition->info_2;

	mutex_lock(&charger_partition_info_lock);
	if (charger_partition_alloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_2,
				    sizeof(*info)) < 0) {
		mca_log_err("failed to alloc\n");
	} else if (charger_partition_write(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_2,
					   info, sizeof(*info)) < 0) {
		mca_log_err("failed to write\n");
		if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
					      CHARGER_PARTITION_INFO_2, sizeof(*info)) < 0)
			mca_log_err("failed to dealloc\n");
	} else if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
					     CHARGER_PARTITION_INFO_2, sizeof(*info)) < 0) {
		mca_log_err("failed to dealloc\n");
	}
	mutex_unlock(&charger_partition_info_lock);
}

static int charger_partition_get_info_1(void)
{
	struct charger_partition_info_1 *info, *cur;
	int ret, i;

	mutex_lock(&charger_partition_info_lock);
	ret = charger_partition_alloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				      sizeof(*info));
	if (ret < 0) {
		mca_log_err("failed to alloc\n");
		for (i = 1; i <= CHARGER_PARTITION_DEALLOC_RETRY; i++) {
			if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
						      CHARGER_PARTITION_INFO_1, sizeof(*info)) >= 0)
				break;
			mca_log_err("[ChgPartition] failed to dealloc after alloc failure, retry %d\n",
				    i);
		}
		goto err;
	}

	info = charger_partition_read(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				      sizeof(*info));
	if (!info) {
		mca_log_err("failed to read\n");
		for (i = 1; i <= CHARGER_PARTITION_DEALLOC_RETRY; i++) {
			if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
						      CHARGER_PARTITION_INFO_1, sizeof(*info)) >= 0)
				break;
			mca_log_err("[ChgPartition] failed to dealloc, retry %d\n", i);
		}
		if (i > CHARGER_PARTITION_DEALLOC_RETRY)
			mca_log_err("[ChgPartition] failed to dealloc after retries\n");
		goto err;
	}

	cur = &charger_partition->info_1;
	*cur = *info;
	mca_log_err("ret: %d, mishow: 0x%0x, zero_speed_mode: %u, power_off_mode: %u, double85: %u, remove_temp_limit: %u, memory_test: %u, soc_limit: %d\n",
		    ret, cur->mishow, cur->zero_speed_mode, cur->power_off_mode, cur->double85,
		    cur->remove_temp_limit, cur->memory_test, cur->soc_limit);
	if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				      sizeof(*info)) < 0) {
		mca_log_err("failed to dealloc\n");
		goto err;
	}

	mutex_unlock(&charger_partition_info_lock);
	return 0;

err:
	mutex_unlock(&charger_partition_info_lock);
	return -1;
}

static int charger_partition_set_info_1(void)
{
	struct charger_partition_info_1 *info = &charger_partition->info_1;

	mutex_lock(&charger_partition_info_lock);
	if (charger_partition_alloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				    sizeof(*info)) < 0) {
		mca_log_err("failed to alloc\n");
		goto err;
	}
	if (charger_partition_write(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				    info, sizeof(*info)) < 0) {
		mca_log_err("failed to write\n");
		if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS,
					      CHARGER_PARTITION_INFO_1, sizeof(*info)) < 0)
			mca_log_err("failed to dealloc\n");
		goto err;
	}
	if (charger_partition_dealloc(CHARGER_PARTITION_HOST_UFS, CHARGER_PARTITION_INFO_1,
				      sizeof(*info)) < 0) {
		mca_log_err("failed to dealloc\n");
		goto err;
	}

	mutex_unlock(&charger_partition_info_lock);
	return 0;

err:
	mutex_unlock(&charger_partition_info_lock);
	return -1;
}

int charger_partition_write_eu_model(int value)
{
	if (!charger_partition) {
		mca_log_err("charger_partition init error\n");
		return -1;
	}

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	charger_partition->info_2.eu_mode = value;
	charger_partition_set_info_2();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_eu_model);

int charger_partition_get_eu_model(bool *is_eu_model)
{
	if (!charger_partition) {
		mca_log_err("charger_partition init error\n");
		return -1;
	}

	mutex_lock(&charger_partition_rmw_lock);
	*is_eu_model = charger_partition->info_2.eu_mode != 0;
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_get_eu_model);

int charger_partition_get_mishow(bool *mishow)
{
	if (!charger_partition) {
		mca_log_err("charger_partition init error\n");
		return -1;
	}

	mutex_lock(&charger_partition_rmw_lock);
	*mishow = charger_partition->info_1.mishow != 0;
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_get_mishow);

int charger_partition_read_batt_missing_time(uint32_t *time)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (charger_partition_get_info_1() >= 0) {
		*time = charger_partition->info_1.batt_missing_time;
		ret = 0;
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_read_batt_missing_time);

int charger_partition_write_batt_missing_time(uint32_t time)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_1();
	charger_partition->info_1.batt_missing_time = time;
	charger_partition_set_info_1();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_batt_missing_time);

int charger_partition_read_batt_missing_count(uint32_t *count)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (charger_partition_get_info_1() >= 0) {
		*count = charger_partition->info_1.batt_missing_count;
		ret = 0;
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_read_batt_missing_count);

int charger_partition_write_batt_missing_count(uint32_t count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_1();
	charger_partition->info_1.batt_missing_count = count;
	charger_partition_set_info_1();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_batt_missing_count);

#define CHARGER_PARTITION_INFO_1_READ(_name)					\
int charger_partition_read_##_name(int *value)					\
{										\
	if (!charger_partition)							\
		return -1;							\
	mutex_lock(&charger_partition_rmw_lock);				\
	charger_partition_get_info_1();						\
	*value = charger_partition->info_1._name;				\
	mutex_unlock(&charger_partition_rmw_lock);				\
	return 0;								\
}										\
EXPORT_SYMBOL(charger_partition_read_##_name)

#define CHARGER_PARTITION_INFO_1_WRITE(_name)					\
int charger_partition_write_##_name(int value)					\
{										\
	if (!charger_partition)							\
		return -1;							\
	mutex_lock(&charger_partition_rmw_lock);				\
	charger_partition_get_info_1();						\
	charger_partition->info_1._name = value;				\
	charger_partition_set_info_1();						\
	mutex_unlock(&charger_partition_rmw_lock);				\
	return 0;								\
}										\
EXPORT_SYMBOL(charger_partition_write_##_name)

CHARGER_PARTITION_INFO_1_READ(double85);
CHARGER_PARTITION_INFO_1_WRITE(double85);
CHARGER_PARTITION_INFO_1_WRITE(remove_temp_limit);
CHARGER_PARTITION_INFO_1_READ(memory_test);
CHARGER_PARTITION_INFO_1_WRITE(memory_test);
CHARGER_PARTITION_INFO_1_READ(soc_limit);
CHARGER_PARTITION_INFO_1_WRITE(soc_limit);

int charger_partition_read_batt_emerg_sn(char *sn)
{
	if (!sn || !charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_1();
	memcpy(sn, charger_partition->info_1.batt_emerg_sn,
	       sizeof(charger_partition->info_1.batt_emerg_sn));
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_read_batt_emerg_sn);

int charger_partition_write_batt_emerg_sn(const char *sn)
{
	if (!sn || !charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_1();
	memcpy(charger_partition->info_1.batt_emerg_sn, sn,
	       sizeof(charger_partition->info_1.batt_emerg_sn));
	charger_partition_set_info_1();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_batt_emerg_sn);

int charger_partition_read_ocd_count(int *ocd_count, int *hocd_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	*ocd_count = charger_partition->info_2.ocd_count;
	*hocd_count = charger_partition->info_2.hocd_count;
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_read_ocd_count);

int charger_partition_write_ocd_count(int ocd_count, int hocd_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	charger_partition->info_2.ocd_count = ocd_count;
	charger_partition->info_2.hocd_count = hocd_count;
	charger_partition_set_info_2();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_ocd_count);

int charger_partition_read_cuv_count(int *cuv_count, int *hcuv_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	*cuv_count = charger_partition->info_2.cuv_count;
	*hcuv_count = charger_partition->info_2.hcuv_count;
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_read_cuv_count);

int charger_partition_write_cuv_count(int cuv_count, int hcuv_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	charger_partition->info_2.cuv_count = cuv_count;
	charger_partition->info_2.hcuv_count = hcuv_count;
	charger_partition_set_info_2();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_cuv_count);

int charger_partition_read_hscd_count(int *hscd_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	*hscd_count = charger_partition->info_2.hscd_count;
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_read_hscd_count);

int charger_partition_write_hcsd_count(int hscd_count)
{
	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	charger_partition->info_2.hscd_count = hscd_count;
	charger_partition_set_info_2();
	mutex_unlock(&charger_partition_rmw_lock);

	return 0;
}
EXPORT_SYMBOL(charger_partition_write_hcsd_count);

int charger_partition_read_batt_safe_vlim(int *value)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (!charger_partition_get_info_1()) {
		*value = charger_partition->info_1.batt_safe_vlim;
		ret = 0;
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_read_batt_safe_vlim);

int charger_partition_write_batt_safe_vlim(int value)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (!charger_partition_get_info_1()) {
		charger_partition->info_1.batt_safe_vlim = value;
		ret = charger_partition_set_info_1();
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_write_batt_safe_vlim);

int charger_partition_read_batt_safe_ilim(int *value)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (!charger_partition_get_info_1()) {
		*value = charger_partition->info_1.batt_safe_ilim;
		ret = 0;
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_read_batt_safe_ilim);

int charger_partition_write_batt_safe_ilim(int value)
{
	int ret = -1;

	if (!charger_partition)
		return -1;

	mutex_lock(&charger_partition_rmw_lock);
	if (!charger_partition_get_info_1()) {
		charger_partition->info_1.batt_safe_ilim = value;
		ret = charger_partition_set_info_1();
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return ret;
}
EXPORT_SYMBOL(charger_partition_write_batt_safe_ilim);

static ssize_t charger_partition_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf);
static ssize_t charger_partition_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count);

static struct mca_sysfs_attr_info charger_partition_sysfs_field_tbl[] = {
	mca_sysfs_attr_rw(charger_partition_sysfs, 0664, CHARGER_PARTITION_PROP_MISHOW,
			  charger_partition_mishow),
	mca_sysfs_attr_rw(charger_partition_sysfs, 0664, CHARGER_PARTITION_PROP_POWEROFFMODE,
			  charger_partition_poweroffmode),
	mca_sysfs_attr_rw(charger_partition_sysfs, 0664, CHARGER_PARTITION_PROP_EU_MODE,
			  charger_partition_prop_eu_mode),
};

static struct attribute *charger_partition_sysfs_attrs[ARRAY_SIZE(charger_partition_sysfs_field_tbl) + 1];

static const struct attribute_group charger_partition_sysfs_attr_group = {
	.attrs = charger_partition_sysfs_attrs,
};

static ssize_t charger_partition_sysfs_show(struct device *dev, struct device_attribute *attr,
					    char *buf)
{
	struct mca_sysfs_attr_info *info;
	ssize_t count = 0;
	int val;

	info = mca_sysfs_lookup_attr(attr->attr.name, charger_partition_sysfs_field_tbl,
				     ARRAY_SIZE(charger_partition_sysfs_field_tbl));
	if (!info)
		return -EPERM;

	mutex_lock(&charger_partition_rmw_lock);
	switch (info->sysfs_attr_name) {
	case CHARGER_PARTITION_PROP_MISHOW:
		charger_partition_get_info_1();
		val = charger_partition->info_1.mishow;
		break;
	case CHARGER_PARTITION_PROP_POWEROFFMODE:
		charger_partition_get_info_1();
		val = charger_partition->info_1.power_off_mode;
		break;
	case CHARGER_PARTITION_PROP_EU_MODE:
		charger_partition_get_info_2();
		val = charger_partition->info_2.eu_mode;
		break;
	default:
		goto out;
	}
	count = scnprintf(buf, PAGE_SIZE, "%d\n", val);
out:
	mutex_unlock(&charger_partition_rmw_lock);

	return count;
}

static ssize_t charger_partition_sysfs_store(struct device *dev, struct device_attribute *attr,
					     const char *buf, size_t count)
{
	struct mca_sysfs_attr_info *info;
	int val = 0;

	info = mca_sysfs_lookup_attr(attr->attr.name, charger_partition_sysfs_field_tbl,
				     ARRAY_SIZE(charger_partition_sysfs_field_tbl));
	if (!info)
		return -EPERM;
	if (kstrtoint(buf, 0, &val))
		return -EINVAL;

	mutex_lock(&charger_partition_rmw_lock);
	switch (info->sysfs_attr_name) {
	case CHARGER_PARTITION_PROP_MISHOW:
		charger_partition_get_info_1();
		charger_partition->info_1.mishow = val;
		charger_partition_set_info_1();
		break;
	case CHARGER_PARTITION_PROP_POWEROFFMODE:
		charger_partition_get_info_1();
		charger_partition->info_1.power_off_mode = val;
		charger_partition_set_info_1();
		break;
	case CHARGER_PARTITION_PROP_EU_MODE:
		charger_partition_get_info_2();
		charger_partition->info_2.eu_mode = val;
		charger_partition_set_info_2();
		break;
	default:
		break;
	}
	mutex_unlock(&charger_partition_rmw_lock);

	return count;
}

static int check_charger_partition_header(void)
{
	struct charger_partition_header *hdr;
	int ret;

	hdr = kzalloc(CHARGER_PARTITION_BLOCK_SIZE, GFP_KERNEL);
	if (!hdr) {
		mca_log_err("malloc buf error!\n");
		return -1;
	}

	ret = charger_scsi_read_partition(charger_partition->sdev, hdr, part_info.start);
	if (ret) {
		mca_log_err("charger read error %d\n", ret);
		goto err;
	}

	mca_log_err("magic:0x%0x, version:%d\n", hdr->magic, hdr->version);
	if (hdr->magic != CHARGER_PARTITION_MAGIC) {
		mca_log_err("magic error, set to default!\n");
		hdr->magic = CHARGER_PARTITION_MAGIC;
	}
	hdr->initialized = 1;
	hdr->available = 1;

	ret = charger_scsi_write_partition(charger_partition->sdev, hdr, part_info.start);
	if (ret) {
		mca_log_err("charger write error %d\n", ret);
		goto err;
	}

	mca_log_err("initiablized ok\n");
	kfree(hdr);
	return 0;

err:
	kfree(hdr);
	return -1;
}

static bool get_charger_partition_info(void)
{
	struct charger_scsi_disk *sdkp;
	struct gendisk *disk;
	struct block_device *part;
	unsigned long idx;

	sdkp = dev_get_drvdata(&charger_partition->sdev->sdev_gendev);
	if (!sdkp) {
		mca_log_err("scsi disk is null\n");
		return false;
	}
	disk = sdkp->disk;
	if (!disk) {
		mca_log_err("gendisk is null\n");
		return false;
	}

	charger_partition->disk_name = disk->disk_name;
	mca_log_err("partion: %s, searching for charger partition\n", disk->disk_name);

	xa_for_each(&sdkp->disk->part_tbl, idx, part) {
		if (!part->bd_meta_info)
			continue;
		if (!strncmp((const char *)part->bd_meta_info->volname, "charger", 7)) {
			charger_partition->part_number = idx;
			part_info.start = (part->bd_start_sect << SECTOR_SHIFT) /
					  CHARGER_PARTITION_BLOCK_SIZE;
			part_info.size = (bdev_nr_sectors(part) << SECTOR_SHIFT) /
					 CHARGER_PARTITION_BLOCK_SIZE;
			mca_log_err("charger partition found: part_number:%lu start %llu(block) size %llu(block)\n",
				    idx, part_info.start, part_info.size);
			return true;
		}
		mca_log_info("part_number:%lu volname:%s is not charger partition, skip\n",
			     idx, part->bd_meta_info->volname);
	}

	mca_log_err("charger partition not found\n");
	return false;
}

static void charger_partition_prepare(void)
{
	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_1();
	charger_partition->info_1.power_off_mode = 2;
	charger_partition->info_1.zero_speed_mode = 2;
	charger_partition->info_1.rsvd = 0;
	charger_partition_set_info_1();
	charger_partition_get_info_1();
	mutex_unlock(&charger_partition_rmw_lock);

	mca_strategy_func_process(STRATEGY_FG, FG_EV_BATT_EMERG, 0);

	mutex_lock(&charger_partition_rmw_lock);
	charger_partition_get_info_2();
	mutex_unlock(&charger_partition_rmw_lock);

	if (charger_partition->info_2.eu_mode == 1)
		mca_event_block_notify(MCA_EVENT_TYPE_CHG_STATUS, EV_EU_MODEL,
				       &charger_partition->info_2.eu_mode);
}

static bool check_device_is_correct(struct scsi_device *sdev)
{
	const char *name = sdev->host->hostt->proc_name;

	if (strncmp(name, "ufshcd", 6)) {
		mca_log_err("proc name is not ufshcd, name: %s\n", name);
		return false;
	}

	return true;
}

static bool charger_partition_lookup(u64 lun)
{
	struct Scsi_Host *shost;

	shost = scsi_host_lookup(0);
	if (!shost)
		return false;

	charger_partition->sdev = scsi_device_lookup(shost, 0, 0, lun);
	scsi_host_put(shost);

	return charger_partition->sdev;
}

/*
 * The first pass after probe only loads info_2 and stays not ready, so the full setup runs
 * from the next pass.
 */
static void charger_partition_setup(void)
{
	check_charger_partition_header();
	charger_partition->ready = true;
	if (charger_partition->first_run) {
		mutex_lock(&charger_partition_rmw_lock);
		charger_partition_get_info_2();
		mutex_unlock(&charger_partition_rmw_lock);
		charger_partition->ready = false;
		charger_partition->first_run = false;
	} else {
		charger_partition_prepare();
	}
}

static void charger_partition_work(struct work_struct *work)
{
	static int retry;
	u64 lun;

	for (lun = 0; lun < CHARGER_PARTITION_LUN_MAX; lun++) {
		if (!charger_partition_lookup(lun)) {
			mca_log_err("not find, continue...\n");
			continue;
		}
		if (!check_device_is_correct(charger_partition->sdev)) {
			mca_log_err("not find finally, won't read charger partition!!!\n");
			return;
		}
		if (!get_charger_partition_info())
			continue;

		mca_log_err("get partition info ok\n");
		charger_partition_setup();
		break;
	}

	if (!charger_partition->ready && retry++ < CHARGER_PARTITION_RETRY_MAX) {
		mca_log_err("charger partition not ready, retry: %d/%d\n", retry,
			    CHARGER_PARTITION_RETRY_MAX);
		schedule_delayed_work(&charger_partition->work,
				      msecs_to_jiffies(CHARGER_PARTITION_RETRY_MS));
	}

	if (retry != CHARGER_PARTITION_RETRY_MAX)
		return;
	if (!charger_partition_lookup(0))
		return;
	if (!check_device_is_correct(charger_partition->sdev))
		return;
	if (!get_charger_partition_info())
		return;

	mca_log_err("get partition info ok\n");
	charger_partition_setup();
}

static int charger_partition_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;

	charger_partition = devm_kzalloc(dev, sizeof(*charger_partition), GFP_KERNEL);
	if (!charger_partition) {
		mca_log_err("out of memory\n");
		return -ENOMEM;
	}

	charger_partition->dev = dev;
	platform_set_drvdata(pdev, charger_partition);
	mca_sysfs_init_attrs(charger_partition_sysfs_attrs, charger_partition_sysfs_field_tbl,
			     ARRAY_SIZE(charger_partition_sysfs_field_tbl));
	mca_sysfs_create_link_group("charger", "charger_partition", dev,
				    &charger_partition_sysfs_attr_group);

	charger_partition->first_run = true;
	INIT_DELAYED_WORK(&charger_partition->work, charger_partition_work);
	schedule_delayed_work(&charger_partition->work, 0);
	mca_log_err("probe ok\n");

	return 0;
}

static void charger_partition_remove(struct platform_device *pdev)
{
	cancel_delayed_work(&charger_partition->work);
	mca_sysfs_remove_link_group("charger", "charger_partition", &pdev->dev,
				    &charger_partition_sysfs_attr_group);
	kfree(rw_buf);
	rw_buf = NULL;
	charger_partition = NULL;
}

static const struct of_device_id match_table[] = {
	{ .compatible = "xiaomi,charger_partition" },
	{ },
};

static struct platform_driver charger_partition_driver = {
	.driver = {
		.name = "charger_partition",
		.of_match_table = match_table,
	},
	.probe = charger_partition_probe,
	.remove = charger_partition_remove,
};

module_platform_driver(charger_partition_driver);

MODULE_DESCRIPTION("charger partition driver");
MODULE_AUTHOR("liluting@xiaomi.com");
MODULE_LICENSE("GPL v2");
