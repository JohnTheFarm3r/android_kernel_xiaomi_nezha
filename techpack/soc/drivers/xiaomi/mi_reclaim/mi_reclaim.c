// SPDX-License-Identifier: GPL-2.0-only

#include <linux/atomic.h>
#include <linux/cpumask.h>
#include <linux/delay.h>
#include <linux/gfp.h>
#include <linux/kobject.h>
#include <linux/kprobes.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/module.h>
#include <linux/moduleparam.h>
#include <linux/mutex.h>
#include <linux/oom.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>
#include <linux/sched/topology.h>
#include <linux/spinlock.h>
#include <linux/swap.h>
#include <linux/sysfs.h>
#include <linux/topology.h>
#include <linux/vmstat.h>
#include <trace/hooks/mm.h>
#include <trace/hooks/vmscan.h>
#include <trace/hooks/sched.h>

/* From mm/vmscan.c. */
enum scan_balance {
	SCAN_EQUAL,
	SCAN_FRACT,
	SCAN_ANON,
	SCAN_FILE,
};

/* enable_flags */
#define MR_GLOBAL		BIT(0)
#define MR_EFFICIENCY		BIT(1)

/* efficiency_flags */
#define EF_REFILL_POOL		BIT(0)
#define EF_SKIP_THROTTLE	BIT(1)
#define EF_FILE_SCAN		BIT(2)
#define EF_WMARK_BOOST		BIT(3)
#define EF_CLEAN_PAGE		BIT(4)
#define EF_PROC_EXIT		BIT(5)
#define EF_BALANCE_FILE		BIT(6)
#define EF_FREE_POOL		BIT(7)

/* mi_reclaim_debug_flags */
#define DBG_GLOBAL		BIT(0)
#define DBG_EFFICIENCY		BIT(1)
#define DBG_TRACE		BIT(2)
#define DBG_WINDOW		BIT(3)

/* mi_reclaim_stats_flags */
#define ST_REFILL_POOL		BIT(0)
#define ST_SKIP_THROTTLE	BIT(1)
#define ST_FILE_SCAN		BIT(2)
#define ST_WMARK_BOOST		BIT(3)
#define ST_GLOBAL		BIT(4)
#define ST_CLEAN_PAGE		BIT(5)
#define ST_IMPORTANT		BIT(6)
#define ST_PROC_EXIT		BIT(7)
#define ST_FREE_POOL		BIT(8)

/* Per task state in android_oem_data1[3]. */
#define TF_THROTTLE_SKIPPED	0
#define TF_DIRECT_RECLAIMED	1
#define TF_GLOBAL_RECLAIM	2
#define TF_WMARK_BOOSTED	5
#define TF_SCAN_OWNED_MASK	(BIT(6) | BIT(7))

/* From mm/internal.h. */
#define MR_ALLOC_HIGHATOMIC	0x200
#define MR_ALLOC_RESERVES	0x238

#define MR_REFILL_GFP	((GFP_HIGHUSER & ~__GFP_RECLAIM) | __GFP_ZERO | \
			 __GFP_NOWARN | __GFP_NORETRY)
#define MR_REFILL_BATCH		512
#define MR_MAX_PIDS		32
#define MR_PAGES_PER_MB		(SZ_1M >> PAGE_SHIFT)

enum { CALLER_SCAN, CALLER_POOL, CALLER_WMARK, CALLER_NR };

enum { KEY_IN_INTR, KEY_QOS, KEY_VIP, KEY_RT, KEY_EXITING, KEY_KTHREAD, KEY_NOT_KEY, KEY_NR };
enum { COARSE_FG, COARSE_IN_INTR, COARSE_NOT, COARSE_NR };
enum { LINK_YES, LINK_NOT, LINK_NR };
enum {
	BG_ADJ_250, BG_ADJ_100, BG_ADJ_0, BG_ADJ_M700, BG_ADJ_M800, BG_ADJ_M900,
	BG_ADJ_LOW, BG_NATIVE, BG_PRIO_GT120, BG_PRIO_120, BG_PRIO_111,
	BG_PRIO_LE110, BG_NOT_BG, BG_NR
};

struct mr_pool {
	spinlock_t lock;
	struct list_head pages;
	atomic_t count;
};

struct mr_window {
	ktime_t start;
	atomic_t count;
};

static struct {
	struct kobject *kobj;
	u32 enable_flags;
	u32 eff_flags;
	spinlock_t flags_lock;
	struct mutex reclaim_lock;
	int scan_type;

	unsigned long total_reclaim;
	unsigned long reclaim_times;
	unsigned long total_reclaim_time;
	unsigned long last_reclaim_time;
	unsigned long last_reclaimed;

	struct mr_pool refill;
	int refill_high;
	int refill_low;
	int refill_min_high;

	struct mr_pool free;
	int free_high;
	int free_min_high;
	int free_capture_gap;
	int shrink_capture_threshold;
	int free_reserve_mark;
	bool free_refill;

	struct task_struct *refill_task;
	bool refill_pending;
	bool refill_enable;
	spinlock_t refill_lock;
	int refill_count;
	int refill_history;
	unsigned long refill_prio_duration;
	bool refill_prio_boost;
	unsigned long refill_alloc_fail_delay;

	int boost_pages;
	int boost_native_pages;
	int wmark_file_threshold;
	int fg_file_scan_thresh;
	int throttle_file_thresh;
	int proc_exit_nice;
	int balance_file_swappiness;
	unsigned long balance_file_warn;
	unsigned long balance_file_line;

	atomic64_t refill_alloc_success;
	atomic64_t refill_alloc_fail;
	atomic64_t refill_alloc_skip;
	atomic_t refill_wakeup;
	atomic_t refill_success;
	atomic_t refill_fail;
	atomic64_t refill_total_time;
	atomic64_t refill_total_count;
	atomic64_t free_alloc_success;
	atomic64_t free_alloc_fail;
	atomic64_t free_captured;
	atomic64_t free_reserve_skip;
	atomic64_t free_link_alloc;
	atomic64_t free_link_fail;
	atomic64_t rescue_total;
	atomic64_t rescue_skip_low_file;
	atomic64_t kswapd_shrink_slab;
	atomic64_t kthread_shrink_slab;
	atomic64_t boost_count;
	atomic64_t boost_native;
	atomic64_t gfp_customize;
	atomic64_t boost_background;
	atomic64_t boost_skip_once;
	atomic64_t boost_set_once;
	atomic64_t boost_skip_reserves;
	atomic64_t refill_boost_count;
	atomic64_t refill_boost_skip_once;
	atomic64_t refill_boost_set_once;
	atomic64_t unreserve_skip_refill;
	atomic64_t unreserve_skip_wmark;
	atomic64_t drain_skip_refill;
	atomic64_t drain_skip_wmark;
	atomic64_t file_scan_count;
	atomic64_t skip_low_file;
	atomic64_t global_scan_file;
	atomic64_t global_scan_anon;
	atomic64_t global_scan_no;
	atomic64_t global_scan_anon_file;
	atomic64_t reclaim_task_skip;
	atomic64_t exit_boost_count;
	atomic64_t balance_file_count;
	atomic64_t balance_file_warn_count;
	atomic64_t exit_camera_count;
	atomic64_t exit_skip_non_exiting;

	int window_ms;
	struct mr_window win_free;
	struct mr_window win_shrink_folio;
	struct mr_window win_free_to_pool;
	struct mr_window win_shrink_folio_to_pool;

	int pids[MR_MAX_PIDS];
	int pid_count;
	spinlock_t pid_lock;

	atomic64_t clean_set_reclaim;
	atomic64_t clean_skipped_anon;
	atomic64_t clean_skipped_large;
	atomic64_t clean_skipped_existing;
	atomic64_t clean_skipped_not_reg;

	atomic64_t key_stats[CALLER_NR][KEY_NR];
	atomic64_t coarse_stats[CALLER_NR][COARSE_NR];
	atomic64_t link_stats[CALLER_NR][LINK_NR];
	atomic64_t bg_stats[CALLER_NR][BG_NR];
} g;

static unsigned int mi_reclaim_debug_flags;
static unsigned int mi_reclaim_stats_flags;
static bool free_hook_registered;

typedef void (*prep_new_page_t)(struct page *page, unsigned int order,
				gfp_t gfp_flags, unsigned int alloc_flags);
static prep_new_page_t prep_new_page_fn;

static char *refill_cpus;
module_param(refill_cpus, charp, 0444);
MODULE_PARM_DESC(refill_cpus,
		 "CPU list for refill worker (e.g., '0,1,2,3' or '0-3'). Auto-detect if empty.");

static const char * const caller_names[CALLER_NR] = { "file_scan", "pool", "wmark_boost" };

static inline unsigned long *task_flags(struct task_struct *p)
{
	return (unsigned long *)&p->android_oem_data1[3];
}

static inline void stat_inc(unsigned int flag, atomic64_t *v)
{
	if (mi_reclaim_stats_flags & flag)
		atomic64_inc(v);
}

static inline unsigned long file_pages(void)
{
	return global_node_page_state(NR_INACTIVE_FILE) +
	       global_node_page_state(NR_ACTIVE_FILE);
}

static void trace_always_write(const char *buf)
{
	__trace_puts(_THIS_IP_, buf, strlen(buf));
}

static void trace_begin(bool always, const char *name)
{
	char buf[128];

	if (!always && !(mi_reclaim_debug_flags & DBG_TRACE))
		return;
	snprintf(buf, sizeof(buf), "B|%d|%s\n", current->tgid, name);
	trace_always_write(buf);
}

static void trace_end(bool always)
{
	char buf[32];

	if (!always && !(mi_reclaim_debug_flags & DBG_TRACE))
		return;
	snprintf(buf, sizeof(buf), "E|%d\n", current->tgid);
	trace_always_write(buf);
}

static void trace_mark(const char *name)
{
	trace_begin(false, name);
	trace_end(false);
}

static void trace_counter(const char *name, unsigned long val)
{
	char buf[128];

	if (!(mi_reclaim_debug_flags & DBG_TRACE))
		return;
	snprintf(buf, sizeof(buf), "C|0|%s|%lu\n", name, val);
	trace_always_write(buf);
}

static void window_count(struct mr_window *w, const char *name)
{
	ktime_t now = ktime_get();
	s64 ms = ktime_ms_delta(now, w->start);
	int window = g.window_ms > 0 ? g.window_ms : 1000;

	atomic_inc(&w->count);
	if (ms >= window) {
		int n = atomic_xchg(&w->count, 0);

		w->start = now;
		trace_counter(name, n);
	}
}

static void pool_add_page(struct mr_pool *pool, struct page *page)
{
	unsigned long flags;

	spin_lock_irqsave(&pool->lock, flags);
	list_add(&page->lru, &pool->pages);
	atomic_inc(&pool->count);
	mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE, 1);
	spin_unlock_irqrestore(&pool->lock, flags);
}

