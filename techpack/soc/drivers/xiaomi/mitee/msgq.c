// SPDX-License-Identifier: GPL-2.0-only
/*
 * Message queue transport to the secure VM.
 *
 * Fast calls carry their arguments in the message. The arguments of yielding
 * calls go through a task queue in shared memory, the message only tells the
 * VM to look at it.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/firmware/qcom/qcom_scm.h>
#include <linux/gfp.h>
#include <linux/gunyah/gh_msgq.h>
#include <linux/gunyah/gh_rm_drv.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/of.h>
#include <linux/of_reserved_mem.h>
#include <linux/scatterlist.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/string.h>
#include <linux/timekeeping.h>
#include <linux/wait.h>
#include <linux/xarray.h>
#include <soc/qcom/secure_buffer.h>
#include "mitee.h"

#define MITEE_MSG_MAGIC		0x5147534d4f414958ULL
#define MITEE_MSG_ID		0x8000
#define MITEE_MSG_HDR_LEN	40

enum mitee_msg_type {
	MITEE_MSG_CONTROL,
	MITEE_MSG_DATA,
	MITEE_MSG_FASTCALL,
	MITEE_MSG_CALL,
	MITEE_MSG_CALL_REPLY,
	MITEE_MSG_FASTCALL_REPLY,
};

enum mitee_control_id {
	MITEE_CONTROL_HELLO,
	MITEE_CONTROL_GET_MEMORY,
	MITEE_CONTROL_READY,
};

/* Commands, first argument of a call */
#define MITEE_CMD_SHM_REGISTER		5
#define MITEE_CMD_QUEUE_REGISTER	12
#define MITEE_CMD_NOTIFY		13
#define MITEE_CMD_CALL			0x80000000
#define MITEE_CMD_CALL_RESUME		0x80000002

/* First result of a yielding call: interrupted, has to be resumed */
#define MITEE_RET_INTERRUPTED		2

#define MITEE_NOTIFY_CONNECT		BIT_ULL(40)
#define MITEE_NOTIFY_SIGNAL		(2 * BIT_ULL(40))
#define MITEE_NOTIFY_LEN(n)		((u64)(n) << 48)

struct mitee_args {
	u64 a[5];
};

struct mitee_msg {
	u64 magic;
	u32 type;
	u32 size;
	u32 id;
	u32 msg_id;
	u64 reserved[2];
	struct mitee_args args;
};

static_assert(sizeof(struct mitee_msg) == 80);

#define MITEE_QUEUE_SIZE	(3 * PAGE_SIZE)
#define MITEE_QUEUE_RX_HDR	0
#define MITEE_QUEUE_TX_HDR	2048
#define MITEE_QUEUE_RX_DATA	4096
#define MITEE_QUEUE_TX_DATA	8192
#define MITEE_QUEUE_LEN		16

/*
 * The writer releases @head after it has filled an entry, the reader releases
 * @tail after it has consumed one. The other side reads them with acquire.
 */
struct mitee_queue_hdr {
	u64 head;
	u64 tail;
	u64 count;
};

#define MITEE_TASK_MAGIC	0x4d49
#define MITEE_TASK_VERSION	1

enum mitee_task_type {
	MITEE_TASK_CALL = 1,
	MITEE_TASK_RPC_REPLY = 2,
	MITEE_TASK_DONE = 0x80000001,
	MITEE_TASK_RPC = 0x80000002,
};

struct mitee_task {
	u32 magic;
	u32 version;
	u32 reserved;
	u32 id;
	u32 type;
	u8 arg[MITEE_ARG_SIZE];
	u64 seconds;
	u32 reserved2;
} __packed;

static_assert(sizeof(struct mitee_task) == 256);

enum mitee_vm_state {
	MITEE_VM_DOWN,
	MITEE_VM_CONNECTED,
	MITEE_VM_READY,
};

struct mitee_reply {
	bool valid;
	struct mitee_args args;
};

/* Memory registered by a client, in msgq.shm by memparcel handle */
struct mitee_shm {
	struct tee_shm *shm;
	struct sg_table sgt;
	u16 peer_vmid;
};

/* Memory lent to the VM, in msgq.lent by memparcel handle */
struct mitee_lent {
	struct sg_table *sgt;
	u16 peer_vmid;
};

