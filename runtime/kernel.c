// A small Horizon kernel: handles, threads, synchronization, memory, and the SVC dispatcher.
#include <stdatomic.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "hle.h"
#include "kernel.h"
#ifdef _WIN32
#include "platform/windows_threads.h"
#endif

// ------------------------------------------------------------------ results
#undef R_OK
#define R_OK 0
#define R_TIMEOUT 0xEA01
#define R_CANCELLED 0xEC01
#define R_INVALID_HANDLE 0xE401
#define R_INVALID_STATE 0xFA01
#define R_INVALID_ADDRESS 0xCC01
#define R_INVALID_CURRENT_MEMORY 0xD401
#define R_NOT_FOUND 0xF201
#define R_INVALID_ENUM 0xF001
#define R_OUT_OF_RESOURCE 0xD001

#define PSEUDO_THREAD 0xFFFF8000u
#define PSEUDO_PROCESS 0xFFFF8001u
#define WAITERS_BIT 0x40000000u

// The kernel lock. Guest threads hand Horizon mutexes and condition variables to each other through it, and the game
// leans on that: on a level's loading screen Unity's loading thread and the main thread trade one lock ~10,000 times
// in a row, a frame of 100+ ms at ~11 us a handoff. winpthreads' mutex and condition variable cost ~3 us per handoff
// between two threads, Windows' own slim lock and condition variable ~0.4 us, so on Windows the kernel uses those.
#ifdef _WIN32
static SRWLOCK g_klock = SRWLOCK_INIT;
_Static_assert(sizeof(KCond) == sizeof(CONDITION_VARIABLE), "KCond is a CONDITION_VARIABLE");
#define KCOND_INIT {0}
static inline void klock_lock(void) { AcquireSRWLockExclusive(&g_klock); }
static inline void klock_unlock(void) { ReleaseSRWLockExclusive(&g_klock); }
static inline bool klock_trylock(void) { return TryAcquireSRWLockExclusive(&g_klock) != 0; }
static inline void kc_init(KCond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
static inline void kc_destroy(KCond *c) { (void)c; }
static inline void kc_signal(KCond *c) { WakeConditionVariable((PCONDITION_VARIABLE)c); }
static inline void kc_broadcast(KCond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }
static inline void kc_wait(KCond *c) { SleepConditionVariableSRW((PCONDITION_VARIABLE)c, &g_klock, INFINITE, 0); }
static int64_t ns_until(const struct timespec *ts) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    return (int64_t)(ts->tv_sec - now.tv_sec) * 1000000000 + (ts->tv_nsec - now.tv_nsec);
}
// Until an absolute CLOCK_REALTIME deadline, as pthread_cond_timedwait: false once it has passed. Windows takes
// milliseconds (rounded up here: never back before the deadline).
static inline bool kc_timedwait(KCond *c, const struct timespec *ts) {
    int64_t ns = ns_until(ts);
    if (ns <= 0) return false;
    if (SleepConditionVariableSRW((PCONDITION_VARIABLE)c, &g_klock, (DWORD)((ns + 999999) / 1000000), 0)) return true;
    return ns_until(ts) > 0;
}
#else
static pthread_mutex_t g_klock = PTHREAD_MUTEX_INITIALIZER;
#define KCOND_INIT PTHREAD_COND_INITIALIZER
static inline void klock_lock(void) { pthread_mutex_lock(&g_klock); }
static inline void klock_unlock(void) { pthread_mutex_unlock(&g_klock); }
static inline bool klock_trylock(void) { return pthread_mutex_trylock(&g_klock) == 0; }
static inline void kc_init(KCond *c) { pthread_cond_init(c, NULL); }
static inline void kc_destroy(KCond *c) { pthread_cond_destroy(c); }
static inline void kc_signal(KCond *c) { pthread_cond_signal(c); }
static inline void kc_broadcast(KCond *c) { pthread_cond_broadcast(c); }
static inline void kc_wait(KCond *c) { pthread_cond_wait(c, &g_klock); }
static inline bool kc_timedwait(KCond *c, const struct timespec *ts) { return pthread_cond_timedwait(c, &g_klock, ts) == 0; }
#endif
void kernel_lock(void) { klock_lock(); }
void kernel_unlock(void) { klock_unlock(); }
static __thread KThread *t_cur;

// ------------------------------------------------------------------ handle table
#define MAX_HANDLES 4096
static KObject *handles[MAX_HANDLES];

static uint32_t handle_alloc(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            return 0x100 + i;
        }
    }
    FATAL("out of handles\n");
}

KObject *handle_get(uint32_t h) {
    if (h == PSEUDO_THREAD) return &t_cur->obj;
    if (h < 0x101 || h >= 0x100 + MAX_HANDLES) return NULL;
    return handles[h - 0x100];
}

uint32_t kernel_new_handle(KObject *o) {
    klock_lock();
    uint32_t h = handle_alloc(o);
    klock_unlock();
    return h;
}

static void handle_close(uint32_t h) {
    KObject *o = handle_get(h);
    if (!o || h == PSEUDO_THREAD) return;
    handles[h - 0x100] = NULL;
    o->refs--;
}

// Threads blocked in WaitSynchronization; object signals wake only these (caller holds g_klock).
static KThread *g_syncwaiters;

static void wake(KThread *t) { kc_signal(&t->cond); }

void kernel_signal(KObject *o) {
    // caller holds g_klock
    o->signaled = true;
    for (KThread *t = g_syncwaiters; t; t = t->snext) {
        wake(t);
        // One waiting for this object runs from here, though it hasn't woken yet (it clears this itself once it has):
        // kernel_others_idle_wait took it for still blocked, and the frame went on before it answered the signal.
        const uint32_t *hs = (const uint32_t *)(uintptr_t)t->sync_handles;
        for (int32_t i = 0; t->in_sync_wait && hs && i < t->sync_count; i++)
            if (handle_get(hs[i]) == o) t->in_sync_wait = false;
    }
}

// ------------------------------------------------------------------ time

// LARECOMP_DET_CLOCK=1 (determinism tests, runtime/hle/det.c): from the first frame on, the clock moves one frame per
// game frame (det.c det_clock_frame: counted on the game's main thread), not with real time. At that first frame it
// jumps 10 s ahead: Unity's first frame time (from its start, a boot's own length) is then its longest frame, the same
// every run.
extern bool net_session(void);  // runtime/hle/netplay.c
// Online play (runtime/hle/netplay.c) the same, from the session's boot: frames count from each boot (the clock and
// its jump start again with a restart in place).
static _Atomic uint64_t det_base, det_f0;
extern uint64_t det_clock_frame(void);
RT_ON_RESET(det_clock_reset) {
    atomic_store(&det_base, 0);
    atomic_store(&det_f0, det_clock_frame());
}
static uint64_t det_ticks(void) {
    extern int rt_frame_hz(void);
    _Atomic uint64_t *const base = &det_base;
    uint64_t f = det_clock_frame() - atomic_load(&det_f0);
    if (!f) return 0;  // (the boot: real time. A clock of its own there hung it)
    uint64_t b = atomic_load(base);
    if (!b) {
        uint64_t real = (uint64_t)((__uint128_t)plat_now_ns() * 192 / 10000);
        uint64_t want = real + 10 * 19200000ull - f * (19200000ull / (uint64_t)rt_frame_hz());
        if (!atomic_compare_exchange_strong(base, &b, want)) {}
        b = atomic_load(base);
    }
    uint64_t t = b + f * (19200000ull / (uint64_t)rt_frame_hz());
    // Within a frame, the frame's own time for each thread's first 4096 reads: the game's fixed step measures the frame
    // from it and must see exactly one frame's time (a tick per read made it skip a step now and then, and catch up
    // with two). After those, 1 us a read, so a loop that waits for time to pass ends. Counted per thread: what one
    // thread reads doesn't depend on how often others read.
    static __thread uint64_t t_frame, t_reads;
    if (t_frame != f) t_frame = f, t_reads = 0;
    return ++t_reads <= 4096 ? t : t + (t_reads - 4096) * 19;
}

uint64_t rt_ticks(void) {
    // 19.2 MHz system tick
    static int det = -1;
    if (det < 0) det = getenv("LARECOMP_DET_CLOCK") && atoi(getenv("LARECOMP_DET_CLOCK"));
    if (det || net_session()) { uint64_t t = det_ticks(); if (t) return t; }
    uint64_t ns = plat_now_ns();
    static double scale = -1;
    if (scale < 0) scale = getenv("LARECOMP_TICK_SCALE") ? atof(getenv("LARECOMP_TICK_SCALE")) : 1.0;
    if (scale != 1.0) ns = (uint64_t)(ns * scale);
    return (uint64_t)((__uint128_t)ns * 192 / 10000);
}

static void deadline(struct timespec *ts, int64_t timeout_ns) {
    clock_gettime(CLOCK_REALTIME, ts);
    ts->tv_sec += timeout_ns / 1000000000;
    ts->tv_nsec += timeout_ns % 1000000000;
    if (ts->tv_nsec >= 1000000000) { ts->tv_sec++; ts->tv_nsec -= 1000000000; }
}

// Sleep on the current thread's condition. Returns false on timeout. Caller holds g_klock.
static KCond g_nothread_cond = KCOND_INIT;
// Time this thread spent blocked in the kernel (waits, sleeps): idle, not work. Frame pacing (nvn/pace.c)
// takes the presenting thread's: a frame's busy time is its period minus this.
__thread uint64_t g_blocked_ns;

static bool kwait(int64_t timeout_ns, const struct timespec *ts) {
    KCond *cv = t_cur ? &t_cur->cond : &g_nothread_cond;
    uint64_t t0 = plat_now_ns();
    bool r = true;
    if (timeout_ns < 0) kc_wait(cv);
    else r = kc_timedwait(cv, ts);
    g_blocked_ns += plat_now_ns() - t0;
    return r;
}

