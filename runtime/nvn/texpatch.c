// The game's own button prompts in the controller's style: edits made to its button sheets as they are uploaded.
// The labelling is LAS Recomp's (its texpatch.c, taken out with Link's Awakening's features): a known glyph keeps the
// game's button shape and shading, only its label is redrawn (Xbox letters with a system font, PlayStation symbols as
// simple geometry), and changed 4x4 blocks are re-encoded to the texture's own format.
//
// DKCR draws its prompts from two sheets (stored bottom row first, as Unity uploads textures): the controls sheet
// (white buttons with a black ring: the menus' text, "PRESS L + R" on the title screen, the controls pages) and the
// in-level sheet (grey buttons, the prompts drawn in levels). 1.1.0 has them as ASTC 4x4 (1008x1680, 1536x1536), 1.0.0
// at half the size as BC3 (504x840, 768x768). Each comes twice: blinking prompts (the "X / Y" star of the cutscenes'
// skip) alternate between the controls sheet and a pressed-look copy of it, and 1.0.0 has a second level sheet with
// the star. They are recognised by size, format and the hash of their data (k_sheets), so nothing of the game's is
// read here.
// Each glyph's face is found by look inside its box: the largest light area not touching the box's edge, and the dark
// pixels it encloses are the label.
//
// Labels follow the controller bindings (runtime/hle/bindings.c; by position unless remapped): each Switch button's
// glyph names the controller button now driving it. Defaults: Switch A (east) = Xbox B / circle, B (south) = Xbox A /
// cross, X (north) = Y / triangle, Y (west) = X / square; L / R = LB / RB, L1 / R1; ZL / ZR = LT / RT, L2 / R2;
// Plus / Minus = Menu / View, Options / Create. Stick, d-pad and SL / SR glyphs stay.
// Xbox 360, PlayStation 4 and PlayStation 3 are those controllers' looks: the face buttons in their colours (the 360's
// coloured buttons with white letters, the PlayStation pads' black buttons with coloured symbols), Start / Back as
// arrows on the 360, Start / Select as a triangle and a bar on the PS3.
#include "texpatch.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../input_bind.h"
#include "../paths.h"
#include "../platform.h"
#include "../rt.h"
#include "../settings.h"
#include "astc.h"
#include "bc.h"
#include "tegra.h"

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "../../third_party/imgui/imstb_truetype.h"

enum { R_A = 1, R_B, R_X, R_Y, R_L, R_R, R_ZL, R_ZR, R_PLUS, R_MINUS };
enum { STYLE_NINTENDO, STYLE_XBOX, STYLE_PS, STYLE_X360, STYLE_PS4, STYLE_PS3 };
static bool is_xbox(int style) { return style == STYLE_XBOX || style == STYLE_X360; }
static bool is_ps(int style) { return style == STYLE_PS || style == STYLE_PS4 || style == STYLE_PS3; }
// labels: R_A..R_MINUS = the button that role is on by default; or these
enum { L_LS = 32, L_RS, L_DUP, L_DDOWN, L_DLEFT, L_DRIGHT, L_OTHER };

// A glyph: its face's box in the stored image (x0, y0 inclusive, x1, y1 exclusive; row 0 = the picture's bottom)
typedef struct { uint16_t x0, y0, x1, y1; uint8_t role; } Glyph;
typedef struct {
    const char *name;
    uint16_t w, h, format;  // (0x87: ASTC 4x4 sRGB, 0x48: BC3 sRGB)
    uint64_t hash;          // FNV-1a of level 0's stored bytes
    const Glyph *glyphs;    // (div: 2 for a half-size copy of a sheet's layout)
    int nglyphs, div;
} Sheet;

static const Glyph k_controls[] = {
    {43, 1554, 122, 1634, R_X},   {212, 1554, 292, 1634, R_Y},  {381, 1554, 460, 1634, R_B},  {551, 1554, 630, 1634, R_A},
    {40, 1386, 122, 1469, R_ZL},  {210, 1386, 292, 1469, R_ZR}, {376, 1392, 460, 1463, R_L},  {546, 1392, 630, 1463, R_R},
    {717, 1220, 796, 1300, R_PLUS}, {717, 884, 796, 964, R_MINUS},
};
static const Glyph k_level[] = {
    {84, 1362, 170, 1448, R_X},   {340, 1362, 426, 1448, R_Y},  {596, 1362, 682, 1448, R_B},  {854, 1362, 940, 1448, R_A},
    {82, 1102, 170, 1188, R_ZL},  {340, 1102, 428, 1188, R_ZR}, {597, 1109, 683, 1183, R_L},  {855, 1109, 940, 1183, R_R},
    {1070, 286, 1156, 372, R_X},  {1212, 286, 1298, 372, R_Y},  // (the "X / Y" star)
};
static const Glyph k_level_v100[] = {  // (1.0.0's: the same grid at half the size, a Plus button in place of the star)
    {42, 681, 85, 724, R_X},     {170, 681, 214, 724, R_Y},   {299, 681, 342, 724, R_B},   {427, 681, 471, 724, R_A},
    {41, 551, 86, 595, R_ZL},    {171, 551, 215, 595, R_ZR},  {298, 554, 343, 592, R_L},   {427, 554, 472, 593, R_R},
    {41, 295, 85, 338, R_PLUS},
};
#define GLYPHS(g) g, (int)(sizeof g / sizeof *g)
static const Sheet k_sheets[] = {
    {"controls sheet", 1008, 1680, 0x87, 0x32503bf9fe4b6548ull, GLYPHS(k_controls), 1},  // 1.1.0
    {"pressed controls sheet", 1008, 1680, 0x87, 0xb428b9e64402170dull, GLYPHS(k_controls), 1},
    {"level sheet", 1536, 1536, 0x87, 0xb465798f9cdda410ull, GLYPHS(k_level), 1},
    {"controls sheet", 504, 840, 0x48, 0xf53e7271a685316cull, GLYPHS(k_controls), 2},  // 1.0.0
    {"pressed controls sheet", 504, 840, 0x48, 0x2e1efa159ed04b7bull, GLYPHS(k_controls), 2},
    {"level sheet", 768, 768, 0x48, 0xb9e34a7fb692d297ull, GLYPHS(k_level_v100), 1},
    {"level sheet", 768, 768, 0x48, 0x2eefb6ef4a25f351ull, GLYPHS(k_level), 2},  // (1.0.0's other one, with the star)
};
#define NSHEETS ((int)(sizeof k_sheets / sizeof *k_sheets))

// Blue KONG letters (Settings > Video): in Mirror Mode the levels' KONG letters, red tiles with yellow letters, get
// blue tiles, as Tropical Freeze's Hard Mode letters have. The four letters are one texture, the same in 1.0.0 and
// 1.1.0 (BC1, 10 levels; its hash as k_sheets', over level 0's blocks).
enum { ID_LETTERS = NSHEETS, LETTERS_W = 512, LETTERS_FORMAT = 0x46 };
static const uint64_t k_letters_hash = 0xc6a28cdba86452feull;
static volatile bool mirror_mode;
void texpatch_set_mirror(bool on) {
    if (on != mirror_mode) LOG("[texpatch] Mirror Mode %s\n", on ? "on" : "off");
    mirror_mode = on;
}
static bool letters_blue(void) { return g_settings.blue_letters && mirror_mode; }
// ... and the HUD atlas holding the small letter tiles (its hash as k_sheets'). Their boxes in 1.1.0's atlas, in the
// stored image (row 0 = the picture's bottom), K O N G; div 2: a half-size copy
typedef struct { uint16_t w, h, format; uint64_t hash; int div; } IconSheet;
static const IconSheet k_icons[] = {
    {2048, 2048, 0x87, 0xa0a9a2e7958c0d64ull, 1},  // 1.1.0
    {2048, 2048, 0x48, 0x9c398b83ce7ad5e2ull, 1},  // 1.0.0 (BC3, the same layout)
};
#define NICONS ((int)(sizeof k_icons / sizeof *k_icons))
static const uint16_t k_icon_boxes[4][4] = {
    {1665, 1283, 1810, 1416}, {1615, 1711, 1761, 1854}, {1668, 1419, 1811, 1561}, {1804, 0, 1947, 141},
};
enum { ID_ICONS = ID_LETTERS + 1 };
// Controller Selection's controller pictures: one atlas with each Switch controller, a copy per control scheme with the
// controls it uses lit (1.0.0's is BC3 with the same layout); the Details page's bigger pictures and their lines, in two
// atlases in 1.1.0 and one in 1.0.0 (hashes as k_sheets'; texpatch_pad_draw has where in them)
static const IconSheet k_pads[] = {
    {1024, 2048, 0x87, 0x2a7c3ad230fee7b7ull, 1},  // 1.1.0
    {1024, 2048, 0x48, 0x1b01b8dbf5ea8e77ull, 1},  // 1.0.0
    {1024, 2048, 0x87, 0xa677dd178531ecb3ull, 1},  // 1.1.0, the Details page's pictures
    {1024, 2048, 0x87, 0x5aa368d6414d8029ull, 1},  // 1.1.0, their lines
    {2048, 2048, 0x48, 0xeafd3d7c699c4c7dull, 1},  // 1.0.0, both
};
#define NPADS ((int)(sizeof k_pads / sizeof *k_pads))
enum { ID_PADS = ID_ICONS + NICONS };
// Super Kong look's silver heads (silver_heads): the sheets of the Kongs' heads, on a round background (player 2's head
// in levels, the level menu's character buttons) or plain (1.0.0's player 2 on the map); more plain ones are in the HUD
// atlas, k_icons. 1.1.0 copies the heads of its map sign and player 2's HUD in from buffers: k_copied_heads. In the
// stored images' pixels: a head's box (its disk's, for a head on one), and whether it's on a disk.
enum { KONG_DK, KONG_DIDDY, KONG_DIXIE };
typedef struct { uint8_t who; uint16_t x0, y0, x1, y1; bool disk; } Head;
static const Head k_heads_110[] = {  // (1024x256: DK, Dixie and Diddy, each on its disk)
    {KONG_DK, 12, 12, 244, 244, true}, {KONG_DIXIE, 272, 12, 504, 244, true}, {KONG_DIDDY, 532, 12, 764, 244, true},
};
static const Head k_menu_heads_110[] = {  // (the level menu's buttons: the red, pink and blue disks in their teal rings)
    {KONG_DK, 692, 27, 856, 191, true}, {KONG_DIXIE, 475, 27, 639, 191, true}, {KONG_DIDDY, 692, 232, 856, 396, true},
};
static const Head k_legacy_heads_110[] = {  // (1.1.0's copy of 1.0.0's HUD heads)
    {KONG_DIDDY, 25, 403, 205, 583, true}, {KONG_DIDDY, 750, 513, 930, 693, true}, {KONG_DK, 803, 271, 983, 451, true},
    {KONG_DK, 1167, 631, 1291, 755, false}, {KONG_DIDDY, 1434, 158, 1550, 282, false},
};
static const Head k_heads_100[] = {  // (1.0.0 has both in one sheet)
    {KONG_DK, 669, 12, 901, 244, true}, {KONG_DIDDY, 12, 144, 244, 376, true},
    {KONG_DK, 466, 416, 630, 580, true}, {KONG_DIDDY, 28, 636, 192, 800, true},
};
static const Head k_hud_heads_100[] = {  // (1.0.0's HUD heads: its disks where 1.1.0's copy has them, the plain ones not)
    {KONG_DIDDY, 25, 403, 205, 583, true}, {KONG_DIDDY, 750, 513, 930, 693, true}, {KONG_DK, 803, 271, 983, 451, true},
    {KONG_DK, 1145, 515, 1255, 635, false}, {KONG_DIDDY, 1228, 198, 1368, 342, false},
};
// The map's player 2 coin (BC1): its faces, both versions (1.1.0's Dixie ones are drawn like 1.1.0's heads; Cranky's
// stay, the look isn't his)
static const Head k_coin_dk_diddy[] = {{KONG_DIDDY, 92, 58, 444, 410, true}};
static const Head k_coin_dk[] = {{KONG_DK, 92, 58, 444, 410, true}};
static const Head k_coin_diddy[] = {{KONG_DIDDY, 92, 58, 444, 410, true}};
static const Head k_coin_dixie[] = {{KONG_DIXIE, 92, 58, 444, 410, true}};
static const Head k_icon_heads[] = {  // (the HUD atlas, both versions: Diddy, DK, and 1.1.0's Dixie)
    {KONG_DIDDY, 525, 1889, 637, 2009, false}, {KONG_DK, 987, 1849, 1091, 1967, false},
    {KONG_DIXIE, 1814, 404, 1926, 507, false},
};
// hue_split: the hue (degrees) below which a red is Diddy's cap rather than fur (1.0.0's drawings are darker and redder)
typedef struct { IconSheet s; float hue_split; const Head *heads; int n; } HeadSheet;
#define HEADS(a) a, (int)(sizeof a / sizeof *a)
static const HeadSheet k_head_sheets[] = {
    {{1024, 256, 0x87, 0x4772c3ff8b867ab7ull, 1}, 11, HEADS(k_heads_110)},
    {{1024, 1024, 0x87, 0xd13210268bfb98d0ull, 1}, 11, HEADS(k_menu_heads_110)},
    {{2048, 1024, 0x87, 0x4b05002f2ad68184ull, 1}, 11, HEADS(k_legacy_heads_110)},
    {{1024, 1024, 0x48, 0xecc75e5f5d898670ull, 1}, 4.5f, HEADS(k_heads_100)},
    {{2048, 1024, 0x48, 0x1337b6b95a8a5f20ull, 1}, 4.5f, HEADS(k_hud_heads_100)},
    {{512, 512, 0x46, 0x183690c033bff405ull, 1}, 4.5f, HEADS(k_coin_dk_diddy)},
    {{512, 512, 0x46, 0x5b84c0f4875e695aull, 1}, 4.5f, HEADS(k_coin_dk)},
    {{512, 512, 0x46, 0xc66f5283ada82d8aull, 1}, 4.5f, HEADS(k_coin_diddy)},
    {{512, 512, 0x46, 0x6673e29d945e1863ull, 1}, 11, HEADS(k_coin_dixie)},
    {{512, 512, 0x46, 0x8166c4505ccf0c5bull, 1}, 11, HEADS(k_coin_dixie)},  // (Dixie and DK)
};
#define NHEADS ((int)(sizeof k_head_sheets / sizeof *k_head_sheets))
static const HeadSheet k_icon_head_sheets[] = {  // (as k_icons)
    {{2048, 2048, 0x87, 0, 1}, 11, HEADS(k_icon_heads)},
    {{2048, 2048, 0x48, 0, 1}, 4.5f, k_icon_heads, 2},
};
enum { ID_HEADS = ID_PADS + NPADS };
bool texpatch_is_pad_atlas(int id) { return id >= ID_PADS && id < ID_PADS + NPADS; }

