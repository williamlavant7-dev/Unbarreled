// Loads the recompiled game code library (runtime/gamelib.h).
#include "gamelib_cpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "paths.h"
#include "platform.h"
#include "rt.h"

static const GameLibTables *g_tables;
static char g_error[256];

// The library's id file (<library>.id, written next to it by the build): its id (gamelib_cpu_full_id), read without
// loading it.
static bool id_matches(const char *lib, const char *want) {
    char path[1100], id[128] = {0};
    snprintf(path, sizeof path, "%s.id", lib);
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    size_t n = fread(id, 1, sizeof id - 1, f);
    fclose(f);
    while (n && (id[n - 1] == '\n' || id[n - 1] == '\r')) id[--n] = 0;
    return !strcmp(id, want);
}

static bool exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (f) fclose(f);
    return f != NULL;
}

// The places to look, in order (gamelib.h). Returns how many were filled.
static int candidates(const char *game_dir, char out[3][1100]) {
    int n = 0;
    const char *env = getenv("LARECOMP_GAME_LIB");
    if (env && *env) snprintf(out[n++], 1100, "%s", env);
    char exe_side[1024];
#if PLAT_IOS
    // the embedded framework (tools/bundle_ios.sh): the only place iOS runs code from
    if (rt_resource("Frameworks/LASGame.framework/LASGame", NULL, exe_side, sizeof exe_side))
        snprintf(out[n++], 1100, "%s", exe_side);
    (void)game_dir;
#else
    if (rt_resource(GAMELIB_NAME, NULL, exe_side, sizeof exe_side) && exists(exe_side))
        snprintf(out[n++], 1100, "%s", exe_side);
    if (game_dir) snprintf(out[n++], 1100, "%s/%s", game_dir, GAMELIB_NAME);
#endif
    return n;
}

bool gamelib_present(const char *game_dir) {
    if (g_tables) return true;
    char want[GAMELIB_FULL_ID_SIZE];
    if (!game_dir || !gamelib_cpu_full_id(game_dir, want, sizeof want)) return false;
    char c[3][1100];
    int n = candidates(game_dir, c);
    for (int i = 0; i < n; i++)
        if (exists(c[i]) && id_matches(c[i], want)) return true;
    return false;
}

#ifdef __ANDROID__
// Android mounts shared storage (the data folder, where the setup builds the library) noexec: dlopen refuses a library
// there. It is loaded from a copy in the app's internal storage, made again when the built one changed (its size and
// time, kept next to the copy).
#include <SDL3/SDL.h>
#include <sys/stat.h>
static const char *loadable_copy(const char *path) {
    static char dst[1100];
    const char *in = SDL_GetAndroidInternalStoragePath();
    struct stat st;
    if (!in || stat(path, &st) != 0) return path;
    snprintf(dst, sizeof dst, "%s/%s", in, GAMELIB_NAME);
    if (!strcmp(dst, path)) return path;
    char stamp[1200], want[64], have[64] = "";
    snprintf(stamp, sizeof stamp, "%s.from", dst);
    snprintf(want, sizeof want, "%lld:%lld", (long long)st.st_size, (long long)st.st_mtime);
    FILE *f = fopen(stamp, "rb");
    if (f) { size_t n = fread(have, 1, sizeof have - 1, f); have[n] = 0; fclose(f); }
    if (strcmp(have, want) || !exists(dst)) {
        char tmp[1200];
        snprintf(tmp, sizeof tmp, "%s.tmp", dst);
        FILE *a = fopen(path, "rb"), *b = fopen(tmp, "wb");
        bool ok = a && b;
        static char buf[1 << 20];
        for (size_t n; ok && (n = fread(buf, 1, sizeof buf, a)) > 0;) ok = fwrite(buf, 1, n, b) == n;
        if (a) fclose(a);
        if (b) ok &= fclose(b) == 0;
        if (!ok || rename(tmp, dst) != 0) { remove(tmp); LOG("[gamelib] couldn't copy %s to %s\n", path, dst); return path; }
        if ((f = fopen(stamp, "wb"))) { fputs(want, f); fclose(f); }
        LOG("[gamelib] copied to internal storage to load it: %s\n", dst);
    }
    return dst;
}
#endif

#if PLAT_IOS
bool gamelib_built_for(char *out, size_t size) {
    char c[3][1100];
    int n = candidates(NULL, c);
    for (int i = 0; i < n; i++) {
        char path[1100], id[128] = {0};
        snprintf(path, sizeof path, "%s.id", c[i]);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        size_t k = fread(id, 1, sizeof id - 1, f);
        fclose(f);
        while (k && (id[k - 1] == '\n' || id[k - 1] == '\r')) id[--k] = 0;
        char *dash = strrchr(id, '-');
        if (!dash || (size_t)(dash - id) != strlen(GAMELIB_ID) || strncmp(id, GAMELIB_ID, dash - id)) continue;
        snprintf(out, size, "%s", dash + 1);
        return true;
    }
    return false;
}
#endif

