#pragma once
#include <array>
#include <cstdint>

namespace dkcr::audio5i {
// FL FR FC LFE SL SR. FourBus is a pre-center, dry, ratio-only reference
// row, never final PCM. It is not assumed to be the original HD stock row.
using FourBus = std::array<double, 4>; // FL FR SL SR
using Row = std::array<double, 6>;

// Our own table-free center projection: conserve front electrical power
// and keep rear placement. No gain, reverb, pitch or output processing.
// This is an arithmetic primitive, not a local game binding.
bool center_reference(const FourBus& in, Row& out) noexcept;

// The current original game source update produces a separate automatic
// bass coefficient; this must NOT be inferred from the final LFE sample.
// All flags must be established by the current original invocation.
struct SourceBass {
    uint32_t speaker_mode{}, layout_mode{}, output_channels{}, matrix_mode{};
    bool source_update_verified{}, current_channel_verified{}, automatic_path_verified{};
    bool lfe_enabled{};
    float coefficient{}, factor{}, volume{};
};
enum class BassDecision : uint8_t { keep, suppress_automatic };
// Return the source coefficient to use in the current calculation ONLY.
// No mutation of channel state, authored LFE, other coefficients or wet PCM.
BassDecision source_bass(const SourceBass& in, float& coefficient) noexcept;

// This selection primitive is used only with a caller-proven dry matrix,
// a live voice, and a verified local reference law. An unvalidated stock
// row cannot masquerade as the 4Z positional reference.
struct DryFacts {
    bool original_direct_call{}, live_voice_verified{}, mono_3d_verified{};
    bool authored_route_absent{}, ratio_only_verified{}, reference_verified{};
    bool actor_route_verified{}, actor_focus_verified{}, full_direction_verified{};
    FourBus fallback{};
    double x{}, projected_z{}, span{}, level{};
};
enum class DryDecision : uint8_t { keep, reference_center, actor };
DryDecision select_dry(const DryFacts& in, Row& out) noexcept;
} // namespace dkcr::audio5i
