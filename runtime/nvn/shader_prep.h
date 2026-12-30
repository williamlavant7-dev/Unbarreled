// Shader preparation (first launch): the game's shader variants are translated, compiled and built into pipelines
// before the game starts, so a first visit anywhere has no compile hitch or pop-in. The approach follows
// SuperMarioWonderRecomp's ahead-of-time shaders (github.com/BelmanteGu/SuperMarioWonderRecomp).
//
// What ships is only a list of variant records (runtime/nvn/shader_variants.txt): pipeline / compute state in NVN terms
// (formats, vertex layout, blend state, ...) plus each shader's identity as a one-way hash of its code bytes. No
// shader code ships in any form: the code is found by that hash in the player's own game files (DKCR: Unity's Shader
// and ComputeShader objects in romfs/Data; LAS: the BNSH shader containers in the romfs' shader archives, effects and
// UI archives, and in the main module's data), and each backend builds the variants on the player's machine through
// the same code its draws use. The objects are kept for the game, which finds them by content at first use (code
// addresses differ from run to run). Anything the list misses still compiles at first use (asynchronously, as before)
// and is logged as a first visit.
//
// DKCR's files skip the start screen: the game's GPU device setup runs it (shader_prep_boot) - before the game's first
// frame on a first start, with "Preparing shaders" and a bar on the window, and in the background on later starts.
// LAS's start screen runs it once the game files are set up or updated (runtime/ui/launcher.mm: a progress bar and
// Skip), and on every later start in the background (warm system shader caches: well under a second here); a PLAY
// before that is done shows the same bar. One run at a time. Later
// (phase 2): a Metal binary archive and periodic Vulkan pipeline cache saves (renderer_prepare_end), and a tag that
// invalidates them when the translator changes.
//
// LARECOMP_RECORD_KEYS=<file> (dev): every program / pipeline / compute variant the game builds is appended to <file>
// (one line each, deduplicated), e.g. during a shader tour (LARECOMP_SHADER_TOUR, runtime/ui/shader_tour.mm).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SR_FLIP_Y = 1, SR_DEPTH_MINUS_ONE = 2, SR_FLIP_X = 4 };

typedef struct {
    char kind;               // 'G' graphics pipeline, 'C' compute program
    uint64_t vs, fs;         // code hashes (shader_code_hash); compute: vs
    uint8_t flags;           // SR_*: lower-left window origin, NVN depth mode [-1, 1], mirrored composite
    uint8_t nattrib, nstream, ncolor;
    uint32_t attrib[16];     // NVN vertex attribute state: format | stream << 8 | offset << 13
    uint32_t stream[16][2];  // vertex stream stride, divisor
    uint32_t color[8];       // render target texture formats (0: no target)
    uint32_t cview[8];       // render target view formats (0: the texture's own)
    uint32_t depth;          // depth / stencil target format (0: none)
    uint32_t samples;        // samples of the targets (1: single-sampled)
    uint32_t channel_mask;   // color write masks, 4 bits per target
    uint8_t blend_on;        // blending enabled, 1 bit per target
    uint8_t blend[8][8];     // NVN blend state per target (zero where blending is off)
    uint8_t a2c;             // alpha to coverage
    uint8_t topo;            // primitive class: 0 points, 1 lines, 2 triangles
    uint8_t poly_fill;       // filled polygons (0: lines)
    uint32_t local[3];       // compute: local size
    uint32_t group;          // not 0: built into the store on disk, with others of this number, and let go (Settings >
                             // Prepare all shaders)
} ShaderRec;

// The record's text form (one line, no newline) and back
void shader_rec_format(const ShaderRec *r, char *out, size_t n);
bool shader_rec_parse(const char *line, ShaderRec *r);

// One-way hash of a shader's code bytes: what identifies a shader in the records
uint64_t shader_code_hash(const uint8_t *code, size_t n);
struct NvnShaderStage;
uint64_t shader_stage_hash(const struct NvnShaderStage *s);  // its code up to the end of its constants; 0: unknown
uint8_t shader_topo_class(uint32_t mode);                     // NVN draw mode -> ShaderRec.topo

// Stale-program detector. The in-process program and compute lookups are keyed by guest code address and the
// code's hash taken at nvnProgramSetShaders, NvnShaderStage.hash - shaders the game loads at an address it used before
// get programs of their own. Code rewritten in place without a new nvnProgramSetShaders
// still hits the old program: each program keeps a fingerprint of the code it was built from (its full hash, taken
// once, plus its length and a few sampled words); every bind compares only the length and the sampled words. A
// mismatch logs "[shader] stale program: ..." (16 lines at most) and stops checking that fingerprint. Detection only:
// the program returned is unchanged.
typedef struct ShaderFp {
    uint64_t hash;   // shader_stage_hash when taken
    uint32_t len;    // bytes hashed (code up to the end of its constants)
    uint32_t w[4];   // sampled words
    uint8_t state;   // 0 not taken, 1 checking, 2 off (no constants to bound the code, or already reported)
} ShaderFp;
// Takes the fingerprint on first use, compares it after that. stage: "vs", "fs", "cs" (for the log)
void shader_fp_check(ShaderFp *fp, const struct NvnShaderStage *s, const char *stage);

// (LARECOMP_RECORD_KEYS, the player's own list) note a variant the game builds; cheap when recording is off
bool shader_rec_recording(void);
void shader_rec_note(const ShaderRec *r);

