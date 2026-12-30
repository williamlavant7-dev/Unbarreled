"""Generate C for a whole NSO module.

Usage: gen.py <name> <nso> <base> <outdir> [--hle hle_symbols.txt] [--simd asm|c] [--dyn-base] [--new-chunk-bounds]

--simd: FP/SIMD/CRC32 as AArch64 inline asm (default on arm64 hosts) or portable C (default elsewhere).
--new-chunk-bounds: cut the files by size and save those cuts to tools/chunk_bounds.py (every file compiles once).
"""
import argparse
import array
import bisect
import os
import platform
import re
import struct
import sys
import time
from collections import Counter

import unicorn as uc
from unicorn import arm64_const as A

from analyze import eh_frame_functions, landing_pads
import chunk_bounds
import lifter
from lifter import CANON, Insn, Lifter, Unsupported, bits, emit_asm_batch, gaddr, hx, sext
from nso import Nso, R_AARCH64_RELATIVE

SCRATCH_MEM = 0x7300000000


def sext26(w):
    v = w & 0x03FFFFFF
    return v - 0x04000000 if v & 0x02000000 else v


def fname(a):
    return f'f_{a:x}'


def sanitize(sym):
    return 'hle_' + re.sub(r'[^A-Za-z0-9_]', '_', sym)