static uint64_t fnv64(const uint8_t *p, uint64_t n) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint64_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static int identify(const NvnTexture *t) {
    if (!t->addr || t->depth > 1) return -1;
    if (t->width == LETTERS_W && t->height == LETTERS_W && t->format == LETTERS_FORMAT) {
        LevelLayout l0 = tegra_level(&t->layout, 0);
        if (fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, (uint64_t)l0.wb * l0.hb * 8) == k_letters_hash) return ID_LETTERS;
    }
    for (int i = 0; i < NICONS; i++)
        if (t->width == k_icons[i].w && t->height == k_icons[i].h && t->format == k_icons[i].format) {
            LevelLayout l0 = tegra_level(&t->layout, 0);
            if (fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, (uint64_t)l0.wb * l0.hb * 16) == k_icons[i].hash) return ID_ICONS + i;
        }
    for (int i = 0; i < NPADS; i++)
        if (t->width == k_pads[i].w && t->height == k_pads[i].h && t->format == k_pads[i].format) {
            LevelLayout l0 = tegra_level(&t->layout, 0);
            if (fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, (uint64_t)l0.wb * l0.hb * 16) == k_pads[i].hash) return ID_PADS + i;
        }
    for (int i = 0; i < NHEADS; i++) {
        const IconSheet *s = &k_head_sheets[i].s;
        if (t->width == s->w && t->height == s->h && t->format == s->format) {
            LevelLayout l0 = tegra_level(&t->layout, 0);
            uint64_t bpb = s->format == 0x46 ? 8 : 16;  // (BC1: 8 bytes a block)
            if (fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, (uint64_t)l0.wb * l0.hb * bpb) == s->hash) return ID_HEADS + i;
        }
    }
    for (int i = 0; i < NSHEETS; i++) {
        const Sheet *s = &k_sheets[i];
        if (t->width != s->w || t->height != s->h || t->format != s->format) continue;
        LevelLayout l0 = tegra_level(&t->layout, 0);
        uint64_t n = (uint64_t)l0.wb * l0.hb * 16;  // (level 0's blocks, stored)
        uint64_t h = fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, n);
        bool known = s->hash == h;
        static int nlog;
        if (nlog++ < 32) LOG("[texpatch] %s candidate (%ux%u, %u levels) hash %016llx: %s\n", s->name, t->width, t->height,
                             t->levels, (unsigned long long)h, known ? "known" : "not known");
        if (known || getenv("LARECOMP_TEXPATCH_ANY")) return i;
    }
    return -1;
}

uint64_t texpatch_level0_hash(const NvnTexture *t) {  // (identify's hash: for LARECOMP_TEX_DUMP's file names)
    LevelLayout l0 = tegra_level(&t->layout, 0);
    uint32_t bpb = t->layout.fmt ? t->layout.fmt->bpb : 16;  // (16 for the block formats identify knows: the same hash)
    return fnv64((const uint8_t *)(uintptr_t)t->addr + l0.offset, (uint64_t)l0.wb * l0.hb * bpb);
}

int texpatch_marker(const NvnTexture *t) {
    int id = identify(t);
    return id >= 0 ? id + 1 : -1;
}

static int prompt_style(void) {
    // LARECOMP_PROMPTS=nintendo|xbox|xbox360|playstation|ps4|ps3: test override, until frame LARECOMP_PROMPTS_UNTIL (then
    // the setting)
    static int env = -2;
    static long until;
    if (env == -2) {
        const char *e = getenv("LARECOMP_PROMPTS");
        env = !e ? -1 : !strcmp(e, "xbox") ? PROMPTS_XBOX : !strcmp(e, "xbox360") ? PROMPTS_XBOX360 :
              !strcmp(e, "playstation") ? PROMPTS_PLAYSTATION : !strcmp(e, "ps4") ? PROMPTS_PS4 : !strcmp(e, "ps3") ? PROMPTS_PS3 :
              !strcmp(e, "nintendo") ? PROMPTS_NINTENDO : PROMPTS_AUTO;
        until = getenv("LARECOMP_PROMPTS_UNTIL") ? atol(getenv("LARECOMP_PROMPTS_UNTIL")) : -1;
    }
    extern uint64_t renderer_present_count(void);
    int p = env >= 0 && (until < 0 || (long)renderer_present_count() < until) ? env : g_settings.prompts;
    if (p == PROMPTS_XBOX) return STYLE_XBOX;
    if (p == PROMPTS_XBOX360) return STYLE_X360;
    if (p == PROMPTS_PLAYSTATION) return STYLE_PS;
    if (p == PROMPTS_PS4) return STYLE_PS4;
    if (p == PROMPTS_PS3) return STYLE_PS3;
    if (p == PROMPTS_NINTENDO) return STYLE_NINTENDO;
#if PLAT_TOUCH
    // (Auto: while the on-screen controls are up the player presses those - Switch letters - not the controller's)
    extern bool touch_visible(void);  // runtime/ui/mobile/touch_controls.mm
    if (touch_visible()) return STYLE_NINTENDO;
#endif
    extern int input_pad_family(void);  // runtime/hle/input.c: the controller SDL reports
    int f = input_pad_family();
    return f == 1 ? STYLE_XBOX : f == 2 ? STYLE_PS : STYLE_NINTENDO;
}

// The label a glyph of `role` gets: whichever button is bound to that Switch input now
static int prompt_label(int role) {
    static const int8_t slot[] = {[R_A] = BIND_A, [R_B] = BIND_B, [R_X] = BIND_X, [R_Y] = BIND_Y, [R_L] = BIND_L,
                                  [R_R] = BIND_R, [R_ZL] = BIND_ZL, [R_ZR] = BIND_ZR, [R_PLUS] = BIND_PLUS,
                                  [R_MINUS] = BIND_MINUS};
    if (role < R_A || role > R_MINUS) return role;
    switch (bind_prompt_host(slot[role])) {
    case 1 /* east */: return R_A;
    case 0 /* south */: return R_B;
    case 3 /* north */: return R_X;
    case 2 /* west */: return R_Y;
    case 9 /* left shoulder */: return R_L;
    case 10 /* right shoulder */: return R_R;
    case PADB_LTRIGGER: return R_ZL;
    case PADB_RTRIGGER: return R_ZR;
    case 6 /* start */: return R_PLUS;
    case 4 /* back */: return R_MINUS;
    case 7: return L_LS;
    case 8: return L_RS;
    case 11: return L_DUP;
    case 12: return L_DDOWN;
    case 13: return L_DLEFT;
    case 14: return L_DRIGHT;
    default: return L_OTHER;
    }
}

static uint32_t labels_hash(void) {
    uint32_t h = 0;
    for (int r = R_A; r <= R_MINUS; r++) h = h * 41 + (uint32_t)(prompt_label(r) - r + 64);
    return h;
}

// (a Nintendo-style glyph is only redrawn when its button was remapped)
static bool restyled(int role, int style) { return style != STYLE_NINTENDO || prompt_label(role) != role; }

uint32_t texpatch_generation(void) {  // (a rebind re-uploads the sheets, like a style change)
    return (1 + (uint32_t)prompt_style() + (labels_hash() << 3) + (letters_blue() ? 1u << 31 : 0)) ^
           (g_settings.cheat_super ? 1u << 30 : 0);
}

// ------------------------------------------------------------------ block encoders (BC3, ASTC 4x4)
static void bc4_encode(const uint8_t v[16], uint8_t *b) {
    int lo = 255, hi = 0;
    for (int i = 0; i < 16; i++) { if (v[i] < lo) lo = v[i]; if (v[i] > hi) hi = v[i]; }
    uint64_t bits = 0;
    if (hi == lo) { b[0] = b[1] = (uint8_t)hi; }
    else {
        int pal[8] = {hi, lo};
        for (int i = 1; i < 7; i++) pal[i + 1] = ((7 - i) * hi + i * lo + 3) / 7;
        b[0] = (uint8_t)hi; b[1] = (uint8_t)lo;
        for (int i = 0; i < 16; i++) {
            int best = 0, be = 1 << 30;
            for (int k = 0; k < 8; k++) { int e = abs(pal[k] - v[i]); if (e < be) { be = e; best = k; } }
            bits |= (uint64_t)best << (3 * i);
        }
    }
    for (int i = 0; i < 6; i++) b[2 + i] = (uint8_t)(bits >> (8 * i));
}

static void rgb565(uint16_t c, int o[3]) {
    int r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    o[0] = r << 3 | r >> 2; o[1] = g << 2 | g >> 4; o[2] = b << 3 | b >> 2;
}