/* Pool pages come from ZONE_NORMAL and only serve requests that allow it. */
static struct page *pool_remove_page(struct mr_pool *pool, struct zone *zone,
				     const char *name)
{
	struct page *page = NULL;
	unsigned long flags;

	if (zone_idx(zone) < ZONE_NORMAL)
		return NULL;

	spin_lock_irqsave(&pool->lock, flags);
	trace_counter(name, atomic_read(&pool->count));
	if (!list_empty(&pool->pages)) {
		page = list_first_entry(&pool->pages, struct page, lru);
		list_del(&page->lru);
		atomic_dec(&pool->count);
		mod_node_page_state(page_pgdat(page), NR_KERNEL_MISC_RECLAIMABLE, -1);
	}
	spin_unlock_irqrestore(&pool->lock, flags);
	return page;
}

static bool is_key_task(int caller)
{
	atomic64_t *st = g.key_stats[caller];
	struct task_struct *p = current;

	if (in_interrupt()) {
		stat_inc(ST_IMPORTANT, &st[KEY_IN_INTR]);
		return false;
	}
	if (p->prio < MAX_RT_PRIO) {
		stat_inc(ST_IMPORTANT, &st[KEY_RT]);
		return true;
	}
	if (fatal_signal_pending(p) || (p->flags & PF_EXITING)) {
		stat_inc(ST_IMPORTANT, &st[KEY_EXITING]);
		return true;
	}
	if (p->prio <= 110 && (p->flags & PF_KTHREAD)) {
		stat_inc(ST_IMPORTANT, &st[KEY_KTHREAD]);
		return true;
	}
	stat_inc(ST_IMPORTANT, &st[KEY_NOT_KEY]);
	return false;
}

static void count_bg(int caller, short adj, int prio)
{
	atomic64_t *st = g.bg_stats[caller];

	if (adj >= 250)
		atomic64_inc(&st[BG_ADJ_250]);
	else if (adj >= 100)
		atomic64_inc(&st[BG_ADJ_100]);
	else if (adj >= 0)
		atomic64_inc(&st[BG_ADJ_0]);
	else if (adj >= -700)
		atomic64_inc(&st[BG_ADJ_M700]);
	else if (adj >= -800)
		atomic64_inc(&st[BG_ADJ_M800]);
	else if (adj >= -900)
		atomic64_inc(&st[BG_ADJ_M900]);
	else
		atomic64_inc(&st[BG_ADJ_LOW]);
	if (adj == OOM_SCORE_ADJ_MIN)
		atomic64_inc(&st[BG_NATIVE]);

	if (prio > DEFAULT_PRIO)
		atomic64_inc(&st[BG_PRIO_GT120]);
	else if (prio == DEFAULT_PRIO)
		atomic64_inc(&st[BG_PRIO_120]);
	else if (prio > 110)
		atomic64_inc(&st[BG_PRIO_111]);
	else
		atomic64_inc(&st[BG_PRIO_LE110]);
}

/* Foreground app processes: adj below 250, not native, nice below 0. */
static bool is_coarse_important_process(int caller)
{
	atomic64_t *st = g.coarse_stats[caller];
	struct task_struct *p = current;
	short adj;

	if (in_interrupt()) {
		stat_inc(ST_IMPORTANT, &st[COARSE_IN_INTR]);
		return false;
	}
	if (!p->signal) {
		stat_inc(ST_IMPORTANT, &st[COARSE_FG]);
		return true;
	}

	adj = p->signal->oom_score_adj;
	if (mi_reclaim_stats_flags & ST_IMPORTANT)
		count_bg(caller, adj, p->prio);

	if (adj < 250 && adj != OOM_SCORE_ADJ_MIN && p->prio < DEFAULT_PRIO) {
		stat_inc(ST_IMPORTANT, &g.bg_stats[caller][BG_NOT_BG]);
		stat_inc(ST_IMPORTANT, &st[COARSE_FG]);
		return true;
	}
	stat_inc(ST_IMPORTANT, &st[COARSE_NOT]);
	return false;
}

static bool pid_listed(int tgid)
{
	unsigned long flags;
	bool found = false;
	int i;

	spin_lock_irqsave(&g.pid_lock, flags);
	for (i = 0; i < g.pid_count; i++) {
		if (g.pids[i] == tgid) {
			found = true;
			break;
		}
	}
	spin_unlock_irqrestore(&g.pid_lock, flags);
	return found;
}

/* RT threads of the processes in the important pid list. */
static bool is_display_link_task(int caller)
{
	atomic64_t *st = g.link_stats[caller];

	if (!pid_listed(current->tgid))
		return false;
	if (current->prio >= MAX_RT_PRIO) {
		stat_inc(ST_IMPORTANT, &st[LINK_NOT]);
		return false;
	}
	stat_inc(ST_IMPORTANT, &st[LINK_YES]);
	return true;
}

static int add_important_pid(int pid)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g.pid_lock, flags);
	for (i = 0; i < g.pid_count; i++) {
		if (g.pids[i] == pid) {
			spin_unlock_irqrestore(&g.pid_lock, flags);
			return 0;
		}
	}
	if (g.pid_count >= MR_MAX_PIDS) {
		spin_unlock_irqrestore(&g.pid_lock, flags);
		return -ENOSPC;
	}
	g.pids[g.pid_count++] = pid;
	spin_unlock_irqrestore(&g.pid_lock, flags);

	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: added pid %d to important list (count=%d)\n",
			pid, g.pid_count);
	return 0;
}

static int remove_important_pid(int pid)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&g.pid_lock, flags);
	for (i = 0; i < g.pid_count; i++)
		if (g.pids[i] == pid)
			break;
	if (i == g.pid_count) {
		spin_unlock_irqrestore(&g.pid_lock, flags);
		return -ENOENT;
	}
	for (; i < g.pid_count - 1; i++)
		g.pids[i] = g.pids[i + 1];
	g.pid_count--;
	spin_unlock_irqrestore(&g.pid_lock, flags);

	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: removed pid %d from important list (count=%d)\n",
			pid, g.pid_count);
	return 0;
}

static void mi_alloc_pages_reclaim_bypass(void *data, gfp_t gfp_mask, int order,
					  int alloc_flags, int migratetype,
					  struct page **page)
{
	struct zoneref *z;
	struct zone *zone;
	enum zone_type highest;
	bool key, coarse, link;

	if (order || !(g.enable_flags & MR_EFFICIENCY))
		return;
	if (*page) {
		stat_inc(ST_REFILL_POOL, &g.refill_alloc_skip);
		return;
	}
	if (current == g.refill_task || !(g.eff_flags & (EF_REFILL_POOL | EF_FREE_POOL)))
		return;

	key = is_key_task(CALLER_POOL);
	coarse = is_coarse_important_process(CALLER_POOL);
	link = is_display_link_task(CALLER_POOL);
	if (!key && !coarse && !link) {
		trace_mark("pool: not eligible");
		return;
	}

	highest = __gfp_zone(gfp_mask);
	if (highest == 0)
		return;
	z = NODE_DATA(0)->node_zonelists[ZONELIST_FALLBACK]._zonerefs;
	while (zonelist_zone_idx(z) > highest)
		z++;
	zone = zonelist_zone(z);
	if (!zone)
		return;

	if (mi_reclaim_debug_flags & DBG_TRACE) {
		long real = global_zone_page_state(NR_FREE_PAGES);

		trace_counter("inactive_file", global_node_page_state(NR_INACTIVE_FILE));
		trace_counter("active_file", global_node_page_state(NR_ACTIVE_FILE));
		trace_counter("free_pages", real);
		trace_counter("cma_free", global_zone_page_state(NR_FREE_CMA_PAGES));
		trace_counter("highatomic", zone->nr_free_highatomic);
		if (!(alloc_flags & MR_ALLOC_HIGHATOMIC))
			real -= zone->nr_free_highatomic;
		if (!(gfp_mask & __GFP_MOVABLE))
			real -= global_zone_page_state(NR_FREE_CMA_PAGES);
		trace_counter("real_free", max(real, 0L));
	}

	if (g.eff_flags & EF_FREE_POOL) {
		/* Keep free_reserve_mark pages for the important pid list. */
		if (link || g.pid_count < 1 ||
		    atomic_read(&g.free.count) > g.free_reserve_mark) {
			*page = pool_remove_page(&g.free, zone, "free_pool_delete");
			if (*page) {
				prep_new_page_fn(*page, 0, gfp_mask, alloc_flags);
				stat_inc(ST_FREE_POOL, &g.free_alloc_success);
				if (link)
					stat_inc(ST_FREE_POOL, &g.free_link_alloc);
				goto done;
			}
			stat_inc(ST_FREE_POOL, &g.free_alloc_fail);
			if (link)
				stat_inc(ST_FREE_POOL, &g.free_link_fail);
		} else {
			stat_inc(ST_FREE_POOL, &g.free_reserve_skip);
			trace_mark("free_pool_reserve_skip");
		}
	}

	if (g.eff_flags & EF_REFILL_POOL) {
		*page = pool_remove_page(&g.refill, zone, "refill_pool_delete");
		stat_inc(ST_REFILL_POOL, *page ? &g.refill_alloc_success : &g.refill_alloc_fail);
	}

done:
	if (!*page) {
		trace_mark("pool_f");
		trace_counter("pool_miss", 1);
		return;
	}
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: pool alloc: %s got page from pool\n",
			current->comm);
	trace_mark("pool_s");
}

/* Capture freed pages while the zone is well above its min watermark. */
static bool free_pool_wants(struct zone *zone, long extra)
{
	long free = zone_page_state(zone, NR_FREE_PAGES) -
		    (long)(zone->nr_free_highatomic + zone_page_state(zone, NR_FREE_CMA_PAGES));

	return free > (long)min_wmark_pages(zone) + extra &&
	       current != g.refill_task &&
	       atomic_read(&g.free.count) < g.free_high;
}

static void mi_free_page_to_pool(void *data, struct page *page, int order,
				 int migratetype, bool *bypass)
{
	struct zone *zone;

	if (order)
		return;
	if (mi_reclaim_debug_flags & DBG_WINDOW)
		window_count(&g.win_free, "window_free");
	if (*bypass)
		return;

	zone = page_zone(page);
	if (zone_idx(zone) != ZONE_NORMAL || !(g.enable_flags & MR_EFFICIENCY) ||
	    !(g.eff_flags & EF_FREE_POOL) || migratetype > MIGRATE_MOVABLE ||
	    !g.free_refill)
		return;
	if (!free_pool_wants(zone, g.free_capture_gap))
		return;

	pool_add_page(&g.free, page);
	*bypass = true;
	if (mi_reclaim_debug_flags & DBG_WINDOW)
		window_count(&g.win_free_to_pool, "window_free_to_pool");
	stat_inc(ST_FREE_POOL, &g.free_captured);
	trace_mark("free_pool_add");
}