// ------------------------------------------------------------------ memory map
typedef struct { uint64_t addr, size; uint32_t type, perm; } Region;
static Region regions[1024];
static int nregions;
static uint64_t heap_size;     // SetHeapSize's, from SETHEAP_BASE
static uint64_t window_extent;  // bytes from HEAP_BASE up to the end of the last memory mapped there
uint64_t g_system_resource_size;  // (main.c, from main.npdm)
static uint64_t tls_used;  // (from TLS_BASE: an offset, as the window can move - rt.h)
uint64_t kernel_heap_size(void) { return __atomic_load_n(&window_extent, __ATOMIC_ACQUIRE); }
// Memory mapped into the window the renderers import (rt.h): the extent grows to its end. DKCR's mappings are sparse
// (~0.5 GB spread over ~4 GB of addresses), so the renderer imports the window in 16 MB chunks as the game binds them
// (exec.c gc_lazy), and a host pointer import needs every page of its chunk committed: the 16 MB blocks a mapping
// touches are committed whole.
#define WINDOW_CHUNK (16ull << 20)
static uint64_t window_gen;
// The blocks committed: the rest of the window is reserved pages, which a host pointer import can't pin.
static uint8_t window_committed[HEAP_MAX / WINDOW_CHUNK];
// Blocks a renderer import pins (kernel_window_keep) stay committed; the others are decommitted once nothing is mapped
// in them any more (window_unmapped). DKCR maps each level's memory at new addresses in the window: with every block
// kept, the commit charge grew ~0.5 GB with each level loaded, from 5 GB in the first to 14 GB after a dozen, and
// Windows trimmed the game's working set to make room (25 levels entered and quit, 1.0.0). Imported blocks are few
// (18, 288 MB, in a level). window_whole: the renderer imports the window in one piece, nothing is decommitted.
static uint8_t window_kept[HEAP_MAX / WINDOW_CHUNK];
static bool window_whole;
static uint64_t window_decommitted;  // (bytes, for the log)
// regions[] and the window's blocks change together under this: game threads map and unmap at the same time, and the
// renderer keeps blocks from its own threads. Decommitting a block a mapping had just reached would lose its memory.
static pthread_mutex_t mem_lock = PTHREAD_MUTEX_INITIALIZER;
uint64_t kernel_window_gen(void) { return __atomic_load_n(&window_gen, __ATOMIC_ACQUIRE); }
bool kernel_window_keep(uint64_t off, uint64_t size) {
    if (!size || off >= HEAP_MAX || size > HEAP_MAX - off) return false;
    uint64_t first = off / WINDOW_CHUNK, last = (off + size - 1) / WINDOW_CHUNK;
    bool ok = true;
    pthread_mutex_lock(&mem_lock);
    for (uint64_t b = first; b <= last && ok; b++) ok = window_committed[b];
    if (ok) for (uint64_t b = first; b <= last; b++) window_kept[b] = 1;
    pthread_mutex_unlock(&mem_lock);
    return ok;
}
void kernel_window_keep_all(void) {
    pthread_mutex_lock(&mem_lock);
    window_whole = true;
    pthread_mutex_unlock(&mem_lock);
}
uint64_t kernel_window_decommitted(void) { return __atomic_load_n(&window_decommitted, __ATOMIC_RELAXED); }
// (mem_lock held)
static void window_mapped(uint64_t addr, uint64_t size) {
    if (addr < HEAP_BASE || addr + size > HEAP_BASE + HEAP_MAX) return;
    uint64_t lo = (addr - HEAP_BASE) & ~(WINDOW_CHUNK - 1), hi = (addr + size - HEAP_BASE + WINDOW_CHUNK - 1) & ~(WINDOW_CHUNK - 1);
    if (hi > HEAP_MAX) hi = HEAP_MAX;
    plat_commit(HEAP_BASE + lo, hi - lo);
    for (uint64_t b = lo / WINDOW_CHUNK; b < hi / WINDOW_CHUNK; b++) window_committed[b] = 1;
    __atomic_fetch_add(&window_gen, 1, __ATOMIC_RELEASE);
    uint64_t end = addr + size - HEAP_BASE;
    if (end > window_extent) __atomic_store_n(&window_extent, end, __ATOMIC_RELEASE);
}
// After an unmap of [addr, addr + size) (mem_lock held): its blocks with nothing mapped in them, unless kept, go back to
// the OS. (Whole blocks only: a block still partly mapped may be imported later, and an import needs all of it.)
static void window_unmapped(uint64_t addr, uint64_t size) {
    if (window_whole || !size || addr < HEAP_BASE || addr >= HEAP_BASE + HEAP_MAX) return;
    uint64_t end = addr + size < HEAP_BASE + HEAP_MAX ? addr + size : HEAP_BASE + HEAP_MAX;
    for (uint64_t b = (addr - HEAP_BASE) / WINDOW_CHUNK; b <= (end - 1 - HEAP_BASE) / WINDOW_CHUNK; b++) {
        if (!window_committed[b] || window_kept[b]) continue;
        uint64_t lo = HEAP_BASE + b * WINDOW_CHUNK, hi = lo + WINDOW_CHUNK;
        bool used = false;
        for (int i = 0; i < nregions && !used; i++) used = regions[i].addr < hi && regions[i].addr + regions[i].size > lo;
        if (used) continue;
        window_committed[b] = 0;
        plat_decommit(lo, WINDOW_CHUNK);
        __atomic_fetch_add(&window_decommitted, WINDOW_CHUNK, __ATOMIC_RELAXED);
    }
}
// Writable guest data regions (heap, mapped/physical memory, module .data): for debug/runtime memory scans.
int kernel_data_regions(uint64_t *addr, uint64_t *size, int max) {
    int n = 0;
    for (int i = 0; i < nregions && n < max; i++)
        if ((regions[i].perm & 2) && regions[i].type != 0xB && regions[i].type != 0xC) {
            addr[n] = regions[i].addr; size[n] = regions[i].size; n++;
        }
    return n;
}

static void region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm) {
    if (nregions == 1024) FATAL("too many regions\n");
    plat_commit(addr, size);  // back it before the OS writes there (Windows: file reads into the heap)
    int i = nregions++;
    while (i > 0 && regions[i - 1].addr > addr) { regions[i] = regions[i - 1]; i--; }
    regions[i] = (Region){addr, size, type, perm};
}

static void region_remove(uint64_t addr) {
    for (int i = 0; i < nregions; i++) {
        if (regions[i].addr == addr) {
            memmove(&regions[i], &regions[i + 1], (nregions - i - 1) * sizeof(Region));
            nregions--;
            return;
        }
    }
}

static const Region *region_in(uint64_t addr, uint64_t size) {
    for (int i = 0; i < nregions; i++)
        if (regions[i].addr < addr + size && regions[i].addr + regions[i].size > addr) return &regions[i];
    return NULL;
}

static void query_memory(uint64_t addr, uint64_t out) {
    uint64_t prev_end = 0;
    uint64_t info[5] = {0};  // addr, size, type|attr<<32, perm|ipc<<32, device|pad<<32
    for (int i = 0; i < nregions; i++) {
        Region *r = &regions[i];
        if (addr >= r->addr && addr < r->addr + r->size) {
            info[0] = r->addr;
            info[1] = r->size;
            info[2] = r->type;
            info[3] = r->perm;
            memcpy((void *)out, info, 0x28);
            return;
        }
        if (addr < r->addr) {
            info[0] = prev_end;
            info[1] = r->addr - prev_end;
            memcpy((void *)out, info, 0x28);
            return;
        }
        prev_end = r->addr + r->size;
    }
    info[0] = prev_end;
    info[1] = (1ull << 39) - prev_end;
    memcpy((void *)out, info, 0x28);
}

// ------------------------------------------------------------------ threads
static uint64_t next_thread_id = 0x50;

// ------------------------------------------------------------------ in-place reboot
// Recompiled guest code can't be killed from outside, so a reboot (runtime/main.c) sets g_rt_unwind, wakes every
// waiting thread, and each guest thread longjmps back to thread_main at its next safe point: rt_svc (entry and
// exit), an HLE call (runtime/dispatch.c), or a kernel wait (which returns early while g_rt_unwind is set). The
// frames dropped are recompiled code (its state lives in guest memory, which is wiped next) and HLE functions;
// none of those hold a host lock across a call into the guest, so nothing stays locked. svcExitThread ends a
// thread the same way.
volatile int g_rt_unwind;
static KThread *g_threads;  // every thread of this boot (g_klock)

// Pausing threads (svcSetThreadActivity). DKCR's Unity garbage collector stops the world: nn::os::SuspendThread on
// every other thread, GetThreadContext3 to scan their registers, then resume. Recompiled code can't be stopped at an
// arbitrary instruction with its registers known (the compiler keeps guest registers in host ones), so a paused
// thread stops at its next safe point - the same ones a reboot unwinds at - where every guest register is in its
// Cpu. A thread inside an svc (kernel waits included) already is at one: it counts as stopped at once and parks on
// its way out. svcSetThreadActivity returns once the thread is stopped, so GetThreadContext3 right after reads it.
static KCond g_suspend_cond = KCOND_INIT;  // (g_klock) a thread parked or was resumed
static int g_suspend_reqs;  // threads asked to pause, for a cheap check at every safe point (__atomic)

// Whether the thread that paused t waits for a mutex t holds, or for one held by a thread that waits for t's, and so on.
// Such a thread runs on until it lets the mutex go (its unlock is an svc: it parks on the way out). Unity's garbage
// collector allocates while the world is stopped (its mark stack, through the game's malloc); with a thread paused inside
// malloc both waited forever (seen leaving 1-1). On the Switch the game's threads share a core, so one is rarely caught
// in there; here they really run at the same time. The thread touches nothing the collector scans before its unlock.
// g_klock held.
static bool holds_up_pauser(const KThread *t, const KThread *pauser, int depth) {
    if (!pauser || depth > 8) return false;
    for (const KThread *w = g_waitlist; w; w = w->wnext) {
        if (w->wait_kind != WAIT_MUTEX) continue;
        uint32_t v = __atomic_load_n((const uint32_t *)(uintptr_t)w->wait_addr, __ATOMIC_SEQ_CST);
        if ((v & ~WAITERS_BIT) == t->handle && (w == pauser || holds_up_pauser(w, pauser, depth + 1))) return true;
    }
    return false;
}
// A thread starts waiting for a mutex: a paused one may hold it up (above). g_klock held.
static void mutex_wait_begins(void) {
    if (__atomic_load_n(&g_suspend_reqs, __ATOMIC_SEQ_CST)) kc_broadcast(&g_suspend_cond);
}