struct mitee_region {
	phys_addr_t pa;
	size_t size;
	u32 label;
	u32 handle;
	u16 peer_vmid;
	bool shared;
};

/**
 * struct mitee_msgq - transport state
 * @dev:		platform device
 * @handle:		Gunyah message queue
 * @nb:			VM status notifier
 * @peer_name:		name of the VM
 * @own_vmid:		VM id of this system
 * @peer_vmid:		VM id of the secure VM
 * @mem_mutex:		serializes sharing of @static_mem and @queue_mem
 * @static_mem:		buffer pool and log
 * @queue_mem:		task queue
 * @queue:		address of the task queue
 * @call_mutex:		held during a yielding call, protects the task queue
 * @task_id:		id of the last yielding call
 * @fastcall_mutex:	held during a fast call
 * @lock:		protects @state, @generation and the replies
 * @state:		VM state
 * @generation:		incremented when the VM goes away or connects again
 * @fastcall_reply:	reply to a fast call
 * @call_reply:		reply to a yielding call
 * @wait:		woken on a reply and on a change of @generation
 * @shm:		registered memory
 * @lent:		lent memory
 */
struct mitee_msgq {
	struct device *dev;
	void *handle;
	struct notifier_block nb;
	u32 peer_name;
	u16 own_vmid;
	u16 peer_vmid;

	struct mutex mem_mutex;
	struct mitee_region static_mem;
	struct mitee_region queue_mem;
	void *queue;

	struct mutex call_mutex;
	u32 task_id;
	struct mutex fastcall_mutex;

	spinlock_t lock;
	enum mitee_vm_state state;
	u32 generation;
	struct mitee_reply fastcall_reply;
	struct mitee_reply call_reply;
	wait_queue_head_t wait;

	struct xarray shm;
	struct xarray lent;
};

static struct mitee_msgq msgq;
static void *mitee_shm_cookie;
static dma_addr_t mitee_shm_dma;

static void mitee_set_state(enum mitee_vm_state state, bool new_generation)
{
	spin_lock(&msgq.lock);
	msgq.state = state;
	if (new_generation)
		msgq.generation++;
	spin_unlock(&msgq.lock);

	if (new_generation) {
		wake_up_all(&msgq.wait);
		mitee_rpc_abort_waits();
	}
}

static bool mitee_get_ready(u32 *generation)
{
	bool ready;

	spin_lock(&msgq.lock);
	ready = msgq.state == MITEE_VM_READY;
	*generation = msgq.generation;
	spin_unlock(&msgq.lock);

	return ready;
}

static int mitee_send(u32 type, const struct mitee_args *args)
{
	struct mitee_msg msg = {
		.magic = MITEE_MSG_MAGIC,
		.type = type,
		.size = sizeof(msg.args),
		.id = MITEE_MSG_ID,
		.args = *args,
	};

	return gh_msgq_send(msgq.handle, &msg, sizeof(msg), 0);
}

static bool mitee_reply_done(struct mitee_reply *reply, u32 generation,
			     struct mitee_args *args, int *ret)
{
	bool done = true;

	spin_lock(&msgq.lock);
	if (msgq.generation != generation) {
		*ret = -ENODEV;
	} else if (reply->valid) {
		*args = reply->args;
		*ret = 0;
	} else {
		done = false;
	}
	spin_unlock(&msgq.lock);

	return done;
}

static int mitee_round_trip(u32 type, struct mitee_reply *reply, u32 generation,
			    struct mitee_args *args)
{
	int ret;

	spin_lock(&msgq.lock);
	reply->valid = false;
	spin_unlock(&msgq.lock);

	ret = mitee_send(type, args);
	if (ret)
		return ret;

	wait_event(msgq.wait, mitee_reply_done(reply, generation, args, &ret));

	return ret;
}

static int mitee_fastcall(struct mitee_args *args)
{
	u32 generation;
	int ret = -EAGAIN;

	mutex_lock(&msgq.fastcall_mutex);
	if (mitee_get_ready(&generation))
		ret = mitee_round_trip(MITEE_MSG_FASTCALL, &msgq.fastcall_reply,
				       generation, args);
	mutex_unlock(&msgq.fastcall_mutex);

	return ret;
}