#ifdef _WIN32
// The whole library is read into memory as soon as it loads. Windows otherwise reads each page of it from the disk
// the first time it runs, on the thread that runs it (mostly the game's main thread), and drops pages again when memory
// runs short. With the library on a hard drive that was busy (a save being synced, another program writing, the
// drive's own housekeeping), one such read held the main thread for up to 0.6 s, and the game froze that long. The
// read goes at background I/O priority, so the game's own reads come first. The pages are then touched at normal
// memory priority: background mode also marks the pages it reads lowest, the first Windows drops, and with only that
// the freezes stayed. LARECOMP_CODE_READ_AHEAD=0: off.
typedef struct { void *va; SIZE_T size; } ReadRange;  // (WIN32_MEMORY_RANGE_ENTRY)
typedef BOOL (WINAPI *PrefetchFn)(HANDLE, ULONG_PTR, ReadRange *, ULONG);
static DWORD WINAPI read_ahead(void *base) {
    uint64_t t0 = plat_now_ns();
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)((char *)base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    ReadRange r = {base, nt->OptionalHeader.SizeOfImage};
    PrefetchFn prefetch = (PrefetchFn)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "PrefetchVirtualMemory");
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    if (prefetch) prefetch(GetCurrentProcess(), 1, &r, 0);  // (one large read: the pages wait in memory)
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (SIZE_T o = 0; o < r.size; o += 4096) (void)((volatile const char *)base)[o];
    LOG("[gamelib] read into memory: %llu MB in %llu ms\n", (unsigned long long)(r.size >> 20),
        (unsigned long long)((plat_now_ns() - t0) / 1000000));
    return 0;
}
#endif

static const GameLibTables *open_lib(const char *path, const char *want) {
#ifdef __ANDROID__
    path = loadable_copy(path);
#endif
#ifdef _WIN32
    HMODULE h = LoadLibraryA(path);
    if (!h) { snprintf(g_error, sizeof g_error, "can't load %s (error %lu)", path, GetLastError()); return NULL; }
    GameLibEntry entry = (GameLibEntry)(void *)GetProcAddress(h, GAMELIB_ENTRY);
#else
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { snprintf(g_error, sizeof g_error, "%s", dlerror()); return NULL; }
    GameLibEntry entry = (GameLibEntry)dlsym(h, GAMELIB_ENTRY);
#endif
    if (!entry) { snprintf(g_error, sizeof g_error, "%s: not game code", path); return NULL; }
    const GameLibTables *t = entry();
    if (!t || t->abi != GAMELIB_ABI || !t->id || strcmp(t->id, want)) {
        snprintf(g_error, sizeof g_error, "%s was built for another version", path);
        return NULL;  // (left loaded: nothing of it runs)
    }
#ifdef _WIN32
    const char *ahead = getenv("LARECOMP_CODE_READ_AHEAD");
    if (!ahead || atoi(ahead)) {
        HANDLE t = CreateThread(NULL, 0, read_ahead, (void *)h, 0, NULL);
        if (t) CloseHandle(t);
    }
#endif
#if defined(LARECOMP_DYN_BASE) && !defined(_WIN32)
    // its addresses follow the guest window wherever it is (gen.py --dyn-base: lasgame_gb; rt.h)
    void (*set_base)(uint64_t) = (void (*)(uint64_t))dlsym(h, "lasgame_set_guest_base");
    if (!set_base) {
        snprintf(g_error, sizeof g_error, "%s wasn't generated for a moving guest window (gen.py --dyn-base)", path);
        return NULL;
    }
    set_base(GUEST_LO);
#endif
    return t;
}

bool gamelib_load(const char *game_dir, char *why, size_t why_size) {
    static bool tried;
    if (!tried) {
        tried = true;
        snprintf(g_error, sizeof g_error, "the game code hasn't been built: set up the game files on the start screen");
        char want[GAMELIB_FULL_ID_SIZE] = "";
        if (!game_dir || !gamelib_cpu_full_id(game_dir, want, sizeof want)) {
            snprintf(g_error, sizeof g_error, "the game files' exefs/main is missing or unreadable");
            if (why) snprintf(why, why_size, "%s", g_error);
            return false;
        }
        char c[3][1100];
        int n = candidates(game_dir, c);
        const char *env = getenv("LARECOMP_GAME_LIB");
        for (int i = 0; i < n && !g_tables; i++) {
            if (!exists(c[i])) continue;
            bool given = i == 0 && env && *env;  // LARECOMP_GAME_LIB: loaded as given, the library's own id decides
            if (!given && !id_matches(c[i], want)) {
                snprintf(g_error, sizeof g_error, "%s was built for another version", c[i]);
                continue;
            }
            g_tables = open_lib(c[i], want);
            if (g_tables) LOG("[gamelib] %s (%llu + %llu functions)\n", c[i], (unsigned long long)*g_tables->main_count,
                              (unsigned long long)*g_tables->sdk_count);
        }
    }
    if (!g_tables && why) snprintf(why, why_size, "%s", g_error);
    return g_tables != NULL;
}

const GameLibTables *gamelib_tables(void) { return g_tables; }
