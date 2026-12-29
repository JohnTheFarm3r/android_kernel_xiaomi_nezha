// SPDX-License-Identifier: GPL-2.0-only

#include <linux/kobject.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/module.h>
#include <linux/rbtree.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/swap.h>
#include <linux/sysfs.h>
#include <linux/vmstat.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/sched.h>

#define NR_POOLS		4
#define NR_COMMS		9
#define NR_PIDS			5
#define NR_IDS			(NR_COMMS + NR_PIDS)
#define MAX_POOL_ORDER		10
#define IDX_DIRECT_RECLAIM	7
#define IDX_APP_MAIN		8

/* config bits */
#define CFG_STATS		BIT(0)
#define CFG_DEBUG		BIT(1)
#define CFG_TREE_STATS		BIT(2)

/* Pools are refilled at most this often from the allocation paths. */
#define REFILL_INTERVAL_MS	300
#define WMARK_CHECK_NS		(10 * NSEC_PER_MSEC)
#define MAX_REFILL_FAILS	16

#define MB_TO_PAGES(mb)		((unsigned long)(mb) << (20 - PAGE_SHIFT))

struct pool_stat {
	atomic_t reclaim_success;
	atomic_t reclaim_fail;
	atomic_t oom_success;
	atomic_t oom_fail;
};

struct mi_page_pool {
	spinlock_t lock;
	gfp_t gfp;
	unsigned int order;
	struct list_head items;
	atomic_t count;
	atomic_t reclaim_alloc;
	atomic_t oom_alloc;
	int refill_mark;
	int high_mark;
	int dr_mark;
	u64 wmark_check_time;
	int low_mark[NR_IDS];
	bool full;
	int refill_fails;
	struct pool_stat stat[NR_IDS];
};

struct proc_node {
	struct rb_node node;
	int pid;
	int id;
};

static struct {
	struct mi_page_pool **pools;
	struct task_struct *refill_task;
	u64 last_refill_ms;
	int last_refilled;
	int refill_rounds;
	long try_to_free_pages_threshold;
	long direct_reclaim_threshold;
	bool need_refill;
	bool woken_by_free;
	spinlock_t refill_lock;
	bool refill_pending;
	int config;
	struct kobject *kobj;
	atomic_t total_pages;
	atomic_t oom_fail[MAX_POOL_ORDER + 1];
	atomic_t tree_lookups;
	atomic_t node_alloc_fail;
	int node_count;
} g;

static struct rb_root proc_tree;
static DEFINE_SPINLOCK(proc_tree_lock);
static struct kmem_cache *proc_node_cachep;
static int order_map[MAX_POOL_ORDER + 1];
static int system_server_id;
static int system_server_key_thread_low_mark;

static int pid_whitelist[NR_PIDS];
static bool invalid_pid_whitelist[NR_PIDS];

static const char * const comm_whitelist[NR_COMMS] = {
	"composer", "surfaceflinger", "com.miui.home", "ndroid.systemui",
	"system_server", ".globallauncher", "droid.bluetooth",
	"comm_direct_reclaim", "app_main",
};

static int comm_whitelist_sizes[NR_COMMS];

/* Entries with a value other than -2000/-3000 also need this oom_score_adj. */
static const int adj_whitelist[NR_COMMS + 1] = {
	-1000, -1000, -2000, -2000, -900, -2000, -2000, -3000, -2000, -2000,
};

/* Names in this mask match on comm alone. */
#define COMM_ONLY_MASK		0x36c

static const unsigned int orders[NR_POOLS] = { 0, 1, 4, 5 };
static int high_mark_mb[NR_POOLS] = { 64, 1, 1, 1 };
static const int direct_reclaim_mark_mb[NR_POOLS] = { 17, 1, 1, 1 };
static const gfp_t order_flags[NR_POOLS] = {
	GFP_HIGHUSER | __GFP_ZERO | __GFP_NOWARN,
	(GFP_HIGHUSER & ~__GFP_RECLAIM) | __GFP_ZERO | __GFP_NOWARN | __GFP_NORETRY,
	(GFP_HIGHUSER & ~__GFP_RECLAIM) | __GFP_ZERO | __GFP_NOWARN | __GFP_NORETRY,
	(GFP_HIGHUSER & ~__GFP_RECLAIM) | __GFP_ZERO | __GFP_NOWARN | __GFP_NORETRY,
};

/* Low marks in percent of the high mark, per order and whitelist index (-1: all). */
static const struct {
	unsigned int order;
	int idx;
	int percent;
} oom_low_mark_policys[] = {
	{ 1, -1, 80 },
	{ 0, 4, 15 },
	{ 0, IDX_DIRECT_RECLAIM, 70 },
	{ 0, IDX_APP_MAIN, 80 },
	{ 4, -1, 100 },
	{ 5, -1, 100 },
};

