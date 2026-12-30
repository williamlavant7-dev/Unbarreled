"""Prepare checked native audio operations in a separate object tree."""
import hashlib,sys
from pathlib import Path
from dkcr_direct6k import wrap_rendered, BUILD, ENTRY

full6m='--full6m' in sys.argv or '--native51' in sys.argv
reference='--reference' in sys.argv or '--native51' in sys.argv
if full6m and not reference: raise ValueError('6M requires reference target')

# Six original automatic coefficient loads, not the seventh explicit
# speaker branch. Check the actual load instruction, not just its label.
BASS6M=((0x61f3c,26,0),(0x61f54,26,0),(0x61f6c,26,0),
        (0x61f84,26,0),(0x62a74,26,0),(0x62bf0,8,3))
def insert_bass6m(lines):
    out=list(lines)
    if any('dkcr6m_bass' in line for line in out): raise ValueError('duplicate 6M transform')
    def original(site,ch,v):
        label=f'L_70{site:08x}:;'
        load=f'    {{ uint64_t ea = c->x[{ch}] + 0x1acull; c->v[{v}] = LD32(ea); }}'
        ids=[i for i,line in enumerate(out) if line==label]
        if len(ids)!=1 or out[ids[0]+1]!=load: raise ValueError(f'6M coefficient load differs: {site:x}')
        return ids[0]+1
    explicit=original(0x62c6c,8,3)
    if explicit<0: raise ValueError('missing explicit branch')
    for i,(site,ch,v) in enumerate(BASS6M):
        j=original(site,ch,v)
        out.insert(j+1,f'    c->v[{v}] = dkcr6m_bass(c,{i},c->x[19],c->x[{ch}],(uint32_t)c->v[{v}]);')
    out.insert(1,'    extern uint32_t dkcr6m_bass(const Cpu *,unsigned,uint64_t,uint64_t,uint32_t);')
    return out
pins={
    0x146ea20: (647, "c98629bd732e8f3674ca9fd77a5723c58091ef3f8968d76228db224917e23bba"),
    0x61c00: (14, "f4b293c32a1ab53cc6e9117fe88dd202a4f9015009d27b57fe6327e45b41d4d7"),
    0x6b480: (15, "fa29afc41a0ea73be0661196a34cea78a1b668cbc5d8f86bf3565bd59bf5c776"),
    0x817d0: (20, "749c9c0f447daa1ce7fcba0bb3b38fb9a8adc2016a973bf91805bbde1c84b442"),
    0x7f440: (20, "2e39c87b40aa735da2bfe14907d96cb496c7b5fb11f61e4c3ff67c0bd700c4e7"),
    0x83210: (20, "8035d0fab8ed86deff629236051b2d00bb38a478103e5393eb9b2ba1e850e288"),
    0x8334c: (20, "26007f9e72e63107aa38c9f9829cf9ee9af3b5194e80a83134adf3b87fa068a3"),
    0xb6630: (28, "579c00145307e82edf67f04cbc3518a1eaad091704135ffb92e2d1fd07dac3be"),
    0xa8420: (28, "59433e0d212c94da6eb8f41ef8823f40e928580a16e07996e7dd429a3b81f658"),
    0x14381e0: (637, "f683ff3662b120385d5f2c52f722fc78afe873370cdaf8a7e1d2fd980ddb63ab"),
    0x14682a8: (647, "ebe0c660ba5c6786add12bff437d8788a50c50f62c9c909f18f8ad395c477ef4"),
    0x146a140: (647, "45b0ea8d16df32e34b195142a2e66df249899a1bc80fd84db982164e438f299b"),
    0x146799c: (647, "d17bbfe5e4a1e9fc3d2c0b9b04c36306045f00f2183119f335ebd8af51d2f56d"),
    0x2d1ff00: (1461, "55208714072c49cd32684c0bc0c595fcc1fc0e08ef01039bb1ab860c0cdda942"),
    0x2d2e130: (1463, "0037e47d1115bc613b8c088adc64940985941cc8275327532147d3704296fc27"),
    0x2d2cd30: (1463, "679b603b760443f9d8ce2367d1b20ee98677d8e75659fd5a43086ddb5acffebb"),
}
if reference:
    pins[0x7eab0]=(20,"ec97fe04f9d0eb6ed35f1657d7892a45ebbaf4316e5d93dbaa5329d41444b3bd")
