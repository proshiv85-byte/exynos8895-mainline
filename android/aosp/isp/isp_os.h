/* SPDX-License-Identifier: GPL-2.0 */
/* the operating system Samsung's libraries see */
#pragma once

static struct mm_struct *kmm;	/* init_mm, not exported */
static struct page **pages;
static unsigned int npages, mapped;
static bool started;
static void __iomem *regs[7];
static const u32 reg_base[7] = {	/* get_reg_addr ids 0..6 */
	0x13030000,	/* 3AA_0 = 3AAW (ISPLP) */
	0x13130000,	/* 3AA_1 = 3AA (ISPHQ) */
	0x13040000,	/* ISP_0 = ISPLP */
	0x13140000,	/* ISP_1 = ISPHQ */
	0x12c40000,	/* TPU_0 */
	0x12c90000,	/* TPU_1 */
	0x12f00000,	/* DCP */
};

/* ---- OS callbacks ------------------------------------------------------ */

static DEFINE_SPINLOCK(svc_slock);

static int os_log_console(char *str)
{
	if (verbose) pr_info("isp-m2m: [LIB] %s", str);
	return 0;
}

static int os_log_write(const char *fmt, ...)
{
	static char buf[512];
	va_list args;

	va_start(args, fmt);
	vscnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	if (verbose) pr_info("isp-m2m: [LIB] %s", buf);
	return 0;
}

static void *os_alloc(u32 size)
{
	void *p = kvzalloc(size, GFP_KERNEL);

	return p;
}

static void os_free(void *p)
{
	kvfree(p);
}

/* the library does not expect assert to return: park the thread */
static void os_assert(void)
{
	pr_err("isp-m2m: library assert from %pS\n", __builtin_return_address(0));
	dump_stack();
	if (in_atomic() || irqs_disabled())
		BUG();
	for (;;)
		msleep(1000);
}

static int os_sema_init(void **s, int count)
{
	if (!*s)
		*s = kzalloc(sizeof(struct semaphore), GFP_KERNEL);
	sema_init(*s, count);
	return 0;
}

static int os_sema_finish(void *s) { kfree(s); return 0; }
static int os_sema_up(void *s) { up(s); return 0; }
static int os_sema_down(void *s) { down(s); return 0; }

static int os_mutex_init(void **m)
{
	if (!*m)
		*m = kzalloc(sizeof(struct mutex), GFP_KERNEL);
	mutex_init(*m);
	return 0;
}

static int os_mutex_finish(void *m) { kfree(m); return 0; }
static int os_mutex_lock(void *m) { mutex_lock(m); return 0; }
static bool os_mutex_trylock(void *m) { return mutex_trylock(m); }
static int os_mutex_unlock(void *m) { mutex_unlock(m); return 0; }

static ulong os_svc_lock(void)
{
	ulong flags;

	spin_lock_irqsave(&svc_slock, flags);
	return flags;
}

static void os_svc_unlock(ulong flags)
{
	spin_unlock_irqrestore(&svc_slock, flags);
}

static u32 os_random(void) { return get_random_u32(); }

static int os_get_usec(u64 *t)
{
	*t = div_u64(local_clock(), NSEC_PER_USEC);
	return 0;
}

static void os_sleep(u32 ms) { msleep(ms); }

static int os_spin_init(void **l)
{
	if (!*l)
		*l = kzalloc(sizeof(spinlock_t), GFP_KERNEL);
	spin_lock_init((spinlock_t *)*l);
	return 0;
}

static int os_spin_finish(void *l) { kfree(l); return 0; }
static int os_spin_lock(void *l) { spin_lock(l); return 0; }
static int os_spin_unlock(void *l) { spin_unlock(l); return 0; }
static int os_spin_lock_irq(void *l) { spin_lock_irq(l); return 0; }
static int os_spin_unlock_irq(void *l) { spin_unlock_irq(l); return 0; }

static ulong os_spin_lock_irqsave(void *l)
{
	ulong flags;

	spin_lock_irqsave((spinlock_t *)l, flags);
	return flags;
}

static int os_spin_unlock_irqrestore(void *l, ulong flags)
{
	spin_unlock_irqrestore((spinlock_t *)l, flags);
	return 0;
}