static void suspend_point(KThread *t) {
    if (!__atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST)) return;
    klock_lock();
    t->parked = true;
    kc_broadcast(&g_suspend_cond);
    while (__atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST) && !g_rt_unwind && !holds_up_pauser(t, t->paused_by, 0))
        kc_wait(&g_suspend_cond);
    t->parked = false;
    klock_unlock();
}

void rt_unwind_point(void) {
    if (__builtin_expect(g_rt_unwind, 0) && t_cur) longjmp(t_cur->unwind, 1);
    // (seq_cst, as rt_svc's in_svc = false before it: relaxed, ARM may read this first, miss the request of a thread that
    // still saw in_svc set, and run on while it counts as stopped. A plain load on x86 either way.)
    if (__builtin_expect(__atomic_load_n(&g_suspend_reqs, __ATOMIC_SEQ_CST), 0) && t_cur) {
        suspend_point(t_cur);
        if (g_rt_unwind) longjmp(t_cur->unwind, 1);
    }
}

// Whether t is stopped (or can't run guest code): parked, inside an svc, not started or finished. g_klock held.
static bool thread_stopped(KThread *t) {
    return t->parked || __atomic_load_n(&t->in_svc, __ATOMIC_SEQ_CST) || !t->started || t->finished;
}

static void wait_stopped(KThread *t);

static uint32_t set_thread_activity(KThread *t, uint64_t activity) {
    if (activity > 1) return R_INVALID_ENUM;
    klock_lock();
    bool was = t->suspend_req;
    if (activity == 1 && !was) {
        t->paused_by = t_cur;
        __atomic_store_n(&t->suspend_req, true, __ATOMIC_SEQ_CST);
        __atomic_add_fetch(&g_suspend_reqs, 1, __ATOMIC_SEQ_CST);
    } else if (activity == 0 && was) {
        __atomic_store_n(&t->suspend_req, false, __ATOMIC_SEQ_CST);
        __atomic_sub_fetch(&g_suspend_reqs, 1, __ATOMIC_SEQ_CST);
        kc_broadcast(&g_suspend_cond);
    }
    // Pausing another thread: wait until it is stopped. Pausing itself: the caller is in this svc, and parks on its
    // way out.
    if (activity == 1 && t != t_cur) wait_stopped(t);
    klock_unlock();
    return R_OK;
}

// Wait until a thread asked to pause is stopped. in_svc is set without the lock (every svc passes there), so the
// wait wakes every millisecond to look again. g_klock held.
static void wait_stopped(KThread *t) {
    uint64_t t0 = plat_now_ns();
    bool warned = false;
    while (!thread_stopped(t) && !g_rt_unwind) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 1000000;
        if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
        kc_timedwait(&g_suspend_cond, &ts);
        if (!warned && plat_now_ns() - t0 > 2000000000ull) {  // (a guest loop with no safe point in it)
            warned = true;
            LOG("[kernel] pausing thread %llu: still running after 2 s (pc %llx)\n", (unsigned long long)t->id,
                (unsigned long long)t->cpu.pc);
        }
    }
}

// GetThreadContext3: the Switch's ThreadContext (0x320 bytes) of a stopped thread.
static uint32_t get_thread_context(uint64_t out, KThread *t) {
    klock_lock();
    // A paused thread that was inside an svc counts as stopped at once, but on its way out it clears in_svc a moment
    // before it parks. Reading its context in that gap failed, and the SDK aborts on that (an intermittent svcBreak
    // at startup, from the garbage collector's stop-the-world). It runs no guest code in the gap, so wait it out.
    if (t != t_cur && __atomic_load_n(&t->suspend_req, __ATOMIC_SEQ_CST)) wait_stopped(t);
    bool ok = t != t_cur && thread_stopped(t);
    klock_unlock();
    if (!ok) return 0xEA01;  // (not stopped: the kernel's "invalid state")
    uint8_t *o = (uint8_t *)(uintptr_t)out;
    const Cpu *c = &t->cpu;
    memset(o, 0, 0x320);
    memcpy(o, c->x, 29 * 8);                                   // x0-x28
    memcpy(o + 0xE8, &c->x[29], 8);                            // fp
    memcpy(o + 0xF0, &c->x[30], 8);                            // lr
    memcpy(o + 0xF8, &c->sp, 8);
    uint64_t pc = __atomic_load_n(&t->in_svc, __ATOMIC_SEQ_CST) ? t->svc_pc + 4 : c->pc;
    memcpy(o + 0x100, &pc, 8);
    uint32_t pstate = (uint32_t)c->nzcv, fpcr = (uint32_t)c->fpcr, fpsr = (uint32_t)c->fpsr;
    memcpy(o + 0x108, &pstate, 4);
    memcpy(o + 0x110, c->v, 32 * 16);
    memcpy(o + 0x310, &fpcr, 4);
    memcpy(o + 0x314, &fpsr, 4);
    memcpy(o + 0x318, &c->tpidr, 8);
    return R_OK;
}

// Guest threads not yet finished (GetInfo 24, free thread count). Under g_klock.
static int g_live_threads;
// An assumed thread limit for the game's process: not measured on hardware. DKCR's SDK asks for the free count
// (GetInfo 24) and stops when it gets no answer; nothing seen so far depends on the exact number.
#define THREAD_LIMIT 96

static void *thread_main(void *arg) {
    KThread *t = arg;
    t_cur = t;
    plat_thread_guest(t->prio);
    if (t->is_main) plat_thread_perf_core(PLAT_PERF_GAME);  // (the game's frame runs here)
    crash_handler_install();
    rt_set_fpcr(0);
    if (!setjmp(t->unwind)) {
        suspend_point(t);  // (paused before it started: it starts when resumed)
        guest_call(&t->cpu, t->entry);
    }
    klock_lock();
    t->finished = true;
    g_live_threads--;
    kernel_signal(&t->obj);
    klock_unlock();
    t_cur = NULL;
    return NULL;
}

static KThread *thread_new(uint64_t entry, uint64_t arg, uint64_t stack_top, int prio, int core) {
    KThread *t = calloc(1, sizeof *t);
    kc_init(&t->cond);
    t->obj.type = KOBJ_THREAD;
    t->entry = entry;
    t->prio = prio;
    t->core = core < 0 ? 0 : core;
    t->cpu.x[0] = arg;
    t->cpu.sp = stack_top & ~15ull;
    t->cpu.excl_addr = ~0ull;
    t->cpu.thread = t;
    klock_lock();  // (two guest threads may create threads at once: one id and TLS slot each)
    t->id = next_thread_id++;
    g_live_threads++;
    t->tlr = TLS_BASE + tls_used;
    tls_used += 0x200;
    t->cpu.tpidrro = t->tlr;
    t->anext = g_threads;
    g_threads = t;
    klock_unlock();
    return t;
}

// Guest recursion runs on the host stack, so give every guest thread a lot of it. The game runs ~40 threads at once;
// on iOS that much address space doesn't fit next to the guest window (the kernel's own reserves leave only a few
// gaps, see runtime/rt.h), and pthread_create starts failing with EAGAIN. 16 MB is far more than the game ever uses.
#if PLAT_IOS
#define GUEST_HOST_STACK (16ull << 20)
#else
#define GUEST_HOST_STACK (256ull << 20)
#endif

static void thread_start(KThread *t) {
#ifdef _WIN32
    // (started first: the new thread may run before this one goes on, and a thread not started counts as stopped - the
    // garbage collector would scan memory while it runs)
    __atomic_store_n(&t->started, true, __ATOMIC_SEQ_CST);
    t->host = guest_thread_create(thread_main, t, (unsigned)GUEST_HOST_STACK);
    if (!t->host) FATAL("Could not create a game thread.\n");
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, GUEST_HOST_STACK);
    t->started = true;
    int err = pthread_create(&t->host, &attr, thread_main, t);
    pthread_attr_destroy(&attr);
    if (err) FATAL("Could not create a game thread (%s).\n", strerror(err));
#endif
}

KThread *kernel_create_main_thread(uint64_t entry, uint64_t stack_size, int prio) {
    uint64_t stack = STACK_BASE + STACK_SIZE - ((stack_size + 0xFFFF) & ~0xFFFFull);
    region_add(stack, stack_size, 0xB, 3);
    KThread *t = thread_new(entry, 0, stack + stack_size, prio, 0);
    t->is_main = true;
    t->handle = kernel_new_handle(&t->obj);
    return t;
}

static KThread *g_main_thread;  // (g_klock) for hang_watch
static void *hang_watch(void *arg);

void kernel_run_main(KThread *t, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x4) {
    t->cpu.x[0] = x0; t->cpu.x[1] = x1; t->cpu.x[2] = x2; t->cpu.x[3] = x3; t->cpu.x[4] = x4;
    thread_start(t);  // the host main thread goes on to run the window event loop
    klock_lock();
    g_main_thread = t;
    klock_unlock();
    static bool watching;
    const char *e = getenv("LARECOMP_HANG_DUMP");
    uint64_t s = e ? strtoull(e, NULL, 10) : 30;
    if (!watching && s) {
        watching = true;
        pthread_t w;
        if (!pthread_create(&w, NULL, hang_watch, (void *)(uintptr_t)s)) pthread_detach(w);
    }
}