static void tracing_mark_write(const char *buf)
{
	__trace_puts(_THIS_IP_, buf, strlen(buf));
}

static inline struct mi_page_pool *pool_of_order(unsigned int order)
{
	if (order > MAX_POOL_ORDER || order_map[order] == -1)
		return NULL;
	return g.pools[order_map[order]];
}

static struct page *mi_dynamic_page_pool_remove(struct mi_page_pool *pool)
{
	struct page *page;
	unsigned long flags;

	spin_lock_irqsave(&pool->lock, flags);
	page = list_first_entry_or_null(&pool->items, struct page, lru);
	if (!page) {
		spin_unlock_irqrestore(&pool->lock, flags);
		return NULL;
	}
	list_del(&page->lru);
	mod_node_page_state(NODE_DATA(0), NR_KERNEL_MISC_RECLAIMABLE, -(1L << pool->order));
	spin_unlock_irqrestore(&pool->lock, flags);

	atomic_dec(&pool->count);
	atomic_sub(1 << pool->order, &g.total_pages);
	return page;
}

static void mi_dynamic_page_pool_add(struct mi_page_pool *pool, struct page *page)
{
	unsigned long flags;

	spin_lock_irqsave(&pool->lock, flags);
	list_add_tail(&page->lru, &pool->items);
	mod_node_page_state(NODE_DATA(0), NR_KERNEL_MISC_RECLAIMABLE, 1L << pool->order);
	spin_unlock_irqrestore(&pool->lock, flags);

	atomic_inc(&pool->count);
	atomic_add(1 << pool->order, &g.total_pages);
}

/* Pool pages are allocated without __GFP_COMP. */
static void mi_prep_compound_page(struct page *page, unsigned int order)
{
	struct folio *folio = (struct folio *)page;
	int i, nr = 1 << order;

	__SetPageHead(page);
	for (i = 1; i < nr; i++) {
		struct page *p = page + i;

		p->mapping = TAIL_MAPPING;
		set_compound_head(p, page);
		set_page_private(p, 0);
	}
	folio->_flags_1 = (folio->_flags_1 & ~0xffUL) | order;
	folio->_folio_nr_pages = nr;
	atomic_set(&folio->_large_mapcount, -1);
	atomic_set(&folio->_entire_mapcount, -1);
	atomic_set(&folio->_nr_pages_mapped, 0);
	atomic_set(&folio->_pincount, 0);
	if (order > 1)
		INIT_LIST_HEAD(&folio->_deferred_list);
}

static void wake_refill(bool from_free)
{
	unsigned long flags;

	spin_lock_irqsave(&g.refill_lock, flags);
	if (!g.refill_pending) {
		if (from_free)
			g.woken_by_free = true;
		g.refill_pending = true;
		wake_up_process(g.refill_task);
	}
	spin_unlock_irqrestore(&g.refill_lock, flags);
}

static inline bool refill_due(void)
{
	return ktime_get() / NSEC_PER_MSEC - g.last_refill_ms >= REFILL_INTERVAL_MS;
}

static struct page *mi_dynamic_page_pool_alloc(unsigned int order, struct mi_page_pool *pool,
					       gfp_t gfp, bool oom)
{
	struct page *page;

	if (current == g.refill_task || __gfp_zone(gfp) < __gfp_zone(pool->gfp))
		return NULL;

	page = mi_dynamic_page_pool_remove(pool);
	if (page) {
		atomic_inc(oom ? &pool->oom_alloc : &pool->reclaim_alloc);
		if (order && (gfp & __GFP_COMP))
			mi_prep_compound_page(page, order);
	}

	if (g.refill_task && atomic_read(&pool->count) <= pool->refill_mark &&
	    refill_due() && !g.refill_pending)
		wake_refill(false);

	return page;
}

static void insert_new_proc_node(int pid, int id)
{
	struct rb_node **link = &proc_tree.rb_node, *parent = NULL;
	struct proc_node *node;
	unsigned long flags;

	node = proc_node_cachep ? kmem_cache_alloc(proc_node_cachep, GFP_ATOMIC) : NULL;
	if (!node) {
		if (g.config & CFG_TREE_STATS)
			atomic_inc(&g.node_alloc_fail);
		return;
	}
	node->pid = pid;
	node->id = id;

	spin_lock_irqsave(&proc_tree_lock, flags);
	while (*link) {
		struct proc_node *cur = rb_entry(*link, struct proc_node, node);

		parent = *link;
		if (cur->pid > pid) {
			link = &parent->rb_left;
		} else if (cur->pid < pid) {
			link = &parent->rb_right;
		} else {
			kmem_cache_free(proc_node_cachep, node);
			spin_unlock_irqrestore(&proc_tree_lock, flags);
			return;
		}
	}
	rb_link_node(&node->node, parent, link);
	rb_insert_color(&node->node, &proc_tree);
	g.node_count++;
	spin_unlock_irqrestore(&proc_tree_lock, flags);
}

