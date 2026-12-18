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
// - the level's spike zones: triggers dealing hazard damage to every player, which hurt Rambi too and knock DK off
//   him. Rambi's own levels' thorns have zones that leave out Rambi with DK on him (and others that break them: here
//   the spikes are the level's scenery, so they stay). Zones that kill are left as they are.
// The changed objects are written again after the copies; the file's own bytes stay as they are, behind its grown
// metadata. Only the metadata and the added bytes are kept, for the level being read; they're made again each time
// another one is.
#include <fcntl.h>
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
    CID_MESH_RENDERER = 23, CID_SKINNED_MESH_RENDERER = 137, CID_MATERIAL = 21,
};
#define FOURCC_KONG 0x4b4f4e47u
enum { KONG_MIN = 1024 };  // (bytes: the Kongs' script objects are 1348 to 1796)
// A TriggerProxy: after m_Name, its m_Object (a PPtr) and m_Data (TriggerScriptData: shape_type, player_scalar,
// force_field, detection_flags, effect_flags, ..., damage_info, a managed reference to a DamageScriptData)
enum { ZONE_DETECTION = 40, ZONE_EFFECTS = 44, ZONE_DAMAGE = 68 };
enum {
    DAMAGE_HAZARD = 2,           // NDamageType.EDamageType kDamageType_Hazard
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
} Sf;

static void sf_close(Sf *f) {
    if (f->fd >= 0) close(f->fd);
    free(f->meta), free(f->types), free(f->objs), free(f->scripts), free(f->ext);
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
    if (pread(f->fd, b, n, (off_t)(f->data_off + (uint64_t)o->start)) != (ssize_t)n) { free(b); return NULL; }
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

// A spike zone (a TriggerProxy whose damage is kDamageType_Hazard): where its detection flags are, or 0
static uint32_t spike_zone(const uint8_t *b, uint32_t n) {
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
        uint32_t type = rd32(&d);  // (mDI_DamageType)
        return !d.bad && type == DAMAGE_HAZARD ? base + ZONE_DETECTION : 0;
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
} R;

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

// ------------------------------------------------------------------ a level with him
typedef struct {
    char path[1100];
    int scene, fd;
    uint64_t size, head_len, orig_off, orig_len, tail_len;  // the file as the game sees it: head, its own bytes, tail
    uint8_t *head, *tail;  // (NULL while not made)
    uint64_t used;
} Laid;
static Laid g_laid[96];
static int g_nlaid;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    Sf *t;
    Buf ext;  // externals added to the level's (their raw bytes), count in nadded
    int nadded;
    const char *added[64];
} Exts;
static int ext_index(Exts *x, const char *name, bool add) {  // the file's 1-based index in the level's list
    int i = sf_ext(x->t, name, x->t->next);
    if (i) return i;
    for (int k = 0; k < x->nadded; k++)
        if (!strcmp(x->added[k], name)) return x->t->next + k + 1;
    if (!add || x->nadded == 64) return 0;
    int s = sf_ext(&R.src, name, R.src.next);
    if (s) {
        put(&x->ext, R.src.meta + R.src.ext[s - 1].at, R.src.ext[s - 1].len);
    } else {  // (one 1-3 doesn't list, 8-4's: as the levels list their asset files, no asset path, GUID or type)
        static const uint8_t none[1 + 16 + 4];
        put(&x->ext, none, sizeof none), put(&x->ext, name, strlen(name) + 1);
    }
    x->added[x->nadded++] = name;
    return x->t->next + x->nadded;
}

// The level's own objects written again after the copies (their bytes malloc'd)
typedef struct { const SfObj *o; uint8_t *b; uint32_t n; } Edit;
typedef struct { Edit *e; int n, cap; int *of; } Edits;  // of: an object's edit (its place in the file's list) + 1
static void edit_add(Edits *d, const Sf *t, const SfObj *o, uint8_t *b, uint32_t n) {
    if (d->n == d->cap) d->e = realloc(d->e, sizeof *d->e * (d->cap = d->cap ? d->cap * 2 : 16));
    d->e[d->n++] = (Edit){o, b, n};
    d->of[o - t->objs] = d->n;
}

