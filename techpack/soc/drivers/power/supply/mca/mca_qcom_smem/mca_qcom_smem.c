// SPDX-License-Identifier: GPL-2.0-only
/*
 * Reads the battery info entry the bootloader leaves in qcom shared memory
 * and reports whether the device booted in zero speed start mode.
 */
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/soc/qcom/smem.h>
#include <linux/mca/common/mca_log.h>

#define MCA_LOG_TAG "mca_smem"

#define SMEM_BATT_INFO	81

struct smem_batt_info {
	u32 rsvd[8];
	u32 zero_speed_start_mode;
};

static_assert(offsetof(struct smem_batt_info, zero_speed_start_mode) == 0x20);
static_assert(sizeof(struct smem_batt_info) == 0x24);

struct smem_batt_info *batt_info;

int mca_qcom_smem_is_zero_speed(void)
{
	return batt_info->zero_speed_start_mode;
}
EXPORT_SYMBOL(mca_qcom_smem_is_zero_speed);

static int __init mca_qcom_smem_init(void)
{
	int ret;

	batt_info = NULL;
	ret = qcom_smem_alloc(QCOM_SMEM_HOST_ANY, SMEM_BATT_INFO, sizeof(*batt_info));
	if (ret < 0 && ret != -EEXIST) {
		mca_log_err("unable to allocate shared state entry\n");
		return -EPROBE_DEFER;
	}

	batt_info = qcom_smem_get(QCOM_SMEM_HOST_ANY, SMEM_BATT_INFO, NULL);
	if (IS_ERR(batt_info)) {
		mca_log_err("Unable to acquire shared state entry\n");
		return -EPROBE_DEFER;
	}

	mca_log_err("mca qcom smem init done, zero_speed_start_mode: %d\n",
		    batt_info->zero_speed_start_mode);

	return 0;
}

/* The entry lives in shared memory owned by the smem driver: nothing to free. */
static void __exit mca_qcom_smem_exit(void)
{
}

module_init(mca_qcom_smem_init);
module_exit(mca_qcom_smem_exit);

MODULE_DESCRIPTION("mca get smem info");
MODULE_AUTHOR("liuliang10@xiaomi.com");
MODULE_LICENSE("GPL v2");