static ulong os_get_reg_addr(u32 id)
{
	ulong r = id < ARRAY_SIZE(regs) ? (ulong)regs[id] : 0;

	pr_info("isp-m2m: get_reg_addr(%u) -> %lx\n", id, r);
	return r;
}

static bool os_in_interrupt(void) { return in_interrupt(); }


/* one of the hardware blocks the library drives; passed to it as "hw" */
struct hw {
	const char *name;
	atomic_t cl, fs, fe, dma_a, dma_b, err;
};
static struct hw hw_3aa = { .name = "3aa" }, hw_isp = { .name = "isp" };
static DECLARE_WAIT_QUEUE_HEAD(hw_wait);
static struct platform_device *pdev;

/* library calls use NEON: give the thread a kernel-mode NEON section */
#define LIB(expr)							\
({									\
	struct user_fpsimd_state __fp __aligned(16);			\
	long __r;							\
	kernel_neon_begin(&__fp);					\
	__r = (long)(expr);						\
	kernel_neon_end(&__fp);						\
	__r;								\
})

/* DMA memory of the library: a pool in one coherent buffer */
#define TAAISP_SIZE	SZ_8M
static void *taaisp_kva;
static dma_addr_t taaisp_dva;
static struct gen_pool *taaisp_pool;

struct taaisp_buf { struct list_head list; ulong kva; u32 size; };
static LIST_HEAD(taaisp_bufs);
static DEFINE_SPINLOCK(taaisp_lock);

static void *os_dma_alloc(u32 size)
{
	struct taaisp_buf *b = kzalloc(sizeof(*b), GFP_ATOMIC);
	ulong flags;

	if (!b)
		return NULL;
	b->size = size;
	b->kva = gen_pool_alloc(taaisp_pool, size);
	if (!b->kva) {
		pr_err("isp-m2m: DMA pool full: %u bytes wanted, %zu of %zu free\n", size,
		       gen_pool_avail(taaisp_pool), gen_pool_size(taaisp_pool));
		kfree(b);
		return NULL;
	}
	memset((void *)b->kva, 0, size);
	spin_lock_irqsave(&taaisp_lock, flags);
	list_add(&b->list, &taaisp_bufs);
	spin_unlock_irqrestore(&taaisp_lock, flags);
	return (void *)b->kva;
}

static void os_dma_free(void *p)
{
	struct taaisp_buf *b, *found = NULL;
	ulong flags;

	spin_lock_irqsave(&taaisp_lock, flags);
	list_for_each_entry(b, &taaisp_bufs, list)
		if (b->kva == (ulong)p) {
			list_del(&b->list);
			found = b;
			break;
		}
	spin_unlock_irqrestore(&taaisp_lock, flags);
	if (found) {
		gen_pool_free(taaisp_pool, found->kva, found->size);
		kfree(found);
	}
}

static int os_kva_to_dva(ulong kva, u32 *dva)
{
	ulong off = kva - (ulong)taaisp_kva;

	if (off >= TAAISP_SIZE) {
		pr_err("isp-m2m: kva_to_dva(%lx): not DMA memory, from %pS\n", kva,
		       __builtin_return_address(0));
		*dva = 0;
		return 0;
	}
	*dva = taaisp_dva + off;
	return 0;
}

static int os_dva_to_kva(u32 dva, ulong *kva)
{
	u32 off = dva - (u32)taaisp_dva;

	if (off >= TAAISP_SIZE) {
		pr_err("isp-m2m: dva_to_kva(%x): not DMA memory, from %pS\n", dva,
		       __builtin_return_address(0));
		*kva = 0;
		return 0;
	}
	*kva = (ulong)taaisp_kva + off;
	return 0;
}

/* the pool is mapped uncached */
static void os_cache_inval(ulong kva, u32 size) { dma_rmb(); }

/* timers: the library passes (func, data) as the 4.4 timer API does */
struct os_timer { struct timer_list t; void (*func)(ulong); ulong data; };

static void os_timer_fn(struct timer_list *t)
{
	struct os_timer *ot = container_of(t, struct os_timer, t);

	LIB((ot->func(ot->data), 0));
}

