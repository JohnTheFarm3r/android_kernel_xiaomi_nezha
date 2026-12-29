// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2019, 2021 The Linux Foundation. All rights reserved.
 * Copyright (c) 2023 Qualcomm Innovation Center, Inc. All rights reserved.
 */

#include <linux/err.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/module.h>
#include <linux/panic_notifier.h>
#include <linux/reboot.h>
#include <linux/pm.h>
#include <linux/of_address.h>
#include <linux/nvmem-consumer.h>

struct qcom_reboot_reason {
	struct device *dev;
	struct notifier_block reboot_nb;
	struct notifier_block panic_nb;
	struct nvmem_cell *nvmem_cell;
};

struct poweroff_reason {
	const char *cmd;
	unsigned char pon_reason;
};

static struct poweroff_reason reasons[] = {
	{ "recovery",			0x01 },
	{ "bootloader",			0x02 },
	{ "rtc",			0x03 },
	{ "dm-verity device corrupted",	0x04 },
	{ "dm-verity enforcing",	0x05 },
	{ "keys clear",			0x06 },
	{ "ffus",			0x40 },
	{ "ffuf",			0x41 },
	{ "panic",			0x21 },
	{ NULL,				0x20 },
};

#define RESTART_REASON_EIO	3
#define RESTART_REASON_PANIC	8
#define RESTART_REASON_NORMAL	9

static struct qcom_reboot_reason *ffu_reboot;

static int qcom_reboot_reason_write(struct qcom_reboot_reason *reboot,
				    struct poweroff_reason *reason)
{
	return nvmem_cell_write(reboot->nvmem_cell, &reason->pon_reason,
				sizeof(reason->pon_reason));
}

/* Stores the result of a UFS firmware update before the reboot it needs. */
int ufs_ffu_reboot_reason_reboot(void *ptr)
{
	struct poweroff_reason *reason;
	char *cmd = ptr;

	if (!ffu_reboot)
		return NOTIFY_BAD;
	if (!cmd)
		return NOTIFY_OK;

	for (reason = reasons; reason->cmd; reason++) {
		if (!strcmp(cmd, reason->cmd)) {
			qcom_reboot_reason_write(ffu_reboot, reason);
			break;
		}
	}

	return NOTIFY_OK;
}
EXPORT_SYMBOL_GPL(ufs_ffu_reboot_reason_reboot);

static int qcom_reboot_reason_reboot(struct notifier_block *this,
				     unsigned long event, void *ptr)
{
	char *cmd = ptr;
	struct qcom_reboot_reason *reboot = container_of(this,
		struct qcom_reboot_reason, reboot_nb);
	struct poweroff_reason *reason;

	if (!cmd) {
		qcom_reboot_reason_write(reboot, &reasons[RESTART_REASON_NORMAL]);
		return NOTIFY_OK;
	}

	for (reason = reasons; reason->cmd; reason++) {
		if (!strcmp(cmd, reason->cmd))
			break;
	}

	/* The panic notifier stores the reason for this one. */
	if (reason == &reasons[RESTART_REASON_EIO])
		panic("%s", cmd);

	qcom_reboot_reason_write(reboot, reason);

	return NOTIFY_OK;
}

static int panic_prep_restart(struct notifier_block *this,
			      unsigned long event, void *ptr)
{
	struct qcom_reboot_reason *reboot = container_of(this,
		struct qcom_reboot_reason, panic_nb);

	if (!strcmp(reasons[RESTART_REASON_EIO].cmd, ptr))
		qcom_reboot_reason_write(reboot, &reasons[RESTART_REASON_EIO]);
	else
		qcom_reboot_reason_write(reboot, &reasons[RESTART_REASON_PANIC]);

	return NOTIFY_DONE;
}

static int qcom_reboot_reason_probe(struct platform_device *pdev)
{
	struct qcom_reboot_reason *reboot;

	reboot = devm_kzalloc(&pdev->dev, sizeof(*reboot), GFP_KERNEL);
	if (!reboot)
		return -ENOMEM;

	reboot->dev = &pdev->dev;

	reboot->nvmem_cell = nvmem_cell_get(reboot->dev, "restart_reason");

	if (IS_ERR(reboot->nvmem_cell))
		return PTR_ERR(reboot->nvmem_cell);

	reboot->reboot_nb.notifier_call = qcom_reboot_reason_reboot;
	reboot->reboot_nb.priority = 255;
	register_reboot_notifier(&reboot->reboot_nb);

	reboot->panic_nb.notifier_call = panic_prep_restart;
	reboot->panic_nb.priority = INT_MAX;
	atomic_notifier_chain_register(&panic_notifier_list, &reboot->panic_nb);

	platform_set_drvdata(pdev, reboot);
	ffu_reboot = reboot;

	return 0;
}

static void qcom_reboot_reason_remove(struct platform_device *pdev)
{
	struct qcom_reboot_reason *reboot = platform_get_drvdata(pdev);

	ffu_reboot = NULL;
	atomic_notifier_chain_unregister(&panic_notifier_list, &reboot->panic_nb);
	unregister_reboot_notifier(&reboot->reboot_nb);
}

static const struct of_device_id of_qcom_reboot_reason_match[] = {
	{ .compatible = "qcom,reboot-reason", },
	{},
};
MODULE_DEVICE_TABLE(of, of_qcom_reboot_reason_match);

static struct platform_driver qcom_reboot_reason_driver = {
	.probe = qcom_reboot_reason_probe,
	.remove = qcom_reboot_reason_remove,
	.driver = {
		.name = "qcom-reboot-reason",
		.of_match_table = of_match_ptr(of_qcom_reboot_reason_match),
	},
};

module_platform_driver(qcom_reboot_reason_driver);

MODULE_DESCRIPTION("MSM Reboot Reason Driver");
MODULE_LICENSE("GPL");