if full6m:
    from dkcr_direct6k_ops import operations
    pins.update({
        0x2a9ad60: (1413, '1c1d757f64555f6eb33b06d71c8580dda75dd4a71b4ced8e35cbd0d1f0049ebf'),
        0x2a9b200: (1413, 'c6a66ae7de1efd11a1df83121f1108f4faaf8dd388a7aec6f4a7ee0d71be1129'),
        0x2a9be40: (1413, '8e52be11b89f3040e70e2b68e00aa6d5a85a451adaf0555f62ae1b99f93a301c'),
        0x2a9b930: (1413, '59c9e3e7a29bcc972959747f58a51e67b754c2143a44b7c430767c490c7146e2'),
        0x2d23020: (1461, 'b88a3fb1066112093d3e41999f47c8e9876bde28ec06f81319cd3f76e46586f5'),
        0x2d23970: (1461, '2aedfd39e5531c527574e709477eb5e3a629325150744a3cb4726898ed72af2d'),
        0x2d16620: (1460, 'c20ff2c4fc22163431d4965b2cea30b2a2ce4dfd86be194635a5433421c418ff'),
        0x2d1d430: (1461, 'ec726318a3b196e1580933b1684257b0c938c34a85636684e4bd2927caa67178'),
        0x2d23cf0: (1461, 'ebda22469fc5bf149ccb89333dc827cd4ac4e15114cdba8ce3cbb02c37fa393c'),
    })

def observe(off,s):
    lines=s.splitlines()
    def inject(token,call,after=False,n=1):
        ids=[j for j,l in enumerate(lines) if token in l]
        if len(ids)!=n: raise ValueError(f'{off:x}: expected {n} sites for {token}, got {len(ids)}')
        for j in reversed(ids): lines.insert(j+int(after),'    '+call)
    def mark(site,*args):
        return 'dkcr6l_mark(c,'+str(site)+','+','.join('c->x[%s]'%i if type(i)==int else i for i in (*args,*(['0']*(4-len(args)))))+');'
    if full6m and off in (0x2a9ad60,0x2d16620,0x2d1d430):
        lines=operations(lines,0x7000000000+off,BUILD,False)
        if off==0x2a9ad60:
            lines=[l.replace('dkcr6k_enabled()', 'epoch6m!=0').replace('dkcr6k_family(', 'dkcr6m_family(')
                    .replace('dkcr6k_played(c,&family6k,anim6k,iso6k);','dkcr6m_node(c,&family6k,anim6k,iso6k,epoch6m);') for l in lines]
            lines.insert(2,'    const unsigned epoch6m=dkcr6m_epoch(c);')
        else:
            lines=[l.replace('dkcr6k_parameter','dkcr6m_parameter') for l in lines]
            if off==0x2d16620:
                inject('0x7002d16848ull; f_', 'dkcr6m_op(c,7,owner6k,meta6k,2);',True)
                inject('0x7002d16b38ull; f_', 'dkcr6m_op(c,7,owner6k,meta6k,4);',True)
            else:
                inject('0x7002d1e274ull; f_', 'dkcr6m_op(c,7,owner6k,meta6k,1);',True)
    elif full6m and off==0x2a9b200:
        inject('rt_hook(c, 0x7002a9b5f8ull)', 'const uint64_t node6m=c->x[19], playarg6m=c->x[0], playsp6m=c->sp;')
        inject('rt_hook(c, 0x7002a9b5fcull)', 'if (!c->eh_resume && c->sp==playsp6m && c->x[30]==0x7002a9b5fcull && playarg6m==node6m+0x48) dkcr6m_op(c,1,node6m,c->x[0],c->x[1]);')
    elif full6m and off in (0x2a9be40,0x2a9b930,0x2d23020,0x2d23970):
        lines.insert(1,'    dkcr6m_op(c,%d,c->x[0],0,0);'%(2 if off in (0x2a9be40,0x2a9b930) else 3))
    elif full6m and off==0x2d23cf0:
        inject('0x7002d23f4cull; f_', 'if(!c->eh_resume && c->x[30]==0x7002d23f4cull) dkcr6m_op(c,5,c->x[19],c->x[23],0);',True)
    elif off==0x7eab0:
        lines[1:1]=['    extern bool dkcr6l_hold(Cpu *);',
                    '    if (dkcr6l_hold(c)) { c->x[0]=0; return; }']
    elif off==0x2d2e130:
        lines=wrap_rendered(lines,name='main',build_id=BUILD,entry=ENTRY)
        lines=[l.replace('dkcr_direct4z_post_apply6k','dkcr6l_applied') for l in lines]
        inject('    f_7002d2e130_direct6k_original(c);',mark(1,0))
    elif off==0x2d1ff00:
        inject('rt_hook(c, 0x7002d20318ull)',mark(2,19,21,20))
        if full6m:
            inject('0x7002d200ccull; f_', 'dkcr6m_op(c,6,c->x[19],c->x[20],0);')
            inject('32; ST64(ea, c->x[21]); c->x[8] = ea;', 'dkcr6m_op(c,4,c->x[19],c->x[21],0);',True)
    elif off==0x2d2cd30:
        inject('0xa6ull; ST8(ea, 0u)',mark(3,19))
    elif off==0x14381e0:
        inject('0x7001439084ull; f_',mark(4,19,0,'(uint32_t)c->x[0]?0:LD64(c->sp+64)'),True)
    elif off==0x146ea20:
        inject('0x700146eeecull; f_',mark(4,22,0,'(uint32_t)c->x[0]?0:LD64(c->x[29]+24)'),True)
    elif off==0x14682a8:
        # Capture the actual parent of the wrapper at each native caller.
        lines[0]=lines[0].replace('void f_70014682a8(', 'static void attach6l_impl(')
        lines.extend(["void f_70014682a8(Cpu *c) {",
          "    const uint64_t lr=c->x[30], wrapper=c->x[0], handle=c->x[1], sp=c->sp;",
          "    const uint64_t parent=lr==0x700145b784ull?c->x[19]:lr==0x700146ef04ull?c->x[22]:lr==0x70014738f8ull?c->x[21]:0;",
          "    dkcr6l_mark(c,6,wrapper,handle,lr,parent);",
          "    attach6l_impl(c);",
          "    if (!c->eh_resume && c->sp==sp && c->x[30]==lr)",
          "        dkcr6l_mark(c,5,lr==0x7001439188ull?c->x[19]:0,wrapper,handle,parent);",
          "}"])
    elif off==0x146a140:
        inject('0x700146a2c0ull; f_',mark(7,0,1))
    elif off==0x8334c:
        inject('0x70ull; ST64',mark(8,0,1),True)
    elif off==0x83210:
        inject('0x298ull; ST64',mark(9,8,1),True)
    elif off==0x146799c:
        inject('0x7001467bd8ull; rt_dispatch',mark(10,21))
    elif off==0x7f440:
        inject('0x700007f734ull; rt_dispatch',mark(11,19,8))
        inject('0x28ull; ST64(ea, 0ull)',mark(12,19,26,22),False,2)
        inject('0x700007f7b0ull; f_',mark(13,19,26,0))
        inject('0x110ull; ST32',mark(14,19),False)
    elif off==0x817d0:
        inject('0x7000081840ull; rt_dispatch',mark(15,19,0,21,8))
        if reference:
            inject('0x7000081840ull; rt_dispatch','{ extern void dkcr6l_selected(Cpu *); dkcr6l_selected(c); }')
        inject('0x7000081840ull; rt_dispatch',mark(16,19,0),True)
    elif off==0xb6630:
        inject('0x70000b6670ull; rt_dispatch',mark(17,19,0,20,8))
        inject('0x70000b6670ull; rt_dispatch',mark(18,19,0),True)
    elif off==0x61c00:
        if full6m:
            lines=insert_bass6m(lines)
            for i,pc in enumerate((0x61f4c,0x61f64,0x61f7c,0x62350,0x62a84)):
                j=lines.index(f'L_70{pc:08x}:;')
                if 'ST32(ea, VS32(0))' not in lines[j+1]: raise ValueError(hex(pc))
                lines.insert(j+2,'    '+mark(26,str(i),'(uint32_t)c->v[0]',19,26))
            inject('L_7000062c70:;',mark(27,19,8,'(uint32_t)c->v[3]'),True)
            inject('0x7000063100ull; rt_dispatch',mark(28,19,8,'(uint32_t)c->v[3]'))
            inject('0x7000063118ull; rt_dispatch',mark(28,19,8,'(uint32_t)c->v[3]'))
        if reference:
            inject('L_7000062aa8:;',mark(25,19,8,9,'(uint32_t)c->v[0]'),True)
        inject('0x7000062c20ull; rt_dispatch',mark(19,19,8,'(uint32_t)c->v[3]'))
        inject('0x7000062c20ull; rt_dispatch',mark(20,19,0),True)
        inject('0x70000621fcull; rt_dispatch',mark(21,19,8))
    elif off==0x6b480:
        inject('0x700006b768ull; f_',mark(22,19,0,2,3))
    elif off==0xa8420:
        inject('0x1e2ull; ST16',mark(23,0,30),True)
    else: raise ValueError(hex(off))
    return '\n'.join(lines)+'\n'