uint32_t kernel_current_thread_handle(void) { return t_cur ? t_cur->handle : 0; }
// (determinism tests, runtime/hle/det.c LARECOMP_DET_SYNC) Waits until every other guest thread is blocked - in a wait,
// a sleep, paused - or finished: the work they had (a load's reads) done before the caller's next frame. False after
// max_ms with one still running (one that never blocks: then it's busy, not loading).
bool kernel_others_idle_wait_but(uint32_t skip, int max_ms);
bool kernel_others_idle_wait(int max_ms) { return kernel_others_idle_wait_but(0, max_ms); }
// (services/audio.c audio_det_frame) The same but for one more thread: Unity's render thread, still drawing the frame
// before when the game's main thread starts the next one.
bool kernel_others_idle_wait_but(uint32_t skip, int max_ms) {
    uint64_t end = plat_now_ns() + (uint64_t)max_ms * 1000000;
    for (;;) {
        bool busy = false;
        kernel_lock();
        for (KThread *t = g_threads; t && !busy; t = t->anext) {
            if (t == t_cur || !t->started || t->finished || (skip && t->handle == skip)) continue;
            if (t->wait_kind != WAIT_NONE || t->in_sync_wait || t->parked || __atomic_load_n(&t->sleeping, __ATOMIC_ACQUIRE)) continue;
            busy = true;
        }
        kernel_unlock();
        if (!busy) return true;
        if (plat_now_ns() > end) {
            static int told;
            kernel_lock();
            for (KThread *t = g_threads; t && told < 12; t = t->anext) {
                if (t == t_cur || !t->started || t->finished || (skip && t->handle == skip)) continue;
                if (t->wait_kind != WAIT_NONE || t->in_sync_wait || t->parked || __atomic_load_n(&t->sleeping, __ATOMIC_ACQUIRE)) continue;
                told++;
                int svc = t->svc_pc ? (int)((*(const uint32_t *)(uintptr_t)t->svc_pc >> 5) & 0xffff) : -1;
                LOG("[det] still running: thread %x prio %d pc %llx in_svc %d svc %#x x0 %llx x1 %llx\n", t->handle, t->prio,
                    (unsigned long long)t->cpu.pc, (int)__atomic_load_n(&t->in_svc, __ATOMIC_RELAXED), svc,
                    (unsigned long long)t->cpu.x[0], (unsigned long long)t->cpu.x[1]);
            }
            kernel_unlock();
            return false;
        }
        struct timespec ts = {0, 100000};
        nanosleep(&ts, NULL);
    }
}
Cpu *kernel_current_cpu(void) { return t_cur ? &t_cur->cpu : NULL; }
KThread *kernel_current_thread(void) { return t_cur; }
uint64_t kernel_current_thread_id(void) { return t_cur ? t_cur->id : 0; }

// ------------------------------------------------------------------ mutex / condvar (Horizon semantics)
// Mutex word: owner handle | WAITERS_BIT. Waiting threads sleep on the global cond and are handed ownership.

static uint32_t *u32p(uint64_t a) { return (uint32_t *)(uintptr_t)a; }

