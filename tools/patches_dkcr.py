"""Per-instruction replacements for Donkey Kong Country Returns HD, applied by gen.py (guest address -> function(gen,
addr) returning C code), like tools/patches.py is for Link's Awakening.

Wide screens: a Unity camera keeps its aspect in one field (Camera+0x4e0 in 1.1.0, +0x4f0 in 1.0.0; the get_aspect
icall reads it there). It is written in five places: ResetAspect (the screen's or the target's shape), three camera
updates that take it from the target, and set_aspect. Each write goes through rt_dkcr_aspect()
(runtime/nvn/output_scale.c), which widens a 16:9 aspect by the picture's shape when it fills a wider window (Aspect
ratio: Unlocked; the 16:9 render targets are allocated that much wider). Any other aspect (a camera drawing into a
texture of its own shape) stays as it is. The game's HUD is drawn in its own 16:9 box, so it stays in the middle.

Cheats: dk3ds.Main.Update (the game's own once-a-frame MonoBehaviour, on its main thread) starts with a hook, where the
runtime applies the Cheats tab's switches to the game's state (runtime/hle/cheats.c) between two of its frames.
"""
import struct
from game_addresses import ADDRESS as A

CAMERA_ASPECT_SITES = [A.CAMERA_ASPECT_SITES_0, A.CAMERA_ASPECT_SITES_1, A.CAMERA_ASPECT_SITES_2,
                       A.CAMERA_ASPECT_SITES_3, A.CAMERA_ASPECT_SITES_4]


def _camera_aspect(gen, a):
    w, b, h = struct.unpack_from('<3I', gen.nso.image, a - gen.base)
    assert (w & 0xffc00000) == 0xbd000000, hex(w)  # str sT, [xN, #off]
    t, n, off = w & 31, (w >> 5) & 31, ((w >> 10) & 0xfff) * 4
    # (the camera's flags, written right after the aspect: strb [xN, #off+0x32], strh [xN, #off+0x20])
    assert (b & 0xffffffe0) == 0x39000000 | ((off + 0x32) << 10) | (n << 5), hex(b)
    assert (h & 0xffffffe0) == 0x79000000 | (((off + 0x20) // 2) << 10) | (n << 5), hex(h)
    return (f'{{ extern float rt_dkcr_aspect(float); uint32_t u = (uint32_t)VS32({t}); float f; memcpy(&f, &u, 4); '
            f'f = rt_dkcr_aspect(f); memcpy(&u, &f, 4); c->v[{t}] = u; ST32(c->x[{n}] + {off:#x}ull, u); }}'
            f'  /* {a:#x}: str s{t}, [x{n}, #{off:#x}] (camera aspect) */')


PATCHES = {a: _camera_aspect for a in CAMERA_ASPECT_SITES}
HOOKS = {
    A.MAIN_UPDATE_SITE: (0xfc1a0fe8, (), 'str d8, [sp, #-0x60]!: dk3ds.Main.Update, the cheats once a frame'),
}