static struct proc_node *find_proc_node_locked(int pid)
{
	struct rb_node *n = proc_tree.rb_node;

	while (n) {
		struct proc_node *cur = rb_entry(n, struct proc_node, node);

		if (cur->pid > pid)
			n = n->rb_left;
		else if (cur->pid < pid)
			n = n->rb_right;
		else
			return cur;
	}
	return NULL;
}

/*
 * Returns the whitelist id (index + 1) of the current process, 0 if it is
 * not whitelisted. Results are cached per process in proc_tree.
 */
static int check_whitelist(void)
{
	struct mi_page_pool *pool0 = pool_of_order(0);
	struct task_struct *leader;
	struct proc_node *node;
	unsigned long flags;
	int cold, id, i;

	if (g.config & CFG_TREE_STATS)
		atomic_inc(&g.tree_lookups);

	/* While the order-0 pool is above 70%, every caller may use it. */
	cold = 70 * pool0->high_mark / 100;
	if (g.config & CFG_TREE_STATS)
		pr_info("mi_mempool: cold_start_secne %d comm_usage %d", 0, cold);
	if (atomic_read(&pool0->count) > cold)
		return IDX_DIRECT_RECLAIM + 1;

	spin_lock_irqsave(&proc_tree_lock, flags);
	node = find_proc_node_locked(current->group_leader->pid);
	if (node) {
		id = node->id;
		spin_unlock_irqrestore(&proc_tree_lock, flags);
		return id;
	}
	spin_unlock_irqrestore(&proc_tree_lock, flags);

	for (i = 0; i < NR_COMMS; i++) {
		if (i == IDX_DIRECT_RECLAIM || i == IDX_APP_MAIN)
			continue;
		if (!((COMM_ONLY_MASK >> i) & 1) &&
		    adj_whitelist[i] != current->signal->oom_score_adj)
			continue;
		leader = current->group_leader;
		if (!leader)
			continue;
		if (!strncmp(leader->comm, comm_whitelist[i], comm_whitelist_sizes[i])) {
			insert_new_proc_node(leader->pid, i + 1);
			return i + 1;
		}
	}

	leader = current->group_leader;
	for (i = 0; i < NR_PIDS; i++) {
		if (!invalid_pid_whitelist[i] && leader && leader->pid == pid_whitelist[i]) {
			insert_new_proc_node(leader->pid, NR_COMMS + 1 + i);
			return NR_COMMS + 1 + i;
		}
	}

	insert_new_proc_node(leader->pid, 0);
	return 0;
}