def transform_unit(unit, s):
    """Check all sites before publishing one complete unit to the compiler."""
    for off,(n,sha) in pins.items():
        if n!=unit:continue
        start=s.index(f'void f_70{off:08x}(Cpu *c) {{')
        end=s.index('\n}',start)+3
        body=s[start:end]
        if hashlib.sha256(body.encode()).hexdigest()!=sha:raise ValueError(hex(off))
        s=s[:start]+observe(off,body)+s[end:]
    if 'dkcr_direct4z_' in s or 'dkcr6k_' in s:raise ValueError('mixed active and observation code')
    raw=('#include "cpu.h"\nextern void dkcr6l_mark(const Cpu *,unsigned,uint64_t,uint64_t,uint64_t,uint64_t);\n'+s).encode()
    if full6m and unit in (1413,1460,1461):
        raw=(b'#include "audio_surround/reference6l.h"\n'+raw)
    return raw

if __name__=='__main__':
    root=Path('generated/main')
    if (root/'main_build_id.txt').read_text().strip()!=BUILD: raise ValueError('wrong game')
    out=Path(sys.argv[1])
    out.mkdir(exist_ok=True,parents=True)
    for unit in sorted(set(n for n,_ in pins.values())):
        f=root/f'main_{unit:03d}.c'
        s=f.read_text()
        raw=transform_unit(unit, s)
        target=out/f.name
        if not target.exists() or target.read_bytes()!=raw:target.write_bytes(raw)
        print(f.name,hashlib.sha256(raw).hexdigest())
