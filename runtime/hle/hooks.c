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
#include "../game_addresses.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../cpu.h"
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
