// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2021, Linaro Limited
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/i2c.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/slab.h>
#include "mitee.h"
#include "optee_rpc_cmd.h"

/* Call back into a driver, extends optee_rpc_cmd.h */
#define MITEE_RPC_CMD_CALLBACK		90

/* Shared memory type of buffers for clients, extends optee_rpc_cmd.h */
#define MITEE_RPC_SHM_TYPE_GLOBAL	2

/* First value of the callback, the second is the driver */
#define MITEE_CALLBACK_MEM_ALLOC	0
#define MITEE_CALLBACK_MEM_FREE		1
#define MITEE_CALLBACK_TUI		3

#define MITEE_CALLBACK_OWNER_MEM	0
#define MITEE_CALLBACK_OWNER_TUI	1

struct mitee_wait {
	struct list_head node;
	struct completion c;
	u32 key;
};

static DEFINE_MUTEX(mitee_wait_mutex);
static LIST_HEAD(mitee_waits);

static bool mitee_param_is(const struct optee_msg_param *param, u32 type)
{
	return (param->attr & OPTEE_MSG_ATTR_TYPE_MASK) == type;
}

/* The notification can be sent before anybody waits for it */
static struct mitee_wait *mitee_wait_get(u32 key)
{
	struct mitee_wait *w;

	mutex_lock(&mitee_wait_mutex);
	list_for_each_entry(w, &mitee_waits, node)
		if (w->key == key)
			goto out;

	w = kmalloc(sizeof(*w), GFP_KERNEL);
	if (w) {
		init_completion(&w->c);
		w->key = key;
		list_add_tail(&w->node, &mitee_waits);
	}
out:
	mutex_unlock(&mitee_wait_mutex);
	return w;
}

void mitee_rpc_abort_waits(void)
{
	struct mitee_wait *w;

	mutex_lock(&mitee_wait_mutex);
	list_for_each_entry(w, &mitee_waits, node)
		complete(&w->c);
	mutex_unlock(&mitee_wait_mutex);
}

static u32 mitee_rpc_notification(struct optee_msg_arg *arg)
{
	struct mitee_wait *w;

	if (arg->num_params != 1 ||
	    !mitee_param_is(&arg->params[0], OPTEE_MSG_ATTR_TYPE_VALUE_INPUT))
		return TEEC_ERROR_BAD_PARAMETERS;

	switch (arg->params[0].u.value.a) {
	case OPTEE_RPC_NOTIFICATION_WAIT:
		w = mitee_wait_get(arg->params[0].u.value.b);
		if (!w)
			return TEEC_ERROR_OUT_OF_MEMORY;
		wait_for_completion(&w->c);
		mutex_lock(&mitee_wait_mutex);
		list_del(&w->node);
		mutex_unlock(&mitee_wait_mutex);
		kfree(w);
		return TEEC_SUCCESS;
	case OPTEE_RPC_NOTIFICATION_SEND:
		w = mitee_wait_get(arg->params[0].u.value.b);
		if (!w)
			return TEEC_ERROR_OUT_OF_MEMORY;
		complete(&w->c);
		return TEEC_SUCCESS;
	default:
		return TEEC_ERROR_BAD_PARAMETERS;
	}
}

static u32 mitee_rpc_get_time(struct optee_msg_arg *arg)
{
	struct timespec64 ts;

	if (arg->num_params != 1 ||
	    !mitee_param_is(&arg->params[0], OPTEE_MSG_ATTR_TYPE_VALUE_OUTPUT))
		return TEEC_ERROR_BAD_PARAMETERS;

	ktime_get_real_ts64(&ts);
	arg->params[0].u.value.a = ts.tv_sec;
	arg->params[0].u.value.b = ts.tv_nsec;

	return TEEC_SUCCESS;
}

static u32 mitee_rpc_suspend(struct optee_msg_arg *arg)
{
	if (arg->num_params != 1 ||
	    !mitee_param_is(&arg->params[0], OPTEE_MSG_ATTR_TYPE_VALUE_INPUT))
		return TEEC_ERROR_BAD_PARAMETERS;

	msleep_interruptible(arg->params[0].u.value.a);

	return TEEC_SUCCESS;
}

static struct tee_shm *mitee_rpc_alloc_suppl(struct tee_context *ctx, size_t sz)
{
	struct mitee *mitee = tee_get_drvdata(ctx->teedev);
	struct tee_shm *shm = ERR_PTR(-ENOMEM);
	struct tee_param param = {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT,
		.u.value.a = OPTEE_RPC_SHM_TYPE_APPL,
		.u.value.b = sz,
	};

	if (mitee_supp_thrd_req(ctx, OPTEE_RPC_CMD_SHM_ALLOC, 1, &param))
		return shm;

	mutex_lock(&mitee->supp.mutex);
	/* Increases count as secure world doesn't have a reference */
	if (mitee->supp.ctx)
		shm = tee_shm_get_from_id(mitee->supp.ctx, param.u.value.c);
	mutex_unlock(&mitee->supp.mutex);