static uint16_t to565(const uint8_t *p) { return (uint16_t)((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3); }

static void bc1_encode4(const uint8_t px[16][4], uint8_t *b) {  // (BC3's colour: always the 4-colour mode)
    int bi = 0, bj = 0, bd = -1;  // the two most distant colours of the block as endpoints
    for (int i = 0; i < 16; i++)
        for (int j = i + 1; j < 16; j++) {
            int d = 0;
            for (int k = 0; k < 3; k++) d += (px[i][k] - px[j][k]) * (px[i][k] - px[j][k]);
            if (d > bd) { bd = d; bi = i; bj = j; }
        }
    uint16_t c0 = to565(px[bi]), c1 = to565(px[bj]);
    if (c0 < c1) { uint16_t t = c0; c0 = c1; c1 = t; }
    int c[4][3];
    rgb565(c0, c[0]); rgb565(c1, c[1]);
    for (int k = 0; k < 3; k++) { c[2][k] = (2 * c[0][k] + c[1][k]) / 3; c[3][k] = (c[0][k] + 2 * c[1][k]) / 3; }
    uint32_t idx = 0;
    for (int i = 0; i < 16; i++) {
        int best = 0, be = 1 << 30;
        for (int s = 0; s < 4; s++) {
            int e = 0;
            for (int k = 0; k < 3; k++) e += (c[s][k] - px[i][k]) * (c[s][k] - px[i][k]);
            if (e < be) { be = e; best = s; }
        }
        idx |= (uint32_t)best << (2 * i);
    }
    b[0] = (uint8_t)c0; b[1] = (uint8_t)(c0 >> 8); b[2] = (uint8_t)c1; b[3] = (uint8_t)(c1 >> 8);
    for (int i = 0; i < 4; i++) b[4 + i] = (uint8_t)(idx >> (8 * i));
}

// One endpoint pair (the block's two most different texels), 2-bit weights (block mode 0x42: 11 + 2 + 4 + 64 endpoint
// + 32 weight bits). Only blocks we change are re-encoded.
static void put_bits(uint8_t *b, int at, int n, uint32_t v) {
    for (int i = 0; i < n; i++) if (v >> i & 1) b[(at + i) >> 3] |= (uint8_t)(1 << ((at + i) & 7));
}

static void astc_encode4(const uint8_t px[16][4], bool srgb, uint8_t *b) {
    int bi = 0, bj = 0, bd = -1;
    for (int i = 0; i < 16; i++)
        for (int j = i + 1; j < 16; j++) {
            int d = 0;
            for (int k = 0; k < 4; k++) d += (px[i][k] - px[j][k]) * (px[i][k] - px[j][k]);
            if (d > bd) { bd = d; bi = i; bj = j; }
        }
    const uint8_t *e0 = px[bi], *e1 = px[bj];
    if (e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2]) { const uint8_t *t = e0; e0 = e1; e1 = t; }  // (no blue contraction)
    memset(b, 0, 16);
    put_bits(b, 0, 11, 0x42);
    put_bits(b, 13, 4, 12);
    for (int k = 0; k < 4; k++) { put_bits(b, 17 + 16 * k, 8, e0[k]); put_bits(b, 25 + 16 * k, 8, e1[k]); }
    static const int wq[4] = {0, 21, 43, 64};
    for (int i = 0; i < 16; i++) {
        int best = 0, be = 1 << 30;
        for (int q = 0; q < 4; q++) {
            int e = 0;
            for (int k = 0; k < 4; k++) {
                int c0 = srgb && k < 3 ? (e0[k] << 8 | 0x80) : e0[k] * 257, c1 = srgb && k < 3 ? (e1[k] << 8 | 0x80) : e1[k] * 257;
                int v = ((c0 * (64 - wq[q]) + c1 * wq[q] + 32) >> 6) >> 8;
                e += (v - px[i][k]) * (v - px[i][k]);
            }
            if (e < be) { be = e; best = q; }
        }
        if (best & 1) b[(127 - 2 * i) >> 3] |= (uint8_t)(1 << ((127 - 2 * i) & 7));  // weights: bit-reversed from the top
        if (best & 2) b[(126 - 2 * i) >> 3] |= (uint8_t)(1 << ((126 - 2 * i) & 7));
    }
}

// ------------------------------------------------------------------ labels
static stbtt_fontinfo g_font;
static bool g_font_ok;
static uint8_t *g_font_data;

static void try_font(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_font_data = malloc((size_t)n);
    if (fread(g_font_data, 1, (size_t)n, f) == (size_t)n && stbtt_InitFont(&g_font, g_font_data, stbtt_GetFontOffsetForIndex(g_font_data, 0)))
        g_font_ok = true;
    else { free(g_font_data); g_font_data = NULL; }
    fclose(f);
}

static void load_font(void) {  // a bold system font for the letters (none of the game's fonts are needed)
    static const char *const paths[] = {
        "/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf", "/System/Library/Fonts/Supplemental/Arial Bold.ttf",
        "/Library/Fonts/Arial Bold.ttf", "C:/Windows/Fonts/arialbd.ttf", "C:/Windows/Fonts/segoeuib.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans-Bold.ttf",
    };
    for (unsigned i = 0; i < sizeof paths / sizeof *paths && !g_font_ok; i++) try_font(paths[i]);
    char own[1100];  // none of the system's: the bundled DejaVu Sans Bold (third_party/fonts/DejaVu, in every release)
    if (!g_font_ok && rt_resource("DejaVuSans-Bold.ttf", "third_party/fonts/DejaVu/DejaVuSans-Bold.ttf", own, sizeof own)) try_font(own);
    if (!g_font_ok) LOG("[texpatch] no system font for the button letters: Xbox letters stay Nintendo's\n");
}

#define CV 256  // label canvas (drawn large, then fitted into the glyph)

static float sat(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }
static float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    float t = sat((wx * vx + wy * vy) / (vx * vx + vy * vy + 1e-6f));
    float dx = wx - t * vx, dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy);
}

typedef struct { float ax, ay, bx, by; } Seg;

static void draw_segs(float *cv, const Seg *s, int n, float r) {  // round-capped strokes
    for (int y = 0; y < CV; y++)
        for (int x = 0; x < CV; x++) {
            float d = 1e9f;
            for (int i = 0; i < n; i++) { float e = seg_dist(x + 0.5f, y + 0.5f, s[i].ax, s[i].ay, s[i].bx, s[i].by); if (e < d) d = e; }
            float a = sat(r - d + 0.5f);
            if (a > cv[y * CV + x]) cv[y * CV + x] = a;
        }
}

static void draw_ring(float *cv, float cx, float cy, float rad, float th) {
    for (int y = 0; y < CV; y++)
        for (int x = 0; x < CV; x++) {
            float d = hypotf(x + 0.5f - cx, y + 0.5f - cy);
            float a = sat(th / 2 - fabsf(d - rad) + 0.5f);
            if (a > cv[y * CV + x]) cv[y * CV + x] = a;
        }
}

static void draw_rect(float *cv, float x0, float y0, float x1, float y1, float th) {
    Seg s[4] = {{x0, y0, x1, y0}, {x1, y0, x1, y1}, {x1, y1, x0, y1}, {x0, y1, x0, y0}};
    draw_segs(cv, s, 4, th / 2);
}

static void draw_tri(float *cv, float ax, float ay, float bx, float by, float cx, float cy) {  // filled
    const float p[3][2] = {{ax, ay}, {bx, by}, {cx, cy}};
    bool ccw = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax) > 0;
    for (int y = 0; y < CV; y++)
        for (int x = 0; x < CV; x++) {
            float d = 1e9f;  // (how far inside the nearest edge)
            for (int i = 0; i < 3; i++) {
                const float *a = p[i], *b = p[(i + 1) % 3];
                float ex = b[0] - a[0], ey = b[1] - a[1];
                float e = ((x + 0.5f - a[0]) * ey - (y + 0.5f - a[1]) * ex) / hypotf(ex, ey);
                if (ccw) e = -e;
                if (e < d) d = e;
            }
            float a = sat(d + 0.5f);
            if (a > cv[y * CV + x]) cv[y * CV + x] = a;
        }
}

static bool draw_text(float *cv, const char *text) {
    if (!g_font_ok) return false;
    float sc = stbtt_ScaleForPixelHeight(&g_font, 200);
    float x = 8;
    for (const char *p = text; *p; p++) {
        int adv, lsb, x0, y0, x1, y1;
        stbtt_GetCodepointHMetrics(&g_font, *p, &adv, &lsb);
        stbtt_GetCodepointBitmapBox(&g_font, *p, sc, sc, &x0, &y0, &x1, &y1);
        int w = x1 - x0, h = y1 - y0, ox = (int)x + x0, oy = 200 + y0;
        if (w > 0 && h > 0) {
            unsigned char *bm = malloc((size_t)w * h);
            stbtt_MakeCodepointBitmap(&g_font, bm, w, h, w, sc, sc, *p);
            for (int yy = 0; yy < h; yy++)
                for (int xx = 0; xx < w; xx++) {
                    int X = ox + xx, Y = oy + yy;
                    if (X >= 0 && X < CV && Y >= 0 && Y < CV) { float a = bm[yy * w + xx] / 255.0f; if (a > cv[Y * CV + X]) cv[Y * CV + X] = a; }
                }
            free(bm);
        }
        x += adv * sc;
        if (p[1]) x += stbtt_GetCodepointKernAdvance(&g_font, p[0], p[1]) * sc;
    }
    return true;
}

// The new label `role` (R_* / L_*, canvas coverage). symbol = true: a square pictogram (fitted by its size, not cap
// height).
static bool draw_label(int role, int style, float *cv, bool *symbol) {
    memset(cv, 0, sizeof(float) * CV * CV);
    *symbol = role == R_PLUS || role == R_MINUS || (is_ps(style) && role <= R_Y) || role >= L_DUP;
    if (role >= L_DUP && role <= L_DRIGHT) {  // d-pad: an arrow (drawn pointing up, then turned)
        static const float up[3][4] = {{128, 228, 128, 40}, {128, 34, 46, 116}, {128, 34, 210, 116}};
        Seg s[3];
        for (int i = 0; i < 3; i++) {
            float p[4];
            for (int k = 0; k < 4; k += 2) {
                float x = up[i][k] - 128, y = up[i][k + 1] - 128;
                float rx = role == L_DUP ? x : role == L_DDOWN ? -x : role == L_DLEFT ? y : -y;
                float ry = role == L_DUP ? y : role == L_DDOWN ? -y : role == L_DLEFT ? -x : x;
                p[k] = rx + 128, p[k + 1] = ry + 128;
            }
            s[i] = (Seg){p[0], p[1], p[2], p[3]};
        }
        draw_segs(cv, s, 3, 16);
        return true;
    }
    if (role == L_OTHER) { draw_ring(cv, 128, 128, 40, 80); return true; }  // a paddle / extra button: a dot
    if (role == L_LS || role == L_RS)
        return draw_text(cv, is_ps(style) ? (role == L_LS ? "L3" : "R3") : (role == L_LS ? "LS" : "RS"));
    if (style == STYLE_NINTENDO && role == R_PLUS) {
        Seg s[2] = {{128, 40, 128, 216}, {40, 128, 216, 128}};
        draw_segs(cv, s, 2, 18);
        return true;
    }
    if (style == STYLE_NINTENDO && role == R_MINUS) {
        Seg s[1] = {{40, 128, 216, 128}};
        draw_segs(cv, s, 1, 18);
        return true;
    }
    if ((style == STYLE_X360 || style == STYLE_PS3) && role == R_PLUS) {  // Start: an arrow to the right
        draw_tri(cv, 78, 46, 78, 210, 214, 128);
        return true;
    }
    if (style == STYLE_X360 && role == R_MINUS) {  // Back: an arrow to the left
        draw_tri(cv, 178, 46, 178, 210, 42, 128);
        return true;
    }
    if (style == STYLE_PS3 && role == R_MINUS) {  // Select: a bar
        Seg s[1] = {{72, 128, 184, 128}};
        draw_segs(cv, s, 1, 34);
        return true;
    }
    if (role == R_PLUS) {  // Menu / Options: three bars
        Seg s[3] = {{48, 64, 208, 64}, {48, 128, 208, 128}, {48, 192, 208, 192}};
        draw_segs(cv, s, 3, 15);
        return true;
    }
    if (role == R_MINUS) {
        if (is_xbox(style)) {  // View: two overlapping windows
            draw_rect(cv, 92, 40, 220, 140, 22);
            for (int y = 104; y < 228; y++) for (int x = 24; x < 164; x++) cv[y * CV + x] = 0;  // (front window hides the back)
            draw_rect(cv, 36, 116, 152, 216, 22);
        } else {  // Create / Share: three rays
            Seg s[3] = {{128, 40, 128, 140}, {48, 92, 104, 164}, {208, 92, 152, 164}};
            draw_segs(cv, s, 3, 15);
            Seg d[1] = {{128, 206, 128, 206}};
            draw_segs(cv, d, 1, 20);
        }
        return true;
    }
    if (is_ps(style) && role <= R_Y) {
        if (role == R_A) draw_ring(cv, 128, 128, 96, 26);  // east: circle
        else if (role == R_B) { Seg s[2] = {{44, 44, 212, 212}, {212, 44, 44, 212}}; draw_segs(cv, s, 2, 14); }  // south: cross
        else if (role == R_X) { Seg s[3] = {{128, 30, 226, 200}, {226, 200, 30, 200}, {30, 200, 128, 30}}; draw_segs(cv, s, 3, 13); }  // north: triangle
        else draw_rect(cv, 44, 44, 212, 212, 26);  // west: square
        return true;
    }
    static const char *const xbox[] = {"", "B", "A", "Y", "X", "LB", "RB", "LT", "RT"};
    static const char *const ps[] = {"", "", "", "", "", "L1", "R1", "L2", "R2"};
    static const char *const nin[] = {"", "A", "B", "X", "Y", "L", "R", "ZL", "ZR"};
    if (role > R_ZR) return false;
    return draw_text(cv, is_xbox(style) ? xbox[role] : is_ps(style) ? ps[role] : nin[role]);
}

