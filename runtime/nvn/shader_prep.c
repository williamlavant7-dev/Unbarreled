// Shader variant records, the recorder and first-visit counts (see shader_prep.h).
#include <dirent.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "nvn.h"
#include "../game_addresses.h"
#include "shader_prep.h"
#include "../settings.h"

uint64_t shader_code_hash(const uint8_t *code, size_t n) {  // FNV-1a, 64-bit
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) { h ^= code[i]; h *= 0x100000001B3ull; }
    return h;
}

uint64_t shader_stage_hash(const struct NvnShaderStage *s) {
    if (!s->code_addr || !s->const_offset) return 0;
    return shader_code_hash((const uint8_t *)(uintptr_t)s->code_addr, (size_t)s->const_offset + s->const_size);
}

// ------------------------------------------------------------------ stale-program detector (shader_prep.h)
static uint32_t fp_len(const struct NvnShaderStage *s) { return s->const_offset ? s->const_offset + s->const_size : 0; }

static void fp_sample(const struct NvnShaderStage *s, uint32_t len, uint32_t w[4]) {
    const uint32_t *code = (const uint32_t *)(uintptr_t)s->code_addr;
    uint32_t n = len / 4;  // (len >= 4: checked by the caller)
    w[0] = code[n > 0x20 ? 0x20 : 0];  // the first instruction word (after the NVN header and the program header)
    w[1] = code[n / 3];
    w[2] = code[2 * (n / 3)];
    w[3] = code[n - 1];                // the last word of the constants
}

void shader_fp_check(ShaderFp *fp, const struct NvnShaderStage *s, const char *stage) {
    if (fp->state == 2) return;
    uint32_t len = fp_len(s), w[4];
    if (fp->state == 0) {
        if (!s->code_addr || len < 4) { fp->state = 2; return; }
        fp->hash = shader_stage_hash(s);
        fp->len = len;
        fp_sample(s, len, fp->w);
        fp->state = 1;
        return;
    }
    if (len == fp->len && s->code_addr) {
        fp_sample(s, len, w);
        if (!memcmp(w, fp->w, sizeof w)) return;
    }
    fp->state = 2;  // (reported once per fingerprint: no per-draw rehash after this)
    static _Atomic int logged;
    if (atomic_fetch_add(&logged, 1) < 16)
        LOG("[shader] stale program: code %" PRIx64 " was %016" PRIx64 " now %016" PRIx64 " (stage %s, %#x -> %#x bytes)\n",
            s->code_addr, fp->hash, s->code_addr && len ? shader_stage_hash(s) : 0, stage, fp->len, len);
}

uint8_t shader_topo_class(uint32_t mode) { return mode == 0 ? 0 : mode == 1 || mode == 3 ? 1 : 2; }

// ------------------------------------------------------------------ text form
// G vs=<hash> fs=<hash> f=<flags> a=<attrib,...> s=<stride/divisor,...> c=<format[:view],...> d=<depth> n=<samples>
//   m=<channel mask> b=<blend enables> B=<blend state of each target, 16 hex digits,...> k=<a2c> t=<topology> p=<fill>
// C cs=<hash> l=<x,y,z>
void shader_rec_format(const ShaderRec *r, char *out, size_t n) {
    size_t o = 0;
#define PUT(...) do { if (o < n) o += (size_t)snprintf(out + o, n - o, __VA_ARGS__); } while (0)
    if (r->kind == 'C') {
        PUT("C cs=%016" PRIx64 " l=%u,%u,%u", r->vs, r->local[0], r->local[1], r->local[2]);
        return;
    }
    PUT("G vs=%016" PRIx64 " fs=%016" PRIx64 " f=%x a=", r->vs, r->fs, r->flags);
    for (int i = 0; i < r->nattrib; i++) PUT("%s%x", i ? "," : "", r->attrib[i]);
    PUT(" s=");
    for (int i = 0; i < r->nstream; i++) PUT("%s%x/%x", i ? "," : "", r->stream[i][0], r->stream[i][1]);
    PUT(" c=");
    for (int i = 0; i < r->ncolor; i++) {
        PUT("%s%x", i ? "," : "", r->color[i]);
        if (r->cview[i]) PUT(":%x", r->cview[i]);
    }
    PUT(" d=%x n=%u m=%x b=%x B=", r->depth, r->samples, r->channel_mask, r->blend_on);
    bool first = true;
    for (int i = 0; i < 8; i++) {
        if (!((r->blend_on >> i) & 1)) continue;
        PUT("%s", first ? "" : ",");
        first = false;
        for (int k = 0; k < 8; k++) PUT("%02x", r->blend[i][k]);
    }
    PUT(" k=%u t=%u p=%u", r->a2c, r->topo, r->poly_fill);
#undef PUT
}

static const char *field(const char *line, const char *name) {  // value after " name=" (or at the start)
    size_t l = strlen(name);
    for (const char *p = line; (p = strstr(p, name)); p++)
        if ((p == line || p[-1] == ' ') && p[l] == '=') return p + l + 1;
    return NULL;
}

static int hex_list(const char *p, uint32_t *out, int max) {  // "a,b,c" (hex) up to a space / the end
    int n = 0;
    while (p && *p && *p != ' ' && *p != '\n' && *p != '\r' && n < max) {
        char *e;
        out[n++] = (uint32_t)strtoul(p, &e, 16);
        if (e == p) return -1;
        p = *e == ',' ? e + 1 : e;
    }
    return n;
}

bool shader_rec_parse(const char *line, ShaderRec *r) {
    memset(r, 0, sizeof *r);
    while (*line == ' ' || *line == '\t') line++;
    if (line[0] != 'G' && line[0] != 'C') return false;
    r->kind = line[0];
    const char *v;
    if (r->kind == 'C') {
        if (!(v = field(line, "cs"))) return false;
        r->vs = strtoull(v, NULL, 16);
        if (!(v = field(line, "l"))) return false;
        for (int i = 0; i < 3; i++) {  // (decimal)
            char *e;
            r->local[i] = (uint32_t)strtoul(v, &e, 10);
            if (e == v) return false;
            v = *e == ',' ? e + 1 : e;
        }
        return r->vs != 0;
    }
    if (!(v = field(line, "vs"))) return false;
    r->vs = strtoull(v, NULL, 16);
    if (!(v = field(line, "fs"))) return false;
    r->fs = strtoull(v, NULL, 16);
    if ((v = field(line, "o"))) r->group = (uint32_t)strtoul(v, NULL, 16);  // (add_programs)
    if ((v = field(line, "f"))) r->flags = (uint8_t)strtoul(v, NULL, 16);
    int n = (v = field(line, "a")) ? hex_list(v, r->attrib, 16) : 0;
    if (n < 0) return false;
    r->nattrib = (uint8_t)n;
    if ((v = field(line, "s"))) {
        while (*v && *v != ' ' && r->nstream < 16) {
            char *e;
            r->stream[r->nstream][0] = (uint32_t)strtoul(v, &e, 16);
            if (*e != '/') return false;
            r->stream[r->nstream][1] = (uint32_t)strtoul(e + 1, &e, 16);
            r->nstream++;
            v = *e == ',' ? e + 1 : e;
        }
    }
    if ((v = field(line, "c"))) {
        while (*v && *v != ' ' && r->ncolor < 8) {
            char *e;
            r->color[r->ncolor] = (uint32_t)strtoul(v, &e, 16);
            if (*e == ':') r->cview[r->ncolor] = (uint32_t)strtoul(e + 1, &e, 16);
            r->ncolor++;
            v = *e == ',' ? e + 1 : e;
        }
    }
    if ((v = field(line, "d"))) r->depth = (uint32_t)strtoul(v, NULL, 16);
    r->samples = (v = field(line, "n")) ? (uint32_t)strtoul(v, NULL, 16) : 1;
    if (!r->samples) r->samples = 1;
    if ((v = field(line, "m"))) r->channel_mask = (uint32_t)strtoul(v, NULL, 16);
    if ((v = field(line, "b"))) r->blend_on = (uint8_t)strtoul(v, NULL, 16);
    if ((v = field(line, "B"))) {
        for (int i = 0; i < 8; i++) {
            if (!((r->blend_on >> i) & 1)) continue;
            for (int k = 0; k < 8; k++) {
                unsigned b;
                if (sscanf(v, "%2x", &b) != 1) return false;
                r->blend[i][k] = (uint8_t)b;
                v += 2;
            }
            if (*v == ',') v++;
        }
    }
    if ((v = field(line, "k"))) r->a2c = (uint8_t)strtoul(v, NULL, 16);
    r->topo = (v = field(line, "t")) ? (uint8_t)strtoul(v, NULL, 16) : 2;
    r->poly_fill = (v = field(line, "p")) ? (uint8_t)strtoul(v, NULL, 16) : 1;
    return r->vs && r->fs;
}

