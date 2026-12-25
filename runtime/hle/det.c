// Determinism tests (netplay: the same inputs must give the same game on two PCs). Test hooks, on the game thread's
// present (vulkan/device.c present_hooks), each game frame:
//   LARECOMP_DET_AT=<frame>,<frame>,...  at those frames, a hash of every 64 KB of the game's writable memory
//                                        (kernel_data_regions) into <LARECOMP_DET_DIR>/mem_<frame>.txt, and the window
//                                        into det_<frame>.png - two runs' files compared show what drifted, and where
//   LARECOMP_DET_DIR=<dir>               (default build)
//   LARECOMP_DET_SYNC=1                  each frame waits for the game's other threads to block first (kernel.c
//                                        kernel_others_idle_wait): loads finish on the same frame every run
//   LARECOMP_DET_GAME=1                  each game frame (det_main_frame: on the game's main thread, between two of
//                                        its ticks): the game's tick, its random
//                                        seeds and a hash of every level object's frame (position) and active flag,
//                                        into <dir>/game.txt - what the game is, apart from how it's drawn. Scenes are
//                                        counted (a load empties the object list) and ticks from each one's start, as
//                                        LARECOMP_INPUT_LEVEL's frames are (hle/input.c), in scene LARECOMP_INPUT_SCENE
//                                        (default 3: the first level after the title and the world map)
// Always with either set: "[det] files read frames a-b" for each run of frames the game read its files (a load), so
// two runs' loads can be lined up.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"
#include "netplay.h"

extern uint64_t renderer_present_count(void);

_Atomic uint64_t g_romfs_reads;
extern int kernel_data_regions(uint64_t *addr, uint64_t *size, int max);
extern char g_window_shot_request[256];

static uint64_t hash_block(const uint64_t *p, size_t n) {  // (n words; a multiply-xor hash, fast over gigabytes)
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i] * 0xff51afd7ed558ccdull;
        h = (h << 31 | h >> 33) * 0xc4ceb9fe1a85ec53ull;
    }
    return h;
}

static void dump(const char *dir, uint64_t frame) {
    static uint64_t addr[1024], size[1024];
    int n = kernel_data_regions(addr, size, 1024);
    char path[600];
    snprintf(path, sizeof path, "%s/mem_%llu.txt", dir, (unsigned long long)frame);
    FILE *f = fopen(path, "w");
    if (!f) return;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        fprintf(f, "region %llx %llx\n", (unsigned long long)addr[i], (unsigned long long)size[i]);
        for (uint64_t o = 0; o < size[i]; o += 0x10000) {
            uint64_t len = size[i] - o < 0x10000 ? size[i] - o : 0x10000;
            fprintf(f, "%llx %016llx\n", (unsigned long long)(addr[i] + o),
                    (unsigned long long)hash_block((const uint64_t *)(uintptr_t)(addr[i] + o), (size_t)(len / 8)));
            total += len;
        }
    }
    fclose(f);
    snprintf(g_window_shot_request, sizeof g_window_shot_request, "%s/det_%llu.png", dir, (unsigned long long)frame);
    LOG("[det] frame %llu: %d regions, %llu MB hashed\n", (unsigned long long)frame, n, (unsigned long long)(total >> 20));
}

static void game_frame(void);

// The game's frames. Unity presents on a thread of its own (det_frame, at each present) while its main thread reads the
// clock and the controllers and runs the game's tick; that one is usually just past the present, but now and then a
// frame ahead (the render thread late). The clock moved with the presents then gave a main thread frame no time and the
// next two frames' (no tick, then two), on one PC and not the other: online, the same input on different ticks. The
// main thread reads player 1's controller once each frame (Unity's EarlyUpdate, after its TimeUpdate read the clock):
// det_main_frame counts the frames there, and the clock (kernel.c det_ticks), the sound clock (services/audio.c
// audio_det_frame), the state read each frame and online play's frames go by that count, on that thread between two
// ticks. While the main thread reads no controller (the boot, a load drawn without them), the presents count instead.
static _Atomic uint64_t g_main_frames, g_main_at, g_free_frames;
static _Atomic uint32_t g_present_thread;  // (Unity's render thread)
uint32_t det_present_thread(void) { return atomic_load(&g_present_thread); }
static pthread_mutex_t g_frame_lock = PTHREAD_MUTEX_INITIALIZER;
uint64_t det_clock_frame(void) { return atomic_load(&g_main_frames) + atomic_load(&g_free_frames); }
static void frame_work(void) {
    extern void audio_det_frame(uint64_t frame, int hz);
    extern int rt_frame_hz(void);
    pthread_mutex_lock(&g_frame_lock);
    audio_det_frame(det_clock_frame(), rt_frame_hz());  // (services/audio.c: under LARECOMP_DET_CLOCK with sound off, and online)
    game_frame();
    pthread_mutex_unlock(&g_frame_lock);
}
void det_main_frame(void) {  // (runtime/hle/input.c: the game reads player 1's controller)
    atomic_fetch_add(&g_main_frames, 1);
    atomic_store(&g_main_at, renderer_present_count());
    frame_work();
}