static void mi_free_folio_to_pool(void *data, struct folio *folio, unsigned int order,
				  bool *skip)
{
	struct page *page = &folio->page;
	struct zone *zone;
	long extra = 0;

	if (!folio || order || *skip)
		return;
	if (mi_reclaim_debug_flags & DBG_WINDOW)
		window_count(&g.win_shrink_folio, "window_shrink_folio");
	if (!(g.enable_flags & MR_EFFICIENCY) || !(g.eff_flags & EF_FREE_POOL) || !g.free_refill)
		return;

	zone = folio_zone(folio);
	if (zone_idx(zone) != ZONE_NORMAL)
		return;
	if (get_pfnblock_flags_mask(page, page_to_pfn(page), MIGRATETYPE_MASK) > MIGRATE_MOVABLE)
		return;
	if (atomic_read(&g.free.count) >= g.shrink_capture_threshold)
		extra = g.free_capture_gap;
	if (!free_pool_wants(zone, extra))
		return;

	pool_add_page(&g.free, page);
	*skip = true;
	if (mi_reclaim_debug_flags & DBG_WINDOW)
		window_count(&g.win_shrink_folio_to_pool, "window_shrink_folio_to_pool");
	stat_inc(ST_FREE_POOL, &g.free_captured);
}

static int get_wmark_boost_pages(short adj, int prio)
{
	if (adj == OOM_SCORE_ADJ_MIN && prio >= DEFAULT_PRIO) {
		stat_inc(ST_WMARK_BOOST, &g.boost_native);
		return g.boost_native_pages;
	}
	if (adj < 251 || adj > OOM_SCORE_ADJ_MAX)
		return 0;
	stat_inc(ST_WMARK_BOOST, &g.boost_background);
	return (unsigned long)g.boost_pages * adj / 1000;
}

/*
 * Wake the refill worker below the low mark, and raise the watermark for
 * background and native allocations so they reclaim before the foreground.
 */
static void mi_get_page_wmark_handler(void *data, unsigned int alloc_flags,
				      unsigned long *page_wmark)
{
	struct task_struct *p = current;
	unsigned long flags;
	int pages;

	if ((g.eff_flags & EF_REFILL_POOL) && g.refill_enable &&
	    atomic_read(&g.refill.count) < g.refill_low) {
		spin_lock_irqsave(&g.refill_lock, flags);
		if (g.refill_pending) {
			spin_unlock_irqrestore(&g.refill_lock, flags);
		} else {
			g.refill_pending = true;
			if (mi_reclaim_stats_flags & ST_REFILL_POOL)
				atomic_inc(&g.refill_wakeup);
			spin_unlock_irqrestore(&g.refill_lock, flags);
			wake_up_process(g.refill_task);
		}
	}

	if (file_pages() < g.wmark_file_threshold || !(g.enable_flags & MR_EFFICIENCY))
		return;
	if (!(g.eff_flags & EF_WMARK_BOOST) && p != g.refill_task)
		return;

	if (test_bit(TF_DIRECT_RECLAIMED, task_flags(p))) {
		stat_inc(ST_WMARK_BOOST, p == g.refill_task ?
			 &g.refill_boost_skip_once : &g.boost_skip_once);
		return;
	}
	if (p == g.refill_task)
		return;
	if (alloc_flags & MR_ALLOC_RESERVES) {
		stat_inc(ST_WMARK_BOOST, &g.boost_skip_reserves);
		return;
	}
	if (is_key_task(CALLER_WMARK) || is_coarse_important_process(CALLER_WMARK) ||
	    is_display_link_task(CALLER_WMARK) || !p->signal)
		return;

	pages = get_wmark_boost_pages(p->signal->oom_score_adj, p->prio);
	if (pages < 1)
		return;
	*page_wmark += pages;
	set_bit(TF_WMARK_BOOSTED, task_flags(p));
	stat_inc(ST_WMARK_BOOST, &g.boost_count);
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: wmark boost: %s adj=%d boost_pages=%d\n",
			p->comm, p->signal->oom_score_adj, pages);
}

static void mi_alloc_pages_slowpath_start(void *data, u64 *stime)
{
	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if ((g.eff_flags & EF_WMARK_BOOST) || current == g.refill_task)
		clear_bit(TF_DIRECT_RECLAIMED, task_flags(current));
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: slowpath start: %s (refill_pool_count=%d)\n",
			current->comm, atomic_read(&g.refill.count));
}

static void mi_alloc_pages_slowpath_end(void *data, gfp_t *gfp_mask, unsigned int order,
					unsigned long alloc_start, u64 stime,
					unsigned long did_some_progress,
					unsigned long pages_reclaimed, int retry_loop_count)
{
	if ((g.enable_flags & MR_EFFICIENCY) && (g.eff_flags & EF_WMARK_BOOST))
		clear_bit(TF_WMARK_BOOSTED, task_flags(current));
}

static void mi_direct_reclaim_end(void *data, int prio)
{
	struct task_struct *p = current;

	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if ((g.eff_flags & EF_WMARK_BOOST) || p == g.refill_task) {
		set_bit(TF_DIRECT_RECLAIMED, task_flags(p));
		stat_inc(ST_WMARK_BOOST, p == g.refill_task ?
			 &g.refill_boost_set_once : &g.boost_set_once);
	}
	if (test_and_clear_bit(TF_THROTTLE_SKIPPED, task_flags(p)) &&
	    (mi_reclaim_debug_flags & DBG_EFFICIENCY))
		pr_info("mi_reclaim efficiency: direct reclaim end: clear throttle bit for %s\n",
			p->comm);
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: direct reclaim end: %s\n", p->comm);
}

static void mi_shrink_slab_bypass(void *data, gfp_t gfp_mask, int nid,
				  struct mem_cgroup *memcg, int priority, bool *bypass)
{
	struct task_struct *p = current;

	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if (p->flags & PF_KSWAPD) {
		stat_inc(ST_SKIP_THROTTLE, &g.kswapd_shrink_slab);
	} else if (p->flags & PF_KTHREAD) {
		stat_inc(ST_SKIP_THROTTLE, &g.kthread_shrink_slab);
	} else if (p == g.refill_task || test_bit(TF_GLOBAL_RECLAIM, task_flags(p))) {
		*bypass = true;
	} else if ((g.eff_flags & EF_SKIP_THROTTLE) &&
		   test_bit(TF_THROTTLE_SKIPPED, task_flags(p))) {
		*bypass = true;
		clear_bit(TF_THROTTLE_SKIPPED, task_flags(p));
		if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: shrink slab bypass: %s (throttle)\n",
				p->comm);
	}
}

static void mi_tune_scan_type(void *data, enum scan_balance *scan_type)
{
	struct task_struct *p = current;
	const char *name;
	int type;

	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if (*task_flags(p) & TF_SCAN_OWNED_MASK) {
		stat_inc(ST_GLOBAL, &g.reclaim_task_skip);
		return;
	}
	if ((g.eff_flags & EF_SKIP_THROTTLE) && test_bit(TF_THROTTLE_SKIPPED, task_flags(p))) {
		trace_begin(false, "scan file");
		*scan_type = SCAN_FILE;
		trace_end(false);
		return;
	}

	if (!test_bit(TF_GLOBAL_RECLAIM, task_flags(p))) {
		if ((p->flags & PF_KSWAPD) || !(g.eff_flags & EF_FILE_SCAN) ||
		    !is_key_task(CALLER_SCAN))
			return;
		if (global_node_page_state(NR_INACTIVE_FILE) <= g.fg_file_scan_thresh) {
			stat_inc(ST_FILE_SCAN, &g.skip_low_file);
			return;
		}
		trace_begin(false, "scan file");
		*scan_type = SCAN_FILE;
		trace_end(false);
		stat_inc(ST_FILE_SCAN, &g.file_scan_count);
		return;
	}

	type = g.scan_type;
	if (mi_reclaim_debug_flags & DBG_GLOBAL) {
		if (type == SCAN_ANON)
			name = "SCAN_ANON";
		else if (type == SCAN_FILE)
			name = "SCAN_FILE";
		else
			name = "SCAN_NO";
		pr_info("mi_reclaim global: tune scan_type: %d (%s)\n", type, name);
	}
	if (!type) {
		stat_inc(ST_GLOBAL, &g.global_scan_no);
		return;
	}
	*scan_type = type;
	stat_inc(ST_GLOBAL, type == SCAN_ANON ? &g.global_scan_anon : &g.global_scan_file);
}

static void mi_throttle_direct_reclaim_bypass(void *data, bool *bypass)
{
	struct task_struct *p = current;

	if (!(g.enable_flags & MR_EFFICIENCY) || !(g.eff_flags & EF_SKIP_THROTTLE))
		return;
	if (file_pages() < g.throttle_file_thresh) {
		stat_inc(ST_SKIP_THROTTLE, &g.rescue_skip_low_file);
		return;
	}
	set_bit(TF_THROTTLE_SKIPPED, task_flags(p));
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: skip throttle: %s\n", p->group_leader->comm);
	stat_inc(ST_SKIP_THROTTLE, &g.rescue_total);
	trace_begin(false, "skip throttle");
	*bypass = true;
	trace_end(false);
}

static void mi_free_task(void *data, struct task_struct *p)
{
	int tgid;

	if (!p || p->group_leader != p)
		return;
	tgid = p->tgid;
	if (!pid_listed(tgid))
		return;
	remove_important_pid(tgid);
	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: removed exited tgid %d from important list\n", tgid);
}

/* Run the exit of a killed process at a higher priority to free its memory sooner. */
static void mi_proc_exit_handler(void *data, struct mm_struct *mm)
{
	struct task_struct *p = current;
	struct task_struct *leader = p->group_leader;
	int nice;

	if (!(g.enable_flags & MR_EFFICIENCY) || !(g.eff_flags & EF_PROC_EXIT))
		return;
	if (!(leader->flags & PF_EXITING)) {
		stat_inc(ST_PROC_EXIT, &g.exit_skip_non_exiting);
		return;
	}

	nice = task_nice(p);
	if (nice > g.proc_exit_nice) {
		if (strncmp(leader->comm, ".android.camera", 15)) {
			set_user_nice(p, g.proc_exit_nice);
		} else if (nice >= MIN_NICE + 1) {
			set_user_nice(p, MIN_NICE);
			stat_inc(ST_PROC_EXIT, &g.exit_camera_count);
		}
	}
	stat_inc(ST_PROC_EXIT, &g.exit_boost_count);
	if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
		pr_info("mi_reclaim efficiency: proc_exit: %s pid=%d nice %d->%d\n",
			leader->comm, p->pid, nice, task_nice(p));
}

