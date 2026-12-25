// Always Rambi in every level (Cheats > Player): 1-3's Rambi laid into the other levels' scene files as the game reads
// them, made at start from the player's own files. Only with the cheat on: with it off nothing here runs and every
// file is the game's own. (runtime/hle/cheats.c wakes him under DK.)
//
// A level is a Unity scene file (Data/levelN: SerializedFile version 22, no type trees). Its objects are the 3DS
// engine's script objects (dk3ds.IScriptObject, a MonoBehaviour on a GameObject). 1-3 (level18) has a Rambi a
// generator copies when his crate breaks: a KONG script object on a tree of 53 GameObjects and 75 components (his
// model, skeleton, Animator, KongUnityProxy). Laid into a level are:
// - those 128 objects, with new path IDs after the file's last. Their links (PPtrs: a file index, 0 for this file, and
//   a path ID) to each other get the new path IDs, and their links to other files those files' places in this one's
//   list (sharedassets18.assets, his model, is added where it's missing). With no type trees nothing marks a link:
//   they're found by comparing 1-3's copy with 3-6's (level36), the same tree in another file, where a link points at
//   the same object (by its place in the tree) or at the same object of the same other file, and other data has the
//   same bytes. A link whose file has the same index in both copies looks just like data that happens to read as one,
//   unless 6-5's copy (level57, its files in another order) has it under another index: else it's left as it is, and
//   a level that has another file at that index gets no Rambi;
// - the script object with its own editor id (RAMBI_LAID_ID), inactive and not deleted (1-3's is deleted: the
//   generator makes the live one), and only its connections to itself (the others go to 1-3's own camera shakers,
//   rumbles and relays);
// - the level's lists of its objects: LevelMain's (a group of one more on layer 0, the KONG count and the object count
//   one more), WorldResFactory's id -> object map, and the WorldDataAsset's animation sets, Rambi's and the Kongs'
//   riding him, from 1-3's (without those the level stops loading: "Get world GetCharAnimationData is null");
// - the Kongs' own script objects: their animation sets the ones for riding him, as 1-3's Kongs have (with their own,
//   DK lies flat on his back or slides off it). The riding sets add to the Kongs' own, which stay in the list;
// - the level's spike zones: triggers dealing hazard damage to every player (or, as 3-5's floor spikes, damage of the
//   first type, on a flat strip), which hurt Rambi too and knock DK off him. Rambi's own levels' thorns have zones that
//   leave out Rambi with DK on him, and so do these. Zones that kill are left as they are;
// - the floor spikes he can break, as in 1-3: an actor drawing them and a zone around them that breaks them when he
//   runs in. The spikes are the level's static-batched scenery (art with "spike" in its material's name over a flat
//   spike zone): their slots of the batch move to the actor's model, one copied from 1-3's thorns. The zone (1-3's
//   too) turns off the actor and the spike zones under it. Spike zones another object turns on or off (moving or
//   timed spikes) and art that doesn't cover them are left alone, and most levels have none he can break;
// - 1-3's break effect for those spikes: its effect proxy (EFCT, a pool of copies) and the generator the actor's death
//   starts (GENR, without 1-3's sound: it crashes outside 1-3), and the particle emitters the effect draws added to the
//   level's own particle table and pool (in its sharedassetsN.assets: the WorldDataAsset's links moved to the copies
//   laid into the level). The level's asset file gets 1-3's file in its list where it's missing (build_assets).
// The changed objects are written again after the copies; the file's own bytes stay as they are, behind its grown
// metadata. Only the metadata and the added bytes are kept, for the level being read; they're made again each time
// another one is. The spikes are made only then (a level's size is set at start, so its room for them is kept: if they
// don't fit the level gets Rambi without them). Levels with mine carts or rocket barrels get no Rambi.
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif

#include "../game_addresses.h"
#include "../rt.h"
#include "rambi_levels.h"

#ifndef O_BINARY
#define O_BINARY 0
#endif

enum {
    SRC_LEVEL = 18, SRC_ID = 0x08000056,      // 1-3's Rambi (the same ids in both releases)
    CHECK_LEVEL = 36, CHECK_ID = 0x080004e5,  // 3-6's
    THIRD_LEVEL = 57, THIRD_ID = 0x0c00031b,  // 6-5's
    ISO_TYPE = 44, ISO_ID = 52, ISO_ACTIVE = 64, ISO_DELETED = 68, ISO_CONNECTIONS = 88, CONNECTION = 28,
    MB_SCRIPT = 16,      // a MonoBehaviour's m_Script (after m_GameObject and m_Enabled)
    TRANSFORM_KIDS = 52, // Transform.m_Children (after m_GameObject, rotation, position and scale)
    WRF_KEYS = 56,       // WorldResFactory.m_Keys
    TREE_MAX = 256,
    MB_NAME = 28,        // a MonoBehaviour's m_Name (LevelMain's m_WorldID follows it)
    CID_GAME_OBJECT = 1, CID_TRANSFORM = 4, CID_MESH_RENDERER = 23, CID_SKINNED_MESH_RENDERER = 137, CID_MATERIAL = 21,
};
#define FOURCC_KONG 0x4b4f4e47u
enum { KONG_MIN = 1024 };  // (bytes: the Kongs' script objects are 1348 to 1796)
// A TriggerProxy: after m_Name, its m_Object (a PPtr) and m_Data (TriggerScriptData: shape_type, player_scalar,
// force_field, detection_flags, effect_flags, ..., damage_info, a managed reference to a DamageScriptData)
enum { ZONE_DETECTION = 40, ZONE_EFFECTS = 44, ZONE_DAMAGE = 68 };
enum {
    DAMAGE_AI = 0, DAMAGE_HAZARD = 2,  // NDamageType.EDamageType kDamageType_Ai, kDamageType_Hazard
    ZONE_PLAYERS = 0x1,          // Trigger.DetectionFlags: every player (Rambi too)
    ZONE_NOT_RIDING = 0x40000,   // players, but not Rambi with DK on him (1-3's, 3-6's and 6-5's thorns)
    ZONE_SPIKES = 0x80,          // the effect flags of 1-3's thorn zones and of most spike zones (others can kill)
};
// Silhouette levels (the game's WorldIDExt.IsSilhouetteLevelID: 1-4, 7-1 and 8-4) draw their characters black with
// materials of their own: 8-4's Rambi is 1-3's with his materials' "_silho" copies, in 8-4's own asset file, and his
// model's m_UseSilhoColor on (mrModelObject.SetSilhoColor). The copy laid into 1-4 and 7-1 takes both.
static bool silhouette_world(int32_t id) { return id == 0x0f || id == 0x40 || id == 0x4f; }
#define SILHO_FILE "sharedassets74.assets"
#define SILHO_SUFFIX "_silho"
// the WorldDataAsset's animation sets (CharAnimationDataNames' hashes): rambi_player_main_rambi, dk_main_dk_rambi,
// diddy_kong_main_diddy_rambi, dixie_kong_main_dixie_rambi (Dixie's only from 1.1.0); the first two must be there
static const uint32_t k_sets[4] = {2221108892u, 84401588u, 1022746180u, 3620361210u};
// The Kongs' own animation sets (CharacterAnimationSet.character_info: a hash of the WorldDataAsset's list) and the
// ones for riding Rambi. In a silhouette level they're 8-4's (in SILHO_FILE, from 8-4's list). Others stay: the
// rocket barrel's and the mine cart's levels have sets of their own.
enum { SILHO_LEVEL = 74 };
static const uint32_t k_silho_sets[3] = {0x6fd0c8f5u, 0xe5ef19bcu, 0x80c38f72u};
static const struct { uint32_t own, riding; } k_riders[] = {
    {0x136488aeu, 0x0507ddb4u},  // dk_main_dk -> dk_main_dk_rambi (k_sets[1])
    {0x63dc5330u, 0x3cf5de44u},  // diddy_kong_main_diddy_kong -> diddy_kong_main_diddy_rambi
    {0x9a674ebau, 0xd7ca53fau},  // dixie_kong_main_dixie_kong -> dixie_kong_main_dixie_rambi
    {0x7a54b467u, 0x6fd0c8f5u},  // dk_main_dk_sillhouette -> dk_main_dk_rambi_silhouette (k_silho_sets[0])
    {0x7ec95800u, 0xe5ef19bcu},  // diddy_kong_main_silhouette -> diddy_kong_main_diddy_silho
    {0x48b8c0c5u, 0x80c38f72u},  // dixie_kong_main_silhouette -> dixie_kong_main_dixie_silho
};

// The levels: every scene from 1-K (level6) to 9-8 (level86) but Rambi's own (1-3, 3-6, 6-5, 8-4), the bosses' (their
// opening scenes walk DK in) and the Golden Temple's cloud scene (not a level). The same scenes in both releases.
static bool wanted(int n) {
    static const int skip[] = {15, 18, 22, 30, 36, 37, 43, 52, 57, 61, 70, 74, 78};
    if (n < 6 || n > 86) return false;
    for (size_t i = 0; i < sizeof skip / sizeof *skip; i++)
        if (n == skip[i]) return false;
    return true;
}

// ------------------------------------------------------------------ reading and writing
typedef struct { const uint8_t *b; size_t n, o; bool bad; } Rd;
static void rd_need(Rd *r, size_t k) {
    if (r->o + k > r->n) r->bad = true, r->o = r->n;
}
static uint32_t rd32(Rd *r) {
    uint32_t v = 0;
    rd_need(r, 4);
    if (!r->bad) memcpy(&v, r->b + r->o, 4), r->o += 4;
    return v;
}
static uint64_t rd64(Rd *r) {
    uint64_t v = 0;
    rd_need(r, 8);
    if (!r->bad) memcpy(&v, r->b + r->o, 8), r->o += 8;
    return v;
}
static uint8_t rd8(Rd *r) {
    rd_need(r, 1);
    return r->bad ? 0 : r->b[r->o++];
}
static void rd_skip(Rd *r, size_t k) {
    rd_need(r, k);
    if (!r->bad) r->o += k;
}
static void rd_align(Rd *r) {  // (4, from the metadata's start: 16-aligned in the file)
    size_t o = (r->o + 3) & ~(size_t)3;
    if (o > r->n) r->bad = true;
    r->o = o > r->n ? r->n : o;
}
static void rd_cstr(Rd *r) {
    const uint8_t *z = r->bad ? NULL : memchr(r->b + r->o, 0, r->n - r->o);
    if (!z) r->bad = true, r->o = r->n;
    else r->o = (size_t)(z - r->b) + 1;
}
static const char *rd_str(Rd *r, uint32_t *len) {  // a serialized string (length, bytes, aligned)
    *len = rd32(r);
    rd_need(r, *len);
    if (r->bad) return "";
    const char *s = (const char *)r->b + r->o;
    r->o += *len;
    rd_align(r);
    return s;
}
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int64_t get64(const uint8_t *p) { int64_t v; memcpy(&v, p, 8); return v; }
static void set32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void set64(uint8_t *p, int64_t v) { memcpy(p, &v, 8); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }
static void set_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v; }
static void set_be64(uint8_t *p, uint64_t v) { set_be32(p, (uint32_t)(v >> 32)), set_be32(p + 4, (uint32_t)v); }

typedef struct { uint8_t *b; size_t n, cap; } Buf;
static void put(Buf *w, const void *p, size_t k) {
    if (w->n + k > w->cap) w->b = realloc(w->b, w->cap = (w->n + k) * 2 + 4096);
    if (p) memcpy(w->b + w->n, p, k);
    else memset(w->b + w->n, 0, k);
    w->n += k;
}
static void put32(Buf *w, uint32_t v) { put(w, &v, 4); }
static void put64(Buf *w, int64_t v) { put(w, &v, 8); }
static void put_align(Buf *w, size_t a) { put(w, NULL, ((w->n + a - 1) & ~(a - 1)) - w->n); }

// ------------------------------------------------------------------ a SerializedFile's metadata
typedef struct { int32_t cid; int16_t sti; uint32_t at, len; } SfType;  // at, len: its bytes in the metadata
typedef struct { int64_t pid, start; uint32_t size; int32_t type; } SfObj;
typedef struct { int32_t file; int64_t lid; } SfScript;
typedef struct { uint32_t at, len; const char *name; } SfExt;  // name: the path's last part, in the metadata
typedef struct {
    int fd;
    uint8_t hdr[0x30];
    uint8_t *meta;
    uint32_t meta_len, prefix_len, ext_at, tail_at;  // prefix: Unity's version, the platform, no type trees; ext_at:
                                                     // the externals (after their count); tail: ref types, user info
    SfType *types;
    SfObj *objs;
    SfScript *scripts;
    SfExt *ext;
    int ntypes, nobjs, nscripts, next;
    uint64_t data_off, size;
    uint8_t *mem;  // its objects' bytes, where read at once (NULL: read as needed)
} Sf;

static void sf_close(Sf *f) {
    if (f->fd >= 0) close(f->fd);
    free(f->meta), free(f->types), free(f->objs), free(f->scripts), free(f->ext), free(f->mem);
    memset(f, 0, sizeof *f);
    f->fd = -1;
}

static bool sf_open(Sf *f, const char *path) {
    memset(f, 0, sizeof *f);
    f->fd = open(path, O_RDONLY | O_BINARY);
    struct stat st;
    if (f->fd < 0 || fstat(f->fd, &st) || pread(f->fd, f->hdr, 0x30, 0) != 0x30) goto bad;
    if (be32(f->hdr + 8) != 22 || f->hdr[0x10] != 0) goto bad;  // (version 22, little-endian)
    f->meta_len = be32(f->hdr + 0x14), f->size = be64(f->hdr + 0x18), f->data_off = be64(f->hdr + 0x20);
    if (!f->meta_len || f->meta_len > 64u << 20 || f->data_off < 0x30ull + f->meta_len || f->data_off > f->size ||
        f->size != (uint64_t)st.st_size)
        goto bad;
    f->meta = malloc(f->meta_len);
    if (pread(f->fd, f->meta, f->meta_len, 0x30) != (ssize_t)f->meta_len) goto bad;
    Rd r = {f->meta, f->meta_len, 0, false};
    rd_cstr(&r), rd32(&r);
    if (rd8(&r) != 0) goto bad;  // (type trees: not in the game's files)
    f->prefix_len = (uint32_t)r.o;
    f->ntypes = (int)rd32(&r);
    if (r.bad || f->ntypes < 0 || f->ntypes > 100000) goto bad;
    f->types = calloc((size_t)f->ntypes + 1, sizeof *f->types);
    for (int i = 0; i < f->ntypes; i++) {
        SfType *t = &f->types[i];
        t->at = (uint32_t)r.o, t->cid = (int32_t)rd32(&r);
        rd8(&r);  // (stripped)
        uint8_t lo = rd8(&r), hi = rd8(&r);
        t->sti = (int16_t)(lo | hi << 8);
        rd_skip(&r, t->cid == 114 ? 32 : 16);  // (a script's id, then the type's hash)
        t->len = (uint32_t)r.o - t->at;
    }
    f->nobjs = (int)rd32(&r);
    if (r.bad || f->nobjs < 0 || f->nobjs > 10000000) goto bad;
    f->objs = calloc((size_t)f->nobjs + 1, sizeof *f->objs);
    for (int i = 0; i < f->nobjs; i++) {
        SfObj *o = &f->objs[i];
        rd_align(&r);
        o->pid = (int64_t)rd64(&r), o->start = (int64_t)rd64(&r), o->size = rd32(&r), o->type = (int32_t)rd32(&r);
        if (o->type < 0 || o->type >= f->ntypes || o->start < 0 || f->data_off + (uint64_t)o->start + o->size > f->size ||
            (i && o->pid <= f->objs[i - 1].pid))  // (in path ID order: found by binary search)
            goto bad;
    }
    f->nscripts = (int)rd32(&r);
    if (r.bad || f->nscripts < 0 || f->nscripts > 100000) goto bad;
    f->scripts = calloc((size_t)f->nscripts + 1, sizeof *f->scripts);
    for (int i = 0; i < f->nscripts; i++) {
        f->scripts[i].file = (int32_t)rd32(&r);
        rd_align(&r);
        f->scripts[i].lid = (int64_t)rd64(&r);
    }
    f->next = (int)rd32(&r);
    if (r.bad || f->next < 0 || f->next > 10000) goto bad;
    f->ext = calloc((size_t)f->next + 1, sizeof *f->ext);
    f->ext_at = (uint32_t)r.o;
    for (int i = 0; i < f->next; i++) {
        SfExt *e = &f->ext[i];
        e->at = (uint32_t)r.o;
        rd_cstr(&r), rd_skip(&r, 20);  // (an asset path, the GUID, a type)
        const char *p = (const char *)r.b + r.o;
        rd_cstr(&r);
        if (r.bad) goto bad;
        const char *s1 = strrchr(p, '/'), *s2 = strrchr(p, '\\');
        e->name = s2 > s1 ? s2 + 1 : s1 ? s1 + 1 : p;
        e->len = (uint32_t)r.o - e->at;
    }
    f->tail_at = (uint32_t)r.o;
    if (r.bad) goto bad;
    return true;
bad:
    sf_close(f);
    return false;
}

