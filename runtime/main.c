// Unbarreled entry: load modules, set up the kernel, run nn::init::Start on the main thread.
#include <SDL3/SDL.h>
#include "platform.h"
#if defined(__ANDROID__) || PLAT_IOS
#include <SDL3/SDL_main.h>  // (main() becomes SDL_main: SDL's activity runs it on Android, its UIApplication delegate on iOS)
#endif
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "game_addresses.h"
#include "gamelib.h"
#include "paths.h"
#include "settings.h"
#include "hle.h"
#include "kernel.h"
#include "gamebuild.h"

const char *g_romfs_dir;

// rtld normally passes these to nn::init::Start: run every module's init/fini arrays.
static void run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}

// nn::init::Start calls x2 right after nnosInitialize and x3 after nninitStartup, just before
// nnMain: SDK constructors run early, the game's run once nninitStartup has set up its heap.
// rtld runs a module's DT_INIT, which registers it (and its TLS template) with musl via
// __nnmusl_init_dso and then runs its init_array; fall back to the array if there is no DT_INIT.
static void module_init(Cpu *c, Module *m) {
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, m->init, m->init_array_sz / 8);
    if (m->init) guest_call(c, m->init);
    else run_array(c, m->init_array, m->init_array_sz);
}

static Module *module_named(const char *name) {
    for (int i = 0; i < g_nmodules; i++)
        if (!strcmp(g_modules[i].name, name)) return &g_modules[i];
    FATAL("module %s isn't loaded\n", name);
}
// As rtld: the SDK first, then the other libraries (DKCR's subsdk0, the video player, imports from it).
static void rtld_init_sdk(Cpu *c) { module_init(c, module_named("sdk")); module_init(c, module_named("subsdk0")); }
static void rtld_init_main(Cpu *c) { module_init(c, module_named("main")); }
// DKCR's SDK calls a third function after nnMain returns, before nninitFinalizeSdkModule and nnosQuickExit:
// the modules' finalizers. The game is quit from the host, so there is nothing to run.
static void rtld_fini(Cpu *c) { (void)c; LOG("nnMain returned\n"); }

// Claim the guest address range before anything else can map there. The host allocator places
// regions at random addresses in the same window; on a collision, re-exec for a fresh layout.
// LARECOMP_REEXEC_FORCE=1 (test): the first process skips the reservation once and starts again, as when the range is
// taken (the new process has LARECOMP_REEXEC set and reserves normally).
#define REEXEC_FORCED "forced by LARECOMP_REEXEC_FORCE"
#ifdef LARECOMP_DYN_BASE
uint64_t g_guest_lo = GUEST_CANON;
// The window's start (rt.h). LARECOMP_GUEST_BASE=<hex> (test) asks for one; otherwise a start other than GUEST_CANON
// first, so a desktop DYN_BASE build always runs the game away from its own addresses. The game was made for a 39-bit
// address space, so the window ends below 2^39; 4 GB aligned keeps ADRP's page offsets the same as the game's.
#ifdef __linux__
// The lowest 4 GB-aligned start above 4 GB whose window fits below 2^39 in a gap of /proc/self/maps (0: none). On
// Android the process is forked from the zygote with its libraries already mapped, and can't re-exec for another
// layout. From LASRecompAndroid by mamcjr (MIT), android/common/guest_window.c.
static uint64_t free_window(uint64_t size) {
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    uint64_t prev_end = 0x100000000ull, found = 0;
    char line[512];
    for (bool more = true; more && !found;) {
        unsigned long long lo = 1ull << 39, hi = 0;
        more = fgets(line, sizeof line, f) && sscanf(line, "%llx-%llx", &lo, &hi) == 2;
        uint64_t start = (prev_end + 0xFFFFFFFFull) & ~0xFFFFFFFFull;
        if (start + size <= (more ? lo : 1ull << 39) && start + size <= (1ull << 39)) found = start;
        if (more && hi > prev_end) prev_end = hi;
    }
    fclose(f);
    return found;
}
#endif
static bool reserve_dyn_window(void) {
#if PLAT_IOS
    // (the kernel's reserves leave a few gaps that move with every launch: the smallest one the packed window fits,
    //  read off the map - runtime/platform/ios.c. 1 GB aligned rather than 4: the gaps are a few GB, and the game's
    //  own address arithmetic only sees its regions' 1 GB alignment; ADRP's 4 KB page offsets hold at any base)
    uint64_t lo = plat_place_guest(GUEST_SIZE);
    if (lo) g_guest_lo = lo;
    return lo != 0;
#else
    uint64_t want[4] = {0, 0, GUEST_CANON + 0x100000000ull, GUEST_CANON};  // (macOS: room up to ~0x77_2000_0000)
    const char *e = getenv("LARECOMP_GUEST_BASE");
    if (e && *e) want[0] = strtoull(e, NULL, 16);
#ifdef __linux__
    want[1] = free_window(GUEST_SIZE);
#endif
    for (int i = 0; i < 4; i++) {
        uint64_t lo = want[i];
        if (!lo || (lo & 0xFFFFFFFFull) || lo + GUEST_SIZE > (1ull << 39)) continue;
        if (plat_reserve_guest(lo, lo + GUEST_SIZE)) { g_guest_lo = lo; return true; }
    }
    return false;
#endif
}
#endif
static bool g_guest_reserved;  // (iOS: a failure is final, but only the game needs the window - boot() reports it)
__attribute__((constructor(101))) static void reserve_guest_space(void) {
    const char *force = getenv("LARECOMP_REEXEC_FORCE");
    bool forced = force && *force && strcmp(force, "0") && !getenv("LARECOMP_REEXEC");
    if (forced) setenv("LARECOMP_REEXEC_WHY", REEXEC_FORCED, 1);
#ifdef LARECOMP_DYN_BASE
    else if (reserve_dyn_window()) { g_guest_reserved = true; return; }
#else
    else if (plat_reserve_guest(GUEST_LO, GUEST_HI)) { g_guest_reserved = true; return; }
#endif
    else setenv("LARECOMP_REEXEC_WHY", "", 0);  // (the platform may have said what holds the range; else nothing more)
    if (PLAT_IOS) return;  // (no re-exec there: the start screen and the seed generator still run; the game can't)
    const char *tries = getenv("LARECOMP_REEXEC");
    int n = tries ? atoi(tries) : 0;
    if (n >= 20) {
        fprintf(stderr, "FATAL: guest address range %llx-%llx is not free\n", GUEST_LO, GUEST_HI);
        exit(1);
    }
    char buf[16];
    snprintf(buf, sizeof buf, "%d", n + 1);
    setenv("LARECOMP_REEXEC", buf, 1);
    plat_exec(NULL);
    perror("re-exec");
    exit(1);
}

