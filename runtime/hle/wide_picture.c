// A picture wider than 16:9 (Aspect ratio: Unlocked; runtime/nvn/output_scale.c widens the cameras): the things the game
// made just as wide as a 16:9 picture, made to reach the sides again. The DK tie's wipe is in runtime/hle/hooks.c.
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../game_addresses.h"
#include "../cpu.h"
#include "../hle.h"
#include "../rt.h"
#include "wide_picture.h"

float rt_dkcr_aspect(float aspect);  // runtime/nvn/output_scale.c

static float wider(void) { return rt_dkcr_aspect(16.0f / 9.0f) / (16.0f / 9.0f); }  // (1: the picture is 16:9)

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }
static float rdf(uint64_t a) { return *(volatile float *)(uintptr_t)a; }
static void wrf(uint64_t a, float f) { *(volatile float *)(uintptr_t)a = f; }

static void get3(Cpu *c, uint64_t fn, uint64_t self, float p[3]) {
    c->x[0] = self, c->x[1] = 0;
    guest_call(c, fn);
    for (int i = 0; i < 3; i++) memcpy(&p[i], &c->v[i], 4);
}

static void set3(Cpu *c, uint64_t fn, uint64_t self, const float p[3]) {
    c->x[0] = self, c->x[1] = 0;
    for (int i = 0; i < 3; i++) c->v[i] = 0, memcpy(&c->v[i], &p[i], 4);
    guest_call(c, fn);
}

// The loading screen's scenery (LoadingScreenBackgroundGraphics): eight tiles in a row, 8.15 apart (1.0.0: 8.1), moving
// past; one more than 40.75 from the middle goes to the other end of the row (UpdateBackgroud). The row starts, and is moved
// round, off to one side of the middle: it covers the 33.6 a 16:9 picture sees, but its end shows in a wider one.
// There the row is laid out about the middle and moved round evenly, which covers 57 at any time (21:9 sees 44). Wider
// yet, the tiles are made wider by what is missing (32:9: a fifth). SetBackgroundGraphics lays it out again for every
// load, which its two limits tell.
enum { ADAPTER_SCENERY = 0x60, TILES = 0x30, SPEED = 0x38, ROUND = 0x3c, ROUND_ADJ = 0x40, TILE_COUNT = 8 };
static const float SEEN = 34.4f;  // (what a 16:9 picture sees, and a little)

static void scenery_spread(Cpu *c, uint64_t scenery) {
    float w = wider(), round = rdf(scenery + ROUND), width = fabsf(round) / 7;
    if (w <= 1.001f || width < 8 || width > 8.3f || fabsf(fabsf(rdf(scenery + ROUND_ADJ)) - 2 * width) > 0.02f) return;
    uint64_t tiles = rd64(scenery + TILES);  // (a Transform[])
    if (!tiles || *(volatile int *)(uintptr_t)(tiles + 0x18) != TILE_COUNT) return;
    float stretch = fmaxf(1, SEEN * w / (7 * width)), tile = width * stretch, side = copysignf(1, round);
    for (int i = 0; i < TILE_COUNT; i++) {
        uint64_t t = rd64(tiles + 0x20 + 8 * (uint64_t)i);
        float p[3], s[3];
        get3(c, GA(TRANSFORM_GET_LOCAL_POSITION), t, p);
        get3(c, GA(TRANSFORM_GET_LOCAL_SCALE), t, s);
        p[0] = side * tile * (3.5f - (float)i);
        s[0] = copysignf(stretch, s[0]);
        set3(c, GA(TRANSFORM_SET_LOCAL_POSITION), t, p);
        set3(c, GA(TRANSFORM_SET_LOCAL_SCALE), t, s);
    }
    wrf(scenery + ROUND, side * 7 * tile);
    wrf(scenery + ROUND_ADJ, -3 * tile);  // (moved round 4 tiles from the middle: the difference of the two)
}

// Once a frame (runtime/hle/cheats.c): adapter is Globals.spWorldTransManager's UnityCWorldTransManagerAdapter, or 0
void wide_loading_screen(Cpu *c, uint64_t adapter) {
    uint64_t scenery = adapter && wider() > 1.001f ? rd64(adapter + ADAPTER_SCENERY) : 0;
    if (scenery) scenery_spread(c, scenery);
}