// ------------------------------------------------------------------ recorder (LARECOMP_RECORD_KEYS)
static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t *rec_seen;  // line hashes (open addressing, 0 = empty)
static size_t rec_cap, rec_n;

static bool seen_add(uint64_t h) {  // false: already there
    if (!h) h = 1;
    if (rec_n * 2 >= rec_cap) {
        size_t cap = rec_cap ? rec_cap * 2 : 4096;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < rec_cap; i++)
            if (rec_seen[i]) {
                size_t j = rec_seen[i] & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = rec_seen[i];
            }
        free(rec_seen);
        rec_seen = t, rec_cap = cap;
    }
    size_t j = h & (rec_cap - 1);
    while (rec_seen[j]) {
        if (rec_seen[j] == h) return false;
        j = (j + 1) & (rec_cap - 1);
    }
    rec_seen[j] = h;
    rec_n++;
    return true;
}

static const char *rec_path(void) {
    static const char *p;
    static int done;
    if (!done) { p = getenv("LARECOMP_RECORD_KEYS"); if (p && !*p) p = NULL; done = 1; }
    return p;
}

bool shader_rec_recording(void) { return rec_path() != NULL || shader_seen_on(); }

void shader_rec_note(const ShaderRec *r) {
    shader_seen_note(r);  // (the player's own list: queued, written off this thread)
    const char *path = rec_path();
    if (!path) return;
    char line[2048];
    shader_rec_format(r, line, sizeof line);
    pthread_mutex_lock(&rec_lock);
    static bool loaded;
    if (!loaded) {  // (an earlier run's records: appended to, never repeated)
        loaded = true;
        FILE *f = fopen(path, "r");
        char l[2048];
        while (f && fgets(l, sizeof l, f)) {
            l[strcspn(l, "\r\n")] = 0;
            if (l[0] == 'G' || l[0] == 'C') seen_add(shader_code_hash((const uint8_t *)l, strlen(l)));
        }
        if (f) fclose(f);
    }
    if (seen_add(shader_code_hash((const uint8_t *)line, strlen(line)))) {
        FILE *f = fopen(path, "a");
        if (f) { fprintf(f, "%s\n", line); fclose(f); }
    }
    pthread_mutex_unlock(&rec_lock);
}

// ------------------------------------------------------------------ first visits
// (once per program / pipeline / compute shader for the process: a reboot into another seed builds them again, from
// the system's shader caches)
void shader_first_visit(const char *what, uint64_t a, uint64_t b, uint64_t id) {
    static _Atomic int n;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static uint64_t *seen;
    static size_t cap, cnt;
    uint64_t h = id ^ (uint64_t)(uint8_t)what[1] << 56;
    if (!h) h = 1;
    pthread_mutex_lock(&lock);
    if (cnt * 2 >= cap) {
        size_t nc = cap ? cap * 2 : 1024;
        uint64_t *t = calloc(nc, sizeof *t);
        for (size_t i = 0; i < cap; i++)
            if (seen[i]) {
                size_t j = seen[i] & (nc - 1);
                while (t[j]) j = (j + 1) & (nc - 1);
                t[j] = seen[i];
            }
        free(seen);
        seen = t, cap = nc;
    }
    size_t j = h & (cap - 1);
    while (seen[j] && seen[j] != h) j = (j + 1) & (cap - 1);
    bool fresh = !seen[j];
    if (fresh) seen[j] = h, cnt++;
    pthread_mutex_unlock(&lock);
    if (!fresh) return;
    int k = ++n;
    if (b) LOG("[shader] first visit %d: %s %016" PRIx64 " %016" PRIx64 "\n", k, what, a, b);
    else LOG("[shader] first visit %d: %s %016" PRIx64 "\n", k, what, a);
}

// ------------------------------------------------------------------ index of the game files' shaders
// Every shader in the player's game files, by code hash: Unity's Shader and ComputeShader objects (DKCR: idx_unity),
// and the BNSH containers (nn::gfx shader files) in the shader archives (*.bfsha), the effects (*.ptcl) and the UI
// archives (*.arc). Only locations are kept (file, offset; in an LZ4 block: the block's too). After them, the shaders
// of the player's code cache (SHADER_CODE_FILE, shader_seen.c: idx_code).
typedef struct {
    uint64_t hash;
    uint32_t file, off, size, const_offset, const_size;
    uint32_t zoff, zsize, zdec;  // zsize != 0: off is in the LZ4 block of zsize bytes at zoff, zdec bytes decompressed
} IdxEnt;
static IdxEnt *idx_tab;
static size_t idx_cap, idx_n;
typedef struct { char *path; uint8_t *mem; } IdxSrc;  // a game file, or (the main module's read-only data) memory
static IdxSrc *idx_files;
static int idx_nfiles;
static size_t idx_n_game;    // entries from the game files (the rest: the code cache)
static int idx_code_file = -1;  // the code cache's idx_files index

static void idx_add(IdxEnt e) {
    uint64_t h = e.hash;
    if (!h) return;
    if (idx_n * 2 >= idx_cap) {
        size_t cap = idx_cap ? idx_cap * 2 : 16384;
        IdxEnt *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < idx_cap; i++)
            if (idx_tab[i].hash) {
                size_t j = idx_tab[i].hash & (cap - 1);
                while (t[j].hash) j = (j + 1) & (cap - 1);
                t[j] = idx_tab[i];
            }
        free(idx_tab);
        idx_tab = t, idx_cap = cap;
    }
    size_t j = h & (idx_cap - 1);
    while (idx_tab[j].hash) {
        if (idx_tab[j].hash == h) return;
        j = (j + 1) & (idx_cap - 1);
    }
    idx_tab[j] = e;
    idx_n++;
}

