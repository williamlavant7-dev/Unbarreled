// Edits to the game's own UI textures as they're uploaded (runtime/nvn/texpatch.c): DKCR's button prompts in the
// controller's style, Mirror Mode's blue KONG letters, Controller Selection's controller pictures and the Super Kong
// look's silver heads. The other hooks (Hero Mode icon, heart and bottle tints) were LAS's, for Link's Awakening's
// textures: stubs now, the renderer's calls stay until its paths are taken out.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nvn.h"
#include "recolour.h"  // (TEXPATCH_RECOLOUR_BASE)

// The backend's marker for a texture (TexBackend.tp): a known texture's id + 1, or -1 for "checked, none" (0 stays
// "not checked yet"). Kept until the texture's contents change.
int texpatch_marker(const NvnTexture *t);
uint64_t texpatch_level0_hash(const NvnTexture *t);
bool texpatch_is_pad_atlas(int id);
// A draw with Controller Selection's controller atlas: each player's picture pointed at ours for that player's
// controller (vertices: position x first, texture coordinates at uv_off)
void texpatch_pad_draw(int id, uint8_t *vb, uint32_t stride, uint32_t uv_off, const void *ib, int itype, uint32_t count, int32_t base);
static inline int texpatch_bottle_kind(int id) { (void)id; return 0; }
static inline NvnTexture *texpatch_hint_icon(void) { return NULL; }
static inline bool texpatch_is_item_cursor(int id) { (void)id; return false; }
static inline void texpatch_note_draw(int id) { (void)id; }
static inline int texpatch_title_screen(void) { return 0; }
// Changes whenever the wanted look of the known textures changes (prompt style, controller, bindings): backends
// re-upload identified textures when it differs from the value they uploaded with.
uint32_t texpatch_generation(void);
// Whether the game is in Mirror Mode (runtime/hle/cheats.c, each frame): Blue KONG letters are only for it
void texpatch_set_mirror(bool on);
// Rewrites level `lv` of known texture `id` in place: `blocks` = its linear data in the texture's own format (rows of
// 4x4 blocks, `row` bytes apart). No-op for the Nintendo look.
void texpatch_apply(int id, uint32_t lv, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row);
// Character heads the game copies from a buffer into textures of their own (exec.c copy_buffer_to_texture): which
// one level 0's pixels (RGBA8, w x h, packed) are, or -1; then the Super Kong look drawn on a level's pixels in place
int texpatch_copied_head(uint32_t w, uint32_t h, const uint8_t *px);
void texpatch_copied_apply(int id, uint8_t *px, uint32_t w, uint32_t h);
static inline int texpatch_heart_kind(int id) { (void)id; return 0; }
static inline void texpatch_heart_tint(int kind, float tint[8]) { (void)kind, (void)tint; }
