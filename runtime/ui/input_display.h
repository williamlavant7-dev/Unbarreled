// Input display (Settings > Video): the game buttons and left stick this PC's player presses, as the game reads them,
// in a corner of the window, and with "Show in recordings" in F12's videos too (runtime/ui/input_display.mm).
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint16_t b; int16_t lx, ly; } InputShown;  // (b: the game's button bits, as NetPad's)
void input_shown(InputShown *out);  // runtime/hle/input.c: what the game last read for this PC's player

// Render thread: drawn into a recorded frame's pixels, top row first - BGRA8, or with nits ({white, peak}) RGBA16 PQ
// BT.2020 (an HDR recording)
void input_display_composite(void *pixels, uint32_t w, uint32_t h, uint32_t stride, const InputShown *st, const float *nits);

#ifdef __cplusplus
}
// (runtime/ui/menu.mm, inside its ImGui frame) on the window: scale is the overlay's (1 at 1080p)
void input_display_overlay(float scale);
#endif