// ------------------------------------------------------------------ boot / in-place reboot
// Switching seeds (or vanilla) and going back to the start screen reboot the game inside this process: the window,
// GPU device, settings and shader caches stay. rt_request_reboot (menu, any thread) makes ui_run return on the
// main thread, which then: stops every guest thread (kernel_stop_threads: each unwinds at its next svc / HLE call /
// wait), resets the renderer (textures, address-keyed caches) and all per-boot host state (RT_ON_RESET hooks:
// services, HLE features, seed data, audio), empties the kernel, wipes guest memory, and boots again.
static _Atomic int g_reboot;
void rt_request_reboot(int kind) {
    LOG("[reboot] requested (%s)\n", kind == RT_REBOOT_TITLE ? "start screen" : kind == RT_REBOOT_RELAUNCH ? "new process" : "boot");
    g_reboot = kind;
}
int rt_reboot_requested(void) { return g_reboot; }

// LARECOMP_REBOOT_AT=<frame>:<game | title>[,...] (test): at that presented frame, reboot the game in place, or go
// back to the start screen (with LARECOMP_LAUNCHER_AUTOPLAY it plays the saved choice).
// Frames count on across reboots. Called by the presenter every frame.
void reboot_test_frame(uint64_t frame) {
    static const char *next;
    static int init;
    if (!init) { init = 1; next = getenv("LARECOMP_REBOOT_AT"); }
    long at;
    char what[128];
    if (!next || !*next || sscanf(next, "%ld:%127[^,]", &at, what) != 2 || (long)frame < at) return;
    next = strchr(next, ',');
    if (next) next++;
    if (!strcmp(what, "title")) { rt_request_reboot(RT_REBOOT_TITLE); return; }
    rt_request_reboot(RT_REBOOT_GAME);
}

#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__)
extern const ResetFn __start_resets[], __stop_resets[];  // (ELF: defined by the linker)
#else
// PE/COFF: .rst$a < .rst$m (entries, hle.h) < .rst$z (the linker sorts by the text after '$')
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

void backend_reset(void);             // renderer: GPU idle, game textures and address-keyed caches dropped
void backend_guest_memory_reset(void);  // renderer: guest memory was replaced (re-wrap the heap)
void backend_clear_window(void);      // a black frame while the game is down
void backend_quit(void);              // quitting: the render thread stopped, the GPU idle, caches kept (before exit())