static void mi_mempool_alloc_reclaim(void *data, gfp_t gfp_mask, int order, int alloc_flags,
				     int migratetype, struct page **page)
{
	struct task_struct *p = current;
	struct mi_page_pool *pool;
	bool dr_ok, low_ok, sskey = false;
	int wmark_result, id, idx, count;
	char buf[256];

	if (*page)
		return;

	pool = pool_of_order(order);
	id = check_whitelist();
	if (!id || !pool)
		return;

	if ((p->flags & PF_KTHREAD) || fatal_signal_pending(p)) {
		wmark_result = 0;
		dr_ok = atomic_read(&pool->count) > pool->dr_mark;
	} else {
		unsigned long free = 0, sfree = 0, cma = 0, highatomic = 0;
		long thr1 = g.try_to_free_pages_threshold, thr2;
		unsigned int wmark = 0;
		int z;

		for (z = 0; z <= 1; z++) {
			struct zone *zone = &NODE_DATA(0)->node_zones[z];
			unsigned long reclaimable;

			if (!zone_managed_pages(zone))
				continue;
			reclaimable = zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_FILE) +
				      zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_FILE);
			if (get_nr_swap_pages() > 0)
				reclaimable += zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_ANON) +
					       zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_ANON);
			if (!reclaimable)
				continue;
			if (!(gfp_mask & __GFP_CMA))
				cma += zone_page_state(zone, NR_FREE_CMA_PAGES);
			if (!(alloc_flags & 0x238))
				highatomic += zone->nr_free_highatomic;
			wmark += min_wmark_pages(zone) + zone->watermark_boost;
			free += zone_page_state(zone, NR_FREE_PAGES);
			if (g.config & CFG_DEBUG)
				sfree += zone_page_state_snapshot(zone, NR_FREE_PAGES);
		}

		thr2 = g.direct_reclaim_threshold;
		if ((int)thr2 == -1)
			thr2 = max_t(long, wmark + 944, (int)thr1);
		wmark_result = (long)(free - (cma + highatomic)) <= thr2;

		if (g.config & CFG_DEBUG) {
			snprintf(buf, sizeof(buf),
				 "I|%d|mi_pool: check_wmark_result:%d o:%d free:%d sfree:%d cma_free:%d high_free:%d threshold1:%d threshold2:%d",
				 task_tgid_vnr(p), free <= (int)thr1 ? 2 : wmark_result, order,
				 (int)free, (int)sfree, (int)cma, (int)highatomic, (int)thr1, (int)thr2);
			tracing_mark_write(buf);
		}

		if (free > (int)thr1) {
			dr_ok = atomic_read(&pool->count) > pool->dr_mark;
		} else {
			dr_ok = true;
			wmark_result = 2;
		}
	}

	idx = id - 1;
	count = atomic_read(&pool->count);
	low_ok = count > pool->low_mark[idx];
	if (low_ok || order || idx != system_server_id) {
		if (dr_ok && low_ok)
			*page = mi_dynamic_page_pool_alloc(order, pool, gfp_mask, false);
	} else if (!strncmp(p->comm, "MiuiIntegratedM", 15) ||
		   !strncmp(p->comm, "SystemPressureC", 15)) {
		/* Key system_server threads may go down to their own mark. */
		sskey = true;
		low_ok = atomic_read(&pool->count) > system_server_key_thread_low_mark;
		if (dr_ok && low_ok)
			*page = mi_dynamic_page_pool_alloc(order, pool, gfp_mask, false);
	} else {
		low_ok = false;
	}

	if (g.config & CFG_DEBUG) {
		pr_info("mi_pool: o:%d wmark_check_result:%d dr_mark_ok:%d count:%d dr_mark:%d low_mark_suited:%d sskey_thread:%d sskey_thread_mark:%d scucess:%d process_id:%d",
			order, wmark_result, dr_ok, atomic_read(&pool->count), pool->dr_mark,
			low_ok, sskey, system_server_key_thread_low_mark, !!*page, id);
		snprintf(buf, sizeof(buf),
			 "I|%d|mi_pool: o:%d wmark_check_result:%d dr_mark_ok:%d count:%d dr_mark:%d low_mark_suited:%d sskey_thread:%d sskey_thread_mark:%d scucess:%d process_id %d",
			 task_tgid_vnr(p), order, wmark_result, dr_ok, atomic_read(&pool->count),
			 pool->dr_mark, low_ok, sskey, system_server_key_thread_low_mark, !!*page, id);
		tracing_mark_write(buf);
	}
	if (g.config & CFG_STATS)
		atomic_inc(*page ? &pool->stat[idx].reclaim_success : &pool->stat[idx].reclaim_fail);
}

static void mi_mempool_alloc_oom(void *data, gfp_t gfp_mask, int order, int alloc_flags,
				 int migratetype, struct page **page)
{
	struct mi_page_pool *pool;
	int id;

	if (gfp_mask & __GFP_NOWARN)
		return;

	pool = pool_of_order(order);
	if (pool) {
		if (g.config & CFG_DEBUG)
			pr_info("mi_mempool alloc_oom comm=%s pid=%d order=%d gfp_mask:%#x(%pGg)",
				current->comm, current->pid, order, gfp_mask, &gfp_mask);
		*page = mi_dynamic_page_pool_alloc(order, pool, gfp_mask, true);
		if (g.config & CFG_STATS) {
			id = check_whitelist();
			if (id)
				atomic_inc(*page ? &pool->stat[id - 1].oom_success :
					   &pool->stat[id - 1].oom_fail);
		}
	}
	if (!*page && order >= 0 && order <= MAX_POOL_ORDER)
		atomic_inc(&g.oom_fail[order]);
}

static void mi_mempool_refill_check(void *data, struct page *page, int order, int migratetype,
				    bool *bypass)
{
	if (refill_due() && g.need_refill && !g.refill_pending)
		wake_refill(true);
}

static void mi_mempool_free_task(void *data, struct task_struct *p)
{
	struct proc_node *node;
	unsigned long flags;
	int i;

	if (p->pid != p->tgid)
		return;

	spin_lock_irqsave(&proc_tree_lock, flags);
	node = find_proc_node_locked(p->pid);
	if (node) {
		rb_erase(&node->node, &proc_tree);
		g.node_count--;
		spin_unlock_irqrestore(&proc_tree_lock, flags);
		if (proc_node_cachep)
			kmem_cache_free(proc_node_cachep, node);
		if (g.config & CFG_DEBUG)
			pr_info("mi_mempool free_task comm=%s pid=%d", p->comm, p->pid);
	} else {
		spin_unlock_irqrestore(&proc_tree_lock, flags);
	}

	for (i = 0; i < NR_PIDS; i++) {
		if (pid_whitelist[i] == p->pid) {
			invalid_pid_whitelist[i] = true;
			break;
		}
	}
}

