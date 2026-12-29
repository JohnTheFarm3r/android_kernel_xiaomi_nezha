// SPDX-License-Identifier: GPL-2.0-only
/*
 * Trusted UI: passes display commands of the VM to a service in user space.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/anon_inodes.h>
#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/fs.h>
#include <linux/idr.h>
#include <linux/jiffies.h>
#include <linux/kref.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/uaccess.h>
#include <linux/vmalloc.h>
#include "mitee.h"

#define TUI_IOC_MAGIC		't'
#define TUI_IOC_NOTIFY		_IO(TUI_IOC_MAGIC, 1)
#define TUI_IOC_GET_CMD		_IO(TUI_IOC_MAGIC, 2)
#define TUI_IOC_SEND_RESPONSE	_IO(TUI_IOC_MAGIC, 3)
#define TUI_IOC_FREE_BUFFER	_IO(TUI_IOC_MAGIC, 4)
#define TUI_IOC_SIGNAL		_IO(TUI_IOC_MAGIC, 5)
#define TUI_IOC_REGISTER	_IO(TUI_IOC_MAGIC, 6)
#define TUI_IOC_SHM_ALLOC	_IO(TUI_IOC_MAGIC, 7)
#define TUI_IOC_SHM_FREE	_IO(TUI_IOC_MAGIC, 8)

#define TUI_NAME_LEN		16
#define TUI_SHM_MAPPED		1

#define TUI_NOTIFY_ID		0x0a0b0c0d
#define TUI_NOTIFY_CANCEL	12

#define TUI_CMD_TIMEOUT		(5 * HZ)

enum tui_cmd {
	TUI_CMD_NONE,
	TUI_CMD_GET_RESOLUTION,
	TUI_CMD_START,
	TUI_CMD_STOP,
	TUI_CMD_GET_FONT,
};

enum tui_ret {
	TUI_RET_OK = 0,
	TUI_RET_UNKNOWN_CMD = 1,
	TUI_RET_ERROR = 3,
	TUI_RET_TIMEOUT = 8,
};

struct tui_response {
	u32 cmd;
	u32 ret;
	union {
		struct {
			u32 width;
			u32 height;
		} resolution;
		struct {
			char name[TUI_NAME_LEN];
			u32 flags;
			u32 id;
			u64 size;
		} shm;
	};
};

static_assert(sizeof(struct tui_response) == 40);

struct tui_response_arg {
	u64 ptr;
	u64 len;
};

struct tui_shm_arg {
	char name[TUI_NAME_LEN];
	u64 size;
	u32 flags;
	u32 id;
	s32 fd;
	u32 reserved;
};

static_assert(sizeof(struct tui_shm_arg) == 40);

struct tui_resolution {
	u64 width;
	u64 height;
	u64 reserved[2];
};

/* Referenced by the id, by the file descriptor and during a font transfer */
struct tui_shm {
	struct kref ref;
	void *va;
	size_t size;
};

static atomic_t tui_open_count;
static DECLARE_WAIT_QUEUE_HEAD(tui_event_wait);
static atomic_t tui_event;
static DECLARE_COMPLETION(tui_response_done);

/* Protects tui_cmd and tui_response */
static DEFINE_SPINLOCK(tui_lock);
static u32 tui_cmd;
static struct tui_response tui_response;

static DEFINE_MUTEX(tui_token_mutex);
static u32 tui_token;

/* Protects tui_shm_idr */
static DEFINE_MUTEX(tui_shm_mutex);
static DEFINE_IDR(tui_shm_idr);

static struct tui_shm *tui_font;
static size_t tui_font_size;

static void tui_shm_release(struct kref *ref)
{
	struct tui_shm *shm = container_of(ref, struct tui_shm, ref);

	vfree(shm->va);
	kfree(shm);
}

static void tui_shm_put(struct tui_shm *shm)
{
	kref_put(&shm->ref, tui_shm_release);
}

static struct tui_shm *tui_shm_get(u32 id)
{
	struct tui_shm *shm;

	mutex_lock(&tui_shm_mutex);
	shm = idr_find(&tui_shm_idr, id);
	if (shm)
		kref_get(&shm->ref);
	mutex_unlock(&tui_shm_mutex);

	return shm;
}

static int tui_shm_remove(u32 id)
{
	struct tui_shm *shm;

	mutex_lock(&tui_shm_mutex);
	shm = idr_remove(&tui_shm_idr, id);
	mutex_unlock(&tui_shm_mutex);
	if (!shm)
		return -EINVAL;
	tui_shm_put(shm);

	return 0;
}

static int tui_shm_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct tui_shm *shm = file->private_data;

	return remap_vmalloc_range(vma, shm->va, vma->vm_pgoff);
}

static int tui_shm_close(struct inode *inode, struct file *file)
{
	tui_shm_put(file->private_data);

	return 0;
}

