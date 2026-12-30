// The game files' shader index (runtime/nvn/shader_prep.c idx_unity) on synthetic Unity serialized files: no game
// files. Build + run: tools/test_shader_index.py <scratch folder> (exits non-zero when a check fails).
// A Shader object holds two blocks (one LZ4-compressed, one stored as is) and a ComputeShader object one stage, each
// stage a control section and code as the game's are laid out; a MonoBehaviour type (whose type entry is longer) comes
// first. Every stage must be found by its hash and read back byte for byte; a damaged copy of the file and a file that
// isn't a serialized file must add nothing.
#include <unistd.h>  // (chdir)

#include "../runtime/nvn/shader_prep.c"

// (shader_prep.c's other ends: the backend, the player's own list, the overlay)
bool renderer_prepare_begin(void) { return false; }
bool renderer_prepare(const ShaderRec *r, const ShaderBlob *vs, const ShaderBlob *fs) { (void)r, (void)vs, (void)fs; return false; }
bool renderer_dynamic_blend(void) { return false; }
bool renderer_program_store(void) { return false; }
bool renderer_programs_whole(uint64_t version) { (void)version; return false; }
void renderer_programs_set_whole(uint64_t version) { (void)version; }
const GameVersion *game_version(void) { return NULL; }
Settings g_settings;
int renderer_prepare_pending(void) { return 0; }
void renderer_prepare_end(void) {}
void renderer_cache_tag(char *out, size_t n) { snprintf(out, n, "test"); }
void renderer_status_frame(void) {}
void menu_status(int done, int total) { (void)done, (void)total; }
const char *larecomp_version(void) { return "test"; }
bool shader_seen_on(void) { return false; }
void shader_seen_note(const ShaderRec *r) { (void)r; }
char *shader_seen_read(uint64_t *file_game) { *file_game = 0; return NULL; }
void shader_seen_prep_done(uint64_t game, const char *keep) { (void)game, (void)keep; }
bool shader_seen_shipped(const char *line) { (void)line; return false; }
// An LZ4 block decoder (runtime/loader.c has the game's; this one only needs the literal runs the test writes)
size_t rt_lz4_decompress(const uint8_t *src, size_t srclen, uint8_t *dst, size_t dstlen) {
    size_t s = 0, d = 0;
    while (s < srclen) {
        size_t lit = src[s] >> 4, ml = src[s] & 15;
        s++;
        if (lit == 15) { uint8_t b; do { b = src[s++]; lit += b; } while (b == 255); }
        if (d + lit > dstlen || s + lit > srclen) break;
        memcpy(dst + d, src + s, lit), d += lit, s += lit;
        if (s >= srclen) break;
        size_t off = src[s] | src[s + 1] << 8;
        s += 2;
        if (ml == 15) { uint8_t b; do { b = src[s++]; ml += b; } while (b == 255); }
        ml += 4;
        if (off > d || d + ml > dstlen) break;
        for (size_t i = 0; i < ml; i++, d++) dst[d] = dst[d - off];
    }
    return d;
}