// The plain fills that cover the whole 16:9 menu area, like the shade behind the world map's level menu: the menus stay
// in the middle of a wider picture, and a shade that ends there shows two edges down the screen. The renderer draws
// menus through a 16:9 viewport; it asks wide_picture_fill about each rectangle, and a square one that covers the menu
// area gets the whole picture instead (vulkan/exec.c). The game's own fade is one (Main/CameraFilters/Fade, 4092: the
// start screen's black, the clouds' white), and any other Image at least as large as the menu area (no sprite or a
// black one, four corners) is made one with its mesh (VertexHelper.m_Positions, a List<Vector3>). The renderer sees it
// at its menu's scale (the pause menu's Options: 0.68).
static const float FADE = 4092;

static void image_populate(Cpu *c) {
    enum { COLOR = 0x28, SPRITE = 0xd8 };  // m_Color, m_Sprite (both versions)
    uint64_t image = c->x[0], vh = c->x[1];
    bool plain = !rd64(image + SPRITE) ||
                 (rdf(image + COLOR) < 0.01f && rdf(image + COLOR + 4) < 0.01f && rdf(image + COLOR + 8) < 0.01f);
    dispatch_lookup(GA(IMAGE_POPULATE_MESH))(c);
    uint64_t list = wider() > 1.001f && plain && vh ? rd64(vh + 0x10) : 0, items = list ? rd64(list + 0x10) : 0;
    if (!items || *(volatile int *)(uintptr_t)(list + 0x18) != 4) return;
    float x0 = rdf(items + 0x20), x1 = x0, y0 = rdf(items + 0x24), y1 = y0;
    for (int i = 1; i < 4; i++) {
        float x = rdf(items + 0x20 + 12 * i), y = rdf(items + 0x24 + 12 * i);
        x0 = fminf(x0, x), x1 = fmaxf(x1, x), y0 = fminf(y0, y), y1 = fmaxf(y1, y);
    }
    if (x1 - x0 < 1900 || y1 - y0 < 1060) return;
    float at[2] = {(x0 + x1) / 2, (y0 + y1) / 2};
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 2; k++) {
            uint64_t p = items + 0x20 + 12 * i + 4 * k;
            wrf(p, at[k] + copysignf(FADE / 2, rdf(p) - at[k]));
        }
}

// The spiral that closes the picture when a life is lost, and the one that opens it again (DeathTikiTransition/IntroSwirl
// and OutroSwirl, RawImages of 2600 x 2000): wide enough for 21:9, not for 32:9. A wider picture gets them larger in the
// same shape. No other raw picture is larger than the menu area (the DK tie's is the area itself).
static void raw_image_populate(Cpu *c) {
    uint64_t vh = c->x[1];
    dispatch_lookup(GA(RAW_IMAGE_POPULATE_MESH))(c);
    float seen = 1920 * wider() * 1.01f;
    uint64_t list = seen > 2600 && vh ? rd64(vh + 0x10) : 0, items = list ? rd64(list + 0x10) : 0;
    if (!items || *(volatile int *)(uintptr_t)(list + 0x18) != 4) return;
    float w = fabsf(rdf(items + 0x20 + 24) - rdf(items + 0x20)), h = fabsf(rdf(items + 0x24 + 24) - rdf(items + 0x24));
    if (w < 2500 || h < 1900 || w >= seen) return;
    for (int i = 0; i < 4; i++)
        for (int k = 0; k < 2; k++) wrf(items + 0x20 + 12 * i + 4 * k, rdf(items + 0x20 + 12 * i + 4 * k) * seen / w);
}

// Whether count indices (isz bytes each) are such fills and nothing else (Unity draws ones that follow each other
// together: the game's own fade with the Options menu's): verts is the first vertex's position, stride bytes apart
bool wide_picture_fill(const uint8_t *verts, uint32_t stride, uint64_t size, const void *idx, int count, int isz, int32_t base) {
    if (wider() <= 1.001f || !verts || !idx || stride < 12 || count < 6 || count % 6) return false;
    for (int quad = 0; quad < count; quad += 6) {
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        for (int i = quad; i < quad + 6; i++) {
            int64_t n = (isz == 2 ? ((const uint16_t *)idx)[i] : (int64_t)((const uint32_t *)idx)[i]) + base;
            if (n < 0 || (uint64_t)n * stride + 12 > size) return false;
            float p[2];
            memcpy(p, verts + (uint64_t)n * stride, sizeof p);
            x0 = fminf(x0, p[0]), x1 = fmaxf(x1, p[0]), y0 = fminf(y0, p[1]), y1 = fmaxf(y1, p[1]);
        }
        if (x1 - x0 < 1900 || fabsf((x1 - x0) - (y1 - y0)) >= 1) return false;
    }
    return true;
}