/* Same test as zone_watermark_ok() against the low watermark. */
static bool pool_zone_ok(struct mi_page_pool *pool)
{
	unsigned int order = pool->order;
	int highest = __gfp_zone(pool->gfp);
	int z, o, mt;

	for (z = highest; z >= 0; z--) {
		struct zone *zone = &NODE_DATA(0)->node_zones[z];
		unsigned long mark;
		long free;

		if (!strcmp(zone->name, "DMA32"))
			continue;

		free = zone_page_state(zone, NR_FREE_PAGES);
		if (zone->percpu_drift_mark && free < zone->percpu_drift_mark)
			free = zone_page_state_snapshot(zone, NR_FREE_PAGES);

		mark = low_wmark_pages(zone) + (1UL << order);
		if (free - (long)(zone->nr_free_highatomic +
				  zone_page_state(zone, NR_FREE_CMA_PAGES) + (1U << order) - 1) <=
		    (long)(zone->lowmem_reserve[highest] + mark))
			continue;

		if (order) {
			for (o = order; o <= MAX_PAGE_ORDER; o++) {
				struct free_area *area = &zone->free_area[o];

				if (!area->nr_free)
					continue;
				for (mt = 0; mt < 4; mt++)
					if (!list_empty(&area->free_list[mt]))
						break;
				if (mt < 4)
					break;
			}
			if (o > MAX_PAGE_ORDER)
				continue;
		}

		if (g.config & CFG_DEBUG)
			pr_info("mi_mempool %s name=%s pool->order=%d mark=%lu free_pages=%lu free_highatomic=%lu cma=%lu",
				"check_watermark", zone->name, order, mark,
				zone_page_state(zone, NR_FREE_PAGES), zone->nr_free_highatomic,
				zone_page_state(zone, NR_FREE_CMA_PAGES));
		return true;
	}
	return false;
}

static int mi_mempool_refill_work(void *data)
{
	unsigned long flags;
	char s[300];
	int len, i;

	while (true) {
		len = 0;
		g.last_refill_ms = ktime_get() / NSEC_PER_MSEC;
		g.need_refill = false;
		g.last_refilled = 0;
		g.refill_rounds++;
		if (g.config & CFG_DEBUG)
			len = scnprintf(s, sizeof(s), "I|%d|mi_pool: refill ", task_tgid_vnr(current));

		for (i = 0; i < NR_POOLS; i++) {
			struct mi_page_pool *pool = g.pools[i];
			int n = 0;

			if (pool->full && atomic_read(&pool->count) > pool->refill_mark)
				goto trace;

			while (atomic_read(&pool->count) < pool->high_mark) {
				struct page *page;

				if (ktime_get() - pool->wmark_check_time >= WMARK_CHECK_NS) {
					if (!pool_zone_ok(pool))
						break;
					pool->wmark_check_time = ktime_get();
				}
				page = alloc_pages(pool->gfp, pool->order);
				if (!page)
					break;
				mi_dynamic_page_pool_add(pool, page);
				n++;
			}

			if (pool->full) {
				if (atomic_read(&pool->count) <= pool->refill_mark)
					g.need_refill = true;
			} else if (atomic_read(&pool->count) >= pool->high_mark) {
				pool->full = true;
			} else {
				g.need_refill = true;
				if (++pool->refill_fails >= MAX_REFILL_FAILS)
					pool->full = true;
			}
			n <<= pool->order;
			g.last_refilled += n;
trace:
			if ((g.config & CFG_DEBUG) && len < sizeof(s))
				len += scnprintf(s + len, sizeof(s) - len, "order-%d:%d ",
						 pool->order, n);
		}

		if (g.config & CFG_DEBUG) {
			scnprintf(s + len, sizeof(s) - len, " cost_ms=%lld wakeup=%d",
				  ktime_get() / NSEC_PER_MSEC - g.last_refill_ms, g.woken_by_free);
			tracing_mark_write(s);
		}
		g.woken_by_free = false;

		set_current_state(TASK_INTERRUPTIBLE);
		if (kthread_should_stop())
			break;
		spin_lock_irqsave(&g.refill_lock, flags);
		g.refill_pending = false;
		spin_unlock_irqrestore(&g.refill_lock, flags);
		schedule();
		__set_current_state(TASK_RUNNING);
	}
	__set_current_state(TASK_RUNNING);
	return 0;
}

#define PR(fmt, ...)	(len += snprintf(buf + len, PAGE_SIZE - len, fmt, ##__VA_ARGS__))

