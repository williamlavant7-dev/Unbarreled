// Cheats (the Cheats tab, runtime/ui/cheats.mm). dk3ds.Main.Update, the game's own once-a-frame MonoBehaviour, starts
// with a hook (tools/patches_dkcr.py HOOKS, hooks.c), so they write the game's state on its main thread between two
// of its frames, never while its code is in the middle of using it.
//
// The game's logic is its dk3ds code. dk3ds.Globals' static fields hold three of the developers' own switches:
// - g_invincibility_hack: KONGPlayer.ApplySoloDKOrSecondPlayerDamage (ApplySoloDKOrDiddyDamage in 1.0.0) lets a hit
//   through without taking hearts. An instant kill (a pit) still kills, so nothing gets stuck.
// - g_infinite_crash_guard: BaseCrashGuard.TryActivate saves a mine cart or rocket from a crash without using a
//   crash guard charge, or having one.
// - sUnlockAllForCheater: CExtrasGalleryUnlocks' Get*UnlockState find every concept art, music track, diorama and
//   movie unlocked. (The developers' CExtrasGalleryUnlocks.UnlockAllForCheater also marks them all new in the save;
//   only the switch is set here, so nothing is saved and switching it off locks them again.)
// Globals.gpGameState's CPlayerState keeps the player's items as counts, by NPlayerState.EItemType, each with the
// most the game allows, and a kept copy of the counts (mInventorySave) that RestoreInventory puts back whenever a level
// starts. Counts set here are saved with the rest, as the game's own are; an item given once goes in the copy too:
// - lives, banana coins and Cranky's items are kept at that most: one used now is back next frame, long before the
//   count could reach 0 (game over, an empty slot);
// - the DK Barrel's charge (PortableDiddyBarrel_Charges, what the item gives in a level) is kept, so its button
//   calls Diddy any time;
// - Mirror Mode: the level menu (IslandHUDLoadConfirmScreenUnityAdapter.IIHS_Activate) offers it to a player who
//   holds the award (Award_MirrorMode), which the game gives for beating it. "Unlock Mirror Mode" gives it now.
// - the Rare Orbs (Trophy_Key_1..8, one for each world's K level): the Golden Temple's door scene opens a slot for
//   each one the player holds (a ConditionalRelay per item) and the door once all 8 are in. Cranky sells them only in
//   Modern mode, once the door has stayed shut (IslandHUDShopScreenUnityAdapter.s_trophy_orb_visible). "Give all Rare
//   Orbs" gives them now.
// Game speed is Unity's time scale, which the game's code goes by (Time.deltaTime) and sets itself: 0 while paused,
// 1 after, and in some fades. What the game last set is multiplied by the speed. The two Time functions are called
// from here, with the hooked function's registers kept.
// All levels opens the world map's worlds, levels and paths with the map's own functions (open_map). What that lets a
// save reach out of order is handled with All levels off too: a level's opening scene that already played is skipped
// (drop_spent_unlock_scene), and DK is put on a world picked whose boss isn't beaten (finish_world_switch).
#include "../game_addresses.h"
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cpu.h"
#include "../hle.h"
#include "../rt.h"
#include "../settings.h"
#include "rambi_levels.h"

void wide_loading_screen(Cpu *c, uint64_t adapter);  // runtime/hle/wide_picture.c

void texpatch_set_mirror(bool on);  // runtime/nvn/texpatch.c (Blue KONG letters)

enum {  // NPlayerState.EItemType (the same in both versions)
    ITEM_BANANA_COIN = 1,
    ITEM_DK_BARREL_CHARGE = 6,  // PortableDiddyBarrel_Charges
    ITEM_LIFE = 11,
    ITEM_RARE_ORB_1 = 29,       // Trophy_Key_1 (the 8 Rare Orbs, 29-36)
    ITEM_MIRROR_AWARD = 54,     // Award_MirrorMode
    ITEM_MIRROR_MODE = 23,      // MirrorMode: had while a level is played in Mirror Mode (Globals.CGameStateIsInMirrorMode)
    ITEM_COUNT = 56,            // the item arrays' length in 1.0.0 (1.1.0's add Dixie's and Cranky's items)
};
// Cranky's items: Banana Juice (Shield), Squawks, Heart Boost, DK Barrel, Green Balloon, Crash Guard (and each one's
// second-player / Diddy slot)
static const int k_cranky_items[] = {18, 19, 20, 21, 22, 24, 25, 26, 27, 28};

bool g_cheat_unlock_mirror;  // (cheats.mm's button) give the Mirror Mode award once the player's state is there
bool g_cheat_give_orbs;      // (cheats.mm's button) give the Rare Orbs, the same way

static uint64_t rd64(uint64_t a) { return *(volatile uint64_t *)(uintptr_t)a; }

// An IL2CPP int[] with at least n elements (its length at +0x18, the elements from +0x20), or NULL
static volatile int32_t *int_array(uint64_t arr, uint64_t n) {
    if (!arr || rd64(arr + 0x18) < n) return NULL;
    return (volatile int32_t *)(uintptr_t)(arr + 0x20);
}

static void top_up(volatile int32_t *count, volatile int32_t *cap, int item) {
    int32_t most = cap[item];
    if (most > 0 && count[item] < most) count[item] = most;
}

static void give(volatile int32_t *count, volatile int32_t *kept, int item) {
    if (count[item] < 1) count[item] = 1;
    if (kept[item] < 1) kept[item] = 1;
}