class Module:
    def __init__(self, name, path, base, simd='asm'):
        self.name = name
        self.nso = Nso(path)
        self.base = base
        n = self.nso
        self.lo = base + n.text[0]
        self.hi = base + n.text[0] + n.text[1]
        # The scan lifts every instruction and keeps it for the C: 22 million in 1.1.0's main. As a tuple of ints, a
        # dict by address and an Insn each, that peaked at 8 GB, beside the compilers on a 16 GB PC (issue #4); now a
        # packed array, a list by word and one Insn for each distinct plain instruction (never changed once lifted).
        self.words = array.array('I', bytes(n.image[n.text[0]:n.text[0] + n.text[1]]))
        assert self.words.itemsize == 4
        if sys.byteorder != 'little':
            self.words.byteswap()
        self.lifter = Lifter(base, simd)
        self.cache = [None] * len(self.words)
        self.shared = {}  # C code -> the one Insn of the plain 'op's with that code
        self.stats = Counter()
        self.mu = None

    def in_text(self, a):
        return self.lo <= a < self.hi and a % 4 == 0

    def word(self, a):
        return self.words[(a - self.lo) // 4]

    def lift(self, a):
        i = (a - self.lo) // 4
        ins = self.cache[i]
        if ins is None:
            try:
                ins = self.lifter.lift(self.words[i], a)
            except Unsupported as e:
                self.stats['unsupported'] += 1
                ins = Insn('trap', f'rt_udf(c, {gaddr(a)}); /* {e} */')
            if ins.kind == 'op' and ins.target is None and ins.cond is None and ins.asm is None:
                ins = self.shared.setdefault(ins.code, ins)
            self.cache[i] = ins
        return ins

    def boundaries(self):
        n, b = self.nso, self.base
        starts = set()
        for a in eh_frame_functions(n):
            starts.add(b + a)
        for name, info, shndx, value, size in n.syms:
            if shndx and (info & 0xF) == 2:
                starts.add(b + value)
        for off, typ, sym, add in n.relocs:
            if typ == R_AARCH64_RELATIVE:
                starts.add(b + add)
        starts = sorted(a for a in starts if self.in_text(a))
        return starts

    # ------------------------------------------------------------ jump tables

    def emu(self):
        if self.mu is None:
            mu = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
            n = self.nso
            mu.mem_map(self.base, len(n.image))
            mu.mem_write(self.base, bytes(n.image))
            mu.mem_map(SCRATCH_MEM, 0x100000)
            mu.reg_write(A.UC_ARM64_REG_CPACR_EL1, 0x300000)
            self.mu = mu
        return self.mu

    def jump_table(self, br_pc, entry, end):
        """Resolve `br xN` targets from a bounds-checked jump table, or None."""
        r = self._jump_table_fallthrough(br_pc, entry, end)
        if r is None:
            r = self._jump_table_taken(br_pc, entry, end)
        if r is None:
            r = self._jump_table_masked(br_pc, entry, end)
        return r

    def _jump_table_masked(self, br_pc, entry, end):
        """Form: and idx, x, #(2^k - 1) ; <address math> ; br - no bounds check, the mask is the bound (DKCR's
        newer compiler: an unrolled hash tail, `and x12, x2, #0xf` picking one of 16 entries)."""
        s = br_pc
        while s - 4 >= entry and br_pc - (s - 4) <= 4 * 16 and self.lift(s - 4).kind in ('op', 'asm'):
            s -= 4
        for a in range(br_pc - 4, s - 4, -4):
            w = self.word(a)
            if (w & 0x7F800000) != 0x12000000 or bits(w, 16, 6):  # AND (imm), immr = 0: a low mask
                continue
            sf, n, imms = bits(w, 31, 1), bits(w, 22, 1), bits(w, 10, 6)
            if n != sf or (not sf and imms >= 31) or imms >= 12:  # (up to 4096 entries)
                continue
            return self._emulate_table(br_pc, entry, end, s, w & 31, 1 << (imms + 1), a + 4)
        return None

    def _index_regs(self, start, at, idx):
        """The index register plus registers holding the same value in start..at: sources it was
        copied/masked from, and copies of those (the table lookup sometimes recomputes the index
        from another copy after the bounds check)."""
        def copy_src(w):
            if (w & 0x7F800000) == 0x12000000:  # AND (imm)
                return bits(w, 5, 5)
            if (w & 0x7FE0FFE0) == 0x2A0003E0:  # MOV (ORR with zr)
                return bits(w, 16, 5)
            if (w & 0x7F800000) in (0x53000000, 0x13000000):  # UBFM/SBFM (uxtb, uxth, sxtw...)
                return bits(w, 5, 5)
            return None
        regs = {idx}
        changed = True
        while changed:
            changed = False
            for a in range(start, at, 4):
                w = self.word(a)
                rd, src = w & 31, copy_src(w)
                if src is None or src >= 31 or rd >= 31:
                    continue
                for x, y in ((rd, src), (src, rd)):
                    if x in regs and y not in regs:
                        regs.add(y)
                        changed = True
        return sorted(regs)

    def _set_index(self, mu, regs, i):
        for r in regs:
            mu.reg_write(A.UC_ARM64_REG_X0 + r if r < 29 else A.UC_ARM64_REG_X29, i)

    def _emulate_table(self, br_pc, entry, end, start, idx, count, set_at):
        """Run start..br for each index value (set at address set_at), collect targets."""
        mu = self.emu()
        rn = bits(self.word(br_pc), 5, 5)

        def step_to(frm, to):
            pc = frm
            for _ in range(64):
                if pc == to:
                    return True
                mu.emu_start(pc, 0, count=1)
                pc = mu.reg_read(A.UC_ARM64_REG_PC)
            return False

        targets = []
        try:
            for i in range(count):
                for r in range(29):
                    mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                mu.reg_write(A.UC_ARM64_REG_SP, SCRATCH_MEM + 0x80000)
                a2 = entry
                while a2 < start:
                    w2 = self.word(a2)
                    if (w2 & 0x1F000000) == 0x10000000 or (w2 & 0xFF800000) == 0x91000000:
                        mu.emu_start(a2, 0, count=1)
                    a2 += 4
                if set_at != start and not step_to(start, set_at):
                    return None
                self._set_index(mu, [idx], i)
                if not step_to(set_at, br_pc):
                    return None
                t = mu.reg_read(A.UC_ARM64_REG_X0 + rn if rn < 29 else
                                (A.UC_ARM64_REG_X29 if rn == 29 else A.UC_ARM64_REG_X30))
                if not (entry <= t < end) or t % 4:
                    return None
                targets.append(t)
        except uc.UcError:
            return None
        return sorted(set(targets))

    def _jump_table_taken(self, br_pc, entry, end):
        """Form: cmp idx, #N ; b.ls/b.lo table ... table: <address math> ; br"""
        # start of the block holding the br
        s = br_pc
        while s - 4 >= entry and br_pc - (s - 4) <= 4 * 12 and self.lift(s - 4).kind in ('op', 'asm'):
            s -= 4
        for g in range(entry, end, 4):
            w = self.word(g)
            if (w & 0xFF000010) != 0x54000000 or bits(w, 0, 4) not in (9, 3):
                continue
            t = g + sext(bits(w, 5, 19), 19) * 4
            if t != s:
                continue
            cw = self.word(g - 4) if g - 4 >= entry else 0
            if (cw & 0x7F80001F) != 0x7100001F or bits(cw, 22, 1):
                continue
            limit = bits(cw, 10, 12)
            count = limit + 1 if bits(w, 0, 4) == 9 else limit
            if count <= 0 or count > 4096:
                continue
            return self._emulate_table(br_pc, entry, end, s, bits(cw, 5, 5), count, s)
        return None

    def _jump_table_fallthrough(self, br_pc, entry, end):
        rn = bits(self.word(br_pc), 5, 5)
        # find the guarding b.hi / b.hs and its cmp, scanning backwards
        a = br_pc - 4
        guard = cmp = None
        while a >= entry and br_pc - a <= 4 * 16:
            w = self.word(a)
            if (w & 0xFF000010) == 0x54000000 and bits(w, 0, 4) in (8, 2):
                guard = a
                break
            if self.lift(a).kind in ('b', 'bl', 'blr', 'br', 'ret', 'trap'):
                return None
            a -= 4
        if guard is None:
            return None
        a = guard - 4
        while a >= entry and guard - a <= 4 * 8:
            w = self.word(a)
            # SUBS (imm) with Rd = zr, i.e. CMP #imm
            if (w & 0x7F80001F) == 0x7100001F:
                cmp = a
                break
            if self.lift(a).kind != 'op':
                return None
            a -= 4
        if cmp is None:
            return None
        w = self.word(cmp)
        if bits(w, 22, 1):
            return None
        limit = bits(w, 10, 12)
        count = limit + 1 if bits(self.word(guard), 0, 4) == 8 else limit
        if count <= 0 or count > 4096:
            return None
        idx = bits(w, 5, 5)
        # window start: back from cmp to the first control-flow instruction
        start = cmp
        while start - 4 >= entry and cmp - (start - 4) <= 4 * 12 and self.lift(start - 4).kind in ('op', 'asm'):
            start -= 4
        idx_regs = self._index_regs(start, cmp, idx)
        mu = self.emu()
        targets = []

        def step_to(frm, to):
            # single-step: Unicorn's `until` is unreliable mid translation-block
            pc = frm
            for _ in range(64):
                if pc == to:
                    return True
                mu.emu_start(pc, 0, count=1)
                pc = mu.reg_read(A.UC_ARM64_REG_PC)
            return False

        try:
            for i in range(count):
                for r in range(29):
                    mu.reg_write(A.UC_ARM64_REG_X0 + r, SCRATCH_MEM + 0x80000)
                mu.reg_write(A.UC_ARM64_REG_SP, SCRATCH_MEM + 0x80000)
                # replay address materialization (ADRP/ADR/ADD-imm) from the function entry, so table
                # bases computed before loops or branches are known
                a2 = entry
                while a2 < start:
                    w2 = self.word(a2)
                    if (w2 & 0x1F000000) == 0x10000000 or (w2 & 0xFF800000) == 0x91000000:
                        mu.emu_start(a2, 0, count=1)
                    a2 += 4
                if not step_to(start, cmp):
                    return None
                self._set_index(mu, idx_regs, i)
                if not step_to(cmp, br_pc):
                    return None
                t = mu.reg_read(A.UC_ARM64_REG_X0 + rn if rn < 29 else
                                (A.UC_ARM64_REG_X29 if rn == 29 else A.UC_ARM64_REG_X30))
                if not (entry <= t < end) or t % 4:
                    return None
                targets.append(t)
        except uc.UcError:
            return None
        return sorted(set(targets))

    # ------------------------------------------------------------ functions

    def computed_target(self, br_pc, entry):
        """True if the br register comes from address arithmetic (a table) rather than a load."""
        rn = bits(self.word(br_pc), 5, 5)
        a = br_pc - 4
        while a >= entry and br_pc - a <= 4 * 16:
            w = self.word(a)
            if self.lift(a).kind not in ('op', 'asm'):
                return False
            if (w & 31) == rn:
                if (w & 0x1F000000) == 0x0B000000:  # ADD/SUB (shifted or extended register)
                    return True
                if (w & 0x9F000000) == 0x10000000:  # ADR
                    return True
                return False
            a -= 4
        return False

    def scan(self, entry, end):
        """Collect labels and external entries referenced by a function."""
        labels, ext, tables = {entry}, set(), {}
        terminated = False
        for a in range(entry, end, 4):
            ins = self.lift(a)
            if ins.kind in ('b', 'bcond'):
                t = ins.target
                if entry <= t < end:
                    labels.add(t)
                elif self.in_text(t):
                    ext.add(t)
            elif ins.kind == 'bl':
                if self.in_text(ins.target):
                    ext.add(ins.target)
            elif ins.kind == 'br':
                jt = self.jump_table(a, entry, end)
                if jt:
                    tables[a] = jt
                    labels.update(jt)
                    self.stats['jumptables'] += 1
                elif self.computed_target(a, entry):
                    # unresolved table jump: allow jumping to any instruction of the function
                    tables[a] = 'all'
                    self.stats['br_all_labels'] += 1
                else:
                    self.stats['br_dispatch'] += 1
            terminated = ins.kind in ('b', 'br', 'ret', 'trap')
        if not terminated and end < self.hi:
            ext.add(end)
        return labels, ext, tables

    def render_single(self, ins, a, jump, refs):
        """C for one lifted instruction (no batching); used for patch variants."""
        k = ins.kind
        if k == 'asm':
            return [emit_asm_batch([ins.asm])]
        if k in ('op', 'trap'):
            return [ins.code]
        if k == 'b':
            return [jump(ins.target)]
        if k == 'bcond':
            return [f'if ({ins.cond}) {{ {jump(ins.target)} }}']
        if k == 'bl':
            t = ins.target
            if self.in_text(t):
                refs.add(t)
                return [f'c->x[30] = {gaddr(a + 4)}; {fname(t)}(c);']
            return [f'c->x[30] = {gaddr(a + 4)}; c->pc = {gaddr(t)}; rt_dispatch(c);']
        if k == 'blr':
            return [f'c->pc = {ins.target}; c->x[30] = {gaddr(a + 4)}; rt_dispatch(c);']
        if k == 'br':
            return [f'c->pc = {ins.target}; __attribute__((musttail)) return rt_dispatch(c);']
        if k == 'ret':
            return ['return;']
        raise Unsupported(k)

    def emit_function(self, entry, end, labels, tables, hle):
        # C++ exceptions (runtime/cpu.h RtEhFrame): a function's .eh_frame start registers its range in a wrapper
        # (eh_reg); every C function holding landing pads (eh_local) is entered at one with c->eh_resume set
        eh_reg = getattr(self, 'eh_frames', {}).get(entry)
        eh_local = [p for p in getattr(self, 'eh_pads_in', {}).get(entry, ()) if entry <= p < end]
        body = f'{fname(entry)}_b' if eh_reg and entry not in hle else fname(entry)
        out = [f'{"static " if body != fname(entry) else ""}void {body}(Cpu *c) {{']
        if entry in hle:
            out.append(f'    {sanitize(hle[entry])}(c);')
            out.append('}')
            return out
        out.append(f'    FN_ENTER({gaddr(entry)});')
        batch = []
        refs = set()
        if eh_reg or eh_local:
            labels = set(labels) | set(eh_local)
            cases = []
            for p in sorted(set(eh_local) | set(eh_reg[1] if eh_reg else ())):
                if entry <= p < end:
                    cases.append(f'case {case_key(p)}: c->eh_resume = 0; goto L_{p:x};')
                else:  # (the function was split: its C function holding the landing pad goes on)
                    owner = self.eh_pad_owner[p]
                    refs.add(owner)
                    cases.append(f'case {case_key(p)}: __attribute__((musttail)) return {fname(owner)}(c);')
            out.append(f'    if (__builtin_expect(c->eh_resume != 0, 0)) {{ switch ({switch_on("c->pc")}) {{ '
                       f'{" ".join(cases)} default: break; }} rt_eh_lost(c); }}')

        def flush():
            if batch:
                out.append('    ' + emit_asm_batch(batch))
                batch.clear()

        def jump(t):
            if entry <= t < end:
                return f'goto L_{t:x};'
            if not self.in_text(t):
                return f'c->pc = {gaddr(t)}; __attribute__((musttail)) return rt_dispatch(c);'
            refs.add(t)
            return f'__attribute__((musttail)) return {fname(t)}(c);'

        # Functions with jump tables also get the all-instruction fallback: a table whose emulation
        # missed some cases then still reaches the right instruction instead of aborting.
        all_labels = bool(tables)
        if all_labels:
            labels = set(range(entry, end, 4))
        rando_here = [a for a in range(entry, end, 4) if a - self.base in RANDO_CODE]
        if rando_here:
            labels = set(labels)
            for a in rando_here:
                for w in RANDO_CODE[a - self.base]:
                    v = self.lifter.lift(w, a)
                    if v.kind in ('b', 'bcond') and isinstance(v.target, int) and entry <= v.target < end:
                        labels.add(v.target)
        hooks_here = [a for a in range(entry, end, 4) if a in HOOKS]
        if hooks_here:  # (a hook's jump targets need their labels)
            labels = set(labels)
            for a in hooks_here:
                for t in HOOKS[a][1]:
                    if not entry <= t < end:
                        raise ValueError(f'hook {a:#x}: target {t:#x} is outside its function')
                    labels.add(t)
        last = None
        for a in range(entry, end, 4):
            ins = self.lift(a)
            if a in labels:
                flush()
                out.append(f'L_{a:x}:;')
            if a - self.base in RANDO_CODE:  # randomizer patch site: the active seed picks the instruction
                flush()
                out.append(f'    {{ extern uint32_t rando_word(uint64_t); uint32_t rw = rando_word({gaddr(a)});')
                first = True
                for w in RANDO_CODE[a - self.base]:
                    v = self.lifter.lift(w, a)
                    out.append(f'    {"if" if first else "else if"} (rw == {hx(w)}) {{ ' + ' '.join(self.render_single(v, a, jump, refs)) + ' }')
                    first = False
                out.append('    else { ' + ' '.join(self.render_single(ins, a, jump, refs)) + ' } }')
                last = 'op'
                continue
            if a in HOOKS:  # hook site (tools/patches.py HOOKS): the runtime decides, the instruction stays as it is
                flush()
                word, targets, _ = HOOKS[a]
                words = word if isinstance(word, tuple) else (word,)  # (one per game version, where they differ)
                w = struct.unpack_from('<I', self.nso.image, a - self.base)[0]
                if w not in words:
                    raise ValueError(f'hook {a:#x}: instruction {w:#010x}, expected ' +
                                     ' or '.join(f'{x:#010x}' for x in words))
                own = ' '.join(self.render_single(ins, a, jump, refs))
                jumps = ' '.join(f'else if (h_ == {k + 2}) goto L_{t:x};' for k, t in enumerate(targets))
                out.append(f'    {{ int h_ = rt_hook(c, {gaddr(a)}); if (h_ == 0) {{ {own} }} {jumps} }}'
                           f'  /* {a:#x}: hook (runtime/hle/hooks.c) */')
                last = 'op'
                continue
            if a in PATCHES:  # hand-written replacement for one instruction (tools/patches.py)
                flush()
                out.append('    ' + rebase_patch(PATCHES[a](self, a)))
                last = 'op'
                continue
            k = ins.kind
            if k == 'asm':
                if len(batch) >= 24:
                    flush()
                batch.append(ins.asm)
                try:
                    emit_asm_batch(batch)
                except Unsupported:
                    batch.pop()
                    flush()
                    batch.append(ins.asm)
                last = k
                continue
            flush()
            if k == 'op' or k == 'trap':
                out.append('    ' + ins.code)
            elif k == 'b':
                out.append('    ' + jump(ins.target))
            elif k == 'bcond':
                out.append(f'    if ({ins.cond}) {{ {jump(ins.target)} }}')
            elif k == 'bl':
                t = ins.target
                if self.in_text(t):
                    refs.add(t)
                    out.append(f'    c->x[30] = {gaddr(a + 4)}; {fname(t)}(c);')
                else:
                    out.append(f'    c->x[30] = {gaddr(a + 4)}; c->pc = {gaddr(t)}; rt_dispatch(c);')
            elif k == 'blr':
                out.append(f'    c->pc = {ins.target}; c->x[30] = {gaddr(a + 4)}; rt_dispatch(c);')
            elif k == 'br':
                jt = tables.get(a)
                if jt == 'all':
                    out.append(f'    c->pc = {ins.target}; goto L_dispatch;')
                    continue
                if jt:
                    cases = ' '.join(f'case {case_key(t)}: goto L_{t:x};' for t in jt)
                    out.append(f'    switch ({switch_on(ins.target)}) {{ {cases} default: break; }}')
                    out.append(f'    c->pc = {ins.target}; goto L_dispatch;')
                    continue
                out.append(f'    c->pc = {ins.target}; __attribute__((musttail)) return rt_dispatch(c);')
            elif k == 'ret':
                # libunwind's Registers_arm64::jumpto (... ldp x0, x1, [x0]; mov sp, x16; ret): every register restored
                # for a landing pad up the stack, which a C return can't reach (runtime/cpu.h RtEhFrame)
                if a - 8 >= entry and self.word(a - 4) == 0x9100021F and self.word(a - 8) == 0xA9400400:
                    out.append('    rt_eh_resume(c);  /* libunwind jumpto: to the landing pad in x30 */')
                    self.stats['eh_jumpto'] += 1
                out.append('    return;')
            last = k
        flush()
        if last not in ('b', 'br', 'ret', 'trap'):
            out.append('    ' + jump(end) if end < self.hi else f'    rt_udf(c, {gaddr(end)});')
        if all_labels:
            out.append('L_dispatch:')
            cases = ' '.join(f'case {case_key(t)}: goto L_{t:x};' for t in range(entry, end, 4))
            out.append(f'    switch ({switch_on("c->pc")}) {{ {cases} default: break; }}')
            out.append('    __attribute__((musttail)) return rt_dispatch(c);')
        out.append('}')
        if lifter.DYN_BASE and any(GB_USE.search(l) for l in out):
            out.insert(1, '    const uint64_t GB = lasgame_gb;')
        if body != fname(entry):  # the wrapper: the function's record on its host frame, the body run from it
            # (c is read from the frame after a longjmp: registers aren't brought back)
            wrap = [f'void {fname(entry)}(Cpu *c) {{',
                    '    RtEhFrame eh_;',
                    '    Cpu *volatile vc_ = c;',
                    f'    eh_.lo = {gaddr(entry)}; eh_.hi = {gaddr(eh_reg[0])}; eh_.sp = c->sp;',
                    '    eh_.prev = c->eh_top; c->eh_top = &eh_;',
                    '    setjmp(eh_.jb);  /* (rt_eh_resume comes back here: the body goes to the landing pad) */',
                    f'    {body}(vc_);',
                    '    vc_->eh_top = eh_.prev;',
                    '}']
            if lifter.DYN_BASE and any(GB_USE.search(l) for l in wrap):
                wrap.insert(1, '    const uint64_t GB = lasgame_gb;')
            out += wrap
        self._refs = refs
        return out


# tools/patches.py, for the main module only (its sites are main addresses): loaded in main() once the game version
# is known from the NSO's build ID (tools/game_addresses.py; an unknown build ID stops the generator)
HOOKS, PATCHES = {}, {}

# --dyn-base (lifter.gaddr): jump table and dispatch switches compare window offsets, so their case labels stay
# constants; the hand-written patches' code addresses move with the window like the lifted ones.
GB_USE = re.compile(r'\bGB\b')
PATCH_ADDR = re.compile(r'\b0x(7[0-3][0-9a-f]{8})ull\b')


def case_key(t):
    return hx(t - CANON) if lifter.DYN_BASE else hx(t)


def switch_on(expr):
    return f'{expr} - GB' if lifter.DYN_BASE else expr


def rebase_patch(code):
    return PATCH_ADDR.sub(lambda m: gaddr(int(m.group(1), 16)), code) if lifter.DYN_BASE else code

# Instruction sites a runtime choice may swap ({main offset: [the words it may be]}, generated as a switch on
# rando_word): LAS filled this from its randomizer's patch variants; DKCR has none.
RANDO_CODE = {}


def write_if_changed(path, text):
    """Leaves unchanged chunks untouched so make only recompiles what a patch affected."""
    try:
        with open(path) as f:
            if f.read() == text:
                return
    except FileNotFoundError:
        pass
    with open(path, 'w') as f:
        f.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('name')
    ap.add_argument('nso')
    ap.add_argument('base', type=lambda s: int(s, 0))
    ap.add_argument('outdir')
    ap.add_argument('--hle')
    ap.add_argument('--native51', action='store_true', help='prepare fixed-base Windows x64 1.1.0 audio sites')
    # --new-chunk-bounds only: how the files are cut by size (with saved cuts, those decide; tools/chunk_bounds.py)
    ap.add_argument('--chunk', type=int, default=1500)  # functions per file at most
    ap.add_argument('--chunk-bytes', type=int, default=1500000)  # and about this much C (even compile times)
    ap.add_argument('--big-fn', type=int, default=100000)  # bytes of C from which a function gets its own file
    ap.add_argument('--new-chunk-bounds', action='store_true',
                    help='cut the files by size and save the cuts for this module build (tools/chunk_bounds.py)')
    ap.add_argument('--limit', type=int, default=0)
    ap.add_argument('--simd', choices=('asm', 'c'),
                    default='asm' if platform.machine().lower() in ('arm64', 'aarch64') else 'c')
    ap.add_argument('--dyn-base', action='store_true',
                    help='Android: guest addresses relative to the window the runtime picks (lifter.gaddr)')
    args = ap.parse_args()
    lifter.DYN_BASE = args.dyn_base

    t0 = time.time()
    m = Module(args.name, args.nso, args.base, args.simd)
    global HOOKS, PATCHES
    lasgame = False
    if args.name == 'main':
        import game_addresses
        try:
            version = game_addresses.select_build_id(m.nso.build_id)
        except game_addresses.UnknownGameVersion as e:
            sys.exit(f'{args.name}: {e}')
        lasgame = not version.startswith('dkcr')  # (every DKCR release: versions.h)
        if lasgame:  # (tools/patches.py's sites are Link's Awakening's)
            import patches
            HOOKS, PATCHES = patches.HOOKS, patches.PATCHES
        else:  # DKCR's own (every release: their addresses are in its patches_dkcr*.h table)
            import patches_dkcr
            HOOKS, PATCHES = patches_dkcr.HOOKS, patches_dkcr.PATCHES
            if game_addresses.ADDRESS.DKCR_AUDIT_ANIM_PRE:
                import hashlib
                _n = m.nso
                if version != 'dkcr' or args.base != 0x7000000000 or _n.text != (0, 89509852):
                    raise ValueError('native audio: unsupported main layout')
                with open(args.nso, 'rb') as _f:
                    _raw = _f.read(48466534)
                if len(_raw) != 48466533 or hashlib.sha256(_raw).hexdigest() != '6c066439b4c8ff9c3e3bff9bd57c305c3e6a5734df91d88f15ce1ad34dd38340':
                    raise ValueError('native audio: exact main identity mismatch')
                del _raw
                if hashlib.sha256(memoryview(_n.image)[:89509852]).hexdigest() != 'c5729ed387325384513c7a93ad697de5af27a623833c70d1aba3eac72fc1cc5b':
                    raise ValueError('native audio: exact text identity mismatch')
                if hashlib.sha256(memoryview(_n.image)[0x10aec00:0x10aecbc]).hexdigest() != '400f5441436d30f10e0abe5ec83173de3d5d81243dff933bfae549e6338b2992':
                    raise ValueError('native audio: wrapper evidence mismatch')
                _audit_sites = [
                    game_addresses.ADDRESS.DKCR_SOURCE_INTERNAL_MODE,
                    game_addresses.ADDRESS.DKCR_SOURCE_OUTPUT_CHANNELS,
                    game_addresses.ADDRESS.DKCR_AUDIT_ANIM_PRE,
                    game_addresses.ADDRESS.DKCR_AUDIT_ANIM_POST,
                    game_addresses.ADDRESS.DKCR_AUDIT_PLAY_PRE,
                    game_addresses.ADDRESS.DKCR_AUDIT_PLAY_POST,
                    game_addresses.ADDRESS.DKCR_AUDIT_META_PRE,
                    game_addresses.ADDRESS.DKCR_AUDIT_META_POST,
                    game_addresses.ADDRESS.DKCR_AUDIT_NODE_DESTROY,
                    game_addresses.ADDRESS.DKCR_AUDIT_NODE_NEW,
                    game_addresses.ADDRESS.DKCR_AUDIT_OWNER_RESTART,
                    game_addresses.ADDRESS.DKCR_AUDIT_OWNER_ALLOC,
                    game_addresses.ADDRESS.DKCR_AUDIT_VOICE_APPLY,
                    game_addresses.ADDRESS.DKCR_AUDIT_MATRIX_SET,
                    game_addresses.ADDRESS.DKCR_AUDIT_LISTENER_UPDATE,
                ]
                if len(set(_audit_sites)) != len(_audit_sites) or any(
                    _a not in HOOKS or _a in PATCHES or _a - m.base in RANDO_CODE for _a in _audit_sites):
                    raise ValueError('native audio: generation-site conflict')
                # Native audio anchor, exact original instruction words.
                # The original audio operation is rendered normally after rt_hook returns 0.
                for _a5t, _w5t in (
                    (0x7000061c00, 0x6db63bef),
                    (0x7000061c9c, 0x52923009),
                    (0x7000061d20, 0xb9419349),
                    (0x7000061cb4, 0x2f00e400),
                    (0x7000061d08, 0xaa1303e0),
                    (0x7000061d34, 0x5292300a),
                    (0x7000061f2c, 0x52931189),
                    (0x70000627ac, 0xbd428910),
                    (0x7000062908, 0xbd42890a),
                    (0x70000627c0, 0x34002329),
                    (0x700006291c, 0x7100093f),
                    (0x7000061f40, 0x7100069f),
                    (0x7000061f58, 0x71000a9f),
                    (0x7000061f70, 0x71000e9f),
                    (0x7000061f88, 0x140000f1),
                    (0x7000062a78, 0xbd428b41),
                    (0x7000062bf4, 0xaa1303e0),
                    (0x7000062c70, 0xbd41b104),
                    (0x700006311c, 0x911b83ff),
                    (0x7002d2e2dc, 0xd65f03c0),
                    (0x7002d2e398, 0xd65f03c0),
                    (0x7000081900, 0xd10303ff),
                    (0x70000826f0, 0xd10103ff),
                    (0x700008270c, 0xf9401c08),

                ):
                    if (_a5t in HOOKS or _a5t in PATCHES or _a5t - m.base in RANDO_CODE or
                            struct.unpack_from('<I', _n.image, _a5t - m.base)[0] != _w5t):
                        raise ValueError('native audio anchor: site conflict or original word differs')
                    HOOKS[_a5t] = (_w5t, (), 'native audio anchor')
        label, build_id = game_addresses.VERSIONS[version]
        print(f'{args.name}: game version {label} (build {build_id[:16]}), address table {version}', file=sys.stderr)
    starts = m.boundaries()
    hle = {}
    if args.hle and os.path.exists(args.hle):
        want = {l.strip() for l in open(args.hle) if l.strip() and not l.startswith('#')}
        for name, info, shndx, value, size in m.nso.syms:
            if shndx and name in want:
                hle[args.base + value] = name

    # Partition text into functions; any branch/call target outside its function becomes a new
    # boundary (splitting the containing function) until a fixpoint is reached.
    start_set = set(starts)
    for i, w in enumerate(m.words):
        if (w & 0xFC000000) == 0x94000000:
            t = m.lo + i * 4 + sext26(w) * 4
            if m.in_text(t):
                start_set.add(t)
    # Code addresses materialized in registers (callbacks, vtables built at runtime): ADR, or
    # ADRP followed shortly by ADD on the same register.
    adrp_regs = {}
    for i, w in enumerate(m.words):
        pc = m.lo + i * 4
        if (w & 0x9F000000) == 0x10000000:  # ADR
            imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            # A jump table's base (adr xD, base ; ldrb/ldrh ; add xD, xD, wI, lsl #2 ; br xD, up to 16 words on) isn't a function:
            # DKCR's newer compiler puts the base right after the br (vfprintf's format switch), and a start there
            # cut the function at the table, leaving every case outside it and the table unresolved.
            rd = w & 31
            feeds_br = any((m.words[j] & 0xFFFFFC1F) == 0xD61F0000 and (m.words[j] >> 5) & 31 == rd
                           for j in range(i + 1, min(i + 17, len(m.words))))  # (hash tails: 11 words on)
            if m.in_text(pc + imm) and not feeds_br:
                start_set.add(pc + imm)
        elif (w & 0x9F000000) == 0x90000000:  # ADRP
            imm = ((w >> 5) & 0x7FFFF) << 2 | ((w >> 29) & 3)
            if imm & (1 << 20):
                imm -= 1 << 21
            adrp_regs[w & 31] = ((pc & ~0xFFF) + (imm << 12), i)
        elif (w & 0xFFC00000) == 0x91000000:  # ADD (imm, 64-bit, no shift)
            rn, rd = (w >> 5) & 31, w & 31
            if rn in adrp_regs and i - adrp_regs[rn][1] <= 8:
                t = adrp_regs[rn][0] + ((w >> 10) & 0xFFF)
                if m.in_text(t):
                    start_set.add(t)
    scanned = {}
    rounds = 0
    while True:
        rounds += 1
        order = sorted(start_set)
        new = set()
        for i, a in enumerate(order):
            end = order[i + 1] if i + 1 < len(order) else m.hi
            key = (a, end)
            if key not in scanned:
                scanned[key] = m.scan(a, end)
            new |= scanned[key][1] - start_set
        if not new:
            break
        start_set |= new
    entries = {}
    for i, a in enumerate(order):
        end = order[i + 1] if i + 1 < len(order) else m.hi
        labels, ext, tables = scanned[(a, end)]
        entries[a] = (end, labels, tables)
    print(f'{args.name}: {len(starts)} boundaries, {len(entries)} functions, {rounds} rounds, {dict(m.stats)}, '
          f'{time.time() - t0:.0f}s', file=sys.stderr)

    # C++ exceptions (runtime/cpu.h RtEhFrame): the functions with landing pads, and the C function holding each pad
    all_entries = sorted(entries)
    m.eh_frames, m.eh_pads_in, m.eh_pad_owner = {}, {}, {}
    unregistered = 0
    for s, (e, pads) in landing_pads(m.nso).items():
        s, e, pads = args.base + s, args.base + e, [args.base + p for p in pads]
        if s in entries:
            m.eh_frames[s] = (e, pads)
        else:
            unregistered += 1
        for p in pads:
            owner = all_entries[bisect.bisect_right(all_entries, p) - 1]
            m.eh_pad_owner[p] = owner
            m.eh_pads_in.setdefault(owner, []).append(p)
    split = sum(1 for s, (e, pads) in m.eh_frames.items() if any(m.eh_pad_owner[p] != s for p in pads))
    print(f'{args.name}: C++ exceptions: {len(m.eh_frames)} functions with landing pads '
          f'({sum(len(v[1]) for v in m.eh_frames.values())} pads, {split} split, {unregistered} not a function start)',
          file=sys.stderr)

    os.makedirs(args.outdir, exist_ok=True)
    order = sorted(entries)
    if args.limit:
        order = order[:args.limit]

    native_units = set()
    if args.native51:
        if (args.name != 'main' or version != 'dkcr' or args.dyn_base or
                args.simd != 'c' or args.new_chunk_bounds or args.limit or args.base != 0x7000000000):
            ap.error('native51 requires the complete fixed-base 1.1.0 main module and saved file cuts')
        import observe6l
        if not observe6l.full6m or build_id != observe6l.BUILD:
            ap.error('native51 generator identity mismatch')
        native_units = {unit for unit, _ in observe6l.pins.values()}

    def render(a):
        end, labels, tables = entries[a]
        lines = m.emit_function(a, end, labels, tables, hle)
        r = getattr(m, '_refs', set())
        m._refs = set()
        return a, lines, r

    def by_size():
        """Files of at most --chunk functions and about --chunk-bytes of C; a big function gets a file of its own
        (they compile in parallel). Makes the saved cuts; builds use it only for a module without them, since here
        where a cut falls depends on every function before it."""
        ci, pending = 0, None
        while ci < len(order) or pending:
            fns, size = [], 0
            while (pending or ci < len(order)) and len(fns) < args.chunk and size < args.chunk_bytes:
                if pending:
                    f, pending = pending, None
                else:
                    f = render(order[ci])
                    ci += 1
                n = sum(len(l) + 1 for l in f[1])
                if n > args.big_fn and fns:
                    pending = f
                    break
                fns.append(f)
                size += n
                if n > args.big_fn:
                    break
            yield fns

    def by_bounds(starts):
        """File k holds the functions from starts[k] up to starts[k + 1] (the first file also anything before
        starts[0]): a changed function changes only its own file, whatever happens before it."""
        k, fns = 0, []
        for a in order:
            j = max(bisect.bisect_right(starts, a) - 1, 0)
            while j > k:
                yield fns
                fns, k = [], k + 1
            fns.append(render(a))
        while k < len(starts):
            yield fns
            fns, k = [], k + 1

    key = m.nso.build_id[:16]
    saved = None if args.new_chunk_bounds else chunk_bounds.BOUNDS.get(key)
    if saved:
        chunks = by_bounds([args.base + o for o in saved[1]])
    else:
        if not args.new_chunk_bounds:
            print(f'{args.name}: no saved file cuts for build {key}, cutting by size', file=sys.stderr)
        chunks = by_size()
    nchunks = done = 0
    firsts = []
    for fns in chunks:
        body, refs = [], set()
        for a, lines, r in fns:
            body += lines
            refs |= r
        firsts.append(fns[0][0] if fns else None)
        done += len(fns)
        path = os.path.join(args.outdir, f'{args.name}_{nchunks:03d}.c')
        text = ['#include "cpu.h"\n' + ('#include "simd.h"\n' if m.lifter.sc else '')]
        if args.dyn_base:
            text += ['extern __attribute__((visibility("hidden"))) uint64_t lasgame_gb;\n']
        text += [f'void {fname(r)}(Cpu *c);\n' for r in sorted(refs)]
        text += [f'void {sanitize(hle[a])}(Cpu *c);\n' for a in sorted(set(hle) & {a for a, _, _ in fns})]
        text += ['\n'.join(body), '\n']
        # The launcher starts compiling as soon as the progress line is visible.
        source = ''.join(text)
        if nchunks in native_units:
            source = observe6l.transform_unit(nchunks, source).decode('utf-8')
            native_units.remove(nchunks)
        write_if_changed(path, source)
        nchunks += 1
        # (the start screen's setup reads these for its progress bar: runtime/gamebuild.c)
        print(f'{args.name}: progress {done}/{len(order)} files {nchunks}', file=sys.stderr, flush=True)
    if native_units:
        sys.exit('native51 did not see every required main unit')
    if args.new_chunk_bounds:
        what = args.name + (f' {game_addresses.VERSIONS[version][0]}' if args.name == 'main' else '')
        chunk_bounds.save(key, what, [a - args.base for a in firsts])
        print(f'{args.name}: saved {nchunks} file cuts for build {key} to tools/chunk_bounds.py', file=sys.stderr)
    for fn in os.listdir(args.outdir):  # an earlier run's extra chunks
        mm = re.fullmatch(re.escape(args.name) + r'_(\d{3})\.c', fn)
        if mm and int(mm.group(1)) >= nchunks:
            os.remove(os.path.join(args.outdir, fn))
    import io
    with io.StringIO() as f:
        f.write('#include "cpu.h"\n')
        for a in order:
            f.write(f'void {fname(a)}(Cpu *c);\n')
        f.write(f'const uint64_t {args.name}_fn_addrs[] = {{\n')
        f.write(',\n'.join(hx(a) for a in order))
        f.write('};\n')
        f.write(f'const GuestFn {args.name}_fn_ptrs[] = {{\n')
        f.write(',\n'.join(fname(a) for a in order))
        f.write('};\n')
        f.write(f'const uint64_t {args.name}_fn_count = {len(order)};\n')
        if args.dyn_base:  # (in each module's table, weak: main and sdk share one; the table keeps CANON addresses)
            f.write("// the guest window's start (--dyn-base): the runtime sets it before any game code runs\n")
            f.write(f'__attribute__((weak, visibility("hidden"))) uint64_t lasgame_gb = {hx(CANON)};\n')
            f.write('__attribute__((weak, visibility("default"))) void lasgame_set_guest_base(uint64_t gb) '
                    '{ lasgame_gb = gb; }\n')
        write_if_changed(os.path.join(args.outdir, f'{args.name}_table.c'), f.getvalue())
    if args.name == 'main':  # (what this code was generated from: the Makefile's game code library id, GAMELIB_BUILD_ID)
        write_if_changed(os.path.join(args.outdir, 'main_build_id.txt'), game_addresses.VERSIONS[version][1] + '\n')
    print(f'{args.name}: wrote {nchunks} chunks, {time.time() - t0:.0f}s total', file=sys.stderr)


if __name__ == '__main__':
    main()