static ssize_t process_use_count_show(struct kobject *kobj, struct kobj_attribute *attr,
				      char *buf)
{
	int len = 0, idx, i;

	for (idx = 0; idx < NR_IDS; idx++) {
		if (idx < NR_COMMS)
			PR("comm:%s\n", comm_whitelist[idx]);
		else if (!invalid_pid_whitelist[idx - NR_COMMS])
			PR("comm:pid-%d\n", pid_whitelist[idx - NR_COMMS]);
		else
			continue;
		for (i = 0; i < NR_POOLS; i++) {
			struct mi_page_pool *pool = g.pools[i];
			struct pool_stat *st = &pool->stat[idx];

			PR("order-%d:%d %d %d %d %d\n", pool->order,
			   atomic_read(&st->reclaim_success), atomic_read(&st->reclaim_fail),
			   atomic_read(&st->oom_success), atomic_read(&st->oom_fail),
			   pool->low_mark[idx]);
		}
	}
	return len;
}

static ssize_t general_stat_info_show(struct kobject *kobj, struct kobj_attribute *attr,
				      char *buf)
{
	int len = 0, total = 0, i;

	PR("total_page_num: %d\n", atomic_read(&g.total_pages));
	PR("last_refill: %lu %d %d\n", (unsigned long)g.last_refill_ms, g.last_refilled,
	   g.refill_rounds);
	for (i = 0; i < NR_POOLS; i++) {
		struct mi_page_pool *pool = g.pools[i];

		PR("order-%d: %d %d %d %d %d %d\n", pool->order, atomic_read(&pool->count),
		   atomic_read(&pool->reclaim_alloc), atomic_read(&pool->oom_alloc),
		   pool->refill_mark, pool->dr_mark, pool->high_mark);
	}
	PR("rb_tree: %d %d %d\n", atomic_read(&g.tree_lookups), g.node_count,
	   atomic_read(&g.node_alloc_fail));
	for (i = 0; i <= MAX_POOL_ORDER; i++) {
		total += atomic_read(&g.oom_fail[i]);
		PR(i ? " %d:%d" : "oom_use_failure_count: %d:%d", i, atomic_read(&g.oom_fail[i]));
	}
	PR(" %d\n", total);
	PR("system_server: %d %d\n", system_server_id, system_server_key_thread_low_mark);
	return len;
}

static ssize_t config_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return sprintf(buf, "%d\n", g.config);
}

static ssize_t config_store(struct kobject *kobj, struct kobj_attribute *attr,
			    const char *buf, size_t count)
{
	int val = 0;

	if (kstrtoint(buf, 0, &val) < 0)
		return -EINVAL;
	g.config = val;
	return count;
}

static ssize_t direct_reclaim_threshold_mb_show(struct kobject *kobj,
						struct kobj_attribute *attr, char *buf)
{
	unsigned int min = 0, low = 0, high = 0;
	int len = 0, z;
	long thr2 = g.direct_reclaim_threshold;

	for (z = 0; z <= 1; z++) {
		struct zone *zone = &NODE_DATA(0)->node_zones[z];
		unsigned long reclaimable;

		if (!zone_managed_pages(zone))
			continue;
		reclaimable = zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_FILE) +
			      zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_FILE);
		if (get_nr_swap_pages() > 0)
			reclaimable += zone_page_state_snapshot(zone, NR_ZONE_INACTIVE_ANON) +
				       zone_page_state_snapshot(zone, NR_ZONE_ACTIVE_ANON);
		if (!reclaimable)
			continue;
		min += min_wmark_pages(zone) + zone->watermark_boost;
		low += low_wmark_pages(zone) + zone->watermark_boost;
		high += high_wmark_pages(zone) + zone->watermark_boost;
	}

	PR("# echo format: echo 'id threshold_mb' > direct_reclaim_threshold_mb\n");
	PR("# id = 0, modify try_to_free_pages_threshold, id = 1, modify direct_reclaim_threshold\n");
	PR("# if try_to_free_pages_threshold == -1, then use max(try_to_free_pages_threshold, min_plus_10mb)\n");
	PR("try_to_free_pages_threshold:%dmb\n", (int)(g.try_to_free_pages_threshold >> 8));
	PR("direct_reclaim_threshold:%dmb\n", (int)thr2 >= 0 ? (int)((unsigned int)thr2 >> 8) : (int)thr2);
	PR("min:%dmb, low:%dmb, high:%dmb, min_plus_10mb:%dmb\n", min >> 8, low >> 8, high >> 8,
	   (min + 2560) >> 8);
	return len;
}