int mitee_msgq_notify_connect(u32 id, u32 *token)
{
	struct mitee_args args = {
		.a = { MITEE_CMD_NOTIFY, MITEE_NOTIFY_CONNECT | id },
	};
	int ret;

	ret = mitee_fastcall(&args);
	if (!ret)
		*token = args.a[0];

	return ret;
}

int mitee_msgq_notify_signal(u32 token, u8 value)
{
	struct mitee_args args = {
		.a = {
			MITEE_CMD_NOTIFY,
			MITEE_NOTIFY_LEN(1) | MITEE_NOTIFY_SIGNAL | token,
			value,
		},
	};

	return mitee_fastcall(&args);
}

static void mitee_queue_reset(void)
{
	struct mitee_queue_hdr *hdr;

	memset(msgq.queue, 0, MITEE_QUEUE_SIZE);
	hdr = msgq.queue + MITEE_QUEUE_RX_HDR;
	hdr->count = MITEE_QUEUE_LEN;
	hdr = msgq.queue + MITEE_QUEUE_TX_HDR;
	hdr->count = MITEE_QUEUE_LEN;
}

static int mitee_queue_push(u32 type, const struct optee_msg_arg *arg)
{
	struct mitee_queue_hdr *hdr = msgq.queue + MITEE_QUEUE_TX_HDR;
	struct mitee_task *entry = msgq.queue + MITEE_QUEUE_TX_DATA;
	struct mitee_task task = {
		.magic = MITEE_TASK_MAGIC,
		.version = MITEE_TASK_VERSION,
		.id = msgq.task_id,
		.type = type,
		.seconds = ktime_get_real_seconds(),
	};
	u64 head = READ_ONCE(hdr->head);
	u64 next = (head + 1) % MITEE_QUEUE_LEN;

	if (head >= MITEE_QUEUE_LEN || next == smp_load_acquire(&hdr->tail))
		return -EBUSY;

	memcpy(task.arg, arg, OPTEE_MSG_GET_ARG_SIZE(arg->num_params));
	entry[head] = task;
	smp_store_release(&hdr->head, next);

	return 0;
}

static int mitee_queue_pop(struct mitee_task *task)
{
	struct mitee_queue_hdr *hdr = msgq.queue + MITEE_QUEUE_RX_HDR;
	struct mitee_task *entry = msgq.queue + MITEE_QUEUE_RX_DATA;
	u64 tail = READ_ONCE(hdr->tail);

	if (tail >= MITEE_QUEUE_LEN || tail == smp_load_acquire(&hdr->head))
		return -ENODATA;

	*task = entry[tail];
	memset(&entry[tail], 0, sizeof(*entry));
	smp_store_release(&hdr->tail, (tail + 1) % MITEE_QUEUE_LEN);

	if (task->magic != MITEE_TASK_MAGIC ||
	    task->version != MITEE_TASK_VERSION || task->id != msgq.task_id)
		return -EPROTO;

	return 0;
}

static int mitee_kick(u32 generation)
{
	struct mitee_args args = { .a = { MITEE_CMD_CALL } };
	int ret;

	for (;;) {
		ret = mitee_round_trip(MITEE_MSG_CALL, &msgq.call_reply,
				       generation, &args);
		if (ret)
			return ret;
		mitee_log_notify();
		if (args.a[0] != MITEE_RET_INTERRUPTED)
			return 0;
		args = (struct mitee_args){ .a = { MITEE_CMD_CALL_RESUME } };
	}
}

/**
 * mitee_msgq_call() - Execute a call in the VM
 * @ctx:	context of the caller
 * @arg:	argument with at most MITEE_MAX_PARAMS parameters, updated with
 *		the result
 *
 * Requests of the VM are handled here until the call is done.
 */