// A game function called from the hook: x0.. and v0.. are dk3ds.Main.Update's arguments and the caller's, so every
// register comes back as it was. x0..x2 and s0 in; x0 out, and s0 in *ret.
static uint64_t call_game_r(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, uint64_t x2, float arg, float *ret) {
    uint64_t x[32], sp = c->sp, nzcv = c->nzcv;
    __uint128_t v[32];
    memcpy(x, c->x, sizeof x);
    memcpy(v, c->v, sizeof v);
    c->x[0] = x0;
    c->x[1] = x1;
    c->x[2] = x2;
    c->v[0] = 0;
    memcpy(&c->v[0], &arg, sizeof arg);
    guest_call(c, fn);
    uint64_t r = c->x[0];
    if (ret) memcpy(ret, &c->v[0], sizeof *ret);
    memcpy(c->x, x, sizeof x);
    memcpy(c->v, v, sizeof v);
    c->sp = sp;
    c->nzcv = nzcv;
    return r;
}
static float call_game(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, uint64_t x2, float arg) {
    float r;
    call_game_r(c, fn, x0, x1, x2, arg, &r);
    return r;
}
static uint64_t call_game_x(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, uint64_t x2) {
    return call_game_r(c, fn, x0, x1, x2, 0, NULL);
}

static void game_speed(Cpu *c) {
    static bool touched;
    static float game = 1, ours = -1;  // what the game last set; what this last set
    float speed = g_settings.cheat_speed / 100.0f;
    if (speed <= 0 || (speed == 1 && !touched)) return;
    float now = call_game(c, GA(TIME_GET_SCALE), 0, 0, 0, 0);
    if (now != ours) game = now;  // (the game set it since)
    float want = game * speed;
    if (now != want) {
        call_game(c, GA(TIME_SET_SCALE), 0, 0, 0, want);
        if (!touched || speed == 1) LOG("[cheats] game speed %d%%\n", g_settings.cheat_speed);
    }
    ours = want;
    touched = speed != 1;
}

// An IL2CPP class's static fields once its static constructor has run (the slot holds an odd tag until the game
// first uses the class), or 0
static uint64_t class_statics(uint64_t slot) {
    uint64_t klass = rd64(slot);
    if (!klass || (klass & 1) || !*(volatile uint32_t *)(uintptr_t)(klass + GA(CLASS_CCTOR_DONE))) return 0;
    return rd64(klass + GA(CLASS_STATICS));
}

uint64_t cheats_globals(void) { return class_statics(GA(GLOBALS_CLASS_SLOT)); }  // dk3ds.Globals (wide_picture.c)

static bool is_class(uint64_t obj, const char *name) {  // (Il2CppClass.name at +0x10)
    uint64_t klass = obj ? rd64(obj) : 0, n = klass ? rd64(klass + 0x10) : 0;
    return n && !strcmp((const char *)(uintptr_t)n, name);
}

static uint8_t rd8(uint64_t a) { return *(volatile uint8_t *)(uintptr_t)a; }

// The scripts (m_handler) of class cls among one of dk3ds.CMapManager's lists of IScriptObject: at most max, or -1
static int map_scripts(uint64_t mgr, uint64_t field, const char *cls, uint64_t *out, int max) {
    uint64_t list = rd64(mgr + field), items = list ? rd64(list + 0x10) : 0;
    int32_t n = items ? *(volatile int32_t *)(uintptr_t)(list + 0x18) : 0;
    if (n <= 0 || (uint64_t)n > rd64(items + 0x18)) return -1;
    int k = 0;
    for (int32_t i = 0; i < n && k < max; i++) {
        uint64_t obj = rd64(items + 0x20 + 8 * (uint64_t)i), s = obj ? rd64(obj + GA(SCRIPT_OBJECT_HANDLER)) : 0;
        if (is_class(s, cls)) out[k++] = s;
    }
    return k;
}

// All levels: on the world map, every world (CScriptIslandArea) and level (CScriptAreaNode, a secret one too) made
// available and every path (CScriptAreaPath) to them opened, as the map does without its animations. The levels' save
// records say so from then on, but the map works out its paths and worlds from the levels beaten each time it loads,
// so they're opened again each time.
static void open_map(Cpu *c) {
    uint64_t statics = class_statics(GA(MAP_MANAGER_CLASS_SLOT));
    uint64_t mgr = statics ? rd64(statics + GA(MAP_MANAGER_INSTANCE)) : 0;
    if (!mgr) return;
    static uint64_t worlds[64], nodes[256], paths[512];
    int nw = map_scripts(mgr, GA(MAP_ISLAND_AREAS), "CScriptIslandArea", worlds, 64);
    int nn = map_scripts(mgr, GA(MAP_AREA_NODES), "CScriptAreaNode", nodes, 256);
    int np = map_scripts(mgr, GA(MAP_AREA_PATHS), "CScriptAreaPath", paths, 512);
    if (nw <= 0 || nn <= 0 || np < 0) return;
    for (int i = 0; i < nw; i++)  // (once each world and level has taken its state from the save)
        if (!rd8(worlds[i] + GA(ISLAND_AREA_INITIALIZED))) return;
    for (int i = 0; i < nn; i++)
        if (!rd8(nodes[i] + GA(AREA_NODE_INITIALIZED))) return;
    int opened_worlds = 0, levels = 0, opened = 0;
    for (int i = 0; i < nw; i++) {
        if (rd8(worlds[i] + GA(ISLAND_AREA_AVAILABLE))) continue;
        call_game(c, GA(ISLAND_AREA_SET_AVAILABLE), worlds[i], 0, 0, 0);
        opened_worlds++;
    }
    for (int i = 0; i < nn; i++) {
        bool hidden = rd8(nodes[i] + GA(AREA_NODE_HIDDEN)), available = rd8(nodes[i] + GA(AREA_NODE_AVAILABLE));
        if (hidden)  // (a secret level, which the game reveals later)
            call_game(c, GA(AREA_NODE_SET_HIDDEN), nodes[i], 0, 0, 0);  // (hidden false, stateAction 0)
        if (!available) call_game(c, GA(AREA_NODE_SET_AVAILABLE_SILENTLY), nodes[i], 0, 0, 0);
        levels += hidden || !available;
    }
    for (int i = 0; i < np; i++) {  // (a padlocked one waits for a key from Cranky)
        if (!rd8(paths[i] + GA(AREA_PATH_LOCKED)) || rd8(paths[i] + GA(AREA_PATH_PADLOCKED))) continue;
        call_game(c, GA(AREA_PATH_UNLOCK), paths[i], 0, 0, 0);  // (stateAction 0: no effect or sound)
        opened++;
    }
    if (opened_worlds || levels || opened)
        LOG("[cheats] map opened: %d of %d worlds, %d of %d levels, %d of %d paths\n", opened_worlds, nw, levels, nn, opened,
            np);
}