static int luma(const uint8_t *p) { return (p[0] * 3 + p[1] * 6 + p[2]) / 10; }

// The face buttons of the Xbox 360 and PlayStation looks, in their controllers' colours: the button's face and its new
// label. The other glyphs keep the game's white buttons.
static bool face_colours(int label, int style, uint8_t face[3], uint8_t ink[3]) {
    if (label < R_A || label > R_Y || (style != STYLE_X360 && style != STYLE_PS4 && style != STYLE_PS3)) return false;
    // (by position: R_A east, R_B south, R_X north, R_Y west)
    static const uint8_t x360[5][3] = {{0}, {214, 38, 38} /* B */, {96, 178, 48} /* A */, {240, 178, 0} /* Y */,
                                       {26, 110, 210} /* X */};
    static const uint8_t ps[5][3] = {{0}, {255, 102, 102} /* circle */, {124, 178, 232} /* cross */,
                                     {64, 226, 160} /* triangle */, {255, 105, 248} /* square */};
    static const uint8_t white[3] = {250, 250, 250}, black[3] = {34, 34, 38};
    memcpy(face, style == STYLE_X360 ? x360[label] : black, 3);
    memcpy(ink, style == STYLE_X360 ? white : ps[label], 3);
    return true;
}

// Relabel one glyph of the sheet image (W wide, RGBA8, stored upside down): g's face box, widened by a margin so the
// face doesn't touch the edge. The face (F) is the largest light area inside not touching the edge; the label (Lb) is
// what F encloses. The label and its fringe are painted over from the face's own shading along each row (the faces
// are shaded top to bottom), then the new label is composited in the old one's colour.
static void relabel(uint8_t *img, int W, int H, const Glyph *g, int div, int style, uint8_t *dirty, int bw) {
    int M = 6 / div;
    int x0 = g->x0 / div - M, y0 = g->y0 / div - M, x1 = (g->x1 + div - 1) / div + M, y1 = (g->y1 + div - 1) / div + M;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    int w = x1 - x0, h = y1 - y0, n = w * h;
    uint8_t *px = malloc((size_t)n * 4), *S = calloc((size_t)n, 1),
            *Lb = calloc((size_t)n, 1), *R = calloc((size_t)n, 1);
    uint16_t *id = calloc((size_t)n, sizeof *id);
    int *stack = malloc(sizeof(int) * (size_t)n * 4);
    float *cv = malloc(sizeof(float) * CV * CV);
    for (int y = 0; y < h; y++) memcpy(px + y * w * 4, img + ((y1 - 1 - y) * W + x0) * 4, (size_t)w * 4);  // (upright)
    // light areas: number them, keep the largest not touching the edge
    int nid = 0, best = 0, best_n = 0;
    for (int i = 0; i < n; i++) {
        if (id[i] || luma(px + i * 4) <= 100 || px[i * 4 + 3] <= 127) continue;
        if (nid == 65535) goto done;
        int me = ++nid, cnt = 0, sp = 0;
        bool edge = false;
        id[i] = (uint16_t)me, stack[sp++] = i;
        while (sp) {
            int j = stack[--sp], x = j % w, y = j / w;
            cnt++;
            edge |= x == 0 || y == 0 || x == w - 1 || y == h - 1;
            const int nb[4] = {x > 0 ? j - 1 : -1, x < w - 1 ? j + 1 : -1, y > 0 ? j - w : -1, y < h - 1 ? j + w : -1};
            for (int k = 0; k < 4; k++)
                if (nb[k] >= 0 && !id[nb[k]] && luma(px + nb[k] * 4) > 100 && px[nb[k] * 4 + 3] > 127) {
                    id[nb[k]] = (uint16_t)me;
                    stack[sp++] = nb[k];
                }
        }
        if (!edge && cnt > best_n) { best_n = cnt; best = me; }
    }
    if (best_n < 400 / (div * div)) goto done;
    // S: the face and what it encloses (not reachable from the edge without crossing the face)
    {
        uint8_t *out = calloc((size_t)n, 1);
        int sp = 0;
        for (int i = 0; i < n; i++) {
            int x = i % w, y = i / w;
            if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && id[i] != best) { out[i] = 1; stack[sp++] = i; }
        }
        while (sp) {
            int j = stack[--sp], x = j % w, y = j / w;
            const int nb[4] = {x > 0 ? j - 1 : -1, x < w - 1 ? j + 1 : -1, y > 0 ? j - w : -1, y < h - 1 ? j + w : -1};
            for (int k = 0; k < 4; k++)
                if (nb[k] >= 0 && !out[nb[k]] && id[nb[k]] != best) { out[nb[k]] = 1; stack[sp++] = nb[k]; }
        }
        for (int i = 0; i < n; i++) { S[i] = !out[i]; Lb[i] = S[i] && id[i] != best; }
        free(out);
    }
    int sx0 = w, sy0 = h, sx1 = -1, sy1 = -1, lx0 = w, ly0 = h, lx1 = -1, ly1 = -1;
    float lab[4] = {0};
    int nl = 0;
    for (int i = 0; i < n; i++) {
        int x = i % w, y = i / w;
        if (S[i]) { if (x < sx0) sx0 = x; if (x > sx1) sx1 = x; if (y < sy0) sy0 = y; if (y > sy1) sy1 = y; }
        if (!Lb[i]) continue;
        if (x < lx0) lx0 = x;
        if (x > lx1) lx1 = x;
        if (y < ly0) ly0 = y;
        if (y > ly1) ly1 = y;
        if (luma(px + i * 4) < 80) { for (int k = 0; k < 4; k++) lab[k] += px[i * 4 + k]; nl++; }
    }
    if (lx1 < 0 || !nl) goto done;
    for (int k = 0; k < 4; k++) lab[k] /= nl;
    // painted over: the label, and face pixels within 2 of it (its anti-aliased fringe) that aren't at the face's edge
    for (int i = 0; i < n; i++) {
        if (!S[i]) continue;
        int x = i % w, y = i / w, near = Lb[i], in = 1;
        for (int dy = -2; dy <= 2 && !near; dy++)
            for (int dx = -2; dx <= 2 && !near; dx++) {
                int xx = x + dx, yy = y + dy;
                near = xx >= 0 && yy >= 0 && xx < w && yy < h && Lb[yy * w + xx];
            }
        for (int dy = -1; dy <= 1 && in; dy++)
            for (int dx = -1; dx <= 1 && in; dx++) {
                int xx = x + dx, yy = y + dy;
                in = xx >= 0 && yy >= 0 && xx < w && yy < h && S[yy * w + xx];
            }
        R[i] = (uint8_t)(near && (in || Lb[i]));
    }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (!R[y * w + x]) continue;
            int l = x, r = x;
            while (l >= 0 && (!S[y * w + l] || R[y * w + l])) { if (!S[y * w + l]) { l = -1; break; } l--; }
            while (r < w && (!S[y * w + r] || R[y * w + r])) { if (!S[y * w + r]) { r = w; break; } r++; }
            uint8_t *p = px + (y * w + x) * 4;
            if (l >= 0 && r < w) {
                float t = (float)(x - l) / (float)(r - l);
                for (int k = 0; k < 4; k++) p[k] = (uint8_t)lroundf(px[(y * w + l) * 4 + k] * (1 - t) + px[(y * w + r) * 4 + k] * t);
            } else if (l >= 0 || r < w) {
                memcpy(p, px + (y * w + (l >= 0 ? l : r)) * 4, 4);
            } else {  // (no face on this row beside it: the nearest one above or below)
                for (int d = 1; d < h; d++) {
                    int yy = y - d >= 0 && S[(y - d) * w + x] && !R[(y - d) * w + x] ? y - d :
                             y + d < h && S[(y + d) * w + x] && !R[(y + d) * w + x] ? y + d : -1;
                    if (yy >= 0) { memcpy(p, px + (yy * w + x) * 4, 4); break; }
                }
            }
        }
    uint8_t face[3], ink[3];
    if (face_colours(prompt_label(g->role), style, face, ink)) {
        // the face and its edge into the ring (anti-aliased) take the colour at their own brightness, so the game's
        // shading and the darker pressed look stay
        int F = div == 1 ? 2 : 1;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                bool near = false;
                for (int dy = -F; dy <= F && !near; dy++)
                    for (int dx = -F; dx <= F && !near; dx++) {
                        int xx = x + dx, yy = y + dy;
                        near = xx >= 0 && yy >= 0 && xx < w && yy < h && S[yy * w + xx];
                    }
                if (!near) continue;
                uint8_t *p = px + (y * w + x) * 4;
                float t = luma(p) / 255.0f;
                for (int k = 0; k < 3; k++) p[k] = (uint8_t)lroundf(face[k] * t);
            }
        for (int k = 0; k < 3; k++) lab[k] = ink[k];
    }
    {
        bool symbol;
        int role = g->role;
        if (!draw_label(prompt_label(role), style, cv, &symbol)) goto done;
        // fit the new label: text at the old label's height (narrower than the face), symbols by the old label's size
        int cx0 = CV, cy0 = CV, cx1 = -1, cy1 = -1;
        for (int i = 0; i < CV * CV; i++)
            if (cv[i] > 0.02f) {
                int x = i % CV, y = i / CV;
                if (x < cx0) cx0 = x;
                if (x > cx1) cx1 = x;
                if (y < cy0) cy0 = y;
                if (y > cy1) cy1 = y;
            }
        if (cx1 < 0) goto done;
        float lw = (float)(lx1 - lx0 + 1), lh = (float)(ly1 - ly0 + 1), iw = (float)(sx1 - sx0 + 1), ih = (float)(sy1 - sy0 + 1);
        float cw = (float)(cx1 - cx0 + 1), ch = (float)(cy1 - cy0 + 1);
        float tcx = (lx0 + lx1 + 1) / 2.0f, tcy = (ly0 + ly1 + 1) / 2.0f, th;
        if (symbol) {
            float s = fmaxf(lw, lh);
            if (role == R_PLUS || role == R_MINUS) s = lw;  // ("-" has almost no height)
            s = fminf(s, fminf(iw, ih) * 0.62f);
            th = s * ch / fmaxf(cw, ch);
            tcx = (sx0 + sx1 + 1) / 2.0f, tcy = (sy0 + sy1 + 1) / 2.0f;
        } else {
            th = role == R_PLUS || role == R_MINUS ? fminf(lw, ih * 0.6f) : lh;  // (remapped Plus / Minus: by "+"'s width)
            if (th * cw / ch > iw * 0.72f) th = iw * 0.72f * ch / cw;
        }
        float tw = th * cw / ch, k = ch / th;  // canvas pixels per glyph pixel
        float bx0 = tcx - tw / 2, by0 = tcy - th / 2;
        for (int y = (int)floorf(by0); y <= (int)ceilf(by0 + th); y++)
            for (int x = (int)floorf(bx0); x <= (int)ceilf(bx0 + tw); x++) {
                if (x < 0 || y < 0 || x >= w || y >= h || !S[y * w + x]) continue;
                float a = 0;  // 4x4 samples of the canvas over this pixel
                for (int sy = 0; sy < 4; sy++)
                    for (int sx = 0; sx < 4; sx++) {
                        float u = cx0 + (x + (sx + 0.5f) / 4 - bx0) * k, v = cy0 + (y + (sy + 0.5f) / 4 - by0) * k;
                        int iu = (int)u, iv = (int)v;
                        if (iu >= cx0 && iv >= cy0 && iu <= cx1 && iv <= cy1) a += cv[iv * CV + iu];
                    }
                a /= 16;
                if (a <= 0) continue;
                uint8_t *p = px + (y * w + x) * 4;
                for (int c = 0; c < 4; c++) p[c] = (uint8_t)lroundf(p[c] + (lab[c] - p[c]) * a);
            }
    }
    // write back (stored upside down), marking changed blocks
    for (int y = 0; y < h; y++) {
        int sy = y1 - 1 - y;
        uint8_t *d = img + (sy * W + x0) * 4;
        for (int x = 0; x < w; x++)
            if (memcmp(d + x * 4, px + (y * w + x) * 4, 4)) {
                memcpy(d + x * 4, px + (y * w + x) * 4, 4);
                dirty[(sy / 4) * bw + (x0 + x) / 4] = 1;
            }
    }