// Try to take mutex `m` for `tag`, or mark it contended. Returns true if acquired. Uses CAS so a
// concurrent user-space unlock (owner storing 0) is never overwritten.
static bool mutex_acquire_or_mark(uint64_t m, uint32_t tag) {
    for (;;) {
        uint32_t v = __atomic_load_n(u32p(m), __ATOMIC_SEQ_CST);
        if (v == 0) {
            if (__atomic_compare_exchange_n(u32p(m), &v, tag, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) return true;
        } else {
            if ((v & WAITERS_BIT) ||
                __atomic_compare_exchange_n(u32p(m), &v, v | WAITERS_BIT, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
                return false;
        }
    }
}

// Pick a thread waiting on mutex `addr` and give it ownership. Caller holds g_klock.
static void mutex_release(uint64_t addr) {
    KThread *next = NULL;
    int count = 0;
    for (KThread *t = g_waitlist; t; t = t->wnext) {
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr == addr) {
            if (!next || t->prio < next->prio) next = t;
            count++;
        }
    }
    if (!next) {
        __atomic_store_n(u32p(addr), 0, __ATOMIC_SEQ_CST);
        return;
    }
    __atomic_store_n(u32p(addr), next->handle | (count > 1 ? WAITERS_BIT : 0), __ATOMIC_SEQ_CST);
    next->wait_kind = WAIT_NONE;
    next->wait_result = R_OK;
    wake(next);
}

KThread *g_waitlist;

// At the end: the wakers take the most urgent waiter and, among equals, the first found - the longest waiting, as
// Horizon (first in, first out within a priority). Added at the head, the latest waiter won every tie.
static void waitlist_add(KThread *t) {
    KThread **p = &g_waitlist;
    while (*p) p = &(*p)->wnext;
    t->wnext = NULL;
    *p = t;
}
static void waitlist_remove(KThread *t) {
    for (KThread **p = &g_waitlist; *p; p = &(*p)->wnext)
        if (*p == t) { *p = t->wnext; return; }
}

// Block until wait_kind is cleared by a waker, timeout, or a reboot. Caller holds g_klock.
// CancelSynchronization doesn't end these waits (mutex, condition variable, address arbiter), as on Horizon: its flag
// is for the thread's next WaitSynchronization only. Ending them used the flag up there (a cancel meant to wake a
// thread out of a WaitSynchronization could be lost), and the SDK's untimed condition variable wait treats any
// result but success as fatal.
static uint32_t block_current(int64_t timeout_ns) {
    KThread *t = t_cur;
    struct timespec ts;
    if (timeout_ns >= 0) deadline(&ts, timeout_ns);
    t->wait_since = plat_now_ns();
    waitlist_add(t);
    while (t->wait_kind != WAIT_NONE) {
        if (g_rt_unwind) {  // reboot: give up the wait (the thread unwinds when its svc returns)
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_CANCELLED;
            break;
        }
        if (!kwait(timeout_ns, &ts)) {
            if (t->wait_kind == WAIT_NONE) break;  // (woken just as the time ran out: the waker's result stands)
            t->wait_kind = WAIT_NONE;
            t->wait_result = R_TIMEOUT;
            break;
        }
    }
    waitlist_remove(t);
    return t->wait_result;
}

// (diagnostics) the last KTRACE_N condition variable (untimed waits) / mutex kernel calls, lock-free, for the [hang] dump: what each
// thread did with which key / mutex word, and the words before and after. LARECOMP_KTRACE=0 turns it off.
enum { KT_WAIT, KT_WAIT_END, KT_SIGNAL, KT_LOCK, KT_LOCK_END, KT_UNLOCK };
#define KTRACE_N 256
typedef struct { uint64_t ns, tid, addr, addr2; uint32_t w0, w1, w2, arg, kind; } KTrace;
static KTrace ktrace[KTRACE_N];
static uint64_t ktrace_n;  // (__atomic builtins)
static int ktrace_on = -1;
static void kt(uint32_t kind, uint64_t addr, uint64_t addr2, uint32_t w0, uint32_t w1, uint32_t w2, uint32_t arg) {
    if (ktrace_on < 0) ktrace_on = !getenv("LARECOMP_KTRACE") || atoi(getenv("LARECOMP_KTRACE")) != 0;
    if (!ktrace_on) return;
    KTrace *e = &ktrace[__atomic_fetch_add(&ktrace_n, 1, __ATOMIC_RELAXED) % KTRACE_N];
    *e = (KTrace){plat_now_ns(), t_cur ? t_cur->id : 0, addr, addr2, w0, w1, w2, arg, kind};
}
static uint32_t rdw(uint64_t a) { return a ? __atomic_load_n(u32p(a), __ATOMIC_SEQ_CST) : 0; }
// Keys used with timed waits (periodic pollers, e.g. a 1 ms timer thread) would fill the ring within a second: their
// waits and signals are left out (g_klock).
static uint64_t kt_timed[16];
static bool kt_timed_key(uint64_t key, bool add) {
    for (int i = 0; i < 16; i++) {
        if (kt_timed[i] == key) return true;
        if (!kt_timed[i] && add) { kt_timed[i] = key; return true; }
    }
    return false;
}

static uint32_t svc_arbitrate_lock(uint32_t owner, uint64_t addr, uint32_t tag) {
    klock_lock();
    uint32_t v = __atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    kt(KT_LOCK, addr, 0, v, 0, owner, tag);
    if (v != (owner | WAITERS_BIT)) {
        klock_unlock();
        return R_OK;
    }
    KThread *t = t_cur;
    t->wait_kind = WAIT_MUTEX;
    t->wait_addr = addr;
    t->wait_tag = tag;
    mutex_wait_begins();
    uint32_t r = block_current(-1);
    kt(KT_LOCK_END, addr, 0, rdw(addr), 0, 0, r);
    klock_unlock();
    return r == R_CANCELLED ? R_OK : r;
}

static uint32_t svc_arbitrate_unlock(uint64_t addr) {
    klock_lock();
    uint32_t before = rdw(addr);
    mutex_release(addr);
    kt(KT_UNLOCK, addr, 0, before, rdw(addr), 0, 0);
    klock_unlock();
    return R_OK;
}

static uint32_t svc_wait_process_wide_key(uint64_t mutex, uint64_t key, uint32_t tag, int64_t timeout) {
    static long late_us = -1;  // (test) LARECOMP_DEBUG_CV_LATE_WAIT=<us>: every condition variable wait starts that late
    if (late_us < 0) late_us = getenv("LARECOMP_DEBUG_CV_LATE_WAIT") ? atol(getenv("LARECOMP_DEBUG_CV_LATE_WAIT")) : 0;
    if (late_us > 0) usleep((useconds_t)late_us);  // (forces notify-before-wait races in the game's code: hle/delegate_null.c)
    klock_lock();
    KThread *t = t_cur;
    uint32_t mbefore = rdw(mutex), kbefore = rdw(key);
    // The key says "waiters" before the mutex is let go, as Horizon does. nn::os's Signal / Broadcast read the key in
    // user space and skip the svc when it's 0 (InternalConditionVariableImplByHorizon); set after the release, a
    // thread could take the mutex in between, change the state, see 0 and not signal - and this one slept on with its
    // condition met (DKCR: Unity's graphics worker on a semaphore with count 1, the game hung after its first frames).
    __atomic_store_n(u32p(key), 1, __ATOMIC_SEQ_CST);
    mutex_release(mutex);
    bool traced = !kt_timed_key(key, timeout >= 0);
    if (traced) kt(KT_WAIT, key, mutex, kbefore, mbefore, rdw(mutex), 0xffffffffu);
    t->wait_kind = WAIT_CONDVAR;
    t->wait_addr = key;
    t->wait_mutex = mutex;
    t->wait_tag = tag;
    // Timed out / cancelled: returns without the mutex, as Horizon does - nn::os takes it again itself (TimedWait on
    // 0xEA01 calls the critical section's Enter). Taking it here as well left the thread holding it when Enter ran:
    // Enter saw its own handle in the lock word and ArbitrateLock waited on itself forever (issue #19's thread dump: a
    // controller thread's timer-event wait).
    uint32_t r = block_current(timeout);
    if (traced) kt(KT_WAIT_END, key, mutex, rdw(key), rdw(mutex), 0, r);
    klock_unlock();
    return r;
}

static void svc_signal_process_wide_key(uint64_t key, int32_t count) {
    klock_lock();
    uint32_t kbefore = rdw(key);
    int woken = 0;
    bool any_left = false;
    for (;;) {
        if (count > 0 && woken >= count) break;
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        woken++;
        // the woken thread must reacquire its mutex
        uint64_t m = best->wait_mutex;
        best->wait_result = R_OK;
        if (mutex_acquire_or_mark(m, best->wait_tag)) {
            best->wait_kind = WAIT_NONE;
            wake(best);
        } else {
            best->wait_kind = WAIT_MUTEX;
            best->wait_addr = m;
            mutex_wait_begins();
        }
    }
    for (KThread *t = g_waitlist; t; t = t->wnext)
        if (t->wait_kind == WAIT_CONDVAR && t->wait_addr == key) any_left = true;
    if (!any_left) __atomic_store_n(u32p(key), 0, __ATOMIC_SEQ_CST);
    if (!kt_timed_key(key, false)) kt(KT_SIGNAL, key, 0, kbefore, rdw(key), (uint32_t)woken, (uint32_t)count);
    klock_unlock();
}

// ------------------------------------------------------------------ address arbiter
enum { ARB_WAIT_LESS = 0, ARB_DEC_WAIT_LESS = 1, ARB_WAIT_EQ = 2 };
enum { ARB_SIGNAL = 0, ARB_SIGNAL_INC_EQ = 1, ARB_SIGNAL_MOD_EQ = 2 };

static uint32_t svc_wait_for_address(uint64_t addr, uint32_t type, int32_t value, int64_t timeout) {
    klock_lock();
    int32_t cur = (int32_t)__atomic_load_n(u32p(addr), __ATOMIC_SEQ_CST);
    bool wait;
    if (type == ARB_WAIT_LESS) wait = cur < value;
    else if (type == ARB_DEC_WAIT_LESS) {
        // Atomically, as Horizon: the game changes these words in user space (exclusive load / store, no kernel
        // lock), and a plain store of the value read before overwrote such a change - a lost signal.
        uint32_t v = (uint32_t)cur;
        while ((wait = (int32_t)v < value) &&
               !__atomic_compare_exchange_n(u32p(addr), &v, v - 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
    } else if (type == ARB_WAIT_EQ) wait = cur == value;
    else { klock_unlock(); return R_INVALID_ENUM; }
    if (!wait) { klock_unlock(); return R_INVALID_STATE; }
    if (timeout == 0) { klock_unlock(); return R_TIMEOUT; }
    t_cur->wait_kind = WAIT_ARBITER;
    t_cur->wait_addr = addr;
    uint32_t r = block_current(timeout);
    klock_unlock();
    return r;
}

static int arbiter_wake(uint64_t addr, int32_t count) {  // (the most urgent waiters first, as Horizon)
    int woken = 0;
    while (count <= 0 || woken < count) {
        KThread *best = NULL;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr && (!best || t->prio < best->prio)) best = t;
        if (!best) break;
        best->wait_kind = WAIT_NONE;
        best->wait_result = R_OK;
        wake(best);
        woken++;
    }
    return woken;
}

// The word at addr from `expected` to `desired` if it still holds `expected` (user space may change it any time).
static bool arbiter_update(uint64_t addr, int32_t expected, int32_t desired) {
    uint32_t e = (uint32_t)expected;
    return __atomic_compare_exchange_n(u32p(addr), &e, (uint32_t)desired, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

static uint32_t svc_signal_to_address(uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    klock_lock();
    uint32_t r = R_OK;
    if (type == ARB_SIGNAL) {
        arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_INC_EQ) {
        if (!arbiter_update(addr, value, value + 1)) r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else if (type == ARB_SIGNAL_MOD_EQ) {
        int waiting = 0;
        for (KThread *t = g_waitlist; t; t = t->wnext)
            if (t->wait_kind == WAIT_ARBITER && t->wait_addr == addr) waiting++;
        int32_t nv;
        if (count <= 0) nv = waiting > 0 ? value - 2 : value + 1;
        else nv = waiting == 0 ? value + 1 : (waiting <= count ? value - 1 : value);
        if (!arbiter_update(addr, value, nv)) r = R_INVALID_STATE;
        else arbiter_wake(addr, count);
    } else {
        r = R_INVALID_ENUM;
    }
    klock_unlock();
    return r;
}

// ------------------------------------------------------------------ wait synchronization

static uint32_t svc_wait_synchronization(uint64_t handles_ptr, int32_t count, int64_t timeout, int32_t *index) {
    klock_lock();
    struct timespec ts;
    if (timeout > 0) deadline(&ts, timeout);
    KThread *t = t_cur;
    uint32_t *hs = (uint32_t *)(uintptr_t)handles_ptr;
    uint32_t r;
    if (ENV("LARECOMP_VSYNC_BT")) {  // (debug) who waits for the display's vsync event: the game's frame loop
        extern uint32_t vi_vsync_handle(void);
        static int shown;
        for (int i = 0; i < count && shown < 2; i++)
            if (hs[i] && hs[i] == vi_vsync_handle()) {
                shown++;
                LOG("[vsync-bt] wait on vsync (%d handles, timeout %lld) lr %llx:\n", count, (long long)timeout,
                    (unsigned long long)(t ? t->cpu.x[30] : 0));
                plat_print_backtrace();
            }
    }
    for (;;) {
        for (int i = 0; i < count; i++) {
            KObject *o = handle_get(hs[i]);
            if (!o) { r = R_INVALID_HANDLE; goto out; }
            if (o->signaled) { *index = i; r = R_OK; goto out; }
        }
        if (timeout == 0) { r = R_TIMEOUT; goto out; }  // (before the cancel: a poll leaves it for the next real wait)
        if (t->cancel) { t->cancel = false; r = R_CANCELLED; goto out; }
        if (g_rt_unwind) { r = R_CANCELLED; goto out; }
        t->in_sync_wait = true;
        t->wait_since = plat_now_ns();
        t->sync_handles = handles_ptr, t->sync_count = count;
        t->snext = g_syncwaiters;
        g_syncwaiters = t;
        bool ok = kwait(timeout < 0 ? -1 : timeout, &ts);
        for (KThread **p = &g_syncwaiters; *p; p = &(*p)->snext)
            if (*p == t) { *p = t->snext; break; }
        t->in_sync_wait = false;
        if (!ok) { r = R_TIMEOUT; goto out; }
    }
out:
    klock_unlock();
    return r;
}

// ------------------------------------------------------------------ debug output
static void debug_string(uint64_t p, uint64_t len) {
    fprintf(stderr, "[guest] %.*s", (int)len, (const char *)(uintptr_t)p);
    if (len && ((const char *)(uintptr_t)p)[len - 1] != '\n') fputc('\n', stderr);
}

// ------------------------------------------------------------------ SVC dispatch
static int trace_svc = -1;

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc);

static _Atomic uint64_t svc_wait_ns[32][0x80], svc_calls[32][0x80];
static int prof_svc = -1;

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc);
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    rt_unwind_point();
    KThread *t = t_cur;
    if (t) {  // (stopped while in here: a pause request on the way out parks it below)
        t->svc_pc = pc;
        __atomic_store_n(&t->in_svc, true, __ATOMIC_SEQ_CST);
    }
    svc_entry(c, imm, pc);
    if (t) __atomic_store_n(&t->in_svc, false, __ATOMIC_SEQ_CST);
    rt_unwind_point();
}

static void svc_entry(Cpu *c, uint32_t imm, uint64_t pc) {
    if (prof_svc < 0) prof_svc = ENV("LARECOMP_PROF_SVC") != NULL;
    if (prof_svc && imm < 0x80) {
        uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], lr = c->x[30];
        uint32_t h0 = imm == 0x18 && a2 ? *(uint32_t *)(uintptr_t)a1 : 0;
        uint64_t t0 = plat_now_ns();
        svc_impl(c, imm, pc);
        uint64_t dt = plat_now_ns() - t0;
        static _Atomic int nslow;
        if (((t_cur && t_cur->id == 80 && (imm == 0x18 || imm == 0x34)) || (dt > 10000000 && imm != 0x0b && imm != 0x1c)) && nslow < 20000) {
            nslow++;
            LOG("[slow] t%llu svc%02x %llums a=%llx,%llx,%llx,%llx h0=%x lr=%llx\n", (unsigned long long)(t_cur ? t_cur->id : 0), imm,
                (unsigned long long)(dt / 1000000), (unsigned long long)a0, (unsigned long long)a1, (unsigned long long)a2, (unsigned long long)a3, h0, (unsigned long long)lr);
        }
        unsigned tid = t_cur ? (unsigned)(t_cur->id & 31) : 31;
        svc_wait_ns[tid][imm] += dt;
        svc_calls[tid][imm]++;
        static _Atomic uint64_t last;
        uint64_t now = plat_now_ns();
        if (now - last > 2000000000ull) {
            last = now;
            for (int t = 0; t < 32; t++) {
                int any = 0;
                for (int i = 0; i < 0x80; i++)
                    if (svc_calls[t][i]) {
                        if (!any) { LOG("[svcprof] t%d", t); any = 1; }
                        LOG(" %02x:%llu/%llums", i, (unsigned long long)svc_calls[t][i], (unsigned long long)(svc_wait_ns[t][i] / 1000000));
                        svc_calls[t][i] = 0; svc_wait_ns[t][i] = 0;
                    }
                if (any) LOG("\n");
            }
        }
        return;
    }
    if (trace_svc < 0) trace_svc = getenv("LARECOMP_TRACE_SVC") != NULL;
    if (!trace_svc) return svc_impl(c, imm, pc);
    uint64_t in[4] = {c->x[0], c->x[1], c->x[2], c->x[3]};
    svc_impl(c, imm, pc);
    LOG("[svc] %02x(%llx, %llx, %llx, %llx) -> %llx %llx %llx  @%llx\n", imm, in[0], in[1], in[2], in[3], c->x[0],
        c->x[1], c->x[2], pc);
}

static void svc_impl(Cpu *c, uint32_t imm, uint64_t pc) {
    uint64_t *x = c->x;
    switch (imm) {
    case 0x01: {  // SetHeapSize
        uint64_t size = x[1];
        if (size > SETHEAP_SIZE) { x[0] = R_OUT_OF_RESOURCE; break; }
        heap_size = size;
        pthread_mutex_lock(&mem_lock);
        region_remove(SETHEAP_BASE);
        if (size) region_add(SETHEAP_BASE, size, 5, 3);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        x[1] = SETHEAP_BASE;
        break;
    }
    case 0x02: case 0x03: x[0] = R_OK; break;  // SetMemoryPermission / SetMemoryAttribute
    case 0x04:  // MapMemory(dst, src, size): src is inaccessible while mapped, so copying is equivalent
        // nn::os maps each thread's stack at a random address: it looks for a free one (QueryMemory), maps it, and tries
        // another when the kernel refuses. Two threads made at once can both find the same place free, so a taken one
        // must be refused, as Horizon does: mapped over, the new stack was copied onto a running thread's.
        pthread_mutex_lock(&mem_lock);
        const Region *taken = region_in(x[0], x[2]);
        if (taken) {
            LOG("[kernel] MapMemory %llx size %llx refused: %llx size %llx is mapped there\n", x[0], x[2],
                (unsigned long long)taken->addr, (unsigned long long)taken->size);
            pthread_mutex_unlock(&mem_lock);
            x[0] = R_INVALID_CURRENT_MEMORY;
            break;
        }
        window_mapped(x[0], x[2]);
        memcpy((void *)x[0], (void *)x[1], x[2]);
        region_add(x[0], x[2], 0xB, 3);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        break;
    case 0x05:  // UnmapMemory(dst, src, size): copy back
        pthread_mutex_lock(&mem_lock);
        memcpy((void *)x[1], (void *)x[0], x[2]);
        region_remove(x[0]);
        window_unmapped(x[0], x[2]);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        break;
    case 0x06:  // QueryMemory(out_info, _, addr)
        pthread_mutex_lock(&mem_lock);
        query_memory(x[2], x[0]);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        x[1] = 0;
        break;
    case 0x07: LOG("ExitProcess\n"); exit(0);
    case 0x08: {  // CreateThread(_, entry, arg, stack_top, prio, core)
        KThread *t = thread_new(x[1], x[2], x[3], (int)x[4], (int)(int32_t)x[5]);
        t->handle = kernel_new_handle(&t->obj);
        pthread_mutex_lock(&mem_lock);
        const Region *st = region_in(x[3] - 16, 16);
        uint64_t st_size = st ? st->size : 0;
        pthread_mutex_unlock(&mem_lock);
        LOG("[kernel] CreateThread entry=%llx stack=%llx (%llx) prio=%d -> %x\n", x[1], x[3], (unsigned long long)st_size,
            (int)x[4], t->handle);
        x[0] = R_OK;
        x[1] = t->handle;
        break;
    }
    case 0x09: {  // StartThread
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_THREAD) { x[0] = R_INVALID_HANDLE; break; }
        thread_start((KThread *)o);
        x[0] = R_OK;
        break;
    }
    case 0x0A: longjmp(t_cur->unwind, 1);  // ExitThread: back to thread_main, which signals the thread object
    case 0x0B: {  // SleepThread (in slices of at most 50 ms: a reboot doesn't wait out a long sleep)
        int64_t ns = (int64_t)x[0];
        if (ns <= 0) { sched_yield(); break; }
        if (t_cur) __atomic_store_n(&t_cur->sleeping, true, __ATOMIC_RELEASE);
        for (uint64_t end = plat_now_ns() + (uint64_t)ns, now; !g_rt_unwind && (now = plat_now_ns()) < end;) {
            uint64_t d = end - now < 50000000 ? end - now : 50000000;
            struct timespec ts = {(time_t)(d / 1000000000), (long)(d % 1000000000)};
            nanosleep(&ts, NULL);
            g_blocked_ns += plat_now_ns() - now;
        }
        if (t_cur) __atomic_store_n(&t_cur->sleeping, false, __ATOMIC_RELEASE);
        break;
    }
    case 0x0C: {  // GetThreadPriority(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? (uint64_t)((KThread *)o)->prio : 0;
        break;
    }
    case 0x0D: {  // SetThreadPriority
        KObject *o = handle_get((uint32_t)x[0]);
        if (o) ((KThread *)o)->prio = (int)x[1];
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(_, _, handle)
        KObject *o = handle_get((uint32_t)x[2]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? (uint64_t)((KThread *)o)->core : 0;
        x[2] = 0xF;
        break;
    }
    case 0x0F: x[0] = R_OK; break;  // SetThreadCoreMask
    case 0x10: x[0] = t_cur->core; break;  // GetCurrentProcessorNumber
    case 0x11: case 0x12: case 0x17: {  // SignalEvent / ClearEvent / ResetSignal
        klock_lock();
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o) x[0] = R_INVALID_HANDLE;
        else {
            KObject *ev = o->type == KOBJ_EVENT ? o : NULL;
            if (!ev) x[0] = R_INVALID_HANDLE;
            else {
                if (imm == 0x11) kernel_signal(ev);
                else if (imm == 0x17 && !ev->signaled) { x[0] = R_INVALID_STATE; klock_unlock(); break; }
                else ev->signaled = false;
                x[0] = R_OK;
            }
        }
        klock_unlock();
        break;
    }
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        KObject *o = handle_get((uint32_t)x[0]);
        if (!o || o->type != KOBJ_SHMEM) { x[0] = R_INVALID_HANDLE; break; }
        KSharedMem *s = (KSharedMem *)o;
        pthread_mutex_lock(&mem_lock);
        window_mapped(x[1], x[2]);
        memset((void *)x[1], 0, x[2]);
        s->guest_addr = x[1];  // HLE services write straight into the guest's mapping
        region_add(x[1], x[2], 6, 3);
        pthread_mutex_unlock(&mem_lock);
        if (s->on_map) s->on_map(s);
        x[0] = R_OK;
        break;
    }
    case 0x14:  // UnmapSharedMemory(handle, addr, size)
        pthread_mutex_lock(&mem_lock);
        region_remove(x[1]);
        window_unmapped(x[1], x[2]);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        break;
    case 0x15: {  // CreateTransferMemory(_, addr, size, perm)
        KTransferMem *t = calloc(1, sizeof *t);
        t->obj.type = KOBJ_TMEM;
        t->addr = x[1];
        t->size = x[2];
        x[0] = R_OK;
        x[1] = kernel_new_handle(&t->obj);
        break;
    }
    case 0x16:  // CloseHandle
        klock_lock();
        handle_close((uint32_t)x[0]);
        klock_unlock();
        x[0] = R_OK;
        break;
    case 0x18: {  // WaitSynchronization(_, handles, count, timeout)
        int32_t idx = -1;
        x[0] = svc_wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &idx);
        x[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        klock_lock();
        KObject *o = handle_get((uint32_t)x[0]);
        if (o && o->type == KOBJ_THREAD) {
            ((KThread *)o)->cancel = true;
            wake((KThread *)o);
            x[0] = R_OK;
        } else x[0] = R_INVALID_HANDLE;
        klock_unlock();
        break;
    }
    case 0x1A: x[0] = svc_arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]); break;
    case 0x1B: x[0] = svc_arbitrate_unlock(x[0]); break;
    case 0x1C: x[0] = svc_wait_process_wide_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: svc_signal_process_wide_key(x[0], (int32_t)x[1]); x[0] = R_OK; break;
    case 0x1E: x[0] = rt_ticks(); break;
    case 0x1F: {  // ConnectToNamedPort(_, name)
        uint32_t h = ipc_connect_named_port((const char *)(uintptr_t)x[1]);
        x[0] = h ? R_OK : R_NOT_FOUND;
        x[1] = h;
        break;
    }
    case 0x21: x[0] = ipc_handle_request(c, (uint32_t)x[0]); break;  // SendSyncRequest
    case 0x22: {  // SendSyncRequestWithUserBuffer(buf, size, handle)
        uint64_t saved = c->tpidrro;
        c->tpidrro = x[0];
        x[0] = ipc_handle_request(c, (uint32_t)x[2]);
        c->tpidrro = saved;
        break;
    }
    case 0x24: x[0] = R_OK; x[1] = 0x81; break;  // GetProcessId
    case 0x25: {  // GetThreadId(_, handle)
        KObject *o = handle_get((uint32_t)x[1]);
        x[0] = o ? R_OK : R_INVALID_HANDLE;
        x[1] = o ? ((KThread *)o)->id : 0;
        break;
    }
    case 0x26:  // Break
        if (x[0] & 0x80000000u) { LOG("[kernel] Break notification %llx\n", x[0]); x[0] = R_OK; break; }
        FATAL("svcBreak(reason=%llx, info=%llx, size=%llx) at %llx\n", x[0], x[1], x[2], pc);
    case 0x27: debug_string(x[0], x[1]); x[0] = R_OK; break;
    case 0x29: {  // GetInfo(_, id0, handle, id1)
        uint32_t id0 = (uint32_t)x[1];
        uint64_t v = 0;
        uint32_t r = R_OK;
        switch (id0) {
        case 0: v = 0xF; break;
        case 1: v = 0xFFFFFFFFFFFFFFFFull; break;
        case 2: v = ALIAS_BASE; break;
        case 3: {
            extern uint64_t backend_window_max(void);  // (what of the window the GPU can reach: nvn/metal.m)
            v = backend_window_max();
            break;
        }
        case 4: v = SETHEAP_BASE; break;
        case 5: v = SETHEAP_SIZE; break;
        case 6: case 21: v = 0xCD500000ull; break;  // application memory (3.2 GB, as on hardware)
        case 7: case 22: v = heap_size + 0x4000000; break;
        case 8: v = 0; break;
        case 9: v = 0; break;
        case 11:  // (random entropy: the SDK's random seeds. Fixed in determinism tests - runtime/hle/det.c)
            if (getenv("LARECOMP_DET_CLOCK") || net_session()) v = 0x9e3779b97f4a7c15ull * (x[3] + 1);
            else v = ((uint64_t)arc4random() << 32) | arc4random();
            break;
        case 12: v = GUEST_LO; break;
        case 13: v = GUEST_HI - GUEST_LO; break;
        case 14: v = STACK_BASE; break;
        case 15: v = STACK_SIZE; break;
        // The system resource size in main.npdm (DKCR: 16 MB; LAS: none). nn::os turns its address-space manager
        // (VammManager) on when this is nonzero, and Unity's nn::os::AllocateAddressRegion needs it on.
        case 16: v = g_system_resource_size; break;
        case 17: v = 0; break;
        case 18: v = 0x01009D901BC56000ull; break;  // the program ID (DKCR HD's, as in its main.npdm)
        case 20: v = 0; break;
        case 24:  // free thread count (DKCR's newer SDK asks)
            klock_lock();
            v = g_live_threads < THREAD_LIMIT ? (uint64_t)(THREAD_LIMIT - g_live_threads) : 0;
            klock_unlock();
            break;
        case 28: v = 0; break;  // alias region extra size (firmware 18+; DKCR's newer SDK asks): none, as for a game
        default: r = R_INVALID_ENUM; LOG("[kernel] GetInfo unknown id %u/%llu\n", id0, x[3]);
        }
        x[0] = r;
        x[1] = v;
        break;
    }
    case 0x2C: {  // MapPhysicalMemory(addr, size)
        // As the Switch's kernel: only the pages of the range not mapped yet get (zeroed) memory; mapped ones keep
        // what's in them. DKCR 1.0.0's SDK heap (nn::nlibsdk TlsHeapCentral::Init, through AllocateMemoryPages)
        // writes its own header at the start of its memory, then maps the whole range: clearing it all wiped the
        // header and the next memset ran at address 0.
        pthread_mutex_lock(&mem_lock);
        window_mapped(x[0], x[1]);
        uint64_t at = x[0], end = x[0] + x[1];
        while (at < end) {
            uint64_t gap_end = end;
            for (int i = 0; i < nregions; i++) {
                Region *r = &regions[i];
                if (at >= r->addr && at < r->addr + r->size) { at = r->addr + r->size; gap_end = 0; break; }
                if (r->addr > at && r->addr < gap_end) gap_end = r->addr;
            }
            if (!gap_end || at >= end) continue;  // (inside a mapping: past it)
            memset((void *)at, 0, gap_end - at);
            region_add(at, gap_end - at, 0x7, 3);
            at = gap_end;
        }
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        break;
    }
    case 0x2D: {  // UnmapPhysicalMemory(addr, size): every physical mapping in the range (MapPhysicalMemory may have made several)
        pthread_mutex_lock(&mem_lock);
        for (int i = 0; i < nregions;) {
            Region *r = &regions[i];
            if (r->type == 0x7 && r->addr >= x[0] && r->addr + r->size <= x[0] + x[1]) region_remove(r->addr);
            else i++;
        }
        window_unmapped(x[0], x[1]);
        pthread_mutex_unlock(&mem_lock);
        x[0] = R_OK;
        break;
    }
    case 0x32: case 0x33: {  // SetThreadActivity(handle, activity) / GetThreadContext3(out, handle)
        KObject *o = handle_get((uint32_t)(imm == 0x32 ? x[0] : x[1]));
        if (!o || o->type != KOBJ_THREAD) { x[0] = 0xE401; break; }  // (invalid handle)
        KThread *th = (KThread *)o;
        x[0] = imm == 0x32 ? set_thread_activity(th, x[1]) : get_thread_context(x[0], th);
        break;
    }
    case 0x34: x[0] = svc_wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: x[0] = svc_signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    case 0x45: {  // CreateEvent -> w1 writable, w2 readable
        KObject *ev = calloc(1, sizeof *ev);
        ev->type = KOBJ_EVENT;
        x[0] = R_OK;
        x[1] = kernel_new_handle(ev);
        x[2] = kernel_new_handle(ev);
        if (ENV("LARECOMP_PROF_SVC")) LOG("[evt] guest w=%llx r=%llx lr=%llx\n", (unsigned long long)x[1], (unsigned long long)x[2], (unsigned long long)x[30]);
        break;
    }
    default:
        FATAL("unimplemented svc 0x%x at %llx (x0=%llx x1=%llx x2=%llx)\n", imm, pc, x[0], x[1], x[2]);
    }
}