enum {  // dk3ds script links (the same in both versions)
    SCRIPT_DATA_LINKS = 0x30,        // m_data's List of links
    LINK_STATE = 0x10,               // the sender's state that sends it (a 4CC)
    LINK_MESSAGE = 0x14,             // the message it sends (a 4CC)
    LINK_TO_HANDLER = 0x1c,          // sent to a handler of the link's own, not to objects
    GROUP_FIRST = 0x10,              // where a link goes: a ScriptObjectGroup, a run of the level's objects (shorts)
    GROUP_COUNT = 0x12,
    SCRIPT_OBJECTS_INSTANCE = 0x18,  // ScriptModule's static instance, and its List of the level's objects
    SCRIPT_OBJECTS_LIST = 0x10,
    STATE_IS07 = 0x49533037,         // 'IS07', which CMapManager.Ext_AIFSM_State_VictoryAnimation sends
    STATE_IS08 = 0x49533038,         // 'IS08': a world's links to its levels
    STATE_NEXT = 0x4e455854,         // 'NEXT', message 'ATCH': a world's link to the world after it
    MESSAGE_ATCH = 0x41544348,
    AREA_NODE_DATA = 0x10,           // CScriptAreaNode m_data, and its node type (ISAN_GetNodeType)
    AREA_NODE_TYPE = 0x14,
    NODE_FIRST = 0,                  // node types: a world's first level, its boss, the level of a world with only one
    NODE_BOSS = 2,
    NODE_ONLY = 7,
    ISLAND_STATE_ISLAND = 1,         // CMapManager.EIslandState kIslandState_Island: the view of all the worlds
};

// Element i of an IL2CPP List or array, or 0 when out of range
static uint64_t list_item(uint64_t list, int64_t i) {
    uint64_t items = list ? rd64(list + 0x10) : 0;
    int32_t n = items ? *(volatile int32_t *)(uintptr_t)(list + 0x18) : 0;
    return (i >= 0 && i < n && (uint64_t)i < rd64(items + 0x18)) ? rd64(items + 0x20 + 8 * (uint64_t)i) : 0;
}
static uint64_t array_item(uint64_t array, int64_t i) {
    return (array && i >= 0 && (uint64_t)i < rd64(array + 0x18)) ? rd64(array + 0x20 + 8 * (uint64_t)i) : 0;
}
static uint32_t rd32(uint64_t a) { return *(volatile uint32_t *)(uintptr_t)a; }

// The level's IScriptObjects that obj's links from its state `state` go to (with message `message`, or any when 0), in
// link order: how many (the first max of them in out), or -1 when a link goes somewhere this can't follow
static int script_links(uint64_t obj, uint32_t state, uint32_t message, uint64_t *out, int max) {
    uint64_t data = obj ? rd64(obj + GA(SCRIPT_OBJECT_DATA)) : 0, links = data ? rd64(data + SCRIPT_DATA_LINKS) : 0;
    uint64_t objects_statics = class_statics(GA(SCRIPT_OBJECTS_CLASS_SLOT));
    uint64_t objects_mgr = objects_statics ? rd64(objects_statics + SCRIPT_OBJECTS_INSTANCE) : 0;
    uint64_t objects = objects_mgr ? rd64(objects_mgr + SCRIPT_OBJECTS_LIST) : 0;
    if (!links || !objects) return -1;
    // (m_connection_target: an array, the first of this object's entries in it, and how many, one per link)
    uint64_t targets = rd64(obj + GA(SCRIPT_OBJECT_TARGETS));
    int32_t first_target = *(volatile int32_t *)(uintptr_t)(obj + GA(SCRIPT_OBJECT_TARGETS) + 8);
    int n = 0;
    for (int64_t i = 0;; i++) {
        uint64_t link = list_item(links, i);
        if (!link) break;
        if (rd32(link + LINK_STATE) != state || (message && rd32(link + LINK_MESSAGE) != message)) continue;
        uint64_t group = array_item(targets, first_target + i);
        if (rd8(link + LINK_TO_HANDLER) || !group) return -1;
        int16_t first = *(volatile int16_t *)(uintptr_t)(group + GROUP_FIRST);
        int16_t count = *(volatile int16_t *)(uintptr_t)(group + GROUP_COUNT);
        for (int k = 0; k < count; k++) {
            uint64_t o = list_item(objects, first + k);
            if (!o) return -1;
            if (n < max) out[n] = o;
            n++;
        }
    }
    return n;
}