static const IdxEnt *idx_find(uint64_t h) {
    if (!idx_cap || !h) return NULL;
    for (size_t j = h & (idx_cap - 1); idx_tab[j].hash; j = (j + 1) & (idx_cap - 1))
        if (idx_tab[j].hash == h) return &idx_tab[j];
    return NULL;
}
static const IdxEnt *idx_find_game(uint64_t h) {  // (in the game files, not only in the code cache)
    const IdxEnt *e = idx_find(h);
    return e && (int)e->file != idx_code_file ? e : NULL;
}

// The programs of the game files: each fragment shader with the vertex shader stored right after it (idx_unity). All
// 367 of 1.1.0's programs play sessions recorded are such pairs, of about 4900.
typedef struct { uint64_t vs, fs; uint16_t local[4]; } IdxPair;  // (fs 0: the compute program vs, of that local size)
static IdxPair *pair_tab;
static size_t pair_n, pair_cap;
static void pair_add(IdxPair p) {
    if (pair_n == pair_cap) pair_tab = realloc(pair_tab, sizeof *pair_tab * (pair_cap = pair_cap ? pair_cap * 2 : 16384));
    pair_tab[pair_n++] = p;
}
static void pair_unique(void) {  // (the same program in many files: the first one stays, in the files' order)
    size_t cap = 1024, n = 0;
    while (cap < pair_n * 2) cap *= 2;
    uint32_t *seen = calloc(cap, sizeof *seen);  // (its place + 1)
    if (!seen) return;
    for (size_t i = 0; i < pair_n; i++) {
        size_t j = (pair_tab[i].vs * 31 + pair_tab[i].fs) & (cap - 1);
        while (seen[j] && memcmp(&pair_tab[seen[j] - 1], &pair_tab[i], sizeof *pair_tab)) j = (j + 1) & (cap - 1);
        if (seen[j]) continue;
        pair_tab[n++] = pair_tab[i];
        seen[j] = (uint32_t)n;
    }
    free(seen);
    pair_n = n;
}

static uint32_t rd32(const uint8_t *d, size_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; }
static uint64_t rd64(const uint8_t *d, size_t o) { uint64_t v; memcpy(&v, d + o, 8); return v; }

// Code offsets seen in the current file
static uint64_t *off_tab;
static size_t off_cap, off_n;
static void off_reset(void) { if (off_tab) memset(off_tab, 0, off_cap * sizeof *off_tab); off_n = 0; }
static bool off_add(uint64_t o) {  // false: seen
    o++;  // (0 = empty)
    if (off_n * 2 >= off_cap) {
        size_t cap = off_cap ? off_cap * 2 : 4096;
        uint64_t *t = calloc(cap, sizeof *t);
        for (size_t i = 0; i < off_cap; i++)
            if (off_tab[i]) {
                size_t j = (off_tab[i] * 0x9E3779B97F4A7C15ull >> 20) & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = off_tab[i];
            }
        free(off_tab);
        off_tab = t, off_cap = cap;
    }
    size_t j = (o * 0x9E3779B97F4A7C15ull >> 20) & (off_cap - 1);
    while (off_tab[j]) {
        if (off_tab[j] == o) return false;
        j = (j + 1) & (off_cap - 1);
    }
    off_tab[j] = o;
    off_n++;
    return true;
}

// One BNSH container at d[b..]: its shader programs' stage codes. Every offset is checked against the container.
static void idx_bnsh(const uint8_t *d, size_t n, size_t b, uint32_t file) {
    if (b + 0x20 > n || memcmp(d + b + 0xC, "\xff\xfe", 2)) return;
    size_t fsz = rd32(d, b + 0x1C), first;
    if (fsz < 0x40 || b + fsz > n) return;
    first = (size_t)d[b + 0x16] | (size_t)d[b + 0x17] << 8;
    if (first + 0x28 > fsz || memcmp(d + b + first, "grsc", 4)) return;
    size_t c = first + 0x10;                      // container data: variation count +0xC, variations +0x10
    uint32_t nvar = rd32(d, b + c + 0xC);
    uint64_t pvar = rd64(d, b + c + 0x10);
    if (pvar >= fsz || nvar > (fsz - pvar) / 0x40) return;
    for (uint32_t v = 0; v < nvar; v++) {
        uint64_t pbin = rd64(d, b + pvar + (uint64_t)v * 0x40 + 0x10);  // variation: binary program
        if (!pbin || pbin + 0x38 > fsz) continue;
        for (int s = 0; s < 6; s++) {                                     // program: stage codes +8 (VS..CS)
            uint64_t pc = rd64(d, b + pbin + 8 + 8 * (uint64_t)s);
            if (!pc || pc + 0x20 > fsz) continue;
            uint64_t pctl = rd64(d, b + pc + 8), pcode = rd64(d, b + pc + 0x10);
            uint32_t csz = rd32(d, b + pc + 0x18);
            if (pctl + 0x750 > fsz || pcode >= fsz || csz > fsz - pcode) continue;
            uint32_t coff = rd32(d, b + pctl + 0x700), cs = rd32(d, b + pctl + 0x6FC);
            if (!coff || coff > csz || cs > csz - coff) continue;
            uint32_t len = coff + cs;
            if (!off_add(b + pcode)) continue;  // (variations share code: hash each once)
            idx_add((IdxEnt){shader_code_hash(d + b + pcode, len), file, (uint32_t)(b + pcode), len, coff, cs});
        }
    }
}

static void idx_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = n > 0 && n < 0x7FFFFFFF ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
        uint32_t file = (uint32_t)idx_nfiles;
        bool any = false;
        off_reset();
        for (size_t i = 0; i + 8 <= (size_t)n; i += 8)  // (containers are aligned)
            if (!memcmp(d + i, "BNSH\0\0\0\0", 8)) { any = true; idx_bnsh(d, (size_t)n, i, file); }
        if (any) {
            idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
            idx_files[idx_nfiles++] = (IdxSrc){strdup(path), NULL};
        }
    }
    free(d);
    fclose(f);
}

// The main module (exefs/main, an NSO) holds a few shaders of its own in its data (LZ4-compressed in the file): its
// read-only and read-write data segments are kept decompressed for the run when they have any
size_t rt_lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen);
static void idx_nso(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *raw = n > 0x100 && n < 0x7FFFFFFF ? malloc((size_t)n) : NULL;
    if (raw && fread(raw, 1, (size_t)n, f) == (size_t)n && !memcmp(raw, "NSO0", 4)) {
        uint32_t flags = rd32(raw, 0xC);
        for (int sg = 1; sg < 3; sg++) {  // header: segment {file offset, memory offset, size} at 0x10 + 16 * i,
            uint32_t foff = rd32(raw, 0x10 + 16 * sg), size = rd32(raw, 0x18 + 16 * sg), csize = rd32(raw, 0x60 + 4 * sg);
            uint8_t *seg = size && size < (256u << 20) ? malloc(size) : NULL;  // file sizes at 0x60 + 4 * i
            bool ok = seg && (uint64_t)foff + csize <= (uint64_t)n;
            if (ok && (flags & (1u << sg))) ok = rt_lz4_decompress(raw + foff, csize, seg, size) == size;
            else if (ok) ok = csize >= size, memcpy(seg, raw + foff, ok ? size : 0);
            bool any = false;
            uint32_t file = (uint32_t)idx_nfiles;
            off_reset();
            for (size_t i = 0; ok && i + 8 <= size; i += 8)
                if (!memcmp(seg + i, "BNSH\0\0\0\0", 8)) { any = true; idx_bnsh(seg, size, i, file); }
            if (any) {
                idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
                idx_files[idx_nfiles++] = (IdxSrc){NULL, seg};
            } else free(seg);
        }
    }
    free(raw);
    fclose(f);
}

