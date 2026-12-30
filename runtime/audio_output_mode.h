#pragma once
#include <stdbool.h>

/* The existing serialized settings and enum values remain compatible. */
enum { AUDIO_OUT_STEREO = 0, AUDIO_OUT_51 = 1, AUDIO_OUT_NATIVE_51 = 2, N_AUDIO_OUTS = 3 };

static inline int audio_output_normalize(int mode) {
    return mode >= AUDIO_OUT_STEREO && mode < N_AUDIO_OUTS ? mode : AUDIO_OUT_STEREO;
}

/* Resolve a preference at the boot boundary, before the game opens audio. */
static inline int audio_output_boot_mode(int requested, bool native_supported) {
    requested = audio_output_normalize(requested);
    return requested == AUDIO_OUT_NATIVE_51 && !native_supported ? AUDIO_OUT_51 : requested;
}

/* Stereo <-> upmix remains live. A native transition requires a new boot. */
static inline int audio_output_live_mode(int active, int requested, bool native_supported) {
    active = audio_output_normalize(active);
    requested = audio_output_boot_mode(requested, native_supported);
    if (active == AUDIO_OUT_NATIVE_51 || requested == AUDIO_OUT_NATIVE_51) return active;
    return requested;
}

static inline bool audio_output_restart_needed(int active, int requested, bool native_supported) {
    active = audio_output_normalize(active);
    requested = audio_output_boot_mode(requested, native_supported);
    return active != requested && (active == AUDIO_OUT_NATIVE_51 || requested == AUDIO_OUT_NATIVE_51);
}

/* Never reinterpret a guest buffer. Only the original stereo upmix expands it. */
static inline int audio_output_stream_channels(int active, int guest_channels) {
    return guest_channels == 2 && active == AUDIO_OUT_51 ? 6 : guest_channels;
}

static inline int audio_output_renderer_channels(int active) {
    return audio_output_normalize(active) == AUDIO_OUT_STEREO ? 2 : 6;
}
