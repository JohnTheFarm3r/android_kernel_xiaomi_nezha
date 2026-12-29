// SPDX-License-Identifier: GPL-2.0-only

#include <linux/delay.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/remoteproc/qcom_rproc.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define T1_GPIO_MAX	12
/* mi-t1-gpio-3 drives the T2 VCTRL2 line. */
#define T1_VCTRL2	2
/* Seconds after a modem power-up before VCTRL2 is released. */
#define T1_VCTRL2_HOLD	15

struct t1_pin {
	struct gpio_desc *desc;
	int label;
};

struct mi_t1 {
	struct device *dev;
	struct mutex lock;
	struct t1_pin pin[T1_GPIO_MAX];
	u32 count;
	bool t2;
	/* Userspace writes are ignored while the modem recovers. */
	bool locked;
	bool ssr_down;
	bool vctrl2_pending;
	wait_queue_head_t vctrl2_wq;
	struct task_struct *vctrl2_thread;
	struct notifier_block ssr_nb;
	void *ssr;
};

static void mi_t1_set(struct mi_t1 *t, int i, char c)
{
	int ret;

	if (c != '0' && c != '1') {
		dev_err(t->dev, "gpio %d: invalid value %c\n", i, c);
		return;
	}

	mutex_lock(&t->lock);
	ret = gpiod_direction_output_raw(t->pin[i].desc, c == '1');
	mutex_unlock(&t->lock);
	if (ret)
		dev_err(t->dev, "gpio %d: set failed: %d\n", i, ret);
}

static int mi_t1_get(struct mi_t1 *t, int i)
{
	int val;

	mutex_lock(&t->lock);
	val = gpiod_get_raw_value(t->pin[i].desc);
	mutex_unlock(&t->lock);
	return val;
}

static int mi_t1_vctrl2_thread(void *data)
{
	struct mi_t1 *t = data;
	int i;

	while (!kthread_should_stop()) {
		wait_event_interruptible(t->vctrl2_wq, READ_ONCE(t->vctrl2_pending) ||
					 kthread_should_stop());
		if (kthread_should_stop())
			break;
		WRITE_ONCE(t->vctrl2_pending, false);

		for (i = 0; i < T1_VCTRL2_HOLD; i++) {
			msleep(1000);
			if (READ_ONCE(t->ssr_down))
				break;
		}
		if (i < T1_VCTRL2_HOLD)
			continue;

		mi_t1_set(t, T1_VCTRL2, '0');
		WRITE_ONCE(t->locked, false);
	}

	return 0;
}

/*
 * When the modem goes down all T1 lines are dropped and VCTRL2 is held high
 * until the modem has been up again for T1_VCTRL2_HOLD seconds.
 */
static int mi_t1_ssr_notify(struct notifier_block *nb, unsigned long event,
			    void *data)
{
	struct mi_t1 *t = container_of(nb, struct mi_t1, ssr_nb);
	int i;

	if (!t->t2)
		return NOTIFY_OK;

	switch (event) {
	case QCOM_SSR_AFTER_POWERUP:
		WRITE_ONCE(t->ssr_down, false);
		WRITE_ONCE(t->vctrl2_pending, true);
		wake_up_interruptible(&t->vctrl2_wq);
		break;
	case QCOM_SSR_BEFORE_SHUTDOWN:
		for (i = 0; i < t->count; i++)
			mi_t1_set(t, i, '0');
		mi_t1_set(t, T1_VCTRL2, '1');
		WRITE_ONCE(t->locked, true);
		WRITE_ONCE(t->ssr_down, true);
		break;
	default:
		break;
	}

	return NOTIFY_OK;
}

/* Patterns for which VCTRL2 stays high instead of being pulsed. */
static const char * const mi_t1_vctrl2_hold[] = {
	"1000110100", "1000110000", "1000111100", "1000111000", "0000101000",
	"0000100000", "1000110101", "1000110001", "1000101100", "1000101101",
};

static ssize_t mi_t1_proc_write(struct file *file, const char __user *ubuf,
				size_t count, loff_t *ppos)
{
	struct mi_t1 *t = pde_data(file_inode(file));
	char buf[T1_GPIO_MAX + 1] = { };
	size_t len;
	int i;

	if (READ_ONCE(t->locked))
		return count;
	if (!count)
		return -EINVAL;

	len = min_t(size_t, count, t->count);
	if (copy_from_user(buf, ubuf, len))
		return -EFAULT;

	for (i = 0; i < len; i++)
		if (buf[i] == '0' || buf[i] == '1')
			mi_t1_set(t, i, buf[i]);

	if (!t->t2)
		return count;

	for (i = 0; i < ARRAY_SIZE(mi_t1_vctrl2_hold); i++) {
		if (!strcmp(buf, mi_t1_vctrl2_hold[i])) {
			mi_t1_set(t, T1_VCTRL2, '1');
			return count;
		}
	}

	if (len == t->count) {
		mi_t1_set(t, T1_VCTRL2, '1');
		usleep_range(100, 110);
		mi_t1_set(t, T1_VCTRL2, '0');
	}

	return count;
}

