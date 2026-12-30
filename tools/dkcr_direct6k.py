"""Native source-level Apply boundary. Pure text transformation, no file writes.
Only the pinned generated audio body is accepted by the production entry.
The host implementation of the post-Apply operation must be supplied by the
actual local integration; there is deliberately no no-op fallback symbol.
"""
import hashlib

BUILD = '991ECCF3339153E469F15936FAC59C5200000000'
ENTRY = 0x7002d2e130
BODY_SHA = '0037e47d1115bc613b8c088adc64940985941cc8275327532147d3704296fc27'
GEN_SHA = '96defea4f250590f71a270e498e40772a05cc69c890362e4e05f239626682635'
NAME = 'f_7002d2e130'
CALLBACK = 'dkcr_direct4z_post_apply6k'


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def _wrap(lines, name):
    """Keep the original body (including every tail call) intact."""
    require(lines and lines[0] == f'void {name}(Cpu *c) {{' and lines[-1] == '}',
            'unexpected generated function envelope')
    impl = name + '_direct6k_original'
    require(not any(impl in line or CALLBACK in line for line in lines), 'already wrapped')
    return [f'static void {impl}(Cpu *c) {{', *lines[1:],
            f'void {name}(Cpu *c) {{',
            f'    extern void {CALLBACK}(Cpu *, uint64_t, uint64_t);',
            '    const uint64_t voice = c->x[0];',
            '    const uint64_t argument = c->x[1];',
            '    const uint64_t entry_sp = c->sp;',
            '    const uint64_t entry_lr = c->x[30];',
            '    const uint64_t entry_resume = c->eh_resume;',
            f'    {impl}(c);',
            '    if (!entry_resume && !c->eh_resume && c->sp == entry_sp && c->x[30] == entry_lr)',
            f'        {CALLBACK}(c, voice, argument);',
            '}']


def wrap_rendered(lines, *, name, build_id, entry, dyn_base=False):
    if name != 'main' or entry != ENTRY or str(build_id).upper() != BUILD:
        return lines
    require(not dyn_base, 'native audio supports fixed-base desktop only')
    raw = ('\n'.join(lines).rstrip() + '\n').encode('utf-8')
    require(hashlib.sha256(raw).hexdigest() == BODY_SHA, 'Apply body differs from 6J export')
    return _wrap(lines, NAME)
