#!/usr/bin/env python3
"""The generator finds jump tables (gen.py jump_table) on made-up code, without game data: a vector store between the
bounds check and its branch, other work between the table and its br, the fallback's register check.
Needs the generator's packages (capstone, unicorn, lz4): build/gen-venv/bin/python tools/test_jump_table.py"""
import os
import struct
import sys
from collections import Counter
from types import SimpleNamespace

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen

BASE = 0x7000000000
NOP, RET, STP_Q = 0xD503201F, 0xD65F03C0, 0xAD0083E0  # stp q0, q0, [sp, #0x10]
FMOV_S10, FCMP = 0x1E20402A, 0x1E202008               # fmov s10, s1 ; fcmp s0, #0.0


def adr(rd, frm, to):
    d = to - frm
    return 0x10000000 | (d & 3) << 29 | ((d >> 2) & 0x7FFFF) << 5 | rd


def module(between, work, simd):
    """cmp w0, #3 ; <between> ; b.hi out ; adr x9, table ; adr x10, cases ; ldrb ; add ; <work> ; br x10 ; cases ; out"""
    n = 1 + len(between)
    br = n + 5 + len(work)
    cases, out, table = br + 1, br + 5, br + 6
    w = [0x71000C1F, *between, 0x54000008 | (out - n) << 5, adr(9, 4 * (n + 1), 4 * table),
         adr(10, 4 * (n + 2), 4 * cases), 0x3860692B, 0x8B0B094A, *work, 0xD61F0140] + [RET] * 5
    image = struct.pack(f'<{len(w)}I', *w) + bytes([3, 0, 2, 1])
    m = gen.Module.__new__(gen.Module)
    m.nso = SimpleNamespace(image=image.ljust(0x1000, b'\0'))
    m.base = m.lo = BASE
    m.hi = BASE + 4 * len(w)
    m.words, m.cache, m.shared, m.stats, m.mu = w, [None] * len(w), {}, Counter(), None
    m.lifter = gen.Lifter(BASE, simd)
    return m, BASE + 4 * br, [BASE + 4 * (cases + i) for i in range(4)], BASE + 4 * (n + 2)


for simd in ('asm', 'c'):
    for name, between, work in (('plain', [], []), ('vector store', [STP_Q], []), ('far br', [], [NOP] * 40),
                                ('both', [STP_Q], [NOP] * 40 + [FMOV_S10])):
        m, br, want, base_adr = module(between, work, simd)
        got = m.jump_table(br, m.lo, m.hi)
        assert got == want, (simd, name, got, want)
        assert m.feeds_br(base_adr, 10), (simd, name, 'the table base would be a function of its own')
        assert m.computed_target(br, m.lo), (simd, name, 'no fallback')
    m, br, _, _ = module([FCMP], [], simd)  # (the branch follows the float compare: 3 isn't the table's bound)
    assert m.jump_table(br, m.lo, m.hi) is None, simd
print('jump tables: vector store, far br, fallback register, float compare - passed')