static int os_timer_create(void **timer, ulong expires, void (*func)(ulong), ulong data)
{
	struct os_timer *ot = *timer;

	if (!ot)
		*timer = ot = kzalloc(sizeof(*ot), GFP_KERNEL);
	if (!ot)
		return -ENOMEM;
	timer_setup(&ot->t, os_timer_fn, 0);
	ot->t.expires = jiffies + expires;
	ot->func = func;
	ot->data = data;
	pr_info("isp-m2m: timer_create %ps\n", func);
	return 0;
}

static int os_timer_delete(struct os_timer *ot)
{
	if (!ot)
		return -1;
	timer_delete_sync(&ot->t);
	kfree(ot);
	return 0;
}

static int os_timer_reset(struct os_timer *ot, ulong expires)
{
	mod_timer(&ot->t, jiffies + expires);
	return 0;
}

static int os_timer_enable(struct os_timer *ot) { add_timer(&ot->t); return 0; }
static int os_timer_disable(struct os_timer *ot) { timer_delete(&ot->t); return 0; }

/* interrupts: library ids 3 * chain id + n, chain ids 3AA0/1 ISP0/1 TPU0/1 DCP */
struct hwip_intr_handler {
	u32 valid;
	u32 priority;
	u32 id;
	void *ctx;
	int (*handler)(u32 id, void *ctx);
	u32 chain_id;
};

static const u16 spis[7][2] = {
	{ 294, 295 }, { 301, 302 }, { 296, 297 }, { 303, 304 },
	{ 272, 273 }, { 284, 285 }, { 242, 243 },
};
static struct lib_irq {
	struct hwip_intr_handler h;
	int irq;
	atomic_t count;
	struct work_struct work;
	bool held;
} lib_irqs[7][2];

/*
 * The vendor calls the library's handlers in hard interrupt context. They need
 * NEON, so softirq is as close as it gets: a handler that runs only after the
 * frame's end sees start and end at once, and the library loses the frame. All
 * lines are on one CPU, that keeps them in order, too (start and end come on
 * different ones).
 */

/* away from CPU 0, which can have interrupts off for longer than a frame takes */
#define ISP_CPU	6

/* what happened when, printed when a frame fails */
static struct { u64 t; char ev; u8 id, cpu; u32 st; } tr[64];
static atomic_t n_tr;

static void trace(char ev, u32 id, u32 st)
{
	int i = atomic_inc_return(&n_tr) & 63;

	tr[i].t = ktime_get_ns();
	tr[i].ev = ev;
	tr[i].id = id;
	tr[i].cpu = raw_smp_processor_id();
	tr[i].st = st;
}

static void trace_dump(void)
{
	int i, n = atomic_read(&n_tr);
	u64 now = ktime_get_ns();

	for (i = n - 23; i <= n; i++)
		if (i > 0)
			pr_info("isp-m2m: -%llu us %c %u cpu%u %x\n", div_u64(now - tr[i & 63].t, 1000),
				tr[i & 63].ev, tr[i & 63].id, tr[i & 63].cpu, tr[i & 63].st);
}

static DEFINE_SPINLOCK(shot_lock);
static bool in_shot;

static void lib_isr_work(struct work_struct *work)
{
	struct lib_irq *li = container_of(work, struct lib_irq, work);

	spin_lock(&shot_lock);
	li->held = in_shot;
	spin_unlock(&shot_lock);
	if (li->held)
		return;		/* lib_shot_end() queues it again */
	trace('h', li->h.id, 0);
	if (READ_ONCE(li->h.valid))
		LIB(li->h.handler(li->h.id, li->h.ctx));
	trace('d', li->h.id, 0);
	enable_irq(li->irq);
}

/* the library misses a frame start that it hears of before its shot() is done */
static void lib_shot_begin(void)
{
	spin_lock_bh(&shot_lock);
	trace('S', 0, 0);
	in_shot = true;
	spin_unlock_bh(&shot_lock);
}

