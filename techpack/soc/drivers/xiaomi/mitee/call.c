// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (c) 2015-2021, Linaro Limited
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/err.h>
#include <linux/file.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/string.h>
#include "mitee.h"

#define MITEE_PATH_LEN	512

struct mitee_session {
	struct list_head node;
	u32 id;
};

/* Only programs of the vendor and the Widevine module may open sessions */
static const char * const mitee_client_dirs[] = {
	"/vendor/bin/",
	"/odm/bin/",
	"/apex/com.google.android.widevine/bin/hw/",
};

static bool mitee_client_allowed(void)
{
	struct file *exe = NULL;
	bool allowed = false;
	char *buf, *path;
	int i;

	if (!current->mm)
		return false;

	buf = kmalloc(MITEE_PATH_LEN, GFP_KERNEL);
	if (!buf)
		return false;

	rcu_read_lock();
	exe = get_file_rcu(&current->mm->exe_file);
	rcu_read_unlock();
	if (!exe)
		goto out;

	path = d_path(&exe->f_path, buf, MITEE_PATH_LEN);
	fput(exe);
	if (IS_ERR(path))
		goto out;

	for (i = 0; i < ARRAY_SIZE(mitee_client_dirs) && !allowed; i++)
		allowed = str_has_prefix(path, mitee_client_dirs[i]);

	if (!allowed)
		pr_err("session refused for %s\n", path);
out:
	kfree(buf);
	return allowed;
}

static int to_msg_param_tmem(struct optee_msg_param *mp,
			     const struct tee_param *p)
{
	phys_addr_t pa = 0;
	int rc;

	if (p->u.memref.shm) {
		rc = tee_shm_get_pa(p->u.memref.shm, p->u.memref.shm_offs, &pa);
		if (rc)
			return rc;
	}

	mp->attr = OPTEE_MSG_ATTR_TYPE_TMEM_INPUT + p->attr -
		   TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT;
	mp->u.tmem.buf_ptr = pa;
	mp->u.tmem.size = p->u.memref.size;
	mp->u.tmem.shm_ref = (unsigned long)p->u.memref.shm;

	return 0;
}

static int to_msg_param_fmem(struct optee_msg_param *mp,
			     const struct tee_param *p)
{
	struct tee_shm *shm = p->u.memref.shm;
	u64 offs = p->u.memref.shm_offs;

	mp->attr = OPTEE_MSG_ATTR_TYPE_FMEM_INPUT + p->attr -
		   TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT;
	mp->u.fmem.offs_low = offs;
	mp->u.fmem.offs_high = offs >> 32;
	/* The offset field is 48 bits wide */
	if (mp->u.fmem.offs_high != offs >> 32)
		return -EINVAL;

	mp->u.fmem.internal_offs = shm->offset;
	mp->u.fmem.size = p->u.memref.size;
	mp->u.fmem.global_id = shm->sec_world_id;

	return 0;
}

int mitee_to_msg_param(struct optee_msg_param *msg_params, size_t num_params,
		       const struct tee_param *params)
{
	size_t n;
	int rc;

	for (n = 0; n < num_params; n++) {
		const struct tee_param *p = params + n;
		struct optee_msg_param *mp = msg_params + n;

		switch (p->attr) {
		case TEE_IOCTL_PARAM_ATTR_TYPE_NONE:
			memset(mp, 0, sizeof(*mp));
			break;
		case TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT:
		case TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_OUTPUT:
		case TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT:
			mp->attr = OPTEE_MSG_ATTR_TYPE_VALUE_INPUT + p->attr -
				   TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
			mp->u.value.a = p->u.value.a;
			mp->u.value.b = p->u.value.b;
			mp->u.value.c = p->u.value.c;
			break;
		case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT:
		case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_OUTPUT:
		case TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT:
			if (tee_shm_is_dynamic(p->u.memref.shm))
				rc = to_msg_param_fmem(mp, p);
			else
				rc = to_msg_param_tmem(mp, p);
			if (rc)
				return rc;
			break;
		default:
			return -EINVAL;
		}
	}

	return 0;
}

static int from_msg_param_tmem(struct tee_param *p, u32 attr,
			       const struct optee_msg_param *mp)
{
	struct tee_shm *shm = (struct tee_shm *)(unsigned long)mp->u.tmem.shm_ref;
	phys_addr_t pa;
	int rc;

	p->attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT +
		  attr - OPTEE_MSG_ATTR_TYPE_TMEM_INPUT;
	p->u.memref.size = mp->u.tmem.size;
	p->u.memref.shm = shm;
	p->u.memref.shm_offs = 0;
	if (!shm)
		return 0;

	rc = tee_shm_get_pa(shm, 0, &pa);
	if (rc)
		return rc;

	p->u.memref.shm_offs = mp->u.tmem.buf_ptr - pa;

	/* Check that the memref is covered by the shm object */
	if (p->u.memref.size)
		rc = tee_shm_get_pa(shm, p->u.memref.shm_offs +
					 p->u.memref.size - 1, NULL);

	return rc;
}