// A level whose opening plays a scene (7-2: the Factory's smoke clears when 7-1 is first beaten) has the map wait for
// the scene's end before it takes input again. CMapManager.UnlockNextRecentlyUnlocked sets mVictoryAnimationRequest
// when the level plays one (ISAN_PlaysCinematic); the victory state then sends the level's IS07 links, which start the
// scene, and waits for the resume the scene sends when it ends. That scene also starts when DK walks onto a level
// behind the smoke, and then records itself as seen (a CScriptMemoryRelay, kept in the save) by turning its first relay
// off. All levels lets DK go there before 7-1 is beaten, so the first clear asks for a scene that can't start any more,
// and the map stops taking input on every load, with the cheat off too. When everything the level's IS07 links reach
// is inactive, the request is dropped: the map opens the level as it opens one without a scene.
static void drop_spent_unlock_scene(void) {
    uint64_t statics = class_statics(GA(MAP_MANAGER_CLASS_SLOT));
    uint64_t mgr = statics ? rd64(statics + GA(MAP_MANAGER_INSTANCE)) : 0;
    if (!mgr || !rd8(mgr + GA(MAP_VICTORY_ANIMATION_REQUEST))) return;
    uint64_t reached[256];
    int n = script_links(rd64(mgr + GA(MAP_UNLOCK_AREA_NODE)), STATE_IS07, 0, reached, 256);
    if (n <= 0 || n > 256) return;
    for (int i = 0; i < n; i++)
        if (rd8(reached[i] + GA(SCRIPT_OBJECT_ACTIVE))) return;
    *(volatile uint8_t *)(uintptr_t)(mgr + GA(MAP_VICTORY_ANIMATION_REQUEST)) = 0;
    LOG("[cheats] map: this level's opening scene already played, opening it without\n");
}

// A world's level of node type `type` that comes first in its IS08 links (CScriptIslandArea.ISIA_FindFirstAreaNodeByType),
// or 0
static uint64_t world_level(uint64_t world, int32_t type) {
    uint64_t levels[64];
    int n = script_links(world, STATE_IS08, 0, levels, 64);
    for (int i = 0; i < n && i < 64; i++) {
        uint64_t s = rd64(levels[i] + GA(SCRIPT_OBJECT_HANDLER));
        uint64_t data = is_class(s, "CScriptAreaNode") ? rd64(s + AREA_NODE_DATA) : 0;
        if (data && (int32_t)rd32(data + AREA_NODE_TYPE) == type) return levels[i];
    }
    return 0;
}

static uint64_t next_world(uint64_t world) {
    uint64_t next = 0;
    return script_links(world, STATE_NEXT, MESSAGE_ATCH, &next, 1) >= 1 ? next : 0;
}

// Picking a world in the view of all of them (CMapManager.SelectIslandArea -> MoveTokenToArea) puts DK on a level next
// to that world and has him walk the one path in. Back to an earlier world, he starts on the first level of the world
// after it and walks to the picked world's boss level, or, when its boss isn't beaten, to its first level. On to a
// later one, he starts on the boss level of the world before it and walks to its first level. Played in order, those
// paths are always there and open. All levels lets a save beat levels past a boss it hasn't beaten: then there's no
// such path (from the next world's first level to a first level), or it's still locked, the walk isn't found
// (CMapManager.Pathfind takes one path), and DK stays where he started, outside the world now shown, on every pick of
// that world, with the cheat off too. Right after such a pick (the map still showing all the worlds, its zoom asked
// for, no path to walk), DK is put on the level he was to walk to, as MoveTokenToArea does when it has no level to
// start from. The game's own code makes this choice, so it's finished here rather than changed there.
static void finish_world_switch(Cpu *c) {
    uint64_t statics = class_statics(GA(MAP_MANAGER_CLASS_SLOT));
    uint64_t mgr = statics ? rd64(statics + GA(MAP_MANAGER_INSTANCE)) : 0;
    if (!mgr || rd32(mgr + GA(MAP_ISLAND_STATE)) != ISLAND_STATE_ISLAND || !rd8(mgr + GA(MAP_ZOOM_REQUEST))) return;
    uint64_t world = rd64(mgr + GA(MAP_LAST_ZOOMED_AREA)), dk = rd64(mgr + GA(MAP_TOKEN_AREA_NODE));
    uint64_t path = rd64(mgr + GA(MAP_PATH));
    if (!world || !dk || !path || rd32(path + 0x18)) return;  // (List count: a walk on its way)
    uint64_t levels[64];
    int n = script_links(world, STATE_IS08, 0, levels, 64);
    if (n <= 0 || n > 64) return;
    for (int i = 0; i < n; i++)
        if (levels[i] == dk) return;  // (he's there)
    uint64_t to = 0, next = next_world(world);
    if (next && dk == world_level(next, NODE_FIRST)) {  // (back to an earlier world)
        uint64_t boss = world_level(world, NODE_BOSS), s = boss ? rd64(boss + GA(SCRIPT_OBJECT_HANDLER)) : 0;
        if (s && rd8(s + GA(AREA_NODE_COMPLETED))) to = boss;
    } else {  // (on to a later one: from the boss level of the world whose next world it is)
        bool from_before = false;
        uint64_t worlds = rd64(mgr + GA(MAP_ISLAND_AREAS));
        for (int64_t i = 0; !from_before; i++) {
            uint64_t w = list_item(worlds, i);
            if (!w) break;
            from_before = next_world(w) == world && dk == world_level(w, NODE_BOSS);
        }
        if (!from_before) return;
    }
    if (!to) to = world_level(world, NODE_FIRST);
    if (!to) to = world_level(world, NODE_ONLY);
    if (!to) return;
    call_game(c, GA(MAP_SET_CURRENT_AREA_NODE), mgr, to, 0, 0);
    call_game(c, GA(MAP_SET_TOKEN_AREA_NODE), mgr, to, 3, 0);  // (option 3, as MoveTokenToArea)
    LOG("[cheats] map: no path from where DK was to the world picked, putting him there\n");
}