static int failed;
#define CHECK(c, ...) do { if (!(c)) { failed++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint8_t *d; size_t n, cap; } Buf;
static void put(Buf *b, const void *p, size_t n) {
    if (b->n + n > b->cap) b->d = realloc(b->d, b->cap = (b->n + n) * 2 + 64);
    memcpy(b->d + b->n, p, n), b->n += n;
}
static void u8(Buf *b, uint8_t v) { put(b, &v, 1); }
static void u32(Buf *b, uint32_t v) { put(b, &v, 4); }
static void u64(Buf *b, uint64_t v) { put(b, &v, 8); }
static void be32w(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static void be64w(uint8_t *p, uint64_t v) { be32w(p, (uint32_t)(v >> 32)), be32w(p + 4, (uint32_t)v); }
static void align4(Buf *b) { while (b->n & 3) u8(b, 0); }

static uint32_t rng = 12345;
static uint8_t rnd(void) { rng = rng * 1103515245 + 12345; return (uint8_t)(rng >> 16); }

// A stage: some bytes before it, the control section, the code (magic, then const_offset + const_size bytes in all)
typedef struct { uint32_t coff, cs, magic; uint64_t hash; uint8_t code[4096]; } Stage;
static void stage_make(Stage *s, uint32_t coff, uint32_t cs, uint32_t magic) {
    s->coff = coff, s->cs = cs, s->magic = magic;
    for (uint32_t i = 0; i < coff + cs; i++) s->code[i] = rnd();
    memcpy(s->code, &magic, 4);
    s->hash = shader_code_hash(s->code, coff + cs);
}
static void stage_put(Buf *b, const Stage *s) {
    for (int i = 0; i < 8; i++) u8(b, rnd());
    uint8_t ctl[U_CODE] = {0};
    uint32_t m = U_CTL_MAGIC;
    memcpy(ctl, &m, 4), memcpy(ctl + 0x700, &s->coff, 4), memcpy(ctl + 0x6FC, &s->cs, 4);
    put(b, ctl, sizeof ctl);
    put(b, s->code, s->coff + s->cs);
    for (int i = 0; i < 12; i++) u8(b, rnd());
}
static void lz4_literals(Buf *out, const uint8_t *p, size_t n) {  // one sequence of literals only
    u8(out, n >= 15 ? 0xF0 : (uint8_t)(n << 4));
    if (n >= 15) {
        size_t r = n - 15;
        for (; r >= 255; r -= 255) u8(out, 255);
        u8(out, (uint8_t)r);
    }
    put(out, p, n);
}

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: test_shader_index <scratch folder>\n"); return 2; }
    char romfs[1024], data[1100], res[1200], path[1300];
    snprintf(romfs, sizeof romfs, "%s/romfs", argv[1]);
    snprintf(data, sizeof data, "%s/Data", romfs);
    snprintf(res, sizeof res, "%s/Resources", data);
    mkdir(argv[1], 0755), mkdir(romfs, 0755), mkdir(data, 0755), mkdir(res, 0755);

    Stage s0, s1, sc;
    stage_make(&s0, 1280, 256, 0x12345678);
    stage_make(&s1, 640, 0, 0x12345678);
    stage_make(&sc, 2048, 0, 0x12345679);
    // the Shader object: fields before the blocks, then the tables and the blocks
    Buf blk0 = {0}, blk1 = {0}, z0 = {0}, sh = {0}, cs = {0};
    stage_put(&blk0, &s0);
    stage_put(&blk1, &s1);
    lz4_literals(&z0, blk0.d, blk0.n);
    u32(&sh, 7), u32(&sh, 0xFFFFFFFF), u32(&sh, 2);  // (not tables: 2 platforms, then a count of 0)
    u32(&sh, 0);
    u32(&sh, 1), u32(&sh, 2), u32(&sh, 0), u32(&sh, (uint32_t)z0.n);              // offsets
    u32(&sh, 1), u32(&sh, 2), u32(&sh, (uint32_t)z0.n), u32(&sh, (uint32_t)blk1.n);  // compressed lengths
    u32(&sh, 1), u32(&sh, 2), u32(&sh, (uint32_t)blk0.n), u32(&sh, (uint32_t)blk1.n);  // decompressed lengths
    u32(&sh, (uint32_t)(z0.n + blk1.n));
    put(&sh, z0.d, z0.n), put(&sh, blk1.d, blk1.n);
    align4(&sh);
    stage_put(&cs, &sc);
    align4(&cs);
    uint8_t mono[40];
    for (int i = 0; i < 40; i++) mono[i] = rnd();

    // the file: header, metadata (version, platform, no type trees, types, objects), then the objects' data
    Buf meta = {0};
    put(&meta, "6000.0.28f1", 12);
    u32(&meta, 38), u8(&meta, 0);
    int32_t types[3] = {114, U_SHADER, U_COMPUTE};
    u32(&meta, 3);
    for (int i = 0; i < 3; i++) {
        u32(&meta, (uint32_t)types[i]), u8(&meta, 0);
        int16_t sti = i ? -1 : 0;
        put(&meta, &sti, 2);
        for (int k = 0; k < (types[i] == 114 ? 32 : 16); k++) u8(&meta, rnd());
    }
    u32(&meta, 3);  // objects: path id, start (from the data), size, type index
    uint64_t starts[3] = {0, 48, 48 + sh.n};
    uint32_t sizes[3] = {40, (uint32_t)sh.n, (uint32_t)cs.n};
    for (int i = 0; i < 3; i++) {
        while ((48 + meta.n) & 3) u8(&meta, 0);
        u64(&meta, (uint64_t)i + 1), u64(&meta, starts[i]), u32(&meta, sizes[i]), u32(&meta, (uint32_t)i);
    }
    u32(&meta, 0), u32(&meta, 0), u32(&meta, 0);  // (script types, externals, ...: not read)
    uint64_t doff = (48 + meta.n + 15) & ~15ull;
    Buf f = {0};
    uint8_t h[48] = {0};
    put(&f, h, 48), put(&f, meta.d, meta.n);
    while (f.n < doff) u8(&f, 0);
    put(&f, mono, 40);
    while (f.n < doff + 48) u8(&f, 0);
    put(&f, sh.d, sh.n), put(&f, cs.d, cs.n);
    be32w(f.d + 8, 22), be32w(f.d + 20, (uint32_t)meta.n), be64w(f.d + 24, f.n), be64w(f.d + 32, doff);

    snprintf(path, sizeof path, "%s/sharedassets0.assets", data);
    FILE *o = fopen(path, "wb");
    fwrite(f.d, 1, f.n, o), fclose(o);
    snprintf(path, sizeof path, "%s/sharedassets0.resS", data);  // (no serialized file: its header doesn't check out)
    o = fopen(path, "wb");
    for (int i = 0; i < 4096; i++) fputc(rnd(), o);
    fclose(o);
    snprintf(path, sizeof path, "%s/damaged", res);  // (cut short: its header's file size is wrong)
    o = fopen(path, "wb");
    fwrite(f.d, 1, f.n - 100, o), fclose(o);

    idx_unity(romfs);
    CHECK(idx_n == 3, "%zu stages indexed, 3 expected", idx_n);
    CHECK(idx_nfiles == 1, "%d files with stages, 1 expected", idx_nfiles);
    const Stage *all[3] = {&s0, &s1, &sc};
    FILE *files[4] = {0};
    for (int i = 0; i < 3; i++) {
        const IdxEnt *e = idx_find(all[i]->hash);
        CHECK(e, "stage %d not found", i);
        if (!e) continue;
        CHECK((e->zsize != 0) == (i == 0), "stage %d: %s", i, e->zsize ? "in a compressed block" : "stored as is");
        CHECK(e->const_offset == all[i]->coff && e->const_size == all[i]->cs, "stage %d: constants %u + %u", i,
              e->const_offset, e->const_size);
        ShaderBlob b;
        uint8_t *d = blob_read(e, &b, files);
        CHECK(d && b.size == all[i]->coff + all[i]->cs && !memcmp(d, all[i]->code, b.size), "stage %d read back wrong", i);
        free(d);
    }
    zc_clear();

    // The index kept between starts (cache/shader_index.bin, in the scratch folder): read back the same, and not
    // used once a game file changes or the cache file is damaged
    CHECK(chdir(argv[1]) == 0, "chdir %s", argv[1]);
    uint64_t key = idx_key(romfs);
    idx_cache_save(romfs, key);
    size_t had = idx_n;
    free(idx_tab), idx_tab = NULL, idx_cap = idx_n = 0;
    for (int i = 0; i < idx_nfiles; i++) free(idx_files[i].path);
    idx_nfiles = 0;
    CHECK(idx_cache_load(romfs, key), "the kept index wasn't read back");
    CHECK(idx_n == had && idx_nfiles == 1, "kept index: %zu stages in %d files", idx_n, idx_nfiles);
    for (int i = 0; i < 3; i++) {
        const IdxEnt *e = idx_find(all[i]->hash);
        CHECK(e, "kept index: stage %d not found", i);
        if (!e) continue;
        ShaderBlob b;
        uint8_t *d = blob_read(e, &b, files);
        CHECK(d && b.size == all[i]->coff + all[i]->cs && !memcmp(d, all[i]->code, b.size), "kept index: stage %d read back wrong", i);
        free(d);
    }
    zc_clear();
    for (int i = 0; i < 4; i++) if (files[i]) fclose(files[i]);
    snprintf(path, sizeof path, "%s/sharedassets0.resS", data);  // (a file without shaders grows: another key)
    o = fopen(path, "ab");
    fputc(0, o), fclose(o);
    CHECK(idx_key(romfs) != key, "a changed game file left the key as it was");
    FILE *c = fopen(IDX_CACHE_FILE, "r+b");  // (one byte of an entry changed: the hash at the end doesn't match)
    CHECK(c, "no %s", IDX_CACHE_FILE);
    if (c) { fseek(c, -20, SEEK_END), fputc(0x5A, c), fclose(c); }
    CHECK(!idx_cache_load(romfs, key), "a damaged kept index was used");

    printf("%s: %zu stages indexed from synthetic Unity files\n", failed ? "FAILED" : "ok", idx_n);
    return failed ? 1 : 0;
}