static SfObj *sf_find(const Sf *f, int64_t pid) {
    int lo = 0, hi = f->nobjs - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (f->objs[mid].pid == pid) return &f->objs[mid];
        if (f->objs[mid].pid < pid) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}
static int32_t sf_cid(const Sf *f, const SfObj *o) { return f->types[o->type].cid; }
// an object's bytes (n of them: all with n 0), malloc'd; NULL if they can't be read
static uint8_t *sf_body(const Sf *f, const SfObj *o, uint32_t n) {
    if (!n || n > o->size) n = o->size;
    uint8_t *b = malloc(n ? n : 1);
    if (f->mem) memcpy(b, f->mem + o->start, n);
    else if (pread(f->fd, b, n, (off_t)(f->data_off + (uint64_t)o->start)) != (ssize_t)n) { free(b); return NULL; }
    return b;
}
static int sf_ext(const Sf *f, const char *name, int count) {  // 1-based index of a file in the first count, 0: none
    for (int i = 0; i < count; i++)
        if (!strcmp(f->ext[i].name, name)) return i + 1;
    return 0;
}

// ------------------------------------------------------------------ the game's script classes
// MonoScripts' path IDs in globalgamemanagers.assets: the classes of the MonoBehaviours a level's types name
enum { C_NONE, C_ISO, C_LEVEL_MAIN, C_RES_FACTORY, C_WORLD_DATA, C_MODEL, C_TRIGGER, C_N };
static const char *const k_class_names[C_N] = {"", "IScriptObject", "LevelMain", "WorldResFactory", "WorldDataAsset",
                                               "mrModelObject", "TriggerProxy"};
static int64_t g_class[C_N];

static bool read_classes(const char *data_dir) {
    char path[1200];
    snprintf(path, sizeof path, "%s/globalgamemanagers.assets", data_dir);
    Sf g;
    if (!sf_open(&g, path)) return false;
    uint64_t n = g.size - g.data_off;
    uint8_t *data = malloc(n ? n : 1);
    bool ok = pread(g.fd, data, n, (off_t)g.data_off) == (ssize_t)n;
    for (int i = 0; ok && i < g.nobjs; i++) {
        const SfObj *o = &g.objs[i];
        if (sf_cid(&g, o) != 115) continue;  // MonoScript: m_Name, m_ExecutionOrder, m_PropertiesHash, m_ClassName, m_Namespace
        Rd r = {data + o->start, o->size, 0, false};
        uint32_t nl, cl, sl;
        rd_str(&r, &nl), rd32(&r), rd_skip(&r, 16);
        const char *cls = rd_str(&r, &cl), *ns = rd_str(&r, &sl);
        if (r.bad || sl != 5 || memcmp(ns, "dk3ds", 5)) continue;
        for (int k = 1; k < C_N; k++)
            if (cl == strlen(k_class_names[k]) && !memcmp(cls, k_class_names[k], cl)) g_class[k] = o->pid;
    }
    free(data);
    sf_close(&g);
    for (int k = 1; k < C_N; k++) ok = ok && g_class[k];
    return ok;
}
static int class_of(const Sf *f, const SfObj *o) {
    const SfType *t = &f->types[o->type];
    if (t->cid != 114 || t->sti < 0 || t->sti >= f->nscripts) return C_NONE;
    const SfScript *s = &f->scripts[t->sti];
    if (s->file < 1 || s->file > f->next || strcmp(f->ext[s->file - 1].name, "globalgamemanagers.assets")) return C_NONE;
    for (int k = 1; k < C_N; k++)
        if (s->lid == g_class[k]) return k;
    return C_NONE;
}
static SfObj *find_class(const Sf *f, int cls) {  // the one object of a class (NULL: none, or more than one)
    SfObj *found = NULL;
    for (int i = 0; i < f->nobjs; i++)
        if (class_of(f, &f->objs[i]) == cls) {
            if (found) return NULL;
            found = &f->objs[i];
        }
    return found;
}

// The WorldDataAsset's CharAnimationData list (count, PPtrs) and CharAnimationDataNames (the same count, hashes), its
// first two lists after m_Name: at, count and where the names start. false: not found.
static bool anim_lists(const uint8_t *b, uint32_t n, int next, uint32_t *at, int32_t *count, uint32_t *names) {
    Rd r = {b, n, 28, false};  // (m_GameObject, m_Enabled, m_Script, then m_Name)
    uint32_t nl;
    rd_str(&r, &nl);
    if (r.bad) return false;
    for (uint32_t s = (uint32_t)r.o; s + 8 <= n; s += 4) {
        int32_t c = (int32_t)get32(b + s);
        if (c < 1 || c > 1000) continue;
        uint64_t e = s + 4 + 12ull * c;
        if (e + 4 + 4ull * c > n || (int32_t)get32(b + e) != c) continue;
        bool ok = true;
        for (int32_t k = 0; k < c && ok; k++) {
            int32_t fi = (int32_t)get32(b + s + 4 + 12 * k);
            ok = fi >= 1 && fi <= next && get64(b + s + 8 + 12 * k) > 0;
        }
        if (ok) { *at = s, *count = c, *names = (uint32_t)e + 4; return true; }
    }
    return false;
}

// A KONG script object's animation set (its CharacterAnimationSet, a managed reference: the class's name, namespace
// and assembly, then character_info): where character_info is, or 0
static uint32_t anim_set_at(const uint8_t *b, uint32_t n) {
    static const char cls[] = "CharacterAnimationSet";
    for (uint32_t o = 0; o + 4 + sizeof cls - 1 <= n; o += 4) {
        if (get32(b + o) != sizeof cls - 1 || memcmp(b + o + 4, cls, sizeof cls - 1)) continue;
        Rd r = {b, n, o, false};
        uint32_t l, ln;
        rd_str(&r, &l);
        const char *ns = rd_str(&r, &ln);
        rd_str(&r, &l);
        rd_need(&r, 4);
        return !r.bad && ln == 5 && !memcmp(ns, "dk3ds", 5) ? (uint32_t)r.o : 0;
    }
    return 0;
}

// A spike zone: a TriggerProxy whose damage is kDamageType_Hazard, or of the first type (kDamageType_Ai) with damage
// and a flat floor strip (3-5's and 2-1's floor spikes; the type's other zones that hurt are square: spiked things
// that move). Where its detection flags are, or 0.
static bool flat_zone(const Sf *f, const uint8_t *b) {
    const SfObj *g = sf_find(f, get64(b + 4)), *tr = NULL;  // (its m_GameObject, the GameObject's Transform)
    uint8_t *gb = g && sf_cid(f, g) == CID_GAME_OBJECT && g->size >= 4 ? sf_body(f, g, 0) : NULL;
    for (uint32_t k = 0, n = gb ? get32(gb) : 0; k < n && 16 + 12ull * k <= g->size && !tr; k++) {
        const SfObj *c = get32(gb + 4 + 12 * k) ? NULL : sf_find(f, get64(gb + 8 + 12 * k));
        if (c && sf_cid(f, c) == CID_TRANSFORM && c->size >= 52) tr = c;
    }
    free(gb);
    uint8_t *tb = tr ? sf_body(f, tr, 52) : NULL;
    float sc[2] = {0, 0};
    if (tb) memcpy(sc, tb + 40, 8);  // (its local scale: the zone's size)
    free(tb);
    return fabsf(sc[0]) >= 2 * fabsf(sc[1]) && sc[1] != 0;
}
static uint32_t spike_zone(const Sf *f, const uint8_t *b, uint32_t n) {
    Rd r = {b, n, MB_NAME, false};
    uint32_t l;
    rd_str(&r, &l);
    uint32_t base = (uint32_t)r.o;
    if (r.bad || base + ZONE_DAMAGE + 8 > n) return 0;
    int64_t rid = get64(b + base + ZONE_DAMAGE);
    for (uint32_t o = base + ZONE_DAMAGE + 8; o + 12 + 16 <= n; o += 4) {  // (the references: id, class, data)
        if (get64(b + o) != rid || get32(b + o + 8) != 16 || memcmp(b + o + 12, "DamageScriptData", 16)) continue;
        Rd d = {b, n, o + 8, false};
        rd_str(&d, &l), rd_str(&d, &l), rd_str(&d, &l);
        uint32_t type = rd32(&d), dmg = rd32(&d);  // (mDI_DamageType, mDI_Damage: a float)
        bool hurts = !d.bad && (type == DAMAGE_HAZARD || (type == DAMAGE_AI && dmg && !(dmg >> 31) && flat_zone(f, b)));
        return hurts ? base + ZONE_DETECTION : 0;
    }
    return 0;
}

// ------------------------------------------------------------------ Rambi, from 1-3 (checked against 3-6)
// silho: a material's silhouette copy in SILHO_FILE (its path ID; 0: none)
typedef struct { uint32_t off; int16_t local; bool ambiguous; const char *file; int32_t raw; int64_t silho; } Link;
static struct {
    Sf src;     // level18 (its metadata: the types and externals copied from it)
    char data_dir[1100];
    int n, iso;  // the tree's objects (the script object's place among them)
    int64_t pid[TREE_MAX];
    uint8_t *body[TREE_MAX];
    uint32_t size[TREE_MAX];
    int32_t type[TREE_MAX];
    Link *links;
    int nlinks, links_cap, first[TREE_MAX + 1];  // object i's links: links[first[i] .. first[i + 1])
    int model;  // his mrModelObject's place in the tree, its m_UseSilhoColor checked (-1: no silhouette)
    const char *set_file[4];
    int64_t set_pid[4];
    int64_t silho_set[3];  // k_silho_sets' path IDs in SILHO_FILE (0: not there)
} R = {.src = {.fd = -1}};  // (0 is a file of someone else's: rambi_levels_close closed it at the first in-place restart, the
                            //  next file opened got number 0, fs.c took that for a failure and the game quit - online play)

// Other files' path IDs, to check a link's target is there (their metadata, opened as needed). A file's PreloadData
// (class 150, its object 1) is no link's target: what reads as a link to it is data (1.0.0's Renderers have
// m_RayTracingMode 3 then m_RenderingLayerMask 1 where 1-3's, 3-6's and 6-5's file 3 is sharedassets6.assets).
enum { CID_PRELOAD_DATA = 150 };
static struct { char name[128]; Sf f; bool ok; } g_ext[48];
static int g_next_open;
static Sf *ext_file(const char *name) {
    int i = 0;
    while (i < g_next_open && strcmp(g_ext[i].name, name)) i++;
    if (i == g_next_open) {
        if (g_next_open == 48) return false;
        char path[1300];
        snprintf(g_ext[i].name, sizeof g_ext[i].name, "%s", name);
        snprintf(path, sizeof path, "%s/%s", R.data_dir, name);
        g_ext[i].ok = sf_open(&g_ext[i].f, path);
        g_next_open++;
    }
    return g_ext[i].ok ? &g_ext[i].f : NULL;
}
static bool ext_has(const char *name, int64_t pid) {
    Sf *f = ext_file(name);
    const SfObj *o = f ? sf_find(f, pid) : NULL;
    return o && sf_cid(f, o) != CID_PRELOAD_DATA;
}
// A named object's m_Name (a Material's), into out; false: not readable
static bool obj_name(const Sf *f, const SfObj *o, char *out, size_t size) {
    uint8_t *b = sf_body(f, o, o->size < 260 ? o->size : 260);
    uint32_t n = b && o->size >= 4 ? get32(b) : UINT32_MAX;
    bool ok = n < size && 4 + n <= (o->size < 260 ? o->size : 260);
    if (ok) memcpy(out, b + 4, n), out[n] = 0;
    free(b);
    return ok;
}
static void ext_close(void) {
    for (int i = 0; i < g_next_open; i++) if (g_ext[i].ok) sf_close(&g_ext[i].f);
    g_next_open = 0;
}

// the script object of type KONG with editor id `id`
static SfObj *find_kong(const Sf *f, uint32_t id) {
    for (int i = 0; i < f->nobjs; i++) {
        SfObj *o = &f->objs[i];
        if (o->size < 56 || class_of(f, o) != C_ISO) continue;
        uint8_t *b = sf_body(f, o, 56);
        bool hit = b && get32(b + ISO_TYPE) == FOURCC_KONG && get32(b + ISO_ID) == id;
        free(b);
        if (hit) return o;
    }
    return NULL;
}

// The tree from a GameObject: it, its components, each Transform's children's GameObjects (last child first)
static int walk(const Sf *f, int64_t go, int64_t *pids) {
    int64_t stack[TREE_MAX];
    int sp = 0, n = 0;
    stack[sp++] = go;
    while (sp) {
        int64_t g = stack[--sp];
        const SfObj *o = sf_find(f, g);
        uint8_t *b = o && sf_cid(f, o) == 1 ? sf_body(f, o, 0) : NULL;
        if (!b || n == TREE_MAX) { free(b); return -1; }
        pids[n++] = g;
        Rd r = {b, o->size, 0, false};
        int32_t nc = (int32_t)rd32(&r);
        for (int32_t c = 0; c < nc && !r.bad; c++) {
            int32_t fi = (int32_t)rd32(&r);
            int64_t cp = (int64_t)rd64(&r);
            const SfObj *co = sf_find(f, cp);
            if (fi || !co || n == TREE_MAX) { free(b); return -1; }
            pids[n++] = cp;
            int32_t cc = sf_cid(f, co);
            if (cc != 4 && cc != 224) continue;  // (Transform, RectTransform)
            uint8_t *t = sf_body(f, co, 0);
            Rd tr = {t, t ? co->size : 0, TRANSFORM_KIDS, false};
            int32_t nk = (int32_t)rd32(&tr);
            for (int32_t k = 0; k < nk && !tr.bad; k++) {
                rd32(&tr);
                const SfObj *ko = sf_find(f, (int64_t)rd64(&tr));
                uint8_t *kb = ko && ko->size >= 12 ? sf_body(f, ko, 12) : NULL;
                if (!kb || sp == TREE_MAX) { free(kb), free(t), free(b); return -1; }
                stack[sp++] = get64(kb + 4);  // (its m_GameObject)
                free(kb);
            }
            bool bad = !t || tr.bad;
            free(t);
            if (bad) { free(b); return -1; }
        }
        free(b);
        if (r.bad) return -1;
    }
    return n;
}

