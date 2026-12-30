#include "writer5j.h"

// Only called at the automatic load after the member, current owner and
// original coefficient provenance were checked in dkcr6k_bass.
extern "C" uint32_t dkcr6k_speaker_word(uint32_t word,float coeff,float factor,float gain,
    uint32_t speaker,uint32_t layout,uint32_t outputs,uint32_t mode,uint8_t lfe,
    bool selected,bool owner,bool automatic) {
    const dkcr::audio5i::SourceBass source{speaker,layout,outputs,mode,selected,owner,automatic,
                                         lfe==1,coeff,factor,gain};
    return dkcr::audio5j::bass_word(dkcr::audio5j::BassLoad::speaker_automatic,source,word);
}
