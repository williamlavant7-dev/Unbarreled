// Adding the update's game files: add_update.h
#include "add_update.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include "../paths.h"
#include "../game_addresses.h"
extern "C" {
#include "../settings.h"
int rt_game_versions(const char *keys[], const char *labels[], int max);  // runtime/main.c
void rt_game_versions_refresh(void);
}

// The update: the newest release in versions.h (its first entry). The original: the one it updates.
#define UPDATE_KEY "dkcr"
#define UPDATE_DIR "versions/1.1.0"

enum { COPIED = 100 };  // (the copy finished, not yet taken in: add_update_state)
static std::atomic<int> g_state{ADD_UPDATE_IDLE};
static std::atomic<float> g_frac{0};
static std::string g_src;
static bool g_first;  // the game files of a first start (add_game_pick), not the update's
static char g_err[400];

bool add_update_wanted(void) {
    const char *keys[8], *labels[8];
    int n = rt_game_versions(keys, labels, 8);
    if (n < 1 || !strcmp(keys[0], UPDATE_KEY)) return false;  // (no game files, or the main ones are the update)
    for (int i = 1; i < n; i++)
        if (!strcmp(keys[i], UPDATE_KEY)) return false;
    return true;
}

// Copied: the rest on the thread that asks (the menu's or the start screen's), where the versions list is read
int add_update_state(void) {
    int expect = COPIED;
    if (g_state.compare_exchange_strong(expect, ADD_UPDATE_COPYING)) {
        if (!g_first) {  // (a first start's: runtime/main.c looks for them again)
            rt_game_versions_refresh();
            snprintf(g_settings.game_version, sizeof g_settings.game_version, "%s", UPDATE_KEY);  // (the update from now on)
            settings_save();
        }
        g_state = ADD_UPDATE_DONE;
    }
    int s = g_state;
    return s == COPIED ? ADD_UPDATE_COPYING : s;
}
float add_update_progress(void) { return g_frac; }
const char *add_update_error(void) { return g_err; }
void add_update_cancel(void) { if (g_state == ADD_UPDATE_COPYING) rt_data_move_cancel(); }
void add_update_reset(void) {
    if (g_state == ADD_UPDATE_DONE || g_state == ADD_UPDATE_FAILED) g_state = ADD_UPDATE_IDLE;
}

static void fail(const char *why) {
    snprintf(g_err, sizeof g_err, "%s", why);
    fprintf(stderr, "[update] %s\n", why);
    g_state = ADD_UPDATE_FAILED;
}

static void *copy_thread(void *) {
    g_frac = 0;
    char err[400] = "";
    bool ok = rt_game_files_add(g_src.c_str(), g_first ? "." : UPDATE_DIR, [](int, double f) { g_frac = (float)f; }, err, sizeof err);
    if (!ok) { fail(err); return NULL; }
    g_state = COPIED;
    return NULL;
}

static void picked(void *, const char *const *list, int) {
    if (!list || !list[0]) { g_state = ADD_UPDATE_IDLE; return; }  // (closed without a folder)
    g_src = list[0];
    const GameVersion *v = game_version_of(g_src.c_str());
    if (!v && g_first) { fail("That isn't Donkey Kong Country Returns HD. Choose the folder that has its exefs and romfs folders in it."); return; }
    if (!v) { fail("Those aren't the update's game files. Choose the folder that has its exefs and romfs folders in it."); return; }
    if (!g_first && strcmp(v->key, UPDATE_KEY)) { fail("That's the original release (1.0.0). Choose the update's game files (1.1.0)."); return; }
    char why[400];
    if (!game_romfs_fits(g_src.c_str(), v, why, sizeof why)) { fail(why); return; }
    fprintf(stderr, "[update] adding %s game files from %s\n", g_first ? "the" : "the update's", g_src.c_str());
    g_state = ADD_UPDATE_COPYING;
    pthread_t th;
    if (pthread_create(&th, NULL, copy_thread, NULL) != 0) { fail("Couldn't start copying."); return; }
    pthread_detach(th);
}

// (on the main thread: the in-game menu is drawn on the GPU thread, and macOS ends the game when a file window is made there)
static void SDLCALL ask(void *win) { SDL_ShowOpenFolderDialog(picked, NULL, (SDL_Window *)win, NULL, false); }

static void pick(SDL_Window *win) {
    int s = g_state;
    if (s == ADD_UPDATE_PICKING || s == ADD_UPDATE_COPYING) return;
    g_err[0] = 0;
    g_state = ADD_UPDATE_PICKING;
    if (const char *from = getenv("LARECOMP_ADD_UPDATE_FROM")) {  // (test: that folder, without the folder window)
        const char *list[] = {from, NULL};
        picked(NULL, list, 0);
        return;
    }
    SDL_RunOnMainThread(ask, win, false);
}
void add_update_pick(SDL_Window *win) { g_first = false; pick(win); }
void add_game_pick(SDL_Window *win) { g_first = true; pick(win); }