void det_frame(uint64_t frame) {
    extern uint32_t kernel_current_thread_handle(void);
    atomic_store(&g_present_thread, kernel_current_thread_handle());
    static int on = -1;
    static const char *at, *dir;
    if (on < 0) {
        at = getenv("LARECOMP_DET_AT"), dir = getenv("LARECOMP_DET_DIR");
        on = at || dir;
        if (!dir) dir = "build";
    }
    static int sync = -1;
    if (sync < 0) sync = getenv("LARECOMP_DET_SYNC") && atoi(getenv("LARECOMP_DET_SYNC"));
    if (sync) {
        extern bool kernel_others_idle_wait(int max_ms);
        static uint64_t timeouts;
        if (!kernel_others_idle_wait(2000) && (++timeouts, (timeouts & (timeouts - 1)) == 0))
            LOG("[det] frame %llu: a thread still running after 2 s (%llu times)\n", (unsigned long long)frame, (unsigned long long)timeouts);
    }
    extern void net_test_frame(void);
    net_test_frame();  // (netplay.c's LARECOMP_NET_TEST: connects once the game draws)
    if (frame > atomic_load(&g_main_at) + 2) {  // (the game's main thread not reading the controllers: by presents)
        atomic_fetch_add(&g_free_frames, 1);
        frame_work();
    }
    if (!on) return;
    static uint64_t last_reads, load_from, load_to;  // (the run of frames with file reads going on)
    uint64_t r = atomic_load(&g_romfs_reads);
    if (r != last_reads) {
        if (!load_from) load_from = frame;
        load_to = frame, last_reads = r;
    } else if (load_from && frame > load_to + 30) {  // (half a second without a read: that load is over)
        LOG("[det] files read frames %llu-%llu\n", (unsigned long long)load_from, (unsigned long long)load_to);
        load_from = 0;
    }
    for (const char *p = at; p && *p;) {
        if ((uint64_t)strtoull(p, NULL, 10) == frame) { dump(dir, frame); break; }
        p = strchr(p, ',');
        if (p) p++;
    }
}

// The game's state, read at each present (between two of its updates): dk3ds's fields, from the class layouts in the
// player's own game files' metadata (game_addresses/runtime_dkcr*.h: GA(GLOBALS_TICK) and the rest, both versions)
enum {
    SCRIPT_OBJECTS_INSTANCE = 0x18, SCRIPT_OBJECTS_LIST = 0x10,  // (cheats.c's: the level's IScriptObjects)
};
#define GLOBALS_TICK GA(GLOBALS_TICK)
#define GLOBALS_RANDOM_INFO GA(GLOBALS_RANDOM_INFO)
#define GLOBALS_SEEDS GA(GLOBALS_SEEDS)
#define SO_FRAME GA(SCRIPT_OBJECT_FRAME)
#define SO_ACTIVE GA(SCRIPT_OBJECT_ACTIVE)
static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
// Player k's IScriptObject (0: player 1), 0 if none: Globals g_all_player_list, the List the game's
// ScriptGetPlayer(index) reads (both versions)
static uint64_t player(uint64_t g, int k) {
    uint64_t l = g ? rd64(g + GA(GLOBALS_PLAYERS)) : 0, items = l ? rd64(l + 0x10) : 0;
    int32_t n = l ? *(volatile int32_t *)(uintptr_t)(l + 0x18) : 0;
    if (!items || k >= n || n > 16 || (uint64_t)n > rd64(items + 0x18)) return 0;
    return rd64(items + 0x20 + 8 * (uint64_t)k);
}
static uint64_t statics_of(uint64_t slot) {
    uint64_t k = rd64(slot);
    if (!k || (k & 1) || !*(volatile uint32_t *)(uintptr_t)(k + GA(CLASS_CCTOR_DONE))) return 0;
    return rd64(k + GA(CLASS_STATICS));
}