done:
    free(px); free(S); free(Lb); free(R); free(id); free(stack); free(cv);
}

// A red of the letters' tiles as blue: hues from orange-red to orange (the tiles and the letters' outlines) turned to
// blue, as saturated and as bright; the letters' yellow and the greys stay (false: c left as it is)
static bool blue_rgb(float c[3]) {
    float r = c[0], g = c[1], b = c[2];
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    if (mx <= 0 || d < 0.35f * mx || mx != r) return false;
    float hue = 60 * (g - b) / d;  // (red the largest: -60 .. 60)
    if (hue < -30 || hue > 35) return false;
    float nh = (218 + hue * 0.3f) / 60, s = d / mx, v = mx;
    int i = (int)nh;
    float f = nh - (float)i, p = v * (1 - s), q = v * (1 - s * f), u = v * (1 - s * (1 - f)), o[3];
    switch (i) {  // (nh: 3.5 .. 3.8, but whole for safety)
    case 2: o[0] = p, o[1] = v, o[2] = u; break;
    case 3: o[0] = p, o[1] = q, o[2] = v; break;
    default: o[0] = u, o[1] = p, o[2] = v; break;
    }
    memcpy(c, o, sizeof o);
    return true;
}
static uint16_t letter_blue(uint16_t c) {
    float o[3] = {(float)(c >> 11) / 31, (float)(c >> 5 & 63) / 63, (float)(c & 31) / 31};
    if (!blue_rgb(o)) return c;
    return (uint16_t)((int)(o[0] * 31 + 0.5f) << 11 | (int)(o[1] * 63 + 0.5f) << 5 | (int)(o[2] * 31 + 0.5f));
}

// Each BC1 block's two end colours are turned (every level, nothing decoded), and kept in the order that picks the
// block's mode: c0 > c1 four colours, else three and transparent (indices swapped with them)
static void blue_letters(uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    for (uint32_t by = 0; by < (h + 3) / 4; by++)
        for (uint32_t bx = 0; bx < (w + 3) / 4; bx++) {
            uint8_t *b = blocks + (size_t)by * row + bx * 8;
            uint16_t c0 = (uint16_t)(b[0] | b[1] << 8), c1 = (uint16_t)(b[2] | b[3] << 8);
            uint16_t n0 = letter_blue(c0), n1 = letter_blue(c1);
            uint32_t idx = (uint32_t)(b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24);
            bool four = c0 > c1;
            if (four && n0 == n1) idx = 0;  // (all one colour: index 3 would read as transparent)
            else if (four ? n0 < n1 : n0 > n1) {
                uint16_t t = n0;
                n0 = n1, n1 = t;
                for (int i = 0; i < 16; i++) {  // 0 <-> 1, and in four colours 2 <-> 3
                    uint32_t k = idx >> (2 * i) & 3;
                    if (four || k < 2) idx ^= 1u << (2 * i);
                }
            }
            b[0] = (uint8_t)n0, b[1] = (uint8_t)(n0 >> 8), b[2] = (uint8_t)n1, b[3] = (uint8_t)(n1 >> 8);
            b[4] = (uint8_t)idx, b[5] = (uint8_t)(idx >> 8), b[6] = (uint8_t)(idx >> 16), b[7] = (uint8_t)(idx >> 24);
        }
}

// The changed 4x4 blocks of img (RGBA8, sRGB) back into the texture's own format (ASTC 4x4 or BC3): how many
static int encode_dirty(const uint8_t *img, const uint8_t *dirty, bool astc, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    int nd = 0;
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++) {
            if (!dirty[by * bw + bx]) continue;
            uint8_t px[16][4];
            for (int i = 0; i < 16; i++) {
                uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x >= w) x = w - 1;
                if (y >= h) y = h - 1;
                memcpy(px[i], img + ((size_t)y * w + x) * 4, 4);
            }
            uint8_t *b = blocks + (size_t)by * row + bx * 16;
            if (astc) astc_encode4(px, true, b);
            else {
                uint8_t a[16];
                for (int i = 0; i < 16; i++) a[i] = px[i][3];
                bc4_encode(a, b), bc1_encode4(px, b + 8);
            }
            nd++;
        }
    return nd;
}

// The HUD atlas's KONG letter tiles (the pause menu's KONG sign, the level menu), blue as the levels' letters: their
// boxes' pixels turned as blue_rgb, then those blocks encoded again
static void blue_icons(int which, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    const IconSheet *s = &k_icons[which];
    if (s->w != w || s->h != h) return;
    bool astc = s->format == 0x87;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    uint8_t *lin = malloc((size_t)bw * bh * 16), *img = malloc((size_t)w * h * 4), *dirty = calloc((size_t)bw * bh, 1);
    for (uint32_t y = 0; y < bh; y++) memcpy(lin + (size_t)y * bw * 16, blocks + (size_t)y * row, bw * 16);
    if (astc) astc_decode_ldr(lin, w, h, 4, 4, true, img);
    else bc_decode(BC3, lin, w, h, img);
    for (int k = 0; k < 4; k++) {
        const uint16_t *bx = k_icon_boxes[k];
        uint32_t x0 = bx[0] / s->div, y0 = bx[1] / s->div, x1 = bx[2] / s->div, y1 = bx[3] / s->div;
        for (uint32_t y = y0; y < y1 && y < h; y++)
            for (uint32_t x = x0; x < x1 && x < w; x++) {
                uint8_t *p = img + ((size_t)y * w + x) * 4;
                float c[3] = {p[0] / 255.f, p[1] / 255.f, p[2] / 255.f};
                if (p[3] == 0 || !blue_rgb(c)) continue;
                for (int i = 0; i < 3; i++) p[i] = (uint8_t)(c[i] * 255 + 0.5f);
                dirty[(y / 4) * bw + x / 4] = 1;
            }
    }
    int nd = encode_dirty(img, dirty, astc, blocks, w, h, row);
    static int nlog;
    if (nlog++ < 8) LOG("[texpatch] HUD atlas: KONG letters blue (%d blocks)\n", nd);
    free(lin), free(img), free(dirty);
}