// What the 12 bytes at off would link to: kind 1 an object of the tree (idx), 2 an object of another file
typedef struct { int kind, idx; int32_t file; int64_t pid; } Cand;
static Cand cand_at(const Sf *f, const uint8_t *b, uint32_t off, const int64_t *tree, int n) {
    Cand c = {0};
    int32_t fi = (int32_t)get32(b + off);
    int64_t pid = get64(b + off + 4);
    if (fi == 0) {
        for (int k = 0; k < n; k++)
            if (tree[k] == pid) { c.kind = 1, c.idx = k; break; }
    } else if (fi > 0 && fi <= f->next && pid && ext_has(f->ext[fi - 1].name, pid)) {
        c.kind = 2, c.file = fi, c.pid = pid;
    }
    return c;
}

static void add_link(Link l) {
    if (R.nlinks == R.links_cap) R.links = realloc(R.links, sizeof *R.links * (R.links_cap = R.links_cap ? R.links_cap * 2 : 512));
    R.links[R.nlinks++] = l;
}

// Rambi's materials' silhouette copies (Link.silho) and his model's switch: how many materials found
static int silho_read(void) {
    Sf *sf = ext_file(SILHO_FILE);
    int found = 0;
    R.model = -1;
    for (int i = 0; i < R.n; i++) {
        uint32_t at = (uint32_t)GA(RAMBI_MODEL_SILHO_COLOR);
        const SfObj *o = sf_find(&R.src, R.pid[i]);
        if (class_of(&R.src, o) != C_MODEL || at + 4 > R.size[i] || get32(R.body[i] + at)) continue;
        bool link = false;
        for (int k = R.first[i]; k < R.first[i + 1]; k++) link = link || (at + 12 > R.links[k].off && at < R.links[k].off + 12);
        if (!link) R.model = i;
    }
    if (!sf || R.model < 0) return 0;
    for (int i = 0; i < R.n; i++) {
        int32_t cid = R.src.types[R.type[i]].cid;
        if (cid != CID_MESH_RENDERER && cid != CID_SKINNED_MESH_RENDERER) continue;
        for (int k = R.first[i]; k < R.first[i + 1]; k++) {
            Link *l = &R.links[k];
            Sf *ef = l->local < 0 ? ext_file(l->file) : NULL;
            const SfObj *m = ef ? sf_find(ef, get64(R.body[i] + l->off + 4)) : NULL;
            char name[200], want[220], have[220];
            if (!m || sf_cid(ef, m) != CID_MATERIAL || !obj_name(ef, m, name, sizeof name)) continue;
            snprintf(want, sizeof want, "%s" SILHO_SUFFIX, name);
            for (int j = 0; j < sf->nobjs && !l->silho; j++)
                if (sf_cid(sf, &sf->objs[j]) == CID_MATERIAL && obj_name(sf, &sf->objs[j], have, sizeof have) && !strcmp(have, want))
                    l->silho = sf->objs[j].pid;
            found += l->silho != 0;
        }
    }
    if (!found) R.model = -1;
    return found;
}

// The tree of the KONG script object with editor id `id` in level n (its file in f): how many objects, or -1
static int open_copy(Sf *f, int n, uint32_t id, int64_t *pids, SfObj **iso) {
    char path[1200];
    snprintf(path, sizeof path, "%s/level%d", R.data_dir, n);
    if (!sf_open(f, path)) return -1;
    SfObj *o = *iso = find_kong(f, id);
    uint8_t *b = o ? sf_body(f, o, 12) : NULL;
    int k = b ? walk(f, get64(b + 4), pids) : -1;
    free(b);
    return k;
}

static bool rambi_read(void) {
    Sf chk = {.fd = -1}, third = {.fd = -1};
    int64_t cpid[TREE_MAX], tpid[TREE_MAX];
    SfObj *a, *b, *t3;
    bool ok = false;
    int nloc = 0, next = 0, namb = 0;
    int na = open_copy(&R.src, SRC_LEVEL, SRC_ID, R.pid, &a), nb = open_copy(&chk, CHECK_LEVEL, CHECK_ID, cpid, &b);
    int nt = open_copy(&third, THIRD_LEVEL, THIRD_ID, tpid, &t3);
    if (na <= 0 || na != nb) {
        LOG("[rambi] Rambi not found in 1-3 and 3-6 (%d, %d objects)\n", na, nb);
        goto out;
    }
    R.n = na, R.iso = -1;
    for (int i = 0; i < na; i++) {
        const SfObj *oa = sf_find(&R.src, R.pid[i]), *ob = sf_find(&chk, cpid[i]);
        bool iso = R.pid[i] == a->pid;
        if (iso) R.iso = i;
        if (sf_cid(&R.src, oa) != sf_cid(&chk, ob) || (!iso && oa->size != ob->size) || oa->size < 12) {
            LOG("[rambi] 1-3's and 3-6's Rambi differ at object %d\n", i);
            goto out;
        }
        R.body[i] = sf_body(&R.src, oa, 0), R.size[i] = oa->size, R.type[i] = oa->type;
        uint8_t *cb = sf_body(&chk, ob, 0), *tb = NULL;
        if (!R.body[i] || !cb) { free(cb); goto out; }
        const SfObj *ot = nt == na ? sf_find(&third, tpid[i]) : NULL;
        if (ot && ot->size == oa->size && sf_cid(&third, ot) == sf_cid(&R.src, oa)) tb = sf_body(&third, ot, 0);
        R.first[i] = R.nlinks;
        for (uint32_t off = 0; off + 12 <= oa->size; off += 4) {
            Cand x = cand_at(&R.src, R.body[i], off, R.pid, na);
            Link l = {.off = off, .local = -1};
            if (iso) {  // (its connections and size differ from 3-6's: its links to its tree, and its script)
                if (x.kind == 1) l.local = (int16_t)x.idx;
                else if (!(x.kind == 2 && off == MB_SCRIPT)) continue;
            } else {
                Cand y = cand_at(&chk, cb, off, cpid, na);
                if (x.kind == 1 && y.kind == 1 && x.idx == y.idx) l.local = (int16_t)x.idx;
                else if (!(x.kind == 2 && y.kind == 2 && x.pid == y.pid &&
                           !strcmp(R.src.ext[x.file - 1].name, chk.ext[y.file - 1].name)))
                    continue;
                l.ambiguous = x.kind == 2 && x.file == y.file && !(sf_cid(&R.src, oa) == 114 && off == MB_SCRIPT);
                Cand z = l.ambiguous && tb ? cand_at(&third, tb, off, tpid, na) : (Cand){0};
                if (z.kind == 2 && z.pid == x.pid && z.file != x.file && !strcmp(R.src.ext[x.file - 1].name, third.ext[z.file - 1].name))
                    l.ambiguous = false;
            }
            if (x.kind == 2) l.file = R.src.ext[x.file - 1].name, l.raw = x.file;
            add_link(l);
            nloc += l.local >= 0, next += l.local < 0, namb += l.ambiguous;
        }
        free(cb), free(tb);
    }
    R.first[na] = R.nlinks;
    // the animation sets, from 1-3's WorldDataAsset
    SfObj *wd = find_class(&R.src, C_WORLD_DATA);
    uint8_t *w = wd ? sf_body(&R.src, wd, 0) : NULL;
    uint32_t at, names;
    int32_t c;
    if (!w || !anim_lists(w, wd->size, R.src.next, &at, &c, &names)) { free(w); LOG("[rambi] 1-3's animation sets not found\n"); goto out; }
    for (int s = 0; s < 4; s++) {
        for (int32_t k = 0; k < c && !R.set_file[s]; k++)
            if (get32(w + names + 4 * k) == k_sets[s])
                R.set_file[s] = R.src.ext[get32(w + at + 4 + 12 * k) - 1].name, R.set_pid[s] = get64(w + at + 8 + 12 * k);
        if (!R.set_file[s] && s < 2) { free(w); LOG("[rambi] 1-3 has no animation set %u\n", k_sets[s]); goto out; }
    }
    free(w);
    ok = R.iso >= 0;
    int silho = silho_read();
    LOG("[rambi] Rambi: %d objects, %d links in the tree, %d to other files (%d left as they are), %d silhouette materials\n",
        na, nloc, next, namb, silho);
out:
    sf_close(&chk), sf_close(&third);
    return ok;
}

// The Kongs' silhouette sets for riding Rambi, from 8-4's WorldDataAsset: how many
static int silho_sets_read(void) {
    char path[1200];
    snprintf(path, sizeof path, "%s/level%d", R.data_dir, SILHO_LEVEL);
    Sf f;
    if (!sf_open(&f, path)) return 0;
    SfObj *wd = find_class(&f, C_WORLD_DATA);
    uint8_t *w = wd ? sf_body(&f, wd, 0) : NULL;
    uint32_t at, names;
    int32_t c;
    int found = 0;
    if (w && anim_lists(w, wd->size, f.next, &at, &c, &names))
        for (int s = 0; s < 3; s++)
            for (int32_t k = 0; k < c && !R.silho_set[s]; k++)
                if (get32(w + names + 4 * k) == k_silho_sets[s] &&
                    !strcmp(f.ext[get32(w + at + 4 + 12 * k) - 1].name, SILHO_FILE))  // (anim_lists: 1 or more)
                    R.silho_set[s] = get64(w + at + 8 + 12 * k), found++;
    free(w);
    sf_close(&f);
    return found;
}

// ------------------------------------------------------------------ the spikes he breaks
// In Rambi's levels a pit of thorns is an actor whose model is the thorns, and a zone only Rambi sets off KILLs it (it
// hides its model as it dies) and turns the pit's spike zone off. Elsewhere spikes are the level's scenery. Laid into a
// level, made as the game reads it, for each pit of floor spikes: 1-3's thorn actor without its mesh, its model drawing
// the pit's spikes, and over each of the pit's spike zones 1-3's zone that breaks it. The spikes are the art drawn
// static batched over a spike zone (its combined mesh's submeshes are in world space) whose material is named "spike"
// (not "block": spike blocks are solid). A material slot of a renderer that draws more moves to a renderer of its own,
// on a GameObject of its own (the same submesh). Left as they are: zones that are walls or tilted, ones another object
// turns on and off (timed spikes), and the zones art over one of those is over too.
enum { THORN_ID = 0x08000002, BREAK_ID = 0x08000235 };  // 1-3's thorn and its zone (the same ids in both releases)
enum {
    ISO_INDEX = 48, ISO_GROUP = 56,  // a script object's place among its type's, and its LevelMain group's size
    SPIKE_LAYER = 3,                 // (1-3's thorns' and zones')
    SPIKE_IDS = 0x0800e000,          // the copies' editor ids: from here up, ones the level doesn't use
    CID_MESH_FILTER = 33, CID_MESH = 43,
    TPL_MAX = 16, ZONES_MAX = 1024, SLOTS_MAX = 512, PITS_MAX = 64, PIT_ZONES = 16, PIT_RENDERERS = 32,
    META_ROOM = 16 << 10, TAIL_ROOM = 384 << 10,  // room for them, left as the levels are made at start
};
#define FOURCC(s) ((uint32_t)(s)[0] << 24 | (uint32_t)(s)[1] << 16 | (uint32_t)(s)[2] << 8 | (uint32_t)(s)[3])
static const float k_pad[3] = {0.4f, 0.5f, 0.0f};  // the break zone over the spike zone (1-3's: 2 x 1.5 over 1.6 x 1)
static const float k_near = 0.3f;                  // art this near a zone is over it
static const float k_cover = 0.75f;                // and covers at least this much of its width

typedef struct {
    int n, iso, root;  // its objects; the script object's place, and its GameObject's Transform's
    int64_t pid[TPL_MAX];
    uint8_t *body[TPL_MAX];
    uint32_t size[TPL_MAX];
    int32_t type[TPL_MAX];
    struct { uint32_t off; int obj, to; const char *file; } link[64];  // to: an object of the tree (-1: m_Script's file)
    int nlinks, nids;
    uint32_t id_at[8], frame[2], scale[2];  // in the script object: its id; its own frame's position and scale (0: none)
} Tpl;
// 1-3's thorns, dying, have a generator (GENR) make their shatter effect (an EFCT: 37 deleted copies, a pool it takes
// one from). Its particles are emitters of the level's particle table (the WorldDataAsset's SceneParticlesAsset, in
// the level's sharedassets file, its pool counts next to it), and the levels other than 1-3 and 3-8 lack them: a
// level with spikes he breaks gets copies of the two with 1-3's emitters for it (and their children) added, its
// WorldDataAsset pointing at those. Not the generator's sound: in other levels AudioEffect::Play3D faults on 1-3's.
// (PD_MAX: the most in an EmitterData's lists: 1.0.0's 9-1 has an EmitterQueue of 98)
enum { EFCT_ID = 0x08000049, GENR_ID = 0x0800004a, FX_POOL = 4, FX_WANT = 32, PD_MAX = 1024 };
typedef struct {
    uint8_t *b;        // (malloc'd)
    uint32_t n, head;  // its size; its lists' start (after m_Name)
    uint32_t list[3];  // each one's count's place: resources, emitters, their data (a pool's: its counts in list[0])
    int32_t type;
    const Sf *file;    // its file (its links' files: by their index in its list, 0 for self, the file itself)
    const char *self;
} PTab;
static struct {
    bool ok;
    Tpl thorn, brk, efct, genr;
    int model, kids;                     // the thorn's mrModelObject, and the Transform its mesh hung from
    uint32_t list, kid, sphere, ext[3];  // their m_Renderers and child (counts, of 1), the model's bounding sphere
                                         // (radius, centre) and extents (min, max on each axis)
    struct {
        bool ok;
        PTab tab, pool;  // 1-3's particle table and pool counts
        Sf sf;           // their file (its list of files)
        uint32_t want[FX_WANT], hash[2];  // the effect's emitters and their children; the EFCT and GENR factories'
        int nwant;
    } fx;
} K;

static void qmul(const float a[4], const float b[4], float out[4]) {
    float r[4] = {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1], a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
                  a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3], a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
    memcpy(out, r, sizeof r);
}
static void qrot(const float q[4], const float v[3], float out[3]) {
    float p[4] = {v[0], v[1], v[2], 0}, c[4] = {-q[0], -q[1], -q[2], q[3]};
    qmul(q, p, p), qmul(p, c, p);
    memcpy(out, p, 12);
}
static bool ci_has(const char *s, const char *w) {  // w (lower case) in s, case ignored
    for (size_t n = strlen(w); *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && (s[i] | 0x20) == w[i]) i++;
        if (i == n) return true;
    }
    return false;
}

