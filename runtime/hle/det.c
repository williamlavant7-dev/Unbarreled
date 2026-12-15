// Determinism tests (netplay: the same inputs must give the same game on two PCs). Test hooks, on the game thread's
// present (vulkan/device.c present_hooks), each game frame:
//   LARECOMP_DET_AT=<frame>,<frame>,...  at those frames, a hash of every 64 KB of the game's writable memory
//                                        (kernel_data_regions) into <LARECOMP_DET_DIR>/mem_<frame>.txt, and the window
//                                        into det_<frame>.png - two runs' files compared show what drifted, and where
//   LARECOMP_DET_DIR=<dir>               (default build)
//   LARECOMP_DET_SYNC=1                  each frame waits for the game's other threads to block first (kernel.c
//                                        kernel_others_idle_wait): loads finish on the same frame every run
// Always with either set: "[det] files read frames a-b" for each run of frames the game read its files (a load), so
// two runs' loads can be lined up.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

void det_frame(uint64_t frame) {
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
        if (!kernel_others_idle_wait(2000) && (++timeouts & (timeouts - 1)) == 0)
            LOG("[det] frame %llu: a thread still running after 2 s (%llu times)\n", (unsigned long long)frame, (unsigned long long)timeouts);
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