static void idx_dir(const char *dir, int depth) {
    DIR *dd = depth < 8 ? opendir(dir) : NULL;
    if (!dd) return;
    struct dirent *e;
    while ((e = readdir(dd))) {
        if (e->d_name[0] == '.') continue;
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        size_t l = strlen(e->d_name);
        const char *ext = l > 5 ? e->d_name + l - 5 : "";
        if (!strcmp(ext, "bfsha") || !strcmp(ext, ".ptcl") || (l > 4 && !strcmp(e->d_name + l - 4, ".arc"))) idx_file(p);
        else {
            struct stat sb;
            if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) idx_dir(p, depth + 1);
        }
    }
    closedir(dd);
}

// ---- Unity's serialized files (DKCR: romfs/Data/*.assets, level*, Resources/*; version 22, no type trees).
// A shader stage in them is laid out as the game hands it to NVN: a control section (magic 0x98761234, 0x880 bytes)
// and right after it the code (magic 0x12345678, compute 0x12345679), with the constants' offset at control + 0x700
// and their size at + 0x6FC (the fields set_shaders reads). Shader objects keep their stages in LZ4 blocks, one or more
// per platform; ComputeShader objects keep them as they are.
enum { U_CTL_MAGIC = 0x98761234, U_CODE = 0x880, U_SHADER = 48, U_COMPUTE = 72 };

static uint32_t be32(const uint8_t *d) { return (uint32_t)d[0] << 24 | (uint32_t)d[1] << 16 | (uint32_t)d[2] << 8 | d[3]; }

// The stages in b[0..n): a decompressed block (z: the block, file offsets) or an object's bytes (base: their file offset)
static int unity_stages(const uint8_t *b, size_t n, uint32_t file, uint32_t base, const IdxEnt *z) {
    int found = 0;
    uint64_t fs = 0;  // the last stage's hash if it was a fragment shader
    for (size_t i = 0; i + U_CODE + 4 <= n; i += 4) {
        if (rd32(b, i) != U_CTL_MAGIC) continue;
        uint32_t magic = rd32(b, i + U_CODE);
        if (magic != 0x12345678 && magic != 0x12345679) continue;
        size_t c = i + U_CODE, room = n - c;
        uint32_t coff = rd32(b, i + 0x700), cs = rd32(b, i + 0x6FC);
        if (!coff || coff > room || cs > room - coff) continue;
        uint32_t len = coff + cs;
        uint64_t hash = shader_code_hash(b + c, len);
        uint32_t stage = magic == 0x12345678 && c + 0x34 <= n ? rd32(b, c + 0x30) >> 10 & 15 : 0;  // (1 vertex, 5 fragment)
        if (stage == 1 && fs) pair_add((IdxPair){hash, fs, {0}});
        if (magic == 0x12345679) {  // (compute: its local size is in the control section, as compute_program reads it)
            uint32_t l[3] = {rd32(b, i + 0x748), rd32(b, i + 0x74C), rd32(b, i + 0x750)};
            if (l[0] - 1 < 4096 && l[1] - 1 < 4096 && l[2] - 1 < 4096)
                pair_add((IdxPair){hash, 0, {(uint16_t)l[0], (uint16_t)l[1], (uint16_t)l[2]}});
        }
        fs = stage == 5 ? hash : 0;
        idx_add((IdxEnt){hash, file, z ? (uint32_t)c : base + (uint32_t)c, len, coff, cs,
                         z ? z->zoff : 0, z ? z->zsize : 0, z ? z->zdec : 0});
        found++;
    }
    return found;
}

// A Shader object's blocks: platform count, then per platform the blocks' offsets, then (count again) their compressed
// lengths, then (count again) their decompressed lengths - each a u32 count and u32 values - then the blocks' bytes (u32
// length). What comes before them varies with the shader, so they are found by that shape.
typedef struct { uint32_t np, k[4]; size_t offs[4], cl[4], dl[4], bytes; uint32_t len; } UBlocks;
static bool unity_blocks(const uint8_t *d, size_t n, UBlocks *t) {
    for (size_t p = 0; p + 16 <= n; p += 4) {
        uint32_t np = rd32(d, p);
        if (np < 1 || np > 4) continue;
        size_t q = p + 4, *tab[3] = {t->offs, t->cl, t->dl};
        bool ok = true;
        for (int s = 0; s < 3 && ok; s++) {
            if (s && (q + 4 > n || rd32(d, q) != np)) { ok = false; break; }
            if (s) q += 4;
            for (uint32_t j = 0; j < np && ok; j++) {
                uint32_t k = q + 4 <= n ? rd32(d, q) : 0;
                q += 4;
                if (k < 1 || k > 4096 || (s && k != t->k[j]) || q + 4ull * k > n) ok = false;
                else t->k[j] = k, tab[s][j] = q, q += 4ull * k;
            }
        }
        if (!ok || q + 4 > n) continue;
        uint32_t len = rd32(d, q);
        uint64_t sum = 0;
        for (uint32_t j = 0; j < np; j++)
            for (uint32_t i = 0; i < t->k[j]; i++) sum += rd32(d, t->cl[j] + 4 * i);
        if (len != sum || rd32(d, t->offs[0]) != 0 || len > n - q - 4) continue;
        t->np = np, t->bytes = q + 4, t->len = len;
        return true;
    }
    return false;
}