static const struct file_operations tui_shm_fops = {
	.owner		= THIS_MODULE,
	.mmap		= tui_shm_mmap,
	.release	= tui_shm_close,
};

static int tui_shm_alloc(struct tui_shm_arg __user *uarg)
{
	struct tui_shm_arg arg;
	struct tui_shm *shm;
	int id, fd;

	if (copy_from_user(&arg, uarg, sizeof(arg)))
		return -EFAULT;
	if (arg.flags || !arg.name[0] || !arg.size || arg.size > INT_MAX)
		return -EINVAL;
	arg.name[TUI_NAME_LEN - 1] = '\0';

	shm = kzalloc(sizeof(*shm), GFP_KERNEL);
	if (!shm)
		return -ENOMEM;
	kref_init(&shm->ref);
	shm->size = PAGE_ALIGN(arg.size);
	shm->va = vmalloc_user(shm->size);
	if (!shm->va) {
		kfree(shm);
		return -ENOMEM;
	}

	/* The file descriptor holds the second reference */
	kref_get(&shm->ref);
	mutex_lock(&tui_shm_mutex);
	id = idr_alloc(&tui_shm_idr, shm, 1, 0, GFP_KERNEL);
	mutex_unlock(&tui_shm_mutex);
	if (id < 0) {
		tui_shm_put(shm);
		tui_shm_put(shm);
		return id;
	}

	fd = anon_inode_getfd(arg.name, &tui_shm_fops, shm, O_RDWR);
	if (fd < 0) {
		tui_shm_put(shm);
		tui_shm_remove(id);
		return fd;
	}

	arg.flags = TUI_SHM_MAPPED;
	arg.id = id;
	arg.fd = fd;
	if (copy_to_user(uarg, &arg, sizeof(arg)))
		return -EFAULT;

	return 0;
}

static int tui_shm_free(struct tui_shm_arg __user *uarg)
{
	struct tui_shm_arg arg;

	if (copy_from_user(&arg, uarg, sizeof(arg)))
		return -EFAULT;
	if (arg.flags)
		return -EINVAL;

	return tui_shm_remove(arg.id);
}

static u32 tui_send_cmd(u32 cmd, struct tui_response *response)
{
	/* Codes of the service */
	static const u32 ret_map[] = {
		TUI_RET_OK, TUI_RET_ERROR, TUI_RET_UNKNOWN_CMD,
	};
	unsigned long left;

	if (!atomic_read(&tui_open_count)) {
		pr_err("no service for trusted UI command %u\n", cmd);
		return TUI_RET_ERROR;
	}

	spin_lock(&tui_lock);
	tui_cmd = cmd;
	reinit_completion(&tui_response_done);
	spin_unlock(&tui_lock);

	atomic_set(&tui_event, 1);
	wake_up_interruptible(&tui_event_wait);
	left = wait_for_completion_timeout(&tui_response_done, TUI_CMD_TIMEOUT);

	spin_lock(&tui_lock);
	tui_cmd = TUI_CMD_NONE;
	*response = tui_response;
	spin_unlock(&tui_lock);

	if (!left) {
		pr_err("no response to trusted UI command %u\n", cmd);
		return TUI_RET_TIMEOUT;
	}
	if (response->cmd != cmd || response->ret >= ARRAY_SIZE(ret_map)) {
		pr_err("invalid response to trusted UI command %u\n", cmd);
		return TUI_RET_ERROR;
	}

	return ret_map[response->ret];
}

static void tui_font_put(void)
{
	if (tui_font)
		tui_shm_put(tui_font);
	tui_font = NULL;
	tui_font_size = 0;
}

/* The VM reads the font in chunks of @cmd->b bytes, starting at @cmd->c */
static u32 tui_get_font(struct optee_msg_param_value *cmd, void *buf,
			size_t size, size_t *len)
{
	struct tui_response response;
	u64 offset = cmd->c;
	size_t n;
	u32 ret;

	if (!offset) {
		tui_font_put();
		ret = tui_send_cmd(TUI_CMD_GET_FONT, &response);
		if (ret)
			return ret;

		tui_font = tui_shm_get(response.shm.id);
		if (!tui_font)
			return TUI_RET_ERROR;
		tui_shm_remove(response.shm.id);
		tui_font_size = min_t(u64, response.shm.size, tui_font->size);
	}

	if (!tui_font || !buf || offset > tui_font_size)
		return TUI_RET_ERROR;

	n = min3((u64)size, cmd->b, tui_font_size - offset);
	memcpy(buf, tui_font->va + offset, n);
	cmd->b = offset ? n : tui_font_size;
	*len = n;

	if (offset + n >= tui_font_size)
		tui_font_put();

	return TUI_RET_OK;
}

