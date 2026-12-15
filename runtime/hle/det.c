// Determinism tests (netplay: the same inputs must give the same game on two PCs). Test hooks, on the game thread's
// present (vulkan/device.c present_hooks), each game frame:
//   LARECOMP_DET_AT=<frame>,<frame>,...  at those frames, a hash of every 64 KB of the game's writable memory
//                                        (kernel_data_regions) into <LARECOMP_DET_DIR>/mem_<frame>.txt, and the window
//                                        into det_<frame>.png - two runs' files compared show what drifted, and where
//   LARECOMP_DET_DIR=<dir>               (default build)
//   LARECOMP_DET_SYNC=1                  each frame waits for the game's other threads to block first (kernel.c
//                                        kernel_others_idle_wait): loads finish on the same frame every run
//   LARECOMP_DET_GAME=1                  each frame, after the game's update: the game's tick, its random
//                                        seeds and a hash of every level object's frame (position) and active flag,
//                                        into <dir>/game.txt - what the game is, apart from how it's drawn. Scenes are
//                                        counted (a load empties the object list) and ticks from each one's start, as
//                                        LARECOMP_INPUT_LEVEL's frames are (hle/input.c), in scene LARECOMP_INPUT_SCENE
//                                        (default 3: the first level after the title and the world map)
// Always with either set: "[det] files read frames a-b" for each run of frames the game read its files (a load), so
// two runs' loads can be lined up.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../game_addresses.h"
#include "../hle.h"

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
void det_frame(uint64_t frame) {
    static int on = -1;
    static const char *at, *dir;
    if (on < 0) {
        at = getenv("LARECOMP_DET_AT"), dir = getenv("LARECOMP_DET_DIR");
        on = at || dir;
        if (!dir) dir = "build";
    }
    extern void audio_det_frame(uint64_t frame, int hz);
    extern int rt_frame_hz(void);
    audio_det_frame(frame, rt_frame_hz());  // (services/audio.c: under LARECOMP_DET_CLOCK with sound off)
    static int sync = -1;
    if (sync < 0) sync = getenv("LARECOMP_DET_SYNC") && atoi(getenv("LARECOMP_DET_SYNC"));
    if (sync) {
        extern bool kernel_others_idle_wait(int max_ms);
        static uint64_t timeouts;
        if (!kernel_others_idle_wait(2000) && (++timeouts, (timeouts & (timeouts - 1)) == 0))
            LOG("[det] frame %llu: a thread still running after 2 s (%llu times)\n", (unsigned long long)frame, (unsigned long long)timeouts);
    }
    game_frame();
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

// The game's state, read in its own update (test hook; dk3ds 1.1.0's field offsets - from the class layouts in the
// player's own game files' metadata, as cheats.c's - so off on 1.0.0's).
enum {
    GLOBALS_TICK = 0x4a0,            // dk3ds.Globals g_tick
    GLOBALS_RANDOM_INFO = 0x548,     // g_random_info, seeds (the game's own random numbers; RandomMakeRandomSeed
    GLOBALS_SEEDS = 0x550,           // seeds them from DateTime.Now - services/time.c under LARECOMP_DET_CLOCK)
    GLOBALS_PRIMARY_PLAYER = 0xd78,  // g_primary_player: IScriptObject[]
    SCRIPT_OBJECTS_INSTANCE = 0x18, SCRIPT_OBJECTS_LIST = 0x10,  // (cheats.c's: the level's IScriptObjects)
    SO_FRAME = 0x68,                 // IScriptObject m_frame: 3x4 floats (rows; the position is each row's last)
    SO_ACTIVE = 0xa8,                // m_active, m_deleted
};
static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static uint64_t statics_of(uint64_t slot) {
    uint64_t k = rd64(slot);
    if (!k || (k & 1) || !*(volatile uint32_t *)(uintptr_t)(k + GA(CLASS_CCTOR_DONE))) return 0;
    return rd64(k + GA(CLASS_STATICS));
}

static void game_frame(void) {
    static int on = -1;
    static FILE *out;
    static const char *level_input;
    static uint64_t level_scene;
    if (on < 0) {
        on = getenv("LARECOMP_DET_GAME") && atoi(getenv("LARECOMP_DET_GAME"));
        level_input = getenv("LARECOMP_INPUT_LEVEL");
        level_scene = getenv("LARECOMP_INPUT_SCENE") ? strtoull(getenv("LARECOMP_INPUT_SCENE"), NULL, 10) : 3;
        if (on) {
            const char *dir = getenv("LARECOMP_DET_DIR");
            char path[600];
            snprintf(path, sizeof path, "%s/game.txt", dir ? dir : "build");
            out = fopen(path, "w");
            LOG("[det] game log %s: %s\n", path, out ? "open" : "can't open");
        }
    }
    if (!out && !level_input) return;
    extern uint64_t renderer_present_count(void);
    extern void input_level_frame(uint64_t frame);
    // (a scene: the level's object list from empty - the load between two - to empty again; its ticks counted from
    // its first, as the game's own tick stops while it loads)
    static uint64_t scene, scene_tick;
    static int32_t last_n;
    uint64_t g = statics_of(GA(GLOBALS_CLASS_SLOT));
    uint64_t so = statics_of(GA(SCRIPT_OBJECTS_CLASS_SLOT)), mgr = so ? rd64(so + SCRIPT_OBJECTS_INSTANCE) : 0;
    uint64_t list = mgr ? rd64(mgr + SCRIPT_OBJECTS_LIST) : 0, items = list ? rd64(list + 0x10) : 0;
    int32_t n = items ? *(volatile int32_t *)(uintptr_t)(list + 0x18) : 0;
    if (n < 0 || (items && (uint64_t)n > rd64(items + 0x18))) n = 0;
    uint32_t tick = g ? *(volatile uint32_t *)(uintptr_t)(g + GLOBALS_TICK) : 0;
    if (n && !last_n) scene++, scene_tick = tick;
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
        uint64_t arrs[2] = {rd64(g + GLOBALS_RANDOM_INFO), rd64(g + GLOBALS_SEEDS)};
        uint64_t sizes[2] = {arrs[0] ? rd64(arrs[0] + 0x18) * 0x19c : 0, arrs[1] ? rd64(arrs[1] + 0x18) * 4 : 0};
        char path[700];
        snprintf(path, sizeof path, "%s.%llu", rng_path, (unsigned long long)scene);
        if (rng_mode == 1) {
            FILE *f = fopen(path, "wb");
            for (int k = 0; f && k < 2; k++) {
                fwrite(&sizes[k], 8, 1, f);
                if (sizes[k]) fwrite((const void *)(uintptr_t)(arrs[k] + 0x20), 1, sizes[k], f);
            }
            if (f) fclose(f);
        } else {
            FILE *f = fopen(path, "rb");
            static uint8_t buf[65536];
            for (int k = 0; f && k < 2; k++) {
                uint64_t sz = 0;
                if (fread(&sz, 8, 1, f) != 1 || sz > sizeof buf || fread(buf, 1, sz, f) != sz) break;
                if (sz == sizes[k]) memcpy((void *)(uintptr_t)(arrs[k] + 0x20), buf, sz);
            }
            if (f) fclose(f);
        }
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
            uint64_t hd = rd64(o + 0xd0), hk = hd ? rd64(hd) : 0;  // (m_handler, its class)
            const volatile float *m = (const volatile float *)(uintptr_t)(o + SO_FRAME);
            fprintf(ob_out, "%llu %d id %08x %s a%d d%d %.4f %.4f %.4f\n", (unsigned long long)st, i,
                    *(volatile uint32_t *)(uintptr_t)(o + 0x128), hk ? (const char *)(uintptr_t)rd64(hk + 0x10) : "-",
                    *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE), *(volatile uint8_t *)(uintptr_t)(o + SO_ACTIVE + 1),
                    m[9], m[10], m[11]);
        }
        fflush(ob_out);
    }
    float px = 0, py = 0, pz = 0;
    uint64_t pl = g ? rd64(g + GLOBALS_PRIMARY_PLAYER) : 0, p0 = pl && rd64(pl + 0x18) ? rd64(pl + 0x20) : 0;
    if (p0) {
        const volatile float *m = (const volatile float *)(uintptr_t)(p0 + SO_FRAME);
        px = m[9], py = m[10], pz = m[11];
    }
    uint64_t ri = g ? rd64(g + GLOBALS_RANDOM_INFO) : 0, seeds = g ? rd64(g + GLOBALS_SEEDS) : 0;
    uint64_t sh = seeds && rd64(seeds + 0x18) < 4096 ? hash_block((const uint64_t *)(uintptr_t)(seeds + 0x20), (size_t)(rd64(seeds + 0x18) / 2)) : 0;
    uint64_t rlen = ri ? rd64(ri + 0x18) : 0;  // (random_info_type[]: 0x19c bytes each)
    fprintf(out, "S%llu %llu present %llu tick %u objs %d/%d %016llx dk %.4f %.4f %.4f rnd %016llx %016llx\n",
            (unsigned long long)scene, (unsigned long long)st, (unsigned long long)renderer_present_count(), tick, active,
            n, (unsigned long long)h, px, py, pz,
            (unsigned long long)(rlen && rlen < 256 ? hash_block((const uint64_t *)(uintptr_t)(ri + 0x20), (size_t)(rlen * 0x19c / 8)) : 0), (unsigned long long)sh);
    static uint64_t lines;
    if ((++lines & 63) == 0) fflush(out);
}