int mitee_msgq_call(struct tee_context *ctx, struct optee_msg_arg *arg)
{
	union {
		struct optee_msg_arg arg;
		u8 buf[MITEE_ARG_SIZE];
	} rpc;
	u32 type = MITEE_TASK_CALL;
	struct optee_msg_arg *next = arg;
	struct mitee_task task;
	u32 generation;
	int ret;

	mutex_lock(&msgq.call_mutex);
	if (!mitee_get_ready(&generation)) {
		ret = -EAGAIN;
		goto out;
	}

	msgq.task_id = msgq.task_id % INT_MAX + 1;

	for (;;) {
		ret = mitee_queue_push(type, next);
		if (ret)
			break;
		ret = mitee_kick(generation);
		if (ret)
			break;
		ret = mitee_queue_pop(&task);
		if (ret)
			break;

		memcpy(&rpc, task.arg, sizeof(rpc));
		if (rpc.arg.num_params > MITEE_MAX_PARAMS) {
			ret = -EPROTO;
			break;
		}

		if (task.type == MITEE_TASK_DONE) {
			if (rpc.arg.num_params != arg->num_params) {
				ret = -EPROTO;
				break;
			}
			memcpy(arg, &rpc,
			       OPTEE_MSG_GET_ARG_SIZE(arg->num_params));
			break;
		}
		if (task.type != MITEE_TASK_RPC) {
			ret = -EPROTO;
			break;
		}

		mitee_rpc_cmd(ctx, &rpc.arg);
		next = &rpc.arg;
		type = MITEE_TASK_RPC_REPLY;
	}
	if (ret)
		pr_err("call failed: %d\n", ret);
out:
	mutex_unlock(&msgq.call_mutex);
	return ret;
}

static int mitee_region_share(struct mitee_region *mem)
{
	u64 src = BIT_ULL(msgq.own_vmid);
	struct qcom_scm_vmperm perms[] = {
		{ msgq.own_vmid, QCOM_SCM_PERM_RW },
		{ msgq.peer_vmid, QCOM_SCM_PERM_RW },
	};
	struct qcom_scm_vmperm own = { msgq.own_vmid, QCOM_SCM_PERM_RWX };
	struct gh_acl_desc *acl;
	struct gh_sgl_desc *sgl;
	int ret = -ENOMEM;

	acl = kzalloc(struct_size(acl, acl_entries, 2), GFP_KERNEL);
	sgl = kzalloc(struct_size(sgl, sgl_entries, 1), GFP_KERNEL);
	if (!acl || !sgl)
		goto out;

	acl->n_acl_entries = 2;
	acl->acl_entries[0].vmid = msgq.own_vmid;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	acl->acl_entries[1].vmid = msgq.peer_vmid;
	acl->acl_entries[1].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	sgl->n_sgl_entries = 1;
	sgl->sgl_entries[0].ipa_base = mem->pa;
	sgl->sgl_entries[0].size = mem->size;

	ret = qcom_scm_assign_mem(mem->pa, mem->size, &src, perms,
				  ARRAY_SIZE(perms));
	if (ret)
		goto out;

	ret = ghd_rm_mem_share(GH_RM_MEM_TYPE_NORMAL, 0, mem->label, acl, sgl,
			       NULL, &mem->handle);
	if (ret) {
		qcom_scm_assign_mem(mem->pa, mem->size, &src, &own, 1);
		goto out;
	}

	mem->peer_vmid = msgq.peer_vmid;
	mem->shared = true;
out:
	kfree(sgl);
	kfree(acl);
	return ret;
}

static int mitee_region_unshare(struct mitee_region *mem)
{
	struct qcom_scm_vmperm own = { msgq.own_vmid, QCOM_SCM_PERM_RWX };
	u64 src = BIT_ULL(msgq.own_vmid) | BIT_ULL(mem->peer_vmid);
	int ret;

	if (!mem->shared)
		return 0;

	ret = ghd_rm_mem_reclaim(mem->handle, 0);
	if (!ret)
		ret = qcom_scm_assign_mem(mem->pa, mem->size, &src, &own, 1);
	if (ret) {
		dev_err(msgq.dev, "failed to reclaim memory: %d\n", ret);
		return ret;
	}
	mem->shared = false;

	return 0;
}

static int mitee_assign_shared(struct sg_table *sgt, u16 peer_vmid)
{
	u32 src[] = { msgq.own_vmid };
	int dst[] = { msgq.own_vmid, peer_vmid };
	int perms[] = { PERM_READ | PERM_WRITE, PERM_READ | PERM_WRITE };

	return hyp_assign_table(sgt, src, ARRAY_SIZE(src), dst, perms,
				ARRAY_SIZE(dst));
}

static int mitee_unassign_shared(struct sg_table *sgt, u16 peer_vmid)
{
	u32 src[] = { msgq.own_vmid, peer_vmid };
	int dst[] = { msgq.own_vmid };
	int perms[] = { PERM_READ | PERM_WRITE | PERM_EXEC };

	return hyp_assign_table(sgt, src, ARRAY_SIZE(src), dst, perms,
				ARRAY_SIZE(dst));
}

