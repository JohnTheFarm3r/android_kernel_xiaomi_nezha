// SPDX-License-Identifier: GPL-2.0-only

#include <linux/delay.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/miscdevice.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/platform_device.h>

#define ST54SPI_GET_GPIO	_IOW(0xEB, 0x01, unsigned int)
#define ST54SPI_SET_GPIO	_IOW(0xEB, 0x02, unsigned int)
#define ST54SPI_RESET_GPIO	_IOW(0xEB, 0x03, unsigned int)

/* Time the eSE needs on each nRESET level. */
#define ST54SPI_RESET_MS	10

struct st54spi_gpio {
	struct miscdevice misc;
	struct gpio_desc *nreset;
};

static long st54spi_gpio_ioctl(struct file *file, unsigned int cmd,
			       unsigned long arg)
{
	struct st54spi_gpio *st = container_of(file->private_data,
					       struct st54spi_gpio, misc);

	switch (cmd) {
	case ST54SPI_GET_GPIO:
		return gpiod_get_raw_value(st->nreset);
	case ST54SPI_SET_GPIO:
		if (arg > 1)
			return -ENOIOCTLCMD;
		/* Only releasing reset is supported, 0 is accepted and ignored. */
		if (arg && !gpiod_get_raw_value(st->nreset)) {
			gpiod_set_raw_value(st->nreset, 1);
			msleep(ST54SPI_RESET_MS);
		}
		return 0;
	case ST54SPI_RESET_GPIO:
		gpiod_set_raw_value(st->nreset, 0);
		msleep(ST54SPI_RESET_MS);
		gpiod_set_raw_value(st->nreset, 1);
		return 0;
	default:
		return -ENOIOCTLCMD;
	}
}

static const struct file_operations st54spi_gpio_fops = {
	.owner = THIS_MODULE,
	.unlocked_ioctl = st54spi_gpio_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
};

static int st54spi_gpio_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct st54spi_gpio *st;
	int gpio, ret;

	st = devm_kzalloc(dev, sizeof(*st), GFP_KERNEL);
	if (!st)
		return -ENOMEM;

	gpio = of_get_named_gpio(dev->of_node, "gpio-power_nreset", 0);
	if (gpio < 0)
		return dev_err_probe(dev, gpio, "no gpio-power_nreset\n");
	ret = devm_gpio_request_one(dev, gpio, GPIOF_OUT_INIT_HIGH, "st54spi_gpio");
	if (ret)
		return dev_err_probe(dev, ret, "request gpio-power_nreset\n");
	st->nreset = gpio_to_desc(gpio);

	st->misc.minor = MISC_DYNAMIC_MINOR;
	st->misc.name = "st54spi_gpio";
	st->misc.fops = &st54spi_gpio_fops;
	st->misc.parent = dev;
	platform_set_drvdata(pdev, st);

	return misc_register(&st->misc);
}

static void st54spi_gpio_remove(struct platform_device *pdev)
{
	struct st54spi_gpio *st = platform_get_drvdata(pdev);

	misc_deregister(&st->misc);
}

static const struct of_device_id st54spi_gpio_of_match[] = {
	{ .compatible = "st,st54spi_gpio" },
	{ }
};
MODULE_DEVICE_TABLE(of, st54spi_gpio_of_match);

static struct platform_driver st54spi_gpio_driver = {
	.probe = st54spi_gpio_probe,
	.remove = st54spi_gpio_remove,
	.driver = {
		.name = "st54spi_gpio",
		.of_match_table = st54spi_gpio_of_match,
	},
};
module_platform_driver(st54spi_gpio_driver);

MODULE_ALIAS("st54spi_gpio");
MODULE_DESCRIPTION("ST54SPI GPIO driver");
MODULE_LICENSE("GPL");