// A creature appears outside the picture as it comes near its edge, which is the wide picture's edge now
// (tools/patches_dkcr.py, SPHERE_TESTER_SITES). One that starts a level between that edge and a 16:9 picture's never
// gets there from outside and would stay away: as long as it hasn't been there, it goes by the 16:9 edge, as it did.
// Called where Creature.UpdateDespawn (x19) has its distance outside the picture at sp + 12.
void wide_creature_appear(Cpu *c) {
    enum { MUST_LEAVE_FIRST = 0xe7, HALF_WIDTH = 0x10, WIDTH_FACTOR = 0x20 };  // (both versions)
    extern uint64_t cheats_globals(void);  // cheats.c
    uint64_t creature = c->x[19], out = c->sp + 12;
    if (wider() <= 1.001f || rdf(out) > 0 || *(volatile uint8_t *)(uintptr_t)(creature + MUST_LEAVE_FIRST)) return;
    uint64_t statics = cheats_globals(), tester = statics ? rd64(statics + GA(GLOBALS_SPHERE_TESTER)) : 0;
    if (!tester) return;
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    float wide = rdf(tester + HALF_WIDTH), factor = rdf(tester + WIDTH_FACTOR), half = wide / wider(), distance[2] = {0};
    wrf(tester + HALF_WIDTH, half);
    wrf(tester + WIDTH_FACTOR, sqrtf(1 + half * half));
    c->x[0] = creature, c->x[1] = (uint64_t)(uintptr_t)&distance[0], c->x[2] = (uint64_t)(uintptr_t)&distance[1];
    guest_call(c, GA(CREATURE_SCREEN_DISTANCES));
    wrf(tester + HALF_WIDTH, wide);
    wrf(tester + WIDTH_FACTOR, factor);
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
    wrf(out, distance[0]);
}

// The world map's sea (sharedassets3.assets, the mesh waterColor1): a sheet round the island whose outermost 20 points,
// about 2350 from its middle, end inside a 32:9 picture of the whole island, black past them. They are moved further out
// as the game reads them, just short of the sky's dome (4084). The water's texture runs evenly over the sheet, so its
// coordinates go on by the same slope and everything inside the old edge stays as it was. points: the mesh's
// SEA_POINT_COUNT vertices (position, normal, texture coordinate).
void wide_sea(uint8_t *points) {
    static const float OUT = 1.5f, SLOPE[2] = {1.82561e-4f, 8.79225e-5f};  // (u by x and v by z; u by z, -v by x)
    int rim = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < SEA_POINT_COUNT; i++) {
            float *p = (float *)(void *)(points + SEA_POINT_SIZE * i), *uv = p + 6, r = hypotf(p[0], p[2]);
            if (!(r > 2200 && r < 2450 && fabsf(p[1] - 9.1f) < 0.1f)) continue;
            if (!pass) { rim++; continue; }
            if (rim != 20) return;  // (a mod's own map)
            float dx = p[0] * (OUT - 1), dz = p[2] * (OUT - 1);
            p[0] += dx, p[2] += dz;
            uv[0] += SLOPE[0] * dx + SLOPE[1] * dz, uv[1] += SLOPE[0] * dz - SLOPE[1] * dx;
        }
}

// A level's backdrops (the sky, the far trees and hills): large flat pictures that end a little past the sides of a 16:9
// picture, with black beyond (Jungle Hijinxs' sky: 32:9 sees 270 past its end at the hut). Each that a wider picture
// sees the end of is continued by a copy at both ends. The copies are children of the backdrop, so they move
// with it, and are shown whenever it is. One that doesn't fill a 16:9 picture's width is a thing in the level, not a
// backdrop, and one whose end a 16:9 picture sees too ends there on purpose.
// The camera: the directions right, up and forward and its place, and the tangent of half the picture's width
typedef struct { float right[3], up[3], forward[3], x, y, z, wide; } View;
static View view;
static struct { uint64_t model, items, renderers[64], floors[16]; int count, floor_count; } still;  // the current level's static model
RT_ON_RESET(backdrops_reset) { view.wide = 0, still.model = still.count = still.floor_count = 0; }