static int mitee_assign_owner(struct sg_table *sgt, u16 from, u16 to)
{
	u32 src[] = { from };
	int dst[] = { to };
	int perms[] = { PERM_READ | PERM_WRITE | PERM_EXEC };

	return hyp_assign_table(sgt, src, ARRAY_SIZE(src), dst, perms,
				ARRAY_SIZE(dst));
}

static bool mitee_is_normal_memory(unsigned long start, size_t num_pages)
{
	struct mm_struct *mm = current->mm;
	struct vm_area_struct *vma;
	bool normal = true;

	VMA_ITERATOR(vmi, mm, start);

	if (virt_addr_valid((void *)start) || is_vmalloc_addr((void *)start))
		return true;

	mmap_read_lock(mm);
	for_each_vma_range(vmi, vma, start + num_pages * PAGE_SIZE) {
		if ((pgprot_val(vma->vm_page_prot) & PTE_ATTRINDX_MASK) !=
		    PTE_ATTRINDX(MT_NORMAL)) {
			normal = false;
			break;
		}
	}
	mmap_read_unlock(mm);

	return normal;
}

int mitee_msgq_shm_register(struct tee_context *ctx, struct tee_shm *shm,
			    struct page **pages, size_t num_pages,
			    unsigned long start)
{
	struct gh_acl_desc *acl;
	struct gh_sgl_desc *sgl;
	struct mitee_shm *mem;
	u32 generation, handle;
	size_t i;
	int ret;

	if (!mitee_get_ready(&generation))
		return -EAGAIN;
	if (!mitee_is_normal_memory(start, num_pages))
		return -EINVAL;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	if (!mem)
		return -ENOMEM;
	mem->shm = shm;
	mem->peer_vmid = msgq.peer_vmid;

	ret = sg_alloc_table_from_pages(&mem->sgt, pages, num_pages, 0,
					num_pages << PAGE_SHIFT, GFP_KERNEL);
	if (ret)
		goto err_free;

	ret = -ENOMEM;
	acl = kzalloc(struct_size(acl, acl_entries, 2), GFP_KERNEL);
	sgl = mitee_sgt_to_sgl_desc(&mem->sgt);
	if (!acl || !sgl)
		goto err_desc;

	acl->n_acl_entries = 2;
	acl->acl_entries[0].vmid = msgq.own_vmid;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W;
	acl->acl_entries[1].vmid = mem->peer_vmid;
	acl->acl_entries[1].perms = GH_RM_ACL_R | GH_RM_ACL_W;

	ret = mitee_assign_shared(&mem->sgt, mem->peer_vmid);
	if (ret)
		goto err_desc;

	ret = ghd_rm_mem_share(GH_RM_MEM_TYPE_NORMAL, 0, 0, acl, sgl, NULL,
			       &handle);
	if (ret)
		goto err_unassign;

	ret = xa_err(xa_store(&msgq.shm, handle, mem, GFP_KERNEL));
	if (ret)
		goto err_reclaim;

	shm->sec_world_id = handle;
	kfree(sgl);
	kfree(acl);
	return 0;

err_reclaim:
	if (ghd_rm_mem_reclaim(handle, 0))
		goto err_keep;
err_unassign:
	if (!mitee_unassign_shared(&mem->sgt, mem->peer_vmid))
		goto err_desc;
err_keep:
	/* The VM can still access the pages: never give them back */
	dev_err(msgq.dev, "failed to unshare %zu pages\n", num_pages);
	for (i = 0; i < num_pages; i++)
		get_page(pages[i]);
err_desc:
	kfree(sgl);
	kfree(acl);
	sg_free_table(&mem->sgt);
err_free:
	kfree(mem);
	return ret;
}

int mitee_msgq_shm_unregister(struct tee_context *ctx, struct tee_shm *shm)
{
	union {
		struct optee_msg_arg arg;
		u8 buf[OPTEE_MSG_GET_ARG_SIZE(1)];
	} msg = {};
	u32 handle = shm->sec_world_id;
	struct mitee_shm *mem;
	int ret;

	mem = xa_erase(&msgq.shm, handle);
	if (!mem)
		return -EINVAL;

	msg.arg.cmd = OPTEE_MSG_CMD_UNREGISTER_SHM;
	msg.arg.num_params = 1;
	msg.arg.params[0].attr = OPTEE_MSG_ATTR_TYPE_FMEM_INPUT;
	msg.arg.params[0].u.fmem.global_id = handle;
	mitee_msgq_call(ctx, &msg.arg);

	ret = ghd_rm_mem_reclaim(handle, 0);
	if (!ret)
		ret = mitee_unassign_shared(&mem->sgt, mem->peer_vmid);

	sg_free_table(&mem->sgt);
	kfree(mem);

	return ret;
}

