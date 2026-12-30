#pragma once
#include "parity5i.h"

namespace dkcr::audio5j {
// Seven reviewed source-update loads. The explicit speaker branch is
// deliberately never modified. The other six still need positive proof
// from the actual invocation that the coefficient is automatic.
enum class BassLoad:uint8_t {mix0,mix1,mix2,mix3,mix_loop,speaker_automatic,speaker_explicit};
uint32_t bass_word(BassLoad,const audio5i::SourceBass&,uint32_t original) noexcept;
}