static void mi_unreserve_highatomic_bypass(void *data, bool force, struct zone *zone,
					   bool *skip)
{
	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if ((g.eff_flags & EF_REFILL_POOL) && current == g.refill_task) {
		*skip = true;
		stat_inc(ST_WMARK_BOOST, &g.unreserve_skip_refill);
	}
	if ((g.eff_flags & EF_WMARK_BOOST) && test_bit(TF_WMARK_BOOSTED, task_flags(current))) {
		*skip = true;
		stat_inc(ST_WMARK_BOOST, &g.unreserve_skip_wmark);
	}
}

static void mi_drain_all_pages_bypass(void *data, gfp_t gfp_mask, unsigned int order,
				      unsigned long alloc_flags, int migratetype,
				      unsigned long did_some_progress, bool *bypass)
{
	if (!(g.enable_flags & MR_EFFICIENCY))
		return;
	if ((g.eff_flags & EF_REFILL_POOL) && current == g.refill_task) {
		*bypass = true;
		stat_inc(ST_WMARK_BOOST, &g.drain_skip_refill);
	}
	if ((g.eff_flags & EF_WMARK_BOOST) && test_bit(TF_WMARK_BOOSTED, task_flags(current))) {
		*bypass = true;
		stat_inc(ST_WMARK_BOOST, &g.drain_skip_wmark);
	}
}

/* A boosted allocation already reclaimed, so it does not wake kswapd. */
static void mi_customize_alloc_gfp(void *data, gfp_t *alloc_gfp, unsigned int order)
{
	if (!(g.enable_flags & MR_EFFICIENCY) || !(g.eff_flags & EF_WMARK_BOOST))
		return;
	if ((*alloc_gfp & __GFP_KSWAPD_RECLAIM) &&
	    test_bit(TF_WMARK_BOOSTED, task_flags(current))) {
		*alloc_gfp &= ~__GFP_KSWAPD_RECLAIM;
		stat_inc(ST_WMARK_BOOST, &g.gfp_customize);
	}
}

/* Protect the page cache: swap more when file pages run low. */
static void mi_tune_swappiness(void *data, int *swappiness)
{
	unsigned long file;

	if (!(g.enable_flags & MR_EFFICIENCY) || !(g.eff_flags & EF_BALANCE_FILE))
		return;
	file = file_pages();
	if (file < g.balance_file_warn) {
		*swappiness = 180;
		stat_inc(ST_WMARK_BOOST, &g.balance_file_warn_count);
	} else if ((current->flags & PF_KSWAPD) && file < g.balance_file_line) {
		*swappiness = g.balance_file_swappiness;
		stat_inc(ST_WMARK_BOOST, &g.balance_file_count);
	}
}

static int refill_worker_fn(void *data)
{
	struct cpumask mask;
	unsigned long flags, cap, min_cap = ULONG_MAX;
	int cpu, little = -1, ret;
	char buf[128], msg[128];

	cpumask_clear(&mask);
	if (refill_cpus && *refill_cpus) {
		if (!cpulist_parse(refill_cpus, &mask) && !cpumask_empty(&mask))
			goto set_affinity;
		pr_warn("mi_reclaim: invalid refill_cpus '%s', using auto-detect\n", refill_cpus);
	}

	/* Default to the online CPUs of the lowest capacity cluster. */
	for_each_online_cpu(cpu) {
		cap = arch_scale_cpu_capacity(cpu);
		if (cap < min_cap) {
			min_cap = cap;
			little = cpu;
		}
	}
	cpumask_copy(&mask, cpu_online_mask);
	if (little >= 0 && cpumask_intersects(cpu_online_mask, &cpu_topology[little].cluster_sibling))
		cpumask_and(&mask, cpu_online_mask, &cpu_topology[little].cluster_sibling);
	pr_info("mi_reclaim: refill worker CPUs: %*pbl\n", cpumask_pr_args(&mask));

set_affinity:
	ret = set_cpus_allowed_ptr(current, &mask);
	if (ret)
		pr_warn("mi_reclaim: failed to set refill worker CPU affinity: %d\n", ret);

	set_current_state(TASK_INTERRUPTIBLE);
	while (!kthread_should_stop()) {
		if (!g.refill_pending || !g.refill_enable) {
			schedule();
			set_current_state(TASK_INTERRUPTIBLE);
			continue;
		}
		__set_current_state(TASK_RUNNING);
		g.refill_count = 0;
		trace_begin(true, "refill");

		while (atomic_read(&g.refill.count) < g.refill_high) {
			ktime_t start = ktime_get();
			int batch, n = 0;

			for (batch = 0; batch < MR_REFILL_BATCH &&
			     atomic_read(&g.refill.count) < g.refill_high; batch++) {
				struct page *page = alloc_page(MR_REFILL_GFP);

				if (page) {
					pool_add_page(&g.refill, page);
					n++;
					if (mi_reclaim_stats_flags & ST_REFILL_POOL)
						atomic_inc(&g.refill_success);
					continue;
				}
				if (mi_reclaim_stats_flags & ST_REFILL_POOL)
					atomic_inc(&g.refill_fail);
				if (g.refill_alloc_fail_delay)
					msleep(g.refill_alloc_fail_delay);
			}
			if (n && (mi_reclaim_stats_flags & ST_REFILL_POOL)) {
				atomic64_add(ktime_ms_delta(ktime_get(), start), &g.refill_total_time);
				atomic64_inc(&g.refill_total_count);
			}
			g.refill_count += n;
			g.refill_history += n;
			if (!n)
				break;
		}

		snprintf(msg, sizeof(msg), "refill done: pool=%d refilled=%d",
			 atomic_read(&g.refill.count), g.refill_count);
		snprintf(buf, sizeof(buf), "B|%d|%s\n", current->tgid, msg);
		trace_always_write(buf);
		trace_end(true);
		trace_end(true);

		spin_lock_irqsave(&g.refill_lock, flags);
		g.refill_pending = false;
		spin_unlock_irqrestore(&g.refill_lock, flags);
		set_current_state(TASK_INTERRUPTIBLE);
	}
	__set_current_state(TASK_RUNNING);
	return 0;
}

#define PR(fmt, ...)	(len += scnprintf(buf + len, PAGE_SIZE - len, fmt, ##__VA_ARGS__))
#define V64(x)		((long long)atomic64_read(&(x)))
#define LINE22		"+----------------------+\n"
#define LINE27		"+---------------------------+\n"
#define LINE29		"+-----------------------------+\n"

