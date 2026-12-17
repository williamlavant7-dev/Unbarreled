// Hide HUD (Settings > Video): the game's HUD in a level drawn invisible - the hearts, items and counters (with the
// Super Guide, Time Attack and Turbo mode elements beside them), the bonus room's timer and count, and the bubble a
// player off screen is shown in. The pause menu, the fades, the death transition and the level's end are left as
// they are, and the counters show again while the game is paused (its pause menu lists them).
//
// The HUD is the Unity UI under the game's GameplayUIController. Each of those parts is given a CanvasGroup of ours,
// its alpha 0 while the HUD is hidden and 1 again after. The game fades its own groups (the hearts and counters, while
// a player is behind them) and never sees ours, so its HUD logic runs as before and only what's drawn changes: what
// flies to a counter when it's picked up still flies there.
//
// Applied after each InGameHudUnityAdapter.InGameHudUpdate, InGameHudOnPause and InGameHudOnUnpause. The game calls
// them through delegates (every frame in play, and as it pauses and goes on), so each is replaced (dispatch.c
// hle_override) by itself followed by this, and the game code stays as it is.
#include "../game_addresses.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../cpu.h"
#include "../hle.h"
#include "../rt.h"
#include "../settings.h"

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static bool alive(uint64_t obj) { return obj && rd64(obj + 0x10); }  // (UnityEngine.Object m_CachedPtr: not destroyed)

// x0, x1 and s0 in; x0 out, and s0 in *ret
static uint64_t game_call(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, float s0, float *ret) {
    c->x[0] = x0;
    c->x[1] = x1;
    c->v[0] = 0;
    memcpy(&c->v[0], &s0, sizeof s0);
    guest_call(c, fn);
    if (ret) memcpy(ret, &c->v[0], sizeof *ret);
    return c->x[0];
}

static bool paused;  // (the game's own pause)
RT_ON_RESET(hud_reset) { paused = false; }

// The game's function at addr, then the parts hidden or shown
static void hud_after(Cpu *c, uint64_t addr) {
    uint64_t self = c->x[0];
    GuestFn fn = dispatch_lookup(addr);
    if (!fn) FATAL("no function at the HUD's %llx\n", (unsigned long long)addr);
    fn(c);
    if (addr != GA(HUD_UPDATE)) paused = addr == GA(HUD_ON_PAUSE);
    static bool hidden;  // (our groups' alpha is 0)
    bool hide = g_settings.hide_hud && !paused;
    if (!hide && !hidden) return;
    uint64_t ui = self ? rd64(self + GA(HUD_UI_CONTROLLER)) : 0;
    uint64_t health = alive(ui) ? rd64(ui + GA(UI_HEALTH_PANEL)) : 0;
    uint64_t group = alive(health) ? rd64(health + GA(HEALTH_PANEL_CANVAS_GROUP)) : 0;
    if (!alive(group)) return;
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    uint64_t type = game_call(c, GA(OBJECT_GET_TYPE), group, 0, 0, NULL);  // (CanvasGroup)
    uint64_t secret = rd64(ui + GA(UI_SECRET_CONTROLLER));
    uint64_t parts[3] = {rd64(ui + GA(UI_BASE_PANEL)), rd64(ui + GA(UI_OFFSCREEN_PANEL)),
                         alive(secret) ? game_call(c, GA(COMPONENT_GET_GAME_OBJECT), secret, 0, 0, NULL) : 0};
    float want = hide ? 0.0f : 1.0f;
    for (int i = 0; type && i < 3; i++) {
        if (!alive(parts[i])) continue;
        uint64_t g = game_call(c, GA(GAME_OBJECT_GET_COMPONENT), parts[i], type, 0, NULL);
        if (!g && hide) {
            g = game_call(c, GA(GAME_OBJECT_ADD_COMPONENT), parts[i], type, 0, NULL);
            LOG("[hud] part %d given a CanvasGroup%s\n", i, g ? "" : ": couldn't");
        }
        float a;
        if (!alive(g)) continue;
        game_call(c, GA(CANVAS_GROUP_GET_ALPHA), g, 0, 0, &a);
        if (a != want) game_call(c, GA(CANVAS_GROUP_SET_ALPHA), g, 0, want, NULL);
    }
    if (hidden != hide) LOG("[hud] %s%s\n", hide ? "hidden" : "shown", paused ? " (paused)" : "");
    hidden = hide;
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

static void hud_update(Cpu *c) { hud_after(c, GA(HUD_UPDATE)); }
static void hud_on_pause(Cpu *c) { hud_after(c, GA(HUD_ON_PAUSE)); }
static void hud_on_unpause(Cpu *c) { hud_after(c, GA(HUD_ON_UNPAUSE)); }

// (runtime/hle/hooks.c hooks_init)
void hud_init(void) {
    hle_override(GA(HUD_UPDATE), hud_update, "InGameHudUnityAdapter.InGameHudUpdate");
    hle_override(GA(HUD_ON_PAUSE), hud_on_pause, "InGameHudUnityAdapter.InGameHudOnPause");
    hle_override(GA(HUD_ON_UNPAUSE), hud_on_unpause, "InGameHudUnityAdapter.InGameHudOnUnpause");
}
