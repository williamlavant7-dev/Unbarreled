// Frame pacing's measurements, shared by the Metal (metal.m) and Vulkan (vulkan/device.c) presents: each presented
// frame calls pace_frame() on the presenting thread. Each frame's period, busy time (present to present, minus the time
// the presenting thread was blocked in kernel waits, sleeps and the window's image), the game and render threads' CPU
// time and the GPU's go to Show FPS's advanced information (pace_hud), the stats line (pace_frames_over), frame
// generation (pace_gpu_frame_ms: interp.c) and Dynamic resolution (pace_cpu_frames: output_scale.c).
// Nothing is held here: DKCR paces itself, a frame that misses a vsync is shown at the next one. (LAS Recomp held Link's
// Awakening in its 30 fps mode from here, through that game's frame controller. DKCR has no such mode, yet the hold was
// still taken, and it never ended - its way back waited for a gameplay scene DKCR never reports - while Dynamic
// resolution and frame generation treated every frame from then on as one at 30.)
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../rt.h"
#include "hud_stats.h"
#include "pace.h"
#include "slowframe.h"

#define PACE_GRACE_NS 1000000000ull
#define PACE_CPU_MS 16.2  // a frame the CPU alone made slow: the game thread's or the render thread's time over this
extern __thread uint64_t g_blocked_ns;  // kernel.c: this thread's time blocked in waits / sleeps
static uint64_t stat_pace_over;
static int ncpu;  // frames of the last 60 over by CPU time
int pace_cpu_frames(void) { return ncpu; }

// Any thread: a one-off stall (a load, a save commit, a render scale change...) - the next PACE_GRACE_NS of frames don't
// count toward pace_cpu_frames (a load's slow frames aren't the CPU's steady load).
static uint64_t hitch_at;
void pace_hitch(const char *why) {
    (void)why;
    __atomic_store_n(&hitch_at, plat_now_ns(), __ATOMIC_RELEASE);
}

// Any thread: a user setting changed the GPU's load (what: "resolution", "upscaler", "anti-aliasing", "FPS target"):
// what was counted under the old load starts over on the next frame.
static int reset_counts;
void pace_settings_changed(const char *what) {
    pace_hitch(what);
    __atomic_store_n(&reset_counts, 1, __ATOMIC_RELEASE);
#ifndef PACE_TEST
    extern void interp_budget_reset(void);  // (frame interpolation's GPU budget: interp.c)
    interp_budget_reset();
#endif
}

uint64_t pace_frames_over(void) {
    uint64_t n = stat_pace_over;
    stat_pace_over = 0;
    return n;
}

// LARECOMP_SPIKE_MS=<ms> [LARECOMP_SPIKE_EVERY=<frames>, default 60]: the presenting (game) thread sleeps that long
// every that many frames from frame 2700 on (in play after a scripted load): a CPU-side hitch with the GPU idle
// (dynamic resolution tests). LARECOMP_SPIKE_FROM / LARECOMP_SPIKE_UNTIL=<frame>: other first / last frames (with
// EVERY=1: a machine too slow for 60 for a while). LARECOMP_SPIKE_IDLE=1: the sleep counts as idle (blocked), as a wait
// for the GPU's frame through the window's image does - frames shown late with a short busy time (a GPU-bound machine).
static void spike_test(void) {
    static long ms = -1, every, frame, from, until, idle;
    if (ms < 0) {
        idle = getenv("LARECOMP_SPIKE_IDLE") && atoi(getenv("LARECOMP_SPIKE_IDLE"));
        ms = getenv("LARECOMP_SPIKE_MS") ? atol(getenv("LARECOMP_SPIKE_MS")) : 0;
        every = getenv("LARECOMP_SPIKE_EVERY") ? atol(getenv("LARECOMP_SPIKE_EVERY")) : 60;
        if (every < 1) every = 60;
        from = getenv("LARECOMP_SPIKE_FROM") ? atol(getenv("LARECOMP_SPIKE_FROM")) : 2700;
        until = getenv("LARECOMP_SPIKE_UNTIL") ? atol(getenv("LARECOMP_SPIKE_UNTIL")) : 0;
    }
    if (ms > 0 && ++frame > from && (!until || frame <= until) && frame % every == 0) {
        uint64_t t0 = plat_now_ns();
        plat_sleep_until_ns(t0 + (uint64_t)ms * 1000000);
        if (idle) g_blocked_ns += plat_now_ns() - t0;
    }
}

