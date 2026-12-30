#pragma once
#include "geometry5j.h"
#include "parity5i.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Native surround positioning. The engine supplies values from
// the current, already owned audio operation. No object addresses, retained
// context, locks, heap allocations, game-memory access, or engine calls.
// This interface is not a lifetime proof and is not an installed host hook.
namespace dkcr::direct6i {
struct Key { uint32_t effect{}, group{}, variant{}; };
struct Definition {
    Key key{};
    uint32_t sample{};
    double hd{}, far{};
    bool unique{}, spatial{};
};
using Signature=std::array<int64_t,15>;
struct Material {
    uint32_t material{}, index{}, effect{};
    bool present{}, selected{};
};
struct Event {
    Signature signature{};
    const Material* materials{};
    size_t count{};
    uint32_t material{};
    // These are facts from the real original caller, not policy outputs.
    bool current{}, actor_visible{}, selected_effect{}, ordinary_play{};
    bool deferred_allowed{}, recovered{}, recovery_verified{}, material_verified{};
};
struct CurrentVoice {
    Definition definition{};
    uint32_t active_sample{};
    std::string_view clip{};
    audio5j::Pose pose{}; // native_pan/span must be valid even when pose unavailable
    double cache{}, knot{}, current_hd{}, current_far{};
    double voice_gain{}, channel_gain{};
    bool current{}, eligible_mono_51{}, pose_available{}, update_pan_zero{};
    bool distance_applied{}, source_context_current{};
};
// 6L separates the current native voice from optional managed event metadata.
// These are facts supplied by the actual engine-owned operation. Neither
// the policy nor these flags confer ownership or authorize a guest write.
struct Scope6l {
    bool native_spatial{}, definition_current{}, existing_own_matrix{}, sample_flagged_song{};
    unsigned *near_result{};
};
enum class Route : uint8_t { keep, reference, actor };
enum class ParamSite : uint8_t { volume_draw, distance_owner, distance_meta, xyz_owner, unrelated };
using Triple=std::array<double,3>;
struct Counts { size_t slots{}, actors{}, contracts{}, layouts{}, corrections{}; };
Counts counts() noexcept;
// Event admission checks the complete supplied fingerprint. Output is
// assigned only on success. Direct and material paths are distinct.
bool admit_event(const Definition&,const Event&,uint32_t& selected_material) noexcept;
// At the real initializer's corresponding operation, preserve all original
// arguments unless exact old values and the unique local definition match.
// The caller executes its original RNG/setter once, with the selected args.
bool select_parameter(const Definition&,bool current,ParamSite,const Triple&,Triple&) noexcept;
// Compute only the dry row from a synchronous value snapshot. The host must
// already own the current voice and use its original matrix application path.
// A missing event permits the ordinary 4Z reference, never a guessed actor.
Route select_row(const CurrentVoice&,const Event*,audio5i::Row&) noexcept;
// A missing/stale managed context disables Near/Actor, not ordinary 4Z
// reference, provided the actual native source is independently current.
// Initial writes use the mono eligibility list, positive gain,
// and original flagged-SAMPLE geometry admission. Existing ownership means
// the same assignment's verified matrix, never just a reused handle.
Route select_row_scoped6l(const CurrentVoice&,const Event*,const Scope6l&,audio5i::Row&) noexcept;
} // namespace dkcr::direct6i