// (a scene: the level's object list from empty - the load between two - to empty again; its ticks counted from its
// first, as the game's own tick stops while it loads. Counted per boot: netplay's sessions start with one)
static uint64_t scene, scene_tick;
static int32_t last_n;
RT_ON_RESET(det_reset) { scene = scene_tick = 0, last_n = 0; }
bool det_in_scene(void) { return last_n != 0; }  // (services/audio.c: a scene, not a load, as the last frame found it)

// The game's random number state: Globals.g_random_info (its generators) and seeds, one after the other
static uint64_t globals(void) { return statics_of(GA(GLOBALS_CLASS_SLOT)); }
static void rng_arrays(uint64_t g, uint64_t arrs[2], uint64_t sizes[2]) {
    arrs[0] = rd64(g + GLOBALS_RANDOM_INFO), arrs[1] = rd64(g + GLOBALS_SEEDS);
    sizes[0] = arrs[0] && rd64(arrs[0] + 0x18) < 64 ? rd64(arrs[0] + 0x18) * 0x19c : 0;
    sizes[1] = arrs[1] && rd64(arrs[1] + 0x18) < 1024 ? rd64(arrs[1] + 0x18) * 4 : 0;
}
size_t det_rng_read(uint8_t *buf, size_t cap) {
    uint64_t g = globals(), arrs[2], sizes[2];
    if (!g) return 0;
    rng_arrays(g, arrs, sizes);
    size_t o = 0;
    for (int k = 0; k < 2; k++) {
        if (o + 8 + sizes[k] > cap) return 0;
        memcpy(buf + o, &sizes[k], 8), o += 8;
        if (sizes[k]) memcpy(buf + o, (const void *)(uintptr_t)(arrs[k] + 0x20), sizes[k]), o += sizes[k];
    }
    return o;
}
void det_rng_write(const uint8_t *buf, size_t len) {
    uint64_t g = globals(), arrs[2], sizes[2];
    if (!g) return;
    rng_arrays(g, arrs, sizes);
    size_t o = 0;
    for (int k = 0; k < 2; k++) {
        uint64_t sz;
        if (o + 8 > len) return;
        memcpy(&sz, buf + o, 8), o += 8;
        if (o + sz > len) return;
        if (sz == sizes[k] && sz) memcpy((void *)(uintptr_t)(arrs[k] + 0x20), buf + o, sz);
        o += sz;
    }
}

// The game, apart from how it's drawn: every level object's frame and flags, the gameplay random generators (game,
// ai, physics, relay, player - not graphics, sound or animation, which follow the drawing and the sound) and every
// Kong's position
void det_fingerprint(DetPrint *p) {
    memset(p, 0, sizeof *p);
    uint64_t g = globals();
    uint64_t so = statics_of(GA(SCRIPT_OBJECTS_CLASS_SLOT)), mgr = so ? rd64(so + SCRIPT_OBJECTS_INSTANCE) : 0;
    uint64_t list = mgr ? rd64(mgr + SCRIPT_OBJECTS_LIST) : 0, items = list ? rd64(list + 0x10) : 0;
    int32_t n = items ? *(volatile int32_t *)(uintptr_t)(list + 0x18) : 0;
    if (n < 0 || (items && (uint64_t)n > rd64(items + 0x18))) n = 0;
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (int32_t i = 0; i < n; i++) {
        uint64_t o = rd64(items + 0x20 + 8 * (uint64_t)i);
        if (!o) continue;
        h = hash_block((const uint64_t *)(uintptr_t)(o + SO_FRAME), 6) ^ (h * 0x100000001b3ull);
        h ^= (uint64_t)(*(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE) | *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE + 1) << 1) << (i & 31);
    }
    p->objs = h;
    if (!g) return;
    uint64_t ri = rd64(g + GLOBALS_RANDOM_INFO), rlen = ri ? rd64(ri + 0x18) : 0, rh = 0;
    static const int gameplay[] = {1, 2, 3, 5, 6};
    for (int k = 0; k < 5; k++)
        if ((uint64_t)gameplay[k] < rlen && rlen < 64)
            rh = rh * 0x100000001b3ull ^ hash_block((const uint64_t *)(uintptr_t)(ri + 0x20 + gameplay[k] * 0x19c + 4), 0x198 / 8);
    p->rng = rh;
    for (int k = 0; k < DET_KONGS; k++) {
        uint64_t o = player(g, k);
        if (!o) break;
        const volatile float *m = (const volatile float *)(uintptr_t)(o + SO_FRAME);
        for (int j = 0; j < 3; j++) p->kong[k][j] = m[9 + j];
        p->nkongs = (uint32_t)k + 1;
    }
}