static ssize_t direct_reclaim_threshold_mb_store(struct kobject *kobj,
						 struct kobj_attribute *attr,
						 const char *buf, size_t count)
{
	int id = 0, mb = 0;

	if (sscanf(buf, "%d %d", &id, &mb) != 2)
		return -EINVAL;
	if (id == 1) {
		if (mb < -1 || (mb >= 0 && (g.try_to_free_pages_threshold >> 8) > mb))
			return -EINVAL;
		g.direct_reclaim_threshold = mb == -1 ? -1 : MB_TO_PAGES(mb);
	} else if (id == 0) {
		if (mb < 0)
			return -EINVAL;
		g.try_to_free_pages_threshold = MB_TO_PAGES(mb);
	}
	return count;
}

static ssize_t pids_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int len = 0, i;

	for (i = 0; i < NR_PIDS; i++)
		PR("%d-%d ", pid_whitelist[i], invalid_pid_whitelist[i]);
	PR("\n");
	return len;
}

static ssize_t pids_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	bool remove = buf[0] == '-';
	int pid = 0, i;

	if (kstrtoint(remove ? buf + 1 : buf, 0, &pid) < 0)
		return -EINVAL;
	if (pid < 1) {
		pr_info("mi_mempool pid OVF! pid:%d\n", pid);
		return count;
	}

	if (remove) {
		for (i = 0; i < NR_PIDS; i++) {
			if (pid_whitelist[i] == pid) {
				invalid_pid_whitelist[i] = true;
				break;
			}
		}
		return count;
	}

	for (i = 0; i < NR_PIDS; i++) {
		if (invalid_pid_whitelist[i]) {
			pid_whitelist[i] = pid;
			invalid_pid_whitelist[i] = false;
			pr_info("pid:%d\n", pid);
			return count;
		}
	}
	pr_err("mi_mempool pid_whitelist full! add pid:%d to whitelist failed!", pid);
	return count;
}

static struct kobj_attribute kobj_attr_process_use_count = __ATTR_RO_MODE(process_use_count, 0440);
static struct kobj_attribute kobj_attr_general_stat_info = __ATTR_RO_MODE(general_stat_info, 0440);
static struct kobj_attribute kobj_attr_config = __ATTR(config, 0660, config_show, config_store);
static struct kobj_attribute kobj_attr_direct_reclaim_threshold_mb =
	__ATTR(direct_reclaim_threshold_mb, 0660, direct_reclaim_threshold_mb_show,
	       direct_reclaim_threshold_mb_store);
static struct kobj_attribute kobj_attr_pids = __ATTR(pids, 0660, pids_show, pids_store);

static const struct attribute *attrs[] = {
	&kobj_attr_process_use_count.attr,
	&kobj_attr_general_stat_info.attr,
	&kobj_attr_config.attr,
	&kobj_attr_direct_reclaim_threshold_mb.attr,
	&kobj_attr_pids.attr,
	NULL,
};

static void mi_dynamic_page_pools_destroy(void)
{
	struct page *page;
	int i;

	if (!g.pools)
		return;
	for (i = 0; i < NR_POOLS; i++) {
		struct mi_page_pool *pool = g.pools[i];

		if (!pool)
			continue;
		while ((page = mi_dynamic_page_pool_remove(pool)))
			__free_pages(page, pool->order);
		kfree(pool);
	}
	kfree(g.pools);
	g.pools = NULL;
}

static void free_all_proc_nodes_and_caches(void)
{
	struct proc_node *node, *next;
	unsigned long flags;

	spin_lock_irqsave(&proc_tree_lock, flags);
	rbtree_postorder_for_each_entry_safe(node, next, &proc_tree, node)
		kmem_cache_free(proc_node_cachep, node);
	proc_tree = RB_ROOT;
	spin_unlock_irqrestore(&proc_tree_lock, flags);
	kmem_cache_destroy(proc_node_cachep);
}

static int mi_dynamic_page_pools_create(void)
{
	int i, j, k;

	g.pools = kmalloc_array(NR_POOLS, sizeof(*g.pools), GFP_KERNEL | __GFP_ZERO);
	if (!g.pools)
		return -ENOMEM;
	memset(order_map, -1, sizeof(order_map));

	for (i = 0; i < NR_POOLS; i++) {
		struct mi_page_pool *pool = kzalloc(sizeof(*pool), GFP_KERNEL);
		unsigned int order = orders[i];

		if (!pool) {
			mi_dynamic_page_pools_destroy();
			return -ENOMEM;
		}
		spin_lock_init(&pool->lock);
		INIT_LIST_HEAD(&pool->items);
		pool->gfp = order_flags[i];
		pool->order = order;
		pool->high_mark = MB_TO_PAGES(high_mark_mb[i]) >> order;
		pool->refill_mark = pool->high_mark * 80 / 100;
		pool->dr_mark = MB_TO_PAGES(direct_reclaim_mark_mb[i]) >> order;
		g.pools[i] = pool;
		order_map[order] = i;
	}

	/* The large order pools refill only when they run empty. */
	if (order_map[4] != -1)
		g.pools[order_map[4]]->refill_mark = -1;
	if (order_map[5] != -1)
		g.pools[order_map[5]]->refill_mark = -1;

	for (i = 0; i < NR_POOLS; i++) {
		struct mi_page_pool *pool = g.pools[i];

		if (!pool->order)
			system_server_key_thread_low_mark = 15 * pool->high_mark / 100;
		for (j = 0; j < NR_IDS; j++)
			pool->low_mark[j] = 7 * pool->high_mark / 100;
	}

	for (k = 0; k < ARRAY_SIZE(oom_low_mark_policys); k++) {
		struct mi_page_pool *pool = g.pools[order_map[oom_low_mark_policys[k].order]];
		int mark = pool->high_mark * oom_low_mark_policys[k].percent / 100;

		if (oom_low_mark_policys[k].idx == -1) {
			for (j = 0; j < NR_IDS; j++)
				pool->low_mark[j] = mark;
		} else {
			pool->low_mark[oom_low_mark_policys[k].idx] = mark;
		}
	}
	return 0;
}