struct tee_shm *mitee_msgq_find_shm(u64 handle)
{
	struct tee_shm *shm = NULL;
	struct mitee_shm *mem;

	xa_lock(&msgq.shm);
	mem = xa_load(&msgq.shm, handle);
	if (mem)
		shm = mem->shm;
	xa_unlock(&msgq.shm);

	return shm;
}

int mitee_msgq_lend(size_t size, u32 *handle)
{
	struct gh_acl_desc *acl;
	struct gh_sgl_desc *sgl = NULL;
	struct mitee_lent *mem;
	int ret = -ENOMEM;

	mem = kzalloc(sizeof(*mem), GFP_KERNEL);
	acl = kzalloc(struct_size(acl, acl_entries, 1), GFP_KERNEL);
	if (!mem || !acl)
		goto err_free;

	mem->peer_vmid = msgq.peer_vmid;
	mem->sgt = mitee_sgt_alloc(size);
	if (!mem->sgt)
		goto err_free;

	sgl = mitee_sgt_to_sgl_desc(mem->sgt);
	if (!sgl)
		goto err_sgt;

	acl->n_acl_entries = 1;
	acl->acl_entries[0].vmid = mem->peer_vmid;
	acl->acl_entries[0].perms = GH_RM_ACL_R | GH_RM_ACL_W | GH_RM_ACL_X;

	ret = mitee_assign_owner(mem->sgt, msgq.own_vmid, mem->peer_vmid);
	if (ret)
		goto err_sgt;

	ret = ghd_rm_mem_lend(GH_RM_MEM_TYPE_NORMAL, 0, 0, acl, sgl, NULL,
			      handle);
	if (ret)
		goto err_assign;

	ret = xa_err(xa_store(&msgq.lent, *handle, mem, GFP_KERNEL));
	if (ret)
		goto err_reclaim;

	kfree(sgl);
	kfree(acl);
	return 0;

err_reclaim:
	if (ghd_rm_mem_reclaim(*handle, 0))
		goto err_free;
err_assign:
	/* Without access the pages cannot be given back to the system */
	if (mitee_assign_owner(mem->sgt, mem->peer_vmid, msgq.own_vmid))
		goto err_free;
err_sgt:
	mitee_sgt_free(mem->sgt);
err_free:
	kfree(sgl);
	kfree(acl);
	kfree(mem);
	return ret;
}

int mitee_msgq_unlend(u32 handle)
{
	struct mitee_lent *mem;
	int ret;

	mem = xa_erase(&msgq.lent, handle);
	if (!mem)
		return -EINVAL;

	ret = ghd_rm_mem_reclaim(handle, 0);
	if (!ret)
		ret = mitee_assign_owner(mem->sgt, mem->peer_vmid,
					 msgq.own_vmid);
	if (ret)
		dev_err(msgq.dev, "failed to reclaim lent memory: %d\n", ret);
	else
		mitee_sgt_free(mem->sgt);
	kfree(mem);

	return ret;
}

static void mitee_send_region(u32 cmd, const struct mitee_region *mem,
			      size_t size)
{
	struct mitee_args args = {
		.a = { cmd, mem->pa, size, mem->handle, mem->label },
	};

	if (mitee_send(MITEE_MSG_FASTCALL, &args))
		dev_err(msgq.dev, "failed to announce memory\n");
}