static void lib_shot_end(void)
{
	int i;

	spin_lock_bh(&shot_lock);
	trace('E', 0, 0);
	in_shot = false;
	for (i = 0; i < 14; i++) {
		struct lib_irq *li = &lib_irqs[i / 2][i % 2];

		if (li->irq && li->held) {
			li->held = false;
			queue_work_on(ISP_CPU, system_bh_highpri_wq, &li->work);
		}
	}
	spin_unlock_bh(&shot_lock);
}

static irqreturn_t lib_isr(int irq, void *data)
{
	struct lib_irq *li = data;

	trace('I', li->h.id, 0);
	disable_irq_nosync(irq);	/* until its handler has run */
	atomic_inc(&li->count);
	queue_work(system_bh_highpri_wq, &li->work);
	return IRQ_HANDLED;
}

static int os_register_interrupt(struct hwip_intr_handler info)
{
	int n = (int)info.id - 3 * (int)info.chain_id;
	struct irq_fwspec fw = { .param_count = 3 };
	struct device_node *gic;
	struct lib_irq *li;
	int ret;

	if (info.chain_id >= 7 || n < 0 || n > 1) {
		pr_err("isp-m2m: register_interrupt chain %u id %u?\n", info.chain_id, info.id);
		return -EINVAL;
	}
	li = &lib_irqs[info.chain_id][n];
	li->h = info;
	smp_wmb();
	li->h.valid = true;
	if (li->irq)
		return 0;
	gic = of_find_compatible_node(NULL, NULL, "arm,gic-400");
	fw.fwnode = of_fwnode_handle(gic);
	fw.param[0] = 0;
	fw.param[1] = spis[info.chain_id][n];
	fw.param[2] = IRQ_TYPE_LEVEL_HIGH;
	li->irq = irq_create_fwspec_mapping(&fw);
	of_node_put(gic);
	INIT_WORK(&li->work, lib_isr_work);
	ret = li->irq ? request_irq(li->irq, lib_isr, 0, "isp-m2m", li) : -ENXIO;
	if (!ret)
		irq_set_affinity(li->irq, cpumask_of(ISP_CPU));
	pr_info("isp-m2m: interrupt chain %u id %u: SPI %u irq %d: %d\n",
		info.chain_id, info.id, fw.param[1], li->irq, ret);
	if (ret)
		li->irq = 0;
	return 0;
}

static int os_unregister_interrupt(u32 id, u32 chain_id)
{
	int n = (int)id - 3 * (int)chain_id;

	if (chain_id < 7 && n >= 0 && n <= 1)
		lib_irqs[chain_id][n].h.valid = false;
	return 0;
}

static int os_ret0(void) { return 0; }

/* tasks: one worker per library priority 11..16 */
#define N_TASKS	6
#define N_WORKS	40
struct task_work { struct kthread_work work; u32 (*func)(void *); void *param; };
static struct lib_task {
	struct kthread_worker *worker;
	spinlock_t lock;
	u32 index;
	struct task_work work[N_WORKS];
} tasks[N_TASKS];

static void task_work_fn(struct kthread_work *work)
{
	struct task_work *w = container_of(work, struct task_work, work);

	LIB(w->func(w->param));
}

static bool os_add_task(int priority, void *func, void *param)
{
	struct lib_task *t;
	struct task_work *w;
	ulong flags;

	if (priority < 11 || priority > 16) {
		pr_err("isp-m2m: add_task priority %d\n", priority);
		return false;
	}
	t = &tasks[priority - 11];
	spin_lock_irqsave(&t->lock, flags);
	w = &t->work[t->index++ % N_WORKS];
	w->func = func;
	w->param = param;
	spin_unlock_irqrestore(&t->lock, flags);
	return kthread_queue_work(t->worker, &w->work);
}

static void os_flush_task(int priority)
{
	if (priority >= 11 && priority <= 16)
		kthread_flush_worker(tasks[priority - 11].worker);
}

static int tasks_init(void)
{
	int i, j;


	for (i = 0; i < N_TASKS; i++) {
		spin_lock_init(&tasks[i].lock);
		for (j = 0; j < N_WORKS; j++)
			kthread_init_work(&tasks[i].work[j].work, task_work_fn);
		tasks[i].worker = kthread_run_worker(0, "isp_lib_%d", i);
		if (IS_ERR(tasks[i].worker))
			return PTR_ERR(tasks[i].worker);
	}
	return 0;
}