static uint64_t call(Cpu *c, uint64_t fn, uint64_t self, uint64_t a, uint64_t b) {
    c->x[0] = self, c->x[1] = a, c->x[2] = b, c->x[3] = 0;
    guest_call(c, fn);
    return c->x[0];
}

static bool alive(uint64_t object) { return object && rd64(object + 0x10); }  // (UnityEngine.Object m_CachedPtr)

typedef struct { float at[3], half[3]; } Bounds;
static Bounds bounds_of(Cpu *c, uint64_t renderer) {
    Bounds b = {0};
    c->x[8] = (uint64_t)(uintptr_t)&b;
    call(c, GA(RENDERER_GET_BOUNDS), renderer, 0, 0);
    return b;
}

static bool flat(const Bounds *b, float steep) { return b->half[2] > 50 && b->half[1] < steep * b->half[2]; }

// Whether a picture whose half width has the tangent wide sees a backdrop's left (side -1) or right (1) end, anywhere
// from from to to of its depth (0: nearest, 1: farthest). An opening shot can look sideways (Wonky Waterway's).
static bool end_seen(const Bounds *b, int side, float wide, float from, float to) {
    float x = b->at[0] + (float)side * b->half[0] - view.x, y = b->at[1] - view.y;
    for (int i = 0; i <= 8; i++) {
        float z = b->at[2] + b->half[2] * (2 * (from + (to - from) * (float)i / 8) - 1) - view.z;
        float ahead = x * view.forward[0] + y * view.forward[1] + z * view.forward[2];
        if (ahead > 1 && fabsf(x * view.right[0] + y * view.right[1] + z * view.right[2]) < wide * ahead) return true;
    }
    return false;
}

// Continues a backdrop past its left (side -1) or right (1) end by a copy that is mirrored about that end. The clouds of a
// far sky are drawn out sideways in the copy: just mirrored, a cloud at the end was the same on both sides (Wonky
// Waterway's start). The ends of one that leans away from the camera aren't upright (Sunset Shore's sky: 12 of its 4206),
// which left a line of black between the two: its copy starts that much before the end.
// Many skies have their picture on them a whole number of times from end to end: a copy of one of those is moved, not
// mirrored, and its clouds go on where the original's stop. The level files' skies of that kind are known by their sizes
// (all their pieces have the same names). SHIFTED is such a copy's scale, which no child of the game's own has.
#define SHIFTED 1.001f

static bool picture_repeats(const Bounds *b) {
    static const float SKIES[][2] = {  // (width, height; the same in 1.0.0 and 1.1.0)
        {2058.2f, 514.6f}, {2058.2f, 625.1f}, {4116.4f, 1667.6f}, {4193.2f, 1698.8f}, {4193.2f, 1848.6f},
        {4193.2f, 1983.8f}, {4193.2f, 2056.0f}, {4193.2f, 2353.4f}, {4205.7f, 1805.4f}, {4688.3f, 1937.9f},
        {5507.6f, 2732.6f}, {6541.6f, 3207.4f},
    };
    for (unsigned i = 0; i < sizeof SKIES / sizeof *SKIES; i++)
        if (fabsf(2 * b->half[0] - SKIES[i][0]) < 1 && fabsf(2 * b->half[1] - SKIES[i][1]) < 1) return true;
    return false;
}

static float copy_scale(const Bounds *b) {
    if (flat(b, 0.05f) || b->at[2] - b->half[2] - view.z <= 1000) return -1;
    return picture_repeats(b) ? SHIFTED : -1.5f;
}

static float copy_place(const Bounds *b, float middle, int side, float scale) {
    float end = b->half[0] * (b->half[2] > 0.05f * b->half[0] ? 0.993f : 0.9995f);
    if (scale == SHIFTED) return middle + (float)side * 2 * end;
    end = b->at[0] + (float)side * end;
    return end - scale * (end - middle);
}