// 1-3's tree of the script object iso (the thorn's without its mesh: the GameObject with a MeshRenderer). framed: its
// copies are put somewhere (its frame found)
static bool tpl_read(Tpl *p, const SfObj *iso, uint32_t id, bool thorn, bool framed) {
    Sf *f = &R.src;
    int64_t all[TREE_MAX], mesh_go = 0, gone[8];
    int ngone = 0;
    uint8_t *b = sf_body(f, iso, 12);
    int n = b ? walk(f, get64(b + 4), all) : -1;
    free(b);
    if (n <= 0) return false;
    for (int i = 0; thorn && i < n; i++) {
        const SfObj *o = sf_find(f, all[i]);
        uint8_t *rb = sf_cid(f, o) == CID_MESH_RENDERER ? sf_body(f, o, 12) : NULL;
        if (rb) mesh_go = mesh_go ? -1 : get64(rb + 4);
        free(rb);
    }
    if (thorn && mesh_go <= 0) return false;
    p->iso = p->root = -1;
    for (int i = 0; i < n; i++) {
        const SfObj *o = sf_find(f, all[i]);
        uint8_t *ob = sf_body(f, o, 0);
        if (!ob || o->size < 12) { free(ob); return false; }
        if (all[i] == mesh_go || (sf_cid(f, o) != CID_GAME_OBJECT && get64(ob + 4) == mesh_go)) {
            free(ob);
            if (ngone == 8) return false;
            gone[ngone++] = all[i];
            continue;
        }
        if (p->n == TPL_MAX) { free(ob); return false; }
        if (all[i] == iso->pid) p->iso = p->n;
        if (sf_cid(f, o) == CID_TRANSFORM && get64(ob + 4) == all[0]) p->root = p->n;
        p->pid[p->n] = all[i], p->body[p->n] = ob, p->size[p->n] = o->size, p->type[p->n++] = o->type;
    }
    if (p->iso < 0 || p->root < 0 || p->size[p->root] < 52 || p->size[p->iso] < ISO_CONNECTIONS + 4) return false;
    // its links: to the tree, a MonoBehaviour's script; and the model's renderer and the Transform's child left out
    for (int i = 0; i < p->n; i++) {
        const uint8_t *ob = p->body[i];
        int32_t cid = f->types[p->type[i]].cid;
        for (uint32_t off = 0; off + 12 <= p->size[i]; off += 4) {
            int32_t fi = (int32_t)get32(ob + off);
            int64_t pid = get64(ob + off + 4);
            int to = -2;
            if (cid == 114 && off == MB_SCRIPT) {
                if (fi < 1 || fi > f->next) return false;
                to = -1;
            } else if (!fi) {
                for (int k = 0; k < p->n && to < -1; k++) if (p->pid[k] == pid) to = k;
                for (int k = 0; k < ngone && to < -1; k++) {
                    if (gone[k] != pid) continue;
                    if (off < 4 || get32(ob + off - 4) != 1) return false;
                    if (class_of(f, sf_find(f, p->pid[i])) == C_MODEL && !K.list) K.model = i, K.list = off - 4;
                    else if (cid == CID_TRANSFORM && off == TRANSFORM_KIDS + 4 && !K.kid) K.kids = i, K.kid = off - 4;
                    else return false;
                    to = -3;
                }
            }
            if (to < -1) continue;
            if (p->nlinks == 64) return false;
            p->link[p->nlinks].off = off, p->link[p->nlinks].obj = i, p->link[p->nlinks].to = to;
            p->link[p->nlinks++].file = to == -1 ? f->ext[fi - 1].name : NULL;
        }
    }
    if (thorn && (!K.list || !K.kid)) return false;
    // the script object: its id, its own frame (where its Transform's position is, twice; the scale 16 or 24 on)
    const uint8_t *ib = p->body[p->iso], *rt = p->body[p->root];
    uint32_t in = p->size[p->iso], nf = 0;
    for (uint32_t o = 0; o + 4 <= in; o++)
        if (get32(ib + o) == id) {
            if (p->nids == 8) return false;
            p->id_at[p->nids++] = o;
        }
    for (uint32_t o = 0; o + 12 <= in; o += 4) {
        if (memcmp(ib + o, rt + 28, 12)) continue;
        if (nf == 2) return false;
        p->frame[nf] = o;
        for (uint32_t d = 16; d <= 24 && !p->scale[nf]; d += 8)
            if (o + d + 12 <= in && !memcmp(ib + o + d, rt + 40, 12)) p->scale[nf] = o + d;
        nf++;
    }
    float q[4];
    memcpy(q, rt + 12, 16);  // (not turned: its frame's rotation stays as it is)
    int32_t nc = (int32_t)get32(ib + ISO_CONNECTIONS);
    return (!framed || (nf == 2 && fabsf(q[3]) > 0.9999f)) && p->nids && nc >= 0 &&
           ISO_CONNECTIONS + 4 + (uint64_t)CONNECTION * nc <= in;
}

// The thorn's model: its bounding sphere and extents (ModelExtents/bound references: the sphere is before them)
static bool thorn_model(void) {
    static const char cls[] = "ModelExtents/bound";
    const uint8_t *b = K.thorn.body[K.model];
    uint32_t n = K.thorn.size[K.model], ref = 0;
    int ne = 0;
    for (uint32_t o = 8; o + 4 + sizeof cls - 1 <= n && ne < 3; o += 4) {
        if (get32(b + o) != sizeof cls - 1 || memcmp(b + o + 4, cls, sizeof cls - 1)) continue;
        Rd r = {b, n, o, false};
        uint32_t l;
        rd_str(&r, &l), rd_str(&r, &l), rd_str(&r, &l), rd_need(&r, 8);
        if (r.bad) return false;
        for (uint32_t q = 0; !ne && q + 8 <= o - 8 && !ref; q += 4)
            if (get64(b + q) == get64(b + o - 8)) ref = q;  // (the reference id, before the class's name)
        K.ext[ne++] = (uint32_t)r.o;
    }
    float radius = 0;
    if (ne == 3 && ref >= 20) memcpy(&radius, b + (K.sphere = ref - 20), 4);
    return ne == 3 && K.sphere > K.list && radius > 0 && radius < 100;
}

// LevelMain's lists: its layers of groups (each a count, then the objects), the factories ({type, count, hash}) and
// the object count. fac: each of these types' count's place (0: none)
static const char *const k_fac_types[5] = {"KONG", "ACTR", "TRGR", "EFCT", "GENR"};
// (rides: the level has mine carts or rocket barrels, which DK gets into on his own: on Rambi he can't, and DK
// landing on the ground as such a level starts would wake Rambi under him, the cart or rocket leaving without him)
static const char *const k_ride_types[3] = {"CART", "RBRL", "VRBR"};
typedef struct { int32_t nl, nf, all; uint32_t cnt_at[256], end_at[256], nf_at, fac[5], all_at; bool rides; } LmAt;
static bool lm_read(const uint8_t *lm, uint32_t lmn, LmAt *a) {
    memset(a, 0, sizeof *a);
    Rd r = {lm, lmn, (uint32_t)GA(LEVEL_MAIN_LAYERS), false};
    a->nl = (int32_t)rd32(&r);
    if (a->nl < 1 || a->nl > 256) r.bad = true;
    for (int32_t l = 0; l < a->nl && !r.bad; l++) {
        a->cnt_at[l] = (uint32_t)r.o;
        int32_t ng = (int32_t)rd32(&r);
        if (ng < 0 || ng > 1000000) r.bad = true;
        for (int32_t g = 0; g < ng && !r.bad; g++) {
            int32_t c = (int32_t)rd32(&r);
            if (c < 0 || c > 1000000) r.bad = true;
            else rd_skip(&r, 12ull * c);
        }
        a->end_at[l] = (uint32_t)r.o;
    }
    a->nf_at = (uint32_t)r.o;
    a->nf = (int32_t)rd32(&r);
    if (a->nf < 1 || a->nf > 10000) r.bad = true;
    for (int32_t k = 0; k < a->nf && !r.bad; k++) {
        rd_need(&r, 12);
        for (int f = 0; f < 5 && !r.bad; f++)
            if (get32(lm + r.o) == FOURCC(k_fac_types[f])) a->fac[f] = (uint32_t)r.o + 4;
        for (int f = 0; f < 3 && !r.bad; f++) a->rides |= get32(lm + r.o) == FOURCC(k_ride_types[f]) && get32(lm + r.o + 4);
        rd_skip(&r, 12);
    }
    a->all_at = (uint32_t)r.o;
    a->all = (int32_t)rd32(&r);
    return !r.bad && a->fac[0] && a->all >= 1;
}

// An EmitterData at o: 84 bytes, ChildData, HasAdditionalChildren, AdditionalChildData, ParticleType, then its
// EmitterController and EmitterQueue (links). Its size (0: not one), its links' places and its children's ids
static uint32_t pdata(const uint8_t *b, uint32_t n, uint32_t o, uint32_t *ptr, int *np, uint32_t kids[128], int *nk) {
    uint64_t p = (uint64_t)o + 84;
    *np = *nk = 0;
    for (int k = 0; k < 2; k++) {  // (each list, then a 4-byte field)
        uint32_t c = p + 4 <= n ? get32(b + p) : UINT32_MAX;
        if (c > PD_MAX || p + 8 + 4ull * c > n) return 0;
        for (uint32_t i = 0; i < c && *nk < 128; i++) kids[(*nk)++] = get32(b + p + 4 + 4 * i);
        p += 8 + 4ull * c;
    }
    uint32_t c = p + 16 <= n ? get32(b + p + 12) : UINT32_MAX;
    if (c > PD_MAX || p + 16 + 12ull * c > n) return 0;
    ptr[(*np)++] = (uint32_t)p;
    for (uint32_t i = 0; i < c; i++) ptr[(*np)++] = (uint32_t)(p + 16 + 12 * i);
    return (uint32_t)(p + 16 + 12ull * c - o);
}
// A dictionary at p (its keys, then its values: kind 0 ints, 1 links, 2 EmitterDatas): where its value i is (its size
// in len; i its count: its end). 0: not one
static uint32_t pmap(const uint8_t *b, uint32_t n, uint32_t p, int kind, uint32_t i, uint32_t *len) {
    uint32_t c = p + 4 <= n ? get32(b + p) : UINT32_MAX, ptr[PD_MAX + 1], kids[128];
    uint64_t v = p + 4 + 4ull * c;
    int np, nk;
    if (c > 100000 || i > c || v + 4 > n || get32(b + v) != c) return 0;
    v += 4;
    for (uint32_t k = 0; k <= i; k++) {
        uint32_t l = k == c ? 0 : kind == 2 ? pdata(b, n, (uint32_t)v, ptr, &np, kids, &nk) : kind ? 12 : 4;
        if (k < c && (!l || v + l > n)) return 0;
        if (k == i) return *len = l, (uint32_t)v;
        v += l;
    }
    return 0;
}
static bool keys_have(const uint8_t *b, uint32_t at, uint32_t key) {
    for (uint32_t i = 0, c = get32(b + at); i < c; i++)
        if (get32(b + at + 4 + 4 * i) == key) return true;
    return false;
}
static int key_index(const uint8_t *b, uint32_t at, uint32_t key) {
    for (uint32_t i = 0, c = get32(b + at); i < c; i++)
        if (get32(b + at + 4 + 4 * i) == key) return (int)i;
    return -1;
}
// A particle table (pool: its pool counts) read: its lists' places
static bool ptab_read(PTab *t, bool pool) {
    uint32_t l, nl = t->b && t->n >= MB_NAME + 4 ? get32(t->b + MB_NAME) : UINT32_MAX;
    if (nl > t->n) return false;
    t->head = MB_NAME + 4 + ((nl + 3) & ~3u);
    if (pool) return t->list[0] = t->head, pmap(t->b, t->n, t->head, 0, get32(t->b + t->head), &l) == t->n;
    for (int old = 0; old < 2; old++) {  // (1.1.0's: resources, emitters, data; 1.0.0's: emitters, data, resources)
        uint32_t p = t->head;
        for (int f = 0; f < 3 && p; f++) {
            int what = old ? (f + 1) % 3 : f;
            uint32_t c = p + 4 <= t->n ? get32(t->b + p) : UINT32_MAX;
            t->list[what] = p;
            if (what) p = c > 100000 ? 0 : pmap(t->b, t->n, p, what, c, &l);
            else p = c <= (t->n - p - 4) / 4 ? p + 4 + 4 * c : 0;
        }
        if (p == t->n) return true;
    }
    return false;
}
// The level's particle table and pool counts, from its WorldDataAsset w (the four links after its sounds' link,
// one file's): read, and where its link to the table is. false: not found
static bool fx_find(const Sf *f, const uint8_t *w, uint32_t n, PTab *t, PTab *pool, uint32_t *at) {
    for (uint32_t o = 0; o + 60 <= n; o += 4) {
        int32_t fi = (int32_t)get32(w + o);
        bool run = fi >= 1 && fi <= f->next;
        for (int k = 0; k < 5 && run; k++) run = (int32_t)get32(w + o + 12 * k) == fi && get64(w + o + 12 * k + 4) > 0;
        Sf *g = run ? ext_file(f->ext[fi - 1].name) : NULL;
        const SfObj *a = g ? sf_find(g, get64(w + o + 40)) : NULL, *b = g ? sf_find(g, get64(w + o + 52)) : NULL;
        if (!a || !b || sf_cid(g, a) != 114 || sf_cid(g, b) != 114 || a->size > (4u << 20) || b->size > (1u << 20)) continue;
        *t = (PTab){sf_body(g, a, 0), a->size, .type = a->type, .file = g, .self = f->ext[fi - 1].name};
        *pool = (PTab){sf_body(g, b, 0), b->size, .type = b->type, .file = g, .self = f->ext[fi - 1].name};
        if (ptab_read(t, false) && ptab_read(pool, true)) return *at = o + 36, true;
        free(t->b), free(pool->b);
        t->b = pool->b = NULL;
    }
    return false;
}
// 1-3's effect: its templates, the emitters it draws (ids in its objects that are the table's) and their children
static void fx_read(const SfObj *efct, const SfObj *genr) {
    if (!efct || !genr || !tpl_read(&K.efct, efct, EFCT_ID, false, false) || !tpl_read(&K.genr, genr, GENR_ID, false, false))
        return;
    SfObj *ow = find_class(&R.src, C_WORLD_DATA), *olm = find_class(&R.src, C_LEVEL_MAIN);
    uint8_t *w = ow ? sf_body(&R.src, ow, 0) : NULL, *lm = olm ? sf_body(&R.src, olm, 0) : NULL;
    uint32_t at, l, ptr[PD_MAX + 1], kids[128];
    int np, nk;
    LmAt la;
    char path[1300];
    if (w && lm && lm_read(lm, olm->size, &la) && la.fac[3] && la.fac[4] &&
        fx_find(&R.src, w, ow->size, &K.fx.tab, &K.fx.pool, &at)) {
        K.fx.hash[0] = get32(lm + la.fac[3] + 4), K.fx.hash[1] = get32(lm + la.fac[4] + 4);
        snprintf(path, sizeof path, "%s/%s", R.data_dir, K.fx.tab.self);
        if (sf_open(&K.fx.sf, path)) K.fx.tab.file = K.fx.pool.file = &K.fx.sf;
        else K.fx.tab.file = K.fx.pool.file = NULL;
        const PTab *t = &K.fx.tab;
        uint32_t dk = t->list[2], nd = get32(t->b + dk);
        for (uint32_t i = 0; i < nd && K.fx.nwant < FX_WANT; i++) {
            uint32_t key = get32(t->b + dk + 4 + 4 * i);
            bool in = false;
            for (int j = 0; j < K.efct.n && !in; j++)
                for (uint32_t o = 0; o + 4 <= K.efct.size[j] && !in; o += 4) in = get32(K.efct.body[j] + o) == key;
            if (in) K.fx.want[K.fx.nwant++] = key;
        }
        bool roots = K.fx.nwant > 0;
        for (int k = 0; k < K.fx.nwant; k++) {
            int i = key_index(t->b, dk, K.fx.want[k]);
            uint32_t v = i < 0 ? 0 : pmap(t->b, t->n, dk, 2, (uint32_t)i, &l);
            if (!v) { roots = false; break; }
            pdata(t->b, t->n, v, ptr, &np, kids, &nk);
            for (int c = 0; c < nk; c++) {
                bool have = !keys_have(t->b, dk, kids[c]);  // (one it hasn't: left out)
                for (int j = 0; j < K.fx.nwant && !have; j++) have = K.fx.want[j] == kids[c];
                if (!have && K.fx.nwant < FX_WANT) K.fx.want[K.fx.nwant++] = kids[c];
            }
        }
        K.fx.ok = roots && K.fx.tab.file;
    }
    free(w), free(lm);
    if (!K.fx.ok) LOG("[rambi] 1-3's break effect not found: spikes break without it\n");
}