static void reboot_idle(void) {  // (main thread, while guest threads stop) keep the window alive
    SDL_Event e;
    while (SDL_PollEvent(&e))
        if (e.type == SDL_EVENT_QUIT) { LOG("window closed\n"); backend_quit(); exit(0); }
}

static void teardown(void) {
    uint64_t t0 = plat_now_ns();
    kernel_stop_threads(reboot_idle);
#ifdef __ANDROID__
    { extern void audio_stop_all(void); audio_stop_all(); }  // (before backend_reset unmaps a placed heap: audio.c)
#endif
    backend_clear_window();
    backend_reset();
    const ResetFn *start = __start_resets, *stop = __stop_resets;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    int n = 0;
    for (const ResetFn *p = start; p < stop; p++)
        if (*p) { (*p)(); n++; }
    kernel_reset();
    if (!plat_reset_guest(GUEST_LO, GUEST_HI)) FATAL("cannot reset guest memory\n");
    backend_guest_memory_reset();
    g_nmodules = 0;
    g_reboot = RT_REBOOT_NONE;
    LOG("[reboot] game torn down in %llums (%d reset hooks)\n", (unsigned long long)((plat_now_ns() - t0) / 1000000), n);
}

static void boot(const char *root) {
    if (!g_guest_reserved)
        FATAL("guest address range %llx-%llx is not free: this device lays its address space out differently (the [vm] lines above)\n",
              GUEST_LO, GUEST_HI);
    char exefs[1024], romfs[1024], npdm_path[1024];
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    snprintf(romfs, sizeof romfs, "%s/romfs", root);
    snprintf(npdm_path, sizeof npdm_path, "%s/main.npdm", exefs);
    if (!g_romfs_dir) g_romfs_dir = strdup(romfs);

#ifdef __linux__
    {   // the window and graphics device first (normally made by the start screen or ui_run), so the guest heap can be
        // the driver's memory before any game thread runs (runtime/nvn/vulkan/exec.c backend_guest_heap_prepare)
        extern void ui_window_init(void);
        extern void backend_guest_heap_prepare(void);
        ui_window_init();
        backend_guest_heap_prepare();
    }
#endif
    char why[512];
    if (!game_version_select(root, why, sizeof why)) FATAL("%s\n", why);  // (the address table: game_addresses.h)
    // 1.1.0 added Brazilian Portuguese text; 1.0.0 is told English for it (#16: with pt-BR served as English, players
    // put in a fan translation that crashed the game)
    g_game_new_languages = strcmp(game_version()->key, "dkcr_v1_0_0") != 0;
    if (!gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    loader_load(exefs);
    {
        // rtld points this sdk variable at its own slot for the manual symbol lookup hook; nn::ro::Initialize (DKCR's
        // Unity calls it, LAS never did) stores its hook through it. The loader binds symbols itself and rtld
        // doesn't run, so it gets a slot of our own: the hook is stored and never called.
        uint64_t p = loader_find_symbol("_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
        if (p && !*(uint64_t *)p) *(uint64_t *)p = (uint64_t)(uintptr_t)hle_alloc(8);
    }
    { extern void settings_load(void); settings_load(); }
    kernel_init();
    dispatch_init();
    { extern void hooks_init(void); hooks_init(); }  // (runtime/hle/hooks.c)

    uint32_t stack_size = 0x100000;
    int prio = 44;
    FILE *f = fopen(npdm_path, "rb");
    if (f) {
        uint8_t meta[0x80];
        if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
            prio = meta[0xE];
            stack_size = *(uint32_t *)(meta + 0x1C);
            extern uint64_t g_system_resource_size;  // (kernel.c: GetInfo 16)
            g_system_resource_size = *(uint32_t *)(meta + 0x14);
        }
        fclose(f);
    }
    LOG("main thread: prio %d, stack 0x%x\n", prio, stack_size);

    // DKCR's newer SDK: nn::init::Start(thread_handle, args_region, init_sdk, init_main, fini) - it calls init_sdk
    // after nnosInitialize, init_main after nninitStartup (the game's constructors need its heap), fini after nnMain.
    uint64_t start = loader_find_symbol("_ZN2nn4init5StartEmmPFvvES2_S2_");
    if (!start) FATAL("nn::init::Start not found\n");
    uint64_t init_sdk = hle_register("<rtld_init_sdk>", rtld_init_sdk);
    uint64_t init_main = hle_register("<rtld_init_main>", rtld_init_main);
    uint64_t fini = hle_register("<rtld_fini>", rtld_fini);
    KThread *t = kernel_create_main_thread(start, stack_size, prio);
    kernel_run_main(t, t->handle, 0, init_sdk, init_main, fini);
}

// The log's first line after the log's own: this build and the machine, for bug reports. Nothing that identifies the
// player (platform.h plat_system_info). Once per session: a restart of this process (the start screen re-executing
// itself for the game) appends to the same log and inherits LASRECOMP_INFO_LOGGED.
static void log_startup_info(void) {
    if (getenv("LASRECOMP_INFO_LOGGED")) return;
    setenv("LASRECOMP_INFO_LOGGED", "1", 1);
    extern const char *larecomp_version(void);  // runtime/ui/launcher.mm
    PlatSysInfo si = {0};
    plat_system_info(&si);
    char cores[96] = "";
    if (si.cores > 0) {
        int n = snprintf(cores, sizeof cores, " %d cores", si.cores);
        if (si.cores_detail[0]) n += snprintf(cores + n, sizeof cores - n, " (%s)", si.cores_detail);
        if (si.threads > si.cores) snprintf(cores + n, sizeof cores - n, " / %d threads", si.threads);
    } else if (si.threads > 0) snprintf(cores, sizeof cores, " %d threads", si.threads);
    unsigned long long tenths = (si.ram * 10 + (1ull << 29)) >> 30;  // (GB to a tenth; whole when it is: 64 GB, 14.5 GB)
    char ram[32] = "RAM unknown";
    if (si.ram && tenths % 10) snprintf(ram, sizeof ram, "%llu.%llu GB RAM", tenths / 10, tenths % 10);
    else if (si.ram) snprintf(ram, sizeof ram, "%llu GB RAM", tenths / 10);
    fprintf(stderr, "[info] Unbarreled %s, %s, %s%s, %s%s%s\n", larecomp_version(), si.os[0] ? si.os : "unknown OS",
            si.cpu[0] ? si.cpu : "unknown CPU", cores, ram, si.package ? ", " : "", si.package ? si.package : "");
}

#ifdef __APPLE__
#include <TargetConditionals.h>
// The Metal HUD setting (Video tab): Apple's HUD library loads only when MTL_HUD_ENABLED=1 is set as the process starts
// (macOS 27: setting it later in the process, or the layer's developerHUDProperties alone, do nothing), so with the
// setting on the app starts itself again with it, before the session log opens. From then on the setting shows and
// hides the HUD at once (runtime/nvn/metal.m ui_metal_hud_apply); with it off at launch, turning it on needs a restart.
static void metal_hud_relaunch(void) {
    if (getenv("MTL_HUD_ENABLED")) return;  // (set: by us, or by hand)
    char path[1100], dir[900];
    const char *e = getenv("LARECOMP_SETTINGS");
    if (e && *e) snprintf(path, sizeof path, "%s", e);
    else if (rt_data_root_early(dir, sizeof dir)) snprintf(path, sizeof path, "%s/unbarreled.ini", dir);
    else snprintf(path, sizeof path, "unbarreled.ini");  // (dev mode: the starting directory)
    FILE *f = fopen(path, "r");
    // (not renamed yet: settings.c renames dkcrrecomp.ini / larecomp.ini on its first read, after this)
    for (int i = 0; !f && i < 2; i++) {
        char *slash = strrchr(path, '/');
        snprintf(slash ? slash + 1 : path, sizeof path - (size_t)(slash ? slash + 1 - path : 0), "%s",
                 i == 0 ? "dkcrrecomp.ini" : "larecomp.ini");
        f = fopen(path, "r");
    }
    if (!f) return;
    char line[256];
    bool on = false;
    while (fgets(line, sizeof line, f)) {
        int v;
        if (sscanf(line, " metal_hud = %d", &v) == 1) on = v != 0;
    }
    fclose(f);
    if (!on) return;
    setenv("MTL_HUD_ENABLED", "1", 1);
    setenv("LARECOMP_METAL_HUD", "1", 1);  // (ui_metal_hud_apply: the HUD was loaded for the setting)
#if TARGET_OS_IPHONE
    return;  // (no restart to do: Metal reads it when SDL_main creates the device, later than this)
#endif
    plat_exec(NULL);
    perror("metal hud re-exec");  // (failed: the game starts without the HUD)
}
#endif

// ---- first start (a release: no game code ships, it is built from the player's own files): the game code built in the
// start screen's "Recompiling the game" window (runtime/ui/launcher.mm, runtime/gamebuild.c) - 30 to 60 minutes once
// (40 on a 6-core Ryzen 5 5500); again after an update of the app or of the game files. Before a new build of the
// original release's code it offers to add the update's game files: added, the update is chosen and built instead.
static const char *game_dir_for_version(const char *main_dir);
static char g_main_game_dir[1100];  // (the main game folder: game_dir_for_version)
static const char *first_start_build(const char *root) {
    extern int launcher_first_start_build(const char *root, char *why, size_t why_size);
    char why[512] = "";
    LOG("[main] first start: building the game code from %s\n", root);
    int r = launcher_first_start_build(root, why, sizeof why);
    if (r == 2) {  // (the update added and chosen: its game code instead)
        root = game_dir_for_version(g_main_game_dir);
        LOG("[main] first start: the update was added, playing %s\n", root);
        return gamelib_present(root) ? root : first_start_build(root);
    }
    if (r == 0) { LOG("[main] first start: stopped while building (it resumes next time)\n"); exit(0); }
    if (r < 0) {
        LOG("[main] first start: the game code couldn't be built: %s\n", why);
        char msg[700];
        SDL_snprintf(msg, sizeof msg, "The game code couldn't be built:\n%s\n\nDetails are in unbarreled.log in the data folder:\n%s", why, rt_data_root());
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Unbarreled", msg, NULL);
        exit(1);
    }
    return root;
}

// Game versions (General > Game version): the main game folder holds one release; game files of another release go in
// a folder of their own inside versions/ in the data folder (versions/1.0.0/exefs, .../romfs: any folder name, the
// build ID decides). Each folder keeps its own game code library (gamelib_load looks in the game folder), so both stay
// built and switching is a restart.
enum { MAX_GAME_VERSIONS = 8 };
static struct { const GameVersion *v; char dir[1100]; } g_versions[MAX_GAME_VERSIONS];
static int g_nversions;

static void find_game_versions(const char *main_dir) {
    g_nversions = 0;
    const GameVersion *mv = game_version_of(main_dir);
    if (mv) g_versions[g_nversions].v = mv, snprintf(g_versions[g_nversions++].dir, 1100, "%s", main_dir);
    DIR *d = opendir("versions");  // (the data root is the working directory: rt_paths_init)
    if (!d) return;
    for (struct dirent *e; (e = readdir(d)) && g_nversions < MAX_GAME_VERSIONS;) {
        if (e->d_name[0] == '.') continue;
        char dir[1100];
        snprintf(dir, sizeof dir, "versions/%s", e->d_name);
        const GameVersion *v = game_version_of(dir);
        bool seen = !v;
        for (int i = 0; i < g_nversions && !seen; i++) seen = g_versions[i].v == v;
        if (seen) continue;  // (unknown, or a release already found: the first one counts)
        g_versions[g_nversions].v = v, snprintf(g_versions[g_nversions++].dir, 1100, "%s", dir);
    }
    closedir(d);
}

// The game folder to play from: the chosen release's (g_settings.game_version), else the main one.
static const char *game_dir_for_version(const char *main_dir) {
    if (main_dir != g_main_game_dir) snprintf(g_main_game_dir, sizeof g_main_game_dir, "%s", main_dir);
    find_game_versions(main_dir);
    for (int i = 0; i < g_nversions; i++)
        LOG("[game] game files of %s in %s\n", g_versions[i].v->label, g_versions[i].dir);
    const char *want = g_settings.game_version;
    if (!want[0]) return main_dir;
    for (int i = 0; i < g_nversions; i++)
        if (!strcmp(g_versions[i].v->key, want)) return g_versions[i].dir;
    LOG("[game] the chosen game version (%s) has no game files here: playing the main game folder's\n", want);
    return main_dir;
}

// For the menu: the releases found (keys and labels, the main folder's first) and the one being played.
int rt_game_versions(const char *keys[], const char *labels[], int max) {
    int n = 0;
    for (; n < g_nversions && n < max; n++) keys[n] = g_versions[n].v->key, labels[n] = g_versions[n].v->label;
    return n;
}
// After game files of another release were added (runtime/ui/add_update.mm): look again
void rt_game_versions_refresh(void) { find_game_versions(g_main_game_dir); }
// The release being played (its key); NULL before the game has booted
const char *rt_game_version_playing(void) { return game_version() ? game_version()->key : NULL; }

// Another game version chosen in game (General > Game version): each release's game code is a library of its own,
// loaded once per process (gamelib_load), so the game starts again as a new process, which plays the version chosen
// (game_dir_for_version). This one hides its window, waits for the new one and ends with it (plat_exec: a launcher
// that started us keeps waiting on the same process). If the new one can't start, the game boots again here as it was.
extern void menu_relaunch_window(bool leaving);  // runtime/ui/menu.mm
static void relaunch(void) {
    LOG("[reboot] starting again as a new process\n");
    menu_relaunch_window(true);
    rt_paths_restart();
    LOG("[reboot] couldn't start a new process: the game boots again as it was\n");
    menu_relaunch_window(false);
}

// ---- RecompLauncher's setup step (recomplauncher.json "prepare"): --prepare [--game=<folder>] [--update=<folder>].
// No window, nothing asked: the player's game files (exefs, romfs) are copied into the data folder (RECOMPLAUNCHER_DATA:
// hard links on the same drive), the update's into versions/1.1.0 (chosen to play, as Add game update does), then the
// chosen version's game code is built. Without --game it builds from the files already there (a new release of
// Unbarreled: "keeps_copy"). The launcher reads "progress <0..1> <text>" lines, and "wrong-input <id> <why>" sends
// the player back to that pick.
static void prep_say(const char *fmt, ...) {
    char line[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    LOG("[prepare] %s\n", line);
    strcat(line, "\n");
    if (!plat_cli_write(line, strlen(line))) fputs(line, stdout), fflush(stdout);
}

static double g_prep_from, g_prep_span;  // (this part's share of the whole bar)
static void prep_progress(double f, const char *step) {
    static double last = -1;
    static char last_step[200];
    double at = g_prep_from + g_prep_span * (f < 0 ? 0 : f > 1 ? 1 : f);
    if (at - last < 0.005 && !strcmp(step, last_step)) return;  // (a line per half percent, or a new step)
    last = at;
    snprintf(last_step, sizeof last_step, "%s", step);
    prep_say("progress %.3f %s", at, step);
}
static void prep_copy_progress(int step, double f) { (void)step; prep_progress(f, "Copying your game files"); }

static void remove_game_files(const char *dir) {
    static const char *const names[] = {"exefs", "exefs.part", "romfs", GAMELIB_NAME, GAMELIB_NAME ".id"};
    char p[1200];
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        if (access(p, 0) == 0 && !plat_remove_tree(p)) remove(p);
    }
}

// The copy at src in dir (the data folder's own exefs and romfs, or a versions/ folder); false: printed why
static bool prep_copy(const char *src, const char *dir, const GameVersion *v) {
    char part[1200];
    snprintf(part, sizeof part, "%s/exefs.part", dir);
    if (access(part, 0) == 0) plat_remove_tree(part);  // (a cancelled run's: the launcher ends it with no clean-up)
    if (game_version_of(dir) == v) return true;          // (already copied: exefs is only there once romfs is whole)
    remove_game_files(dir);                              // (another version's)
    char err[400] = "";
    g_prep_span = 0.1;
    if (rt_game_files_add(src, dir, prep_copy_progress, err, sizeof err)) return true;
    prep_say("Couldn't copy your game files: %s", err);
    return false;
}

static int prepare_run(const char *game, const char *update) {
    remove("prepare.done");
    // (both picks are checked before anything is copied: a wrong update was found only after the game's 15 GB)
    char why[400];
    const GameVersion *gv = game ? game_version_of(game) : NULL, *uv = update ? game_version_of(update) : NULL;
    if (game && !gv) {
        prep_say("wrong-input game That isn't Donkey Kong Country Returns HD. Choose the folder that has its exefs "
                 "and romfs folders in it.");
        return 2;
    }
    if (game && !game_romfs_fits(game, gv, why, sizeof why)) {
        prep_say("wrong-input game %s", why);
        return 2;
    }
    if (update) {
        if (!uv || uv == (game ? gv : game_version_of("."))) {
            prep_say(uv ? "wrong-input update That's the same version as your game. Choose the update's game files (1.1.0), or leave it out."
                        : "wrong-input update Those aren't the update's game files. Choose the folder that has its exefs and romfs folders in it.");
            return 2;
        }
        if (!game_romfs_fits(update, uv, why, sizeof why)) {
            prep_say("wrong-input update %s", why);
            return 2;
        }
    }
    if (game && !prep_copy(game, ".", gv)) return 1;
    if (update) {
        char dir[64];
        snprintf(dir, sizeof dir, "versions/%s", uv->label);
        g_prep_from = 0.1;
        if (!prep_copy(update, dir, uv)) return 1;
        snprintf(g_settings.game_version, sizeof g_settings.game_version, "%s", uv->key);  // (the update from now on)
        settings_save();
    }
    const char *root = game_dir_for_version(".");
    const GameVersion *v = game_version_of(root);
    if (!v) {
        prep_say("wrong-input game Choose your Donkey Kong Country Returns HD game files: the folder that has its exefs "
                 "and romfs folders in it.");
        return 2;
    }
    if (!game_romfs_fits(root, v, why, sizeof why)) {  // (copied by an earlier release, which didn't check)
        prep_say("wrong-input %s %s", strcmp(root, ".") ? "update" : "game", why);
        return 2;
    }
    mkdir("mods", 0755);  // (recomplauncher.json's Open Mods Folder button)
    if (gamelib_present(root)) {
        prep_say("progress 1 Already built");
    } else {
        int cores = SDL_GetNumLogicalCPUCores(), ram_gb = SDL_GetSystemRAM() / 1024;  // (as the start screen's build)
        GameBuildOpts o = {prep_progress, cores < ram_gb - 2 ? cores : ram_gb - 2 > 1 ? ram_gb - 2 : 1, NULL};
        char why[400] = "";
        g_prep_from = 0.2, g_prep_span = 0.8;
        prep_say("progress 0.2 Building the game code (30 to 60 minutes, once)");
        if (!gamebuild_run(root, &o, why, sizeof why)) {
            prep_say("The game code couldn't be built: %s", why);
            return 1;
        }
        prep_say("progress 1 Built");
    }
    FILE *f = fopen("prepare.done", "wb");  // (recomplauncher.json "done": written last, so a cut-off build never counts)
    if (f) fprintf(f, "%s\n", v->label), fclose(f);
    return f ? 0 : 1;
}

int main(int argc, char **argv) {
#ifdef __APPLE__
    metal_hud_relaunch();
#endif
#if LARECOMP_IOSEXPORT
    for (int i = 1; i < argc; i++)  // (a command-line run: its lines to the terminal as well as the log)
        if (!strcmp(argv[i], "--build-ios")) { plat_cli_begin(); break; }
#endif
    for (int i = 1; i < argc; i++)  // (RecompLauncher's setup step: its lines to the launcher as well as the log)
        if (!strcmp(argv[i], "--prepare")) { plat_cli_begin(); break; }
    plat_init();
#ifdef LARECOMP_DYN_BASE
    LOG("[boot] guest window %llx-%llx (moving: rt.h)\n", (unsigned long long)GUEST_LO, (unsigned long long)GUEST_HI);
#endif
    log_startup_info();
    if (getenv("LARECOMP_REEXEC")) {  // (reserve_guest_space started this process again)
        const char *why = getenv("LARECOMP_REEXEC_WHY"), *n = getenv("LARECOMP_REEXEC");
        if (!why) LOG("[boot] started again (try %s) (LARECOMP_REEXEC set by the caller)\n", n);
        else if (!strcmp(why, REEXEC_FORCED)) LOG("[boot] started again (try %s): %s\n", n, why);
        else LOG("[boot] started again (try %s): the guest address range was in use%s%s\n", n, *why ? ": " : "", why);
    }
#ifdef _WIN32
    setvbuf(stderr, NULL, _IONBF, 0);  // the Windows CRT treats _IOLBF as full buffering
#else
    setvbuf(stderr, NULL, _IOLBF, 0);
#endif
    const char *root = "extracted";  // (in the data root)
    // LARECOMP_NO_LAUNCHER=1 (tools/game_slot.sh sets it for every test run): never the start screen - it can
    // delete game files, and a test's extracted/ may be a link to someone else's. Where it would come up (a forced
    // start screen, "Title screen" in game) the app exits instead. =0: off (start screen tests, scratch data root).
    const char *nl = getenv("LARECOMP_NO_LAUNCHER");
    bool no_launcher = nl && *nl && strcmp(nl, "0");
    bool skip_launcher = no_launcher || getenv("LARECOMP_INPUT");  // tests boot straight in
    if (getenv("LARECOMP_FORCE_LAUNCHER")) skip_launcher = false;  // (test: the start screen, then the scripted input)
    static char arg_root[4096], arg_kit[4096], arg_game[4096], arg_update[4096];  // (>= PATH_MAX: Bionic's fortified
    bool build_ios = false, prepare = false;                                         //  realpath checks it)
    const char *prep_game = NULL, *prep_update = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--play")) skip_launcher = true;
        else if (!strcmp(argv[i], "--prepare")) prepare = true;
        else if (!strncmp(argv[i], "--game=", 7) && argv[i][7])  // (folders: resolved before the data folder is entered)
            prep_game = realpath(argv[i] + 7, arg_game) ? arg_game : argv[i] + 7;
        else if (!strncmp(argv[i], "--update=", 9) && argv[i][9])
            prep_update = realpath(argv[i] + 9, arg_update) ? arg_update : argv[i] + 9;
        else if (!strcmp(argv[i], "--build-ios")) {  // <kit.laskit> [game files]: the iOS app, then exit
            build_ios = true;
            if (i + 1 < argc && !realpath(argv[++i], arg_kit)) snprintf(arg_kit, sizeof arg_kit, "%s", argv[i]);
        }
        else if (argv[i][0] != '-' && !realpath(argv[i], arg_root)) root = argv[i];  // (relative to where we started)
        else if (argv[i][0] != '-') root = arg_root;
    }
    rt_paths_init();  // the data root becomes the working directory (runtime/paths.h)
#if LARECOMP_IOSEXPORT
    if (build_ios) {  // (the iOS export without the start screen: runtime/iosexport.c)
        extern bool iosexport_run_cli(const char *kit, const char *game_dir);
        return iosexport_run_cli(arg_kit, root) ? 0 : 1;
    }
#else
    if (build_ios) { fprintf(stderr, "the iOS export isn't in this build of Unbarreled\n"); return 1; }
#endif
    // The release's instructions: exefs/ and romfs/ next to unbarreled.exe (the data folder) - or in extracted/ as before
    if (!strcmp(root, "extracted") && access("extracted/exefs/main", 0) != 0 && access("exefs/main", 0) == 0) root = ".";
    settings_load();  // (the game version to play: before anything reads the game files)
    if (prepare) {
        int r = prepare_run(prep_game, prep_update);
        fflush(stdout), fflush(stderr);
        return r;
    }
    root = game_dir_for_version(root);
#if (defined(__linux__) && !defined(__ANDROID__)) || (defined(__APPLE__) && !TARGET_OS_IPHONE)
    // Linux, macOS: the data folder is a hidden one, not next to the program, so the player picks the folder with their
    // game files and it is copied there (runtime/ui/add_update.mm).
    if (!game_version_of(root) && !skip_launcher && !getenv("LARECOMP_FORCE_LAUNCHER") && gamebuild_available() &&
        !getenv("RECOMPLAUNCHER_DATA")) {
        extern int launcher_first_start_build(const char *root, char *why, size_t why_size);
        char why[512];
        LOG("[main] first start: no game files yet, asking for them\n");
        if (launcher_first_start_build(root, why, sizeof why) != 2) return 0;  // (closed)
        root = game_dir_for_version(".");
    }
#endif
    if (!game_version_of(root) && !skip_launcher && !getenv("LARECOMP_FORCE_LAUNCHER") && gamebuild_available()) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "Unbarreled", getenv("RECOMPLAUNCHER_DATA")
                                 ? "Set Unbarreled up in RecompLauncher first: choose your own Donkey Kong Country Returns HD "
                                   "game files on its page (the folder with the exefs and romfs folders)."
                                 : "Put your own Donkey Kong Country Returns HD game files next to unbarreled.exe:\n"
                                   "the exefs and romfs folders. Then start Unbarreled again.", NULL);
        return 0;
    }
    {   // (before the build: a romfs that isn't there was only found after it, and one of another release crashed)
        char why[400], dir[4096];
        if (game_version_of(root) && !game_romfs_fits(root, game_version_of(root), why, sizeof why))
            FATAL("game files in %s: %s\n", realpath(root, dir) ? dir : root, why);
    }
    if (game_version_of(root) && !gamelib_present(root) && gamebuild_available()) root = first_start_build(root);
    // Workaround: the start screen still sets up and checks Link's Awakening's files (its file list, its versions) and
    // turns DKCR's away, so with DKCR's files already in the game folder it is passed over and the game starts - a
    // double-click on the exe plays. LARECOMP_FORCE_LAUNCHER=1 still shows it.
    const GameVersion *gv = game_version_of(root);
    bool dkcr_files = gv && !strncmp(gv->key, "dkcr", 4) && !getenv("LARECOMP_FORCE_LAUNCHER");
    if (dkcr_files) skip_launcher = true;
    for (bool title = !skip_launcher;;) {
        if (title && dkcr_files) title = false;  // ("Title screen" in game: the game again, as above)
        if (title && no_launcher) {
            fprintf(stderr, "[main] LARECOMP_NO_LAUNCHER is set: not showing the start screen - exiting\n");
            exit(3);
        }
        if (title) {  // start screen (runtime/ui/launcher.mm): game files setup, seed choice, settings
            extern void launcher_run(const char *root);
            launcher_run(root);
        }
        boot(root);
        int kind = ui_run();  // window and input on the main thread; returns when a reboot is requested
        teardown();
        if (kind == RT_REBOOT_RELAUNCH) relaunch();
        title = kind == RT_REBOOT_TITLE;
    }
}
