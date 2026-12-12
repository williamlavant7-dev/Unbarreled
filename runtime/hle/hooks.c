// Hook points: instructions of the game's code that call into the runtime (tools/patches_dkcr.py HOOKS). The generated
// code at a hook site runs `rt_hook(c, site)` first; what a hook does lives here, so changing it rebuilds the app,
// not the game code.
//
// rt_hook returns 0: run the site's own instruction, 1: the hook did it all, 2..: jump to the site's targets
// (HOOKS[site][1], in order).
//
// To add one: name its address in runtime/game_addresses/patches_dkcr.h (and the other versions' tables), list it in
// tools/patches_dkcr.py HOOKS (with the instruction word it checks, or a tuple of words where the versions differ),
// and handle it below by comparing site with GA(NAME).
//
// A game function that's only called through a pointer (Unity calling a script's LateUpdate) can be replaced instead,
// without touching the game code: hooks_init registers it (dispatch.c hle_override), and the replacement calls the
// game's own function (dispatch_lookup) around what it adds.
#include "../game_addresses.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../cpu.h"
#include "../hle.h"
#include "../rt.h"

void cheats_frame(Cpu *c);  // runtime/hle/cheats.c
bool rt_dkcr_aspect_stale(float aspect);  // runtime/nvn/output_scale.c

static Cpu *main_cpu;  // the game's main thread (dk3ds.Main.Update runs there)

// A camera's aspect is set when Unity sets the camera up (ResetAspect; tools/patches_dkcr.py widens it with the
// picture), and again only when its target changes size. The picture changes shape without that (Aspect ratio, the
// window's size), so a camera about to give its projection, with an automatic aspect from an earlier shape, is reset
// the way Unity does after a resize. On the main thread only: Unity sets its cameras up there (URP asks every camera
// for its projection there each frame). x0 is the Camera; GetProjectionMatrix's registers come back as they were.
static void camera_aspect(Cpu *c) {
    uint64_t cam = c->x[0];
    if (c != main_cpu || !cam || !*(volatile uint8_t *)(uintptr_t)(cam + GA(CAMERA_ASPECT_AUTO))) return;
    float aspect;
    memcpy(&aspect, (const void *)(uintptr_t)(cam + GA(CAMERA_ASPECT)), 4);
    if (!rt_dkcr_aspect_stale(aspect)) return;
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    guest_call(c, GA(CAMERA_RESET_ASPECT));
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

// The clouds a save loads through, before the world map (and on the way to and from the cloud world): SceneLoader's
// cloud transition makes their camera an overlay once the new scene has a current camera
// (DefaultCameraAdapter.GetCurrentCamera), and UnityCloudTransitionAdapter.LateUpdate puts it in that camera's stack.
// An overlay is drawn only in an enabled base camera's stack, and the world map's current camera isn't enabled yet on
// that frame (the map's Camera is, a frame later): only the 2D layer was drawn, one black frame in the middle of the
// clouds. The game's code is the cause; LateUpdate is called by Unity through a function pointer, so it's replaced here
// (dispatch.c hle_override) by itself followed by this, and the game code stays as it is: while the camera the clouds
// would be drawn with is missing or disabled, they're a base camera again, drawn by themselves as before the switch,
// and an overlay once it's enabled. The game's own SetCameraAsBase / SetCameraAsOverlay switch them (neither changes
// m_isOverlay, so LateUpdate goes on following the current camera).
static bool clouds_alone;
RT_ON_RESET(clouds_reset) { clouds_alone = false; }
static void cloud_late_update(Cpu *c) {
    uint64_t self = c->x[0];
    GuestFn late_update = dispatch_lookup(GA(CLOUD_LATE_UPDATE));
    if (!late_update) FATAL("no function at the cloud transition's LateUpdate\n");
    late_update(c);
    if (!self || !*(volatile uint8_t *)(uintptr_t)(self + GA(CLOUD_IS_OVERLAY))) return;
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    uint64_t cam = *(volatile uint64_t *)(uintptr_t)(self + GA(CLOUD_ACTIVE_CAMERA));
    bool on = false;
    if (cam && *(volatile uint64_t *)(uintptr_t)(cam + 0x10)) {  // (UnityEngine.Object m_CachedPtr: not destroyed)
        c->x[0] = cam, c->x[1] = 0;
        guest_call(c, GA(BEHAVIOUR_IS_ACTIVE_AND_ENABLED));
        on = c->x[0] & 1;
    }
    if (!on || clouds_alone) {
        c->x[0] = self, c->x[1] = 0;
        guest_call(c, on ? GA(CLOUD_SET_CAMERA_AS_OVERLAY) : GA(CLOUD_SET_CAMERA_AS_BASE));
        if (on || !clouds_alone) LOG("[clouds] %s\n", on ? "an overlay again: the current camera is enabled"
                                                          : "drawn by themselves: the current camera isn't enabled");
        clouds_alone = !on;
    }
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

// (runtime/main.c boot, after dispatch_init: the addresses are the running version's)
void hooks_init(void) {
    hle_override(GA(CLOUD_LATE_UPDATE), cloud_late_update, "UnityCloudTransitionAdapter.LateUpdate");
}

int rt_hook(Cpu *c, uint64_t site) {
    if (site == GA(MAIN_UPDATE_SITE)) {  // dk3ds.Main.Update: once a frame, on the game's main thread
        main_cpu = c;
        cheats_frame(c);
        return 0;
    }
    if (site == GA(CAMERA_PROJECTION_SITE)) {  // Camera::GetProjectionMatrix
        camera_aspect(c);
        return 0;
    }
    LOG("[hook] no hook handles site %llx: running its own instruction\n", (unsigned long long)site);
    return 0;
}