static uint64_t backdrop_copy(Cpu *c, uint64_t object) {
    uint64_t copy = call(c, GA(OBJECT_INSTANTIATE), object, 0, 0);
    if (!alive(copy)) return 0;
    // (a copy has its original's children: the copies made before it aren't wanted twice)
    uint64_t t = call(c, GA(GAME_OBJECT_GET_TRANSFORM), copy, 0, 0);
    int children = (int)call(c, GA(TRANSFORM_CHILD_COUNT), t, 0, 0);
    for (int i = 0; i < children; i++) {
        uint64_t child = call(c, GA(TRANSFORM_GET_CHILD), t, (uint64_t)i, 0);
        call(c, GA(GAME_OBJECT_SET_ACTIVE), call(c, GA(COMPONENT_GET_GAME_OBJECT), child, 0, 0), 0, 0);
    }
    return copy;
}

static void backdrop_put(Cpu *c, uint64_t copy, uint64_t transform, const Bounds *b, int side, float across) {
    static const float NO_TURN[4] = {0, 0, 0, 1};
    float middle[3], scale[3] = {across, 1, 1};
    if (!copy) return;
    get3(c, GA(TRANSFORM_GET_POSITION), transform, middle);
    middle[0] = copy_place(b, middle[0], side, across);
    uint64_t t = call(c, GA(GAME_OBJECT_GET_TRANSFORM), copy, 0, 0);
    call(c, GA(TRANSFORM_SET_PARENT), t, transform, 0);
    // (a copy keeps the turn its original has in its own parent: here that is the original's already)
    for (int k = 0; k < 4; k++) c->v[k] = 0, memcpy(&c->v[k], &NO_TURN[k], 4);
    call(c, GA(TRANSFORM_SET_LOCAL_ROTATION), t, 0, 0);
    set3(c, GA(TRANSFORM_SET_LOCAL_SCALE), t, scale);
    set3(c, GA(TRANSFORM_SET_POSITION), t, middle);
}

// A level can swap its scenery's materials after it is loaded (dk3ds.MaterialArray.Set; Peaceful Pier's sky was grey past
// its ends): a copy takes its original's whenever the two are not the same.
static void same_materials(Cpu *c, uint64_t renderer, uint64_t copy) {
    uint64_t type = call(c, GA(OBJECT_GET_TYPE), renderer, 0, 0);
    uint64_t r = call(c, GA(GAME_OBJECT_GET_COMPONENT), copy, type, 0);
    if (!alive(r)) return;
    if (call(c, GA(RENDERER_GET_MATERIAL), r, 0, 0) == call(c, GA(RENDERER_GET_MATERIAL), renderer, 0, 0)) return;
    call(c, GA(RENDERER_SET_MATERIALS), r, call(c, GA(RENDERER_GET_MATERIALS), renderer, 0, 0), 0);
}

// The sea is clear, and the dark floor under it is a fixed piece of the level, which can't be copied: without one the bright
// sky shone through the sea's copy. Another copy of the sea, tilted down as the floor is and made of the floor's material,
// goes under it.
static void sea_floor(Cpu *c, uint64_t object, uint64_t transform, const Bounds *b, int side) {
    for (int i = 0; i < still.floor_count; i++) {
        uint64_t floor = still.floors[i];
        if (!alive(floor)) continue;
        Bounds f = bounds_of(c, floor);
        float ends = f.at[0] + (float)side * f.half[0] - b->at[0] - (float)side * b->half[0];
        float top = f.at[1] + f.half[1] - b->at[1] - b->half[1], back = f.at[2] + f.half[2] - b->at[2] - b->half[2];
        if (fabsf(ends) > 60 || fabsf(top) > 5 || fabsf(back) > 30 || b->half[1] < 0.1f) continue;
        uint64_t copy = backdrop_copy(c, object);
        if (!copy) return;
        backdrop_put(c, copy, transform, b, side, -1);
        uint64_t t = call(c, GA(GAME_OBJECT_GET_TRANSFORM), copy, 0, 0);
        float at[3], scale[3] = {-1, (f.half[1] / f.half[2]) / (b->half[1] / b->half[2]), 1};
        get3(c, GA(TRANSFORM_GET_POSITION), t, at);
        at[1] = b->at[1] + b->half[1] + top - scale[1] * (b->at[1] + b->half[1] - at[1]) - 0.1f;
        set3(c, GA(TRANSFORM_SET_LOCAL_SCALE), t, scale);
        set3(c, GA(TRANSFORM_SET_POSITION), t, at);
        same_materials(c, floor, copy);
        LOG("[wide] ... and the floor under it (%.0f x %.0f)\n", 2 * f.half[0], 2 * f.half[2]);
        return;
    }
}