// Always Rambi. In the levels that have him (1-3, 3-6, 6-5, 8-4) there's one Rambi, made by a generator when one of
// the level's Rambi crates breaks (RambiCrate.DieAndDeactivate sends its EXIT links on to it), who then registers as
// Globals.g_rambi. Every other level gets one too when the game starts with the cheat on: a copy of 1-3's, laid into
// the level's file inactive (runtime/hle/rambi_levels.c), woken here as a generator wakes the one it makes: his frame
// set to DK's, then the ACTV message, on which he registers himself. He's woken only while DK stands on the ground and
// rides nothing else (a mine cart, a rocket barrel).
// When the level starts (or the cheat is switched on), and when DK is back after losing a life, the crate nearest DK
// is broken where it stands (or the laid Rambi woken) and DK is put on Rambi as when he lands on him
// (CPlayerModuleMount.MountRider, the call FindRiders makes). A hit knocks DK off and Rambi runs, as in the game
// (CRambiController.DamageKnockback sets mShouldFlee); a moment later, once DK is on the ground, Rambi is put back
// under him. The grab button takes DK off him (KONGPlayer.Player_ForceDismount, the game's own dismount), to climb,
// hang on or go into a barrel: Rambi waits there, and DK gets back on by jumping on him; once DK has stood on the
// ground far from him for a moment, Rambi is put back under him. When the level takes DK off Rambi itself (a bonus
// room), Rambi isn't running and is hidden; when it takes Rambi away (a spawn point's m_delete_rambi, in 3-6), he isn't
// brought back after a lost life either, until DK breaks a crate himself.
// (basePlayer.mScriptData: the character type, 3 for Rambi; an IScriptObject frame: its translation;
// CPlayerController.mRambiController and CRambiController.mShouldFlee, the same on 1.0.0 and 1.1.0)
enum { PLAYER_DATA_TYPE = 0x18, CHARACTER_DK = 1, CHARACTER_RAMBI = 3, FRAME_TRANSLATION = 0x24, CONTROLLER_RAMBI = 0x78, RAMBI_FLEE = 0x30 };
#define MESSAGE_ACTIVATE 0x41435456u  // ACTV
#define RAMBI_FAR 16.0f               // (in the level's units: DK is about 1.5 high, the screen about 25 wide)

// fn(obj, frame) for a game function that takes an IScriptObject frame (48 bytes) by reference: a copy of from's,
// below the stack pointer
static void call_with_frame(Cpu *c, uint64_t fn, uint64_t obj, uint64_t from) {
    uint64_t sp = c->sp, frame = (sp - 0x100) & ~(uint64_t)15;
    memcpy((void *)(uintptr_t)frame, (const void *)(uintptr_t)from, 48);
    c->sp = frame;
    call_game_x(c, fn, obj, frame, 0);
    c->sp = sp;
}
static uint64_t call_game_x4(Cpu *c, uint64_t fn, uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3) {
    uint64_t was = c->x[3];
    c->x[3] = x3;
    uint64_t r = call_game_x(c, fn, x0, x1, x2);
    c->x[3] = was;
    return r;
}

// DK: the player of character type 1 (Diddy on his back is a player of his own, and so is Rambi); his IScriptObject
// in *iso
static uint64_t find_dk(uint64_t statics, uint64_t *iso) {
    uint64_t players = rd64(statics + GA(GLOBALS_PLAYERS));
    int32_t np = players ? *(volatile int32_t *)(uintptr_t)(players + 0x18) : 0;
    *iso = 0;
    for (int32_t i = 0; i < np && i < 8; i++) {
        uint64_t o = list_item(players, i), h = o ? rd64(o + GA(SCRIPT_OBJECT_HANDLER)) : 0;
        uint64_t data = h ? rd64(h + GA(PLAYER_DATA)) : 0;
        if (data && *(volatile int32_t *)(uintptr_t)(data + PLAYER_DATA_TYPE) == CHARACTER_DK) return *iso = o, h;
    }
    return 0;
}

// Super Kong look: the levels and the world map answer the game's "use the alternate player skin" question
// (IGameMode.IGM_UseAlternatePlayerSkin) as the Super Guide's game mode does. A player asks it as he is made
// (basePlayer.baseInit, BuildAlternateSkins) and DK, Diddy and Dixie then get the Super Guide's silver skin, fur
// included; given to a player already there (AddSkinFlag) only his model's own materials changed and the fur, which is
// most of what shows, stayed brown. So the switch shows from the next level, or the map.
static void alt_skin(Cpu *c, uint64_t fn) {
    if (g_settings.cheat_super) {
        c->x[0] = 1;
        return;
    }
    GuestFn own = dispatch_lookup(fn);
    if (!own) FATAL("no function at a game mode's IGM_UseAlternatePlayerSkin\n");
    own(c);
}
static void level_alt_skin(Cpu *c) { alt_skin(c, GA(LEVEL_ALT_SKIN)); }
// The HUD shows Super Kong's head (and on 1.1.0 the partner's Super Guide icon), and the hint pig's bubbles Super
// Kong, when the game mode's 4CC is the Super Guide's. Only those functions are told so: the levels' own 4CC stays
// for everything else.
// CharacterHealthPanel.ChangeToActiveHeadDisplay (x19 = the panel) shows m_superGuideHead for the Super Guide's 4CC on
// every panel. DK's (m_id 0) and 1.0.0's DK-with-Diddy panel (2) have a Super Kong head; Diddy's (1, player 2's in
// 2-player) has none and showed a white box.
// CharacterTypeSetter.SetForDiddy / SetForDixie (x19 = the setter) show DiddySGSprite (+0x68) / DixieSGSprite (+0x60)
// for it without checking there is one; player 2's panel in 2-player has none (a white box), so it's told only when
// that sprite is there.
static bool sprite_there(uint64_t s) { return s && rd64(s + 0x10); }  // (UnityEngine.Object m_CachedPtr: not destroyed)
static void level_game_type(Cpu *c) {
    uint64_t lr = c->x[30];
    bool head = lr >= GA(HUD_HEAD_FN) && lr < GA(HUD_HEAD_FN_END) && rd32(c->x[19] + 0x34) != 1;
    bool partner = lr >= GA(HUD_PARTNER_FN) && lr < GA(HUD_PARTNER_FN_END) &&
                   sprite_there(rd64(c->x[19] + (lr < GA(HUD_PARTNER_DIXIE_FN) ? 0x68 : 0x60)));
    bool hud = head || partner || (lr >= GA(HINT_HEAD_FN) && lr < GA(HINT_HEAD_FN_END));
    c->x[0] = g_settings.cheat_super && hud ? 0x5347474d /* 'SGMG' */ : 0x534e474c /* 'SNGL', the levels' own */;
}
static void map_alt_skin(Cpu *c) { alt_skin(c, GA(MAP_ALT_SKIN)); }
void cheats_init(void) {
    hle_override(GA(LEVEL_ALT_SKIN), level_alt_skin, "CSinglePlayerGameMode.IGM_UseAlternatePlayerSkin");
    hle_override(GA(MAP_ALT_SKIN), map_alt_skin, "CMapGameMode.IGM_UseAlternatePlayerSkin");
    hle_override(GA(LEVEL_GAME_TYPE), level_game_type, "CSinglePlayerGameMode.IGM_GetGameType4CC");
}