static void thorns_read(void) {
    SfObj *iso[4] = {0};
    for (int i = 0; i < R.src.nobjs; i++) {
        SfObj *o = &R.src.objs[i];
        if (o->size < 56 || class_of(&R.src, o) != C_ISO) continue;
        uint8_t *b = sf_body(&R.src, o, 56);
        uint32_t id = b ? get32(b + ISO_ID) : 0;
        free(b);
        if (id == THORN_ID) iso[0] = o;
        if (id == BREAK_ID) iso[1] = o;
        if (id == EFCT_ID) iso[2] = o;
        if (id == GENR_ID) iso[3] = o;
    }
    K.ok = iso[0] && iso[1] && tpl_read(&K.thorn, iso[0], THORN_ID, true, true) && thorn_model() &&
           tpl_read(&K.brk, iso[1], BREAK_ID, false, true) && K.brk.scale[0] && K.brk.scale[1];
    if (!K.ok) LOG("[rambi] 1-3's thorns not found: no spikes break\n");
    else fx_read(iso[2], iso[3]);
}
static void thorns_free(void) {
    for (int i = 0; i < K.thorn.n; i++) free(K.thorn.body[i]);
    for (int i = 0; i < K.brk.n; i++) free(K.brk.body[i]);
    for (int i = 0; i < K.efct.n; i++) free(K.efct.body[i]);
    for (int i = 0; i < K.genr.n; i++) free(K.genr.body[i]);
    free(K.fx.tab.b), free(K.fx.pool.b);
    if (K.fx.tab.file == &K.fx.sf) sf_close(&K.fx.sf);
    memset(&K, 0, sizeof K);
}

// ------------------------------------------------------------------ a level with him
typedef struct {
    char path[1100];
    int scene, fd;
    uint64_t size, head_len, orig_off, orig_len, tail_len;  // the file as the game sees it: head, its own bytes, tail
    uint32_t meta_max;  // the room for the metadata and the added bytes (the spikes' made in it as the level is read)
    uint64_t tail_max;
    uint8_t *head, *tail;  // (NULL while not made)
    uint64_t used;
    bool assets;  // the level's own asset file (build_assets)
    bool spiked;  // (a level with spike zones where the spikes he breaks are looked for as it's read)
} Laid;
enum { LAID_MAX = 192 };  // (the levels, and their asset files)
static Laid g_laid[LAID_MAX];
static int g_nlaid;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    Sf *t;
    Buf ext;  // externals added to the level's (their raw bytes), count in nadded
    int nadded;
    char added[64][96];  // (their names: some from files closed before the level is written)
} Exts;
static int ext_index(Exts *x, const char *name, bool add) {  // the file's 1-based index in the level's list
    int i = sf_ext(x->t, name, x->t->next);
    if (i) return i;
    for (int k = 0; k < x->nadded; k++)
        if (!strcmp(x->added[k], name)) return x->t->next + k + 1;
    if (!add || x->nadded == 64 || strlen(name) >= sizeof x->added[0]) return 0;
    int s = sf_ext(&R.src, name, R.src.next);
    if (s) {
        put(&x->ext, R.src.meta + R.src.ext[s - 1].at, R.src.ext[s - 1].len);
    } else {  // (one 1-3 doesn't list, 8-4's: as the levels list their asset files, no asset path, GUID or type)
        static const uint8_t none[1 + 16 + 4];
        put(&x->ext, none, sizeof none), put(&x->ext, name, strlen(name) + 1);
    }
    strcpy(x->added[x->nadded++], name);
    return x->t->next + x->nadded;
}

// Types of 1-3's objects in the level's list: the level's of the same class (a MonoBehaviour's: of the same script),
// or 1-3's added
typedef struct {
    Sf *t;
    Exts *x;
    Buf types, scripts;  // (added: their bytes)
    int ntypes, nscripts, nadd;
    int32_t add_cid[TREE_MAX], add_sti[TREE_MAX];
} Types;
static int map_type(Types *ty, const Sf *f, int32_t src) {  // (f: 1-3's or another file) -1: a script's file missing
    const SfType *st = &f->types[src];
    const Sf *t = ty->t;
    int k = -1;  // (a MonoBehaviour's script, in the level's list)
    if (st->cid == 114) {
        const SfScript *ss = &f->scripts[st->sti];
        int fi = ext_index(ty->x, ss->file > 0 ? f->ext[ss->file - 1].name : "", true);
        if (!fi) return -1;
        for (int s = 0; s < t->nscripts && k < 0; s++)
            if (t->scripts[s].lid == ss->lid && t->scripts[s].file == fi) k = s;
        for (int s = 0; s < ty->nscripts - t->nscripts && k < 0; s++)
            if (get64(ty->scripts.b + 12 * s + 4) == ss->lid && (int)get32(ty->scripts.b + 12 * s) == fi) k = t->nscripts + s;
        if (k < 0) put32(&ty->scripts, (uint32_t)fi), put64(&ty->scripts, ss->lid), k = ty->nscripts++;
    }
    for (int s = 0; s < t->ntypes; s++)
        if (t->types[s].cid == st->cid && (st->cid != 114 || t->types[s].sti == k)) return s;
    for (int s = 0; s < ty->nadd; s++)
        if (ty->add_cid[s] == st->cid && (st->cid != 114 || ty->add_sti[s] == k)) return t->ntypes + s;
    if (ty->nadd == TREE_MAX) return -1;
    size_t at = ty->types.n;
    put(&ty->types, f->meta + st->at, st->len);
    if (st->cid == 114) ty->types.b[at + 5] = (uint8_t)k, ty->types.b[at + 6] = (uint8_t)(k >> 8);
    ty->add_cid[ty->nadd] = st->cid, ty->add_sti[ty->nadd++] = k;
    return ty->ntypes++;
}

// The objects added (new path IDs, in order) and the level's own written again after them (their bytes malloc'd)
typedef struct { int64_t pid; int32_t type; uint8_t *b; uint32_t n; } Add;
typedef struct { Add *a; int n, cap; int64_t next; } Adds;
static Add *add_obj(Adds *d, int32_t type, uint8_t *b, uint32_t n) {
    if (d->n == d->cap) d->a = realloc(d->a, sizeof *d->a * (d->cap = d->cap ? d->cap * 2 : 256));
    d->a[d->n] = (Add){d->next++, type, b, n};
    return &d->a[d->n++];
}
typedef struct { const SfObj *o; uint8_t *b; uint32_t n; } Edit;
typedef struct { Edit *e; int n, cap; int *of; } Edits;  // of: an object's edit (its place in the file's list) + 1
static void edit_add(Edits *d, const Sf *t, const SfObj *o, uint8_t *b, uint32_t n) {
    if (d->n == d->cap) d->e = realloc(d->e, sizeof *d->e * (d->cap = d->cap ? d->cap * 2 : 16));
    d->e[d->n++] = (Edit){o, b, n};
    d->of[o - t->objs] = d->n;
}

// A spike zone: its trigger and script object, where it is (its half size), whether it can break; the zones its
// art joins it to (a union: up), whether one of those can't, their pit
typedef struct { int64_t trig, iso; uint32_t id; float p[3], h[3]; bool can, bad; int up, pit, n; } Zone;
typedef struct {
    Sf *t;
    Exts x;
    Types ty;
    Adds ad;
    Edits ed;
    Zone *zones;
    int nzones;
    struct { int64_t pid; uint32_t id; } iso[PITS_MAX + ZONES_MAX + 1];  // the spikes' script objects (and generator)
    int niso, actors, triggers;
    int64_t efct[FX_POOL];  // the break effect's copies, its id; the generators; the WorldDataAsset's edit (-1: none)
    uint32_t efct_id;
    int nefct, genrs, wda;
} Lay;

// ------------------------------------------------------------------ the spikes in a level (its bytes in t->mem)
// A Transform's place in the world (rotation, position, scale), from its parents'. false: not readable
static bool world(const Sf *f, int64_t tr, float q[4], float p[3], float s[3]) {
    for (int d = 0; d < 64; d++) {
        const SfObj *o = sf_find(f, tr);
        if (!o || sf_cid(f, o) != CID_TRANSFORM || o->size < TRANSFORM_KIDS + 4) return false;
        const uint8_t *b = f->mem + o->start;
        float lq[4], lp[3], ls[3];
        memcpy(lq, b + 12, 16), memcpy(lp, b + 28, 12), memcpy(ls, b + 40, 12);
        int32_t nk = (int32_t)get32(b + TRANSFORM_KIDS);
        uint64_t fa = TRANSFORM_KIDS + 4 + 12ull * (uint32_t)nk;
        if (nk < 0 || fa + 12 > o->size) return false;
        if (!d) {
            memcpy(q, lq, 16), memcpy(p, lp, 12), memcpy(s, ls, 12);
        } else {
            float v[3] = {p[0] * ls[0], p[1] * ls[1], p[2] * ls[2]};
            qrot(lq, v, v), qmul(lq, q, q);
            for (int k = 0; k < 3; k++) p[k] = lp[k] + v[k], s[k] *= ls[k];
        }
        if (!(tr = get64(b + fa + 4))) return true;
    }
    return false;
}
static const SfObj *go_part(const Sf *f, int64_t go, int32_t cid) {  // a GameObject's component of a class
    const SfObj *o = sf_find(f, go);
    if (!o || sf_cid(f, o) != CID_GAME_OBJECT || o->size < 4) return NULL;
    const uint8_t *b = f->mem + o->start;
    for (uint32_t k = 0, n = get32(b); k < n && 16 + 12ull * k <= o->size; k++) {
        const SfObj *c = get32(b + 4 + 12 * k) ? NULL : sf_find(f, get64(b + 8 + 12 * k));
        if (c && sf_cid(f, c) == cid) return c;
    }
    return NULL;
}
// A MeshRenderer drawn static batched: where its materials' list is, how many, its first submesh. false: not one.
// (Found by its shape: the fields before it differ by release. The static batch has a submesh per material.)
static bool batched(const Sf *f, const uint8_t *b, uint32_t n, uint32_t *list, int *count, uint32_t *first) {
    for (uint32_t o = 40; o <= 120 && o + 4 <= n; o += 4) {
        int32_t c = (int32_t)get32(b + o);
        if (c < 1 || c > 32 || o + 8 + 12ull * c > n) continue;
        bool ok = true;
        for (int32_t k = 0; k < c && ok; k++) {
            int32_t fi = (int32_t)get32(b + o + 4 + 12 * k);
            int64_t pid = get64(b + o + 8 + 12 * k);
            const SfObj *m = fi ? NULL : sf_find(f, pid);
            ok = pid > 0 && (fi ? fi > 0 && fi <= f->next : m && sf_cid(f, m) == CID_MATERIAL);
        }
        if (!ok) continue;
        const uint8_t *sb = b + o + 4 + 12 * c;
        *list = o, *count = c, *first = sb[0] | sb[1] << 8;
        return (sb[2] | sb[3] << 8) == c;
    }
    return false;
}
// A copy of a template: its objects added (their links set), its script object with this id, index, connections
// and frame (its scale too where given). Its first object's place in y->ad, or -1
typedef struct { const char *state, *message; uint32_t to; } Conn;
static int tpl_copy(Lay *y, const Tpl *p, uint32_t id, int32_t index, const Conn *cs, int ncs, const float pos[3],
                    const float *scale) {
    int32_t type[TPL_MAX];
    int fi[64];
    for (int i = 0; i < p->n; i++)
        if ((type[i] = map_type(&y->ty, &R.src, p->type[i])) < 0) return -1;
    for (int k = 0; k < p->nlinks; k++)
        if (p->link[k].to < 0 && !(fi[k] = ext_index(&y->x, p->link[k].file, true))) return -1;
    int at = y->ad.n;
    int64_t base = y->ad.next;
    for (int i = 0; i < p->n; i++) {
        uint8_t *b = malloc(p->size[i]);
        add_obj(&y->ad, type[i], memcpy(b, p->body[i], p->size[i]), p->size[i]);
    }
    for (int k = 0; k < p->nlinks; k++) {
        uint8_t *b = y->ad.a[at + p->link[k].obj].b + p->link[k].off;
        if (p->link[k].to < 0) set32(b, (uint32_t)fi[k]);
        else set32(b, 0), set64(b + 4, base + p->link[k].to);
    }
    Add *a = &y->ad.a[at + p->iso];
    uint8_t *b = a->b, *rt = y->ad.a[at + p->root].b;
    for (int k = 0; k < p->nids; k++) set32(b + p->id_at[k], id);
    if (pos) memcpy(rt + 28, pos, 12);
    if (scale) memcpy(rt + 40, scale, 12);
    for (int k = 0; k < 2 && pos; k++) {
        memcpy(b + p->frame[k], pos, 12);
        if (scale && p->scale[k]) memcpy(b + p->scale[k], scale, 12);
    }
    set32(b + ISO_INDEX, (uint32_t)index), set32(b + ISO_GROUP, 1), set32(b + ISO_ACTIVE, 1), set32(b + ISO_DELETED, 0);
    uint32_t end = ISO_CONNECTIONS + 4 + CONNECTION * get32(b + ISO_CONNECTIONS);
    Buf w = {0};
    put(&w, b, ISO_CONNECTIONS), put32(&w, (uint32_t)ncs);
    for (int k = 0; k < ncs; k++)
        put32(&w, FOURCC(cs[k].state)), put32(&w, FOURCC(cs[k].message)), put32(&w, cs[k].to), put(&w, NULL, 16);
    put(&w, b + end, a->n - end);
    free(b);
    a->b = w.b, a->n = (uint32_t)w.n;
    return at;
}
// An added object's bytes with count of them at off replaced by these
static void splice(Add *a, uint32_t off, uint32_t count, const void *with, uint32_t n) {
    Buf w = {0};
    put(&w, a->b, off), put(&w, with, n), put(&w, a->b + off + count, a->n - off - count);
    free(a->b);
    a->b = w.b, a->n = (uint32_t)w.n;
}
static uint32_t new_id(const uint8_t *keys, int32_t nk, uint32_t *next) {  // one the level doesn't use
    for (;; ++*next) {
        bool used = *next == RAMBI_LAID_ID;
        for (int32_t k = 0; k < nk && !used; k++) used = get32(keys + 4 * k) == *next;
        if (!used) return (*next)++;
    }
}
static int by_start(const void *a, const void *b) {
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}
static int zone_up(Zone *z, int i) {
    while (z[i].up != i) i = z[i].up = z[z[i].up].up;
    return i;
}