// A sea lies flat from the camera to the horizon, and the land hides one of its ends (Wonky Waterway's): each end that a
// wider picture sees and a 16:9 one doesn't is continued by itself, when it comes into view.
static void sea(Cpu *c, uint64_t renderer, uint64_t transform, int children, const Bounds *b) {
    float middle[3], narrow = view.wide / wider();
    get3(c, GA(TRANSFORM_GET_POSITION), transform, middle);
    for (int side = -1; side <= 1; side += 2) {
        if (!end_seen(b, side, view.wide, 0, 1) || end_seen(b, side, narrow, 0, 1)) continue;
        bool made = false;
        for (int i = 0; i < children && !made; i++) {
            float at[3];
            get3(c, GA(TRANSFORM_GET_POSITION), call(c, GA(TRANSFORM_GET_CHILD), transform, (uint64_t)i, 0), at);
            made = fabsf(at[0] - copy_place(b, middle[0], side, -1)) < 1;
        }
        if (made || (call(c, GA(RENDERER_IN_STATIC_BATCH), renderer, 0, 0) & 1)) continue;
        // (the level's fixed pieces, and so the floors, are looked through at the end of its first frame)
        static uint64_t seen[64];
        uint64_t *was = &seen[(renderer >> 4 ^ renderer >> 12) % 64];
        if (*was != renderer) { *was = renderer; return; }
        uint64_t object = call(c, GA(COMPONENT_GET_GAME_OBJECT), renderer, 0, 0);
        backdrop_put(c, backdrop_copy(c, object), transform, b, side, -1);
        sea_floor(c, object, transform, b, side);
        LOG("[wide] a sea %.0f x %.0f continued past its %s end\n", 2 * b->half[0], 2 * b->half[2], side < 0 ? "left" : "right");
        return;
    }
}

static void backdrop(Cpu *c, uint64_t renderer) {
    if (!alive(renderer)) return;
    uint64_t transform = call(c, GA(COMPONENT_GET_TRANSFORM), renderer, 0, 0);
    int children = (int)call(c, GA(TRANSFORM_CHILD_COUNT), transform, 0, 0);
    bool shown = call(c, GA(RENDERER_GET_ENABLED), renderer, 0, 0) & 1;
    if (children >= 1 && children <= 4) {
        for (uint64_t i = 0; i < (uint64_t)children; i++) {
            float scale[3];
            uint64_t t = call(c, GA(TRANSFORM_GET_CHILD), transform, i, 0);
            get3(c, GA(TRANSFORM_GET_LOCAL_SCALE), t, scale);
            if (scale[0] != -1 && scale[0] != -1.5f && scale[0] != SHIFTED) return;
            uint64_t object = call(c, GA(COMPONENT_GET_GAME_OBJECT), t, 0, 0);
            call(c, GA(GAME_OBJECT_SET_ACTIVE), object, shown, 0);
            if (shown && scale[1] == 1) same_materials(c, renderer, object);  // (a sea's floor has its own)
        }
    }
    if (children > 3 || !shown) return;
    Bounds b = bounds_of(c, renderer);
    float near = b.at[2] - b.half[2] - view.z, far = b.at[2] + b.half[2] - view.z, narrow = view.wide / wider();
    if (flat(&b, 0.05f)) { sea(c, renderer, transform, children, &b); return; }
    if (children || near < 200 || 2 * b.half[0] < 2 * narrow * near) return;
    if (!end_seen(&b, -1, view.wide, 0, 1) && !end_seen(&b, 1, view.wide, 0, 1)) return;
    if (end_seen(&b, -1, narrow, 0, 0) || end_seen(&b, 1, narrow, 0, 0)) return;
    if (call(c, GA(RENDERER_IN_STATIC_BATCH), renderer, 0, 0) & 1) return;
    uint64_t object = call(c, GA(COMPONENT_GET_GAME_OBJECT), renderer, 0, 0);
    // (both made before either is its child: a copy has its original's children)
    uint64_t copies[2];
    float across = copy_scale(&b);
    for (int i = 0; i < 2; i++) copies[i] = backdrop_copy(c, object);
    for (int i = 0; i < 2; i++) backdrop_put(c, copies[i], transform, &b, i ? 1 : -1, across);
    LOG("[wide] a backdrop %.0f x %.0f, %.0f to %.0f away, continued past its ends%s\n", 2 * b.half[0], 2 * b.half[1], near, far, across == SHIFTED ? ", its picture repeated" : "");
}