static void mitee_give_memory(void)
{
	int ret;

	mutex_lock(&msgq.mem_mutex);
	if (!msgq.static_mem.shared) {
		mutex_unlock(&msgq.mem_mutex);
		dev_err(msgq.dev, "memory request before the VM was started\n");
		return;
	}
	mitee_send_region(MITEE_CMD_SHM_REGISTER, &msgq.static_mem,
			  MITEE_POOL_SIZE);
	/* The VM needs time to map the memory before the next message */
	usleep_range(5000, 6000);

	/* Calls that are left from before a restart of the VM end first */
	mutex_lock(&msgq.call_mutex);
	ret = mitee_region_unshare(&msgq.queue_mem);
	if (!ret) {
		mitee_queue_reset();
		ret = mitee_region_share(&msgq.queue_mem);
	}
	mutex_unlock(&msgq.call_mutex);

	if (ret)
		dev_err(msgq.dev, "failed to share the task queue: %d\n", ret);
	else
		mitee_send_region(MITEE_CMD_QUEUE_REGISTER, &msgq.queue_mem,
				  msgq.queue_mem.size);
	mutex_unlock(&msgq.mem_mutex);
}

static void mitee_handle_control(struct mitee_msg *msg)
{
	if (msg->id >> 16 != MITEE_MSG_ID || msg->size) {
		dev_err(msgq.dev, "invalid control message\n");
		return;
	}

	switch (msg->msg_id) {
	case MITEE_CONTROL_HELLO:
		mitee_set_state(MITEE_VM_CONNECTED, true);
		msg->id |= MITEE_MSG_ID;
		if (gh_msgq_send(msgq.handle, msg, MITEE_MSG_HDR_LEN, 0))
			dev_err(msgq.dev, "failed to answer the VM\n");
		break;
	case MITEE_CONTROL_GET_MEMORY:
		mitee_give_memory();
		break;
	case MITEE_CONTROL_READY:
		mitee_set_state(MITEE_VM_READY, false);
		dev_info(msgq.dev, "secure VM is ready\n");
		break;
	default:
		dev_err(msgq.dev, "unknown control message %u\n", msg->msg_id);
		break;
	}
}

static void mitee_handle_reply(struct mitee_reply *reply,
			       const struct mitee_msg *msg)
{
	if (msg->size != sizeof(msg->args)) {
		dev_err(msgq.dev, "invalid reply size %u\n", msg->size);
		return;
	}

	spin_lock(&msgq.lock);
	reply->args = msg->args;
	reply->valid = true;
	spin_unlock(&msgq.lock);
	wake_up_all(&msgq.wait);
}

static int mitee_recv_thread(void *data)
{
	union {
		struct mitee_msg msg;
		u8 buf[GH_MSGQ_MAX_MSG_SIZE_BYTES];
	} rx;
	size_t size;
	int ret;

	for (;;) {
		memset(&rx, 0, sizeof(rx));
		ret = gh_msgq_recv(msgq.handle, &rx, sizeof(rx), &size, 0);
		if (ret) {
			dev_err_ratelimited(msgq.dev, "receive failed: %d\n",
					    ret);
			msleep(100);
			continue;
		}
		if (size < MITEE_MSG_HDR_LEN ||
		    rx.msg.magic != MITEE_MSG_MAGIC) {
			dev_err(msgq.dev, "invalid message\n");
			continue;
		}

		switch (rx.msg.type) {
		case MITEE_MSG_CONTROL:
			mitee_handle_control(&rx.msg);
			break;
		case MITEE_MSG_CALL_REPLY:
			mitee_handle_reply(&msgq.call_reply, &rx.msg);
			break;
		case MITEE_MSG_FASTCALL_REPLY:
			mitee_handle_reply(&msgq.fastcall_reply, &rx.msg);
			break;
		default:
			dev_err(msgq.dev, "unknown message type %u\n",
				rx.msg.type);
			break;
		}
	}

	return 0;
}

static int mitee_vm_status(struct notifier_block *nb, unsigned long cmd,
			   void *data)
{
	struct gh_rm_notif_vm_status_payload *status = data;
	gh_vmid_t peer_vmid, own_vmid;
	int ret;

	if (cmd != GH_RM_NOTIF_VM_STATUS)
		return NOTIFY_DONE;
	if (status->vm_status != GH_RM_VM_STATUS_READY &&
	    status->vm_status != GH_RM_VM_STATUS_RESET)
		return NOTIFY_DONE;
	if (ghd_rm_get_vmid(msgq.peer_name, &peer_vmid) ||
	    ghd_rm_get_vmid(GH_PRIMARY_VM, &own_vmid) ||
	    peer_vmid != status->vmid)
		return NOTIFY_DONE;

	if (status->vm_status == GH_RM_VM_STATUS_RESET)
		mitee_set_state(MITEE_VM_DOWN, true);

	mutex_lock(&msgq.mem_mutex);
	if (status->vm_status == GH_RM_VM_STATUS_READY) {
		msgq.own_vmid = own_vmid;
		msgq.peer_vmid = peer_vmid;
		ret = mitee_region_unshare(&msgq.static_mem);
		if (!ret)
			ret = mitee_region_share(&msgq.static_mem);
		if (ret)
			dev_err(msgq.dev, "failed to share memory: %d\n", ret);
	} else {
		mitee_region_unshare(&msgq.queue_mem);
		mitee_region_unshare(&msgq.static_mem);
	}
	mutex_unlock(&msgq.mem_mutex);

	return NOTIFY_DONE;
}