	return shm;
}

static u32 mitee_rpc_shm_alloc(struct tee_context *ctx,
			       struct optee_msg_arg *arg)
{
	struct tee_shm *shm;
	size_t size;

	if (arg->num_params != 1 ||
	    !mitee_param_is(&arg->params[0], OPTEE_MSG_ATTR_TYPE_VALUE_INPUT))
		return TEEC_ERROR_BAD_PARAMETERS;

	size = arg->params[0].u.value.b;
	switch (arg->params[0].u.value.a) {
	case OPTEE_RPC_SHM_TYPE_APPL:
		shm = mitee_rpc_alloc_suppl(ctx, size);
		break;
	case OPTEE_RPC_SHM_TYPE_KERNEL:
		shm = tee_shm_alloc_priv_buf(ctx, size);
		break;
	case MITEE_RPC_SHM_TYPE_GLOBAL:
		shm = tee_shm_alloc_user_buf(ctx, size);
		break;
	default:
		return TEEC_ERROR_BAD_PARAMETERS;
	}
	if (IS_ERR(shm))
		return TEEC_ERROR_OUT_OF_MEMORY;

	arg->params[0].attr = OPTEE_MSG_ATTR_TYPE_TMEM_OUTPUT;
	arg->params[0].u.tmem.buf_ptr = shm->paddr;
	arg->params[0].u.tmem.size = shm->size;
	arg->params[0].u.tmem.shm_ref = (unsigned long)shm;

	return TEEC_SUCCESS;
}

static u32 mitee_rpc_shm_free(struct tee_context *ctx,
			      struct optee_msg_arg *arg)
{
	struct tee_param param = {
		.attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT,
		.u.value.a = OPTEE_RPC_SHM_TYPE_APPL,
	};
	struct tee_shm *shm;

	if (arg->num_params != 1 ||
	    !mitee_param_is(&arg->params[0], OPTEE_MSG_ATTR_TYPE_VALUE_INPUT))
		return TEEC_ERROR_BAD_PARAMETERS;

	shm = (struct tee_shm *)(unsigned long)arg->params[0].u.value.b;
	if (!shm)
		return TEEC_ERROR_BAD_PARAMETERS;

	switch (arg->params[0].u.value.a) {
	case OPTEE_RPC_SHM_TYPE_APPL:
		param.u.value.b = shm->id;
		/* The supplicant holds the last reference */
		tee_shm_put(shm);
		mitee_supp_thrd_req(ctx, OPTEE_RPC_CMD_SHM_FREE, 1, &param);
		return TEEC_SUCCESS;
	case OPTEE_RPC_SHM_TYPE_KERNEL:
	case MITEE_RPC_SHM_TYPE_GLOBAL:
		tee_shm_free(shm);
		return TEEC_SUCCESS;
	default:
		return TEEC_ERROR_BAD_PARAMETERS;
	}
}

static u32 mitee_i2c_transfer(struct tee_param *params)
{
	struct tee_param_memref *ref = &params[2].u.memref;
	u32 ret = TEEC_ERROR_BAD_PARAMETERS;
	struct i2c_adapter *adapter;
	struct i2c_msg msg = {};

	if (!ref->shm || !ref->size || ref->size > U16_MAX ||
	    IS_ERR(tee_shm_get_va(ref->shm, ref->shm_offs + ref->size - 1)))
		return ret;

	adapter = i2c_get_adapter(params[0].u.value.b);
	if (!adapter)
		return ret;

	if (params[1].u.value.a & OPTEE_RPC_I2C_FLAGS_TEN_BIT) {
		if (!i2c_check_functionality(adapter, I2C_FUNC_10BIT_ADDR))
			goto out;
		msg.flags = I2C_M_TEN;
	}

	switch (params[0].u.value.a) {
	case OPTEE_RPC_I2C_TRANSFER_RD:
		msg.flags |= I2C_M_RD;
		break;
	case OPTEE_RPC_I2C_TRANSFER_WR:
		break;
	default:
		goto out;
	}

	msg.addr = params[0].u.value.c;
	msg.buf = tee_shm_get_va(ref->shm, ref->shm_offs);
	msg.len = ref->size;

	if (i2c_transfer(adapter, &msg, 1) < 0) {
		ret = TEEC_ERROR_COMMUNICATION;
	} else {
		params[3].u.value.a = msg.len;
		ret = TEEC_SUCCESS;
	}
out:
	i2c_put_adapter(adapter);
	return ret;
}

static u32 mitee_rpc_i2c_transfer(struct optee_msg_arg *arg)
{
	static const u8 attr[] = {
		TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT,
		TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT,
		TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT,
		TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT,
	};
	struct tee_param params[ARRAY_SIZE(attr)];
	u32 ret;
	int i;

	if (arg->num_params != ARRAY_SIZE(attr) ||
	    mitee_from_msg_param(params, ARRAY_SIZE(attr), arg->params))
		return TEEC_ERROR_BAD_PARAMETERS;

	for (i = 0; i < ARRAY_SIZE(attr); i++)
		if (params[i].attr != attr[i])
			return TEEC_ERROR_BAD_PARAMETERS;

	ret = mitee_i2c_transfer(params);
	if (!ret && mitee_to_msg_param(arg->params, ARRAY_SIZE(attr), params))
		ret = TEEC_ERROR_BAD_PARAMETERS;

	return ret;
}