// Whether one of a model's renderers is large enough for a backdrop: asked once for each model (a level has hundreds)
static bool model_large(Cpu *c, uint64_t model, uint64_t list) {
    static struct { uint64_t model, object; bool large; } known[4096];
    unsigned slot = (unsigned)((model >> 4) ^ (model >> 16)) % 4096;
    uint64_t object = rd64(model + 0x10), result = c->x[0];
    if (known[slot].model == model && known[slot].object == object) return known[slot].large;
    bool large = false;
    int n = *(volatile int *)(uintptr_t)(list + 0x18);
    for (int i = 0; i < n && i < 16 && !large; i++) {
        uint64_t r = rd64(list + 0x20 + 8 * (uint64_t)i);
        large = alive(r) && bounds_of(c, r).half[0] > 150;
    }
    known[slot].model = model, known[slot].object = object, known[slot].large = large;
    c->x[0] = result;
    return large;
}

// After a model's or an animated model's PreDraw (x0 the component, x1 the sphere tester, x2 the camera's transform)
static void component_pre_draw(Cpu *c, uint64_t fn, uint32_t model_field) {
    uint64_t self = c->x[0], tester = c->x[1], camera = c->x[2];
    dispatch_lookup(fn)(c);
    if (wider() <= 1.001f) return;
    memcpy(&view, (const void *)(uintptr_t)camera, offsetof(View, wide));
    view.wide = rdf(tester + 0x10);
    uint64_t model = rd64(self + model_field), list = alive(model) ? rd64(model + 0x68) : 0;  // (m_Renderers)
    if (!list || !model_large(c, model, list)) return;
    uint64_t result = c->x[0];
    int n = *(volatile int *)(uintptr_t)(list + 0x18);
    for (int i = 0; i < n && i < 16; i++) backdrop(c, rd64(list + 0x20 + 8 * (uint64_t)i));
    c->x[0] = result;
}
static void model_pre_draw(Cpu *c) { component_pre_draw(c, GA(MODEL_PRE_DRAW), 0x58); }
static void animation_pre_draw(Cpu *c) { component_pre_draw(c, GA(ANIMATION_PRE_DRAW), 0x60); }

// Some levels have theirs in the static model (mrStaticModel.m_Renderers, every fixed piece of the level): looked
// through once a level
static void drawables_pre_draw(Cpu *c) {
    uint64_t self = c->x[0];
    dispatch_lookup(GA(DRAWABLES_PRE_DRAW))(c);
    if (wider() <= 1.001f || !view.wide) return;
    uint64_t model = rd64(self + 0x20), items = alive(model) ? rd64(model + 0x20) : 0;
    if (!items) { still.model = 0; return; }
    if (still.model != model || still.items != items || (still.count && !alive(still.renderers[0]))) {
        still.model = model, still.items = items, still.count = still.floor_count = 0;
        int n = *(volatile int *)(uintptr_t)(items + 0x18);
        for (int i = 0; i < n && still.count < 64; i++) {
            uint64_t r = rd64(items + 0x20 + 8 * (uint64_t)i);
            if (!alive(r)) continue;
            Bounds b = bounds_of(c, r);
            if (b.half[0] > 150 && flat(&b, 0.1f) && still.floor_count < 16) still.floors[still.floor_count++] = r;
            if (b.half[0] > 150 && b.at[2] - b.half[2] > 150) still.renderers[still.count++] = r;
        }
    }
    for (int i = 0; i < still.count; i++) backdrop(c, still.renderers[i]);
}

void wide_picture_init(void) {
    hle_override(GA(MODEL_PRE_DRAW), model_pre_draw, "dk3ds.ModelComponent.PreDraw");
    hle_override(GA(ANIMATION_PRE_DRAW), animation_pre_draw, "dk3ds.AnimationComponent.PreDraw");
    hle_override(GA(DRAWABLES_PRE_DRAW), drawables_pre_draw, "dk3ds.DrawableSystem.ISPD_PreDraw");
    hle_override(GA(RAW_IMAGE_POPULATE_MESH), raw_image_populate, "UnityEngine.UI.RawImage.OnPopulateMesh");
    hle_override(GA(IMAGE_POPULATE_MESH), image_populate, "UnityEngine.UI.Image.OnPopulateMesh");
}