static int __init mi_mempool_init(void)
{
	struct kmem_cache_args args = {};
	struct task_struct *task;
	struct sysinfo si;
	int ret, i;

	g.kobj = kobject_create_and_add("mi_mempool", kernel_kobj);
	if (!g.kobj) {
		pr_err("failed to create mi_mempool node.\n");
		return -ENOMEM;
	}
	ret = sysfs_create_files(g.kobj, attrs);
	if (ret) {
		pr_err("failed to create mi_mempool attrs.\n");
		goto err_kobj;
	}

	si_meminfo(&si);
	if (si.totalram > MB_TO_PAGES(SZ_8K))
		high_mark_mb[0] = 90;

	spin_lock_init(&g.refill_lock);
	g.refill_pending = true;
	for (i = 0; i < NR_COMMS; i++) {
		comm_whitelist_sizes[i] = strlen(comm_whitelist[i]);
		if (!strncmp(comm_whitelist[i], "system_server", comm_whitelist_sizes[i]))
			system_server_id = i;
	}
	for (i = 0; i < NR_PIDS; i++)
		invalid_pid_whitelist[i] = true;
	g.try_to_free_pages_threshold = MB_TO_PAGES(11);
	g.direct_reclaim_threshold = -1;

	ret = mi_dynamic_page_pools_create();
	if (ret)
		goto err_kobj;

	proc_node_cachep = kmem_cache_create("proc_node", sizeof(struct proc_node), &args, 0);
	if (!proc_node_cachep) {
		pr_err("failed to init proc_node mem_cache.\n");
		ret = -ENOMEM;
		goto err_pools;
	}

	task = kthread_create(mi_mempool_refill_work, NULL, "mi_mempool");
	if (IS_ERR(task)) {
		pr_err("failed to start mi_mempool thread\n");
		ret = PTR_ERR(task);
		goto err_cache;
	}
	g.refill_task = task;
	wake_up_process(task);

	ret = register_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
	if (ret) {
		pr_err("Failed to register alloc_pages_reclaim_bypass hook.\n");
		goto err_thread;
	}
	ret = register_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
	if (ret) {
		pr_err("Failed to register alloc_pages_failure_bypass hook.\n");
		goto err_reclaim;
	}
	ret = register_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
	if (ret) {
		pr_err("Failed to register mmput hook.\n");
		goto err_oom;
	}
	ret = register_trace_android_vh_free_task(mi_mempool_free_task, NULL);
	if (ret) {
		pr_err("Failed to register free_task hook.\n");
		goto err_free;
	}
	pr_info("mi_mempool init ok\n");
	return 0;

err_free:
	unregister_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
err_oom:
	unregister_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
err_reclaim:
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
err_thread:
	kthread_stop(g.refill_task);
err_cache:
	free_all_proc_nodes_and_caches();
err_pools:
	mi_dynamic_page_pools_destroy();
err_kobj:
	kobject_put(g.kobj);
	return ret;
}

static void __exit mi_mempool_exit(void)
{
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_mempool_alloc_reclaim, NULL);
	unregister_trace_android_vh_alloc_pages_failure_bypass(mi_mempool_alloc_oom, NULL);
	unregister_trace_android_vh_free_unref_page_bypass(mi_mempool_refill_check, NULL);
	unregister_trace_android_vh_free_task(mi_mempool_free_task, NULL);
	free_all_proc_nodes_and_caches();
	kobject_put(g.kobj);
	kthread_stop(g.refill_task);
	mi_dynamic_page_pools_destroy();
}

module_init(mi_mempool_init);
module_exit(mi_mempool_exit);
MODULE_DESCRIPTION("A moudle to preserve some pages for some core apps or memory allocation failures.");
MODULE_LICENSE("GPL");
