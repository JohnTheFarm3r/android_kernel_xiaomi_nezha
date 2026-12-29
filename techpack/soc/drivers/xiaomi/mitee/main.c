// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2021, Linaro Limited
 *
 * TEE driver for the secure VM of Xiaomi devices.
 */

#include <linux/err.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/tee_core.h>
#include <linux/tee_drv.h>
#include "mitee.h"

#define MITEE_POOL_MIN_ORDER	9

static void mitee_get_version(struct tee_device *teedev,
			      struct tee_ioctl_version_data *vers)
{
	struct mitee *mitee = tee_get_drvdata(teedev);

	vers->impl_id = TEE_IMPL_ID_OPTEE;
	vers->impl_caps = TEE_OPTEE_CAP_TZ;
	vers->gen_caps = TEE_GEN_CAP_GP;
	if (teedev == mitee->teedev)
		vers->gen_caps |= TEE_GEN_CAP_REG_MEM;
}

static int mitee_open(struct tee_context *ctx)
{
	struct mitee_context *mctx;

	mctx = kzalloc(sizeof(*mctx), GFP_KERNEL);
	if (!mctx)
		return -ENOMEM;

	mutex_init(&mctx->mutex);
	INIT_LIST_HEAD(&mctx->sessions);
	ctx->cap_memref_null = true;
	ctx->data = mctx;

	return 0;
}

static void mitee_release(struct tee_context *ctx)
{
	if (!ctx->data)
		return;

	mitee_close_all_sessions(ctx);
	kfree(ctx->data);
	ctx->data = NULL;
}

static int mitee_supp_open(struct tee_context *ctx)
{
	struct mitee *mitee = tee_get_drvdata(ctx->teedev);
	int ret = 0;

	mutex_lock(&mitee->supp.mutex);
	if (mitee->supp.ctx)
		ret = -EBUSY;
	else
		mitee->supp.ctx = ctx;
	mutex_unlock(&mitee->supp.mutex);

	return ret;
}

static void mitee_supp_close(struct tee_context *ctx)
{
	struct mitee *mitee = tee_get_drvdata(ctx->teedev);

	mitee_supp_release(&mitee->supp);
}

static const struct tee_driver_ops mitee_clnt_ops = {
	.get_version = mitee_get_version,
	.open = mitee_open,
	.release = mitee_release,
	.open_session = mitee_open_session,
	.close_session = mitee_close_session,
	.invoke_func = mitee_invoke_func,
	.cancel_req = mitee_cancel_req,
	.shm_register = mitee_msgq_shm_register,
	.shm_unregister = mitee_msgq_shm_unregister,
};

static const struct tee_desc mitee_clnt_desc = {
	.name = "optee-clnt",
	.ops = &mitee_clnt_ops,
	.owner = THIS_MODULE,
};

static const struct tee_driver_ops mitee_supp_ops = {
	.get_version = mitee_get_version,
	.open = mitee_supp_open,
	.release = mitee_supp_close,
	.supp_recv = mitee_supp_recv,
	.supp_send = mitee_supp_send,
};

static const struct tee_desc mitee_supp_desc = {
	.name = "optee-supp",
	.ops = &mitee_supp_ops,
	.owner = THIS_MODULE,
	.flags = TEE_DESC_PRIVILEGED,
};

static int mitee_register_devices(struct mitee *mitee)
{
	int ret;

	mitee->teedev = tee_device_alloc(&mitee_clnt_desc, NULL, mitee->pool,
					 mitee);
	if (IS_ERR(mitee->teedev))
		return PTR_ERR(mitee->teedev);

	mitee->supp_teedev = tee_device_alloc(&mitee_supp_desc, NULL,
					      mitee->pool, mitee);
	if (IS_ERR(mitee->supp_teedev)) {
		ret = PTR_ERR(mitee->supp_teedev);
		goto err_clnt;
	}

	ret = tee_device_register(mitee->teedev);
	if (ret)
		goto err_supp;
	ret = tee_device_register(mitee->supp_teedev);
	if (ret)
		goto err_supp;

	return 0;

err_supp:
	tee_device_unregister(mitee->supp_teedev);
err_clnt:
	tee_device_unregister(mitee->teedev);
	return ret;
}

static int mitee_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct mitee *mitee;
	phys_addr_t shm_pa;
	void *pool_va;
	bool tui;
	int ret;

	np = of_find_compatible_node(NULL, NULL, "xiaomi,mitee");
	if (!np)
		return -ENODEV;
	tui = of_property_read_bool(np, "tui-supported");
	of_node_put(np);

	mitee = devm_kzalloc(dev, sizeof(*mitee), GFP_KERNEL);
	if (!mitee)
		return -ENOMEM;
	mitee_supp_init(&mitee->supp);

	ret = mitee_msgq_init(pdev, &shm_pa);
	if (ret)
		return ret;

	pool_va = memremap(shm_pa, MITEE_POOL_SIZE, MEMREMAP_WB);
	if (!pool_va) {
		ret = -ENOMEM;
		goto err_msgq;
	}

	mitee->pool = tee_shm_pool_alloc_res_mem((unsigned long)pool_va, shm_pa,
						 MITEE_POOL_SIZE,
						 MITEE_POOL_MIN_ORDER);
	if (IS_ERR(mitee->pool)) {
		ret = PTR_ERR(mitee->pool);
		goto err_unmap;
	}

	ret = mitee_log_init(shm_pa + MITEE_POOL_SIZE, MITEE_LOG_SIZE);
	if (ret)
		goto err_pool;

	if (tui) {
		ret = mitee_tui_init();
		if (ret)
			goto err_log;
	}

	ret = mitee_register_devices(mitee);
	if (ret)
		goto err_tui;

	ret = mitee_msgq_start();
	if (ret)
		goto err_devices;

	return 0;

err_devices:
	tee_device_unregister(mitee->supp_teedev);
	tee_device_unregister(mitee->teedev);
err_tui:
	if (tui)
		mitee_tui_exit();
err_log:
	mitee_log_exit();
err_pool:
	tee_shm_pool_free(mitee->pool);
err_unmap:
	memunmap(pool_va);
err_msgq:
	mitee_msgq_exit();
	return ret;
}

static const struct of_device_id mitee_of_match[] = {
	{ .compatible = "xiaomi,mitee-hlos-ipc" },
	{ }
};
MODULE_DEVICE_TABLE(of, mitee_of_match);

static struct platform_driver mitee_driver = {
	.probe = mitee_probe,
	.driver = {
		.name = "mitee",
		.of_match_table = mitee_of_match,
		.suppress_bind_attrs = true,
	},
};

static int __init mitee_init(void)
{
	int ret;

	ret = mitee_tee_init();
	if (ret)
		return ret;

	ret = platform_driver_register(&mitee_driver);
	if (ret)
		mitee_tee_exit();

	return ret;
}
/* No exit: the receive thread cannot be stopped */
module_init(mitee_init);

MODULE_AUTHOR("Linaro");
MODULE_AUTHOR("XiaoMi Limited");
MODULE_DESCRIPTION("OP-TEE driver");
MODULE_VERSION("1.0");
MODULE_LICENSE("GPL");
