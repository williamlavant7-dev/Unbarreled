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
    return (f'{{ extern float rt_dkcr_aspect(float); uint32_t u = (uint32_t)c->v[{t}]; float f; memcpy(&f, &u, 4); '
            f'f = rt_dkcr_aspect(f); memcpy(&u, &f, 4); c->v[{t}] = u; ST32(c->x[{n}] + {off:#x}ull, u); }}'
            f'  /* {a:#x}: str s{t}, [x{n}, #{off:#x}] (camera aspect) */')


# The game also builds projections of its own with a fixed 16:9 aspect (Matrix4x4.Perspective, mov + movk): the
# models (DK, the enemies), their blob shadows, particle emitters and projected materials are drawn with them. With a
# widened camera they would land up to twice as far from the middle as the world they stand on (DK standing in the
# air beside a block, #33), so they get the camera's aspect too.
PROJECTION_ASPECT_SITES = [s for s in (getattr(A, f'PROJECTION_ASPECT_SITES_{i}') for i in range(5)) if s]


def _projection_aspect(gen, a):
    lo, hi = struct.unpack_from('<2I', gen.nso.image, a - gen.base)
    r = lo & 31
    # mov wR, #0x8e39; movk wR, #0x3fe3, lsl #16: 16:9
    assert lo == 0x5291c720 | r and hi == 0x72a7fc60 | r, (hex(lo), hex(hi))
    return (f'{{ extern float rt_dkcr_aspect(float); float f = rt_dkcr_aspect(16.0f / 9.0f); uint32_t u; '
            f'memcpy(&u, &f, 4); c->x[{r}] = u; }}  /* {a:#x}: mov w{r}, #0x3fe38e39 (16:9, a projection\'s aspect) */')


