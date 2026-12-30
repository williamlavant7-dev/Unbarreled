/* The output layout is fixed for the duration of a game session.
 * Called after version selection and before guest threads start; finished
 * only after guest threads join. Native option is deliberately boot-latched.
 * A setting change requires a fresh game boot; no live format conversion.
 */
#ifndef DKCR_SOURCE_LAYOUT_H
#define DKCR_SOURCE_LAYOUT_H
#include <stdbool.h>
#include <stdint.h>
static bool dkcr_source_enabled5f2c3;
static inline void dkcr_source_begin5f2c3(bool verified_pair, bool surround, bool opt_in) {
    dkcr_source_enabled5f2c3 = verified_pair && surround && opt_in;
}
/* The original instruction at each verified site is MOVZ Wn,#2, which
 * zero-extends its 32-bit result to the full register. Return 1 only when
 * supplying the native output literal; return 0 to run original code.
 * Keep the original branch, subsequent store and direct calls untouched.
 */
static inline int dkcr_source_literal5f2c3(unsigned site, uint64_t *reg) {
    if (!dkcr_source_enabled5f2c3 || !reg || site > 1) return 0;
    if (site == 0) {
        *reg = 5;
    } else {
        *reg = 6;
    }
    return 1;
}
static inline void dkcr_source_finish5f2c3(void) {
    dkcr_source_enabled5f2c3 = false;
}
#endif
