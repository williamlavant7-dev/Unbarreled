#include "parity5i.h"
#include "routing5b.h"
#include <algorithm>
#include <cmath>

namespace dkcr::audio5i {
bool center_reference(const FourBus& a, Row& out) noexcept {
    for (double v : a) if (!std::isfinite(v) || v < 0 || v > 1) return false;
    const double ll=a[0]*a[0], rr=a[1]*a[1], power=ll+rr;
    Row next{a[0],a[1],0,0,a[2],a[3]};
    if (power >= 1e-12) {
        const double norm=std::sqrt(power);
        next[0]=std::max(0.0,ll-rr)/norm;
        next[1]=std::max(0.0,rr-ll)/norm;
        next[2]=2*a[0]*a[1]/norm;
    }
    const double result=next[0]*next[0]+next[1]*next[1]+next[2]*next[2];
    if (!std::isfinite(result) || std::abs(result-power)>1e-12) return false;
    out=next;return true;
}
BassDecision source_bass(const SourceBass& s, float& coefficient) noexcept {
    if (!s.source_update_verified || !s.current_channel_verified || !s.automatic_path_verified || !s.lfe_enabled ||
        s.speaker_mode!=5 || s.layout_mode!=5 || s.output_channels!=6 || (s.matrix_mode!=0 && s.matrix_mode!=2) ||
        !std::isfinite(s.coefficient) || !std::isfinite(s.factor) || !std::isfinite(s.volume) ||
        s.coefficient<=0 || s.coefficient>4 || s.factor<0 || s.factor>1) return BassDecision::keep;
    coefficient=0.f;return BassDecision::suppress_automatic;
}
DryDecision select_dry(const DryFacts& s, Row& out) noexcept {
    if (!s.original_direct_call || !s.live_voice_verified || !s.mono_3d_verified ||
        !s.authored_route_absent || !s.ratio_only_verified) return DryDecision::keep;
    Row next{};
    if (s.actor_route_verified && s.actor_focus_verified && s.full_direction_verified &&
        route5b_hybrid(1.,s.x,s.projected_z,s.span,s.level,next.data())==0) {
        out=next;return DryDecision::actor;
    }
    if (!s.reference_verified || !center_reference(s.fallback,next)) return DryDecision::keep;
    // Never manufacture a nonzero row, and keep the original writer when no
    // locally verified reference is present. The caller must enforce the
    // actual row owner, gain/send separation and local lifetime fence.
    out=next;return DryDecision::reference_center;
}
}