// ------------------------------------------------------------------ Super Kong look: silver heads
// The game has Super Kong's head for the HUD (cheats.c shows it) but none for player 2's head, the level menu's
// character buttons or the map's partner sign, so with the cheat on those are drawn silver from the game's own: brown fur
// in the blue-grey of Super Kong's head (fitted to it pixel for pixel), Diddy's cap and Dixie's beret in the blue of
// the cap on Super Kong's DK-and-Diddy head. A head's disk (the background colour reached from its edge without
// crossing the black outline) stays.
static void hsv_of(const uint8_t *p, float *h, float *s, float *v) {
    int mx = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
    int mn = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
    float d = (float)(mx - mn);
    *v = mx / 255.f, *s = mx ? d / mx : 0;
    if (d <= 0) { *h = 0; return; }
    float hh = mx == p[0] ? fmodf((p[1] - p[2]) / d + 6, 6) : mx == p[1] ? (p[2] - p[0]) / d + 2 : (p[0] - p[1]) / d + 4;
    *h = hh * 60;
}
enum { SILVER_NONE, SILVER_FUR, SILVER_CLOTH };
static void silver_fur(uint8_t *p) {
    float l = 0.3f * p[0] + 0.59f * p[1] + 0.11f * p[2], q = 255 * powf(l / 255, 0.45f) * 0.97f;
    static const float tint[3] = {0.91f, 1.0f, 1.04f};
    for (int i = 0; i < 3; i++) { float c = q * tint[i]; p[i] = (uint8_t)(c > 255 ? 255 : c + 0.5f); }
}
static void silver_cloth(uint8_t *p) {  // (a red or pink to the blue of the same brightness)
    float r = p[0], g = p[1];
    p[0] = (uint8_t)(g * 0.6f + 0.5f), p[1] = (uint8_t)(r * 0.55f + 0.5f), p[2] = (uint8_t)r;
}
static int silver_kind(const uint8_t *p, int who, float split) {
    float h, s, v;
    hsv_of(p, &h, &s, &v);
    int mx = (int)(v * 255);
    if (mx < 24) return SILVER_NONE;  // (the black outlines)
    if (h >= split && h <= 24 && s > 0.45f && v < 0.7f && p[1] > 0.12f * p[0]) return SILVER_FUR;
    if (who == KONG_DIDDY && (((h < split || h > 340) && s > 0.5f) || (h <= 18 && v >= 0.7f && s > 0.55f) ||
                              (h <= 24 && s > 0.75f && p[1] <= 0.12f * p[0])))  // (a red too pure for fur: 1.0.0's cap)
        return SILVER_CLOTH;
    if (who == KONG_DIXIE && h >= 300 && h <= 352 && s > 0.3f) return SILVER_CLOTH;
    return SILVER_NONE;
}
static void silver_head(const Head *hd, float k, float split, uint8_t *img, uint8_t *dirty, uint32_t w, uint32_t h) {
    int x0 = (int)(hd->x0 * k), y0 = (int)(hd->y0 * k), x1 = (int)(hd->x1 * k + 0.999f), y1 = (int)(hd->y1 * k + 0.999f);
    if (x1 > (int)w) x1 = (int)w;
    if (y1 > (int)h) y1 = (int)h;
    int bw = x1 - x0, bh = y1 - y0;
    if (bw < 8 || bh < 8) return;
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, r = bw * 0.5f;
    uint8_t *mark = calloc((size_t)bw * bh, 1);  // 1 disk, 2 near the disk, else SILVER_* + 4
    int *queue = malloc(sizeof(int) * (size_t)bw * bh);
#define PX(x, y) (img + ((size_t)(y) * w + (x)) * 4)
#define IN(x, y) (((x) + 0.5f - cx) * ((x) + 0.5f - cx) + ((y) + 0.5f - cy) * ((y) + 0.5f - cy) < r * r)
    if (hd->disk) {  // the disk: its colour is the commonest on a circle just inside its edge
        int ring[64][2], n = 0;
        float col[64][3];
        for (int i = 0; i < 64; i++) {
            int x = (int)(cx + 0.9f * r * cosf(i * 6.2831853f / 64)), y = (int)(cy + 0.9f * r * sinf(i * 6.2831853f / 64));
            if (x < x0 || x >= x1 || y < y0 || y >= y1) continue;
            ring[n][0] = x, ring[n][1] = y;
            for (int c = 0; c < 3; c++) col[n][c] = PX(x, y)[c];
            n++;
        }
        float dc[3];
        for (int c = 0; c < 3; c++) {  // (the median of each channel)
            float v[64];
            for (int i = 0; i < n; i++) v[i] = col[i][c];
            for (int i = 1; i < n; i++) for (int j = i; j > 0 && v[j - 1] > v[j]; j--) { float t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; }
            dc[c] = n ? v[n / 2] : 0;
        }
#define NEAR_DISK(p, lim) (fabsf((p)[0] - dc[0]) + fabsf((p)[1] - dc[1]) + fabsf((p)[2] - dc[2]) < (lim))
        int qh = 0, qt = 0;
        for (int i = 0; i < n; i++)
            if (NEAR_DISK(PX(ring[i][0], ring[i][1]), 90)) {
                int at = (ring[i][1] - y0) * bw + ring[i][0] - x0;
                if (!mark[at]) mark[at] = 1, queue[qt++] = at;
            }
        while (qh < qt) {
            int at = queue[qh++], x = x0 + at % bw, y = y0 + at / bw;
            static const int d4[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (int d = 0; d < 4; d++) {
                int nx = x + d4[d][0], ny = y + d4[d][1];
                if (nx < x0 || nx >= x1 || ny < y0 || ny >= y1 || !IN(nx, ny)) continue;
                int na = (ny - y0) * bw + nx - x0;
                if (!mark[na] && NEAR_DISK(PX(nx, ny), 110)) mark[na] = 1, queue[qt++] = na;
            }
        }
#undef NEAR_DISK
        uint8_t *was = malloc((size_t)bw * bh);
        for (int pass = 0; pass < 2; pass++) {  // (and 2 pixels round it: the disk's dark edge against the outline)
            memcpy(was, mark, (size_t)bw * bh);
            for (int y = 0; y < bh; y++)
                for (int x = 0; x < bw; x++)
                    if (!was[y * bw + x] && ((x > 0 && was[y * bw + x - 1]) || (x + 1 < bw && was[y * bw + x + 1]) ||
                                             (y > 0 && was[(y - 1) * bw + x]) || (y + 1 < bh && was[(y + 1) * bw + x])))
                        mark[y * bw + x] = 2;
        }
        free(was);
    }
    uint8_t *src = malloc((size_t)bw * bh * 4);
    for (int y = 0; y < bh; y++) memcpy(src + (size_t)y * bw * 4, PX(x0, y0 + y), (size_t)bw * 4);
#define SRC(x, y) (src + ((size_t)((y) - y0) * bw + (x) - x0) * 4)
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            int at = (y - y0) * bw + x - x0;
            if (mark[at] || (hd->disk && !IN(x, y)) || !SRC(x, y)[3]) continue;
            int kind = silver_kind(SRC(x, y), hd->who, split);
            if (!kind) continue;
            if (kind == SILVER_FUR) silver_fur(PX(x, y));
            else silver_cloth(PX(x, y));
            mark[at] = (uint8_t)(kind + 4), dirty[(y / 4) * ((w + 3) / 4) + x / 4] = 1;
        }
    // A coloured pixel the rules missed (a highlight in the fur, a speck on the cap) with most of its neighbours turned
    // goes as they did
    for (int pass = 0; pass < 2; pass++) {
        uint8_t *was = malloc((size_t)bw * bh);
        memcpy(was, mark, (size_t)bw * bh);
        for (int y = y0 + 2; y < y1 - 2; y++)
            for (int x = x0 + 2; x < x1 - 2; x++) {
                int at = (y - y0) * bw + x - x0;
                if (was[at] || (hd->disk && !IN(x, y)) || !SRC(x, y)[3]) continue;
                float hh, ss, vv;
                hsv_of(SRC(x, y), &hh, &ss, &vv);
                if (vv < 40 / 255.f || ss < 0.3f) continue;
                int nf = 0, nc = 0;
                for (int dy = -2; dy <= 2; dy++)
                    for (int dx = -2; dx <= 2; dx++) {
                        uint8_t m = was[at + dy * bw + dx];
                        nf += m == SILVER_FUR + 4, nc += m == SILVER_CLOTH + 4;
                    }
                if (nf + nc < 14) continue;
                memcpy(PX(x, y), SRC(x, y), 4);
                if (nf >= nc) silver_fur(PX(x, y));
                else silver_cloth(PX(x, y));
                mark[at] = (uint8_t)((nf >= nc ? SILVER_FUR : SILVER_CLOTH) + 4), dirty[(y / 4) * ((w + 3) / 4) + x / 4] = 1;
            }
        free(was);
    }
#undef SRC
#undef IN
#undef PX
    free(src), free(queue), free(mark);
}
static void silver_heads(const HeadSheet *hs, const char *what, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    const IconSheet *s = &hs->s;
    if (w * s->h != h * s->w || w < 64) return;  // (a level of this sheet: its pixels are k of level 0's)
    float k = (float)w / s->w;
    bool astc = s->format == 0x87, bc1 = s->format == 0x46;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4, bpb = bc1 ? 8 : 16;
    uint8_t *lin = malloc((size_t)bw * bh * bpb), *img = malloc((size_t)w * h * 4), *dirty = calloc((size_t)bw * bh, 1);
    for (uint32_t y = 0; y < bh; y++) memcpy(lin + (size_t)y * bw * bpb, blocks + (size_t)y * row, bw * bpb);
    if (astc) astc_decode_ldr(lin, w, h, 4, 4, true, img);
    else bc_decode(bc1 ? BC1_RGB : BC3, lin, w, h, img);
    for (int i = 0; i < hs->n; i++) silver_head(&hs->heads[i], k, hs->hue_split, img, dirty, w, h);
    int nd = 0;
    if (bc1)  // (the coins are opaque: BC3's colour half is all of a BC1 block)
        for (uint32_t by = 0; by < bh; by++)
            for (uint32_t bx = 0; bx < bw; bx++) {
                if (!dirty[by * bw + bx]) continue;
                uint8_t px[16][4];
                for (int i = 0; i < 16; i++) {
                    uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                    memcpy(px[i], img + ((size_t)(y < h ? y : h - 1) * w + (x < w ? x : w - 1)) * 4, 4);
                }
                bc1_encode4(px, blocks + (size_t)by * row + bx * 8);
                nd++;
            }
    else nd = encode_dirty(img, dirty, astc, blocks, w, h, row);
    static int nlog;
    if (nlog++ < 16) LOG("[texpatch] %s: Super Kong look heads (%ux%u, %d blocks)\n", what, w, h, nd);
    free(lin), free(img), free(dirty);
}

// The heads the game copies from a buffer into a 256x256 RGBA8 texture each, once at boot (1.1.0): the map's partner
// sign, player 2's head in a level, Character Selection's and the two-player heads. No upload of ours sees a copy, and
// the game doesn't make it again: the backend keeps its pixels and copies them again when the look changes (vk.h head).
// Identified by an FNV-1a hash of level 0's pixels.
typedef struct { uint64_t hash; Head head; } CopiedHead;
static const CopiedHead k_copied_heads[] = {
    {0x0d3862fd3ae05dfcull, {KONG_DK, 0, 0, 256, 256, false}},
    {0x311d6837c7920981ull, {KONG_DIDDY, 0, 0, 256, 256, false}},
    {0xe015add2a3cdc3eaull, {KONG_DIXIE, 0, 0, 256, 256, false}},
    {0x3e1fe72515704d00ull, {KONG_DIXIE, 0, 0, 256, 256, false}},  // (Dixie and DK)
    {0x58077e7455b94239ull, {KONG_DIXIE, 32, 32, 224, 224, true}},  // (Dixie and DK)
    {0xe274f06987be97ddull, {KONG_DIXIE, 32, 32, 224, 224, true}},  // (Dixie and DK)
    {0x7c8b67514e254dd0ull, {KONG_DIXIE, 32, 32, 224, 224, true}},
};
int texpatch_copied_head(uint32_t w, uint32_t h, const uint8_t *px) {
    if (w != 256 || h != 256) return -1;
    uint64_t hh = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < (size_t)w * h * 4; i++) hh = (hh ^ px[i]) * 0x100000001b3ull;
    for (int i = 0; i < (int)(sizeof k_copied_heads / sizeof *k_copied_heads); i++)
        if (k_copied_heads[i].hash == hh) return i;
    return -1;
}
void texpatch_copied_apply(int id, uint8_t *px, uint32_t w, uint32_t h) {
    if (!g_settings.cheat_super || id < 0 || id >= (int)(sizeof k_copied_heads / sizeof *k_copied_heads) || w < 32) return;
    uint8_t *dirty = calloc((size_t)((w + 3) / 4) * ((h + 3) / 4), 1);  // (silver_head marks blocks: unused here)
    silver_head(&k_copied_heads[id].head, w / 256.f, 11, px, dirty, w, h);
    free(dirty);
    static int nlog;
    if (nlog++ < 16) LOG("[texpatch] copied head %d: Super Kong look (%ux%u)\n", id, w, h);
}

// ------------------------------------------------------------------ Controller Selection's controller pictures
// The game shows each player's Switch controller there: the Pro Controller (the controller we report) in a copy per
// control scheme, the controls it uses lit in teal; its Details page (X) a bigger one, its controls lit yellow, and an
// image of lines from them to their labels. Our pictures of the Xbox 360, Xbox and DualSense controllers (and of a
// keyboard and mouse, Controller Selection only) are drawn into those atlases' free space, and each picture is pointed at ours for that player's own controller as it's drawn (texpatch_pad_draw).
// pad_art.h is made by tools/dkcr_pad_art.py from art/controllers, at the Details page's size.
#include "pad_art.h"

// Where the game's pictures and ours are, in the stored images' pixels (row 0 = the picture's bottom), per atlas
enum { PAD_SEL_W = 320, PAD_SEL_H = 234, PAD_SLOT_W = 336, PAD_SLOT_H = 244, PAD_SLOTS_Y = 1300 };
#define PAD_SEL_K 1.65f  // (Controller Selection's pictures: pad_art.h's, this much of PAD_ART_K)
enum { PAD_SCHEMES = 2 };
// Controller Selection: the default scheme's Pro Controller (left stick, L and R lit), the other's (left stick, Y and X)
static const float k_pro_rects[PAD_SCHEMES][4] = {{405.08f, 667.03f, 724.92f, 900.92f}, {632.07f, 0.03f, 951.92f, 228.92f}};
// The Details page, per atlas (the game's then ours, as k_pads): the Pro Controller (both schemes) and its lines (the
// labels change, not the lines), where ours go (a picture and its lines per controller: Xbox 360, Xbox, DualSense)
typedef struct { bool pics, lines; float pro_pic[4], pro_lines[4]; uint16_t pic_xy[3][2], lines_xy[3][2]; } PadLayout;
static const PadLayout k_pad_layout[] = {
    {0}, {0},
    {true, false, {0.07f, 292.08f, 453.92f, 612.99f}, {0}, {{0, 1120}, {460, 1120}, {0, 1448}}, {{0}}},
    {false, true, {0}, {0.07f, 464.08f, 652.92f, 671.93f}, {{0}}, {{0, 1284}, {0, 1500}, {0, 1716}}},
    {true, true, {0.08f, 752.07f, 453.92f, 1073.0f}, {0.08f, 1077.08f, 652.92f, 1284.92f},
     {{1092, 512}, {1552, 512}, {1092, 844}}, {{1092, 1180}, {1092, 1396}, {1092, 1612}}},
};
enum { PAD_LINES_W = 653, PAD_LINES_H = 208 };
static void pad_slot_origin(int slot, float *x, float *y) {  // (Controller Selection's 7)
    *x = (float)(slot % 3 * PAD_SLOT_W), *y = (float)(PAD_SLOTS_Y + slot / 3 * PAD_SLOT_H);
}