def _projection_aspect_hi(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert (w & 0xffffffe0) == 0x72a7fc60, hex(w)
    return f'/* {a:#x}: movk w{w & 31}, #0x3fe3, lsl #16 (the aspect: loaded whole by the mov before) */'


# mrSphereTester measures how far something is outside the picture, with a fixed 16:9: an enemy appears (Creature.
# UpdateDespawn) when it comes near that edge, which on a wider picture is in plain sight. Its horizontal half angle
# (sinf of it is worked out from s8 further on) and that angle's tangent get the picture's width; the vertical ones stay.
SPHERE_TESTER_SITES = [A.SPHERE_TESTER_SITES_0, A.SPHERE_TESTER_SITES_1, A.SPHERE_TESTER_SITES_2, A.SPHERE_TESTER_SITES_3]


def _sphere_tester(gen, a):
    w = struct.unpack_from('<9I', gen.nso.image, a - gen.base - 16)
    n = (w[4] >> 5) & 31
    # mov w8, #0x3fe38e39 (two words); fmov s1, w8; fdiv s1, s0, s1; stp s0, s1, [xN, #0x10]; fmov s0, s1
    assert w[:4] == (0x5291c728, 0x72a7fc68, 0x1e270101, 0x1e211801) and w[4] == 0x2d020400 | (n << 5) \
        and w[5] == 0x1e204020, [hex(x) for x in w]
    return (f'{{ extern float rt_dkcr_aspect(float); float k = rt_dkcr_aspect(16.0f / 9.0f) / (16.0f / 9.0f), t, v; '
            f'uint32_t u = (uint32_t)c->v[0]; memcpy(&t, &u, 4); '
            f'if (k > 1.001f) {{ t *= k; v = __builtin_atanf(t); memcpy(&u, &v, 4); c->v[8] = u; memcpy(&u, &t, 4); }} '
            f'ST32(c->x[{n}] + 0x10ull, u); ST32(c->x[{n}] + 0x14ull, (uint32_t)c->v[1]); }}'
            f'  /* {a:#x}: stp s0, s1, [x{n}, #0x10] (the picture\'s width) */')


PATCHES = {a: _camera_aspect for a in CAMERA_ASPECT_SITES}
PATCHES.update((a, _sphere_tester) for a in SPHERE_TESTER_SITES)
for _a in PROJECTION_ASPECT_SITES:
    PATCHES[_a] = _projection_aspect
    PATCHES[_a + 4] = _projection_aspect_hi
HOOKS = {
    A.MAIN_UPDATE_SITE: (0xfc1a0fe8, (), 'str d8, [sp, #-0x60]!: dk3ds.Main.Update, the cheats once a frame'),
    A.CAMERA_PROJECTION_SITE: ((0xfc1b0fec, 0xd10143ff), (), 'str d12, [sp, #-0x50]! (1.1.0), sub sp, sp, #0x50 '
                               '(1.0.0): Camera::GetProjectionMatrix, the aspect after the picture changes shape'),
    A.FMOD_IMA_DECODE_SITE: (0x34001342, (), 'cbz w2, <return 0>: FMOD\'s IMA ADPCM block decoder, replaced by '
                             'runtime/hle/hooks.c'),
    A.START_SOUND_SITE: (0xaa0003f3, (), 'mov x19, x0: CGraphicalTransition.PlaySoundOverEverything has started the '
                         'sound a level starts with (x0, w1 its handle)'),
    A.SOUND_RELEASE_SITE: ((0x97fff8ca, 0x97fff853), (), 'bl AudioEffectInstance.ReleaseSoundEffect (1.1.0, 1.0.0): '
                           'AudioManager.ISOM_DestroyBeforeFactories, each sound still playing as a scene is unloaded'),
    A.ROOT_MOTION_SITE: (0xf9401e88, (), 'ldr x8, [x20, #0x38]: RootMotionState.Update after UpdateRootMotion, its '
                         'rotation step made a unit quaternion (runtime/hle/hooks.c)'),
    A.BARREL_GRAB_SITE: ((0x97fffafa, 0x97fffb0a), (), 'bl BarrelCannon.GrabPlayer (1.1.0, 1.0.0): '
                         'BarrelCannon.CheckForPlayerGrab, skipped for Rambi carrying DK (runtime/hle/cheats.c)'),
    A.TIE_WIPE_START_SITE: ((0xd001fd76, 0x900171f6), (), 'adrp x22 (1.1.0, 1.0.0): UnityCDKTieWipeAdapter.StartAnimation after '
                            'Play, the wipe\'s first frame drawn at its start (runtime/hle/hooks.c)'),
    A.CREATURE_APPEAR_SITE: ((0xb00232b7, 0xb001a5d7), (), 'adrp x23 (1.1.0, 1.0.0): Creature.UpdateDespawn, one that '
                             'is not there yet, on a wide picture (runtime/hle/wide_picture.c)'),
    A.TIE_WIPE_PLACE_SITE: ((0xaa1f03e1, 0xf9400ec8), (), 'mov x1, xzr (1.1.0), ldr x8, [x22, #0x18] (1.0.0): '
                            'UnityCDKTieWipeAdapter.UpdateTransition, the tie\'s place on a wide picture '
                            '(runtime/hle/hooks.c)'),
}


# Sound: FMOD's stream thread wakes every 10 ms. When a level starts loading, the game's main thread stops every
# playing sound and waits (Sleep 2 ms at a time) until that thread has released each streamed one, one wake each:
# a freeze of up to 140 ms in the fade on Windows, whose sleeps overshoot. Waking every 1 ms takes it to 40-60 ms.
# Each wake runs every open stream's update, as before, only sooner.
def _fmod_stream_period(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x52800148, hex(w)  # mov w8, #10 (ms; passed on the stack to the thread create)
    return f'c->x[8] = 1;  /* {a:#x}: mov w8, #10 -> #1 (FMOD stream thread: wakes every 1 ms) */'


# Frame rate (Video tab, runtime/hle/vi.c rt_frame_hz): the game draws a frame per vsync. In menus and levels
# (dk3ds.Main.sVariableFPS off) it moves its world a fixed step a frame; on the world map it takes Unity's
# Time.deltaTime (real time) instead. The fixed step is a constant, loaded with mov wN, #lo; movk wN, #hi, lsl #16:
# 1/60 s (the places a 1.0.0 community 120 fps patch changes), 1/30 s in the game's 30 Hz mode, 1.7/60 s in 1.1.0's
# Turbo mode, and a cable's default impulse time of one frame (0.0167 s). Each is loaded scaled to the rate, so the
# world keeps its speed at 120 (1.1.0 divides by 60.0 in one place instead: FRAME_HZ_SITE). Engine code loads the same
# 1/60 for other things (Unity's VFX fixed step, mesh volume integrals): those stay. The game keeps what it loaded
# (Globals.DELTA_T, objects' Init), so the rate stays the one the game booted with.
FRAME_STEP_SITES = [s for s in (getattr(A, f'FRAME_STEP_SITES_{i}') for i in range(27)) if s]
FRAME_HZ_SITE = A.FRAME_HZ_SITE
FRAME_STEPS = {0x3c888889: '1/60', 0x3d088889: '1/30', 0x3ce81b50: '1.7/60', 0x3c88ce70: '0.0167'}


def _frame_step(gen, a):
    lo, hi = struct.unpack_from('<2I', gen.nso.image, a - gen.base)
    r = lo & 31
    v = (((hi >> 5) & 0xffff) << 16) | ((lo >> 5) & 0xffff)
    assert (lo & 0xffe00000) == 0x52800000 and (hi & 0xffe00000) == 0x72a00000 and (hi & 31) == r and v in FRAME_STEPS, \
        (hex(lo), hex(hi))  # mov wR, #lo; movk wR, #hi, lsl #16: a frame step
    step = struct.unpack('<f', struct.pack('<I', v))[0]
    return (f'{{ extern int rt_frame_hz(void); float f = {step!r}f * 60.0f / (float)rt_frame_hz(); uint32_t u; '
            f'memcpy(&u, &f, 4); c->x[{r}] = u; }}  /* {a:#x}: mov w{r}, #{v:#x} (a frame step, {FRAME_STEPS[v]} s) */')


def _frame_step_hi(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert (w & 0xffe00000) == 0x72a00000 and any((w >> 5) & 0xffff == v >> 16 for v in FRAME_STEPS), hex(w)
    return f'/* {a:#x}: movk w{w & 31}, #{(w >> 5) & 0xffff:#x}, lsl #16 (the frame step: loaded whole by the mov before) */'


def _frame_hz(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert (w & 0xffffffe0) == 0x52a84e00, hex(w)  # mov wR, #0x42700000 (60.0)
    r = w & 31
    return (f'{{ extern int rt_frame_hz(void); float f = (float)rt_frame_hz(); uint32_t u; memcpy(&u, &f, 4); '
            f'c->x[{r}] = u; }}  /* {a:#x}: mov w{r}, #0x42700000 (60.0: frames a second) */')


for _a in FRAME_STEP_SITES:
    PATCHES[_a] = _frame_step
    PATCHES[_a + 4] = _frame_step_hi
if FRAME_HZ_SITE:
    PATCHES[FRAME_HZ_SITE] = _frame_hz
PATCHES[A.FMOD_STREAM_PERIOD_SITE] = _fmod_stream_period


# Three places that count in the game's 60 Hz frames, not in its frame step, made to keep that pace at 120. All three
# showed in 9-7's pistons, which fling Donkey Kong up as they rise: at 120 the first fling went too high, each one
# after it lower, and then none.
#
# A force-field trigger (dk3ds.Trigger.UpdateInhabitant) with effect flag 8 pushes by the force times its scalar / 150
# each frame, with no frame step in it: twice the push a second at 120. With a top speed, it first works out the force
# that reaches that speed in one frame step (Globals.DELTA_T). The function now steps as at 60: its frame step is
# DELTA_T * rate / 60 (1/60 s) and the divisor 150 * rate / 60. A flag 8 push is then halved at 120, the top speed is
# caught up with at the 60 Hz pace, and a push of force times the frame step (flag 8 off) is the same as before. At
# 60 both are the game's own values.
def _trigger_force_dt(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0xbd43f50f, hex(w)  # ldr s15, [x8, #0x3f4]: Globals.DELTA_T
    return ('{ extern int rt_frame_hz(void); uint32_t u = LD32(c->x[8] + 0x3f4); float f; memcpy(&f, &u, 4); '
            'f *= (float)rt_frame_hz() / 60.0f; memcpy(&u, &f, 4); c->v[15] = u; }'
            f'  /* {a:#x}: ldr s15, [x8, #0x3f4] (the frame step, as a 60 Hz frame) */')


def _trigger_force_div(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x52a862c8, hex(w)  # mov w8, #0x43160000: 150.0
    return ('{ extern int rt_frame_hz(void); float f = 150.0f * (float)rt_frame_hz() / 60.0f; uint32_t u; '
            f'memcpy(&u, &f, 4); c->x[8] = u; }}  /* {a:#x}: mov w8, #0x43160000 (150.0, a push a 60 Hz frame) */')


# A looping SequenceTimer with snap_to_60 wraps on the first frame its time reaches its end, then starts again at that
# frame count's parity (round(time / frame step) & 1 frame steps). Levels put the end half a 60 Hz frame early
# (2.99167 s for a 3 s loop), so at 60 it wraps on frame 180 and starts at 0. At 120 it wraps on frame 359 and starts
# a frame in: 358 frames a loop. 9-7's piston timers switch on the push over each piston; against the piston's own 360
# they came 1/60 s earlier each time, until the push ended before the piston stopped. At 120 the wrap now waits for the
# 60 Hz frame and starts at that frame's parity, as at 60. For the frame in between the timer runs on unwrapped, held
# just short of its end, so an event at the very end still fires once, on the wrap (from the old time on, as at 60).
def _sequence_wrap(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x52800029, hex(w)  # mov w9, #1: the timer wrapped (s8 its new time, [x19 + 0x28] the time reached)
    return ('{ extern int rt_frame_hz(void); int hz = rt_frame_hz(); c->x[9] = 1; '
            'if (hz != 60 && LD8(c->x[19] + 0x40)) { uint32_t u = LD32(c->x[19] + 0x28), m = LD32(c->x[19] + 0x20); '
            'float t, s; memcpy(&t, &u, 4); long n = (long)(t * (float)hz + 0.5f), k = hz / 60; '
            'if (n % k) { c->v[8] = m && !(m >> 31) ? m - 1 : u; c->x[9] = 0; } '
            'else { s = (float)((n / k) & 1) / 60.0f; memcpy(&u, &s, 4); c->v[8] = u; } } }'
            f'  /* {a:#x}: mov w9, #1 (a looping SequenceTimer wrapped: on a 60 Hz frame at any rate) */')


# A platform counts as fast when it moves more than 0.25 (and less than 5) a frame: then a player it runs into is
# pushed along with it instead of landing on it. A piston rising at 30 a second moves 0.5 a 60 Hz frame but only 0.25
# a 120 Hz one, so at 120 Donkey Kong landed on it again each time it pushed him up. The limits are now that far in a
# 60 Hz frame (0.25 * 60 / rate).
def _fast_platform_limit(value, word):
    def patch(gen, a):
        w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
        assert w == word, hex(w)  # fmov s0, #value
        return (f'{{ extern int rt_frame_hz(void); float f = {value}f * 60.0f / (float)rt_frame_hz(); uint32_t u; '
                f'memcpy(&u, &f, 4); c->v[0] = u; }}  /* {a:#x}: fmov s0, #{value} (a 60 Hz frame\'s move) */')
    return patch


PATCHES[A.FAST_PLATFORM_MIN_SITE] = _fast_platform_limit('0.25', 0x1e2a1000)
PATCHES[A.FAST_PLATFORM_MAX_SITE] = _fast_platform_limit('5.0', 0x1e229000)
PATCHES[A.TRIGGER_FORCE_DT_SITE] = _trigger_force_dt
PATCHES[A.TRIGGER_FORCE_DIV_SITE] = _trigger_force_div
PATCHES[A.SEQUENCE_WRAP_SITE] = _sequence_wrap


# An animation made of parts (an AnimNodeSequence) starts each part where the sequence's own clock is in it: frames into
# the part times the fraction of it already played. Adding up 120 Hz frame steps leaves that fraction a rounding error
# past 0 (4.7e-8) when a part starts, where the 60 Hz steps land on 0. The part's clock then starts just past its
# first frame, and an animation event on that frame counts as already passed and never fires. In 9-7 that was the
# fire robot's "flame on" event: at 120 its fire showed but its hitbox stayed off, so the fire didn't hurt. A start
# less than a thousandth of a frame into the part is that error: the part starts on its first frame. (At 60, as the
# game had it.)
def _anim_interval_start(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x1e220821, hex(w)  # fmul s1, s1, s2
    return ('{ extern int rt_frame_hz(void); uint32_t u = (uint32_t)c->v[1], k = (uint32_t)c->v[2]; float f, s; '
            'memcpy(&f, &u, 4); memcpy(&s, &k, 4); f *= s; '
            'if (rt_frame_hz() != 60 && f > 0.0f && f < 1e-3f) f = 0.0f; '
            'memcpy(&u, &f, 4); c->v[1] = u; }'
            f'  /* {a:#x}: fmul s1, s1, s2 (frames into the part a sequence starts it at) */')


PATCHES[A.ANIM_INTERVAL_START_SITE] = _anim_interval_start


# A player's physics step (dk3ds.PhysicsHelper.Update) first moves by the speed times the frame step, then adds
# gravity and forces to the speed. That puts the path a bit higher the longer the step: after t seconds of a pull a it
# is a * t * step / 2 above the true arc. The game's jumps and barrel shots are set for the 60 Hz step, so at 120 every
# arc came out a * t / 240 lower: 0.24 a second under gravity. 3-1's barrel from the far background shoots Donkey Kong
# at a barrel in front for about 1.2 s; at 120 he passed it that much lower, missed it and fell (issue #69). Each move
# now uses the speed less the frame's pull times half the difference between a 60 Hz step and this one, which puts
# the path on the 60 Hz one at any rate. At 60 the move is the game's own.
#
# The z move's word tells the version: 1.1.0 added impulses to the helper (m_force at 0x38, this in x19, the move
# to s2), 1.0.0 has none (m_force at 0x20, this in x20, the move to s1). s8 holds the gravity in both.
PHYS_LAYOUTS = {0x1e210842: (19, 0x38, 2), 0x1e210841: (20, 0x20, 1)}  # fmul s2, s2, s1 / fmul s1, s2, s1
PHYS_SLACK = ('extern int rt_frame_hz(void); float k = dt * ((float)rt_frame_hz() / 60.0f - 1.0f) * 0.5f; ')


def _phys_layout(gen):
    w = struct.unpack_from('<I', gen.nso.image, A.PHYS_MOVE_Z_SITE - gen.base)[0]
    assert w in PHYS_LAYOUTS, hex(w)
    return PHYS_LAYOUTS[w]


def _phys_move_xy(gen, a):
    w = struct.unpack_from('<I', gen.nso.image, a - gen.base)[0]
    assert w == 0x0f819000, hex(w)  # fmul v0.2s, v0.2s, v1.s[0]: x and y speed times the frame step (s8 gravity)
    this, force, _ = _phys_layout(gen)
    return ('{ uint32_t u = (uint32_t)c->v[1], ux = (uint32_t)c->v[0], uy = (uint32_t)(c->v[0] >> 32), '
            f'ug = (uint32_t)c->v[8], fx = LD32(c->x[{this}] + {force:#x}), fy = LD32(c->x[{this}] + {force + 4:#x}); '
            'float dt, x, y, g, ax, ay; memcpy(&dt, &u, 4); memcpy(&x, &ux, 4); memcpy(&y, &uy, 4); '
            'memcpy(&g, &ug, 4); memcpy(&ax, &fx, 4); memcpy(&ay, &fy, 4); ' + PHYS_SLACK +
            'if (k != 0.0f) x -= ax * k, y -= (g + ay) * k; x *= dt; y *= dt; memcpy(&ux, &x, 4); memcpy(&uy, &y, 4); '
            'c->v[0] = (__uint128_t)(((uint64_t)uy << 32) | ux); }'
            f'  /* {a:#x}: fmul v0.2s, v0.2s, v1.s[0] (the x and y move, as with a 60 Hz step) */')


def _phys_move_z(gen, a):
    this, force, dst = _phys_layout(gen)  # (asserts this site's word)
    return ('{ uint32_t u = (uint32_t)c->v[1], uz = (uint32_t)c->v[2], '
            f'fz = LD32(c->x[{this}] + {force + 8:#x}); float dt, z, az; '
            'memcpy(&dt, &u, 4); memcpy(&z, &uz, 4); memcpy(&az, &fz, 4); ' + PHYS_SLACK +
            f'if (k != 0.0f) z -= az * k; z *= dt; memcpy(&uz, &z, 4); c->v[{dst}] = uz; }}'
            f'  /* {a:#x}: {"fmul s2, s2, s1" if dst == 2 else "fmul s1, s2, s1"} (the z move, as with a 60 Hz step) */')


PATCHES[A.PHYS_MOVE_XY_SITE] = _phys_move_xy
PATCHES[A.PHYS_MOVE_Z_SITE] = _phys_move_z