static ssize_t info_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	u32 en = g.enable_flags, ef = g.eff_flags;
	u32 dbg = mi_reclaim_debug_flags, st = mi_reclaim_stats_flags;
	long long t, c;
	int len = 0;

	PR("refill_pool_enabled:%d refill_total:%d refill_remain:%d\n",
	   (en >> 1) & ef & 1, g.refill_high, atomic_read(&g.refill.count));
	PR("free_pool_enabled:%d free_total:%d free_remain:%d\n",
	   (en >> 1) & (ef >> 7) & 1, g.free_high, atomic_read(&g.free.count));
	PR("refill_pool_refill: %d  free_pool_refill: %d\n", g.refill_enable, g.free_refill);
	PR("enable_flags: 0x%x (bit0=global_reclaim, bit1=efficiency)\n", en);
	PR("efficiency_flags: 0x%x\n", ef);
	PR("  bit0 refill_pool:%d  bit1 skip_throttle:%d  bit2 file_scan:%d\n",
	   ef & 1, (ef >> 1) & 1, (ef >> 2) & 1);
	PR("  bit3 wmark_boost:%d  bit4 clean_page:%d  bit5 proc_exit:%d  bit6 balance_file:%d\n",
	   (ef >> 3) & 1, (ef >> 4) & 1, (ef >> 5) & 1, (ef >> 6) & 1);
	PR("  bit7 free_pool:%d\n", (ef >> 7) & 1);
	PR("debug_flags: 0x%x\n", dbg);
	PR("  bit0 global:%d  bit1 efficiency:%d  bit2 trace:%d  bit3 window_trace:%d (window_ms: %d)\n",
	   dbg & 1, (dbg >> 1) & 1, (dbg >> 2) & 1, (dbg >> 3) & 1,
	   g.window_ms > 0 ? g.window_ms : 1000);
	PR("stats_flags: 0x%x (bit0=refill_pool, bit1=skip_throttle, bit2=file_scan, bit3=wmark_boost, bit4=global, bit5=clean_page, bit6=important_proc, bit7=proc_exit, bit8=free_pool)\n",
	   st);
	PR("kasan: %s\n", kasan_enabled() ? "supported" : "not supported");

	if (st & ST_REFILL_POOL) {
		t = V64(g.refill_total_time);
		c = V64(g.refill_total_count);
		PR("\n" LINE27);
		PR("| [Refill Pool Statistics] |\n");
		PR(LINE27);
		PR("| refill_pool_enabled: %d\n", ef & 1);
		PR("| refill_enabled: %d\n", g.refill_enable);
		PR("| refill_pool_count: %d\n", atomic_read(&g.refill.count));
		PR("| refill_pool_high_mark: %d\n", g.refill_high);
		PR("| refill_pool_low_mark: %d\n", g.refill_low);
		PR("| refill_pool_min_high_mark: %d\n", g.refill_min_high);
		PR("| refill_pool_alloc_success: %lld\n", V64(g.refill_alloc_success));
		PR("| refill_pool_alloc_fail: %lld\n", V64(g.refill_alloc_fail));
		PR("| refill_pool_alloc_skip: %lld\n", V64(g.refill_alloc_skip));
		PR("| refill_wakeup_count: %d\n", atomic_read(&g.refill_wakeup));
		PR("| refill_success_count: %d\n", atomic_read(&g.refill_success));
		PR("| refill_fail_count: %d\n", atomic_read(&g.refill_fail));
		PR("| refill_count: %d\n", g.refill_count);
		PR("| refill_history: %d\n", g.refill_history);
		PR("| refill_total_time: %llu ms\n", t);
		PR("| refill_total_count: %llu\n", c);
		PR("| refill_avg_time: %llu ms\n", c ? (u64)t / (u64)c : 0);
		PR("| refill_alloc_fail_delay: %lu ms\n", g.refill_alloc_fail_delay);
		PR("| refill_prio_duration: %lu ms\n", g.refill_prio_duration);
		PR("| refill_prio_boost: %d\n", g.refill_prio_boost);
		PR(LINE22);
	}
	if (st & ST_FREE_POOL) {
		PR("\n" LINE22);
		PR("| [Free Pool Statistics]\n");
		PR(LINE22);
		PR("| free_pool_enabled: %d\n", (ef >> 7) & 1);
		PR("| refill_enabled: %d\n", g.free_refill);
		PR("| prep_new_page_available: %d\n", !!prep_new_page_fn);
		PR("| free_hook_registered: %d\n", free_hook_registered);
		PR("| free_pool_count: %d\n", atomic_read(&g.free.count));
		PR("| free_pool_high_mark: %d\n", g.free_high);
		PR("| free_pool_min_high_mark: %d\n", g.free_min_high);
		PR("| free_pool_capture_gap: %d (%lu MB)\n", g.free_capture_gap,
		   (unsigned long)g.free_capture_gap / MR_PAGES_PER_MB);
		PR("| shrink_capture_threshold: %d (%lu MB)\n", g.shrink_capture_threshold,
		   (unsigned long)g.shrink_capture_threshold / MR_PAGES_PER_MB);
		PR("| free_pool_reserve_mark: %d\n", g.free_reserve_mark);
		PR("| free_pool_alloc_success: %lld\n", V64(g.free_alloc_success));
		PR("| free_pool_alloc_fail: %lld\n", V64(g.free_alloc_fail));
		PR("| free_pool_free_captured: %lld\n", V64(g.free_captured));
		PR("| free_pool_reserve_skip: %lld\n", V64(g.free_reserve_skip));
		PR("| free_pool_display_link_alloc: %lld\n", V64(g.free_link_alloc));
		PR("| free_pool_display_link_fail: %lld\n", V64(g.free_link_fail));
		PR(LINE22);
	}
	if (st & ST_SKIP_THROTTLE) {
		PR("\n" LINE27);
		PR("| [Skip Throttle Statistics]|\n");
		PR(LINE27);
		PR("| skip_throttle_enabled: %d\n", (ef >> 1) & 1);
		PR("| rescue_total: %lld\n", V64(g.rescue_total));
		PR("| rescue_skip_low_file: %lld\n", V64(g.rescue_skip_low_file));
		PR("| kswapd_shrink_slab: %lld\n", V64(g.kswapd_shrink_slab));
		PR("| kthread_shrink_slab: %lld\n", V64(g.kthread_shrink_slab));
		PR(LINE27);
	}
	if (st & ST_FILE_SCAN) {
		PR("\n" LINE22);
		PR("| [File Scan Stats]    |\n");
		PR(LINE22);
		PR("| file_scan_enabled: %d\n", (ef >> 2) & 1);
		PR("| fg_file_scan_thresh: %d\n", g.fg_file_scan_thresh);
		PR("| throttle_file_thresh: %d\n", g.throttle_file_thresh);
		PR("| file_scan_count: %lld\n", V64(g.file_scan_count));
		PR("| skip_low_file: %lld\n", V64(g.skip_low_file));
		PR(LINE22);
	}
	if (st & ST_WMARK_BOOST) {
		PR("\n" LINE22);
		PR("| [Wmark Boost Stats]  |\n");
		PR(LINE22);
		PR("| wmark_boost_enabled: %d\n", (ef >> 3) & 1);
		PR("| boost_pages: %d\n", g.boost_pages);
		PR("| boost_native_pages: %d\n", g.boost_native_pages);
		PR("| file_threshold: %d\n", g.wmark_file_threshold);
		PR("| boost_count: %lld\n", V64(g.boost_count));
		PR("| boost_native: %lld\n", V64(g.boost_native));
		PR("| boost_background: %lld\n", V64(g.boost_background));
		PR("| boost_skip_once: %lld\n", V64(g.boost_skip_once));
		PR("| boost_set_once: %lld\n", V64(g.boost_set_once));
		PR("| boost_skip_reserves: %lld\n", V64(g.boost_skip_reserves));
		PR("| refill_boost_count: %lld\n", V64(g.refill_boost_count));
		PR("| refill_boost_skip_once: %lld\n", V64(g.refill_boost_skip_once));
		PR("| refill_boost_set_once: %lld\n", V64(g.refill_boost_set_once));
		PR("| gfp_customize: %lld\n", V64(g.gfp_customize));
		PR("| unreserve_skip_refill: %lld\n", V64(g.unreserve_skip_refill));
		PR("| unreserve_skip_wmark: %lld\n", V64(g.unreserve_skip_wmark));
		PR("| drain_skip_refill: %lld\n", V64(g.drain_skip_refill));
		PR("| drain_skip_wmark: %lld\n", V64(g.drain_skip_wmark));
		PR(LINE22);
		PR("\n" LINE22);
		PR("| [Balance File Stats] |\n");
		PR(LINE22);
		PR("| balance_file_enabled: %d\n", (ef >> 6) & 1);
		PR("| balance_file_swappiness: %d\n", g.balance_file_swappiness);
		PR("| balance_file_warn_mb: %lu\n", g.balance_file_warn / MR_PAGES_PER_MB);
		PR("| balance_file_line_mb: %lu\n", g.balance_file_line / MR_PAGES_PER_MB);
		PR("| balance_file_count: %lld\n", V64(g.balance_file_count));
		PR("| balance_file_warn_count: %lld\n", V64(g.balance_file_warn_count));
		PR(LINE22);
	}
	if (st & ST_GLOBAL) {
		PR("\n" LINE22);
		PR("| [Global Reclaim Stats]|\n");
		PR(LINE22);
		PR("| global_enabled: %d\n", en & 1);
		PR("| total_reclaim: %lu pages\n", g.total_reclaim);
		PR("| reclaim_times: %lu\n", g.reclaim_times);
		PR("| total_reclaim_time: %lu ms\n", g.total_reclaim_time);
		PR("| last_reclaim_time: %lu ms\n", g.last_reclaim_time);
		PR("| avg_reclaim_time: %lu ms\n",
		   g.reclaim_times ? g.total_reclaim_time / g.reclaim_times : 0);
		PR("| global_scan_file: %lld\n", V64(g.global_scan_file));
		PR("| global_scan_anon: %lld\n", V64(g.global_scan_anon));
		PR("| global_scan_no: %lld\n", V64(g.global_scan_no));
		PR("| global_scan_anon_and_file: %lld\n", V64(g.global_scan_anon_file));
		PR("| reclaim_task_skip: %lld\n", V64(g.reclaim_task_skip));
		PR(LINE22);
	}
	if (st & ST_CLEAN_PAGE) {
		PR("\n" LINE22);
		PR("| [Clean Page Stats]   |\n");
		PR(LINE22);
		PR("| clean_page_enabled: %d\n", (ef >> 4) & 1);
		PR("| set_reclaim: %lld\n", V64(g.clean_set_reclaim));
		PR("| skipped_anon: %lld\n", V64(g.clean_skipped_anon));
		PR("| skipped_large: %lld\n", V64(g.clean_skipped_large));
		PR("| skipped_existing: %lld\n", V64(g.clean_skipped_existing));
		PR("| skipped_not_reg: %lld\n", V64(g.clean_skipped_not_reg));
		PR(LINE22);
	}
	if (st & ST_PROC_EXIT) {
		PR("\n" LINE22);
		PR("| [Proc Exit Stats]   |\n");
		PR(LINE22);
		PR("| proc_exit_enabled: %d\n", (ef >> 5) & 1);
		PR("| proc_exit_nice: %d (camera: %d)\n", g.proc_exit_nice, MIN_NICE);
		PR("| skip_non_exiting: %lld\n", V64(g.exit_skip_non_exiting));
		PR("| boost_count: %lld\n", V64(g.exit_boost_count));
		PR("| camera_count: %lld\n", V64(g.exit_camera_count));
		PR(LINE22);
	}
	PR("\n");
	return len;
}

static void mi_reset_stats(void)
{
	atomic64_t *s64[] = {
		&g.refill_alloc_success, &g.refill_alloc_fail, &g.refill_alloc_skip,
		&g.free_alloc_success, &g.free_alloc_fail, &g.free_captured,
		&g.free_reserve_skip, &g.free_link_alloc, &g.free_link_fail,
		&g.rescue_total, &g.rescue_skip_low_file, &g.kswapd_shrink_slab,
		&g.kthread_shrink_slab, &g.boost_count, &g.boost_native,
		&g.boost_background, &g.boost_skip_once, &g.boost_set_once,
		&g.boost_skip_reserves, &g.refill_boost_count, &g.refill_boost_skip_once,
		&g.refill_boost_set_once, &g.gfp_customize, &g.unreserve_skip_refill,
		&g.unreserve_skip_wmark, &g.drain_skip_refill, &g.drain_skip_wmark,
		&g.refill_total_time, &g.refill_total_count, &g.file_scan_count,
		&g.skip_low_file, &g.global_scan_file, &g.global_scan_anon,
		&g.global_scan_no, &g.global_scan_anon_file, &g.exit_boost_count,
		&g.exit_camera_count, &g.exit_skip_non_exiting, &g.balance_file_count,
		&g.balance_file_warn_count, &g.clean_set_reclaim, &g.clean_skipped_anon,
		&g.clean_skipped_large, &g.clean_skipped_existing, &g.clean_skipped_not_reg,
	};
	struct mr_window *win[] = {
		&g.win_free, &g.win_shrink_folio, &g.win_free_to_pool,
		&g.win_shrink_folio_to_pool,
	};
	int i, j;

	for (i = 0; i < ARRAY_SIZE(s64); i++)
		atomic64_set(s64[i], 0);
	atomic_set(&g.refill_wakeup, 0);
	atomic_set(&g.refill_success, 0);
	atomic_set(&g.refill_fail, 0);
	g.window_ms = 1000;
	for (i = 0; i < ARRAY_SIZE(win); i++) {
		win[i]->start = ktime_get();
		atomic_set(&win[i]->count, 0);
	}
	for (i = 0; i < CALLER_NR; i++) {
		for (j = 0; j < KEY_NR; j++)
			atomic64_set(&g.key_stats[i][j], 0);
		for (j = 0; j < COARSE_NR; j++)
			atomic64_set(&g.coarse_stats[i][j], 0);
		for (j = 0; j < LINK_NR; j++)
			atomic64_set(&g.link_stats[i][j], 0);
		for (j = 0; j < BG_NR; j++)
			atomic64_set(&g.bg_stats[i][j], 0);
	}
	g.total_reclaim_time = 0;
	g.last_reclaim_time = 0;
	g.total_reclaim = 0;
	g.reclaim_times = 0;
}

static void prefill_pool(void)
{
	int want = g.refill_high - atomic_read(&g.refill.count);
	int n = 0;
	struct page *page;

	if (!g.refill_enable || want < 1)
		return;
	while (n < want && (page = alloc_page(MR_REFILL_GFP))) {
		pool_add_page(&g.refill, page);
		n++;
	}
	if (mi_reclaim_debug_flags)
		pr_info("mi_reclaim: prefilled %d pages, total %d\n", n,
			atomic_read(&g.refill.count));
}

