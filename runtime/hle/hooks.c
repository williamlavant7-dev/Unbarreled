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
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../cpu.h"
#include "../hle.h"
#include "../record.h"
#include "../rt.h"

void cheats_frame(Cpu *c);  // runtime/hle/cheats.c
bool cheats_barrel_grab(Cpu *c, uint64_t player);
void cheats_init(void);
void load_ahead_init(void);
void wide_picture_init(void);
void hud_init(void);         // runtime/hle/hud.c
int rt_frame_hz(void);       // runtime/hle/vi.c
bool rt_dkcr_aspect_stale(float aspect);  // runtime/nvn/output_scale.c
float rt_dkcr_aspect(float aspect);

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

// FMOD's IMA ADPCM block decoder (the game's sound effects are stored this way; Unity decodes each into 16-bit PCM
// while it loads a level). Unity's loading thread holds its PersistentManager lock while it reads a level's objects,
// and over half of that time went to this loop as recompiled code: the main thread, which takes the same lock to set
// the loaded objects up, then waited 2-17 ms a frame, a stutter at 120 fps while DK runs into a level. This is the
// same loop compiled for the host. Arguments: x0 the blocks, x1 the samples out, w2 how many blocks, w3 bytes per
// block, w4 samples per block, w5 the distance between two samples out (the channel count). A block is the first
// sample (16 bits) and the step index (8 bits, then one unused), then a nibble per sample, low nibble first; the
// tables are the standard ones, as the game's own (both versions). The game's code goes on from x0..x2 when this
// returns: with no blocks left it returns 0, and a block with a bad step index (which this leaves to it) returns its
// error, as before.
static const int16_t ima_step[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
    118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
    6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794,
    32767};
static const int8_t ima_index[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};

static inline int ima_sample(int n, int *pred, int *index) {
    int step = ima_step[*index], diff = step >> 3;
    if (n & 4) diff += step;
    if (n & 2) diff += step >> 1;
    if (n & 1) diff += step >> 2;
    int p = *pred + ((n & 8) ? -diff : diff);
    p = p < -32768 ? -32768 : p > 32767 ? 32767 : p;
    int i = *index + ima_index[n];
    *index = i < 0 ? 0 : i > 88 ? 88 : i;
    return *pred = p;
}

static void fmod_ima_decode(Cpu *c) {
    const uint8_t *src = (const uint8_t *)(uintptr_t)c->x[0];
    int16_t *dst = (int16_t *)(uintptr_t)c->x[1];
    uint32_t blocks = (uint32_t)c->x[2], block_bytes = (uint32_t)c->x[3];
    int32_t per_block = (int32_t)c->x[4];
    int64_t stride = (int32_t)c->x[5];
    if (per_block < 1) return;  // (the game's own loop: it never ends for 0)
    for (; blocks; --blocks, src += block_bytes, dst += per_block * stride) {
        uint32_t h;
        memcpy(&h, src, 4);
        int pred = (int16_t)h, index = (h >> 16) & 0xff;
        if (index > 88) break;
        dst[0] = (int16_t)h;
        int16_t *o = dst;
        const uint8_t *in = src + 4;
        for (int32_t left = per_block - 1; left > 0; left -= 2) {
            int b = *in++;  // (read once for both of its samples, as the game's loop does)
            *(o += stride) = (int16_t)ima_sample(b & 15, &pred, &index);
            if (left > 1) *(o += stride) = (int16_t)ima_sample(b >> 4, &pred, &index);
        }
    }
    c->x[0] = (uint64_t)(uintptr_t)src;
    c->x[1] = (uint64_t)(uintptr_t)dst;
    c->x[2] = blocks;
}

// The sound a level starts with (#65: the 1- or 2-player jingle the world map's load screen picks,
// CLoadConfirmScreen.ProcessResult) is played by CGraphicalTransition.PlaySoundOverEverything, meant to go on over the
// transition into the level. But the map is unloaded partway through it, and AudioManager.ISOM_DestroyBeforeFactories
// then releases every sound still playing, this one too: the game's own code cut it off at about 1.3 of its 2.5 s.
// (Time Attack's and Mirror Mode's jingles are AudioSystem one-shots, which that release doesn't touch.) That one sound
// is left out of the release: it plays to its end, and the AudioManager's own update takes it back then like any sound
// that has finished. Its handle (the instance and its serial; the instance's own copy at +0x58, +0x60 changes once it's
// reused) tells it apart. Both on the game's main thread.
static uint64_t start_sound;
static uint32_t start_sound_serial;
RT_ON_RESET(start_sound_reset) { start_sound = 0; }