// The loading screen's Kongs wear the skin the level hands over (UnityCWorldTransManagerAdapter
// .SetLoadingScreenCharactersModels: 0 normal, 4 the Super Guide's); with Super Kong look on, a normal one is given
// the Super Guide's skin once the loading screen has set it up
enum { SKIN_SUPER_GUIDE = 4 };
static void super_loading_screen(Cpu *c, uint64_t statics) {
    uint64_t trans = rd64(statics + GA(GLOBALS_WORLD_TRANS)), adapter = trans ? rd64(trans + 0x10) : 0;
    for (uint64_t k = 0; adapter && k < GA(LOADING_MODEL_COUNT); k++) {
        uint64_t model = rd64(adapter + GA(LOADING_MODELS) + 8 * k);
        if (model && rd8(model + GA(MODEL_CURRENT_SKIN)) == 0) call_game_x(c, GA(MODEL_SET_SKIN), model, SKIN_SUPER_GUIDE, 0);
    }
    // The death screen's Kongs (the tiki swirl and balloon after a death) have their own models too, given a skin as the
    // screen begins (DeathTransitionModelsController.SetupFur: 0 normal, or 7); the Super Guide never dies, so they had
    // no Super Kong. A normal one is given the Super Guide's skin as with the loading screen.
    uint64_t death = class_statics(GA(DEATH_SCREEN_CLASS_SLOT)), manager = death ? rd64(death) : 0;
    uint64_t models = manager ? rd64(manager + 0x58) : 0;
    for (uint64_t k = 0; models && k < GA(LOADING_MODEL_COUNT); k++) {
        uint64_t model = rd64(models + GA(DEATH_SCREEN_MODELS) + 8 * k);
        if (model && rd8(model + GA(MODEL_CURRENT_SKIN)) == 0) call_game_x(c, GA(MODEL_SET_SKIN), model, SKIN_SUPER_GUIDE, 0);
    }
}

// A barrel cannon about to take Rambi with DK on him (BarrelCannon.CheckForPlayerGrab, runtime/hle/hooks.c) takes DK
// alone: DK is taken off him (the game's own dismount, as with the grab button) and the grab skipped, and the barrel
// takes DK and Diddy the next frame. Barrels aim their shots for a Kong: with Rambi in them the shot fell short (1-1's
// barrel after the DK pad and its row of barrels sent them round and round, 2-1's to the background never fired, 1-3's
// sent them off the top of the screen). Rambi waits, and is put back under DK once DK lands far from him.
bool cheats_barrel_grab(Cpu *c, uint64_t player) {
    uint64_t statics = g_settings.cheat_rambi ? class_statics(GA(GLOBALS_CLASS_SLOT)) : 0, dk_iso;
    uint64_t dk = statics && player ? find_dk(statics, &dk_iso) : 0;
    uint64_t data = dk ? rd64(player + GA(PLAYER_DATA)) : 0;
    if (!data || *(volatile int32_t *)(uintptr_t)(data + PLAYER_DATA_TYPE) != CHARACTER_RAMBI ||
        call_game_x(c, GA(PLAYER_GET_MASTER), dk, 0, 0) != player)
        return false;
    call_game_x(c, GA(PLAYER_FORCE_DISMOUNT), dk, 0, 0);
    float *at = (float *)(uintptr_t)(dk_iso + GA(SCRIPT_OBJECT_FRAME) + FRAME_TRANSLATION);
    LOG("[cheats] Always Rambi: DK got off for a barrel at %.1f %.1f\n", at[0], at[1]);
    return true;
}