static void os_udelay(u32 us) { udelay(us); }
static void os_usleep(u32 us) { usleep_range(us, us + 10); }

static char unknown_version[32] = "unknown";
static void os_get_version(char **ddk, char **rtav, char **setfile, char **companion)
{
	if (ddk) *ddk = unknown_version;
	if (rtav) *rtav = unknown_version;
	if (setfile) *setfile = unknown_version;
	if (companion) *companion = unknown_version;
}

static long os_stub(long a, long b, long c)
{
	pr_warn("isp-m2m: unknown callback (%lx %lx %lx) from %pS\n", a, b, c,
		__builtin_return_address(0));
	return 0;
}

#include "c3.h"

typedef void (*os_func_t)(void);
static os_func_t os_funcs[100], rta_funcs[100];

static void setup_funcs(void)
{
	int i;

	for (i = 0; i < 100; i++)
		os_funcs[i] = rta_funcs[i] = (os_func_t)os_stub;
#define F(n, f) os_funcs[n] = (os_func_t)(f)
	F(0, os_log_console);
	F(1, os_alloc); F(2, os_free); F(3, os_assert);
	F(4, os_sema_init); F(5, os_sema_finish); F(6, os_sema_up); F(7, os_sema_down);
	F(8, os_mutex_init); F(9, os_mutex_finish); F(10, os_mutex_lock);
	F(11, os_mutex_trylock); F(12, os_mutex_unlock);
	F(13, os_timer_create); F(14, os_timer_delete); F(15, os_timer_reset);
	F(16, os_ret0); F(17, os_timer_enable); F(18, os_timer_disable);
	F(19, os_register_interrupt); F(20, os_unregister_interrupt);
	F(21, os_ret0); F(22, os_ret0); F(23, os_ret0);
	F(24, os_svc_lock); F(25, os_svc_unlock); F(26, os_random);
	F(27, os_add_task); F(28, os_get_usec); F(29, os_log_write);
	F(30, os_kva_to_dva); F(31, os_dva_to_kva); F(32, os_sleep);
	F(33, os_cache_inval); F(34, os_dma_alloc); F(35, os_dma_free);
	F(36, os_spin_init); F(37, os_spin_finish); F(38, os_spin_lock);
	F(39, os_spin_unlock); F(40, os_spin_lock_irq); F(41, os_spin_unlock_irq);
	F(42, os_spin_lock_irqsave); F(43, os_spin_unlock_irqrestore);
	F(44, os_alloc); F(45, os_free); F(46, os_get_reg_addr);
	F(47, os_in_interrupt); F(48, os_flush_task);
#undef F
#define F(n, f) rta_funcs[n] = (os_func_t)(f)
	F(0, os_log_write); F(1, os_log_console); F(2, os_assert);
	F(9, NULL); F(10, os_alloc); F(11, os_free);
	F(30, os_register_general_intr); F(31, os_unregister_general_intr); F(40, os_add_task);
	F(50, os_timer_create); F(51, os_timer_delete); F(52, os_timer_reset);
	F(53, os_ret0); F(54, os_timer_enable); F(55, os_timer_disable);
	F(56, os_udelay); F(57, os_usleep); F(58, os_sleep);
	F(60, os_sema_init); F(61, os_sema_finish); F(62, os_sema_up); F(63, os_sema_down);
	F(90, os_get_usec); F(91, os_get_version);
#undef F
}

/* ---- mapping at the fixed address -------------------------------------- */

static int map_pte(pte_t *pte, unsigned long addr, void *data)
{
	unsigned int i = (addr - LIB_START) >> PAGE_SHIFT;

	if (!pte_none(ptep_get(pte))) {
		pr_err("isp-m2m: %lx already mapped\n", addr);
		return -EBUSY;
	}
	set_pte(pte, mk_pte(pages[i], PAGE_KERNEL_EXEC));
	mapped++;
	return 0;
}