static u32 mitee_rpc_tui(struct optee_msg_arg *arg)
{
	struct tee_param param;
	void *buf = NULL;
	size_t size = 0;
	size_t len = 0;
	u32 ret;

	if (arg->num_params < 2 ||
	    mitee_param_is(&arg->params[1], OPTEE_MSG_ATTR_TYPE_NONE))
		return TEEC_ERROR_BAD_PARAMETERS;

	if (arg->num_params > 2 &&
	    !mitee_param_is(&arg->params[2], OPTEE_MSG_ATTR_TYPE_NONE)) {
		if (mitee_from_msg_param(&param, 1, &arg->params[2]) ||
		    param.attr < TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT ||
		    param.attr > TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT ||
		    !param.u.memref.shm)
			return TEEC_ERROR_BAD_PARAMETERS;

		size = param.u.memref.size;
		buf = tee_shm_get_va(param.u.memref.shm,
				     param.u.memref.shm_offs);
		if (IS_ERR(buf) ||
		    size > param.u.memref.shm->size - param.u.memref.shm_offs)
			return TEEC_ERROR_BAD_PARAMETERS;
	}

	ret = mitee_tui_command(&arg->params[1].u.value, buf, size, &len);
	if (buf)
		arg->params[2].u.tmem.size = len;

	return ret;
}

static u32 mitee_rpc_callback(struct optee_msg_arg *arg)
{
	struct optee_msg_param_value *value = &arg->params[0].u.value;
	size_t size;
	u32 handle;

	if (!arg->num_params)
		return TEEC_ERROR_BAD_PARAMETERS;

	if (value->a == MITEE_CALLBACK_TUI &&
	    value->b == MITEE_CALLBACK_OWNER_TUI)
		return mitee_rpc_tui(arg);

	if (value->b != MITEE_CALLBACK_OWNER_MEM)
		return TEEC_ERROR_BAD_PARAMETERS;

	switch (value->a) {
	case MITEE_CALLBACK_MEM_ALLOC:
		size = value->c;
		if (size > U32_MAX || mitee_msgq_lend(size, &handle))
			return TEEC_ERROR_BAD_PARAMETERS;
		value->a = handle;
		value->b = size;
		return TEEC_SUCCESS;
	case MITEE_CALLBACK_MEM_FREE:
		if (mitee_msgq_unlend(value->c))
			return TEEC_ERROR_BAD_PARAMETERS;
		return TEEC_SUCCESS;
	default:
		return TEEC_ERROR_BAD_PARAMETERS;
	}
}

static u32 mitee_rpc_supp(struct tee_context *ctx, struct optee_msg_arg *arg)
{
	struct tee_param params[MITEE_MAX_PARAMS];
	u32 ret;

	if (mitee_from_msg_param(params, arg->num_params, arg->params))
		return TEEC_ERROR_BAD_PARAMETERS;

	ret = mitee_supp_thrd_req(ctx, arg->cmd, arg->num_params, params);

	if (mitee_to_msg_param(arg->params, arg->num_params, params))
		return TEEC_ERROR_BAD_PARAMETERS;

	return ret;
}

/**
 * mitee_rpc_cmd() - Handle a request of the VM
 * @ctx:	context of the call the VM is working on
 * @arg:	request with at most MITEE_MAX_PARAMS parameters, updated with
 *		the result
 */
void mitee_rpc_cmd(struct tee_context *ctx, struct optee_msg_arg *arg)
{
	arg->ret_origin = TEEC_ORIGIN_COMMS;

	switch (arg->cmd) {
	case OPTEE_RPC_CMD_GET_TIME:
		arg->ret = mitee_rpc_get_time(arg);
		break;
	case OPTEE_RPC_CMD_NOTIFICATION:
		arg->ret = mitee_rpc_notification(arg);
		break;
	case OPTEE_RPC_CMD_SUSPEND:
		arg->ret = mitee_rpc_suspend(arg);
		break;
	case OPTEE_RPC_CMD_SHM_ALLOC:
		arg->ret = mitee_rpc_shm_alloc(ctx, arg);
		break;
	case OPTEE_RPC_CMD_SHM_FREE:
		arg->ret = mitee_rpc_shm_free(ctx, arg);
		break;
	case OPTEE_RPC_CMD_I2C_TRANSFER:
		arg->ret = mitee_rpc_i2c_transfer(arg);
		break;
	case MITEE_RPC_CMD_CALLBACK:
		arg->ret = mitee_rpc_callback(arg);
		break;
	default:
		arg->ret = mitee_rpc_supp(ctx, arg);
		break;
	}
}