static void game_frame(void) {
    static int on = -1;
    static FILE *out;
    static const char *level_input, *rng_test;
    static uint64_t level_scene;
    if (on < 0) {
        on = getenv("LARECOMP_DET_GAME") && atoi(getenv("LARECOMP_DET_GAME"));
        level_input = getenv("LARECOMP_INPUT_LEVEL"), rng_test = getenv("LARECOMP_DET_RNG");
        level_scene = getenv("LARECOMP_INPUT_SCENE") ? strtoull(getenv("LARECOMP_INPUT_SCENE"), NULL, 10) : 3;
        if (on) {
            const char *dir = getenv("LARECOMP_DET_DIR");
            char path[600];
            snprintf(path, sizeof path, "%s/game.txt", dir ? dir : "build");
            out = fopen(path, "w");
            LOG("[det] game log %s: %s\n", path, out ? "open" : "can't open");
        }
    }
    bool net = net_session();
    if (!out && !level_input && !net && !rng_test) return;  // (normal play: nothing to do)
    extern uint64_t renderer_present_count(void);
    extern void input_level_frame(uint64_t frame);
    extern void audio_det_scene_start(void);
    uint64_t g = statics_of(GA(GLOBALS_CLASS_SLOT));
    uint64_t so = statics_of(GA(SCRIPT_OBJECTS_CLASS_SLOT)), mgr = so ? rd64(so + SCRIPT_OBJECTS_INSTANCE) : 0;
    uint64_t list = mgr ? rd64(mgr + SCRIPT_OBJECTS_LIST) : 0, items = list ? rd64(list + 0x10) : 0;
    int32_t n = items ? *(volatile int32_t *)(uintptr_t)(list + 0x18) : 0;
    if (n < 0 || (items && (uint64_t)n > rd64(items + 0x18))) n = 0;
    uint32_t tick = g ? *(volatile uint32_t *)(uintptr_t)(g + GLOBALS_TICK) : 0;
    if (n && !last_n) scene++, scene_tick = tick, audio_det_scene_start();
    last_n = n;
    uint64_t st = n ? tick - scene_tick : 0;
    // LARECOMP_DET_RNG=save:<file> / load:<file>: the game's random number state (Globals.g_random_info, its
    // generators, and seeds) while each scene loads (its tick 0), written by one run and put in place by another - as
    // netplay's host would send its own at each level start. The state moves with every frame drawn, loads too, so
    // two runs - two PCs - reach a level with different ones.
    static int rng_mode = -1;
    static char rng_path[600];
    if (rng_mode < 0) {
        const char *e = getenv("LARECOMP_DET_RNG");
        rng_mode = !e ? 0 : !strncmp(e, "save:", 5) ? 1 : !strncmp(e, "load:", 5) ? 2 : 0;
        if (rng_mode) snprintf(rng_path, sizeof rng_path, "%s", e + 5);
    }
    if (rng_mode && n && st == 0 && g) {
        static uint8_t buf[65536];
        char path[700];
        snprintf(path, sizeof path, "%s.%llu", rng_path, (unsigned long long)scene);
        FILE *f = fopen(path, rng_mode == 1 ? "wb" : "rb");
        if (f && rng_mode == 1) fwrite(buf, 1, det_rng_read(buf, sizeof buf), f);
        else if (f) det_rng_write(buf, fread(buf, 1, sizeof buf, f));
        if (f) fclose(f);
    }
    if (net) {  // online play (netplay.c): in step with the friend's game, frame by frame of each scene
        NetScene ns = {scene, (uint32_t)n, st, n != 0};
        net_frame(&ns);
    }
    if (level_input && n && scene == level_scene) input_level_frame(st);
    if (!out) return;
    uint64_t h = 0x9e3779b97f4a7c15ull;
    int active = 0;
    for (int32_t i = 0; i < n; i++) {
        uint64_t o = rd64(items + 0x20 + 8 * (uint64_t)i);
        if (!o) continue;
        h = hash_block((const uint64_t *)(uintptr_t)(o + SO_FRAME), 6) ^ (h * 0x100000001b3ull);
        uint8_t a = *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE), d = *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE + 1);
        h ^= (uint64_t)(a | d << 1) << (i & 31);
        active += a;
    }
    // LARECOMP_DET_OBJS=<scene>:<from>-<to>: each object of the scene at those ticks (its editor id, script, active,
    // frame) into <dir>/objs.txt, to find the one that differs
    static long ob_scene = -1, ob_from, ob_to;
    static FILE *ob_out;
    if (ob_scene == -1) {
        const char *e = getenv("LARECOMP_DET_OBJS");
        ob_scene = e ? -2 : -3;
        if (e && sscanf(e, "%ld:%ld-%ld", &ob_scene, &ob_from, &ob_to) == 3) {
            const char *dir = getenv("LARECOMP_DET_DIR");
            char path[600];
            snprintf(path, sizeof path, "%s/objs.txt", dir ? dir : "build");
            ob_out = fopen(path, "w");
        }
    }
    if (ob_out && (long)scene == ob_scene && (long)st >= ob_from && (long)st <= ob_to) {
        for (int32_t i = 0; i < n; i++) {
            uint64_t o = rd64(items + 0x20 + 8 * (uint64_t)i);
            if (!o) continue;
            uint64_t hd = rd64(o + GA(SCRIPT_OBJECT_HANDLER)), hk = hd ? rd64(hd) : 0;  // (m_handler, its class)
            const volatile float *m = (const volatile float *)(uintptr_t)(o + SO_FRAME);
            fprintf(ob_out, "%llu %d id %08x %s a%d d%d %.4f %.4f %.4f\n", (unsigned long long)st, i,
                    *(volatile uint32_t *)(uintptr_t)(o + GA(SCRIPT_OBJECT_EDITOR_ID)), hk ? (const char *)(uintptr_t)rd64(hk + 0x10) : "-",
                    *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE), *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE + 1),
                    m[9], m[10], m[11]);
        }
        fflush(ob_out);
    }
    float px = 0, py = 0, pz = 0;
    uint64_t p0 = player(g, 0);
    if (p0) {
        const volatile float *m = (const volatile float *)(uintptr_t)(p0 + SO_FRAME);
        px = m[9], py = m[10], pz = m[11];
    }
    uint64_t ri = g ? rd64(g + GLOBALS_RANDOM_INFO) : 0, seeds = g ? rd64(g + GLOBALS_SEEDS) : 0;
    uint64_t sh = seeds && rd64(seeds + 0x18) < 4096 ? hash_block((const uint64_t *)(uintptr_t)(seeds + 0x20), (size_t)(rd64(seeds + 0x18) / 2)) : 0;
    uint64_t rlen = ri ? rd64(ri + 0x18) : 0;  // (random_info_type[]: 0x19c bytes each)
    fprintf(out, "S%llu %llu present %llu tick %u objs %d/%d %016llx dk %.4f %.4f %.4f rnd %016llx %016llx",
            (unsigned long long)scene, (unsigned long long)st, (unsigned long long)renderer_present_count(), tick, active,
            n, (unsigned long long)h, px, py, pz,
            (unsigned long long)(rlen && rlen < 256 ? hash_block((const uint64_t *)(uintptr_t)(ri + 0x20), (size_t)(rlen * 0x19c / 8)) : 0), (unsigned long long)sh);
    // each generator (RandomModule: gfx, game, ai, physics, sound, relay, player, animation) - RANMAR's u[97] table
    // and its i97/j97 indexes at +0x194/+0x198 - so a drift names the one it's in
    for (uint64_t k = 0; rlen < 256 && k < rlen; k++) {
        uint64_t e = ri + 0x20 + k * 0x19c;
        fprintf(out, " %u.%u.%08x", *(volatile uint32_t *)(uintptr_t)(e + 0x194), *(volatile uint32_t *)(uintptr_t)(e + 0x198),
                (uint32_t)hash_block((const uint64_t *)(uintptr_t)(e + 4), 0x188 / 8));
    }
    float q[3] = {0, 0, 0};  // (player 2: Diddy, once a second player has joined)
    uint64_t p1 = player(g, 1);
    if (p1) {
        const volatile float *m = (const volatile float *)(uintptr_t)(p1 + SO_FRAME);
        q[0] = m[9], q[1] = m[10], q[2] = m[11];
    }
    uint64_t au;
    int auq;
    uint32_t aud;
    extern void audio_det_state(uint64_t *played, int *queued, uint32_t *dry);
    audio_det_state(&au, &auq, &aud);
    fprintf(out, " p2 %.4f %.4f %.4f au %llu %d %u", q[0], q[1], q[2], (unsigned long long)au, auq, aud);
    for (int k = 2; k < DET_KONGS; k++) {  // (the list's others: with two players, the second one can be here)
        uint64_t o = player(g, k);
        const volatile float *m = (const volatile float *)(uintptr_t)(o + SO_FRAME);
        if (o) fprintf(out, " p%d %.4f %.4f %.4f", k + 1, m[9], m[10], m[11]);
    }
    fputc('\n', out);
    static uint64_t lines;
    if ((++lines & 63) == 0) fflush(out);
}