/* Apply new enable or efficiency flags and update the pool refill switches. */
static void set_efficiency(u32 eff, bool from_enable, u32 enable)
{
	unsigned long flags;
	bool free_off;
	u32 old;

	spin_lock_irqsave(&g.flags_lock, flags);
	old = g.eff_flags;
	if (from_enable) {
		eff = 0;
		if (enable & MR_EFFICIENCY) {
			eff = kasan_enabled() ? 0x66 : 0x67;
			if (prep_new_page_fn)
				eff |= EF_FREE_POOL;
		}
		g.enable_flags = enable;
	} else {
		if (kasan_enabled())
			eff &= ~EF_REFILL_POOL;
		if (!prep_new_page_fn)
			eff &= ~EF_FREE_POOL;
	}
	g.eff_flags = eff;
	free_off = !(eff & EF_FREE_POOL) && (old & EF_FREE_POOL);
	spin_unlock_irqrestore(&g.flags_lock, flags);

	if ((old & EF_REFILL_POOL) && !(eff & EF_REFILL_POOL))
		g.refill_enable = false;
	if (free_off)
		g.free_refill = false;
	if (g.eff_flags & EF_REFILL_POOL)
		g.refill_enable = true;
	if (g.eff_flags & EF_FREE_POOL)
		g.free_refill = true;
}

static ssize_t info_store(struct kobject *kobj, struct kobj_attribute *attr,
			  const char *buf, size_t count)
{
	char cmd[32] = {};
	int val = 0;

	if (sscanf(buf, "%31s %i", cmd, &val) < 1)
		return -EINVAL;

	if (!strcmp(cmd, "enable")) {
		set_efficiency(0, true, val & (MR_GLOBAL | MR_EFFICIENCY));
	} else if (!strcmp(cmd, "efficiency") && sscanf(buf, "%*s %i", &val) == 1) {
		set_efficiency(val & 0xff, false, 0);
	} else if (!strcmp(cmd, "debug")) {
		mi_reclaim_debug_flags = val & 0xf;
	} else if (!strcmp(cmd, "stats")) {
		mi_reclaim_stats_flags = val & 0x1ff;
	} else if (!strcmp(cmd, "prefill")) {
		prefill_pool();
	} else if (!strcmp(cmd, "cleanup")) {
		g.refill_enable = false;
		g.free_refill = false;
	} else if (!strcmp(cmd, "watermark_boost") && val >= 1) {
		g.boost_pages = val;
	} else if (!strcmp(cmd, "wmark_boost_native_pages") && val >= 1) {
		g.boost_native_pages = val;
	} else if (!strcmp(cmd, "wmark_boost_file_threshold") && val >= 1) {
		g.wmark_file_threshold = val;
	} else if (!strcmp(cmd, "fg_file_scan_threshold")) {
		g.fg_file_scan_thresh = val;
	} else if (!strcmp(cmd, "throttle_file_threshold")) {
		g.throttle_file_thresh = val;
	} else if (!strcmp(cmd, "proc_exit_nice")) {
		g.proc_exit_nice = val;
	} else if (!strcmp(cmd, "balance_file_swappiness") && val >= 0) {
		g.balance_file_swappiness = val;
	} else if (!strcmp(cmd, "balance_file_warn_mb") && val >= 0) {
		g.balance_file_warn = (unsigned long)val * MR_PAGES_PER_MB;
	} else if (!strcmp(cmd, "balance_file_line_mb") && val >= 0) {
		g.balance_file_line = (unsigned long)val * MR_PAGES_PER_MB;
	} else if (!strcmp(cmd, "reset_stats")) {
		mi_reset_stats();
	} else if (!strcmp(cmd, "refill_pool_high_mark") && val >= 1) {
		g.refill_high = max(val, g.refill_min_high);
		g.refill_low = 80 * g.refill_high / 100;
	} else if (!strcmp(cmd, "refill_pool_low_mark") && val >= 1) {
		g.refill_low = val;
	} else if (!strcmp(cmd, "refill_pool_min_high_mark") && val >= 0) {
		g.refill_min_high = val;
		if (g.refill_high < val) {
			g.refill_high = val;
			g.refill_low = 80 * val / 100;
		}
	} else if (!strcmp(cmd, "free_pool_high_mark") && val >= 1) {
		g.free_high = max(val, g.free_min_high);
		g.free_reserve_mark = 40 * g.free_high / 100;
	} else if (!strcmp(cmd, "free_pool_min_high_mark") && val >= 0) {
		g.free_min_high = val;
		if (g.free_high < val)
			g.free_high = val;
		g.free_reserve_mark = 40 * g.free_high / 100;
	} else if (!strcmp(cmd, "free_pool_reserve_mark") && val >= 0) {
		g.free_reserve_mark = val;
	} else if (!strcmp(cmd, "free_pool_capture_gap_mb") && val >= 0) {
		g.free_capture_gap = val * MR_PAGES_PER_MB;
	} else if (!strcmp(cmd, "shrink_capture_threshold_mb") && val >= 0) {
		g.shrink_capture_threshold = val * MR_PAGES_PER_MB;
	} else if (!strcmp(cmd, "refill_alloc_fail_delay")) {
		g.refill_alloc_fail_delay = val;
	} else if (!strcmp(cmd, "refill_prio_duration")) {
		g.refill_prio_duration = val;
	} else if (!strcmp(cmd, "refill_prio_boost")) {
		g.refill_prio_boost = val != 0;
	} else if (!strcmp(cmd, "refill_enable")) {
		g.refill_enable = val != 0;
		g.free_refill = val != 0;
		if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: refill_enable set to %d\n", val);
	} else if (!strcmp(cmd, "refill_pool_refill_enable")) {
		g.refill_enable = val != 0;
		if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: refill_pool_refill_enable set to %d\n", val);
	} else if (!strcmp(cmd, "free_pool_refill_enable")) {
		g.free_refill = val != 0;
		if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: free_pool_refill_enable set to %d\n", val);
	} else if (!strcmp(cmd, "window_ms") && val >= 1) {
		g.window_ms = val;
		if (mi_reclaim_debug_flags & DBG_EFFICIENCY)
			pr_info("mi_reclaim efficiency: window_ms set to %d\n", val);
	} else {
		return -EINVAL;
	}
	return count;
}

static ssize_t event_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	return scnprintf(buf, PAGE_SIZE, "%lu\n", g.last_reclaimed);
}

/*
 * Reclaim the given number of MB (bits 2 and up, at most 1024) in 10 MB
 * steps. Bit 0 scans only file pages, bit 1 only anon pages.
 */
static ssize_t event_store(struct kobject *kobj, struct kobj_attribute *attr,
			   const char *buf, size_t count)
{
	unsigned long reclaimed = 0, r, target;
	const char *scan;
	char msg[50], tbuf[128];
	int val, mb, loops, i = 0;
	ktime_t start;
	s64 ms;

	if (kstrtoint(buf, 0, &val))
		return -EINVAL;
	if (!(g.enable_flags & MR_GLOBAL))
		return count;

	mutex_lock(&g.reclaim_lock);
	trace_begin(true, "greclaim_s");
	set_bit(TF_GLOBAL_RECLAIM, task_flags(current));
	scan = (val & 1) ? "file" : (val & 2) ? "anon" : "none";
	trace_end(true);
	g.scan_type = (val & 1) ? SCAN_FILE : (val & 2) ? SCAN_ANON : 0;
	mb = min(val & ~3, 1024);
	if (mi_reclaim_debug_flags & DBG_GLOBAL)
		pr_info("mi_reclaim global: reclaim start: free %lu cma %lu file %lu anon %lu scan %d\n",
			global_zone_page_state(NR_FREE_PAGES),
			global_zone_page_state(NR_FREE_CMA_PAGES), file_pages(),
			global_node_page_state(NR_INACTIVE_ANON) +
			global_node_page_state(NR_ACTIVE_ANON), g.scan_type);

	start = ktime_get();
	if ((val & ~3) >= 10) {
		loops = max(mb / 10, 1);
		target = ((unsigned long)mb << 20) >> PAGE_SHIFT;
		do {
			r = try_to_free_mem_cgroup_pages(NULL, 10 * MR_PAGES_PER_MB, GFP_KERNEL,
							 MEMCG_RECLAIM_MAY_SWAP, NULL);
			reclaimed += r;
			if (r < 640 || reclaimed > target)
				break;
		} while (++i != loops);
	}
	ms = ktime_ms_delta(ktime_get(), start);

	snprintf(msg, sizeof(msg), "real reclaimed %lu time %lld ms scan:%s", reclaimed, ms, scan);
	snprintf(tbuf, sizeof(tbuf), "B|%d|%s\n", current->tgid, msg);
	trace_always_write(tbuf);
	if (mi_reclaim_debug_flags & DBG_GLOBAL)
		pr_info("mi_reclaim global: reclaim done: time %lld ms loops %d reclaimed %lu pages\n",
			ms, i, reclaimed);
	g.last_reclaimed = reclaimed;
	if (mi_reclaim_stats_flags & ST_GLOBAL) {
		g.total_reclaim += reclaimed;
		g.reclaim_times++;
		g.total_reclaim_time += ms;
		g.last_reclaim_time = ms;
	}
	trace_end(true);
	g.scan_type = 0;
	clear_bit(TF_GLOBAL_RECLAIM, task_flags(current));
	mutex_unlock(&g.reclaim_lock);
	return count;
}

static ssize_t pid_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	unsigned long flags;
	int len = 0, i;

	spin_lock_irqsave(&g.pid_lock, flags);
	PR("important_pid_count: %d\n", g.pid_count);
	PR("important_pids: ");
	for (i = 0; i < g.pid_count; i++)
		PR("%d ", g.pids[i]);
	spin_unlock_irqrestore(&g.pid_lock, flags);
	PR("\n");
	return len;
}

static ssize_t pid_store(struct kobject *kobj, struct kobj_attribute *attr,
			 const char *buf, size_t count)
{
	char arg[32] = {};
	unsigned long flags;
	int pid, ret;

	if (sscanf(buf, "%31s", arg) < 1)
		return -EINVAL;

	if (!strcmp(arg, "clear")) {
		spin_lock_irqsave(&g.pid_lock, flags);
		g.pid_count = 0;
		spin_unlock_irqrestore(&g.pid_lock, flags);
		if (mi_reclaim_debug_flags)
			pr_info("mi_reclaim: cleared important pid list\n");
		return count;
	}

	if (arg[0] == '-') {
		if (kstrtoint(arg + 1, 10, &pid))
			return -EINVAL;
		ret = remove_important_pid(pid);
	} else {
		if (kstrtoint(arg[0] == '+' ? arg + 1 : arg, 10, &pid))
			return -EINVAL;
		ret = add_important_pid(pid);
	}
	return ret ? ret : count;
}