// Our controllers' parts (Tropical Freeze's tables in its 208x132 layout, which pad_art.h keeps, centred and scaled by
// PAD_ART_K): x, y, across
typedef struct { float x, y, size; } PadPart;
enum { PP_LSH, PP_RSH, PP_LSTICK, PP_RSTICK, PP_DPAD, PP_N, PP_E, PP_S, PP_W, PP_FACE, PP_MINUS, PP_PLUS, NPP };
static const PadPart k_pad_parts[3][NPP] = {
    {{62, 14, 0}, {146, 14, 0}, {62.5f, 37.5f, 21}, {126, 61, 21}, {84.5f, 62, 24}, {146, 26, 11}, {157, 38, 11},
     {146, 48, 11}, {135, 38, 11}, {146, 37.5f, 33}, {89, 37.5f, 7}, {120.5f, 37.5f, 7}},
    {{63, 12.5f, 0}, {145, 12.5f, 0}, {64.5f, 41, 22}, {125.8f, 65.5f, 22}, {85.8f, 65.5f, 28}, {144, 32, 11},
     {155, 42.5f, 11}, {144, 53, 11}, {133, 42.5f, 11}, {144, 42.5f, 33}, {92.5f, 42.5f, 7}, {115.8f, 42.5f, 7}},
    {{52.5f, 13, 0}, {155, 13, 0}, {75, 65.5f, 25}, {132.5f, 65.5f, 25}, {50, 33.5f, 34}, {159.8f, 30.5f, 12},
     {172, 41.8f, 12}, {159.8f, 53, 12}, {147.5f, 41.8f, 12}, {159.8f, 41.8f, 35}, {68, 23.5f, 6}, {141, 23.5f, 6}},
};
// a part in a picture w x h whose controller is k times Tropical Freeze's layout
static void pad_part_xy(const PadPart *p, float w, float h, float k, float *x, float *y) {
    *x = w / 2 + (p->x - 104) * k, *y = h / 2 + (p->y - 66) * k;
}

static float dist_ellipse(float x, float y, const float *a) {  // a: centre, radii
    float dx = (x - a[0]) / a[2], dy = (y - a[1]) / a[3], r = sqrtf(dx * dx + dy * dy);
    return (r - 1) * fminf(a[2], a[3]);
}
static float dist_capsule(float x, float y, const float *a) {  // a: two ends, radius
    return seg_dist(x, y, a[0], a[1], a[2], a[3]) - a[4];
}
// Controller Selection's teal: a see-through fill with a solid edge, over a shape given by its distance (< 0 inside)
static void pad_light(uint8_t *img, int w, int h, float (*dist)(float, float, const float *), const float *a) {
    static const float fill[3] = {0, 165, 215}, edge[3] = {0, 140, 200};
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float d = dist(x + 0.5f, y + 0.5f, a);
            float ce = sat(1.5f - fabsf(d + 1.5f)), cf = sat(-d) * 0.55f;  // (edge: 3 px just inside)
            float al = ce > cf ? ce : cf;
            if (al <= 0) continue;
            const float *c = ce > cf ? edge : fill;
            uint8_t *o = img + ((size_t)y * w + x) * 4;
            float da = o[3] / 255.f, na = al + da * (1 - al);
            for (int i = 0; i < 3; i++) o[i] = (uint8_t)((c[i] * al + o[i] * da * (1 - al)) / na + 0.5f);
            o[3] = (uint8_t)(na * 255 + 0.5f);
        }
}
// The Details page's yellow, as the game's picture: the controller's light and grey parts turned yellow, kept as light
// or dark as they were (so their shapes still show); its outline and coloured buttons stay
static void pad_yellow(uint8_t *img, int w, int h, float (*dist)(float, float, const float *), const float *a) {
    static const float yel[3] = {252, 200, 10};
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            float c = sat(0.5f - dist(x + 0.5f, y + 0.5f, a));
            uint8_t *o = img + ((size_t)y * w + x) * 4;
            if (c <= 0 || o[3] < 8) continue;
            float r = o[0] / 255.f, g = o[1] / 255.f, b = o[2] / 255.f;
            float lum = 0.3f * r + 0.59f * g + 0.11f * b, mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b));
            if (lum < 0.14f || mx - mn > 0.3f) continue;
            float k = 0.5f + 0.5f * lum;
            for (int i = 0; i < 3; i++) o[i] = (uint8_t)(o[i] + (yel[i] * k - o[i]) * c + 0.5f);
        }
}

// pad_art.h's picture shrunk to Controller Selection's size (each pixel the average of 3x3 bilinear samples)
static void pad_shrink(const uint32_t *src, uint8_t *img) {
    const float s = PAD_ART_K / PAD_SEL_K;
    for (int y = 0; y < PAD_SEL_H; y++)
        for (int x = 0; x < PAD_SEL_W; x++) {
            float acc[4] = {0};
            for (int j = 0; j < 3; j++)
                for (int i = 0; i < 3; i++) {
                    float sx = PAD_ART_W / 2.f + (x + (i + 0.5f) / 3 - PAD_SEL_W / 2.f) * s - 0.5f;
                    float sy = PAD_ART_H / 2.f + (y + (j + 0.5f) / 3 - PAD_SEL_H / 2.f) * s - 0.5f;
                    int x0 = (int)floorf(sx), y0 = (int)floorf(sy);
                    float fx = sx - x0, fy = sy - y0;
                    for (int q = 0; q < 4; q++) {
                        int xx = x0 + (q & 1), yy = y0 + (q >> 1);
                        float wgt = ((q & 1) ? fx : 1 - fx) * ((q >> 1) ? fy : 1 - fy);
                        if (xx < 0 || yy < 0 || xx >= PAD_ART_W || yy >= PAD_ART_H) continue;
                        uint32_t v = src[yy * PAD_ART_W + xx];
                        float al = (v >> 24) / 255.f * wgt;
                        acc[0] += (v & 255) * al, acc[1] += (v >> 8 & 255) * al, acc[2] += (v >> 16 & 255) * al, acc[3] += al;
                    }
                }
            uint8_t *o = img + ((size_t)y * PAD_SEL_W + x) * 4;
            for (int i = 0; i < 3; i++) o[i] = acc[3] > 0 ? (uint8_t)(acc[i] / acc[3] + 0.5f) : 0;
            o[3] = (uint8_t)(acc[3] / 9 * 255 + 0.5f);
        }
}
static void pad_unpack(const uint32_t *src, uint8_t *img) {
    for (int i = 0; i < PAD_ART_W * PAD_ART_H; i++) {
        uint32_t v = src[i];
        img[i * 4] = v & 255, img[i * 4 + 1] = v >> 8 & 255, img[i * 4 + 2] = v >> 16 & 255, img[i * 4 + 3] = v >> 24;
    }
}

// Controller Selection's picture (PAD_SEL_W x PAD_SEL_H)
static void pad_picture(int art, int scheme, uint8_t *img) {
    pad_shrink(k_pad_art[art], img);
    if (art == PAD_ART_KEYBOARD) return;
    const PadPart *p = k_pad_parts[art];
    const float k = PAD_SEL_K, W = PAD_SEL_W, H = PAD_SEL_H;
    float x, y, x2, y2;
    pad_part_xy(&p[PP_LSTICK], W, H, k, &x, &y);
    float st[4] = {x, y, p[PP_LSTICK].size * k * 0.78f, p[PP_LSTICK].size * k * 0.78f};
    pad_light(img, PAD_SEL_W, PAD_SEL_H, dist_ellipse, st);
    if (scheme == 0) {  // (the shoulders: lit where they stand out at the top, as the game's)
        for (int s = PP_LSH; s <= PP_RSH; s++) {
            pad_part_xy(&p[s], W, H, k, &x, &y);
            float e[4] = {x, y - 3 * k, 22 * k, 8 * k};
            pad_light(img, PAD_SEL_W, PAD_SEL_H, dist_ellipse, e);
        }
    } else {
        pad_part_xy(&p[PP_N], W, H, k, &x, &y), pad_part_xy(&p[PP_W], W, H, k, &x2, &y2);
        float c[5] = {x, y, x2, y2, p[PP_N].size * k * 0.85f};
        pad_light(img, PAD_SEL_W, PAD_SEL_H, dist_capsule, c);
    }
}
// The Details page's picture (PAD_ART_W x PAD_ART_H): what the game lights on its Pro Controller there, for both schemes
static void pad_detail(int art, uint8_t *img) {
    pad_unpack(k_pad_art[art], img);
    const PadPart *p = k_pad_parts[art];
    const float k = PAD_ART_K, W = PAD_ART_W, H = PAD_ART_H;
    float x, y;
    for (int s = PP_LSH; s <= PP_RSH; s++) {
        pad_part_xy(&p[s], W, H, k, &x, &y);
        float e[4] = {x, y - 3 * k, 22 * k, 8 * k};
        pad_yellow(img, PAD_ART_W, PAD_ART_H, dist_ellipse, e);
    }
    static const struct { int part; float r; } lit[] = {{PP_LSTICK, 0.7f}, {PP_DPAD, 0.6f}, {PP_FACE, 0.62f}, {PP_MINUS, 0.9f}, {PP_PLUS, 0.9f}};
    for (int i = 0; i < (int)(sizeof lit / sizeof *lit); i++) {
        pad_part_xy(&p[lit[i].part], W, H, k, &x, &y);
        float r = p[lit[i].part].size * k * lit[i].r, e[4] = {x, y, r, r};
        pad_yellow(img, PAD_ART_W, PAD_ART_H, dist_ellipse, e);
    }
}

// The Details page's lines (PAD_LINES_W x PAD_LINES_H, top row first): from where the game's labels are to our parts.
// The game's run level from the labels, then turn 45 degrees; a brown core with a light edge. The lines' image sits
// 91 left of the picture's and 19.9 above it (their quads).
typedef struct { float x, y; } Pt;
static float line_dist(const Pt *p, int n, float x, float y) {
    float d = 1e9f;
    for (int i = 0; i + 1 < n; i++) d = fminf(d, seg_dist(x, y, p[i].x, p[i].y, p[i + 1].x, p[i + 1].y));
    return d;
}
static void pad_lines(int art, uint8_t *img) {
    static const float core[3] = {60, 29, 3}, edge[3] = {175, 175, 174};
    const PadPart *p = k_pad_parts[art];
    const float k = PAD_ART_K, W = PAD_ART_W, H = PAD_ART_H, ox = 91, oy = 19.9f;
    float x, y;
    Pt L[8][5];
    int n[8] = {0}, nl = 0;
#define PART(i) (pad_part_xy(&p[i], W, H, k, &x, &y), x += ox, y += oy)
    // a label on the left at height ly to (tx, ty), coming from the left: level, 45 degrees, a short level end
#define FROM_LEFT(ly, tx, ty, bend) do { float dy = fabsf((ty) - (ly)), xa = (bend) > 0 ? (bend) : fmaxf(4, (tx) - 10 - dy); \
        L[nl][0] = (Pt){4, ly}, L[nl][1] = (Pt){xa, ly}, L[nl][2] = (Pt){xa + dy, ty}, L[nl][3] = (Pt){tx, ty}; n[nl++] = 4; } while (0)