// Show advanced information (hud_stats.h): each game frame's time, and the threads' and the GPU's busy share of it
static struct {
    uint64_t frames;
    double fps, cpu_game, cpu_render, gpu, work;
    float ms[HUD_FRAMES];
    int n, at;  // (a ring: the next slot)
} hud = {.cpu_render = -1, .gpu = -1};
static void hud_note(uint64_t p, uint64_t tc, uint64_t rc, bool render, double gpu_ms) {
    if (!p || p > 1000000000ull) return;  // (the first frame, or after a stop: no period)
    double ms = p / 1e6, k = 0.05;  // (the same ~20-frame average as the GPU time's)
    hud.frames++;
    hud.ms[hud.at] = (float)ms, hud.at = (hud.at + 1) % HUD_FRAMES;
    if (hud.n < HUD_FRAMES) hud.n++;
    double fps = 1000 / ms, cg = 100.0 * tc / p, cr = 100.0 * rc / p;
    hud.fps = hud.fps > 0 ? hud.fps + (fps - hud.fps) * k : fps;
    hud.cpu_game = hud.frames > 1 ? hud.cpu_game + (cg - hud.cpu_game) * k : cg;
    hud.cpu_render = !render ? -1 : hud.cpu_render >= 0 ? hud.cpu_render + (cr - hud.cpu_render) * k : cr;
    if (gpu_ms >= 0) {
        double g = 100 * gpu_ms / ms;
        hud.gpu = hud.gpu >= 0 ? hud.gpu + (g - hud.gpu) * k : g;
    }
    // what the frame took to make, without the wait for the display: the slowest of the three (they run side by side)
    double work = tc / 1e6;
    if (render && rc / 1e6 > work) work = rc / 1e6;
    if (gpu_ms > work) work = gpu_ms;
    hud.work = hud.frames > 1 ? hud.work + (work - hud.work) * k : work;
}
void pace_hud(PaceHud *h) {
    h->frames = hud.frames, h->fps = hud.fps, h->n = hud.n;
    for (int i = 0; i < hud.n; i++) h->frame_ms[i] = hud.ms[(hud.at - hud.n + i + HUD_FRAMES) % HUD_FRAMES];
    h->cpu_game = hud.cpu_game, h->cpu_render = hud.cpu_render, h->gpu = hud.gpu, h->work_ms = hud.work;
}

// The game's own GPU time per frame (pace_frame's moving average, ms; -1: no GPU timer) - frame interpolation's
// in-betweens get what is left of a frame (metal.m ip_present)
static double gpu_avg = -1;
double pace_gpu_frame_ms(void) { return gpu_avg; }