static int unity_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t h[48], *meta = NULL, *obj = NULL, *dec = NULL;
    size_t obj_cap = 0, dec_cap = 0;
    int found = 0;
    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);
    // header (big-endian): version at 8, little-endian data at 16, metadata size at 20, file size at 24, data at 32
    uint32_t msize = fread(h, 1, 48, f) == 48 ? be32(h + 20) : 0;
    uint64_t doff = (uint64_t)be32(h + 32) << 32 | be32(h + 36);
    bool ok = msize && be32(h + 8) >= 22 && be32(h + 8) < 64 && h[16] == 0 && fsize > 0 && fsize < 0x7FFFFFFF &&
              ((uint64_t)be32(h + 24) << 32 | be32(h + 28)) == (uint64_t)fsize && msize < (64u << 20) &&
              48 + (uint64_t)msize <= doff && doff <= (uint64_t)fsize;
    if (ok) ok = (meta = malloc(msize)) && fread(meta, 1, msize, f) == msize;
    // metadata: the Unity version (text), platform, type trees (none here), the types, the objects
    size_t o = 0, m = msize;
    int32_t types[4096];
    uint32_t ntypes = 0, nobj = 0;
    if (ok) {
        while (o < m && meta[o]) o++;
        ok = o + 10 <= m && meta[o + 5] == 0;  // (NUL, platform, no type trees)
        o += 6;
    }
    if (ok) ntypes = rd32(meta, o), o += 4, ok = ntypes <= 4096;
    for (uint32_t i = 0; ok && i < ntypes; i++) {  // class id, stripped, script type index, [script id], type hash
        ok = o + 7 + 16 <= m;
        if (!ok) break;
        types[i] = (int32_t)rd32(meta, o);
        o += 7 + (types[i] == 114 ? 16 : 0) + 16;  // (114: MonoBehaviour)
        ok = o <= m;
    }
    if (ok && o + 4 <= m) nobj = rd32(meta, o), o += 4;
    uint32_t file = (uint32_t)idx_nfiles;
    for (uint32_t i = 0; ok && i < nobj; i++) {  // path id (8), start (8, from the data), size, type index
        o = (o + 3) & ~(size_t)3;
        if (o + 24 > m) break;
        uint64_t start = doff + rd64(meta, o + 8);
        uint32_t size = rd32(meta, o + 16), ti = rd32(meta, o + 20);
        o += 24;
        if (ti >= ntypes || (types[ti] != U_SHADER && types[ti] != U_COMPUTE)) continue;
        if (!size || start + size > (uint64_t)fsize) continue;
        if (size > obj_cap) free(obj), obj = malloc((obj_cap = size) + 16);  // (+16: rt_lz4_decompress reads a byte or two
                                                                             //  past a damaged block)
        if (!obj || fseek(f, (long)start, SEEK_SET) || fread(obj, 1, size, f) != size) continue;
        UBlocks t;
        if (types[ti] == U_COMPUTE || !unity_blocks(obj, size, &t)) {  // (raw)
            found += unity_stages(obj, size, file, (uint32_t)start, NULL);
            continue;
        }
        for (uint32_t j = 0; j < t.np; j++)
            for (uint32_t k = 0; k < t.k[j]; k++) {
                uint32_t bo = rd32(obj, t.offs[j] + 4 * k), cl = rd32(obj, t.cl[j] + 4 * k), dl = rd32(obj, t.dl[j] + 4 * k);
                if (bo > t.len || cl > t.len - bo) continue;
                uint32_t at = (uint32_t)(start + t.bytes + bo);
                if (cl == dl) { found += unity_stages(obj + t.bytes + bo, cl, file, at, NULL); continue; }
                if (dl > (256u << 20)) continue;
                if (dl > dec_cap) free(dec), dec = malloc(dec_cap = dl);
                if (!dec || rt_lz4_decompress(obj + t.bytes + bo, cl, dec, dl) != dl) continue;
                IdxEnt z = {.zoff = at, .zsize = cl, .zdec = dl};
                found += unity_stages(dec, dl, file, 0, &z);
            }
    }
    if (found) {
        idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
        idx_files[idx_nfiles++] = (IdxSrc){strdup(path), NULL};
    }
    free(meta), free(obj), free(dec);
    fclose(f);
    return found;
}

// romfs/Data and Data/Resources: every file that reads as a serialized file (the header checks out); others, as the
// streamed resources (*.resS), fail the header check after 48 bytes
static void idx_unity(const char *romfs) {
    for (int sub = 0; sub < 2; sub++) {
        char dir[1100];
        snprintf(dir, sizeof dir, "%s/Data%s", romfs, sub ? "/Resources" : "");
        DIR *dd = opendir(dir);
        if (!dd) return;
        for (struct dirent *e; (e = readdir(dd));) {
            if (e->d_name[0] == '.') continue;
            char p[1400];
            snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            struct stat sb;
            if (stat(p, &sb) == 0 && S_ISREG(sb.st_mode)) unity_file(p);
        }
        closedir(dd);
    }
}

// ---- The index kept between starts (cache/shader_index.bin). Building it reads every serialized file's metadata and
// every shader object: on a hard drive with the game files out of Windows' cache that took 16-34 s (1.0.0, 4330
// shaders), and a later start's preparation runs beside the game's boot, so the title screen drew while its shaders
// were still building (skipped draws, frames held by build_wait). It is used while every file under romfs/ and
// exefs/main has the name, size and time it had when the index was built (idx_key). Paths are kept relative to romfs/.
// Not kept when the main module held shaders (LAS: idx_nso keeps those in memory, not in a file).
#define IDX_CACHE_FILE "cache/shader_index.bin"
#define IDX_CACHE_MAGIC 0x34584449u  // "IDX4"

static void idx_key_add(uint64_t *k, const char *name, const struct stat *sb) {
    char line[1400];
    int l = snprintf(line, sizeof line, "%s|%lld|%lld", name, (long long)sb->st_size, (long long)sb->st_mtime);
    uint64_t h = shader_code_hash((const uint8_t *)line, l > 0 ? (size_t)l : 0);
    *k += (h ^ (h >> 31)) * 0x9E3779B97F4A7C15ull;  // (order-independent: the folders' listing order doesn't matter)
}
static void idx_key_walk(const char *dir, size_t root, int depth, uint64_t *k) {  // (the folders idx_dir walks)
    DIR *dd = depth < 8 ? opendir(dir) : NULL;
    if (!dd) return;
    for (struct dirent *e; (e = readdir(dd));) {
        if (e->d_name[0] == '.') continue;
        char p[1300];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat sb;
        if (stat(p, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode)) idx_key_walk(p, root, depth + 1, k);
        else idx_key_add(k, p + root, &sb);
    }
    closedir(dd);
}
static uint64_t idx_key(const char *romfs) {
    uint64_t k = IDX_CACHE_MAGIC + sizeof(IdxEnt);
    idx_key_walk(romfs, strlen(romfs), 0, &k);
    char main_nso[1100];
    snprintf(main_nso, sizeof main_nso, "%s/../exefs/main", romfs);
    struct stat sb;
    if (stat(main_nso, &sb) == 0) idx_key_add(&k, "../exefs/main", &sb);
    return k;
}

// magic, entry size, key, file count, entry count; the files' paths below romfs/ (u16 length, bytes); the entries; the
// programs (IdxPair, up to the end);
// a hash of all of it
static void idx_cache_save(const char *romfs, uint64_t key) {
    size_t rl = strlen(romfs), n = 24 + idx_n * sizeof(IdxEnt) + pair_n * sizeof(IdxPair) + 8;
    for (int i = 0; i < idx_nfiles; i++) {
        const char *p = idx_files[i].path;
        if (!p || strncmp(p, romfs, rl) || strlen(p + rl) > 0xFFFF) return;
        n += 2 + strlen(p + rl);
    }
    uint8_t *b = malloc(n), *w = b;
    if (!b) return;
    uint32_t hd[6] = {IDX_CACHE_MAGIC, sizeof(IdxEnt), (uint32_t)key, (uint32_t)(key >> 32), (uint32_t)idx_nfiles,
                      (uint32_t)idx_n};
    memcpy(w, hd, 24), w += 24;
    for (int i = 0; i < idx_nfiles; i++) {
        uint16_t l = (uint16_t)strlen(idx_files[i].path + rl);
        memcpy(w, &l, 2), memcpy(w + 2, idx_files[i].path + rl, l), w += 2 + l;
    }
    for (size_t i = 0; i < idx_cap; i++)
        if (idx_tab[i].hash) memcpy(w, &idx_tab[i], sizeof(IdxEnt)), w += sizeof(IdxEnt);
    if (pair_n) memcpy(w, pair_tab, pair_n * sizeof(IdxPair)), w += pair_n * sizeof(IdxPair);
    uint64_t sum = shader_code_hash(b, (size_t)(w - b));
    memcpy(w, &sum, 8), w += 8;
    shader_cache_write(IDX_CACHE_FILE, b, (size_t)(w - b));
    free(b);
}

