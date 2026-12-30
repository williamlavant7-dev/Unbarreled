#pragma once
#include "parity5i.h"
namespace dkcr::audio5j {
// Independent, table-free approximation to the previously used four-bus
// reference. Pan and depth are the effective values selected by the local
// position policy, not positions guessed from clip names. No gain, wet,
// pitch, timing or source selection in this arithmetic.
bool reference_four(double pan, double depth, audio5i::FourBus& out) noexcept;
bool reference_center(double pan, double depth, audio5i::Row& out) noexcept;
}