void pace_frame(void) {
    spike_test();
    static uint64_t last, last_wait;
    static uint8_t over[60];  // (the last 60 frames: over by CPU time)
    static int idx;
    static double rc_avg;     // the render thread's CPU time per frame, moving average (~20 frames; a period holds more or
                              // less than one frame of its work)
    static uint64_t last_tcpu, last_rcpu;
    extern uint64_t rq_render_cpu_ns(void);  // rqueue.c: the render thread's CPU time so far (0: no render thread)
    uint64_t now = plat_now_ns(), w = g_blocked_ns, tcpu = plat_thread_cpu_ns(), rcpu = rq_render_cpu_ns();
    slow_frame_present(now, tcpu);  // (slowframe.c: the "[slow]" line of a frame over LARECOMP_SLOW_FRAME_MS)
    uint64_t p = now - last, wt = w - last_wait, tc = tcpu - last_tcpu, rc = rcpu - last_rcpu;
#ifndef PACE_TEST
    {   // (frame interpolation's replays on the render thread: extra images, not the game's frame)
        extern uint64_t interp_replay_ns(uint64_t now);
        static uint64_t last_rp;
        uint64_t rp = interp_replay_ns(now), drp = last_rp && rp > last_rp ? rp - last_rp : 0;
        last_rp = rp;
        rc = rc > drp ? rc - drp : 0;
    }
#endif
    bool first = !last;
    last = now, last_wait = w, last_tcpu = tcpu, last_rcpu = rcpu;
    // GPU time per frame (pace_gpu_ns: the backend's GPU timer, cumulative; -1 without one), moving average (~20 frames).
    // (A frame's GPU time is read a few frames late and in bursts: the average smooths that.)
    extern int64_t pace_gpu_ns(void);
    static int64_t last_gpu = -1;
    int64_t gpu = pace_gpu_ns();
    double gpu_ms = gpu >= 0 && last_gpu >= 0 && gpu >= last_gpu ? (gpu - last_gpu) / 1e6 : -1;
    last_gpu = gpu;
    if (__atomic_exchange_n(&reset_counts, 0, __ATOMIC_ACQ_REL)) ncpu = 0, memset(over, 0, sizeof over);
    if (first || p > 100000000ull) {  // (loading, a hitch: not a pace)
        if (!first) __atomic_store_n(&hitch_at, now, __ATOMIC_RELEASE);
        return;
    }
    double busy = (p > wt ? p - wt : 0) / 1e6;
    if (gpu_ms >= 0) gpu_avg = gpu_avg >= 0 ? gpu_avg + ((gpu_ms < 100 ? gpu_ms : 100) - gpu_avg) * 0.05 : gpu_ms;
    hud_note(p, tc, rc, rcpu != 0, gpu_ms);
    static int log = -1;  // LARECOMP_LOG_PACE=1: each frame's period, vsync wait and busy time
    if (log < 0) log = getenv("LARECOMP_LOG_PACE") != NULL;
    extern __thread uint64_t g_rq_wait_ns;  // rqueue.c: waits for the render thread (translation), counted as busy
    static uint64_t last_rq;
    uint64_t rqw = g_rq_wait_ns - last_rq;
    last_rq = g_rq_wait_ns;
    if (log) {  // (plus this thread's CPU time per frame and the render thread's: work, independent of waits; and where
                // this thread's frame went in the renderer's frontend - rqueue.h)
        extern __thread uint64_t g_rq_lock_ns, g_submit_ns, g_gpu_wait_ns, g_present_ns, g_hooks_ns;
        static uint64_t last_cpu, l_lock, l_sub, l_gpu, l_pres, l_hooks;
        uint64_t cpu = plat_thread_cpu_ns();
        LOG("[pace] period %.2f blocked %.2f busy %.2f ms (queue wait %.2f, cpu %.2f, render cpu %.2f, gpu %.2f, gpu wait %.2f, "
            "submit %.2f, present %.2f, hooks %.2f, lock %.2f)\n", p / 1e6, wt / 1e6, busy, rqw / 1e6,
            last_cpu ? (cpu - last_cpu) / 1e6 : 0.0, rc / 1e6, gpu_ms, (g_gpu_wait_ns - l_gpu) / 1e6, (g_submit_ns - l_sub) / 1e6,
            (g_present_ns - l_pres) / 1e6, (g_hooks_ns - l_hooks) / 1e6, (g_rq_lock_ns - l_lock) / 1e6);
        last_cpu = cpu;
        l_lock = g_rq_lock_ns, l_sub = g_submit_ns, l_gpu = g_gpu_wait_ns, l_pres = g_present_ns, l_hooks = g_hooks_ns;
    }
    stat_pace_over += busy > 16.2;
    // Over by CPU time: the game thread's CPU time for the frame, or the render thread's per frame - the CPU the limit,
    // which no resolution helps (Dynamic resolution doesn't step down for those frames)
    rc_avg = rc_avg ? rc_avg + (rc / 1e6 - rc_avg) * 0.05 : rc / 1e6;
    int c = tc / 1e6 > PACE_CPU_MS || (rcpu && rc_avg > PACE_CPU_MS);
    uint64_t ha = __atomic_load_n(&hitch_at, __ATOMIC_ACQUIRE);
    if (ha && (int64_t)(now - ha) < (int64_t)PACE_GRACE_NS) return;  // (within a hitch's grace: left out)
    ncpu += c - over[idx];
    over[idx] = (uint8_t)c;
    idx = (idx + 1) % 60;
}