static int unmap_pte(pte_t *pte, unsigned long addr, void *data)
{
	pte_clear(kmm, addr, pte);
	return 0;
}

static void lib_unmap(void)
{
	unsigned int i;

	if (mapped) {
		apply_to_page_range(kmm, LIB_START,
				    (unsigned long)mapped << PAGE_SHIFT, unmap_pte, NULL);
		flush_tlb_kernel_range(LIB_START, LIB_START + LIB_MAP_SIZE);
	}
	for (i = 0; i < npages; i++)
		if (pages[i])
			__free_page(pages[i]);
	kvfree(pages);
	pages = NULL;
}

static u64 hw_translate(unsigned long va)
{
	u64 par;

	asm volatile("at s1e1w, %1\n\tisb\n\tmrs %0, par_el1" : "=r"(par) : "r"(va));
	return par;
}

static void sw_walk(unsigned long va)
{
	struct mm_struct *mm = kmm;
	pgd_t *pgd = pgd_offset(mm, va);
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;

	pr_info("isp-m2m: %lx: ttbr1 %llx init_mm.pgd pa %llx l5 %d l4 %d\n", va,
		read_sysreg(ttbr1_el1), (u64)virt_to_phys(mm->pgd),
		pgtable_l5_enabled(), pgtable_l4_enabled());
	pr_info("isp-m2m:  pgd[%ld] %llx\n", (long)(pgd - mm->pgd), (u64)pgd_val(*pgd));
	p4d = p4d_offset(pgd, va);
	pr_info("isp-m2m:  p4d @%px %llx\n", p4d, (u64)p4d_val(*p4d));
	if (p4d_none(*p4d))
		return;
	pud = pud_offset(p4d, va);
	pr_info("isp-m2m:  pud @%px %llx\n", pud, (u64)pud_val(*pud));
	if (pud_none(*pud) || pud_leaf(*pud))
		return;
	pmd = pmd_offset(pud, va);
	pr_info("isp-m2m:  pmd @%px %llx\n", pmd, (u64)pmd_val(*pmd));
	pr_info("isp-m2m:  par_el1 %llx\n", hw_translate(va));
}

/* ---- calls into the library -------------------------------------------- */

typedef u32 (*start_up_t)(void **funcs);
typedef u32 (*get_lib_func_t)(u32 type, void **func);

static struct mm_struct *find_init_mm(void)
{
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };
	unsigned long (*lookup)(const char *name);
	struct mm_struct *mm;
	u64 root;

	if (register_kprobe(&kp))
		return NULL;
	lookup = (void *)kp.addr;
	unregister_kprobe(&kp);
	mm = (struct mm_struct *)lookup("init_mm");
	if (!mm)
		return NULL;
	root = read_sysreg(ttbr1_el1) & GENMASK_ULL(47, 1);
	pr_info("isp-m2m: init_mm %px pgd pa %llx, ttbr1 root %llx\n", mm,
		(u64)virt_to_phys(mm->pgd), root);
	return (u64)virt_to_phys(mm->pgd) == root ? mm : NULL;
}

static const char * const ev_names[] = {
	"?", "CONFIG_LOCK", "FRAME_START", "FRAME_END", "DMA_A_DONE", "DMA_B_DONE",
	"FRAME_START_ISR", "CIN_OVERFLOW", "CIN_COLUMN", "CIN_LINE", "CIN_TOTAL_SIZE",
	"COUT_OVERFLOW", "COUT_COLUMN", "COUT_LINE", "COUT_TOTAL_SIZE",
};

static ktime_t t_shot, t_end;

static void lib_event(struct hw *hw, enum lib_cb_event_type ev, u32 inst, ulong data)
{
	if (verbose) pr_info("isp-m2m: %s: %s inst %u data %lu\n", hw->name,
		ev < ARRAY_SIZE(ev_names) ? ev_names[ev] : "?", inst, data);
	switch (ev) {
	case LIB_EVENT_CONFIG_LOCK: atomic_inc(&hw->cl); break;
	case LIB_EVENT_FRAME_START_ISR: atomic_inc(&hw->fs); break;
	case LIB_EVENT_FRAME_END: t_end = ktime_get(); atomic_inc(&hw->fe); break;
	case LIB_EVENT_DMA_A_OUT_DONE: atomic_inc(&hw->dma_a); break;
	case LIB_EVENT_DMA_B_OUT_DONE: atomic_inc(&hw->dma_b); break;
	default: if (ev >= LIB_EVENT_ERROR_CIN_OVERFLOW) atomic_inc(&hw->err);
	}
	wake_up_all(&hw_wait);
}

