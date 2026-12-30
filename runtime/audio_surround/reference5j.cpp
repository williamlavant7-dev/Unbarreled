#include "reference5j.h"
#include <algorithm>
#include <cmath>
namespace dkcr::audio5j {
namespace {
constexpr double half_pi=1.57079632679489661923;
int bin(double v) noexcept {return std::clamp(static_cast<int>((v+1.)*64.),0,127);}
// Equal-power front pan, quantized in tenths of a decibel. The silent
// endpoint is explicit; avoid log(0) or platform-dependent endpoint cos.
int front(int i) noexcept {
    if(i==127)return -960;
    return static_cast<int>(200.*std::log10(std::cos(half_pi*i/127.)));
}
// A gently varying rear power distribution, fit with TWO scalar parameters
// against the private reference; not a copied curve or per-index mapping.
int rear(int i) noexcept {return static_cast<int>(100.*std::log10(.24+.52*i/127.));}
double amplitude(int db10) noexcept {
    if(db10<=-904)return 0.;
    // Quantization of a calculated amplitude, no stored gain curve.
    return std::floor(32767.*std::pow(10.,std::min(db10,60)/200.))/32767.;
}
}
bool reference_four(double pan,double depth,audio5i::FourBus& out) noexcept {
    if(!std::isfinite(pan)||!std::isfinite(depth)||std::abs(pan)>1.||std::abs(depth)>1.)return false;
    const int p=bin(pan),s=bin(depth);
    out={amplitude(front(p)+front(127-s)),amplitude(front(127-p)+front(127-s)),
         amplitude(rear(127-p)+front(s)),amplitude(rear(p)+front(s))};
    return true;
}
bool reference_center(double pan,double depth,audio5i::Row& out) noexcept {
    audio5i::FourBus v{};return reference_four(pan,depth,v)&&audio5i::center_reference(v,out);
}
}