static const char * const usage_text[] = {
	"mi_reclaim - Memory Reclaim Optimization Module\n",
	"================================================\n\n",
	"[Sysfs Nodes]\n",
	"  info  - Show statistics and configuration\n",
	"  event - Trigger global reclaim\n",
	"  pid   - Manage important process list\n",
	"  usage - Show this help message\n\n",
	"[info Node Commands]\n",
	"  echo \"enable <flags>\" > info\n",
	"    flags: 0x1=global_reclaim, 0x2=efficiency\n",
	"    example: echo \"enable 3\" > info\n\n",
	"  echo \"efficiency <flags>\" > info\n",
	"    flags: 0x001=refill_pool, 0x002=skip_throttle, 0x004=file_scan\n",
	"           0x008=wmark_boost, 0x010=clean_page, 0x020=proc_exit\n",
	"           0x040=balance_file, 0x080=free_pool\n",
	"    example: echo \"efficiency 0xff\" > info\n\n",
	"  echo \"debug <flags>\" > info\n",
	"    flags: 0x1=global, 0x2=efficiency, 0x4=trace\n\n",
	"  echo \"stats <flags>\" > info\n",
	"    flags: 0x001=refill_pool, 0x002=skip_throttle, 0x004=file_scan\n",
	"           0x008=wmark_boost, 0x010=global, 0x020=clean_page\n",
	"           0x040=important_proc, 0x080=proc_exit, 0x100=free_pool\n\n",
	"  echo \"reset_stats\" > info\n",
	"    Reset all statistics counters\n\n",
	"  echo \"prefill\" > info\n",
	"    Prefill memory pool to high mark\n\n",
	"  echo \"cleanup\" > info\n",
	"    Free all pages in memory pool\n\n",
	"  echo \"watermark_boost <pages>\" > info\n",
	"    Set watermark boost pages\n\n",
	"  echo \"wmark_boost_native_pages <pages>\" > info\n",
	"    Set native process watermark boost pages (default 2560=10MB)\n\n",
	"  echo \"wmark_boost_file_threshold <pages>\" > info\n",
	"    Set file pages threshold for watermark boost (default 10% of total memory)\n\n",
	"  echo \"fg_file_scan_threshold <pages>\" > info\n",
	"    Set file pages threshold for file-only scan\n\n",
	"  echo \"throttle_file_threshold <pages>\" > info\n",
	"    Set file pages threshold for throttle bypass\n\n",
	"[Refill Pool Commands]\n",
	"  echo \"refill_pool_high_mark <pages>\" > info\n",
	"    Set refill pool high water mark (low_mark auto set to 80%)\n\n",
	"  echo \"refill_pool_low_mark <pages>\" > info\n",
	"    Set refill pool low water mark\n\n",
	"  echo \"refill_pool_min_high_mark <pages>\" > info\n",
	"    Set minimum refill pool high mark floor (default: 15MB for <8GB, 60MB for >=8GB)\n",
	"    high_mark will be clamped to this minimum\n\n",
	"[Free Pool Commands]\n",
	"  echo \"free_pool_refill_enable <0|1>\" > info\n",
	"    Enable/disable free pool refill (0=off, 1=on)\n\n",
	"  echo \"free_pool_high_mark <pages>\" > info\n",
	"    Set free pool high water mark (default: 4/1000 of total memory)\n",
	"    Minimum: 15MB for <8GB, 80MB for >=8GB\n\n",
	"  echo \"free_pool_min_high_mark <pages>\" > info\n",
	"    Set minimum free pool high mark floor\n",
	"    high_mark will be clamped to this minimum\n\n",
	"  echo \"free_pool_capture_gap_mb <MB>\" > info\n",
	"    Set gap above min_mark for free pool capture (default: 15MB)\n",
	"    Pages freed when system free (minus highatomic) > min_mark + gap\n\n",
	"  echo \"free_pool_reserve_mark <pages>\" > info\n",
	"    Set reserved pages for display_link_task\n\n",
	"  echo \"refill_alloc_fail_delay <ms>\" > info\n",
	"    Set delay after alloc failure (default 15ms)\n\n",
	"  echo \"refill_prio_duration <ms>\" > info\n",
	"    Set priority duration for refill worker (default 100ms)\n\n",
	"  echo \"refill_prio_boost <0|1>\" > info\n",
	"    Enable/disable priority boost for refill worker (default 1)\n\n",
	"  echo \"refill_enable <0|1>\" > info\n",
	"    Enable/disable both pools refill (0=off, 1=on)\n",
	"    When disabled, pools stop background refill but alloc still works\n\n",
	"  echo \"refill_pool_refill_enable <0|1>\" > info\n",
	"    Enable/disable refill pool refill only (0=off, 1=on)\n\n",
	"[Clean Page Commands]\n",
	"  Note: Enable via efficiency flags (bit4=0x10)\n",
	"  Set reclaim flag in writeback path for faster reclaim\n\n",
	"[Proc Exit Commands]\n",
	"  Note: Enable via efficiency flags (bit5=0x20)\n",
	"  Boost nice for exiting processes to speed up memory release\n",
	"  Camera process (.android.camera) gets nice -20\n",
	"  Non-camera process: normalize nice > 0 to 0\n\n",
	"  echo \"proc_exit_nice <value>\" > info\n",
	"    Set nice value for non-camera exiting processes (default 0)\n",
	"    example: echo \"proc_exit_nice -5\" > info\n\n",
	"[event Node Commands]\n",
	"  echo \"<reclaim_mb>\" > event\n",
	"    Trigger global reclaim for specified MB\n",
	"    example: echo \"100\" > event\n\n",
	"  Special values (low 4 bits):\n",
	"    0x1=RECLAIM_FILE, 0x2=RECLAIM_ANON\n",
	"    example: echo \"257\" > event  (100MB + FILE flag)\n\n",
	"[pid Node Commands]\n",
	"  echo \"+<pid>\" > pid    - Add pid to important list\n",
	"  echo \"-<pid>\" > pid    - Remove pid from list\n",
	"  echo \"<pid>\" > pid     - Add pid (default)\n",
	"  echo \"clear\" > pid     - Clear all pids\n",
	"    example: echo \"+1234\" > pid\n\n",
	"[Examples]\n",
	"  cat /sys/kernel/mi_reclaim/info     # View stats\n",
	"  cat /sys/kernel/mi_reclaim/usage    # View this help\n",
	"  echo \"enable 3\" > /sys/kernel/mi_reclaim/info\n",
	"  echo \"100\" > /sys/kernel/mi_reclaim/event\n",
};

static ssize_t usage_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int len = 0, i;

	for (i = 0; i < ARRAY_SIZE(usage_text); i++)
		PR("%s", usage_text[i]);
	return len;
}

static ssize_t proc_stats_show(struct kobject *kobj, struct kobj_attribute *attr, char *buf)
{
	int len = 0, c, i;
	long long sum;

	if (!(mi_reclaim_stats_flags & ST_IMPORTANT))
		return 0;

	PR(LINE29 "| [Key Task Stats]           |\n" LINE29);
	for (c = 0; c < CALLER_NR; c++) {
		atomic64_t *s = g.key_stats[c];

		for (sum = 0, i = 0; i < KEY_NR; i++)
			sum += V64(s[i]);
		PR("[%s] total: %lld\n", caller_names[c], sum);
		PR("  in_intr   : %lld\n", V64(s[KEY_IN_INTR]));
		PR("  qos       : %lld\n", V64(s[KEY_QOS]));
		PR("  vip       : %lld\n", V64(s[KEY_VIP]));
		PR("  rt        : %lld\n", V64(s[KEY_RT]));
		PR("  exiting   : %lld\n", V64(s[KEY_EXITING]));
		PR("  kthread   : %lld\n", V64(s[KEY_KTHREAD]));
		PR("  not_key   : %lld\n", V64(s[KEY_NOT_KEY]));
	}
	PR(LINE29 LINE29 "| [Coarse Task Stats]        |\n" LINE29);
	for (c = 0; c < CALLER_NR; c++) {
		atomic64_t *s = g.coarse_stats[c];

		PR("[%s] total: %lld\n", caller_names[c],
		   V64(s[COARSE_FG]) + V64(s[COARSE_IN_INTR]) + V64(s[COARSE_NOT]));
		PR("  fg        : %lld\n", V64(s[COARSE_FG]));
		PR("  in_intr   : %lld\n", V64(s[COARSE_IN_INTR]));
		PR("  not_coarse: %lld\n", V64(s[COARSE_NOT]));
	}
	PR(LINE29 LINE29 "| [Display Link Stats]       |\n" LINE29);
	for (c = 0; c < CALLER_NR; c++) {
		atomic64_t *s = g.link_stats[c];

		PR("[%s] total: %lld\n", caller_names[c], V64(s[LINK_YES]) + V64(s[LINK_NOT]));
		PR("  display_link : %lld\n", V64(s[LINK_YES]));
		PR("  not_link     : %lld\n", V64(s[LINK_NOT]));
	}
	PR(LINE29 LINE29 "| [Background Proc Stats]     |\n" LINE29);
	for (c = 0; c < CALLER_NR; c++) {
		atomic64_t *s = g.bg_stats[c];

		for (sum = 0, i = BG_ADJ_250; i <= BG_NATIVE; i++)
			sum += V64(s[i]);
		PR("[%s] total: %lld\n", caller_names[c], sum + V64(s[BG_NOT_BG]));
		PR("  [ADJ distribution]\n");
		PR("  adj>=200    : %lld\n", V64(s[BG_ADJ_250]));
		PR("  adj100~199  : %lld\n", V64(s[BG_ADJ_100]));
		PR("  adj0~99     : %lld\n", V64(s[BG_ADJ_0]));
		PR("  adj-700~-1  : %lld\n", V64(s[BG_ADJ_M700]));
		PR("  adj-800~-701: %lld\n", V64(s[BG_ADJ_M800]));
		PR("  adj-900~-801: %lld\n", V64(s[BG_ADJ_M900]));
		PR("  adj<-900    : %lld\n", V64(s[BG_ADJ_LOW]));
		PR("  [Prio tier]\n");
		PR("  native_cnt   : %lld\n", V64(s[BG_NATIVE]));
		PR("  prio>120    : %lld\n", V64(s[BG_PRIO_GT120]));
		PR("  prio==120   : %lld\n", V64(s[BG_PRIO_120]));
		PR("  prio111~119 : %lld\n", V64(s[BG_PRIO_111]));
		PR("  prio<=110   : %lld\n", V64(s[BG_PRIO_LE110]));
		PR("  not_bg      : %lld\n", V64(s[BG_NOT_BG]));
	}
	PR(LINE29);
	return len;
}

static struct kobj_attribute kobj_attr_info = __ATTR(info, 0660, info_show, info_store);
static struct kobj_attribute kobj_attr_event = __ATTR(event, 0660, event_show, event_store);
static struct kobj_attribute kobj_attr_pid = __ATTR(pid, 0660, pid_show, pid_store);
static struct kobj_attribute kobj_attr_usage = __ATTR_RO(usage);
static struct kobj_attribute kobj_attr_proc_stats = __ATTR_RO(proc_stats);