static bool start_sound_kept(uint64_t inst) {
    if (!inst || inst != start_sound) return false;
    start_sound = 0;
    return *(volatile uint64_t *)(uintptr_t)(inst + 0x58) == inst &&
           *(volatile uint32_t *)(uintptr_t)(inst + 0x60) == start_sound_serial;
}

// An animation that moves its character (root motion) keeps its rotation as four curves, one per quaternion
// component (dk3ds RootMotionState, the port's own code). UpdateRootMotion samples them each frame and takes the
// step from the last sample, and nothing makes a sample a unit quaternion: on a key it is one, between keys each
// component is interpolated by itself and the quaternion comes out shorter. At 60 fps the samples land on the keys; at
// 120 half of them fall between, and a step from a short quaternion turns the character by the wrong angle and
// shrinks it. A fast turn ends short (#66: in 1-2, Donkey Kong turns to jump off a grass wall, the turn stops 18
// degrees short, his step back from the wall comes out short, and the jump starts inside the wall and bounces off
// it). x20 is the RootMotionState: its step (m_RootRotationDelta, +0x44 in both versions) is made a unit quaternion
// before Update hands it out. A step that is one already (samples on keys, as at 60 fps) is left as it is, bit for bit.
static void root_motion_step(Cpu *c) {
    float q[4];
    void *p = (void *)(uintptr_t)(c->x[20] + 0x44);
    memcpy(q, p, sizeof q);
    float n = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (!(n > 0) || fabsf(n - 1) < 1e-5f) return;
    float s = 1 / sqrtf(n);
    for (int i = 0; i < 4; i++) q[i] *= s;
    memcpy(p, q, sizeof q);
}