static void from_msg_param_fmem(struct tee_param *p, u32 attr,
				const struct optee_msg_param *mp)
{
	struct tee_shm *shm = NULL;
	u64 offs = 0;

	if (mp->u.fmem.global_id != OPTEE_MSG_FMEM_INVALID_GLOBAL_ID)
		shm = mitee_msgq_find_shm(mp->u.fmem.global_id);
	if (shm)
		offs = mp->u.fmem.offs_low | ((u64)mp->u.fmem.offs_high << 32);

	p->attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INPUT +
		  attr - OPTEE_MSG_ATTR_TYPE_FMEM_INPUT;
	p->u.memref.size = mp->u.fmem.size;
	p->u.memref.shm = shm;
	p->u.memref.shm_offs = offs;
}

int mitee_from_msg_param(struct tee_param *params, size_t num_params,
			 const struct optee_msg_param *msg_params)
{
	size_t n;
	int rc;

	for (n = 0; n < num_params; n++) {
		struct tee_param *p = params + n;
		const struct optee_msg_param *mp = msg_params + n;
		u32 attr = mp->attr & OPTEE_MSG_ATTR_TYPE_MASK;

		switch (attr) {
		case OPTEE_MSG_ATTR_TYPE_NONE:
			memset(p, 0, sizeof(*p));
			break;
		case OPTEE_MSG_ATTR_TYPE_VALUE_INPUT:
		case OPTEE_MSG_ATTR_TYPE_VALUE_OUTPUT:
		case OPTEE_MSG_ATTR_TYPE_VALUE_INOUT:
			p->attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT +
				  attr - OPTEE_MSG_ATTR_TYPE_VALUE_INPUT;
			p->u.value.a = mp->u.value.a;
			p->u.value.b = mp->u.value.b;
			p->u.value.c = mp->u.value.c;
			break;
		case OPTEE_MSG_ATTR_TYPE_TMEM_INPUT:
		case OPTEE_MSG_ATTR_TYPE_TMEM_OUTPUT:
		case OPTEE_MSG_ATTR_TYPE_TMEM_INOUT:
			rc = from_msg_param_tmem(p, attr, mp);
			if (rc)
				return rc;
			break;
		case OPTEE_MSG_ATTR_TYPE_FMEM_INPUT:
		case OPTEE_MSG_ATTR_TYPE_FMEM_OUTPUT:
		case OPTEE_MSG_ATTR_TYPE_FMEM_INOUT:
			from_msg_param_fmem(p, attr, mp);
			break;
		default:
			return -EINVAL;
		}
	}

	return 0;
}

static struct optee_msg_arg *mitee_alloc_msg_arg(size_t num_params)
{
	struct optee_msg_arg *arg;

	if (num_params > MITEE_MAX_PARAMS)
		return ERR_PTR(-EINVAL);

	arg = kzalloc(OPTEE_MSG_GET_ARG_SIZE(num_params), GFP_KERNEL);
	if (!arg)
		return ERR_PTR(-ENOMEM);

	arg->num_params = num_params;

	return arg;
}

static struct mitee_session *mitee_find_session(struct mitee_context *mctx,
						u32 id)
{
	struct mitee_session *sess;

	list_for_each_entry(sess, &mctx->sessions, node)
		if (sess->id == id)
			return sess;

	return NULL;
}

static int mitee_do_close_session(struct tee_context *ctx, u32 session)
{
	struct optee_msg_arg *msg_arg;

	msg_arg = mitee_alloc_msg_arg(0);
	if (IS_ERR(msg_arg))
		return PTR_ERR(msg_arg);

	msg_arg->cmd = OPTEE_MSG_CMD_CLOSE_SESSION;
	msg_arg->session = session;
	mitee_msgq_call(ctx, msg_arg);
	kfree(msg_arg);

	return 0;
}

int mitee_open_session(struct tee_context *ctx,
		       struct tee_ioctl_open_session_arg *arg,
		       struct tee_param *param)
{
	struct mitee_context *mctx = ctx->data;
	struct optee_msg_arg *msg_arg;
	struct mitee_session *sess;
	uuid_t client_uuid;
	int rc;

	if (!mitee_client_allowed())
		return -EINVAL;

	if (arg->num_params > MITEE_MAX_PARAMS - 2)
		return -EINVAL;