static void always_rambi(Cpu *c, uint64_t statics, bool start) {
    static int32_t last_n;  // the level's script objects: how many, and for how many frames the same
    static int still, off;  // (off: frames DK has been off Rambi)
    static bool want;       // a crate to break (or the laid Rambi to wake)
    static bool fresh;      // Rambi made, DK not on him yet
    static bool taken;      // the level took Rambi away itself
    static bool dk_was_alive, grab_was;
    static uint64_t had;    // Globals.g_rambi the frame before
    static uint64_t laid;   // the level's laid Rambi (an IScriptObject), once looked for (1: none)
    if (start) last_n = 0, dk_was_alive = false, had = 0;
    uint64_t objects_statics = class_statics(GA(SCRIPT_OBJECTS_CLASS_SLOT));
    uint64_t mgr = objects_statics ? rd64(objects_statics + SCRIPT_OBJECTS_INSTANCE) : 0;
    uint64_t objects = mgr ? rd64(mgr + SCRIPT_OBJECTS_LIST) : 0;
    int32_t n = objects ? *(volatile int32_t *)(uintptr_t)(objects + 0x18) : 0;
    // (a level's objects load over several frames once DK is in, the crate before the generator that makes Rambi:
    // the list must have stopped growing)
    if (n != last_n) {
        if (!last_n) want = true, taken = false;
        last_n = n, still = 0, laid = 0;
    } else if (still < 1000) {
        still++;
    }
    uint64_t dk_iso, dk = find_dk(statics, &dk_iso);
    bool alive = dk && rd8(dk + GA(PLAYER_ALIVE));
    if (alive && !dk_was_alive) want = !taken;
    dk_was_alive = alive;
    if (!alive) {
        off = 0, had = 0;
        return;
    }
    uint64_t dk_ctl = rd64(dk + GA(PLAYER_CONTROLLER));
    bool grab = dk_ctl && rd8(dk_ctl + GA(CONTROLLER_GRAB_HELD)), grabbed = grab && !grab_was;
    grab_was = grab;
    uint64_t master = call_game_x(c, GA(PLAYER_GET_MASTER), dk, 0, 0);  // (what DK rides: Rambi, a cart, a rocket)
    float *dk_at = (float *)(uintptr_t)(dk_iso + GA(SCRIPT_OBJECT_FRAME) + FRAME_TRANSLATION);
    uint64_t rambi_iso = rd64(statics + GA(GLOBALS_RAMBI));
    if (rambi_iso) taken = false;
    else if (had) taken = true;
    had = rambi_iso;
    if (!rambi_iso) {
        off = 0;
        if (!want || still < 30) return;
        if (!laid) {
            uint64_t best = 0, best_iso = 0;
            float best_d = 0;
            for (int32_t i = 0; i < n; i++) {
                uint64_t o = list_item(objects, i), crate = o ? rd64(o + GA(SCRIPT_OBJECT_HANDLER)) : 0;
                if (o && rd32(o + GA(SCRIPT_OBJECT_EDITOR_ID)) == RAMBI_LAID_ID) laid = o;
                if (!crate || !is_class(crate, "RambiCrate") || !rd8(crate + GA(RAMBI_CRATE_ALIVE))) continue;
                float *at = (float *)(uintptr_t)(o + GA(SCRIPT_OBJECT_FRAME) + FRAME_TRANSLATION);
                float d = fabsf(at[0] - dk_at[0]) + fabsf(at[1] - dk_at[1]);
                if (!best || d < best_d) best = crate, best_iso = o, best_d = d;
            }
            if (best) {
                want = false, laid = 0;
                LOG("[cheats] Always Rambi: crate %08x broken\n", rd32(best_iso + GA(SCRIPT_OBJECT_EDITOR_ID)));
                call_game_x(c, GA(RAMBI_CRATE_DIE), best, 0, 0);
                off = 60, fresh = true;  // (DK goes on him as soon as he's there)
                return;
            }
            if (!laid) laid = 1;
        }
        if (laid == 1) { want = false; return; }
        // the laid Rambi: woken once DK stands on the ground, riding nothing (not in a cart, a rocket or a barrel)
        if (master || !(call_game_x(c, GA(PLAYER_IS_ON_GROUND), dk, 0, 0) & 1)) return;
        want = false;
        call_with_frame(c, GA(SCRIPT_OBJECT_SET_FRAME), laid, dk_iso + GA(SCRIPT_OBJECT_FRAME));
        call_game_x4(c, GA(SCRIPT_OBJECT_MESSAGE), laid, MESSAGE_ACTIVATE, laid, laid);
        LOG("[cheats] Always Rambi: Rambi woken at %.1f %.1f\n", dk_at[0], dk_at[1]);
        off = 60, fresh = true;
        return;
    }
    if (want) fresh = true, want = false;  // (DK back after losing a life, and Rambi still there)
    uint64_t rambi = rd64(rambi_iso + GA(SCRIPT_OBJECT_HANDLER));
    uint64_t mount = rambi ? rd64(rambi + GA(PLAYER_MOUNT_MODULE)) : 0;
    if (!mount || !rd8(rambi + GA(PLAYER_ALIVE)) || !rd8(rambi_iso + GA(SCRIPT_OBJECT_ACTIVE))) return;  // (or hidden)
    uint64_t ctl = rd64(rambi + GA(PLAYER_CONTROLLER)), rc = ctl ? rd64(ctl + CONTROLLER_RAMBI) : 0;
    if (call_game_x(c, GA(MOUNT_HAS_ANY_RIDER), mount, 0, 0) & 1) {
        off = 0, fresh = false;
        if (grabbed && master == rambi) {
            call_game_x(c, GA(PLAYER_FORCE_DISMOUNT), dk, 0, 0);
            LOG("[cheats] Always Rambi: DK got off at %.1f %.1f\n", dk_at[0], dk_at[1]);
        }
        return;
    }
    bool ground = call_game_x(c, GA(PLAYER_IS_ON_GROUND), dk, 0, 0) & 1;
    if (!fresh && !(rc && rd8(rc + RAMBI_FLEE))) {  // (waiting where DK got off him: put back once DK is far from him)
        float *at = (float *)(uintptr_t)(rambi_iso + GA(SCRIPT_OBJECT_FRAME) + FRAME_TRANSLATION);
        if (master || !ground || (fabsf(at[0] - dk_at[0]) < RAMBI_FAR && fabsf(at[1] - dk_at[1]) < RAMBI_FAR)) {
            off = 0;
            return;
        }
    }
    if (++off < 90 || !ground || master) return;
    off = 60;  // (again in half a second if he hasn't taken DK)
    call_with_frame(c, GA(PLAYER_TELEPORT), rambi, dk_iso + GA(SCRIPT_OBJECT_FRAME));  // (basePlayer.Teleport)
    call_game_x(c, GA(MOUNT_RIDER), mount, dk, 1);
    LOG("[cheats] Always Rambi: DK put on Rambi at %.1f %.1f\n", dk_at[0], dk_at[1]);
}