static int mi_t1_proc_show(struct seq_file *m, void *v)
{
	struct mi_t1 *t = m->private;
	int i;

	seq_printf(m, "GPIO cout=%d : \n", t->count);
	for (i = 0; i < t->count; i++)
		seq_printf(m, "GPIO-%d state=%d \n", t->pin[i].label,
			   (u8)mi_t1_get(t, i));
	return 0;
}

static int mi_t1_proc_open(struct inode *inode, struct file *file)
{
	return single_open(file, mi_t1_proc_show, pde_data(inode));
}

static const struct proc_ops mi_t1_proc_ops = {
	.proc_open = mi_t1_proc_open,
	.proc_read = seq_read,
	.proc_write = mi_t1_proc_write,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int mi_t1_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np = dev->of_node;
	const char *product;
	struct mi_t1 *t;
	u32 first = 0;
	int i, gpio, gpio0 = 0, ret;
	char name[16];

	t = devm_kzalloc(dev, sizeof(*t), GFP_KERNEL);
	if (!t)
		return -ENOMEM;
	t->dev = dev;
	mutex_init(&t->lock);
	init_waitqueue_head(&t->vctrl2_wq);

	ret = of_property_read_u32(np, "gpio-count", &t->count);
	if (ret)
		return dev_err_probe(dev, ret, "no gpio-count\n");
	if (t->count > T1_GPIO_MAX || t->count <= T1_VCTRL2)
		return dev_err_probe(dev, -EINVAL, "bad gpio-count %u\n", t->count);
	of_property_read_u32(np, "first-gpio", &first);

	if (!of_property_read_string(np, "product-name", &product))
		t->t2 = !strcmp(product, "nezha");

	for (i = 0; i < t->count; i++) {
		snprintf(name, sizeof(name), "mi-t1-gpio-%d", i + 1);
		gpio = of_get_named_gpio(np, name, 0);
		if (gpio < 0)
			return dev_err_probe(dev, gpio, "no %s\n", name);
		ret = devm_gpio_request(dev, gpio, name);
		if (ret)
			return dev_err_probe(dev, ret, "request %s\n", name);
		t->pin[i].desc = gpio_to_desc(gpio);
		ret = gpiod_direction_output_raw(t->pin[i].desc, 0);
		if (ret)
			return dev_err_probe(dev, ret, "set %s\n", name);

		/* Numbers shown in /proc are relative to the first T1 line. */
		if (!i)
			gpio0 = gpio;
		t->pin[i].label = first + gpio - gpio0;
	}

	if (t->t2)
		mi_t1_set(t, T1_VCTRL2, '1');

	t->vctrl2_thread = kthread_run(mi_t1_vctrl2_thread, t, "mi_t1_vctrl2");
	if (IS_ERR(t->vctrl2_thread))
		return dev_err_probe(dev, PTR_ERR(t->vctrl2_thread), "vctrl2 thread\n");

	t->ssr_nb.notifier_call = mi_t1_ssr_notify;
	t->ssr = qcom_register_ssr_notifier("mpss", &t->ssr_nb);
	if (IS_ERR(t->ssr)) {
		ret = PTR_ERR(t->ssr);
		goto err_thread;
	}

	if (!proc_create_data("modem_t1_gpio_ctrl", 0644, NULL, &mi_t1_proc_ops, t)) {
		ret = -ENOMEM;
		goto err_ssr;
	}

	platform_set_drvdata(pdev, t);
	return 0;

err_ssr:
	qcom_unregister_ssr_notifier(t->ssr, &t->ssr_nb);
err_thread:
	kthread_stop(t->vctrl2_thread);
	return ret;
}

static void mi_t1_remove(struct platform_device *pdev)
{
	struct mi_t1 *t = platform_get_drvdata(pdev);

	remove_proc_entry("modem_t1_gpio_ctrl", NULL);
	qcom_unregister_ssr_notifier(t->ssr, &t->ssr_nb);
	kthread_stop(t->vctrl2_thread);
}

static const struct of_device_id mi_t1_of_match[] = {
	{ .compatible = "mdm,mi_t1_chip" },
	{ }
};
MODULE_DEVICE_TABLE(of, mi_t1_of_match);

static struct platform_driver mi_t1_driver = {
	.probe = mi_t1_probe,
	.remove = mi_t1_remove,
	.driver = {
		.name = "gpio-mi-t1",
		.of_match_table = mi_t1_of_match,
	},
};
module_platform_driver(mi_t1_driver);

MODULE_DESCRIPTION("Driver for mi_t1 GPIO control");
MODULE_LICENSE("GPL v2");