	/* +2 for the meta parameters added below */
	msg_arg = mitee_alloc_msg_arg(arg->num_params + 2);
	if (IS_ERR(msg_arg))
		return PTR_ERR(msg_arg);

	msg_arg->cmd = OPTEE_MSG_CMD_OPEN_SESSION;
	msg_arg->cancel_id = arg->cancel_id;
	msg_arg->params[0].attr = OPTEE_MSG_ATTR_TYPE_VALUE_INPUT |
				  OPTEE_MSG_ATTR_META;
	msg_arg->params[1].attr = OPTEE_MSG_ATTR_TYPE_VALUE_INPUT |
				  OPTEE_MSG_ATTR_META;
	memcpy(&msg_arg->params[0].u.value, arg->uuid, sizeof(arg->uuid));
	msg_arg->params[1].u.value.c = arg->clnt_login;

	rc = tee_session_calc_client_uuid(&client_uuid, arg->clnt_login,
					  arg->clnt_uuid);
	if (rc)
		goto out;
	export_uuid(msg_arg->params[1].u.octets, &client_uuid);

	rc = mitee_to_msg_param(msg_arg->params + 2, arg->num_params, param);
	if (rc)
		goto out;

	sess = kzalloc(sizeof(*sess), GFP_KERNEL);
	if (!sess) {
		rc = -ENOMEM;
		goto out;
	}

	if (mitee_msgq_call(ctx, msg_arg)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
	}

	if (msg_arg->ret == TEEC_SUCCESS) {
		sess->id = msg_arg->session;
		mutex_lock(&mctx->mutex);
		list_add(&sess->node, &mctx->sessions);
		mutex_unlock(&mctx->mutex);
	} else {
		kfree(sess);
	}

	if (mitee_from_msg_param(param, arg->num_params, msg_arg->params + 2)) {
		arg->ret = TEEC_ERROR_COMMUNICATION;
		arg->ret_origin = TEEC_ORIGIN_COMMS;
		/* Close session again to avoid leakage */
		mitee_close_session(ctx, msg_arg->session);
	} else {
		arg->session = msg_arg->session;
		arg->ret = msg_arg->ret;
		arg->ret_origin = msg_arg->ret_origin;
	}
out:
	kfree(msg_arg);
	return rc;
}

int mitee_close_session(struct tee_context *ctx, u32 session)
{
	struct mitee_context *mctx = ctx->data;
	struct mitee_session *sess;

	mutex_lock(&mctx->mutex);
	sess = mitee_find_session(mctx, session);
	if (sess)
		list_del(&sess->node);
	mutex_unlock(&mctx->mutex);
	if (!sess)
		return -EINVAL;
	kfree(sess);

	return mitee_do_close_session(ctx, session);
}

void mitee_close_all_sessions(struct tee_context *ctx)
{
	struct mitee_context *mctx = ctx->data;
	struct mitee_session *sess, *tmp;

	list_for_each_entry_safe(sess, tmp, &mctx->sessions, node) {
		list_del(&sess->node);
		mitee_do_close_session(ctx, sess->id);
		kfree(sess);
	}
}

int mitee_invoke_func(struct tee_context *ctx, struct tee_ioctl_invoke_arg *arg,
		      struct tee_param *param)
{
	struct mitee_context *mctx = ctx->data;
	struct optee_msg_arg *msg_arg;
	struct mitee_session *sess;
	int rc;

	mutex_lock(&mctx->mutex);
	sess = mitee_find_session(mctx, arg->session);
	mutex_unlock(&mctx->mutex);
	if (!sess)
		return -EINVAL;

	msg_arg = mitee_alloc_msg_arg(arg->num_params);
	if (IS_ERR(msg_arg))
		return PTR_ERR(msg_arg);

	msg_arg->cmd = OPTEE_MSG_CMD_INVOKE_COMMAND;
	msg_arg->func = arg->func;
	msg_arg->session = arg->session;
	msg_arg->cancel_id = arg->cancel_id;

	rc = mitee_to_msg_param(msg_arg->params, arg->num_params, param);
	if (rc)
		goto out;

	if (mitee_msgq_call(ctx, msg_arg)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
	}

	if (mitee_from_msg_param(param, arg->num_params, msg_arg->params)) {
		msg_arg->ret = TEEC_ERROR_COMMUNICATION;
		msg_arg->ret_origin = TEEC_ORIGIN_COMMS;
	}

	arg->ret = msg_arg->ret;
	arg->ret_origin = msg_arg->ret_origin;
out:
	kfree(msg_arg);
	return rc;
}

/* The VM has no interface to cancel a running call */
int mitee_cancel_req(struct tee_context *ctx, u32 cancel_id, u32 session)
{
	return -EACCES;
}