// Reboot, step 1: stop every guest thread (see rt_unwind_point) and join it. `idle` keeps the window responsive.
void kernel_stop_threads(void (*idle)(void)) {
    g_rt_unwind = 1;
    uint64_t t0 = plat_now_ns(), logged = t0;
    for (;;) {
        int live = 0;
        klock_lock();
        for (KThread *t = g_threads; t; t = t->anext)
            if (t->started && !t->finished) { live++; wake(t); }
        kc_broadcast(&g_nothread_cond);
        klock_unlock();
        if (!live) break;
        uint64_t now = plat_now_ns();
        if (now - logged > 3000000000ull) {  // (a thread that never reaches a safe point: who and where)
            logged = now;
            LOG("[reboot] still waiting for %d guest threads after %llums:\n", live, (unsigned long long)((now - t0) / 1000000));
            for (KThread *t = g_threads; t; t = t->anext)
                if (t->started && !t->finished)
                    LOG("[reboot]   thread %llu (entry %llx) pc %llx lr %llx wait %d sync %d\n", (unsigned long long)t->id,
                        (unsigned long long)t->entry, (unsigned long long)t->cpu.pc, (unsigned long long)t->cpu.x[30],
                        t->wait_kind, t->in_sync_wait);
        }
        if (idle) idle();
        usleep(2000);
    }
    int n = 0;
    for (KThread *t = g_threads; t; t = t->anext)
        if (t->started) {
#ifdef _WIN32
            if (!guest_thread_join(t->host)) FATAL("Could not join a game thread.\n");
#else
            pthread_join(t->host, NULL);
#endif
            n++;
        }
    LOG("[reboot] %d guest threads stopped in %llums\n", n, (unsigned long long)((plat_now_ns() - t0) / 1000000));
}