void cheats_frame(Cpu *c) {
    static bool env_read;  // (test) LARECOMP_CHEATS: those on (not saved; docs/debug-hooks.md)
    if (!env_read) {
        const char *e = getenv("LARECOMP_CHEATS");
        env_read = true;
        if (e) {
            g_settings.cheat_invincible |= strstr(e, "invincible") != NULL;
            g_settings.cheat_lives |= strstr(e, "lives") != NULL;
            g_settings.cheat_coins |= strstr(e, "coins") != NULL;
            g_settings.cheat_items |= strstr(e, "items") != NULL;
            g_settings.cheat_crash_guard |= strstr(e, "crashguard") != NULL;
            g_settings.cheat_diddy |= strstr(e, "diddy") != NULL;
            g_settings.cheat_extras |= strstr(e, "extras") != NULL;
            g_cheat_unlock_mirror |= strstr(e, "mirror") != NULL;
            g_cheat_give_orbs |= strstr(e, "orbs") != NULL;
            g_settings.cheat_levels |= strstr(e, "levels") != NULL;
            g_settings.cheat_rambi |= strstr(e, "rambi") != NULL;
            g_settings.cheat_super |= strstr(e, "super") != NULL;
            const char *s = strstr(e, "speed");  // speed<percent>
            if (s) g_settings.cheat_speed = atoi(s + 5);
        }
    }
    uint64_t statics = class_statics(GA(GLOBALS_CLASS_SLOT));  // dk3ds.Globals
    if (!statics) return;
    if (g_settings.blue_letters) {  // (Blue KONG letters, runtime/nvn/texpatch.c: the game's own Mirror Mode check)
        uint64_t profile = rd64(statics + GA(GLOBALS_PROFILE));
        uint64_t player = profile ? rd64(profile + GA(PROFILE_PLAYER_STATE)) : 0;
        volatile int32_t *count = player ? int_array(rd64(player + GA(PLAYER_INV_COUNT)), ITEM_COUNT) : NULL;
        texpatch_set_mirror(count && count[ITEM_MIRROR_MODE] > 0);
    }
    const struct { uint64_t field; bool on; const char *name; } switches[] = {
        {GA(GLOBALS_INVINCIBLE), g_settings.cheat_invincible, "invincible"},
        {GA(GLOBALS_CRASH_GUARD), g_settings.cheat_crash_guard, "infinite crash guard"},
        {GA(GLOBALS_UNLOCK_EXTRAS), g_settings.cheat_extras, "all extras"},
    };
    for (size_t i = 0; i < sizeof switches / sizeof *switches; i++) {
        volatile uint8_t *b = (volatile uint8_t *)(uintptr_t)(statics + switches[i].field);
        if (*b != switches[i].on) {
            *b = switches[i].on;
            LOG("[cheats] %s %s\n", switches[i].name, switches[i].on ? "on" : "off");
        }
    }
    game_speed(c);
    drop_spent_unlock_scene();  // (whether All levels is on or not: the save keeps the scene seen)
    finish_world_switch(c);     // (the same: the save keeps the levels beaten out of order)
    if (g_settings.cheat_levels) open_map(c);
    uint64_t trans = rd64(statics + GA(GLOBALS_WORLD_TRANS));
    wide_loading_screen(c, trans ? rd64(trans + 0x10) : 0);
    static bool rambi_was;
    if (g_settings.cheat_rambi) always_rambi(c, statics, !rambi_was);
    rambi_was = g_settings.cheat_rambi;
    if (g_settings.cheat_super) super_loading_screen(c, statics);
    static int log_items = -1;  // (debug) LARECOMP_CHEATS_LOG=1: log the item counts when they change
    if (log_items < 0) log_items = ENV("LARECOMP_CHEATS_LOG") != NULL;
    if (!g_settings.cheat_lives && !g_settings.cheat_coins && !g_settings.cheat_items && !g_settings.cheat_diddy &&
        !g_cheat_unlock_mirror && !g_cheat_give_orbs && !log_items)
        return;
    uint64_t profile = rd64(statics + GA(GLOBALS_PROFILE));
    uint64_t player = profile ? rd64(profile + GA(PROFILE_PLAYER_STATE)) : 0;
    if (!player) return;
    volatile int32_t *count = int_array(rd64(player + GA(PLAYER_INV_COUNT)), ITEM_COUNT);
    volatile int32_t *cap = int_array(rd64(player + GA(PLAYER_INV_CAPACITY)), ITEM_COUNT);
    volatile int32_t *kept = int_array(rd64(player + GA(PLAYER_INV_KEPT)), ITEM_COUNT);
    if (!count || !cap || !kept) return;
    if (log_items) {
        static int32_t seen[ITEM_COUNT];
        static bool any;
        if (!any || memcmp(seen, (const int32_t *)count, sizeof seen)) {
            any = true;
            memcpy(seen, (const int32_t *)count, sizeof seen);
            char line[1024];
            int n = 0;
            for (int i = 0; i < ITEM_COUNT; i++)
                if (seen[i] || cap[i]) n += snprintf(line + n, sizeof line - (size_t)n, " %d:%d/%d", i, (int)seen[i], (int)cap[i]);
            LOG("[cheats] items (item:count/most):%s\n", line);
        }
    }
    if (g_settings.cheat_lives) top_up(count, cap, ITEM_LIFE);
    if (g_settings.cheat_coins) top_up(count, cap, ITEM_BANANA_COIN);
    if (g_settings.cheat_items)
        for (size_t i = 0; i < sizeof k_cranky_items / sizeof *k_cranky_items; i++) top_up(count, cap, k_cranky_items[i]);
    if (g_settings.cheat_diddy) top_up(count, cap, ITEM_DK_BARREL_CHARGE);
    if (g_cheat_unlock_mirror) {
        g_cheat_unlock_mirror = false;
        give(count, kept, ITEM_MIRROR_AWARD);
        LOG("[cheats] Mirror Mode unlocked\n");
    }
    if (g_cheat_give_orbs) {
        g_cheat_give_orbs = false;
        for (int i = 0; i < 8; i++) give(count, kept, ITEM_RARE_ORB_1 + i);
        LOG("[cheats] Rare Orbs given\n");
    }
}