static bool idx_cache_load(const char *romfs, uint64_t key) {
    FILE *f = fopen(IDX_CACHE_FILE, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = n >= 32 && n < (64l << 20) ? malloc((size_t)n) : NULL;
    bool ok = b && fread(b, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    uint32_t hd[6] = {0};
    if (ok) memcpy(hd, b, 24);
    ok = ok && hd[0] == IDX_CACHE_MAGIC && hd[1] == sizeof(IdxEnt) && (hd[2] | (uint64_t)hd[3] << 32) == key &&
         shader_code_hash(b, (size_t)n - 8) == rd64(b, (size_t)n - 8);
    size_t o = 24, end = ok ? (size_t)n - 8 : 0, nfiles = hd[4], nent = hd[5];
    for (size_t i = 0; ok && i < nfiles; i++) {  // (all checked before anything is added)
        ok = o + 2 <= end && o + 2 + (b[o] | b[o + 1] << 8) <= end;
        if (ok) o += 2 + (b[o] | b[o + 1] << 8);
    }
    ok = ok && end - o >= nent * sizeof(IdxEnt) && (end - o - nent * sizeof(IdxEnt)) % sizeof(IdxPair) == 0;
    for (size_t i = 0; ok && i < nent; i++) ok = rd32(b, o + i * sizeof(IdxEnt) + 8) < nfiles;  // (IdxEnt.file)
    if (ok) {
        idx_files = realloc(idx_files, sizeof *idx_files * (nfiles + 1));
        o = 24;
        for (size_t i = 0; i < nfiles; i++) {
            size_t l = b[o] | b[o + 1] << 8;
            char *p = malloc(strlen(romfs) + l + 1);
            sprintf(p, "%s%.*s", romfs, (int)l, (const char *)b + o + 2);
            idx_files[idx_nfiles++] = (IdxSrc){p, NULL};
            o += 2 + l;
        }
        for (size_t i = 0; i < nent; i++) {
            IdxEnt e;
            memcpy(&e, b + o + i * sizeof e, sizeof e);
            idx_add(e);
        }
        for (o += nent * sizeof(IdxEnt); o < end; o += sizeof(IdxPair)) {
            IdxPair p;
            memcpy(&p, b + o, sizeof p);
            pair_add(p);
        }
    }
    free(b);
    return ok;
}

// The player's code cache (shader_seen.c): each whole entry whose bytes still give its hash
static void idx_code(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint32_t file = (uint32_t)idx_nfiles, hd[6];
    uint64_t off = 0;
    uint8_t *buf = malloc(SHADER_CODE_ENTRY_MAX);
    int bad = 0;
    bool any = false;
    while (buf && fread(hd, 4, 6, f) == 6) {
        uint64_t h = hd[0] | (uint64_t)hd[1] << 32;
        uint32_t size = hd[2], coff = hd[3], cs = hd[4];
        if (size > SHADER_CODE_ENTRY_MAX || off + 24 + size > 0xFFFFFFFFu || fread(buf, 1, size, f) != size) break;
        if (coff && coff <= size && cs <= size - coff && shader_code_hash(buf, size) == h) {
            idx_add((IdxEnt){h, file, (uint32_t)(off + 24), size, coff, cs});
            any = true;
        } else bad++;
        off += 24 + size;
    }
    free(buf);
    fclose(f);
    if (bad) LOG("[shader] code cache: %d entries don't match their hash (skipped)\n", bad);
    if (any) {
        idx_files = realloc(idx_files, sizeof *idx_files * (size_t)(idx_nfiles + 1));
        idx_files[idx_nfiles++] = (IdxSrc){strdup(path), NULL};
        idx_code_file = (int)file;
    }
}

// LZ4 blocks decompressed for blob_read: the last few (records in a row often have their shaders in one)
static struct { uint32_t file, zoff; uint8_t *d; } zc[4];
static unsigned zc_next;
static const uint8_t *zblock(const IdxEnt *e, FILE *f) {
    for (int i = 0; i < 4; i++)
        if (zc[i].d && zc[i].file == e->file && zc[i].zoff == e->zoff) return zc[i].d;
    uint8_t *src = malloc((size_t)e->zsize + 16), *d = malloc(e->zdec);
    bool ok = src && d && !fseek(f, (long)e->zoff, SEEK_SET) && fread(src, 1, e->zsize, f) == e->zsize &&
              rt_lz4_decompress(src, e->zsize, d, e->zdec) == e->zdec;
    free(src);
    if (!ok) { free(d); return NULL; }
    unsigned i = zc_next++ & 3;
    free(zc[i].d);
    zc[i].file = e->file, zc[i].zoff = e->zoff, zc[i].d = d;
    return d;
}
static void zc_clear(void) {
    for (int i = 0; i < 4; i++) free(zc[i].d), zc[i].d = NULL;
}

// The shader's code (+ its constants), read from the game files; NULL: not there
static uint8_t *blob_read(const IdxEnt *e, ShaderBlob *b, FILE **files) {
    uint8_t *d = calloc(1, (size_t)e->size + 0x100);  // (zero padding past the constants)
    if (idx_files[e->file].mem) memcpy(d, idx_files[e->file].mem + e->off, e->size);
    else {
        FILE **f = &files[e->file];
        if (!*f && !(*f = fopen(idx_files[e->file].path, "rb"))) { free(d); return NULL; }
        if (e->zsize) {
            const uint8_t *z = zblock(e, *f);
            if (!z || e->off > e->zdec || e->size > e->zdec - e->off) { free(d); return NULL; }
            memcpy(d, z + e->off, e->size);
        } else if (fseek(*f, (long)e->off, SEEK_SET) || fread(d, 1, e->size, *f) != e->size) { free(d); return NULL; }
    }
    *b = (ShaderBlob){d, e->size, NULL, e->const_offset, e->const_size};
    return d;
}

// ------------------------------------------------------------------ cache tags
#ifndef SHADER_TRANSLATOR_ID
#define SHADER_TRANSLATOR_ID "dev"
#endif
const char *larecomp_version(void);  // runtime/ui/launcher.mm

void shader_cache_tag(char *out, size_t n, const char *gpu) {
    snprintf(out, n, "%s translator %s cache %d | %s", larecomp_version(), SHADER_TRANSLATOR_ID, SHADER_CACHE_VERSION, gpu);
}

bool shader_cache_tag_ok(const char *tag_path, const char *tag) {
    FILE *f = fopen(tag_path, "rb");
    if (!f) return false;
    char have[1024];
    size_t got = fread(have, 1, sizeof have - 1, f);
    fclose(f);
    have[got] = 0;
    return !strcmp(have, tag);
}

bool shader_cache_write(const char *path, const void *data, size_t n) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    mkdir("cache", 0755);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
    if (ok) {
#ifdef _WIN32
        remove(path);  // (rename doesn't replace on Windows; a crash here loses the cache, never corrupts it)
#endif
        ok = rename(tmp, path) == 0;
    }
    if (!ok) remove(tmp);
    return ok;
}

void shader_cache_tag_write(const char *tag_path, const char *tag) { shader_cache_write(tag_path, tag, strlen(tag)); }

// ------------------------------------------------------------------ the run
static const char shipped_list[] =
#include "shader_variants.inc"
    ;

const char *shader_prep_shipped_list(void) { return shipped_list; }

// The game files' shaders as one id (order-independent): another game version has another
static uint64_t idx_game_id(void) {
    uint64_t g = idx_n_game;
    for (size_t i = 0; i < idx_cap; i++)
        if (idx_tab[i].hash && (int)idx_tab[i].file != idx_code_file)
            g += (idx_tab[i].hash ^ (idx_tab[i].hash >> 31)) * 0x9E3779B97F4A7C15ull;
    return g ? g : 1;
}

// Settings > Prepare all shaders: every program of the game files, after the list's own records, once per store and
// game version (programs_left). They only go into a store on disk (ShaderRec.group, vulkan/progstore.c): kept loaded, the 4900 of
// 1.1.0 took 5 GB of memory, while the game gets one back within its wait for a build (exec.c build_wait). The files
// don't say how each is drawn, so each gets the state most are: the scene's formats, no alpha to coverage. With the vertex layout
// set per draw (vk.h vids) that is the pipeline the game asks for (none of the game's vertex attributes is an integer, the only
// thing about them a shader's translation depends on); blending also has to be set per draw for it to be, else the
// game's own build still finds the program ready and only makes the pipeline.
bool shader_prep_all(void) {
    const char *e = getenv("LARECOMP_SHADER_ALL");
    return e && *e ? atoi(e) != 0 : g_settings.all_shaders;
}
// The selected game version, as an id for what is kept per version: both releases share the cache folder
static uint64_t version_id(void) {
    const GameVersion *v = game_version();
    return v ? shader_code_hash((const uint8_t *)v->build_id, strlen(v->build_id)) : 1;
}
// The store lacks this version's programs. The store itself keeps which versions it has whole (emptied, it has none):
// one note for the folder let the second release played skip its own.
static bool programs_left(void) {
    return shader_prep_all() && renderer_program_store() && !renderer_programs_whole(version_id());
}
#define PROGRAM_GROUP 96  // programs that share an entry of the store (progstore.c): a level's are next to each other
static char *add_programs(char *list) {
    if (!pair_n) return list;
    size_t n = strlen(list);
    char *out = realloc(list, n + 2 + pair_n * 128);
    if (!out) return list;
    if (n && out[n - 1] != '\n') out[n++] = '\n';
    for (size_t i = 0; i < pair_n; i++)  // (compute programs too: few, and kept in the usual caches)
        if (!pair_tab[i].fs)
            n += (size_t)sprintf(out + n, "C cs=%016" PRIx64 " l=%u,%u,%u\n", pair_tab[i].vs, pair_tab[i].local[0],
                                 pair_tab[i].local[1], pair_tab[i].local[2]);
    for (size_t i = 0; i < pair_n; i++) if (pair_tab[i].fs)
        n += (size_t)sprintf(out + n, "G vs=%016" PRIx64 " fs=%016" PRIx64 " f=0 a= s= c=3f d=35 n=1 m=f b=0 B= k=0 t=2 p=1 o=%x\n",
                             pair_tab[i].vs, pair_tab[i].fs, (unsigned)(i / PROGRAM_GROUP) + 1);
    out[n] = 0;
    return out;
}

static double ms_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

// The shipped list built with these caches: its hash and the backend's cache tag (this build, the translator, the GPU
// and its driver). Written after a whole run; a start that finds another prepares before the game's first frame. One
// file per game version: the list holds both releases' records, and a run builds only its own version's.
static const char *prep_tag_file(void) {
    static char path[64];
    const GameVersion *v = game_version();
    snprintf(path, sizeof path, "cache/shader_prep_%s.tag", v ? v->key : "none");
    return path;
}
static void prep_tag(char *out, size_t n) {
    char cache[900];
    renderer_cache_tag(cache, sizeof cache);
    snprintf(out, n, "list %016" PRIx64 " | %s", shader_code_hash((const uint8_t *)shipped_list, strlen(shipped_list)), cache);
}

static bool prep_run_locked(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel);
static _Atomic bool prep_started;  // (a run began in this process: shader_prep_boot)
bool shader_prep_run(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel) {
    static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;  // (one run at a time: the index, renderer_prepare)
    prep_started = true;
    pthread_mutex_lock(&one);
    bool ok = prep_run_locked(romfs, progress, cancel);
    pthread_mutex_unlock(&one);
    return ok;
}

static bool prep_run_locked(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel) {
    double t0 = ms_now();
    char *list = NULL;
    if (getenv("LARECOMP_SHADER_LIST")) {
        FILE *f = fopen(getenv("LARECOMP_SHADER_LIST"), "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long n = ftell(f);
            fseek(f, 0, SEEK_SET);
            list = calloc(1, (size_t)(n > 0 ? n : 0) + 1);
            if (n > 0 && fread(list, 1, (size_t)n, f) != (size_t)n) list[0] = 0;
            fclose(f);
        }
    } else list = strdup(shipped_list);
    if (!list || !*list) { free(list); LOG("[shader] preparation: no variant list\n"); return false; }
    if (!renderer_prepare_begin()) { free(list); LOG("[shader] preparation: no GPU device yet\n"); return false; }
    uint64_t seen_game;
    char *seen = shader_seen_read(&seen_game);  // (the player's own list: after the shipped one)
    if (progress) progress(0, 0);  // (the total once the game files are indexed)
    static bool indexed, kept;
    if (!indexed) {
        indexed = true;
        uint64_t key = idx_key(romfs);
        kept = idx_cache_load(romfs, key);
        if (!kept) {
            idx_unity(romfs);
            idx_dir(romfs, 0);
            char main_nso[1100];  // (<game files>/exefs/main, next to romfs/)
            snprintf(main_nso, sizeof main_nso, "%s/../exefs/main", romfs);
            idx_nso(main_nso);
            pair_unique();
            if (idx_n) idx_cache_save(romfs, key);
        }
        idx_n_game = idx_n;
        if (shader_seen_on()) idx_code(SHADER_CODE_FILE);
    }
    char tag[1024];
    prep_tag(tag, sizeof tag);
    bool programs = pair_n && programs_left();
    if (programs) list = add_programs(list);
    double t_idx = ms_now() - t0;
    if (idx_n_game) {  // (the player's list of other game files - none yet, or an update: only what this game has)
        uint64_t game = idx_game_id();
        char *keep = NULL;
        if (seen && seen_game != game) {
            size_t n = 0;
            keep = calloc(1, strlen(seen) + 1);
            for (char *line = seen, *next; *line; line = next) {
                next = strchr(line, '\n');
                size_t l = next ? (size_t)(next - line) : strlen(line);
                next = next ? next + 1 : line + l;
                char one[2048];
                ShaderRec r;
                if (l >= sizeof one) continue;
                memcpy(one, line, l), one[l] = 0;
                if (!shader_rec_parse(one, &r) || !idx_find_game(r.vs) || (r.kind == 'G' && !idx_find_game(r.fs))) continue;
                memcpy(keep + n, line, l), n += l, keep[n++] = '\n';
            }
            free(seen);
            seen = strdup(keep);
        }
        shader_seen_prep_done(game, keep);
        free(keep);
    }
    // The records this run prepares, counted first so the count the start screen shows is real: lines that parse,
    // the player's own ones not in the shipped list, and only those whose shaders are in the game files or the code
    // cache. The shipped list holds both DKCR releases' records (they share few shaders): the other release's aren't
    // found. With no shader of the game files indexed it isn't this game's list, and only the player's own is prepared.
    int nwork = 0, cap = 0, missing = 0, nshipped = 0, nocode = 0;  // (work[0 .. nshipped): the shipped list's)
    char **work = NULL;
    bool other_game = !idx_n_game && !getenv("LARECOMP_SHADER_LIST");
    for (int own = other_game; own < 2; own++)  // the shipped list, then the player's own
    for (char *line = own ? seen : list, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        else next = line + strlen(line);
        ShaderRec r;
        if (!shader_rec_parse(line, &r)) continue;
        if (own && !getenv("LARECOMP_SHADER_LIST") && shader_seen_shipped(line)) continue;  // (prepared already)
        if (!idx_find(r.vs) || (r.kind == 'G' && !idx_find(r.fs))) { *(own ? &nocode : &missing) += 1; continue; }
        if (nwork == cap) work = realloc(work, (size_t)(cap = cap ? cap * 2 : 1024) * sizeof *work);
        work[nwork++] = line;
        if (!own) nshipped = nwork;
    }
    // done - pending moves both ways a little (builds finish on other threads): the count shown only goes up, and
    // never past the total
    int total = nwork, shown = 0;
#define PREP_REPORT(d) do { int d_ = (d); if (d_ > total) d_ = total; if (d_ > shown) shown = d_; \
                            if (progress) progress(shown, total); } while (0)
    PREP_REPORT(0);
    FILE **files = calloc((size_t)idx_nfiles + 1, sizeof *files);
    int done = 0, prepared = 0, failed = 0, prepared_seen = 0;
    for (int i = 0; i < nwork && !(cancel && *cancel); i++) {
        ShaderRec r;
        shader_rec_parse(work[i], &r);
        while (r.group && renderer_prepare_pending() > 64 && !(cancel && *cancel)) {  // (their code waits in memory)
            struct timespec ts = {0, 2000000};
            nanosleep(&ts, NULL);
        }
        const IdxEnt *ev = idx_find(r.vs), *ef = r.kind == 'G' ? idx_find(r.fs) : NULL;
        ShaderBlob bv = {0}, bf = {0};
        uint8_t *dv = blob_read(ev, &bv, files), *df = ef ? blob_read(ef, &bf, files) : NULL;
        if (!dv || (r.kind == 'G' && !df)) missing++;
        else if (renderer_prepare(&r, &bv, &bf)) *(i >= nshipped ? &prepared_seen : &prepared) += 1;
        else failed++;
        free(dv);
        free(df);
        if ((++done & 7) == 0) PREP_REPORT(done - renderer_prepare_pending());
    }
    while (!(cancel && *cancel) && renderer_prepare_pending()) {  // (the last builds)
        PREP_REPORT(done - renderer_prepare_pending());
        struct timespec ts = {0, 5000000};
        nanosleep(&ts, NULL);
    }
    if (!(cancel && *cancel)) {
        renderer_prepare_end();
        if (!getenv("LARECOMP_SHADER_LIST")) {  // (shader_prep_boot: later starts prepare in the background)
            if (!shader_cache_tag_ok(prep_tag_file(), tag)) shader_cache_tag_write(prep_tag_file(), tag);
            if (programs) renderer_programs_set_whole(version_id());
        }
    }
    zc_clear();
    PREP_REPORT(total);
#undef PREP_REPORT
    free(work);
    for (int i = 0; i < idx_nfiles; i++) if (files[i]) fclose(files[i]);
    free(files);
    free(list);
    free(seen);
    // (not found: the shipped list's records of the other release; seen ones without their code: met before the code
    // cache kept it, or past its size limit)
    LOG("[shader] prepared %d + %d seen before, not found %d%s%s (%d failed, %d seen without their code; index %zu "
        "shaders, %zu from the code cache, %s in %.0f ms; total %.0f ms)\n", prepared, prepared_seen, missing,
        cancel && *cancel ? ", " : "", cancel && *cancel ? "skipped" : "", failed, nocode, idx_n, idx_n - idx_n_game,
        kept ? "kept" : "built", t_idx, ms_now() - t0);
    return true;
}

