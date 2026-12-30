#pragma once
#include <array>
#include <cstdint>
namespace dkcr::audio5j {
using Vec3=std::array<double,3>;
struct Pose {
    Vec3 origin{}, position{}, right{}, up{}, forward{};
    double radius{}, pan_level{}, native_pan{}, native_span{};
};
struct Projection {Vec3 delta{};double x{},z{},native_x{};};
// Compute the prior project's listener-relative geometry from actual local
// pose values. The native pan/span consistency checks are retained. The
// caller must still establish pose lifetime and owner identity.
bool project(const Pose&,bool allow_partial,Projection&) noexcept;
struct Axes {double pan{},span{};};
enum class NearAdmission:uint8_t {unknown, not_admitted, strict_verified};
struct PositionPolicy {
    NearAdmission admission{NearAdmission::unknown};
    // These scalar observations must come from the verified live local
    // definition and original pan update; not from the legacy table.
    double near{}, cache{}, expected_knot{}, knot{};
    bool original_metadata_verified{};
    // A corrected knot does not imply the original Near cache was rewritten.
    double original_knot{};
    bool original_knot_verified{};
};
// On failure leaves output unchanged. Missing pose/metadata does NOT become
// positive proof of a reference. This is a conservative subset of 4Z.
bool select_reference_axes(const Pose&,const PositionPolicy&,Axes&) noexcept;
}
