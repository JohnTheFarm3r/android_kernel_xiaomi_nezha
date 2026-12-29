// SPDX-License-Identifier: GPL-2.0-only

#include <linux/fs.h>
#include <linux/kfifo.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/timekeeping.h>
#include <linux/uaccess.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <miev/mievent.h>

#define MIEV_BUF_SIZE	4096
#define MIEV_FIFO_SIZE	SZ_64K
#define MIEV_SLOTS	10

#define MIEV_IOC_1	_IO('k', 1)
#define MIEV_IOC_2	_IOR('k', 2, int)
#define MIEV_IOC_3	_IOW('k', 3, int)

/*
 * An event is built in place in a slot buffer: struct misight_mievent,
 * followed by the text "EventId <id> -t <time> -paraList {...}".
 */
struct miev_slot {
	bool in_use;
	bool queued;
	unsigned int len;
	char *buf;
	struct work_struct work;
};

static struct miev_slot miev_slots[MIEV_SLOTS];
static unsigned int miev_next;
static DEFINE_SPINLOCK(miev_slot_lock);

static struct workqueue_struct *miev_wq;
static DEFINE_MUTEX(miev_lock);
static DECLARE_WAIT_QUEUE_HEAD(miev_wait);
/* Records: a u32 length followed by the event text. */
static struct kfifo miev_fifo;
static char miev_ubuf[MIEV_BUF_SIZE];

/* Takes the length of the oldest record. Called with miev_lock held. */
static bool miev_pop_len(u32 *len)
{
	if (kfifo_len(&miev_fifo) < sizeof(*len))
		return false;

	if (kfifo_out(&miev_fifo, len, sizeof(*len)) == sizeof(*len) &&
	    *len && *len <= MIEV_BUF_SIZE && *len <= kfifo_len(&miev_fifo))
		return true;

	pr_err("miev: fifo corrupted, reset\n");
	kfifo_reset(&miev_fifo);
	return false;
}

/* Drops the oldest records until @len fits. Called with miev_lock held. */
static int miev_push(const void *data, u32 len)
{
	u32 old;

	while (kfifo_avail(&miev_fifo) < sizeof(len) + len) {
		if (!miev_pop_len(&old))
			break;
		kfifo_skip_count(&miev_fifo, old);
	}

	if (kfifo_avail(&miev_fifo) < sizeof(len) + len)
		return -ENOSPC;

	kfifo_in(&miev_fifo, &len, sizeof(len));
	kfifo_in(&miev_fifo, data, len);
	return 0;
}

static void miev_store(const void *data, unsigned int len)
{
	int ret;

	mutex_lock(&miev_lock);
	ret = miev_push(data, len);
	mutex_unlock(&miev_lock);

	if (ret)
		pr_err("miev: event of %u bytes dropped\n", len);
	else
		wake_up_interruptible(&miev_wait);
}

static void miev_work(struct work_struct *work)
{
	struct miev_slot *slot = container_of(work, struct miev_slot, work);

	miev_store(slot->buf + sizeof(struct misight_mievent), slot->len);
	WRITE_ONCE(slot->queued, false);
}

static struct miev_slot *miev_slot_get(void)
{
	struct miev_slot *slot = NULL;
	unsigned long flags;
	int i, n;

	spin_lock_irqsave(&miev_slot_lock, flags);
	for (i = 0; i < MIEV_SLOTS; i++) {
		n = (miev_next + i) % MIEV_SLOTS;
		if (!miev_slots[n].in_use && !READ_ONCE(miev_slots[n].queued)) {
			slot = &miev_slots[n];
			slot->in_use = true;
			miev_next = (n + 1) % MIEV_SLOTS;
			break;
		}
	}
	spin_unlock_irqrestore(&miev_slot_lock, flags);

	if (slot)
		memset(slot->buf, 0, MIEV_BUF_SIZE);
	return slot;
}

static struct miev_slot *miev_event_slot(struct misight_mievent *event)
{
	struct miev_slot *slot;

	if (!event || !event->buf_ptr)
		return NULL;
	slot = container_of(event->buf_ptr, struct miev_slot, buf);
	if (slot < miev_slots || slot >= miev_slots + MIEV_SLOTS)
		return NULL;
	return slot;
}

struct misight_mievent *cdev_tevent_alloc(unsigned int eventid)
{
	struct misight_mievent *event;
	struct miev_slot *slot;
	int n;

	if (!miev_wq)
		return NULL;

	slot = miev_slot_get();
	if (!slot) {
		pr_err("miev: no free event buffer\n");
		return NULL;
	}

	event = (struct misight_mievent *)slot->buf;
	event->eventid = eventid;
	event->para_cnt = 0;
	event->time = ktime_get_real_seconds();
	event->buf_ptr = &slot->buf;

	n = snprintf(slot->buf + sizeof(*event), MIEV_BUF_SIZE - sizeof(*event),
		     "EventId %d -t %lld -paraList {", eventid, event->time);
	event->used_size = sizeof(*event) + n;
	return event;
}
EXPORT_SYMBOL_GPL(cdev_tevent_alloc);

static int miev_append(struct misight_mievent *event, const char *fmt, ...)
{
	char *pos = (char *)event + event->used_size;
	size_t room = MIEV_BUF_SIZE - event->used_size;
	va_list args;
	int n;

	va_start(args, fmt);
	n = vsnprintf(pos, room, fmt, args);
	va_end(args);

	/* Keep one byte for the closing brace. */
	if (n >= room - 1) {
		*pos = '\0';
		return -ENOSPC;
	}

	event->used_size += n;
	event->para_cnt++;
	return 0;
}

