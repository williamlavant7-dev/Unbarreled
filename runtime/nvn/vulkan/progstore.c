// The store of prepared programs (Settings > Prepare all shaders: exec.c prep_fill): each program's SPIR-V and the
// driver's pipeline cache data for it, read when the game first draws with it. The other caches are read or loaded
// whole at every start (cache/spirv.pack, cache/vk_pipelines.bin): with the 4900 programs of DKCR 1.1.0 they were over
// 700 MB and 350 MB, most of it for levels the session never enters.
// The pipeline data is kept for groups of programs (ShaderRec.group), several keys on one entry: NVIDIA's driver puts
// 1.3 MB of its own into every pipeline cache, and then about 0.2 MB for each pipeline.
// Two files: cache/programs.pack, the entries one after another, and cache/programs.idx, where each is (StoreEnt), read
// at the start. An entry is written before its index record, so a game closed while preparing leaves only whole ones,
// and the next run goes on from there. cache/programs.tag: this build, the translator, the GPU and its driver;
// another empties the store.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

#include "../../rt.h"
#include "../shader_prep.h"
#include "shaders.h"

#define STORE_PACK "cache/programs.pack"
#define STORE_IDX "cache/programs.idx"
#define STORE_TAG "cache/programs.tag"
#define STORE_MAX (256u << 20)  // one entry, unpacked

typedef struct { uint64_t key; int64_t off; uint32_t bytes, full; } StoreEnt;  // full: unpacked size (== bytes: stored as is)
static StoreEnt *tab;
static size_t tab_cap, tab_n;
static FILE *pack_f, *idx_f;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static StoreEnt *find(uint64_t key) {  // (lock)
    if (!tab_cap) return NULL;
    for (size_t j = key & (tab_cap - 1); tab[j].key; j = (j + 1) & (tab_cap - 1))
        if (tab[j].key == key) return &tab[j];
    return NULL;
}
static bool add(StoreEnt e) {  // (lock)
    if (tab_n * 2 >= tab_cap) {
        size_t cap = tab_cap ? tab_cap * 2 : 4096;
        StoreEnt *t = calloc(cap, sizeof *t);
        if (!t) return false;
        for (size_t i = 0; i < tab_cap; i++)
            if (tab[i].key) {
                size_t j = tab[i].key & (cap - 1);
                while (t[j].key) j = (j + 1) & (cap - 1);
                t[j] = tab[i];
            }
        free(tab);
        tab = t, tab_cap = cap;
    }
    size_t j = e.key & (tab_cap - 1);
    while (tab[j].key && tab[j].key != e.key) j = (j + 1) & (tab_cap - 1);
    if (!tab[j].key) tab_n++;
    tab[j] = e;
    return true;
}

static void store_open(void) {
    if (!shader_prep_all()) {  // (switched off: the space back)
        remove(STORE_IDX);
        remove(STORE_PACK);
        remove(STORE_TAG);
        return;
    }
    char tag[1024];
    renderer_cache_tag(tag, sizeof tag);
    if (!shader_cache_tag_ok(STORE_TAG, tag)) {
        remove(STORE_IDX);
        remove(STORE_PACK);
        shader_cache_tag_write(STORE_TAG, tag);  // (makes cache/)
    }
    pack_f = fopen(STORE_PACK, "a+b");  // (writes go to the end; reads anywhere)
    if (!pack_f) return;
    fseeko(pack_f, 0, SEEK_END);
    int64_t size = ftello(pack_f);
    FILE *f = fopen(STORE_IDX, "rb");
    size_t good = 0;
    bool torn = false;
    if (f) {
        StoreEnt e;
        size_t got;
        while ((got = fread(&e, 1, sizeof e, f)) == sizeof e) {
            if (!e.key || e.off < 0 || !e.full || e.full > STORE_MAX || e.bytes > e.full || e.off + e.bytes > size || !add(e)) break;
            good++;
        }
        torn = got != 0;
        fclose(f);
    }
    if (torn) {  // (a record cut short: the good ones written again)
        shader_cache_write(STORE_IDX, NULL, 0);
        FILE *w = fopen(STORE_IDX, "ab");
        for (size_t i = 0; w && i < tab_cap; i++) if (tab[i].key) fwrite(&tab[i], sizeof tab[i], 1, w);
        if (w) fclose(w);
    }
    idx_f = fopen(STORE_IDX, "ab");
    if (good) LOG("[vk] program store: %zu entries, %.1f MB\n", good, size / 1048576.0);
}

void vk_store_start(void) { pthread_once(&once, store_open); }

bool vk_store_has(uint64_t key) {
    pthread_once(&once, store_open);
    pthread_mutex_lock(&lock);
    bool has = find(key ? key : 1) != NULL;
    pthread_mutex_unlock(&lock);
    return has;
}

void vk_store_put(uint64_t key, const void *data, size_t n) { vk_store_put_n(&key, 1, data, n, true); }

// One entry under several keys; pack: compressed
void vk_store_put_n(const uint64_t *keys, int nkeys, const void *data, size_t n, bool pack) {
    pthread_once(&once, store_open);
    if (!n || n > STORE_MAX || nkeys < 1 || (nkeys == 1 && vk_store_has(keys[0]))) return;
    uLongf zn = compressBound((uLong)n);
    uint8_t *z = pack ? malloc(zn) : NULL;
    const void *src = data;
    size_t bytes = n;
    if (z && compress2(z, &zn, data, (uLong)n, 1) == Z_OK && zn < n) src = z, bytes = zn;  // (1: the fastest)
    pthread_mutex_lock(&lock);
    if (pack_f && idx_f) {
        bool ok = !fseeko(pack_f, 0, SEEK_END) && fwrite(src, 1, bytes, pack_f) == bytes && fflush(pack_f) == 0;
        StoreEnt e = {0, ok ? ftello(pack_f) - (int64_t)bytes : -1, (uint32_t)bytes, (uint32_t)n};
        ok = e.off >= 0;
        for (int i = 0; ok && i < nkeys; i++) {
            e.key = keys[i] ? keys[i] : 1;
            ok = fwrite(&e, sizeof e, 1, idx_f) == 1;
            if (ok) add(e);
        }
        if (!ok || fflush(idx_f) != 0) {  // (the drive is full: nothing more is kept)
            LOG("[vk] program store: couldn't write\n");
            fclose(idx_f);
            idx_f = NULL;
        }
    }
    pthread_mutex_unlock(&lock);
    free(z);
}

int64_t vk_store_place(uint64_t key) {
    pthread_once(&once, store_open);
    pthread_mutex_lock(&lock);
    StoreEnt *p = find(key ? key : 1);
    int64_t off = p ? p->off : -1;
    pthread_mutex_unlock(&lock);
    return off;
}

void *vk_store_get(uint64_t key, size_t *n) {
    pthread_once(&once, store_open);
    pthread_mutex_lock(&lock);
    StoreEnt *p = find(key ? key : 1), e = p ? *p : (StoreEnt){0};
    uint8_t *d = p ? malloc(e.bytes) : NULL;
    if (d && (fseeko(pack_f, e.off, SEEK_SET) || fread(d, 1, e.bytes, pack_f) != e.bytes)) free(d), d = NULL;
    pthread_mutex_unlock(&lock);
    if (d && e.bytes != e.full) {
        uint8_t *u = malloc(e.full);
        uLongf got = e.full;
        if (u && (uncompress(u, &got, d, e.bytes) != Z_OK || got != e.full)) free(u), u = NULL;  // (the zlib sum checks it)
        free(d);
        d = u;
    }
    if (d) *n = e.full;
    return d;
}