static _Atomic bool prep_background;  // (shader_prep_in_background)
bool shader_prep_in_background(void) { return prep_background; }

static void *prep_boot_thread(void *arg) {
    shader_prep_run(arg, NULL, NULL);
    free(arg);
    prep_background = false;
    return NULL;
}

// (before the first frame: the window shows the progress)
void menu_status(int done, int total);  // runtime/ui/menu.h
static _Atomic int boot_done, boot_total;
static _Atomic bool boot_running;
bool shader_prep_before_first(void) { return boot_running; }
static void boot_progress(int done, int total) { boot_done = done, boot_total = total; }
static void *prep_first_thread(void *arg) {
    shader_prep_run(arg, boot_progress, NULL);
    boot_running = false;
    return NULL;
}

void shader_prep_boot(const char *romfs) {
    const char *e = getenv("LARECOMP_SHADER_PREP");
    if (e && *e && !atoi(e)) return;
    if (!romfs || prep_started) return;
    // A first start (or a new list, build, GPU or driver: prep_tag) builds everything from scratch, which takes longer
    // than the game's boot leaves before its first draws: then before the first frame, so no draw of the first
    // session waits on a build. Later starts load from the caches, quickly enough to run beside the boot.
    char tag[1024];
    prep_tag(tag, sizeof tag);
    bool first = !shader_cache_tag_ok(prep_tag_file(), tag) || programs_left();
    if ((e && *e) || first) {
        LOG("[shader] preparing before the first frame (%s)\n", e && *e ? "LARECOMP_SHADER_PREP=1" : "first start");
        pthread_t t;
        boot_running = true;
        if (pthread_create(&t, NULL, prep_first_thread, (void *)romfs) != 0) {
            shader_prep_run(romfs, NULL, NULL);
            return;
        }
        while (boot_running) {  // (a window frame about every 50 ms)
            menu_status(boot_done, boot_total);
            renderer_status_frame();
            struct timespec ts = {0, 50000000};
            nanosleep(&ts, NULL);
        }
        pthread_join(t, NULL);
        menu_status(-1, 0);
        return;
    }
    pthread_t t;
    char *dir = strdup(romfs);
    prep_background = true;
    if (pthread_create(&t, NULL, prep_boot_thread, dir) == 0) pthread_detach(t);
    else prep_background = false, free(dir);
}
