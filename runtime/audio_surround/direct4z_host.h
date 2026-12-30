#ifndef DKCR_DIRECT4Z_HOST6J_H
#define DKCR_DIRECT4Z_HOST6J_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Native source integration. Inputs are ordinary value snapshots from the
 * current engine-owned operation, not a proof of object lifetime. No game
 * addresses, process memory access, engine calls or persistent state here. */
struct D4ZDefinition6j {
    uint32_t effect, group, variant, sample;
    float hd, far_distance;
    bool unique, spatial;
};
struct D4ZMaterial6j {
    uint32_t material, index, effect;
    bool present, selected;
};
struct D4ZEvent6j {
    int64_t signature[15];
    const struct D4ZMaterial6j *materials;
    size_t count;
    uint32_t material;
    bool current, actor_visible, selected_effect, ordinary_play;
    bool deferred_allowed, recovered, recovery_verified, material_verified;
};
struct D4ZVoice6j {
    struct D4ZDefinition6j definition;
    uint32_t active_sample;
    const char *clip;
    size_t clip_length;
    float origin[3], position[3], right[3], up[3], forward[3];
    float radius, pan_level, native_pan, native_span;
    float cache, knot, current_hd, current_far, voice_gain, channel_gain;
    bool current, eligible_mono_51, pose_available, update_pan_zero;
    bool distance_applied, source_context_current;
};
struct D4ZScope6l {
    bool native_spatial, definition_current, existing_own_matrix, sample_flagged_song;
    unsigned *near_result;
};
enum D4ZRoute6j { D4Z_KEEP6J=0, D4Z_REFERENCE6J=1, D4Z_ACTOR6J=2 };
enum D4ZSite6j { D4Z_VOLUME6J=1, D4Z_DISTANCE_OWNER6J=2,
                 D4Z_DISTANCE_META6J=3, D4Z_XYZ_OWNER6J=4 };
/* Call only at the actual original Apply/initializer boundary. On KEEP or
 * false, output remains untouched. Rows are FL FR FC LFE SL SR, before gain.
 * Passing a non-null malformed event does not become an actor admission. */
enum D4ZRoute6j dkcr_direct4z_row6j(const struct D4ZVoice6j *,
    const struct D4ZEvent6j *, float out[6]);
/* Native source admission remains mandatory: current/eligible refer to the
 * actual assigned SAMPLE voice, mono format, selected current DSP and 5.1.
 * definition_current is optional managed identity, not a native lease. On
 * false it admits reference only. The existing_own_matrix bit requires an
 * independently verified receipt for this very assignment. No ownership,
 * memory access or callback is implemented by this value-only interface. */
enum D4ZRoute6j dkcr_direct4z_row6l(const struct D4ZVoice6j *,
    const struct D4ZEvent6j *, const struct D4ZScope6l *, float out[6]);
bool dkcr_direct4z_parameter6j(const struct D4ZDefinition6j *, bool current,
    enum D4ZSite6j site, uint32_t random_stream, const float original[3], float out[3]);
#ifdef __cplusplus
}
#endif
#endif
