// ASTC LDR decoder (2D blocks) to RGBA8, for GPUs without native ASTC (desktop NVIDIA / AMD).
// Bit-exact with ARM astcenc's 8-bit (decode_unorm8) decode, -dl (srgb = false) / -ds (srgb = true).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// blocks: row-major 16-byte blocks covering ceil(width/bw) x ceil(height/bh).
// rgba_out: width*height*4 bytes, tightly packed rows. Values are the 8-bit UNORM results (no sRGB
// -> linear conversion; srgb only selects the sRGB endpoint expansion, which changes rounding).
// Error / illegal blocks and HDR content decode to magenta (FF 00 FF FF).
void astc_decode_ldr(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh,
                     bool srgb, uint8_t *rgba_out);
// The same for block rows row0 .. row1 - 1 only (the rest of rgba_out untouched): pieces that can run in parallel.
void astc_decode_ldr_rows(const uint8_t *blocks, uint32_t width, uint32_t height, uint32_t bw, uint32_t bh,
                          bool srgb, uint8_t *rgba_out, uint32_t row0, uint32_t row1);

// One block -> bw*bh*4 bytes (rows of bw texels). Returns false for an error block (output magenta).
bool astc_decode_block(const uint8_t block[16], uint32_t bw, uint32_t bh, bool srgb, uint8_t *rgba_out);