// ------------------------------------------------------------------ the break effect in a level
// A link from t's file set for the level (its file's index in the level's list)
static bool relink(Lay *y, uint8_t *p, const PTab *t) {
    int32_t fi = (int32_t)get32(p);
    if (!fi && !get64(p + 4)) return true;
    if (fi < 0 || fi > t->file->next) return false;
    int k = ext_index(&y->x, fi ? t->file->ext[fi - 1].name : t->self, true);
    if (k) set32(p, (uint32_t)k);
    return k > 0;
}
// t's value (of a dictionary of this kind, at v, len bytes) added to w, its links set for the level
static bool put_value(Lay *y, Buf *w, const PTab *t, uint32_t v, uint32_t len, int kind) {
    size_t o = w->n;
    uint32_t ptr[PD_MAX + 1], kids[128];
    int np = 0, nk;
    put(w, t->b + v, len);
    if (kind == 1) ptr[np++] = v;
    if (kind == 2) pdata(t->b, t->n, v, ptr, &np, kids, &nk);
    for (int k = 0; k < np; k++)
        if (!relink(y, w->b + o + (ptr[k] - v), t)) return false;
    return true;
}
// The level's table a (or its pool counts) with these of 1-3's added (the ones 1-3's has), into w
static bool fx_join(Lay *y, const PTab *a, const uint32_t *add, int nadd, Buf *w, bool pool) {
    const PTab *s = pool ? &K.fx.pool : &K.fx.tab;
    int order[3] = {0, 1, 2}, nl = pool ? 1 : 3;
    for (int i = 1; i < nl; i++)
        for (int j = i; j > 0 && a->list[order[j]] < a->list[order[j - 1]]; j--) {
            int k = order[j];
            order[j] = order[j - 1], order[j - 1] = k;
        }
    put(w, a->b, a->head);
    if (!relink(y, w->b + MB_SCRIPT, a)) return false;
    for (int i = 0; i < nl; i++) {
        int what = order[i], kind = pool ? 0 : what;  // (resources: a list; emitters: links; data: EmitterDatas)
        uint32_t p = a->list[what], sp = s->list[what], c = get32(a->b + p), len, v;
        uint32_t ks[FX_WANT];
        int nk = 0;
        for (int j = 0; j < nadd; j++)
            if (keys_have(s->b, sp, add[j]) && !keys_have(a->b, p, add[j])) ks[nk++] = add[j];
        put32(w, c + (uint32_t)nk), put(w, a->b + p + 4, 4ull * c), put(w, ks, 4ull * nk);
        if (!pool && !what) continue;
        put32(w, c + (uint32_t)nk);
        for (uint32_t k = 0; k < c; k++)
            if (!(v = pmap(a->b, a->n, p, kind, k, &len)) || !put_value(y, w, a, v, len, kind)) return false;
        for (int k = 0; k < nk; k++)
            if (!(v = pmap(s->b, s->n, sp, kind, (uint32_t)key_index(s->b, sp, ks[k]), &len)) ||
                !put_value(y, w, s, v, len, kind))
                return false;
    }
    return true;
}
// The level's particle table and pool counts with the effect's emitters, where it lacks them: their copies added,
// the WorldDataAsset (w, its edited bytes) pointing at them. false: they can't be read or joined
static bool fx_tables(Lay *y, uint8_t *w, uint32_t wn) {
    PTab a, ap;
    uint32_t at, add[FX_WANT];
    int nadd = 0;
    if (!fx_find(y->t, w, wn, &a, &ap, &at)) return false;
    for (int k = 0; k < K.fx.nwant; k++)
        if (!keys_have(a.b, a.list[2], K.fx.want[k])) add[nadd++] = K.fx.want[k];
    Buf w1 = {0}, w2 = {0};
    bool ok = !nadd || (fx_join(y, &a, add, nadd, &w1, false) && fx_join(y, &ap, add, nadd, &w2, true));
    int32_t t1 = ok && nadd ? map_type(&y->ty, a.file, a.type) : 0, t2 = ok && nadd ? map_type(&y->ty, ap.file, ap.type) : 0;
    if (ok && nadd && t1 >= 0 && t2 >= 0) {
        set32(w + at, 0), set64(w + at + 4, add_obj(&y->ad, t1, w1.b, (uint32_t)w1.n)->pid);
        set32(w + at + 12, 0), set64(w + at + 16, add_obj(&y->ad, t2, w2.b, (uint32_t)w2.n)->pid);
        w1.b = w2.b = NULL;
    }
    ok = ok && t1 >= 0 && t2 >= 0;
    free(w1.b), free(w2.b), free(a.b), free(ap.b);
    return ok;
}
// The effect in a level with spikes he breaks: its particles, its pool of copies, a generator making it. The
// generator's id (0: none)
static uint32_t fx_add(Lay *y, const uint8_t *keys, int32_t nkeys, uint32_t *next, int32_t top_efct, int32_t top_genr) {
    if (!K.fx.ok || y->wda < 0 || !fx_tables(y, y->ed.e[y->wda].b, y->ed.e[y->wda].n)) return 0;
    uint32_t eid = new_id(keys, nkeys, next), gid = new_id(keys, nkeys, next);
    for (int k = 0; k < FX_POOL; k++) {  // (deleted, as 1-3's: the generator copies one)
        int a = tpl_copy(y, &K.efct, eid, top_efct + 1, NULL, 0, NULL, NULL);
        if (a < 0) return 0;
        uint8_t *b = y->ad.a[a + K.efct.iso].b;
        set32(b + ISO_GROUP, FX_POOL), set32(b + ISO_ACTIVE, 0), set32(b + ISO_DELETED, 1);
        y->efct[y->nefct++] = y->ad.a[a + K.efct.iso].pid;
    }
    y->efct_id = eid;
    Conn make = {"GRNT", "ATCH", eid};
    int g = tpl_copy(y, &K.genr, gid, top_genr + 1, &make, 1, NULL, NULL);
    if (g < 0) return 0;
    y->iso[y->niso].pid = y->ad.a[g + K.genr.iso].pid, y->iso[y->niso++].id = gid, y->genrs++;
    return gid;
}

// The level's pits of spikes he breaks: their copies added, the renderers they leave edited. keys: the level's ids.
static void spikes(Lay *y, const uint8_t *keys, int32_t nkeys) {
    Sf *t = y->t;
    Zone *z = y->zones;
    int nz = y->nzones, nslots = 0, npits = 0, nms = 0;
    // the zones: where they are; flat and straight, their script objects on and no other object's to turn on and off
    for (int i = 0; i < nz; i++) {
        const SfObj *o = sf_find(t, z[i].trig), *tr = go_part(t, get64(t->mem + o->start + 4), CID_TRANSFORM);
        float q[4], s[3];
        z[i].up = i, z[i].pit = -1;
        z[i].can = z[i].iso && tr && world(t, tr->pid, q, z[i].p, s) && fabsf(q[3]) > 0.9999f && fabsf(s[0]) >= fabsf(s[1]);
        for (int k = 0; k < 3; k++) z[i].h[k] = fabsf(s[k]) / 2;
    }
    int32_t top_actr = -1, top_trgr = -1, top_efct = -1, top_genr = -1;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < t->nobjs; i++) {
            const SfObj *o = &t->objs[i];
            if (o->size < ISO_CONNECTIONS + 4 || class_of(t, o) != C_ISO) continue;
            const uint8_t *b = t->mem + o->start;
            uint32_t id = get32(b + ISO_ID), type = get32(b + ISO_TYPE);
            int32_t ix = (int32_t)get32(b + ISO_INDEX), nc = (int32_t)get32(b + ISO_CONNECTIONS);
            if (!pass) {
                if (type == FOURCC("ACTR") && ix > top_actr) top_actr = ix;
                if (type == FOURCC("TRGR") && ix > top_trgr) top_trgr = ix;
                if (type == FOURCC("EFCT") && ix > top_efct) top_efct = ix;
                if (type == FOURCC("GENR") && ix > top_genr) top_genr = ix;
                for (int k = 0; k < nz; k++)
                    if (z[k].iso == o->pid) z[k].id = id, z[k].can = z[k].can && get32(b + ISO_ACTIVE) == 1 && !get32(b + ISO_DELETED);
                continue;
            }
            for (int32_t c = 0; c < nc && ISO_CONNECTIONS + 4 + (uint64_t)CONNECTION * (c + 1) <= o->size; c++) {
                uint32_t to = get32(b + ISO_CONNECTIONS + 4 + CONNECTION * c + 8);
                for (int k = 0; k < nz && to != id; k++) z[k].can = z[k].can && z[k].id != to;
            }
        }
    bool any = false;
    for (int i = 0; i < nz; i++) any = (z[i].can = z[i].can && z[i].id) || any;
    if (!any) return;
    // the art over them: a slot of a static batched renderer, its submesh's box (centre, half size) over a zone
    struct { const SfObj *r; uint32_t list, first; int c, k, zone; float box[6]; } *sl = calloc(SLOTS_MAX, sizeof *sl);
    struct { int64_t pid; int32_t n; const uint8_t *subs; } ms[64];
    for (int i = 0; i < t->nobjs && nslots < SLOTS_MAX; i++) {
        const SfObj *o = &t->objs[i];
        if (sf_cid(t, o) != CID_MESH_RENDERER || o->size < 16) continue;
        const uint8_t *b = t->mem + o->start;
        uint32_t list, first;
        int c, m = 0;
        float q[4], p[3], s[3];
        if (!b[12] || !batched(t, b, o->size, &list, &c, &first)) continue;  // (m_Enabled)
        int64_t go = get64(b + 4);
        const SfObj *tr = go_part(t, go, CID_TRANSFORM), *mf = go_part(t, go, CID_MESH_FILTER);
        const uint8_t *fb = mf && mf->size >= 24 ? t->mem + mf->start : NULL;
        const SfObj *mesh = fb && !get32(fb + 12) ? sf_find(t, get64(fb + 16)) : NULL;
        if (!tr || !mesh || sf_cid(t, mesh) != CID_MESH || !world(t, tr->pid, q, p, s)) continue;
        while (m < nms && ms[m].pid != mesh->pid) m++;
        if (m == nms) {  // (its submeshes: 48 bytes each, their boxes 24 on)
            if (nms == 64) continue;
            Rd r = {t->mem + mesh->start, mesh->size, 0, false};
            uint32_t l;
            rd_str(&r, &l);
            int32_t n = (int32_t)rd32(&r);
            if (n < 0 || n > 100000) r.bad = true;
            else rd_need(&r, 48ull * n);
            ms[nms].pid = mesh->pid, ms[nms].n = r.bad ? 0 : n, ms[nms++].subs = r.b + r.o;
        }
        if (first + (uint32_t)c > (uint32_t)ms[m].n) continue;
        for (int k = 0; k < c && nslots < SLOTS_MAX; k++) {
            float box[6];
            int over[8], no = 0;
            char name[200];
            memcpy(box, ms[m].subs + 48 * (first + k) + 24, 24);
            for (int j = 0; j < nz; j++) {
                bool hit = true;
                for (int a = 0; a < 3 && hit; a++) hit = fabsf(box[a] - z[j].p[a]) <= box[3 + a] + z[j].h[a] + k_near;
                if (hit && no < 8) over[no++] = j;
                else if (hit) z[over[0]].bad = true;
            }
            if (!no) continue;
            int32_t fi = (int32_t)get32(b + list + 4 + 12 * k);
            Sf *mf_ = fi ? ext_file(t->ext[fi - 1].name) : t;
            const SfObj *mat = mf_ ? sf_find(mf_, get64(b + list + 8 + 12 * k)) : NULL;
            if (!mat || sf_cid(mf_, mat) != CID_MATERIAL || !obj_name(mf_, mat, name, sizeof name) || !ci_has(name, "spike"))
                continue;
            // (a spike block, solid, or the stone a strip of spikes sits on, as 3-5's spikestone and spikeblock: left
            // as they are. A zone with only those over it has too little art to break.)
            if (ci_has(name, "block") || ci_has(name, "stone")) continue;
            for (int j = 1; j < no; j++) z[zone_up(z, over[j])].up = zone_up(z, over[0]);
            sl[nslots].r = o, sl[nslots].list = list, sl[nslots].first = first, sl[nslots].c = c, sl[nslots].k = k;
            sl[nslots].zone = over[0];
            memcpy(sl[nslots++].box, box, 24);
        }
    }
    // the pits: zones joined by their art, all of which can break
    for (int i = 0; i < nz; i++) {
        Zone *r = &z[zone_up(z, i)];
        r->bad = r->bad || z[i].bad || !z[i].can, r->n++;
    }
    struct { int nz, nr, zone[PIT_ZONES]; int64_t rend[PIT_RENDERERS]; float lo[3], hi[3]; bool bad; } *pit =
        calloc(PITS_MAX, sizeof *pit);
    for (int s = 0; s < nslots; s++) {
        Zone *r = &z[zone_up(z, sl[s].zone)];
        if (r->bad || r->n > PIT_ZONES || (r->pit < 0 && npits == PITS_MAX)) continue;
        if (r->pit < 0) {
            r->pit = npits++;
            for (int k = 0; k < 3; k++) pit[r->pit].lo[k] = 1e30f, pit[r->pit].hi[k] = -1e30f;
            for (int i = 0; i < nz; i++)
                if (zone_up(z, i) == r - z) pit[r->pit].zone[pit[r->pit].nz++] = i;
        }
        for (int k = 0; k < 3; k++) {
            pit[r->pit].lo[k] = fminf(pit[r->pit].lo[k], sl[s].box[k] - sl[s].box[3 + k]);
            pit[r->pit].hi[k] = fmaxf(pit[r->pit].hi[k], sl[s].box[k] + sl[s].box[3 + k]);
        }
    }
    // each zone's width mostly under its pit's art (else not all its spikes are found)
    float (*iv)[2] = calloc(SLOTS_MAX, sizeof *iv);
    for (int i = 0; i < npits; i++)
        for (int k = 0; k < pit[i].nz && !pit[i].bad; k++) {
            const Zone *zk = &z[pit[i].zone[k]];
            float a = zk->p[0] - zk->h[0], b = zk->p[0] + zk->h[0], covered = 0, end = a;
            int n = 0;
            for (int s = 0; s < nslots; s++)
                if (z[zone_up(z, sl[s].zone)].pit == i) {
                    iv[n][0] = fmaxf(a, sl[s].box[0] - sl[s].box[3]), iv[n][1] = fminf(b, sl[s].box[0] + sl[s].box[3]);
                    n += iv[n][0] < iv[n][1];
                }
            qsort(iv, (size_t)n, sizeof *iv, by_start);
            for (int j = 0; j < n; j++)
                if (iv[j][1] > end) covered += iv[j][1] - fmaxf(iv[j][0], end), end = iv[j][1];
            pit[i].bad = covered < k_cover * (b - a);
        }
    free(iv);
    // each renderer's slots in runs of the same pit (or none): the first stays its own, the others get renderers of
    // their own (a GameObject, Transform, MeshFilter and MeshRenderer)
    for (int s = 0, e; s < nslots; s = e) {
        const SfObj *r = sl[s].r;
        int owner[32], c = sl[s].c;
        bool mine = false;
        for (int k = 0; k < c; k++) owner[k] = -1;
        for (e = s; e < nslots && sl[e].r == r; e++) {
            int pi = z[zone_up(z, sl[e].zone)].pit;
            owner[sl[e].k] = pi >= 0 && !pit[pi].bad ? pi : -1;
            mine = mine || owner[sl[e].k] >= 0;
        }
        if (!mine) continue;
        const uint8_t *rb = t->mem + r->start;
        int64_t go = get64(rb + 4);
        const SfObj *g = sf_find(t, go), *tr = go_part(t, go, CID_TRANSFORM), *mf = go_part(t, go, CID_MESH_FILTER);
        float q[4], p[3], sc[3];
        world(t, tr->pid, q, p, sc);
        for (int k0 = 0, k1; k0 < c; k0 = k1) {
            for (k1 = k0 + 1; k1 < c && owner[k1] == owner[k0]; k1++) {}
            int n = k1 - k0;
            uint8_t sb[4] = {(uint8_t)(sl[s].first + k0), (uint8_t)((sl[s].first + k0) >> 8), (uint8_t)n, 0};
            Buf w = {0};  // the renderer with these slots
            uint32_t rest = sl[s].list + 4 + 12 * c + 4;
            put(&w, rb, sl[s].list), put32(&w, (uint32_t)n), put(&w, rb + sl[s].list + 4 + 12 * k0, 12ull * n);
            put(&w, sb, 4), put(&w, rb + rest, r->size - rest);
            int64_t pid = r->pid;
            if (!k0) {
                if (n < c) edit_add(&y->ed, t, r, w.b, (uint32_t)w.n), w.b = NULL;
            } else {
                int64_t gp = y->ad.next;
                const uint8_t *gb = t->mem + g->start, *tb = t->mem + tr->start;
                uint32_t gc = get32(gb), kids = get32(tb + TRANSFORM_KIDS), tk = TRANSFORM_KIDS + 4 + 12 * kids;
                Buf gw = {0}, tw = {0};
                put32(&gw, 3);
                for (int j = 1; j <= 3; j++) put32(&gw, 0), put64(&gw, gp + j);
                put(&gw, gb + 4 + 12 * gc, g->size - 4 - 12 * gc);
                put(&tw, tb, TRANSFORM_KIDS), put32(&tw, 0), put(&tw, tb + tk, tr->size - tk);
                set64(tw.b + 4, gp), memcpy(tw.b + 12, q, 16), memcpy(tw.b + 28, p, 12), memcpy(tw.b + 40, sc, 12);
                set32(tw.b + TRANSFORM_KIDS + 4, 0), set64(tw.b + TRANSFORM_KIDS + 8, 0);  // (m_Father: none)
                uint8_t *fw = memcpy(malloc(mf->size), t->mem + mf->start, mf->size);
                set64(fw + 4, gp), set64(w.b + 4, gp);
                add_obj(&y->ad, g->type, gw.b, (uint32_t)gw.n), add_obj(&y->ad, tr->type, tw.b, (uint32_t)tw.n);
                add_obj(&y->ad, mf->type, fw, mf->size);
                pid = add_obj(&y->ad, r->type, w.b, (uint32_t)w.n)->pid, w.b = NULL;
            }
            free(w.b);
            if (owner[k0] >= 0 && pit[owner[k0]].nr < PIT_RENDERERS) pit[owner[k0]].rend[pit[owner[k0]].nr++] = pid;
        }
    }
    // each pit: the thorn (dying, it hides the spikes, turns itself off and has the generator make the effect), a zone
    // that breaks it over each spike zone
    uint32_t next = SPIKE_IDS;
    bool good = false;
    for (int i = 0; i < npits; i++) good = good || !pit[i].bad;
    uint32_t genr = good ? fx_add(y, keys, nkeys, &next, top_efct, top_genr) : 0;
    for (int i = 0; i < npits; i++) {
        if (pit[i].bad) continue;
        float at[3], ext[6], radius = 0;
        uint32_t aid = new_id(keys, nkeys, &next);
        for (int k = 0; k < 3; k++) {
            at[k] = (pit[i].lo[k] + pit[i].hi[k]) / 2;
            ext[2 * k] = pit[i].lo[k] - at[k], ext[2 * k + 1] = pit[i].hi[k] - at[k];
            radius += ext[2 * k + 1] * ext[2 * k + 1];
        }
        Conn dead[2] = {{"DEAD", "DCTV", aid}, {"DEAD", "ACTN", genr}};
        int a = tpl_copy(y, &K.thorn, aid, ++top_actr, dead, genr ? 2 : 1, at, NULL);
        if (a < 0) break;
        y->iso[y->niso].pid = y->ad.a[a + K.thorn.iso].pid, y->iso[y->niso++].id = aid, y->actors++;
        Add *m = &y->ad.a[a + K.model];
        float sphere[4] = {sqrtf(radius)};
        for (int k = 0; k < 3; k++) memcpy(m->b + K.ext[k], ext + 2 * k, 8);
        memcpy(m->b + K.sphere, sphere, 16);
        Buf w = {0};
        put32(&w, (uint32_t)pit[i].nr);
        for (int k = 0; k < pit[i].nr; k++) put32(&w, 0), put64(&w, pit[i].rend[k]);
        splice(m, K.list, 16, w.b, (uint32_t)w.n);
        free(w.b);
        uint32_t none = 0;
        splice(&y->ad.a[a + K.kids], K.kid, 16, &none, 4);
        Conn cs[2 + PIT_ZONES] = {{"ENTR", "DCTV", aid}, {"ENTR", "KILL", aid}};
        for (int k = 0; k < pit[i].nz; k++) cs[2 + k] = (Conn){"ENTR", "DCTV", z[pit[i].zone[k]].id};
        for (int k = 0; k < pit[i].nz; k++) {
            const Zone *zk = &z[pit[i].zone[k]];
            float size[3] = {2 * zk->h[0] + k_pad[0], 2 * zk->h[1] + k_pad[1], 2 * zk->h[2] + k_pad[2]};
            uint32_t bid = new_id(keys, nkeys, &next);
            int b = tpl_copy(y, &K.brk, bid, ++top_trgr, cs, 2 + pit[i].nz, zk->p, size);
            if (b < 0) break;
            y->iso[y->niso].pid = y->ad.a[b + K.brk.iso].pid, y->iso[y->niso++].id = bid, y->triggers++;
        }
    }
    free(sl), free(pit);
}

