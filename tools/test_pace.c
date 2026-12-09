// Frame pacing's measurements (runtime/nvn/pace.c) replayed against simulated frames: no game files, no window.
// Build + run: tools/test_pace.py (prints each case's count over time; exits non-zero when a case misbehaves).
// What is checked is pace_cpu_frames(): the frames of the last 60 the CPU alone made slow, which Dynamic resolution
// doesn't step down for (output_scale.c). A frame: the game thread works cpu ms and waits wait ms (busy, not CPU time),
// the render thread render ms, the GPU gpu ms (side by side: the frame is ready at the latest of them), then it is
// shown at the next vsync (60 Hz). Time is simulated (plat_now_ns / plat_sleep_until_ns): a case runs in milliseconds.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/nvn/pace.h"

extern int pace_cpu_frames(void);  // (pace.c: output_scale.c declares it where it uses it)

// ---- what pace.c reads
#define VSYNC_NS 16666667ull
static uint64_t t_ns = 1000000000ull, cpu_ns, gpu_total_ns, render_cpu_ns;
__thread uint64_t g_blocked_ns, g_rq_wait_ns, g_rq_lock_ns, g_submit_ns, g_gpu_wait_ns, g_present_ns, g_hooks_ns;
volatile uint64_t g_vsync_count, g_vsync_ns;
static void vsyncs(void) { g_vsync_count = t_ns / VSYNC_NS, g_vsync_ns = g_vsync_count * VSYNC_NS; }
uint64_t plat_now_ns(void) { return t_ns; }
void plat_sleep_until_ns(uint64_t t) { if (t > t_ns) t_ns = t; vsyncs(); }
uint64_t plat_thread_cpu_ns(void) { return cpu_ns; }
uint64_t rq_render_cpu_ns(void) { return render_cpu_ns; }  // (0: no render thread)
int64_t pace_gpu_ns(void) { return (int64_t)gpu_total_ns; }
void slow_frame_present(uint64_t now, uint64_t gcpu) { (void)now, (void)gcpu; }

// ---- cases
typedef struct { double cpu, gpu, stall, wait, render; } Frame;
typedef struct {
    const char *name;
    double secs;
    void (*frame)(double t, int n, Frame *f);  // this frame's work (t: seconds in, n: frame number)
    int end_lo, end_hi;  // pace_cpu_frames() at the end: within these
    int most;            // ... and never over this
    double mark_t;       // > 0: at this time (s) ...
    int mark_hi;         // ... at most this
} Case;

static uint64_t rng = 9;
static double noise(double amp) { rng = rng * 6364136223846793005ull + 1442695040888963407ull; return ((rng >> 33) / (double)(1ull << 31) * 2 - 1) * amp; }

// #310: a GPU-bound machine at 20 ms a frame (shown late every frame): the GPU's, none counted
static void gpu20(double t, int n, Frame *f) { f->cpu = 4 + noise(1), f->gpu = 20 + noise(1); }
// #40: a CPU-bound machine, the game thread 20 ms a frame: every frame counted
static void cpu20(double t, int n, Frame *f) { f->cpu = 20 + noise(2), f->gpu = 8 + noise(1); }
// the render thread 20 ms a frame, the game thread 4: the CPU's too
static void render20(double t, int n, Frame *f) { f->cpu = 4 + noise(1), f->render = 20 + noise(2), f->gpu = 8 + noise(1); }
// the game thread busy because it waits on a GPU a frame behind (fence 13 ms, CPU 4.5): the GPU's, none counted
static void gpu_fence(double t, int n, Frame *f) { f->cpu = 4.5 + noise(1), f->wait = 13, f->gpu = 17 + noise(1); }
// a light machine with hitches every 2 s, each signalled (a door jump with a 150 ms stall, a save commit, a render scale
// change) and followed by slow CPU frames for 0.9 s (the next area's first frames): left out, none counted
static void hitches(double t, int n, Frame *f) {
    f->cpu = 4.5 + noise(1.5), f->gpu = 11.5 + noise(1.5);
    static int last_k = -1;
    int k = (int)(t / 2.0);
    if (t > 1 && k != last_k) {
        last_k = k;
        static const char *why[] = {"a door jump", "a save commit", "a render scale change"};
        pace_hitch(why[k % 3]);
        if (k % 3 == 0) f->stall = 150;
    }
    if (t > 1 && fmod(t, 2.0) < 0.9) f->cpu = 20 + noise(2);
}
// a 50 ms stall nothing signals every 2 s on a light machine: the one frame counted, never more
static void lone_stalls(double t, int n, Frame *f) {
    f->cpu = 4.5 + noise(1.5), f->gpu = 11.5 + noise(1.5);
    static int last_k = -1;
    int k = (int)(t / 2.0);
    if (k > 0 && k != last_k) last_k = k, f->stall = 50;
}
// the game thread 20 ms a frame for 10 s, then 4: back to none
static void cpu20_then_light(double t, int n, Frame *f) {
    if (t < 10) cpu20(t, n, f);
    else gpu20(t, n, f), f->gpu = 8;
}
// the game thread 20 ms a frame, the user changes a setting at 10 s: the count starts over, a second left out
static void cpu20_setting(double t, int n, Frame *f) {
    cpu20(t, n, f);
    static bool done;
    if (t >= 10 && !done) done = true, pace_settings_changed("resolution");
}

