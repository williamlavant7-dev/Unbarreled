#include "writer5j.h"
#include <cmath>
#include <cstring>
namespace dkcr::audio5j {
uint32_t bass_word(BassLoad site,const audio5i::SourceBass& facts,uint32_t original) noexcept {
    switch(site){
    case BassLoad::mix0:case BassLoad::mix1:case BassLoad::mix2:case BassLoad::mix3:
    case BassLoad::mix_loop:case BassLoad::speaker_automatic:break;
    default:return original;
    }
    uint32_t expected{};std::memcpy(&expected,&facts.coefficient,sizeof(expected));
    if(expected!=original)return original;
    float coefficient=facts.coefficient;
    if(audio5i::source_bass(facts,coefficient)!=audio5i::BassDecision::suppress_automatic)return original;
    uint32_t result{};std::memcpy(&result,&coefficient,sizeof(result));return result;
}
}