static int g_riders, g_zones;  // (counted while the levels are made at start, for the log)

static void laid_free(Laid *L) {
    free(L->head), free(L->tail);
    L->head = L->tail = NULL;
    if (L->fd >= 0) close(L->fd);
    L->fd = -1;
}

// Makes the level with Rambi: its size, and with keep its head and tail, with spiked the spikes he breaks (made only
// as the level is read: in the room left for them). 1: made; 0: it can't have him (logged); -1: the spikes don't fit.
static int build(Laid *L, bool keep, bool spiked) {
    Sf t;
    if (!sf_open(&t, L->path)) { LOG("[rambi] level%d: can't read it\n", L->scene); return 0; }
    int ok = 0;
    const char *why = "";
    Lay y = {.t = &t, .x = {.t = &t}, .ed = {.of = calloc((size_t)t.nobjs + 1, sizeof(int))},
             .zones = calloc(ZONES_MAX, sizeof(Zone)), .wda = -1};
    y.ty.t = &t, y.ty.x = &y.x, y.ty.ntypes = t.ntypes, y.ty.nscripts = t.nscripts;
    Buf meta = {0}, data = {0}, nlm = {0}, nwrf = {0}, nwda = {0}, ptrs = {0}, hashes = {0};
    uint8_t *lm = NULL, *wrf = NULL, *wda = NULL;
    int64_t *start = NULL;
    uint32_t *size = NULL;
    int riders = 0, zones = 0;
    SfObj *olm = find_class(&t, C_LEVEL_MAIN), *owrf = find_class(&t, C_RES_FACTORY), *owda = find_class(&t, C_WORLD_DATA);
    if (!olm || !owrf || !owda) { why = "its lists of objects not found"; goto out; }
    lm = sf_body(&t, olm, 0), wrf = sf_body(&t, owrf, 0), wda = sf_body(&t, owda, 0);
    if (!lm || !wrf || !wda) { why = "can't read its lists"; goto out; }
    int64_t base = t.objs[t.nobjs - 1].pid + 1, iso = base + R.iso;
    uint32_t name_len = olm->size >= MB_NAME + 4 ? get32(lm + MB_NAME) : UINT32_MAX;
    uint64_t world_at = MB_NAME + 4 + (((uint64_t)name_len + 3) & ~3ull);
    bool silho = R.model >= 0 && world_at + 4 <= olm->size && silhouette_world((int32_t)get32(lm + world_at));
    y.ad.next = base;

    // the copies, their links set for this file
    for (int i = 0; i < R.n; i++) {
        uint32_t n = R.size[i];
        uint8_t *b = memcpy(malloc(n), R.body[i], n);
        Add *a = add_obj(&y.ad, -1, b, n);
        for (int k = R.first[i]; k < R.first[i + 1]; k++) {
            const Link *l = &R.links[k];
            if (l->local >= 0) {
                set32(b + l->off, 0), set64(b + l->off + 4, base + l->local);
            } else if (silho && l->silho) {
                int fi = ext_index(&y.x, SILHO_FILE, true);
                if (!fi) { why = "8-4's file missing"; goto out; }
                set32(b + l->off, (uint32_t)fi), set64(b + l->off + 4, l->silho);
            } else if (l->ambiguous) {  // (left as it is: right only where the file has the same index here)
                if (ext_index(&y.x, l->file, false) != l->raw) { why = "another file where 1-3 has one of Rambi's"; goto out; }
            } else {
                int fi = ext_index(&y.x, l->file, true);
                if (!fi) { why = "a file of Rambi's missing"; goto out; }
                set32(b + l->off, (uint32_t)fi);
            }
        }
        if (silho && i == R.model) set32(b + GA(RAMBI_MODEL_SILHO_COLOR), 1);
        if (i != R.iso) continue;
        // the script object: its own id, inactive and not deleted, only its connections to itself
        for (uint32_t o = 0; o + 4 <= n; o++)
            if (get32(b + o) == SRC_ID) set32(b + o, RAMBI_LAID_ID);
        set32(b + ISO_ACTIVE, 0), set32(b + ISO_DELETED, 0);
        int32_t nc = (int32_t)get32(b + ISO_CONNECTIONS), kept = 0;
        uint64_t end = ISO_CONNECTIONS + 4 + (uint64_t)CONNECTION * (nc > 0 ? nc : 0);
        if (nc < 0 || end > n) { why = "Rambi's connections"; goto out; }
        for (int32_t c = 0; c < nc; c++) {
            const uint8_t *e = b + ISO_CONNECTIONS + 4 + CONNECTION * c;
            if (get32(e + 8) == RAMBI_LAID_ID) memmove(b + ISO_CONNECTIONS + 4 + CONNECTION * kept++, e, CONNECTION);
        }
        set32(b + ISO_CONNECTIONS, (uint32_t)kept);
        memmove(b + ISO_CONNECTIONS + 4 + CONNECTION * kept, b + end, n - end);
        a->n = n - CONNECTION * (uint32_t)(nc - kept);
    }
    for (int i = 0; i < R.n; i++)
        if ((y.ad.a[i].type = map_type(&y.ty, &R.src, R.type[i])) < 0) { why = "a script's file missing"; goto out; }

    // LevelMain's lists
    uint32_t lmn = olm->size;
    LmAt la;
    if (!lm_read(lm, lmn, &la)) { why = "LevelMain's lists"; goto out; }
    if (la.rides) { why = "mine carts or rocket barrels"; goto out; }

    // WorldResFactory's id -> object map
    uint32_t wn = owrf->size;
    int32_t nk = wn >= WRF_KEYS + 4 ? (int32_t)get32(wrf + WRF_KEYS) : -1;
    uint64_t vo = WRF_KEYS + 4 + 4ull * (nk > 0 ? nk : 0);
    if (nk < 1 || vo + 4 + 12ull * nk > wn || (int32_t)get32(wrf + vo) != nk) { why = "WorldResFactory's map"; goto out; }
    for (int32_t k = 0; k < nk; k++)
        if (get32(wrf + WRF_KEYS + 4 + 4 * k) == RAMBI_LAID_ID) { why = "Rambi's id taken"; goto out; }

    // WorldDataAsset: Rambi's animation sets and the Kongs' on him, those it hasn't
    uint32_t at, names;
    int32_t c;
    if (!anim_lists(wda, owda->size, t.next, &at, &c, &names)) { why = "its animation sets"; goto out; }
    for (int s = 0; s < 4 + (silho ? 3 : 0); s++) {  // (1-3's, then in a silhouette level 8-4's)
        uint32_t h = s < 4 ? k_sets[s] : k_silho_sets[s - 4];
        const char *file = s < 4 ? R.set_file[s] : R.silho_set[s - 4] ? SILHO_FILE : NULL;
        bool have = !file;  // (not there either)
        for (int32_t k = 0; k < c; k++) have = have || get32(wda + names + 4 * k) == h;
        if (have) continue;
        int fi = ext_index(&y.x, file, true);
        if (!fi) { why = "a file of Rambi's animations missing"; goto out; }
        put32(&ptrs, (uint32_t)fi), put64(&ptrs, s < 4 ? R.set_pid[s] : R.silho_set[s - 4]), put32(&hashes, h);
    }
    int32_t m = (int32_t)(hashes.n / 4);
    put(&nwda, wda, at), put32(&nwda, (uint32_t)(c + m)), put(&nwda, wda + at + 4, names - 4 - (at + 4));
    put(&nwda, ptrs.b, ptrs.n), put32(&nwda, (uint32_t)(c + m)), put(&nwda, wda + names, 4ull * c);
    put(&nwda, hashes.b, hashes.n), put(&nwda, wda + names + 4ull * c, owda->size - names - 4ull * c);
    edit_add(&y.ed, &t, owda, nwda.b, (uint32_t)nwda.n);
    nwda.b = NULL, y.wda = y.ed.n - 1;

    // the Kongs: the sets for riding him, where the list has them. (A KONG script object is over 1300 bytes, most others
    // far smaller: only the big ones are read, as every level is made at start.)
    for (int i = 0; i < t.nobjs; i++) {
        SfObj *o = &t.objs[i];
        if (o->size < KONG_MIN || class_of(&t, o) != C_ISO) continue;
        uint8_t *b = sf_body(&t, o, 0);
        if (!b || get32(b + ISO_TYPE) != FOURCC_KONG) { free(b); continue; }
        uint32_t ci = anim_set_at(b, o->size), want = 0;
        for (size_t k = 0; ci && k < sizeof k_riders / sizeof *k_riders && !want; k++)
            if (get32(b + ci) == k_riders[k].own) want = k_riders[k].riding;
        bool have = false;
        for (int32_t k = 0; want && k < c + m && !have; k++)
            have = (k < c ? get32(wda + names + 4 * k) : get32(hashes.b + 4 * (k - c))) == want;
        if (!have) { free(b); continue; }
        set32(b + ci, want);
        edit_add(&y.ed, &t, o, b, o->size);
        riders++;
    }
    // the spike zones: not hurting Rambi with DK on him
    for (int i = 0; i < t.nobjs; i++) {
        SfObj *o = &t.objs[i];
        if (class_of(&t, o) != C_TRIGGER) continue;
        uint8_t *b = sf_body(&t, o, 0);
        uint32_t z = b ? spike_zone(&t, b, o->size) : 0;
        bool spiky = z && get32(b + z) == ZONE_PLAYERS && get32(b + z - ZONE_DETECTION + ZONE_EFFECTS) == ZONE_SPIKES;
        if (z && y.nzones < ZONES_MAX) {  // (every hazard: art over one that isn't a spike zone doesn't break)
            const uint8_t *so = b + z - ZONE_DETECTION;  // (its m_Object: its script object)
            y.zones[y.nzones].trig = o->pid, y.zones[y.nzones++].iso = !spiky || get32(so) ? 0 : get64(so + 4);
        }
        if (!spiky) {
            free(b);
            continue;
        }
        set32(b + z, ZONE_NOT_RIDING);
        edit_add(&y.ed, &t, o, b, o->size);
        zones++;
    }
    // the spikes he breaks, with the level's bytes read at once
    bool room = zones && K.ok;
    L->spiked = room && la.nl > SPIKE_LAYER && la.fac[1] && la.fac[2];
    if (spiked && keep && L->spiked) {
        uint64_t n = t.size - t.data_off;
        t.mem = malloc(n ? n : 1);
        if (pread(t.fd, t.mem, n, (off_t)t.data_off) == (ssize_t)n) spikes(&y, wrf + WRF_KEYS + 4, nk);
        ext_close();
    }

    // LevelMain: a group of one ({1, Rambi}) more on layer 0 (and one of the effect's copies), one each for the spikes'
    // and the generator on their layer; the KONG count and the object count one more, the other types' counts the
    // spikes' and effect's more (their factories 1-3's where the level has none)
    uint32_t e0 = la.end_at[0], e3 = y.niso ? la.end_at[SPIKE_LAYER] : la.all_at, ea = la.all_at;
    uint32_t g0 = 16 + (y.nefct ? 4 + 12u * (uint32_t)y.nefct : 0);
    int32_t more_of[5] = {1, y.actors, y.triggers, y.nefct, y.genrs};
    uint32_t nfac = 0;
    for (int f = 3; f < 5; f++) nfac += more_of[f] && !la.fac[f];
#define LM_AT(a) ((a) + ((a) >= e0 ? g0 : 0) + ((a) >= e3 ? 16u * y.niso : 0) + ((a) >= ea ? 12u * nfac : 0))
    put(&nlm, lm, e0);
    put32(&nlm, 1), put32(&nlm, 0), put64(&nlm, iso);
    if (y.nefct) put32(&nlm, (uint32_t)y.nefct);
    for (int k = 0; k < y.nefct; k++) put32(&nlm, 0), put64(&nlm, y.efct[k]);
    put(&nlm, lm + e0, e3 - e0);
    for (int k = 0; k < y.niso; k++) put32(&nlm, 1), put32(&nlm, 0), put64(&nlm, y.iso[k].pid);
    put(&nlm, lm + e3, ea - e3);
    for (int f = 3; f < 5; f++)
        if (more_of[f] && !la.fac[f]) put32(&nlm, FOURCC(k_fac_types[f])), put32(&nlm, (uint32_t)more_of[f]), put32(&nlm, K.fx.hash[f - 3]);
    put(&nlm, lm + ea, lmn - ea);
    set32(nlm.b + la.cnt_at[0], get32(lm + la.cnt_at[0]) + 1 + (y.nefct ? 1 : 0));
    if (y.niso) set32(nlm.b + LM_AT(la.cnt_at[SPIKE_LAYER]), get32(lm + la.cnt_at[SPIKE_LAYER]) + (uint32_t)y.niso);
    for (int f = 0; f < 5; f++)
        if (more_of[f] && la.fac[f]) set32(nlm.b + LM_AT(la.fac[f]), get32(lm + la.fac[f]) + (uint32_t)more_of[f]);
    set32(nlm.b + LM_AT(la.nf_at), (uint32_t)la.nf + nfac);
    set32(nlm.b + LM_AT(la.all_at), (uint32_t)(la.all + 1 + y.niso + y.nefct));
#undef LM_AT
    // WorldResFactory: the ids -> Rambi, the spikes'
    uint32_t more = 1 + (uint32_t)y.niso + (y.nefct ? 1 : 0);
    put(&nwrf, wrf, WRF_KEYS), put32(&nwrf, (uint32_t)nk + more), put(&nwrf, wrf + WRF_KEYS + 4, vo - WRF_KEYS - 4);
    put32(&nwrf, RAMBI_LAID_ID);
    for (int k = 0; k < y.niso; k++) put32(&nwrf, y.iso[k].id);
    if (y.nefct) put32(&nwrf, y.efct_id);
    put32(&nwrf, (uint32_t)nk + more), put(&nwrf, wrf + vo + 4, 12ull * nk);
    put32(&nwrf, 0), put64(&nwrf, iso);
    for (int k = 0; k < y.niso; k++) put32(&nwrf, 0), put64(&nwrf, y.iso[k].pid);
    if (y.nefct) put32(&nwrf, 0), put64(&nwrf, y.efct[0]);
    put(&nwrf, wrf + vo + 4 + 12ull * nk, wn - vo - 4 - 12ull * nk);
    edit_add(&y.ed, &t, olm, nlm.b, (uint32_t)nlm.n), edit_add(&y.ed, &t, owrf, nwrf.b, (uint32_t)nwrf.n);
    nlm.b = nwrf.b = NULL;

    // the added bytes, after the file's own (each 16-aligned): the copies, then the changed objects
    int na = y.ad.n, ne = y.ed.n;
    uint64_t own = t.size - t.data_off, cur = own;
    start = malloc(sizeof *start * (size_t)(na + ne)), size = malloc(sizeof *size * (size_t)(na + ne));
    for (int k = 0; k < na + ne; k++) {
        const uint8_t *b = k < na ? y.ad.a[k].b : y.ed.e[k - na].b;
        uint32_t n = k < na ? y.ad.a[k].n : y.ed.e[k - na].n;
        uint64_t s = (cur + 15) & ~15ull;
        put(&data, NULL, s - cur), put(&data, b, n);
        start[k] = (int64_t)s, size[k] = n, cur = s + n;
    }

    // the metadata: the level's, with the copies' types, objects, scripts and files added
    put(&meta, t.meta, t.prefix_len);
    put32(&meta, (uint32_t)y.ty.ntypes);
    for (int i = 0; i < t.ntypes; i++) put(&meta, t.meta + t.types[i].at, t.types[i].len);
    put(&meta, y.ty.types.b, y.ty.types.n);
    put32(&meta, (uint32_t)(t.nobjs + na));
    for (int i = 0; i < t.nobjs; i++) {
        const SfObj *ob = &t.objs[i];
        int k = y.ed.of[i] ? na + y.ed.of[i] - 1 : -1;
        put_align(&meta, 4);
        put64(&meta, ob->pid), put64(&meta, k < 0 ? ob->start : start[k]), put32(&meta, k < 0 ? ob->size : size[k]);
        put32(&meta, (uint32_t)ob->type);
    }
    for (int i = 0; i < na; i++) {
        put_align(&meta, 4);
        put64(&meta, y.ad.a[i].pid), put64(&meta, start[i]), put32(&meta, size[i]), put32(&meta, (uint32_t)y.ad.a[i].type);
    }
    put32(&meta, (uint32_t)y.ty.nscripts);
    for (int i = 0; i < y.ty.nscripts; i++) {
        bool own_s = i < t.nscripts;
        put32(&meta, own_s ? (uint32_t)t.scripts[i].file : get32(y.ty.scripts.b + 12 * (i - t.nscripts)));
        put_align(&meta, 4);
        put64(&meta, own_s ? t.scripts[i].lid : get64(y.ty.scripts.b + 12 * (i - t.nscripts) + 4));
    }
    put32(&meta, (uint32_t)(t.next + y.x.nadded));
    put(&meta, t.meta + t.ext_at, t.tail_at - t.ext_at);
    put(&meta, y.x.ext.b, y.x.ext.n);
    put(&meta, t.meta + t.tail_at, t.meta_len - t.tail_at);

    // laid out in the room made at start (with the spikes' there as the level is read)
    if (!keep) {
        L->meta_max = (uint32_t)meta.n + (room ? META_ROOM : 0);
        L->tail_max = cur - own + (room ? TAIL_ROOM : 0);
    } else if (meta.n > L->meta_max || cur - own > L->tail_max) {
        ok = -1;
        goto out;
    }
    uint64_t data_off = (0x30 + L->meta_max + 15) & ~15ull;
    L->size = data_off + own + L->tail_max, L->head_len = data_off, L->orig_off = t.data_off, L->orig_len = own;
    L->tail_len = L->tail_max;
    if (keep) {
        L->head = calloc(1, data_off);
        memcpy(L->head, t.hdr, 0x30);
        set_be32(L->head + 0x14, (uint32_t)meta.n), set_be64(L->head + 0x18, L->size), set_be64(L->head + 0x20, data_off);
        memcpy(L->head + 0x30, meta.b, meta.n);
        put(&data, NULL, L->tail_max - (cur - own));
        L->tail = data.b, data.b = NULL;
        if (y.niso)
            LOG("[rambi] level%d: %d pits of spikes Rambi breaks (%d zones)%s\n", L->scene, y.actors, y.triggers,
                y.nefct ? ", with 1-3's break effect" : "");
    }
    if (!keep) g_riders += riders, g_zones += zones;
    ok = 1;
out:
    if (!ok) LOG("[rambi] level%d: no Rambi (%s)\n", L->scene, why);
    for (int i = 0; i < y.ad.n; i++) free(y.ad.a[i].b);
    for (int i = 0; i < y.ed.n; i++) free(y.ed.e[i].b);
    free(y.ad.a), free(y.ed.e), free(y.ed.of), free(y.zones), free(start), free(size);
    free(lm), free(wrf), free(wda), free(y.ty.types.b), free(y.ty.scripts.b), free(meta.b), free(data.b), free(y.x.ext.b);
    free(nlm.b), free(nwrf.b), free(nwda.b), free(ptrs.b), free(hashes.b);
    sf_close(&t);
    return ok;
}