static struct attribute *mi_reclaim_attrs[] = {
	&kobj_attr_info.attr,
	&kobj_attr_event.attr,
	&kobj_attr_pid.attr,
	&kobj_attr_usage.attr,
	&kobj_attr_proc_stats.attr,
	NULL,
};

static const struct attribute_group mi_reclaim_attr_group = {
	.attrs = mi_reclaim_attrs,
};

static void mi_reclaim_defaults(void)
{
	unsigned long ram = totalram_pages();
	bool large = (ram & ~((SZ_2G >> PAGE_SHIFT) - 1)) >= (SZ_4G + SZ_2G) >> PAGE_SHIFT;
	int ram_share = ram / 2 / 125;

	spin_lock_init(&g.refill.lock);
	INIT_LIST_HEAD(&g.refill.pages);
	g.refill_min_high = large ? 60 * MR_PAGES_PER_MB : 15 * MR_PAGES_PER_MB;
	g.refill_high = max(g.refill_min_high, ram_share);
	g.refill_low = 80 * g.refill_high / 100;

	spin_lock_init(&g.free.lock);
	INIT_LIST_HEAD(&g.free.pages);
	g.free_min_high = large ? 80 * MR_PAGES_PER_MB : 15 * MR_PAGES_PER_MB;
	g.free_high = max(g.free_min_high, ram_share);
	g.free_capture_gap = 15 * MR_PAGES_PER_MB;
	g.shrink_capture_threshold = 5 * MR_PAGES_PER_MB;
	g.free_reserve_mark = 40 * g.free_high / 100;

	spin_lock_init(&g.refill_lock);
	g.refill_prio_duration = 100;
	g.refill_alloc_fail_delay = 15;
	g.boost_pages = 100 * MR_PAGES_PER_MB;
	g.boost_native_pages = 10 * MR_PAGES_PER_MB;
	g.wmark_file_threshold = 7 * ram / 100;
	g.throttle_file_thresh = 50 * MR_PAGES_PER_MB;
	g.balance_file_swappiness = 160;
	g.balance_file_warn = 600 * MR_PAGES_PER_MB;
	g.balance_file_line = 800 * MR_PAGES_PER_MB;

	spin_lock_init(&g.pid_lock);
	spin_lock_init(&g.flags_lock);
	mutex_init(&g.reclaim_lock);
}

static int __init mi_reclaim_init(void)
{
	struct kprobe kp = { .symbol_name = "prep_new_page" };
	unsigned long flags;
	u32 eff;
	int ret;

	mi_reclaim_defaults();

	g.kobj = kobject_create_and_add("mi_reclaim", kernel_kobj);
	if (!g.kobj)
		return -ENOMEM;
	ret = sysfs_create_group(g.kobj, &mi_reclaim_attr_group);
	if (ret)
		goto err_kobj;

	g.refill_task = kthread_create(refill_worker_fn, NULL, "umms_refill");
	if (IS_ERR(g.refill_task)) {
		pr_err("mi_reclaim: failed to create refill worker\n");
		ret = PTR_ERR(g.refill_task);
		goto err_kobj;
	}
	wake_up_process(g.refill_task);

	ret = register_trace_android_vh_alloc_pages_reclaim_bypass(mi_alloc_pages_reclaim_bypass, NULL);
	if (ret)
		goto err_thread;

	/* The free pool hands out pages without the allocator, so it needs prep_new_page. */
	if (!register_kprobe(&kp)) {
		prep_new_page_fn = (prep_new_page_t)kp.addr;
		unregister_kprobe(&kp);
	}
	if (prep_new_page_fn) {
		ret = register_trace_android_vh_free_unref_page_bypass(mi_free_page_to_pool, NULL);
		if (ret)
			goto err_alloc;
		ret = register_trace_android_vh_free_folio_bypass(mi_free_folio_to_pool, NULL);
		if (ret)
			goto err_free_page;
		free_hook_registered = true;
	}

	ret = register_trace_android_vh_get_page_wmark(mi_get_page_wmark_handler, NULL);
	if (ret)
		goto err_free_folio;
	ret = register_trace_android_vh_alloc_pages_slowpath_start(mi_alloc_pages_slowpath_start, NULL);
	if (ret)
		goto err_wmark;
	ret = register_trace_android_vh_direct_reclaim_end(mi_direct_reclaim_end, NULL);
	if (ret)
		goto err_slow_start;
	ret = register_trace_android_vh_shrink_slab_bypass(mi_shrink_slab_bypass, NULL);
	if (ret)
		goto err_reclaim_end;
	ret = register_trace_android_vh_tune_scan_type(mi_tune_scan_type, NULL);
	if (ret)
		goto err_slab;
	ret = register_trace_android_vh_throttle_direct_reclaim_bypass(mi_throttle_direct_reclaim_bypass, NULL);
	if (ret)
		goto err_scan;
	ret = register_trace_android_vh_free_task(mi_free_task, NULL);
	if (ret)
		goto err_throttle;
	ret = register_trace_android_vh_mmput(mi_proc_exit_handler, NULL);
	if (ret)
		goto err_free_task;
	ret = register_trace_android_vh_unreserve_highatomic_bypass(mi_unreserve_highatomic_bypass, NULL);
	if (ret)
		goto err_mmput;
	ret = register_trace_android_vh_drain_all_pages_bypass(mi_drain_all_pages_bypass, NULL);
	if (ret)
		goto err_unreserve;
	ret = register_trace_android_vh_customize_alloc_gfp(mi_customize_alloc_gfp, NULL);
	if (ret)
		goto err_drain;
	ret = register_trace_android_vh_alloc_pages_slowpath_end(mi_alloc_pages_slowpath_end, NULL);
	if (ret)
		goto err_gfp;
	ret = register_trace_android_vh_tune_swappiness(mi_tune_swappiness, NULL);
	if (ret)
		goto err_slow_end;

	if (kasan_enabled()) {
		g.enable_flags = 0;
		eff = 0x66;
		pr_info("mi_reclaim: refill pool disabled (KASAN enabled)\n");
	} else {
		g.enable_flags = MR_GLOBAL | MR_EFFICIENCY;
		eff = 0x67;
		pr_info("mi_reclaim: refill pool enabled (KASAN not active)\n");
	}
	if (prep_new_page_fn) {
		eff |= EF_FREE_POOL;
		pr_info("mi_reclaim: free pool enabled (prep_new_page available)\n");
	} else {
		pr_info("mi_reclaim: free pool disabled (prep_new_page unavailable)\n");
	}
	/* The pools stay idle until refill is enabled through sysfs. */
	spin_lock_irqsave(&g.flags_lock, flags);
	g.eff_flags = eff;
	spin_unlock_irqrestore(&g.flags_lock, flags);
	g.refill_prio_boost = true;
	pr_info("  enable_flags: 0x%x, efficiency_flags: 0x%x, refill_prio_boost: %d\n",
		g.enable_flags, g.eff_flags, g.refill_prio_boost);
	return 0;

err_slow_end:
	unregister_trace_android_vh_alloc_pages_slowpath_end(mi_alloc_pages_slowpath_end, NULL);
err_gfp:
	unregister_trace_android_vh_customize_alloc_gfp(mi_customize_alloc_gfp, NULL);
err_drain:
	unregister_trace_android_vh_drain_all_pages_bypass(mi_drain_all_pages_bypass, NULL);
err_unreserve:
	unregister_trace_android_vh_unreserve_highatomic_bypass(mi_unreserve_highatomic_bypass, NULL);
err_mmput:
	unregister_trace_android_vh_mmput(mi_proc_exit_handler, NULL);
err_free_task:
	unregister_trace_android_vh_free_task(mi_free_task, NULL);
err_throttle:
	unregister_trace_android_vh_throttle_direct_reclaim_bypass(mi_throttle_direct_reclaim_bypass, NULL);
err_scan:
	unregister_trace_android_vh_tune_scan_type(mi_tune_scan_type, NULL);
err_slab:
	unregister_trace_android_vh_shrink_slab_bypass(mi_shrink_slab_bypass, NULL);
err_reclaim_end:
	unregister_trace_android_vh_direct_reclaim_end(mi_direct_reclaim_end, NULL);
err_slow_start:
	unregister_trace_android_vh_alloc_pages_slowpath_start(mi_alloc_pages_slowpath_start, NULL);
err_wmark:
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_handler, NULL);
err_free_folio:
	if (free_hook_registered)
		unregister_trace_android_vh_free_folio_bypass(mi_free_folio_to_pool, NULL);
err_free_page:
	if (prep_new_page_fn)
		unregister_trace_android_vh_free_unref_page_bypass(mi_free_page_to_pool, NULL);
err_alloc:
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_alloc_pages_reclaim_bypass, NULL);
err_thread:
	kthread_stop(g.refill_task);
err_kobj:
	kobject_put(g.kobj);
	return ret;
}

static void __exit mi_reclaim_exit(void)
{
	unregister_trace_android_vh_tune_swappiness(mi_tune_swappiness, NULL);
	unregister_trace_android_vh_alloc_pages_slowpath_end(mi_alloc_pages_slowpath_end, NULL);
	unregister_trace_android_vh_customize_alloc_gfp(mi_customize_alloc_gfp, NULL);
	unregister_trace_android_vh_drain_all_pages_bypass(mi_drain_all_pages_bypass, NULL);
	unregister_trace_android_vh_unreserve_highatomic_bypass(mi_unreserve_highatomic_bypass, NULL);
	unregister_trace_android_vh_mmput(mi_proc_exit_handler, NULL);
	unregister_trace_android_vh_free_task(mi_free_task, NULL);
	unregister_trace_android_vh_throttle_direct_reclaim_bypass(mi_throttle_direct_reclaim_bypass, NULL);
	unregister_trace_android_vh_tune_scan_type(mi_tune_scan_type, NULL);
	unregister_trace_android_vh_shrink_slab_bypass(mi_shrink_slab_bypass, NULL);
	unregister_trace_android_vh_direct_reclaim_end(mi_direct_reclaim_end, NULL);
	unregister_trace_android_vh_alloc_pages_slowpath_start(mi_alloc_pages_slowpath_start, NULL);
	unregister_trace_android_vh_get_page_wmark(mi_get_page_wmark_handler, NULL);
	if (free_hook_registered) {
		unregister_trace_android_vh_free_folio_bypass(mi_free_folio_to_pool, NULL);
		unregister_trace_android_vh_free_unref_page_bypass(mi_free_page_to_pool, NULL);
	}
	unregister_trace_android_vh_alloc_pages_reclaim_bypass(mi_alloc_pages_reclaim_bypass, NULL);
	kthread_stop(g.refill_task);
	g.refill_enable = false;
	g.free_refill = false;
	kobject_put(g.kobj);
	pr_info("mi_reclaim: unloaded\n");
}

module_init(mi_reclaim_init);
module_exit(mi_reclaim_exit);
MODULE_DESCRIPTION("Memory reclaim optimization module");
MODULE_LICENSE("GPL");