// (runtime/main.c boot, after dispatch_init: the addresses are the running version's)
// Controller Selection's Details page shows player 1's controller with our pictures (runtime/nvn/texpatch.c); its title
// names the Switch controller the game thinks it is. The game sets it from its texts by key, through
// LocalizationTarget's vtable (dispatch.c hle_override catches that); for ours it's then set again as plain text. The game
// has no texts for them, so our strings are built here as the game's own (System.String: its class from the text the game
// just set, the length, UTF-16), outside its heap (the collector leaves what isn't its own alone).
enum { KEY_PRO_CONTROLLER_TITLE = 1187736880 };  // ("Nintendo Switch Pro Controller", both versions)
typedef struct { uint64_t klass, monitor; int32_t len; uint16_t c[40]; } GuestString;
static void loc_set_key(Cpu *c) {
    uint64_t self = c->x[0];
    uint32_t key = (uint32_t)c->x[1];
    GuestFn orig = dispatch_lookup(GA(LOC_SET_KEY));
    if (!orig) FATAL("no function at LocalizationTarget.SetLocalizationKey\n");
    orig(c);
    if (key != KEY_PRO_CONTROLLER_TITLE || !self) return;
    extern int input_pad_picture(int player);  // runtime/hle/input.c
    static const char *const names[] = {"Xbox 360 Controller", "Xbox Controller", "DualSense Wireless Controller"};
    int pic = input_pad_picture(0);
    if (pic < 1 || pic > 3) return;
    // m_textsToLocalize (a List<TMP_Text>): its first text's m_text, the string just set
    uint64_t list = *(volatile uint64_t *)(uintptr_t)(self + 0x20);
    uint64_t items = list && *(volatile int32_t *)(uintptr_t)(list + 0x18) > 0 ? *(volatile uint64_t *)(uintptr_t)(list + 0x10) : 0;
    uint64_t text = items ? *(volatile uint64_t *)(uintptr_t)(items + 0x20) : 0;
    uint64_t str = text ? *(volatile uint64_t *)(uintptr_t)(text + 0xd8) : 0;
    if (!str) return;
    static GuestString ours[3];
    GuestString *g = &ours[pic - 1];
    g->klass = *(volatile uint64_t *)(uintptr_t)str, g->monitor = 0;
    const char *n = names[pic - 1];
    for (g->len = 0; n[g->len]; g->len++) g->c[g->len] = (uint16_t)n[g->len];
    g->c[g->len] = 0;
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    c->x[0] = self, c->x[1] = (uint64_t)(uintptr_t)g;
    guest_call(c, GA(LOC_SET_PLAIN_TEXT));
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

// A recording's file has one frame per game frame, however long the PC took to draw it (runtime/record.h). The world
// moves a fixed step a frame, but what goes by Unity's clock took each frame's real time: recorded in 8K at 24 fps, the
// loading screen's running Kongs went 2.5 times too fast in the video. While a recording runs, each frame is one video
// frame long for Unity too: its scaled time by its own setting for this (captureDeltaTime; 0: real time), and its
// unscaled time, which that leaves real and which the Kongs' animators, cannons' cooldowns and the panels go by, by
// moving the origin it's counted from on by what the frame took beyond that (it goes on from there afterwards).
// The engine's update takes the TimeManager and the time now, in seconds; the animators take their step right after it.
static void clock_update(Cpu *c) {
    static bool on;
    bool want = rec_running() && !rec_paused();
    GuestFn update = dispatch_lookup(GA(TIME_UPDATE));
    if (!update) FATAL("no function at the TimeManager's update\n");
    if (want != on) {
        uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
        __uint128_t v[32];
        memcpy(x, c->x, sizeof x);
        memcpy(v, c->v, sizeof v);
        float dt = want ? 1.0f / (float)rt_frame_hz() : 0.0f;
        c->v[0] = 0;
        memcpy(&c->v[0], &dt, sizeof dt);
        guest_call(c, GA(TIME_SET_CAPTURE_DELTA));
        memcpy(c->x, x, sizeof x);
        memcpy(c->v, v, sizeof v);
        c->sp = sp;
        c->nzcv = nzcv;
        on = want;
        LOG("[rec] the game's clock goes by %s\n", on ? "the frames recorded" : "real time");
    }
    if (on) {
        uint8_t *origin = (uint8_t *)(uintptr_t)(c->x[0] + GA(TIME_ORIGIN)), *time = (uint8_t *)(uintptr_t)(c->x[0] + GA(TIME_UNSCALED));
        double now, step = 1.0 / rt_frame_hz();
        memcpy(&now, &c->v[0], sizeof now);
        if (GA(TIME_RATIONAL)) {
            uint32_t tick[2];  // denominator, numerator (1/141120000 s, the same in both)
            int64_t t, o;
            memcpy(&t, time, sizeof t);
            memcpy(tick, time + 8, sizeof tick);
            if (tick[1]) {
                o = (int64_t)((now - step) * tick[0] / tick[1]) - t;
                memcpy(origin, &o, sizeof o);
            }
        } else {
            double t, o;
            memcpy(&t, time, sizeof t);
            o = now - step - t;
            memcpy(origin, &o, sizeof o);
        }
    }
    update(c);
}

void hooks_init(void) {
    hle_override(GA(LOC_SET_KEY), loc_set_key, "LocalizationTarget.SetLocalizationKey");
    hle_override(GA(CLOUD_LATE_UPDATE), cloud_late_update, "UnityCloudTransitionAdapter.LateUpdate");
    hle_override(GA(TIME_UPDATE), clock_update, "TimeManager.Update");
    cheats_init();
    load_ahead_init();
    wide_picture_init();
    hud_init();
}

// The DK tie's wipe on a picture wider than 16:9: its clip swings it between two places just past the sides of a 16:9
// picture, and the game covers the picture up to where the tie is. A wider picture shows those places: the tie stood
// in it while a level loaded, with nothing past it. Its path is spread from the camera's middle by as much as the
// picture is wider (its model moved, not the animated bone), so it starts and ends past the sides again.
enum { TIE_CAMERA = 0x30, TIE_BONE = 0x38, TIE_ANIMANCER = 0x40 };  // UnityCDKTieWipeAdapter (both versions)

static uint64_t tie_call(Cpu *c, uint64_t fn, uint64_t self) {
    c->x[0] = self, c->x[1] = 0;
    guest_call(c, fn);
    return c->x[0];
}

static void tie_place(Cpu *c, uint64_t transform, float p[3]) {
    tie_call(c, GA(TRANSFORM_GET_POSITION), transform);
    for (int i = 0; i < 3; i++) memcpy(&p[i], &c->v[i], 4);
}

static void tie_wipe_spread(Cpu *c, uint64_t adapter) {
    static uint64_t model;       // the tie's model, how far it was moved and where that put it
    static float moved, x_then;  // (another model, or one put back since: not moved)
    float wider = rt_dkcr_aspect(16.0f / 9.0f) / (16.0f / 9.0f), at[3], bone[3], cam[3];
    uint64_t m = tie_call(c, GA(COMPONENT_GET_TRANSFORM), *(uint64_t *)(uintptr_t)(adapter + TIE_ANIMANCER));
    uint64_t cm = tie_call(c, GA(COMPONENT_GET_TRANSFORM), *(uint64_t *)(uintptr_t)(adapter + TIE_CAMERA));
    if (!m || !cm) return;
    tie_place(c, m, at);
    if (m != model || at[0] != x_then) moved = 0;
    if (wider <= 1.001f && !moved) return;
    tie_place(c, *(uint64_t *)(uintptr_t)(adapter + TIE_BONE), bone);
    tie_place(c, cm, cam);
    float move = (wider - 1) * (bone[0] - moved - cam[0]);
    at[0] += move - moved;
    for (int i = 0; i < 3; i++) {
        c->v[i] = 0;
        memcpy(&c->v[i], &at[i], 4);
    }
    tie_call(c, GA(TRANSFORM_SET_POSITION), m);
    tie_place(c, m, at);
    model = m, moved = move, x_then = at[0];
}

// (UpdateTransition reads the tie's place next, all its registers as they were)
static void tie_wipe_place(Cpu *c) {
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    tie_wipe_spread(c, x[19]);
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

// The DK tie that wipes to and from the loading screen: UpdateTransition sets its animation's time each frame, from 0
// the frame after it started, but on the frame it starts Unity's own update moves it by that frame's deltaTime. After
// a long frame (a level just loaded) the tie was drawn far into the picture for one frame, then came in from the edge.
// It starts that much before its first frame instead. On a wide picture it is posed at its start here already, for its
// place (tie_wipe_spread): the last wipe may have left it at the other side.
static void tie_wipe_start(Cpu *c) {
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv, state = c->x[0];
    if (!state) return;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    if (rt_dkcr_aspect(16.0f / 9.0f) > 16.0f / 9.0f + 0.002f) {
        c->v[0] = 0;
        c->x[0] = state, c->x[1] = 0;
        guest_call(c, GA(ANIMANCER_SET_TIME));
        tie_call(c, GA(ANIMANCER_EVALUATE), *(uint64_t *)(uintptr_t)(x[19] + TIE_ANIMANCER));
    }
    tie_wipe_spread(c, x[19]);
    c->x[0] = 0;  // (its MethodInfo)
    guest_call(c, GA(TIME_DELTA));
    float dt;
    memcpy(&dt, &c->v[0], 4);
    double t = -(double)dt;
    c->v[0] = 0;
    memcpy(&c->v[0], &t, 8);
    c->x[0] = state, c->x[1] = 0;
    guest_call(c, GA(ANIMANCER_SET_TIME));
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
}

int rt_hook(Cpu *c, uint64_t site) {
    if (site == GA(ROOT_MOTION_SITE)) {  // each animation with root motion, each frame
        root_motion_step(c);
        return 0;
    }
    if (site == GA(FMOD_IMA_DECODE_SITE)) {  // (its own instruction then returns, or goes on with a bad block)
        fmod_ima_decode(c);
        return 0;
    }
    if (site == GA(MAIN_UPDATE_SITE)) {  // dk3ds.Main.Update: once a frame, on the game's main thread
        main_cpu = c;
        cheats_frame(c);
        return 0;
    }
    if (site == GA(BARREL_GRAB_SITE)) return cheats_barrel_grab(c, c->x[1]);  // (1: the grab is skipped)
    if (site == GA(CAMERA_PROJECTION_SITE)) {  // Camera::GetProjectionMatrix
        camera_aspect(c);
        return 0;
    }
    if (site == GA(TIE_WIPE_START_SITE)) {
        tie_wipe_start(c);
        return 0;
    }
    if (site == GA(CREATURE_APPEAR_SITE)) {
        extern void wide_creature_appear(Cpu *c);
        wide_creature_appear(c);
        return 0;
    }
    if (site == GA(TIE_WIPE_PLACE_SITE)) {
        tie_wipe_place(c);
        return 0;
    }
    if (site == GA(START_SOUND_SITE)) {  // the sound a level starts with, just started
        start_sound = c->x[0];
        start_sound_serial = (uint32_t)c->x[1];
        return 0;
    }
    if (site == GA(SOUND_RELEASE_SITE)) {  // a scene's sounds released: not that one (the call is skipped)
        if (!start_sound_kept(c->x[0])) return 0;
        LOG("[sound] the level's start sound plays on through the scene change\n");
        return 1;
    }
    LOG("[hook] no hook handles site %llx: running its own instruction\n", (unsigned long long)site);
    return 0;
}