// The level's own asset file (sharedassetsN.assets, its scene's dependencies) with 1-3's added to its list of files.
// 1.0.0 (Unity 2022) draws the break effect only where the level's asset file lists 1-3's, the file of the emitters
// the effect's particle table links to (with only the level listing it the effect is missing); 1.1.0's draws it
// either way. Made for every level with spike zones (which have spikes he breaks is known only as a level is read):
// only the metadata changes. 1: made; 0: not needed (or can't be read)
static int build_assets(Laid *L, bool keep) {
    Sf t;
    char name[64];
    snprintf(name, sizeof name, "sharedassets%d.assets", SRC_LEVEL);
    int s = sf_ext(&R.src, name, R.src.next), ok = 0;
    if (!s || !sf_open(&t, L->path)) return 0;
    if (!sf_ext(&t, name, t.next) && t.next < 10000) {
        Buf meta = {0};
        put(&meta, t.meta, t.ext_at - 4), put32(&meta, (uint32_t)t.next + 1), put(&meta, t.meta + t.ext_at, t.tail_at - t.ext_at);
        put(&meta, R.src.meta + R.src.ext[s - 1].at, R.src.ext[s - 1].len), put(&meta, t.meta + t.tail_at, t.meta_len - t.tail_at);
        uint64_t data_off = (0x30 + meta.n + 15) & ~15ull, own = t.size - t.data_off;
        L->size = data_off + own, L->head_len = data_off, L->orig_off = t.data_off, L->orig_len = own, L->tail_len = 0;
        if (keep) {
            L->head = calloc(1, data_off);
            memcpy(L->head, t.hdr, 0x30), memcpy(L->head + 0x30, meta.b, meta.n);
            set_be32(L->head + 0x14, (uint32_t)meta.n), set_be64(L->head + 0x18, L->size), set_be64(L->head + 0x20, data_off);
        }
        free(meta.b);
        ok = 1;
    }
    sf_close(&t);
    return ok;
}

// ------------------------------------------------------------------ the game's reads
static bool g_asked;  // (rambi_levels_on)

bool rambi_levels_open(const char *romfs_dir) {
    rambi_levels_close();
    g_asked = true;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    snprintf(R.data_dir, sizeof R.data_dir, "%s/Data", romfs_dir);
    R.src.fd = -1;
    if (!read_classes(R.data_dir)) { LOG("[rambi] the game's script classes not found\n"); return false; }
    bool ok = rambi_read();
    if (ok) thorns_read();
    ext_close();
    if (ok && R.model >= 0 && silho_sets_read() < 2) LOG("[rambi] 8-4's sets for riding Rambi not found\n");
    if (!ok) { rambi_levels_close(); return false; }
    int skipped = 0;
    g_riders = g_zones = 0;
    for (int n = 0; n < 128 && g_nlaid + 2 <= LAID_MAX; n++) {
        if (!wanted(n)) continue;
        Laid *L = &g_laid[g_nlaid];
        memset(L, 0, sizeof *L);
        L->fd = -1, L->scene = n;
        snprintf(L->path, sizeof L->path, "%s/Data/level%d", romfs_dir, n);
        if (build(L, false, false) <= 0) { skipped++; continue; }
        g_nlaid++;
        if (!K.fx.ok || !g_laid[g_nlaid - 1].spiked) continue;
        L = &g_laid[g_nlaid];
        memset(L, 0, sizeof *L);
        L->fd = -1, L->scene = n, L->assets = true;
        snprintf(L->path, sizeof L->path, "%s/Data/sharedassets%d.assets", romfs_dir, n);
        if (build_assets(L, false) > 0) g_nlaid++;
    }
    int files = 0;
    for (int i = 0; i < g_nlaid; i++) files += g_laid[i].assets;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    LOG("[rambi] Always Rambi: laid into %d levels (%d without, %d asset files listing 1-3's), %d Kongs riding, %d spike "
        "zones, %.0f ms\n", g_nlaid - files, skipped, files, g_riders, g_zones,
        (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
    return g_nlaid - files > 0;
}

void rambi_levels_close(void) {
    for (int i = 0; i < g_nlaid; i++) laid_free(&g_laid[i]);
    g_nlaid = 0;
    for (int i = 0; i < R.n; i++) free(R.body[i]);
    free(R.links);
    thorns_free();
    sf_close(&R.src);
    memset(&R, 0, sizeof R);
    R.src.fd = -1;
    g_asked = false;
}

bool rambi_levels_on(void) { return g_asked; }

static Laid *laid_at(const char *path) {
    for (int i = 0; i < g_nlaid; i++)
        if (!strcmp(g_laid[i].path, path)) return &g_laid[i];
    return NULL;
}

uint64_t rambi_levels_size(const char *path, uint64_t size) {
    Laid *L = laid_at(path);
    return L ? L->size : size;
}

bool rambi_levels_read(const char *path, uint8_t *dst, uint64_t off, uint64_t n, bool *ok) {
    Laid *L = laid_at(path);
    if (!L) return false;
    pthread_mutex_lock(&g_lock);
    static uint64_t tick;
    *ok = true;
    if (!L->head) {  // (made again: only the two levels read last are kept, and every asset file made)
        int made = 0;
        Laid *old = NULL;
        for (int i = 0; i < g_nlaid && !L->assets; i++)
            if (g_laid[i].head && !g_laid[i].assets) {
                made++;
                if (!old || g_laid[i].used < old->used) old = &g_laid[i];
            }
        if (made >= 2) laid_free(old);
        uint64_t size = L->size;
        int built = L->assets ? build_assets(L, true) : build(L, true, true);
        if (built < 0) {
            LOG("[rambi] level%d: its spikes don't fit\n", L->scene);
            built = build(L, true, false);
        }
        if (built <= 0 || L->size != size) {
            LOG("[rambi] level%d%s: can't make it again\n", L->scene, L->assets ? "'s asset file" : "");
            laid_free(L);
            L->size = size, *ok = false;
        } else {
            L->fd = open(L->path, O_RDONLY | O_BINARY);
            if (L->fd < 0) laid_free(L), *ok = false;
        }
    }
    L->used = ++tick;
    uint64_t end = off + n;
    for (uint64_t p = off; *ok && p < end && p < L->size;) {
        uint64_t a = L->head_len, b = a + L->orig_len, k;
        if (p < a) {
            k = (end < a ? end : a) - p;
            memcpy(dst + (p - off), L->head + p, k);
        } else if (p < b) {
            k = (end < b ? end : b) - p;
            *ok = pread(L->fd, dst + (p - off), k, (off_t)(L->orig_off + (p - a))) == (ssize_t)k;
        } else {
            k = (end < L->size ? end : L->size) - p;
            memcpy(dst + (p - off), L->tail + (p - b), k);
        }
        p += k;
    }
    pthread_mutex_unlock(&g_lock);
    return true;
}
