// SPDX-License-Identifier: GPL-2.0-only
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/fs.h>
#include <linux/io.h>
#include <linux/log2.h>
#include <linux/minmax.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/proc_fs.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <soc/qcom/minidump.h>
#include "mitee.h"

/* Layout of the log memory, written by the VM */
#define MITEE_LOG_KEY_OFFSET	369
#define MITEE_LOG_KEY_SIZE	345
#define MITEE_LOG_DATA_OFFSET	971

/* Positions count all bytes ever written, @size is a power of two */
struct mitee_log_ring {
	u32 alloc;
	u32 put;
	u32 size;
};

struct mitee_log_hdr {
	struct mitee_log_ring log;
	struct mitee_log_ring boot_log;
};

static void *mitee_log_mem;
static size_t mitee_log_size;
static struct proc_dir_entry *mitee_log_entry;
static struct proc_dir_entry *mitee_log_key_entry;
static DECLARE_WAIT_QUEUE_HEAD(mitee_log_wait);

/* Protects the read positions, all readers share them */
static DEFINE_MUTEX(mitee_log_mutex);
static u32 mitee_log_pos;
static u32 mitee_boot_log_pos;

void mitee_log_notify(void)
{
	wake_up_interruptible(&mitee_log_wait);
}

static bool mitee_log_valid(u32 size, u32 boot_size)
{
	return is_power_of_2(size) && is_power_of_2(boot_size) &&
	       (u64)size + boot_size + MITEE_LOG_DATA_OFFSET <= mitee_log_size;
}

static bool mitee_log_pending(void)
{
	struct mitee_log_hdr *hdr = mitee_log_mem;

	return READ_ONCE(hdr->log.put) != READ_ONCE(mitee_log_pos) ||
	       READ_ONCE(hdr->boot_log.put) != READ_ONCE(mitee_boot_log_pos);
}

static ssize_t mitee_log_copy(char __user *buf, size_t count,
			      struct mitee_log_ring *ring, u32 size,
			      const u8 *data, u32 *pos)
{
	u32 put = smp_load_acquire(&ring->put);
	u32 alloc = READ_ONCE(ring->alloc);
	u32 start = *pos;
	u32 offset, first;

	if (alloc - start > size) {
		pr_warn_ratelimited("log overflow, messages are lost\n");
		start = alloc - size;
	}
	/* The VM reserves space before it writes the message */
	if ((s32)(put - start) <= 0)
		return 0;

	count = min_t(size_t, count, put - start);
	offset = start & (size - 1);
	first = min_t(size_t, count, size - offset);
	if (copy_to_user(buf, data + offset, first) ||
	    copy_to_user(buf + first, data, count - first))
		return -EFAULT;

	WRITE_ONCE(*pos, start + count);

	return count;
}

static ssize_t mitee_log_read(struct file *file, char __user *buf, size_t count,
			      loff_t *ppos)
{
	struct mitee_log_hdr *hdr = mitee_log_mem;
	const u8 *data = mitee_log_mem + MITEE_LOG_DATA_OFFSET;
	u32 size = READ_ONCE(hdr->log.size);
	u32 boot_size = READ_ONCE(hdr->boot_log.size);
	ssize_t ret;

	/* The memory is empty until the VM has started */
	if (!mitee_log_valid(size, boot_size))
		return 0;

	mutex_lock(&mitee_log_mutex);
	ret = mitee_log_copy(buf, count, &hdr->boot_log, boot_size,
			     data + size, &mitee_boot_log_pos);
	if (!ret)
		ret = mitee_log_copy(buf, count, &hdr->log, size, data,
				     &mitee_log_pos);
	mutex_unlock(&mitee_log_mutex);

	return ret;
}

static __poll_t mitee_log_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &mitee_log_wait, wait);

	return mitee_log_pending() ? EPOLLIN | EPOLLRDNORM : 0;
}

static int mitee_log_open(struct inode *inode, struct file *file)
{
	return nonseekable_open(inode, file);
}

static const struct proc_ops mitee_log_ops = {
	.proc_open	= mitee_log_open,
	.proc_read	= mitee_log_read,
	.proc_poll	= mitee_log_poll,
};

static ssize_t mitee_log_key_read(struct file *file, char __user *buf,
				  size_t count, loff_t *ppos)
{
	return simple_read_from_buffer(buf, count, ppos,
				       mitee_log_mem + MITEE_LOG_KEY_OFFSET,
				       MITEE_LOG_KEY_SIZE);
}

static const struct proc_ops mitee_log_key_ops = {
	.proc_read	= mitee_log_key_read,
	.proc_lseek	= default_llseek,
};

int mitee_log_init(phys_addr_t pa, size_t size)
{
	struct md_region md = {
		.name = "MITEELOG",
		.phys_addr = pa,
		.size = size,
	};

	mitee_log_mem = memremap(pa, size, MEMREMAP_WB);
	if (!mitee_log_mem)
		return -ENOMEM;
	mitee_log_size = size;
	memset(mitee_log_mem, 0, size);

	mitee_log_entry = proc_create("mitee_log", 0444, NULL, &mitee_log_ops);
	mitee_log_key_entry = proc_create("mitee_log_key", 0444, NULL,
					  &mitee_log_key_ops);
	if (!mitee_log_entry || !mitee_log_key_entry) {
		mitee_log_exit();
		return -ENOMEM;
	}

	md.virt_addr = (uintptr_t)mitee_log_mem;
	if (msm_minidump_add_region(&md) < 0)
		pr_warn("failed to add the log to the minidump\n");

	return 0;
}

void mitee_log_exit(void)
{
	proc_remove(mitee_log_key_entry);
	proc_remove(mitee_log_entry);
	memunmap(mitee_log_mem);
}
