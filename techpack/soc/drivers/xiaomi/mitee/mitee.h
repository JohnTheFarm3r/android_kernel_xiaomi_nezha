/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef MITEE_H
#define MITEE_H

#include <linux/completion.h>
#include <linux/idr.h>
#include <linux/list.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/tee_core.h>
#include <linux/types.h>
#include "optee_msg.h"
#include "tee_private.h"

/* Some Global Platform error codes used in this driver */
#define TEEC_SUCCESS			0x00000000
#define TEEC_ERROR_BAD_PARAMETERS	0xFFFF0006
#define TEEC_ERROR_NOT_SUPPORTED	0xFFFF000A
#define TEEC_ERROR_OUT_OF_MEMORY	0xFFFF000C
#define TEEC_ERROR_COMMUNICATION	0xFFFF000E

#define TEEC_ORIGIN_COMMS		0x00000002

/* The first half of the shared memory is the buffer pool, the second the log */
#define MITEE_SHM_SIZE			SZ_4M
#define MITEE_POOL_SIZE			SZ_2M
#define MITEE_LOG_SIZE			(MITEE_SHM_SIZE - MITEE_POOL_SIZE)

/* A message carries the call argument inline */
#define MITEE_ARG_SIZE			224
#define MITEE_MAX_PARAMS \
	((MITEE_ARG_SIZE - sizeof(struct optee_msg_arg)) / \
	 sizeof(struct optee_msg_param))

/**
 * struct mitee_supp - supplicant synchronization struct
 * @mutex:	held while accessing content of this struct
 * @ctx:	the context of current connected supplicant
 * @req_id:	current request id if supplicant is doing synchronous
 *		communication, else -1
 * @reqs:	queued request not yet retrieved by supplicant
 * @idr:	IDR holding all requests currently being processed by supplicant
 * @reqs_c:	completion used by supplicant when waiting for a request
 */
struct mitee_supp {
	struct mutex mutex;
	struct tee_context *ctx;
	int req_id;
	struct list_head reqs;
	struct idr idr;
	struct completion reqs_c;
};

/**
 * struct mitee - driver data of the client and the supplicant TEE device
 * @teedev:		client device
 * @supp_teedev:	supplicant device
 * @pool:		buffer pool in the shared memory
 * @supp:		supplicant requests
 */
struct mitee {
	struct tee_device *teedev;
	struct tee_device *supp_teedev;
	struct tee_shm_pool *pool;
	struct mitee_supp supp;
};

/**
 * struct mitee_context - data of an open file of the client device
 * @mutex:	protects @sessions
 * @sessions:	open sessions
 */
struct mitee_context {
	struct mutex mutex;
	struct list_head sessions;
};

/* call.c */
int mitee_open_session(struct tee_context *ctx,
		       struct tee_ioctl_open_session_arg *arg,
		       struct tee_param *param);
int mitee_close_session(struct tee_context *ctx, u32 session);
int mitee_invoke_func(struct tee_context *ctx, struct tee_ioctl_invoke_arg *arg,
		      struct tee_param *param);
int mitee_cancel_req(struct tee_context *ctx, u32 cancel_id, u32 session);
void mitee_close_all_sessions(struct tee_context *ctx);
int mitee_to_msg_param(struct optee_msg_param *msg_params, size_t num_params,
		       const struct tee_param *params);
int mitee_from_msg_param(struct tee_param *params, size_t num_params,
			 const struct optee_msg_param *msg_params);

/* log.c */
int mitee_log_init(phys_addr_t pa, size_t size);
void mitee_log_exit(void);
void mitee_log_notify(void);

/* mem.c */
struct sg_table *mitee_sgt_alloc(size_t size);
void mitee_sgt_free(struct sg_table *sgt);
struct gh_sgl_desc *mitee_sgt_to_sgl_desc(struct sg_table *sgt);

/* msgq.c */
int mitee_msgq_init(struct platform_device *pdev, phys_addr_t *shm_pa);
int mitee_msgq_start(void);
void mitee_msgq_exit(void);
int mitee_msgq_call(struct tee_context *ctx, struct optee_msg_arg *arg);
int mitee_msgq_notify_connect(u32 id, u32 *token);
int mitee_msgq_notify_signal(u32 token, u8 value);
int mitee_msgq_shm_register(struct tee_context *ctx, struct tee_shm *shm,
			    struct page **pages, size_t num_pages,
			    unsigned long start);
int mitee_msgq_shm_unregister(struct tee_context *ctx, struct tee_shm *shm);
struct tee_shm *mitee_msgq_find_shm(u64 handle);
int mitee_msgq_lend(size_t size, u32 *handle);
int mitee_msgq_unlend(u32 handle);

/* rpc.c */
void mitee_rpc_cmd(struct tee_context *ctx, struct optee_msg_arg *arg);
void mitee_rpc_abort_waits(void);

/* supp.c */
void mitee_supp_init(struct mitee_supp *supp);
void mitee_supp_uninit(struct mitee_supp *supp);
void mitee_supp_release(struct mitee_supp *supp);
int mitee_supp_recv(struct tee_context *ctx, u32 *func, u32 *num_params,
		    struct tee_param *param);
int mitee_supp_send(struct tee_context *ctx, u32 ret, u32 num_params,
		    struct tee_param *param);
u32 mitee_supp_thrd_req(struct tee_context *ctx, u32 func, size_t num_params,
			struct tee_param *param);

/* tui.c */
int mitee_tui_init(void);
void mitee_tui_exit(void);
u32 mitee_tui_command(struct optee_msg_param_value *cmd, void *buf, size_t size,
		      size_t *len);

#endif /* MITEE_H */