int cdev_tevent_add_int(struct misight_mievent *event, const char *key,
			long value)
{
	if (!miev_event_slot(event) || event->used_size >= MIEV_BUF_SIZE - 1)
		return -1;

	if (miev_append(event, event->para_cnt ? ",\"%s\":%ld" : "\"%s\":%ld",
			key, value)) {
		pr_err("miev: no room for %s\n", key);
		return -1;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(cdev_tevent_add_int);

int cdev_tevent_add_str(struct misight_mievent *event, const char *key,
			const char *value)
{
	if (!miev_event_slot(event) || event->used_size >= MIEV_BUF_SIZE - 1)
		return -1;

	if (miev_append(event, event->para_cnt ? ",\"%s\":\"%s\"" : "\"%s\":\"%s\"",
			key, value)) {
		pr_err("miev: no room for %s\n", key);
		return -1;
	}
	return 0;
}
EXPORT_SYMBOL_GPL(cdev_tevent_add_str);

int cdev_tevent_write(struct misight_mievent *event)
{
	struct miev_slot *slot = miev_event_slot(event);

	if (!slot || !event->para_cnt || event->used_size >= MIEV_BUF_SIZE - 1)
		return -1;

	slot->buf[event->used_size++] = '}';
	slot->len = event->used_size - sizeof(*event);

	/* Events can be raised from atomic context, the fifo lock sleeps. */
	if (in_task() && preemptible()) {
		miev_store(slot->buf + sizeof(*event), slot->len);
	} else {
		WRITE_ONCE(slot->queued, true);
		queue_work(miev_wq, &slot->work);
	}
	return 0;
}
EXPORT_SYMBOL_GPL(cdev_tevent_write);

void cdev_tevent_destroy(struct misight_mievent *event)
{
	struct miev_slot *slot = miev_event_slot(event);
	unsigned long flags;

	if (!slot)
		return;

	spin_lock_irqsave(&miev_slot_lock, flags);
	slot->in_use = false;
	spin_unlock_irqrestore(&miev_slot_lock, flags);
}
EXPORT_SYMBOL_GPL(cdev_tevent_destroy);

static ssize_t miev_read(struct file *file, char __user *ubuf, size_t count,
			 loff_t *ppos)
{
	unsigned int copied = 0;
	int ret = 0;
	u32 len;

	mutex_lock(&miev_lock);
	if (miev_pop_len(&len)) {
		/* One record per read, a short buffer gets it truncated. */
		ret = kfifo_to_user(&miev_fifo, ubuf, min_t(size_t, count, len), &copied);
		kfifo_skip_count(&miev_fifo, len - copied);
	}
	mutex_unlock(&miev_lock);

	return ret ? ret : copied;
}

static ssize_t miev_write(struct file *file, const char __user *ubuf,
			  size_t count, loff_t *ppos)
{
	size_t len = min_t(size_t, count, MIEV_BUF_SIZE);
	int ret;

	mutex_lock(&miev_lock);
	if (copy_from_user(miev_ubuf, ubuf, len)) {
		mutex_unlock(&miev_lock);
		return -EFAULT;
	}
	ret = miev_push(miev_ubuf, len);
	mutex_unlock(&miev_lock);
	if (ret)
		return ret;

	wake_up_interruptible(&miev_wait);
	return len;
}

static __poll_t miev_poll(struct file *file, poll_table *wait)
{
	__poll_t mask = 0;

	poll_wait(file, &miev_wait, wait);
	mutex_lock(&miev_lock);
	if (!kfifo_is_empty(&miev_fifo))
		mask = EPOLLIN | EPOLLRDNORM;
	mutex_unlock(&miev_lock);
	return mask;
}

static long miev_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	if (_IOC_TYPE(cmd) != 'k')
		return -EINVAL;

	switch (cmd) {
	case MIEV_IOC_1:
	case MIEV_IOC_2:
	case MIEV_IOC_3:
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations miev_fops = {
	.owner = THIS_MODULE,
	.read = miev_read,
	.write = miev_write,
	.poll = miev_poll,
	.unlocked_ioctl = miev_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice miev_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "miev",
	.fops = &miev_fops,
};

static void miev_free_slots(void)
{
	int i;

	for (i = 0; i < MIEV_SLOTS; i++) {
		kfree(miev_slots[i].buf);
		miev_slots[i].buf = NULL;
	}
}

static int __init miev_init(void)
{
	int i, ret;

	ret = kfifo_alloc(&miev_fifo, MIEV_FIFO_SIZE, GFP_KERNEL);
	if (ret)
		return ret;

	for (i = 0; i < MIEV_SLOTS; i++) {
		miev_slots[i].buf = kzalloc(MIEV_BUF_SIZE, GFP_KERNEL);
		if (!miev_slots[i].buf) {
			ret = -ENOMEM;
			goto err_slots;
		}
		INIT_WORK(&miev_slots[i].work, miev_work);
	}

	miev_wq = alloc_ordered_workqueue("miev_workqueue", WQ_MEM_RECLAIM);
	if (!miev_wq) {
		ret = -ENOMEM;
		goto err_slots;
	}

	ret = misc_register(&miev_misc);
	if (ret)
		goto err_wq;
	return 0;

err_wq:
	destroy_workqueue(miev_wq);
	miev_wq = NULL;
err_slots:
	miev_free_slots();
	kfifo_free(&miev_fifo);
	return ret;
}
module_init(miev_init);

static void __exit miev_exit(void)
{
	misc_deregister(&miev_misc);
	destroy_workqueue(miev_wq);
	miev_free_slots();
	kfifo_free(&miev_fifo);
}
module_exit(miev_exit);

MODULE_DESCRIPTION("Kernel event log transfer to userspace");
MODULE_LICENSE("GPL");