static const Case cases[] = {
    {"GPU 20 ms a frame, the game thread 4 ms: none counted", 20, gpu20, 0, 0, 0},
    {"the game thread 20 ms a frame: all counted", 20, cpu20, 60, 60, 60},
    {"the render thread 20 ms a frame: all counted", 20, render20, 60, 60, 60},
    {"the game thread waiting on the GPU (fence 13 ms, CPU 4.5): none counted", 20, gpu_fence, 0, 0, 0},
    {"signalled hitches every 2 s, each followed by slow CPU frames for 0.9 s: left out", 30, hitches, 0, 0, 0},
    {"a 50 ms stall nothing signals every 2 s: the one frame at most", 30, lone_stalls, 0, 1, 1},
    {"the game thread 20 ms for 10 s, then light: back to none", 20, cpu20_then_light, 0, 0, 60, 11.5, 0},
    {"the game thread 20 ms, a setting changed at 10 s: starts over", 20, cpu20_setting, 60, 60, 60, 10.9, 0},
};

static int run(const Case *c) {
    rng = 9;
    vsyncs();
    int n = 0, most = 0, at_mark = -1, shown_s = 0;
    double start = t_ns / 1e9;
    printf("%s\n ", c->name);
    while (t_ns / 1e9 - start < c->secs) {
        double t = t_ns / 1e9 - start;
        Frame f = {0};
        c->frame(t, n++, &f);
        double cpu = f.cpu + f.stall;
        uint64_t t0 = t_ns;
        cpu_ns += (uint64_t)(cpu * 1e6);
        render_cpu_ns += (uint64_t)(f.render * 1e6);
        t_ns += (uint64_t)((cpu + f.wait) * 1e6);
        double work = cpu + f.wait;
        if (f.render > work) work = f.render;
        if (f.gpu > work) work = f.gpu;
        uint64_t ready = t0 + (uint64_t)(work * 1e6);
        gpu_total_ns += (uint64_t)(f.gpu * 1e6);
        uint64_t shown = (ready / VSYNC_NS + 1) * VSYNC_NS;  // (the next vsync: waited for idle)
        if (shown > t_ns) g_blocked_ns += shown - t_ns;
        t_ns = shown;
        vsyncs();
        pace_frame();
        int k = pace_cpu_frames();
        if (k > most) most = k;
        double now = t_ns / 1e9 - start;
        if (c->mark_t > 0 && at_mark < 0 && now >= c->mark_t) at_mark = k;
        if ((int)now >= shown_s + 2) shown_s = (int)now, printf(" %ds:%d", shown_s, k);
    }
    int end = pace_cpu_frames();
    bool ok = end >= c->end_lo && end <= c->end_hi && most <= c->most && (c->mark_t <= 0 || (at_mark >= 0 && at_mark <= c->mark_hi));
    printf("\n  %s: %d at the end, %d at most", ok ? "ok" : "FAILED", end, most);
    if (c->mark_t > 0) printf(", %d at %.1f s", at_mark, c->mark_t);
    printf("\n");
    return ok;
}

int main(int argc, char **argv) {
    int ncases = (int)(sizeof cases / sizeof *cases);
    if (argc < 2) { printf("%d\n", ncases); return 0; }  // (the runner: each case in its own process - pace.c's state)
    int i = atoi(argv[1]);
    if (i < 0 || i >= ncases) return 2;
    return run(&cases[i]) ? 0 : 1;
}