static int g_riders, g_zones;  // (counted while the levels are made at start, for the log)

static void laid_free(Laid *L) {
    free(L->head), free(L->tail);
    L->head = L->tail = NULL;
    if (L->fd >= 0) close(L->fd);
    L->fd = -1;
}


// Makes the level with Rambi: its size, and with keep its head and tail. false: it can't have him (logged).
static bool build(Laid *L, bool keep) {
    Sf t;
    if (!sf_open(&t, L->path)) { LOG("[rambi] level%d: can't read it\n", L->scene); return false; }
    bool ok = false;
    const char *why = "";
    Exts x = {.t = &t};
    Buf types = {0}, scripts = {0}, meta = {0}, data = {0}, nlm = {0}, nwrf = {0}, nwda = {0}, ptrs = {0}, hashes = {0};
    uint8_t *lm = NULL, *wrf = NULL, *wda = NULL, *body[TREE_MAX] = {0};
    Edits ed = {.of = calloc((size_t)t.nobjs + 1, sizeof(int))};
    int64_t *start = NULL;
    uint32_t *size = NULL;
    int riders = 0, zones = 0;
    uint32_t csize[TREE_MAX];
    int32_t type[TREE_MAX], add_cid[TREE_MAX], add_sti[TREE_MAX];
    int ntypes = t.ntypes, nscripts = t.nscripts, nadd = 0;
    SfObj *olm = find_class(&t, C_LEVEL_MAIN), *owrf = find_class(&t, C_RES_FACTORY), *owda = find_class(&t, C_WORLD_DATA);
    if (!olm || !owrf || !owda) { why = "its lists of objects not found"; goto out; }
    lm = sf_body(&t, olm, 0), wrf = sf_body(&t, owrf, 0), wda = sf_body(&t, owda, 0);
    if (!lm || !wrf || !wda) { why = "can't read its lists"; goto out; }
    int64_t base = t.objs[t.nobjs - 1].pid + 1, iso = base + R.iso;
    uint32_t name_len = olm->size >= MB_NAME + 4 ? get32(lm + MB_NAME) : UINT32_MAX;
    uint64_t world_at = MB_NAME + 4 + (((uint64_t)name_len + 3) & ~3ull);
    bool silho = R.model >= 0 && world_at + 4 <= olm->size && silhouette_world((int32_t)get32(lm + world_at));

    // the copies, their links set for this file
    for (int i = 0; i < R.n; i++) {
        uint32_t n = csize[i] = R.size[i];
        uint8_t *b = body[i] = malloc(n);
        memcpy(b, R.body[i], n);
        for (int k = R.first[i]; k < R.first[i + 1]; k++) {
            const Link *l = &R.links[k];
            if (l->local >= 0) {
                set32(b + l->off, 0), set64(b + l->off + 4, base + l->local);
            } else if (silho && l->silho) {
                int fi = ext_index(&x, SILHO_FILE, true);
                if (!fi) { why = "8-4's file missing"; goto out; }
                set32(b + l->off, (uint32_t)fi), set64(b + l->off + 4, l->silho);
            } else if (l->ambiguous) {  // (left as it is: right only where the file has the same index here)
                if (ext_index(&x, l->file, false) != l->raw) { why = "another file where 1-3 has one of Rambi's"; goto out; }
            } else {
                int fi = ext_index(&x, l->file, true);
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
        csize[i] = n - CONNECTION * (uint32_t)(nc - kept);
    }

    // their types: the level's of the same class (a MonoBehaviour's: of the same script), or 1-3's added
    for (int i = 0; i < R.n; i++) {
        const SfType *st = &R.src.types[R.type[i]];
        int k = -1;  // (a MonoBehaviour's script, in the level's list)
        type[i] = -1;
        if (st->cid == 114) {
            const SfScript *ss = &R.src.scripts[st->sti];
            const char *file = ss->file > 0 ? R.src.ext[ss->file - 1].name : "";
            int fi = ext_index(&x, file, true);
            if (!fi) { why = "a script's file missing"; goto out; }
            for (int s = 0; s < t.nscripts && k < 0; s++)
                if (t.scripts[s].lid == ss->lid && t.scripts[s].file == fi) k = s;
            for (int s = 0; s < nscripts - t.nscripts && k < 0; s++)
                if (get64(scripts.b + 12 * s + 4) == ss->lid && (int)get32(scripts.b + 12 * s) == fi) k = t.nscripts + s;
            if (k < 0) put32(&scripts, (uint32_t)fi), put64(&scripts, ss->lid), k = nscripts++;
        }
        for (int s = 0; s < t.ntypes && type[i] < 0; s++)
            if (t.types[s].cid == st->cid && (st->cid != 114 || t.types[s].sti == k)) type[i] = s;
        for (int s = 0; s < nadd && type[i] < 0; s++)
            if (add_cid[s] == st->cid && (st->cid != 114 || add_sti[s] == k)) type[i] = t.ntypes + s;
        if (type[i] < 0) {
            size_t at = types.n;
            put(&types, R.src.meta + st->at, st->len);
            if (st->cid == 114) types.b[at + 5] = (uint8_t)k, types.b[at + 6] = (uint8_t)(k >> 8);
            add_cid[nadd] = st->cid, add_sti[nadd++] = k;
            type[i] = ntypes++;
        }
    }

    // LevelMain: a group of one ({1, Rambi}) more on layer 0, the KONG count and the object count one more
    uint32_t lmn = olm->size, lo = (uint32_t)GA(LEVEL_MAIN_LAYERS), end0 = 0, kong_at = 0, all_at;
    Rd r = {lm, lmn, lo, false};
    int32_t nl = (int32_t)rd32(&r), groups0 = 0;
    if (nl < 1 || nl > 256) r.bad = true;
    for (int32_t l = 0; l < nl && !r.bad; l++) {
        int32_t ng = (int32_t)rd32(&r);
        if (ng < 0 || ng > 1000000) r.bad = true;
        if (!l) groups0 = ng;
        for (int32_t g = 0; g < ng && !r.bad; g++) {
            int32_t c = (int32_t)rd32(&r);
            if (c < 0 || c > 1000000) r.bad = true;
            else rd_skip(&r, 12ull * c);
        }
        if (!l) end0 = (uint32_t)r.o;
    }
    int32_t nf = (int32_t)rd32(&r);  // the factories: {type, count, file}
    if (nf < 1 || nf > 10000) r.bad = true;
    for (int32_t k = 0; k < nf && !r.bad; k++) {
        rd_need(&r, 12);
        if (!r.bad && get32(lm + r.o) == FOURCC_KONG) kong_at = (uint32_t)r.o + 4;
        rd_skip(&r, 12);
    }
    all_at = (uint32_t)r.o;
    int32_t all = (int32_t)rd32(&r);
    if (r.bad || !kong_at || all < 1) { why = "LevelMain's lists"; goto out; }
    put(&nlm, lm, end0);
    put32(&nlm, 1), put32(&nlm, 0), put64(&nlm, iso);
    put(&nlm, lm + end0, lmn - end0);
    set32(nlm.b + lo + 4, (uint32_t)groups0 + 1);
    set32(nlm.b + kong_at + 16, get32(lm + kong_at) + 1);
    set32(nlm.b + all_at + 16, (uint32_t)all + 1);

    // WorldResFactory: the id -> Rambi
    uint32_t wn = owrf->size;
    int32_t nk = wn >= WRF_KEYS + 4 ? (int32_t)get32(wrf + WRF_KEYS) : -1;
    uint64_t vo = WRF_KEYS + 4 + 4ull * (nk > 0 ? nk : 0);
    if (nk < 1 || vo + 4 + 12ull * nk > wn || (int32_t)get32(wrf + vo) != nk) { why = "WorldResFactory's map"; goto out; }
    for (int32_t k = 0; k < nk; k++)
        if (get32(wrf + WRF_KEYS + 4 + 4 * k) == RAMBI_LAID_ID) { why = "Rambi's id taken"; goto out; }
    put(&nwrf, wrf, WRF_KEYS), put32(&nwrf, (uint32_t)nk + 1), put(&nwrf, wrf + WRF_KEYS + 4, vo - WRF_KEYS - 4);
    put32(&nwrf, RAMBI_LAID_ID), put32(&nwrf, (uint32_t)nk + 1), put(&nwrf, wrf + vo + 4, 12ull * nk);
    put32(&nwrf, 0), put64(&nwrf, iso), put(&nwrf, wrf + vo + 4 + 12ull * nk, wn - vo - 4 - 12ull * nk);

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
        int fi = ext_index(&x, file, true);
        if (!fi) { why = "a file of Rambi's animations missing"; goto out; }
        put32(&ptrs, (uint32_t)fi), put64(&ptrs, s < 4 ? R.set_pid[s] : R.silho_set[s - 4]), put32(&hashes, h);
    }
    int32_t m = (int32_t)(hashes.n / 4);
    put(&nwda, wda, at), put32(&nwda, (uint32_t)(c + m)), put(&nwda, wda + at + 4, names - 4 - (at + 4));
    put(&nwda, ptrs.b, ptrs.n), put32(&nwda, (uint32_t)(c + m)), put(&nwda, wda + names, 4ull * c);
    put(&nwda, hashes.b, hashes.n), put(&nwda, wda + names + 4ull * c, owda->size - names - 4ull * c);
    edit_add(&ed, &t, olm, nlm.b, (uint32_t)nlm.n), edit_add(&ed, &t, owrf, nwrf.b, (uint32_t)nwrf.n);
    edit_add(&ed, &t, owda, nwda.b, (uint32_t)nwda.n);
    nlm.b = nwrf.b = nwda.b = NULL;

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
        edit_add(&ed, &t, o, b, o->size);
        riders++;
    }
    // the spike zones: not hurting Rambi with DK on him
    for (int i = 0; i < t.nobjs; i++) {
        SfObj *o = &t.objs[i];
        if (class_of(&t, o) != C_TRIGGER) continue;
        uint8_t *b = sf_body(&t, o, 0);
        uint32_t z = b ? spike_zone(b, o->size) : 0;
        if (!z || get32(b + z) != ZONE_PLAYERS || get32(b + z - ZONE_DETECTION + ZONE_EFFECTS) != ZONE_SPIKES) {
            free(b);
            continue;
        }
        set32(b + z, ZONE_NOT_RIDING);
        edit_add(&ed, &t, o, b, o->size);
        zones++;
    }

    // the added bytes, after the file's own (each 16-aligned): the copies, then the changed objects
    uint64_t own = t.size - t.data_off, cur = own;
    start = malloc(sizeof *start * (size_t)(R.n + ed.n)), size = malloc(sizeof *size * (size_t)(R.n + ed.n));
    for (int k = 0; k < R.n + ed.n; k++) {
        const uint8_t *b = k < R.n ? body[k] : ed.e[k - R.n].b;
        uint32_t n = k < R.n ? csize[k] : ed.e[k - R.n].n;
        uint64_t s = (cur + 15) & ~15ull;
        put(&data, NULL, s - cur), put(&data, b, n);
        start[k] = (int64_t)s, size[k] = n, cur = s + n;
    }

    // the metadata: the level's, with the copies' types, objects, scripts and files added
    put(&meta, t.meta, t.prefix_len);
    put32(&meta, (uint32_t)ntypes);
    for (int i = 0; i < t.ntypes; i++) put(&meta, t.meta + t.types[i].at, t.types[i].len);
    put(&meta, types.b, types.n);
    put32(&meta, (uint32_t)(t.nobjs + R.n));
    for (int i = 0; i < t.nobjs; i++) {
        const SfObj *ob = &t.objs[i];
        int k = ed.of[i] ? R.n + ed.of[i] - 1 : -1;
        put_align(&meta, 4);
        put64(&meta, ob->pid), put64(&meta, k < 0 ? ob->start : start[k]), put32(&meta, k < 0 ? ob->size : size[k]);
        put32(&meta, (uint32_t)ob->type);
    }
    for (int i = 0; i < R.n; i++) {
        put_align(&meta, 4);
        put64(&meta, base + i), put64(&meta, start[i]), put32(&meta, size[i]), put32(&meta, (uint32_t)type[i]);
    }
    put32(&meta, (uint32_t)nscripts);
    for (int i = 0; i < nscripts; i++) {
        bool own_s = i < t.nscripts;
        put32(&meta, own_s ? (uint32_t)t.scripts[i].file : get32(scripts.b + 12 * (i - t.nscripts)));
        put_align(&meta, 4);
        put64(&meta, own_s ? t.scripts[i].lid : get64(scripts.b + 12 * (i - t.nscripts) + 4));
    }
    put32(&meta, (uint32_t)(t.next + x.nadded));
    put(&meta, t.meta + t.ext_at, t.tail_at - t.ext_at);
    put(&meta, x.ext.b, x.ext.n);
    put(&meta, t.meta + t.tail_at, t.meta_len - t.tail_at);

    uint64_t data_off = (0x30 + meta.n + 15) & ~15ull;
    L->size = data_off + cur, L->head_len = data_off, L->orig_off = t.data_off, L->orig_len = own, L->tail_len = cur - own;
    if (keep) {
        L->head = calloc(1, data_off);
        memcpy(L->head, t.hdr, 0x30);
        set_be32(L->head + 0x14, (uint32_t)meta.n), set_be64(L->head + 0x18, L->size), set_be64(L->head + 0x20, data_off);
        memcpy(L->head + 0x30, meta.b, meta.n);
        L->tail = data.b, data.b = NULL;
    }
    if (!keep) g_riders += riders, g_zones += zones;
    ok = true;
out:
    if (!ok) LOG("[rambi] level%d: no Rambi (%s)\n", L->scene, why);
    for (int i = 0; i < R.n; i++) free(body[i]);
    for (int i = 0; i < ed.n; i++) free(ed.e[i].b);
    free(ed.e), free(ed.of), free(start), free(size);
    free(lm), free(wrf), free(wda), free(types.b), free(scripts.b), free(meta.b), free(data.b), free(x.ext.b);
    free(nlm.b), free(nwrf.b), free(nwda.b), free(ptrs.b), free(hashes.b);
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
    ext_close();
    if (ok && R.model >= 0 && silho_sets_read() < 2) LOG("[rambi] 8-4's sets for riding Rambi not found\n");
    if (!ok) { rambi_levels_close(); return false; }
    int skipped = 0;
    g_riders = g_zones = 0;
    for (int n = 0; n < 128 && g_nlaid < 96; n++) {
        if (!wanted(n)) continue;
        Laid *L = &g_laid[g_nlaid];
        memset(L, 0, sizeof *L);
        L->fd = -1, L->scene = n;
        snprintf(L->path, sizeof L->path, "%s/Data/level%d", romfs_dir, n);
        if (build(L, false)) g_nlaid++;
        else skipped++;
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    LOG("[rambi] Always Rambi: laid into %d levels (%d without), %d Kongs riding, %d spike zones, %.0f ms\n", g_nlaid,
        skipped, g_riders, g_zones, (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6);
    return g_nlaid > 0;
}

void rambi_levels_close(void) {
    for (int i = 0; i < g_nlaid; i++) laid_free(&g_laid[i]);
    g_nlaid = 0;
    for (int i = 0; i < R.n; i++) free(R.body[i]);
    free(R.links);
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
    if (!L->head) {  // (made again: only the two read last are kept)
        int made = 0;
        Laid *old = NULL;
        for (int i = 0; i < g_nlaid; i++)
            if (g_laid[i].head) {
                made++;
                if (!old || g_laid[i].used < old->used) old = &g_laid[i];
            }
        if (made >= 2) laid_free(old);
        uint64_t size = L->size;
        if (!build(L, true) || L->size != size) {
            LOG("[rambi] level%d: can't make it again\n", L->scene);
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