static void camera_cb(void *hw, enum lib_cb_event_type ev, u32 inst, void *data)
{
	lib_event(hw, ev, inst, (ulong)data);
}

static void io_cb(void *hw, enum lib_cb_event_type ev, u32 inst)
{
	lib_event(hw, ev, inst, 0);
}

static const struct lib_callback_func lib_cb = {
	.camera_callback = camera_cb,
	.io_callback = io_cb,
};


struct dma_buf_s { void *kva; dma_addr_t dva; size_t size; };

static int dma_get(struct dma_buf_s *b, size_t size)
{
	b->size = PAGE_ALIGN(size);
	b->kva = dma_alloc_coherent(&pdev->dev, b->size, &b->dva, GFP_KERNEL);
	return b->kva ? 0 : -ENOMEM;
}

static void dma_put(struct dma_buf_s *b)
{
	if (b->kva)
		dma_free_coherent(&pdev->dev, b->size, b->kva, b->dva);
	b->kva = NULL;
}

static int load_file(const char *p, void **buf, size_t *size)
{
	ssize_t n;

	*buf = NULL;
	n = kernel_read_file_from_path(p, 0, buf, SZ_64M, size, READING_FIRMWARE);
	if (n < 0)
		pr_err("isp-m2m: %s: %zd\n", p, n);
	return n < 0 ? n : 0;
}

static struct clk *clk_intcam, *clk_cam;
/* CMU_TOP gates: CAM_BUS, DCAM_BUS, DCAM_IMGD, ISPHQ_BUS, ISPLP_BUS, SRDZ_BUS,
 * SRDZ_IMGD. Never turned off again: the APM firmware hangs (all of ACPM) on a
 * camera DVFS request while they are gated. */
static const u32 top_gates[] = { 159, 171, 172, 189, 190, 217, 218 };

static void find_clocks(void)
{
	struct of_phandle_args args = { .args_count = 1 };
	struct device_node *np;
	int i;

	args.np = of_find_compatible_node(NULL, NULL, "samsung,exynos8895-cmu-top");
	for (i = 0; args.np && i < ARRAY_SIZE(top_gates); i++) {
		struct clk *c;

		args.args[0] = top_gates[i];
		c = of_clk_get_from_provider(&args);
		if (IS_ERR(c))
			continue;
		clk_prepare_enable(c);
	}
	of_node_put(args.np);

	for_each_node_with_property(np, "clock-names") {
		if (of_property_match_string(np, "clock-names", "intcam") < 0)
			continue;
		clk_intcam = of_clk_get_by_name(np, "intcam");
		clk_cam = of_clk_get_by_name(np, "cam");
		if (IS_ERR(clk_intcam))
			clk_intcam = NULL;
		if (IS_ERR(clk_cam))
			clk_cam = NULL;
		of_node_put(np);
		break;
	}
	if (clk_intcam && clk_cam) {
		clk_prepare_enable(clk_intcam);
		clk_prepare_enable(clk_cam);
		pr_info("isp-m2m: DVFS intcam %d cam %d\n",
			clk_set_rate(clk_intcam, 690000000),
			clk_set_rate(clk_cam, 690000000));
	} else {
		pr_warn("isp-m2m: no camera DVFS clocks\n");
	}
}

static int load_blob(const char *p, ulong va, size_t max)
{
	void *bin;
	size_t size;
	int ret = load_file(p, &bin, &size);

	if (ret)
		return ret;
	if (size > max) {
		vfree(bin);
		return -EFBIG;
	}
	memcpy((void *)va, bin, size);
	caches_clean_inval_pou(va, va + size);
	vfree(bin);
	pr_info("isp-m2m: %s: %zu bytes at %lx\n", p, size, va);
	return 0;
}