int mitee_msgq_init(struct platform_device *pdev, phys_addr_t *shm_pa)
{
	struct device *dev = &pdev->dev;
	int ret;

	msgq.dev = dev;
	mutex_init(&msgq.mem_mutex);
	mutex_init(&msgq.call_mutex);
	mutex_init(&msgq.fastcall_mutex);
	spin_lock_init(&msgq.lock);
	init_waitqueue_head(&msgq.wait);
	xa_init(&msgq.shm);
	xa_init(&msgq.lent);

	ret = of_property_read_u32(dev->of_node, "gunyah-shm-label",
				   &msgq.static_mem.label);
	if (ret)
		return dev_err_probe(dev, ret, "no shared memory label\n");
	ret = of_property_read_u32(dev->of_node, "peer-name", &msgq.peer_name);
	if (ret)
		return dev_err_probe(dev, ret, "no peer name\n");

	msgq.queue = alloc_pages_exact(MITEE_QUEUE_SIZE,
				       GFP_KERNEL | __GFP_ZERO);
	if (!msgq.queue)
		return -ENOMEM;
	msgq.queue_mem.pa = virt_to_phys(msgq.queue);
	msgq.queue_mem.size = MITEE_QUEUE_SIZE;

	ret = of_reserved_mem_device_init(dev);
	if (ret) {
		dev_err(dev, "no reserved memory: %d\n", ret);
		goto err_queue;
	}

	mitee_shm_cookie = dma_alloc_attrs(dev, MITEE_SHM_SIZE, &mitee_shm_dma,
					   GFP_KERNEL,
					   DMA_ATTR_FORCE_CONTIGUOUS);
	if (!mitee_shm_cookie) {
		ret = -ENOMEM;
		goto err_reserved;
	}
	msgq.static_mem.pa = mitee_shm_dma;
	msgq.static_mem.size = MITEE_SHM_SIZE;
	*shm_pa = msgq.static_mem.pa;

	return 0;

err_reserved:
	of_reserved_mem_device_release(dev);
err_queue:
	free_pages_exact(msgq.queue, MITEE_QUEUE_SIZE);
	return ret;
}

void mitee_msgq_exit(void)
{
	dma_free_attrs(msgq.dev, MITEE_SHM_SIZE, mitee_shm_cookie,
		       mitee_shm_dma, DMA_ATTR_FORCE_CONTIGUOUS);
	of_reserved_mem_device_release(msgq.dev);
	free_pages_exact(msgq.queue, MITEE_QUEUE_SIZE);
}

/* The receive thread blocks in the message queue driver and never ends */
int mitee_msgq_start(void)
{
	struct task_struct *task;
	int ret;

	msgq.handle = gh_msgq_register(GH_MSGQ_LABEL_TEST_OEMVM);
	if (IS_ERR_OR_NULL(msgq.handle))
		return msgq.handle ? PTR_ERR(msgq.handle) : -ENODEV;

	msgq.nb.notifier_call = mitee_vm_status;
	/* The memory has to be shared before others react on the VM status */
	msgq.nb.priority = INT_MAX;
	ret = gh_rm_register_notifier(&msgq.nb);
	if (ret)
		goto err_msgq;

	task = kthread_run(mitee_recv_thread, NULL, "mitee_msgq_recv");
	if (IS_ERR(task)) {
		ret = PTR_ERR(task);
		goto err_notifier;
	}

	return 0;

err_notifier:
	gh_rm_unregister_notifier(&msgq.nb);
err_msgq:
	gh_msgq_unregister(msgq.handle);
	return ret;
}