// ---- the player's own list (runtime/nvn/shader_seen.c): cache/shader_seen.txt in the data folder, in the shipped
// list's format. Every variant the game builds that the shipped list doesn't have is added (queued by
// shader_rec_note, written by a background thread in batches and at exit; at most 20000 records), and the next
// preparation does them after the shipped list ("[shader] prepared N + M seen before"), so a shader met once is
// ready from the second run on. LARECOMP_SHADER_SEEN=0 turns it off (nothing recorded, nothing prepared from it).
// The records' shaders are kept too (cache/shader_code.bin, shader_seen_code): where their code comes from when the
// game files' index has it nowhere.
bool shader_seen_on(void);
bool shader_seen_any(void);  // the player's list has records (there is something to prepare)
void shader_seen_note(const ShaderRec *r);
// (with shader_seen_note) the code of a record's shader, hash: its shader_stage_hash; once per process, copied here and
// appended to SHADER_CODE_FILE off this thread (if not there yet)
struct NvnShaderStage;
void shader_seen_code(const struct NvnShaderStage *s, uint64_t hash);
#define SHADER_CODE_FILE "cache/shader_code.bin"
#define SHADER_CODE_ENTRY_MAX (1u << 20)  // one shader's code + constants at most (bytes)
bool shader_seen_shipped(const char *line);  // the record (its text form) is in the shipped list
// (preparation) the file's text (NULL: none) and the game id in its header (0: none)
char *shader_seen_read(uint64_t *file_game);
// (preparation) game: the id of the game files' shaders; keep (not NULL: the file was of another game): the records
// whose shaders this game has, to replace the file's records with
void shader_seen_prep_done(uint64_t game, const char *keep);
const char *shader_prep_shipped_list(void);  // the shipped list's text

// First visits: a program / pipeline / compute program the game had to build itself (preparation didn't cover it).
// what: "program", "pipeline", "compute"; a, b: its shaders' hashes; id: what it is (logged once per process)
void shader_first_visit(const char *what, uint64_t a, uint64_t b, uint64_t id);

// ---- preparation
// Shader code found in the game files for a record's hash
typedef struct {
    const uint8_t *code;     // the stage's code (graphics: with the 0x30-byte NVN header and the program header)
    uint32_t size;           // bytes up to the end of its constants
    const uint8_t *control;  // its control section (NULL: not needed - the record holds the compute local size)
    uint32_t const_offset, const_size;
} ShaderBlob;

// Backend (runtime/nvn/renderer.m, runtime/nvn/vulkan/exec.c): build what the record describes through the draw
// path's own code and keep it for the game. Called on one thread, before the game or while it runs
// (shader_prep_boot); builds may finish later (renderer_prepare_pending). false: not built (the backend can't, or the
// translation failed).
bool renderer_prepare_begin(void);
bool renderer_prepare(const ShaderRec *r, const ShaderBlob *vs, const ShaderBlob *fs);
int renderer_prepare_pending(void);
void renderer_prepare_end(void);  // all builds done (e.g. keep the pipeline cache)
// A later start's preparation is running beside the game (shader_prep_boot), from indexing the game files to its last
// build: the Vulkan backend's draws wait longer for their builds then (vulkan/exec.c build_wait)
bool shader_prep_in_background(void);
// A first start's preparation is running before the game's first frame (the hang watchdog waits: rqueue.c)
bool shader_prep_before_first(void);
void renderer_cache_tag(char *out, size_t n);  // its shader caches' tag (shader_cache_tag), once the GPU device is made
// A window frame of black and the overlay only (menu_status): the game's thread, before the game's first present
void renderer_status_frame(void);
// Blending set per draw, not baked into each pipeline (Vulkan: vk.h dynb)
bool renderer_dynamic_blend(void);
bool shader_prep_all(void);  // Settings > Prepare all shaders (or LARECOMP_SHADER_ALL)
// Programs can be built into a store on disk (ShaderRec.group; Vulkan: progstore.c)
bool renderer_program_store(void);
// The store has every program of a game version (shader_prep.c version_id), kept in the store: gone when it is emptied
bool renderer_programs_whole(uint64_t version);
void renderer_programs_set_whole(uint64_t version);

// Prepares every record of the shipped list (LARECOMP_SHADER_LIST=<file>: that list instead) from the game files in
// romfs (the extracted romfs folder), then the player's own list (shader_seen_*). progress(done, total) is called now
// and then: total is the number of variants this run prepares (0 while the game files are indexed), done only goes
// up and reaches total when the last build is done; *cancel (any thread) stops it early (builds already started finish in the background). Logs
// "[shader] prepared N + M seen before, not found K". Returns false
// when it couldn't start (no list, no GPU device).
bool shader_prep_run(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel);
// At game start (runtime/nvn/objects.c, the GPU device made), when no preparation ran in this process (the start
// screen runs it for LAS; DKCR's files start the game without it): on a first start - no cache/shader_prep_<version>.tag
// for this shipped list, build, GPU and driver, or programs still to build with Prepare all shaders - before the game's first frame, the window showing the progress
// (renderer_status_frame), so no draw of the first session waits on a build; on later starts in the background while
// the game boots, where builds the game asks for go first (vulkan/exec.c). LARECOMP_SHADER_PREP=1 (tests): always
// before the first frame; =0: none.
void shader_prep_boot(const char *romfs);

// ---- the shader caches' tag (Metal binary archive, Vulkan pipeline cache): this build, the translator, the prepared
// objects' format and the GPU / driver; a cache with another tag is discarded (rebuilt as the game runs)
#define SHADER_CACHE_VERSION 1  // (bump when what goes into the caches changes meaning)
void shader_cache_tag(char *out, size_t n, const char *gpu);       // gpu: device name, driver / OS version
bool shader_cache_tag_ok(const char *tag_path, const char *tag);   // the cache's tag file says tag
void shader_cache_tag_write(const char *tag_path, const char *tag);  // (written atomically)
bool shader_cache_write(const char *path, const void *data, size_t n);  // temp file + rename: never half-written
