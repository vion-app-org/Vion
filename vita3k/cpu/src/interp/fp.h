// Single precision helpers for the Advanced SIMD instructions, in vfp.cpp. They use the standard
// FPSCR value: flush to zero, default NaN and round to nearest. The exception flags that they raise
// are added to the FPSCR.
#pragma once

#include "core.h"

namespace interp {

struct StdFp {
    Core &c;
    uint32_t saved;
    explicit StdFp(Core &core)
        : c(core)
        , saved(core.fpscr) {
        c.fpscr = (1u << 24) | (1u << 25);
    }
    ~StdFp() {
        c.fpscr = saved | (c.fpscr & 0x9Fu);
    }
};

float neon_fadd(Core &c, float a, float b);
float neon_fsub(Core &c, float a, float b);
float neon_fmul(Core &c, float a, float b);
float neon_fmax(Core &c, float a, float b, bool is_min);
// Compare, 0 equal, 1 less, 2 greater, 3 unordered
int neon_fcmp(Core &c, float a, float b, bool signal_quiet_nan);
float neon_frecpe(Core &c, float a);
float neon_frsqrte(Core &c, float a);
float neon_frecps(Core &c, float a, float b);
float neon_frsqrts(Core &c, float a, float b);
uint32_t neon_f2i(Core &c, float a, bool is_signed, unsigned fbits);
float neon_i2f(Core &c, uint32_t v, bool is_signed, unsigned fbits);
uint32_t neon_urecpe(uint32_t a);
uint32_t neon_ursqrte(uint32_t a);
uint16_t neon_f32_to_f16(Core &c, float a);
uint32_t neon_f16_to_f32(Core &c, uint16_t h);

} // namespace interp