// (diagnostics) every guest thread and what it waits on, with the guest frame chain (x29 / x30 pairs on the guest
// stack: the game function that waits). Doesn't wait for g_klock: a hang may hold it (then says so).
void kernel_dump_threads(const char *prefix) {
    bool locked = false;
    for (int i = 0; i < 100 && !(locked = klock_trylock()); i++) usleep(1000);
    if (!locked) LOG("%s g_klock held for 100+ ms: read without it\n", prefix);
    static const char *const kinds[] = {"-", "mutex", "condvar", "arbiter"};
    extern const char *hle_name_at(uint64_t pc);
    uint64_t now = plat_now_ns();
    for (KThread *t = g_threads; t; t = t->anext) {
        if (!t->started || t->finished) continue;
        bool waiting = t->wait_kind != WAIT_NONE || t->in_sync_wait;
        const char *hle = hle_name_at(t->cpu.pc);  // (pc: the last call through dispatch; an HLE one: its name)
        // (paused: svcSetThreadActivity - asked, and parked at a safe point or in an svc)
        if (t->suspend_req || t->parked)
            LOG("%s thread %llu: PAUSED (asked %d, parked %d, in svc %d)\n", prefix, (unsigned long long)t->id,
                t->suspend_req, t->parked, __atomic_load_n(&t->in_svc, __ATOMIC_RELAXED));
        LOG("%s thread %llu h %x prio %d core %d entry %llx pc %llx%s%s%s lr %llx wait %s addr %llx mutex %llx tag %x%s%s for %llu ms\n",
            prefix, (unsigned long long)t->id, t->handle, t->prio, t->core, (unsigned long long)t->entry,
            (unsigned long long)t->cpu.pc, hle ? " (" : "", hle ? hle : "", hle ? ")" : "", (unsigned long long)t->cpu.x[30],
            (unsigned)t->wait_kind < 4 ? kinds[t->wait_kind] : "?", (unsigned long long)t->wait_addr,
            (unsigned long long)t->wait_mutex, t->wait_tag,
            t->in_sync_wait ? " in WaitSynchronization" : "", t->cancel ? " (cancel pending)" : "",
            waiting ? (unsigned long long)((now - t->wait_since) / 1000000) : 0ull);
        if (t->wait_kind == WAIT_CONDVAR || t->wait_kind == WAIT_MUTEX) {
            uint64_t m = t->wait_kind == WAIT_CONDVAR ? t->wait_mutex : t->wait_addr;
            LOG("%s   mutex word %x%s\n", prefix, *(volatile uint32_t *)(uintptr_t)m,
                t->wait_kind == WAIT_CONDVAR ? "" : " (waiting to be handed it)");
        }
        for (int i = 0; t->in_sync_wait && i < t->sync_count && i < 8; i++) {
            uint32_t h = ((const uint32_t *)(uintptr_t)t->sync_handles)[i];
            KObject *o = h > 0x100 && h - 0x100 < MAX_HANDLES ? handles[h - 0x100] : NULL;
            LOG("%s   handle %x type %d%s\n", prefix, h, o ? (int)o->type : 0, o && o->signaled ? " signaled" : "");
        }
        uint64_t fp = t->cpu.x[29];  // guest frames: [fp] = caller's fp, [fp + 8] = return address
        for (int i = 0; i < 12 && fp >= STACK_BASE && fp < STACK_BASE + STACK_SIZE && !(fp & 15); i++) {
            LOG("%s   frame %d: lr %llx\n", prefix, i, (unsigned long long)*(uint64_t *)(uintptr_t)(fp + 8));
            uint64_t up = *(uint64_t *)(uintptr_t)fp;
            if (up <= fp) break;
            fp = up;
        }
        if (getenv("LARECOMP_HANG_REGS")) {  // (debug) LARECOMP_HANG_REGS=1: the registers as the wait left them
            for (int r = 0; r < 31; r += 4)
                LOG("%s   x%-2d %llx %llx %llx %llx\n", prefix, r, (unsigned long long)t->cpu.x[r],
                    (unsigned long long)t->cpu.x[r + 1 < 31 ? r + 1 : 30], (unsigned long long)t->cpu.x[r + 2 < 31 ? r + 2 : 30],
                    (unsigned long long)t->cpu.x[r + 3 < 31 ? r + 3 : 30]);
            LOG("%s   sp %llx\n", prefix, (unsigned long long)t->cpu.sp);
        }
    }
    // (debug) LARECOMP_HANG_FINDPTR=<hex value>[;<hex value>...]: the 8-byte words equal to each within 16 MB of it
    // (what points to an object: a semaphore's owner); LARECOMP_HANG_MEM=<hex addr>,<hex len>;...: guest memory. Both
    // in the [hang] dump.
    for (const char *p = getenv("LARECOMP_HANG_FINDPTR"); p && *p;) {
        char *after;
        unsigned long long v = strtoull(p, &after, 16);
        if (after == p) break;
        uint64_t lo = v > GUEST_LO + 0x1000000 ? (v - 0x1000000) & ~7ull : GUEST_LO, hi = v + 0x1000000 < GUEST_HI ? v + 0x1000000 : GUEST_HI;
        int found = 0;
        for (int i = 0; i < nregions && found < 16; i++) {  // (only mapped regions: a stray touch would commit memory)
            uint64_t a = regions[i].addr > lo ? regions[i].addr : lo, e = regions[i].addr + regions[i].size;
            for (e = e < hi ? e : hi; a + 8 <= e && found < 16; a += 8)
                if (*(const uint64_t *)(uintptr_t)a == v) LOG("%s ptr to %llx at %llx\n", prefix, v, (unsigned long long)a), found++;
        }
        p = *after == ';' ? after + 1 : after;
    }
    if (getenv("LARECOMP_HANG_MEM")) {
        const char *p = getenv("LARECOMP_HANG_MEM");
        unsigned long long a, n;
        int used;
        while (sscanf(p, "%llx,%llx%n", &a, &n, &used) == 2) {
            for (unsigned long long o = 0; o < n && a + o >= GUEST_LO && a + o + 16 <= GUEST_HI; o += 16) {
                const uint32_t *w = (const uint32_t *)(uintptr_t)(a + o);
                LOG("%s mem %llx: %08x %08x %08x %08x\n", prefix, a + o, w[0], w[1], w[2], w[3]);
            }
            p += used;
            if (*p != ';') break;
            p++;
        }
    }
    {   // the kernel trace: oldest first
        static const char *const kn[] = {"cv-wait", "cv-wait-end", "cv-signal", "arb-lock", "arb-lock-end", "arb-unlock"};
        uint64_t n = __atomic_load_n(&ktrace_n, __ATOMIC_RELAXED), first = n > KTRACE_N ? n - KTRACE_N : 0;
        LOG("%s kernel trace, last %llu of %llu (ms before now; words before -> after):\n", prefix,
            (unsigned long long)(n - first), (unsigned long long)n);
        for (uint64_t i = first; i < n; i++) {
            const KTrace *e = &ktrace[i % KTRACE_N];
            long long ago = (long long)(now - e->ns) / 1000000;
            switch (e->kind) {
            case KT_WAIT: LOG("%s  -%lld t%llu cv-wait key %llx (%x) mutex %llx %x -> %x\n", prefix, ago,
                              (unsigned long long)e->tid, (unsigned long long)e->addr, e->w0, (unsigned long long)e->addr2,
                              e->w1, e->w2); break;
            case KT_WAIT_END: LOG("%s  -%lld t%llu cv-wait-end key %llx (%x) mutex %llx (%x) r %x\n", prefix, ago,
                                  (unsigned long long)e->tid, (unsigned long long)e->addr, e->w0, (unsigned long long)e->addr2,
                                  e->w1, e->arg); break;
            case KT_SIGNAL: LOG("%s  -%lld t%llu cv-signal key %llx %x -> %x count %d woke %u\n", prefix, ago,
                                (unsigned long long)e->tid, (unsigned long long)e->addr, e->w0, e->w1, (int)e->arg, e->w2); break;
            default: LOG("%s  -%lld t%llu %s mutex %llx %x -> %x owner %x tag/r %x\n", prefix, ago, (unsigned long long)e->tid,
                         kn[e->kind < 6 ? e->kind : 0], (unsigned long long)e->addr, e->w0, e->w1, e->w2, e->arg);
            }
        }
    }
    if (locked) klock_unlock();
}