#define FROM_RIGHT(ly, tx, ty) do { float dy = fabsf((ty) - (ly)), xa = fminf(648, (tx) + 10 + dy); \
        L[nl][0] = (Pt){648, ly}, L[nl][1] = (Pt){xa, ly}, L[nl][2] = (Pt){xa - dy, ty}, L[nl][3] = (Pt){tx, ty}; n[nl++] = 4; } while (0)
    PART(PP_LSH);  // (the shoulder's top: straight down from the label's line at 45 degrees)
    y -= 6 * k;
    L[nl][0] = (Pt){4, 5}, L[nl][1] = (Pt){fmaxf(4, x - (y - 5)), 5}, L[nl][2] = (Pt){x, y}, n[nl++] = 3;
    // (the stick's label is above the D-pad's; on the DualSense the stick is below the D-pad, so the stick's line turns
    // down before the controller and passes under the D-pad: the two cross once, left of the picture)
    float sx, sy, px0, py0;
    PART(PP_LSTICK), sx = x - p[PP_LSTICK].size * k * 0.7f - 1, sy = y;
    PART(PP_DPAD), px0 = x - p[PP_DPAD].size * k * 0.6f - 1, py0 = y;
    FROM_LEFT(123, sx, sy, sy > py0 ? 30 : 0);
    FROM_LEFT(202, px0, py0, 0);
    float mx, my, px, py;  // (the pause buttons: a bracket from the label above)
    PART(PP_MINUS), mx = x, my = y - p[PP_MINUS].size * k * 0.9f - 1;
    PART(PP_PLUS), px = x, py = y - p[PP_PLUS].size * k * 0.9f - 1;
    L[nl][0] = (Pt){mx, my}, L[nl][1] = (Pt){mx, 5}, L[nl][2] = (Pt){px, 5}, L[nl][3] = (Pt){px, py}, n[nl++] = 4;
    PART(PP_FACE);
    float r = p[PP_FACE].size * k * 0.62f + 1, fx = x, fy = y;
    {  // (the top two buttons: from the label at the top right, to the cluster's top left)
        float tx = fx - r * 0.7071f, ty = fy - r * 0.7071f, xa = fminf(648, tx + (ty - 6));
        L[nl][0] = (Pt){648, 6}, L[nl][1] = (Pt){xa, 6}, L[nl][2] = (Pt){tx, ty}, n[nl++] = 3;
    }
    FROM_RIGHT(96, fx + r, fy);
#undef PART
#undef FROM_LEFT
#undef FROM_RIGHT
    memset(img, 0, (size_t)PAD_LINES_W * PAD_LINES_H * 4);
    for (int yy = 0; yy < PAD_LINES_H; yy++)
        for (int xx = 0; xx < PAD_LINES_W; xx++) {
            float d = 1e9f;
            for (int i = 0; i < nl; i++) d = fminf(d, line_dist(L[i], n[i], xx + 0.5f, yy + 0.5f));
            float al = sat(3.6f - d), cc = sat(2.1f - d);  // (7 px across, the core 3)
            if (al <= 0) continue;
            uint8_t *o = img + ((size_t)yy * PAD_LINES_W + xx) * 4;
            for (int i = 0; i < 3; i++) o[i] = (uint8_t)(edge[i] + (core[i] - edge[i]) * cc + 0.5f);
            o[3] = (uint8_t)(al * 255 + 0.5f);
        }
}

// Our pictures into an atlas: Controller Selection's 7, or the Details page's pictures and lines (pl)
static void draw_one(const uint8_t *pic, int pw, int ph, uint32_t x0, uint32_t y0, uint8_t *img, uint8_t *dirty, uint32_t w, uint32_t h) {
    uint32_t bw = (w + 3) / 4;
    for (uint32_t y = 0; y < (uint32_t)ph + 4; y++)  // (the slot's blocks cleared, the picture drawn in them)
        for (uint32_t x = 0; x < (uint32_t)pw + 4; x++) {
            if (y0 + y >= h || x0 + x >= w) continue;
            uint8_t *o = img + ((size_t)(y0 + y) * w + x0 + x) * 4;
            if (x < (uint32_t)pw && y < (uint32_t)ph)  // (stored bottom row first)
                memcpy(o, pic + ((size_t)(ph - 1 - y) * pw + x) * 4, 4);
            dirty[((y0 + y) / 4) * bw + (x0 + x) / 4] = 1;
        }
}
static void draw_pads(const IconSheet *s, const PadLayout *pl, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    if (s->w != w || s->h != h) return;
    bool astc = s->format == 0x87;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    uint8_t *img = calloc((size_t)w * h, 4), *dirty = calloc((size_t)bw * bh, 1);
    uint8_t *pic = malloc((size_t)PAD_LINES_W * PAD_ART_H * 4);  // (the biggest)
    if (!img || !dirty || !pic) { free(img), free(dirty), free(pic); return; }
    if (!pl->pics && !pl->lines)
        for (int slot = 0; slot < 7; slot++) {
            float fx, fy;
            pad_picture(slot == 6 ? PAD_ART_KEYBOARD : slot / 2, slot % 2, pic);
            pad_slot_origin(slot, &fx, &fy);
            draw_one(pic, PAD_SEL_W, PAD_SEL_H, (uint32_t)fx, (uint32_t)fy, img, dirty, w, h);
        }
    for (int art = 0; art < 3; art++) {
        if (pl->pics) {
            pad_detail(art, pic);
            draw_one(pic, PAD_ART_W, PAD_ART_H, pl->pic_xy[art][0], pl->pic_xy[art][1], img, dirty, w, h);
        }
        if (pl->lines) {
            pad_lines(art, pic);
            draw_one(pic, PAD_LINES_W, PAD_LINES_H, pl->lines_xy[art][0], pl->lines_xy[art][1], img, dirty, w, h);
        }
    }
    int nd = encode_dirty(img, dirty, astc, blocks, w, h, row);
    static int nlog;
    if (nlog++ < 8) LOG("[texpatch] controller pictures: ours drawn (%ux%u atlas, %d blocks)\n", w, h, nd);
    free(img), free(dirty), free(pic);
}

static uint32_t index_at(const void *ib, int itype, uint32_t i) {
    return itype == 2 ? ((const uint32_t *)ib)[i] : itype == 1 ? ((const uint16_t *)ib)[i] : ((const uint8_t *)ib)[i];
}
// (the texture coordinates changed: where, what the game had there, what we wrote)
enum { PAD_UV_SLOTS = 4096 };
static struct { uint64_t addr; float orig[2], set[2]; } g_pad_uv[PAD_UV_SLOTS];

// A rectangle of the game's (x0, y0, x1, y1) moved to ours of size pw x ph at (ox, oy), centred: u, w in pixels
static bool pad_move(const float *r, float ox, float oy, float pw, float ph, float *u, float *w) {
    if (*u < r[0] - 0.5f || *u > r[2] + 0.5f || *w < r[1] - 0.5f || *w > r[3] + 0.5f) return false;
    *u = ox + (pw - (r[2] - r[0])) / 2 + (*u - r[0]), *w = oy + (ph - (r[3] - r[1])) / 2 + (*w - r[1]);
    return true;
}

void texpatch_pad_draw(int id, uint8_t *vb, uint32_t stride, uint32_t uv_off, const void *ib, int itype, uint32_t count, int32_t base) {
    extern int input_pad_picture(int player);  // runtime/hle/input.c
    const PadLayout *pl = &k_pad_layout[id - ID_PADS];
    const float aw = k_pads[id - ID_PADS].w, ah = k_pads[id - ID_PADS].h;
    int pics[2] = {input_pad_picture(0), input_pad_picture(1)};
    for (uint32_t i = 0; i < count && i < 4096; i++) {
        uint8_t *v = vb + (size_t)((int64_t)index_at(ib, itype, i) + base) * stride;
        float *uv = (float *)(v + uv_off), x = *(const float *)v;
        uint64_t a = (uint64_t)(uintptr_t)uv;
        uint32_t hs = (uint32_t)((a * 0x9E3779B97F4A7C15ull) >> 52) % PAD_UV_SLOTS, n = 0;
        while (g_pad_uv[hs].addr && g_pad_uv[hs].addr != a && n++ < PAD_UV_SLOTS) hs = (hs + 1) % PAD_UV_SLOTS;
        if (n >= PAD_UV_SLOTS) return;
        // its original coordinates: ours if we changed them and they still hold what we wrote, else what's there
        if (g_pad_uv[hs].addr != a || uv[0] != g_pad_uv[hs].set[0] || uv[1] != g_pad_uv[hs].set[1])
            g_pad_uv[hs].addr = a, g_pad_uv[hs].orig[0] = uv[0], g_pad_uv[hs].orig[1] = uv[1];
        float u = g_pad_uv[hs].orig[0] * aw, w = g_pad_uv[hs].orig[1] * ah, ox, oy;
        bool moved = false;
        if (!pl->pics && !pl->lines) {
            int pic = pics[x < 0 ? 0 : 1];  // (player 1's panel is on the left, player 2's on the right)
            for (int s = 0; pic && s < PAD_SCHEMES && !moved; s++) {
                pad_slot_origin(pic == 4 ? 6 : (pic - 1) * 2 + s, &ox, &oy);
                moved = pad_move(k_pro_rects[s], ox, oy, PAD_SEL_W, PAD_SEL_H, &u, &w);
            }
        } else if (pics[0] >= 1 && pics[0] <= 3) {  // (the Details page: player 1's; the keyboard keeps the game's)
            int k = pics[0] - 1;
            if (pl->pics) moved = pad_move(pl->pro_pic, pl->pic_xy[k][0], pl->pic_xy[k][1], PAD_ART_W, PAD_ART_H, &u, &w);
            if (pl->lines && !moved)
                moved = pad_move(pl->pro_lines, pl->lines_xy[k][0], pl->lines_xy[k][1], PAD_LINES_W, PAD_LINES_H, &u, &w);
        }
        float nu = moved ? u / aw : g_pad_uv[hs].orig[0], nv = moved ? w / ah : g_pad_uv[hs].orig[1];
        uv[0] = nu, uv[1] = nv;
        g_pad_uv[hs].set[0] = nu, g_pad_uv[hs].set[1] = nv;
    }
}

void texpatch_apply(int id, uint32_t lv, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row) {
    if (id >= ID_PADS && id < ID_PADS + NPADS) {
        if (!lv) draw_pads(&k_pads[id - ID_PADS], &k_pad_layout[id - ID_PADS], blocks, w, h, row);
        return;
    }
    if (id == ID_LETTERS) {
        if (letters_blue()) blue_letters(blocks, w, h, row);
        return;
    }
    if (id >= ID_ICONS && id < ID_ICONS + NICONS) {
        if (!lv && letters_blue()) blue_icons(id - ID_ICONS, blocks, w, h, row);
        if (g_settings.cheat_super) silver_heads(&k_icon_head_sheets[id - ID_ICONS], "HUD atlas", blocks, w, h, row);
        return;
    }
    if (id >= ID_HEADS && id < ID_HEADS + NHEADS) {
        if (g_settings.cheat_super) silver_heads(&k_head_sheets[id - ID_HEADS], "heads", blocks, w, h, row);
        return;
    }
    if (id < 0 || id >= NSHEETS || lv) return;
    const Sheet *s = &k_sheets[id];
    if (s->w != w || s->h != h) return;
    int style = prompt_style();
    bool any = false;
    for (int i = 0; i < s->nglyphs; i++) any |= restyled(s->glyphs[i].role, style);
    if (!any) return;  // (the game's own look)
    static pthread_once_t font_once = PTHREAD_ONCE_INIT;
    pthread_once(&font_once, load_font);
    bool srgb = true, astc = s->format == 0x87;
    uint32_t bw = (w + 3) / 4, bh = (h + 3) / 4;
    uint8_t *lin = malloc((size_t)bw * bh * 16), *img = malloc((size_t)w * h * 4), *dirty = calloc((size_t)bw * bh, 1);
    for (uint32_t y = 0; y < bh; y++) memcpy(lin + (size_t)y * bw * 16, blocks + (size_t)y * row, bw * 16);
    if (astc) astc_decode_ldr(lin, w, h, 4, 4, srgb, img);
    else bc_decode(BC3, lin, w, h, img);
    for (int i = 0; i < s->nglyphs; i++)
        if (restyled(s->glyphs[i].role, style)) relabel(img, (int)w, (int)h, &s->glyphs[i], s->div, style, dirty, (int)bw);
    int nd = encode_dirty(img, dirty, astc, blocks, w, h, row);
    static int nlog;
    static const char *const names[] = {"Nintendo", "Xbox", "PlayStation", "Xbox 360", "PlayStation 4", "PlayStation 3"};
    if (nlog++ < 16) LOG("[texpatch] %s: prompts redrawn (%s style, %d blocks)\n", s->name, names[style], nd);
    free(lin), free(img), free(dirty);
}