/**
 * mitee_tui_command() - Execute a trusted UI command of the VM
 * @cmd:	command, updated with the result
 * @buf:	buffer for the result or NULL
 * @size:	size of @buf
 * @len:	returns the number of bytes of the result
 *
 * The caller serializes the commands.
 */
u32 mitee_tui_command(struct optee_msg_param_value *cmd, void *buf, size_t size,
		      size_t *len)
{
	struct tui_resolution *resolution = buf;
	struct tui_response response;
	u32 id = cmd->a;
	u32 ret;

	switch (id) {
	case TUI_CMD_GET_RESOLUTION:
		if (!buf || size < sizeof(*resolution))
			return TUI_RET_ERROR;
		ret = tui_send_cmd(id, &response);
		if (ret)
			return ret;
		resolution->width = response.resolution.width;
		resolution->height = response.resolution.height;
		*len = sizeof(*resolution);
		return TUI_RET_OK;
	case TUI_CMD_START:
		return tui_send_cmd(id, &response);
	case TUI_CMD_STOP:
		ret = tui_send_cmd(id, &response);
		if (!ret)
			cmd->a = 0;
		return ret;
	case TUI_CMD_GET_FONT:
		return tui_get_font(cmd, buf, size, len);
	default:
		return TUI_RET_UNKNOWN_CMD;
	}
}

static int tui_receive_response(struct tui_response_arg __user *uarg)
{
	struct tui_response response = {};
	struct tui_response_arg arg;

	if (copy_from_user(&arg, uarg, sizeof(arg)))
		return -EFAULT;
	if (arg.len > sizeof(response) ||
	    copy_from_user(&response, u64_to_user_ptr(arg.ptr), arg.len))
		return -EFAULT;

	spin_lock(&tui_lock);
	tui_response = response;
	complete(&tui_response_done);
	spin_unlock(&tui_lock);

	return 0;
}

static int tui_get_cmd(u32 __user *uarg)
{
	u32 cmd;

	spin_lock(&tui_lock);
	cmd = tui_cmd;
	spin_unlock(&tui_lock);

	return put_user(cmd, uarg);
}

static void tui_signal(void)
{
	int ret = 0;

	mutex_lock(&tui_token_mutex);
	/* The VM returns -1 if it has no trusted UI session */
	if (!tui_token || tui_token == U32_MAX)
		ret = mitee_msgq_notify_connect(TUI_NOTIFY_ID, &tui_token);
	if (!ret)
		ret = mitee_msgq_notify_signal(tui_token, TUI_NOTIFY_CANCEL);
	mutex_unlock(&tui_token_mutex);

	if (ret)
		pr_err("failed to signal the trusted UI: %d\n", ret);
}

static long tui_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	void __user *uarg = (void __user *)arg;

	switch (cmd) {
	case TUI_IOC_GET_CMD:
		return tui_get_cmd(uarg);
	case TUI_IOC_SEND_RESPONSE:
		return tui_receive_response(uarg);
	case TUI_IOC_SIGNAL:
		tui_signal();
		return 0;
	case TUI_IOC_SHM_ALLOC:
		return tui_shm_alloc(uarg);
	case TUI_IOC_SHM_FREE:
		return tui_shm_free(uarg);
	case TUI_IOC_NOTIFY:
	case TUI_IOC_FREE_BUFFER:
	case TUI_IOC_REGISTER:
		/* Used by the service, nothing to do here */
		return 0;
	default:
		return -ENOTTY;
	}
}

static __poll_t tui_poll(struct file *file, poll_table *wait)
{
	poll_wait(file, &tui_event_wait, wait);

	return atomic_xchg(&tui_event, 0) ? EPOLLIN | EPOLLRDNORM : 0;
}

static int tui_open(struct inode *inode, struct file *file)
{
	atomic_inc(&tui_open_count);

	return 0;
}

static int tui_release(struct inode *inode, struct file *file)
{
	atomic_dec(&tui_open_count);

	return 0;
}

static const struct file_operations tui_fops = {
	.owner		= THIS_MODULE,
	.open		= tui_open,
	.release	= tui_release,
	.unlocked_ioctl	= tui_ioctl,
	.poll		= tui_poll,
};

static struct miscdevice tui_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "mitee-tui",
	.fops	= &tui_fops,
};

static struct miscdevice tui_supp_dev = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "mitee-tui-supp",
	.fops	= &tui_fops,
};

int mitee_tui_init(void)
{
	int ret;

	ret = misc_register(&tui_dev);
	if (ret)
		return ret;

	ret = misc_register(&tui_supp_dev);
	if (ret)
		misc_deregister(&tui_dev);

	return ret;
}

void mitee_tui_exit(void)
{
	misc_deregister(&tui_supp_dev);
	misc_deregister(&tui_dev);
}
