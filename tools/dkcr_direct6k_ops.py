"""Narrow 1.1.0 additions for the native audio generator."""
from hashlib import sha256
from dkcr_direct6k import BUILD, require

PINS = {
    0x7002a9ad60: '1c1d757f64555f6eb33b06d71c8580dda75dd4a71b4ced8e35cbd0d1f0049ebf',
    0x7002a9b200: 'c6a66ae7de1efd11a1df83121f1108f4faaf8dd388a7aec6f4a7ee0d71be1129',
    0x7002d1ff00: '55208714072c49cd32684c0bc0c595fcc1fc0e08ef01039bb1ab860c0cdda942',
    0x7002d16620: 'c20ff2c4fc22163431d4965b2cea30b2a2ce4dfd86be194635a5433421c418ff',
    0x7002d1d430: 'ec726318a3b196e1580933b1684257b0c938c34a85636684e4bd2927caa67178',
    0x7002d2e3a0: '5a2a5c7b4212854d9c6227324ee99c0212ed26b51704c8400169825f11780bdc',
}

def operations(lines, a, build, dynamic):
    require(build.upper() == BUILD and not dynamic, '6K requires fixed-base DKCR 1.1.0')
    if a not in PINS:
        return lines
    raw = ('\n'.join(lines).rstrip()+'\n').encode()
    require(sha256(raw).hexdigest()==PINS[a], f'6K operation changed at {a:x}')
    out = list(lines)

    def before(needle, code):
        indices=[i for i,line in enumerate(out) if needle in line]
        require(len(indices)==1, f'ambiguous operation at {a:x}')
        out.insert(indices[0], '    '+code)

    if a==0x7002a9ad60:
        out.insert(0,'#include "audio_surround/direct6k.h"')
        out[2:2]=[
            '    struct D4ZFamily family6k;',
            '    const uint64_t mgr6k=c->x[0], info6k=c->x[2], effect6k=c->x[3];',
            '    const bool captured6k=dkcr6k_enabled() && !c->eh_resume &&',
            '        dkcr6k_family(c,&family6k.event,family6k.entries);']
        before('rt_hook(c, 0x7002a9affcull)', '''    const uint64_t sp6k=c->sp, anim6k=c->x[6], iso6k=c->x[7];
    const bool use6k=captured6k && c->x[0]==c->x[24] && c->x[20]==mgr6k &&
        c->x[3]==info6k && c->x[4]==effect6k && (uint32_t)c->x[2]==family6k.event.signature[1];''')
        before('rt_hook(c, 0x7002a9b000ull)', '''    if (use6k && c->sp==sp6k && c->x[30]==0x7002a9b000ull)
        dkcr6k_played(c,&family6k,anim6k,iso6k);''')
    elif a in (0x7002d16620, 0x7002d1d430):
        # The pinned start_sample keeps its owner in X19 and meta in X20.
        # Save before clobber, require the actual meta argument, and check
        # the selected slot, asset and handle inside the operation.
        init=a==0x7002d1d430
        lr='0x7002d20318ull' if init else '0x7002d200ccull'
        out[1:1]=[
            '    extern void dkcr6k_parameter(Cpu *, unsigned, uint64_t, uint64_t, uint64_t);',
            '    const uint64_t meta6k=c->x[20];',
            '    const uint64_t instance6k='+('c->x[0];' if init else '0;'),
            f'    const uint64_t owner6k=!c->eh_resume && c->x[30]=={lr} && c->x[{3 if init else 0}]==meta6k ? c->x[19] : 0;']
        for target,site in ([('0x7002d1e274ull;',1),('return f_7002d31b60(',3)] if init else
                            [('0x7002d16848ull;',2),('0x7002d16b38ull;',4)]):
            before(target, f'dkcr6k_parameter(c,{site},owner6k,meta6k,instance6k);')
    return out