// The hang dump, one facility for the whole runtime. LARECOMP_HANG_DUMP=<s> (default 30, 0 off), checked every
// second from the main guest thread's start:
// - the main guest thread in one kernel wait that long (startup hangs on Windows with few cores leave no other trace)
// - the renderer's own checks (runtime/nvn/rqueue.c, kernel_hang_hooks): no frame presented twice that long after the
//   GPU device setup, presenting stopped that long, or one noted host wait (GPU fence, queue, nextDrawable /
//   vkAcquire...) that long
// -> "[hang]" lines: why, the renderer's state (render thread queue, what each noted thread waits on), every guest
// thread with its kernel wait and guest frames, and the kernel trace. At most 6 dumps per run.
static bool (*hang_check_fn)(uint64_t limit_ns, char *why, size_t n);
static void (*hang_state_fn)(const char *prefix);
static bool (*hang_paused_fn)(void);  // the game deliberately stopped (iOS: the app in the background): no dump
void kernel_hang_hooks(bool (*check)(uint64_t limit_ns, char *why, size_t n), void (*state)(const char *prefix)) {
    __atomic_store_n(&hang_state_fn, state, __ATOMIC_RELEASE);
    __atomic_store_n(&hang_check_fn, check, __ATOMIC_RELEASE);
}
void kernel_hang_paused_hook(bool (*paused)(void)) { __atomic_store_n(&hang_paused_fn, paused, __ATOMIC_RELEASE); }
static void *hang_watch(void *arg) {
    uint64_t s = (uint64_t)(uintptr_t)arg, dumped_since = 0;
    int resumed = 0;
    for (int dumps = 0; dumps < 6;) {
        sleep(1);
        bool (*paused)(void) = __atomic_load_n(&hang_paused_fn, __ATOMIC_ACQUIRE);
        if (paused && paused()) { resumed = 2; continue; }  // (every wait is long then: not a hang)
        if (resumed) { resumed--; continue; }  // (just back: the waits still carry start times from before the pause)
        char why[256];
        int n = 0;
        klock_lock();
        KThread *m = g_main_thread;  // (the current boot's: kernel_reset clears it)
        uint64_t since = m ? m->wait_since : 0, now = plat_now_ns();
        bool stuck = m && m->started && !m->finished && (m->wait_kind != WAIT_NONE || m->in_sync_wait) && since < now &&
                     now - since >= s * 1000000000ull && since != dumped_since;
        klock_unlock();
        if (stuck) {
            n = snprintf(why, sizeof why, "main guest thread in one kernel wait for %llu s", (unsigned long long)s);
            dumped_since = since;
        }
        bool (*check)(uint64_t, char *, size_t) = __atomic_load_n(&hang_check_fn, __ATOMIC_ACQUIRE);  // (every second: it keeps its own "reported" state)
        if (check && check(s * 1000000000ull, why + n + (n ? 2 : 0), sizeof why - (size_t)n - 2)) {
            if (n) why[n] = ';', why[n + 1] = ' ';
            n = 1;
        }
        if (!n) continue;
        LOG("[hang] ===== %s =====\n", why);
        void (*state)(const char *) = __atomic_load_n(&hang_state_fn, __ATOMIC_ACQUIRE);
        if (state) state("[hang]");
        kernel_dump_threads("[hang]");
        LOG("[hang] =====\n");
        dumps++;
    }
    return NULL;
}

// Reboot, step 2 (threads stopped): a fresh kernel. Kernel objects are leaked rather than freed: host statics
// can still point at some (vi.c's vsync event, signalled by its host timer thread).
void kernel_reset(void) {
    klock_lock();
    for (KThread *t = g_threads, *next; t; t = next) {
        next = t->anext;
        kc_destroy(&t->cond);
        free(t);
    }
    g_threads = NULL;
    g_main_thread = NULL;
    g_waitlist = NULL;
    g_syncwaiters = NULL;
    memset(handles, 0, sizeof handles);
    nregions = 0;
    heap_size = 0;
    // (main.c's reboot decommits the whole window next: a block marked committed would be imported as reserved pages)
    memset(window_committed, 0, sizeof window_committed);
    memset(window_kept, 0, sizeof window_kept);
    window_whole = false;
    tls_used = 0;
    next_thread_id = 0x50;
    g_rt_unwind = 0;
    klock_unlock();
}

void kernel_init(void) {
    // Reserve the heap, alias, stack, and TLS regions.
    region_add(TLS_BASE, TLS_SIZE, 0xC, 3);
    for (int i = 0; i < g_nmodules; i++) {
        Module *m = &g_modules[i];
        region_add(m->base + m->text_off, m->ro_off - m->text_off, 3, 5);
        region_add(m->base + m->ro_off, m->data_off - m->ro_off, 3, 1);
        region_add(m->base + m->data_off, m->size - m->data_off, 4, 3);
    }
}

KEvent *kernel_create_event_pair(uint32_t *w, uint32_t *r) {
    KObject *ev = calloc(1, sizeof *ev);
    ev->type = KOBJ_EVENT;
    *w = kernel_new_handle(ev);
    *r = kernel_new_handle(ev);
    if (ENV("LARECOMP_PROF_SVC")) { const char *s = plat_symbol((uint64_t)(uintptr_t)__builtin_return_address(0), NULL); LOG("[evt] hle w=%x r=%x from %s\n", *w, *r, s ? s : "?"); }
    return ev;
}

KSharedMem *kernel_create_shared_memory(uint64_t size, void (*on_map)(KSharedMem *), uint32_t *handle) {
    KSharedMem *s = calloc(1, sizeof *s);
    s->obj.type = KOBJ_SHMEM;
    s->size = size;
    s->on_map = on_map;
    *handle = kernel_new_handle(&s->obj);
    return s;
}
