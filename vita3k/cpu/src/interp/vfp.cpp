// VFPv3 (single and double precision, 32 double registers) for the interpreter.
//
// The arithmetic follows the ARM pseudocode: the NaN rules, the default NaN, flush to zero and the
// cumulative flags are done here, in software, so that the results are the same whatever host runs
// the interpreter. The host FPU does the rounding of the normal numbers, under the rounding mode of
// the FPSCR, and tells which of the exception flags to set.

#include "alu.h"
#include "core.h"
#include "decode.h"
#include "fp.h"

#include <cfenv>
#include <cmath>
#include <limits>
#include <cstring>

namespace interp {
namespace {

constexpr uint32_t FPSCR_IOC = 1u << 0;
constexpr uint32_t FPSCR_DZC = 1u << 1;
constexpr uint32_t FPSCR_OFC = 1u << 2;
constexpr uint32_t FPSCR_UFC = 1u << 3;
constexpr uint32_t FPSCR_IXC = 1u << 4;
constexpr uint32_t FPSCR_IDC = 1u << 7;
constexpr uint32_t FPSCR_FZ = 1u << 24;
constexpr uint32_t FPSCR_DN = 1u << 25;

template <typename F>
struct Tr;
template <>
struct Tr<float> {
    using U = uint32_t;
    using S = int32_t;
    static constexpr U sign = 0x80000000u, exp = 0x7F800000u, frac = 0x007FFFFFu, qbit = 0x00400000u;
    static constexpr U dnan = 0x7FC00000u;
};
template <>
struct Tr<double> {
    using U = uint64_t;
    using S = int64_t;
    static constexpr U sign = 0x8000000000000000ull, exp = 0x7FF0000000000000ull, frac = 0x000FFFFFFFFFFFFFull,
                       qbit = 0x0008000000000000ull;
    static constexpr U dnan = 0x7FF8000000000000ull;
};

template <typename F>
typename Tr<F>::U bits_of(F f) {
    typename Tr<F>::U u;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}
template <typename F>
F from_bits(typename Tr<F>::U u) {
    F f;
    std::memcpy(&f, &u, sizeof(f));
    return f;
}
template <typename F>
bool is_nan(F f) {
    const auto u = bits_of(f);
    return (u & Tr<F>::exp) == Tr<F>::exp && (u & Tr<F>::frac) != 0;
}
template <typename F>
bool is_snan(F f) {
    return is_nan(f) && !(bits_of(f) & Tr<F>::qbit);
}
template <typename F>
bool is_inf(F f) {
    const auto u = bits_of(f);
    return (u & ~Tr<F>::sign) == Tr<F>::exp;
}
template <typename F>
bool is_zero(F f) {
    return (bits_of(f) & ~Tr<F>::sign) == 0;
}
template <typename F>
bool is_denormal(F f) {
    const auto u = bits_of(f);
    return (u & Tr<F>::exp) == 0 && (u & Tr<F>::frac) != 0;
}
template <typename F>
F quiet(F f) {
    return from_bits<F>(bits_of(f) | Tr<F>::qbit);
}
template <typename F>
F default_nan() {
    return from_bits<F>(Tr<F>::dnan);
}
template <typename F>
F negate(F f) {
    return from_bits<F>(bits_of(f) ^ Tr<F>::sign);
}

template <typename F>
F get(const Core &c, unsigned idx) {
    if constexpr (sizeof(F) == 4)
        return from_bits<F>(c.v.s[idx]);
    else
        return from_bits<F>(c.v.d[idx]);
}
template <typename F>
void put(Core &c, unsigned idx, F f) {
    if constexpr (sizeof(F) == 4)
        c.v.s[idx] = bits_of(f);
    else
        c.v.d[idx] = bits_of(f);
}

int host_mode(unsigned mode) {
    switch (mode) {
    case 1: return FE_UPWARD;
    case 2: return FE_DOWNWARD;
    case 3: return FE_TOWARDZERO;
    default: return FE_TONEAREST;
    }
}

// Runs the host operation under the rounding mode of the FPSCR and gathers its exception flags
struct Env {
    Core &c;
    int saved = FE_TONEAREST;
    bool changed;

    explicit Env(Core &core, int mode = -1)
        : c(core) {
        const unsigned m = mode < 0 ? (c.fpscr >> 22) & 3 : static_cast<unsigned>(mode);
        changed = m != 0;
        if (changed) {
            saved = std::fegetround();
            std::fesetround(host_mode(m));
        }
        std::feclearexcept(FE_ALL_EXCEPT);
    }
    ~Env() {
        if (changed)
            std::fesetround(saved);
    }
    // The bits of the FPSCR for the exceptions that the host operation raised
    uint32_t collect() const {
        const int ex = std::fetestexcept(FE_ALL_EXCEPT);
        uint32_t mask = 0;
        if (ex & FE_INVALID)
            mask |= FPSCR_IOC;
        if (ex & FE_DIVBYZERO)
            mask |= FPSCR_DZC;
        if (ex & FE_OVERFLOW)
            mask |= FPSCR_OFC;
        if (ex & FE_UNDERFLOW)
            mask |= FPSCR_UFC;
        if (ex & FE_INEXACT)
            mask |= FPSCR_IXC;
        return mask;
    }
    // Applies them to the result of an operation, which is flushed to zero when it is denormal
    template <typename F>
    F finish(F r) {
        uint32_t mask = collect();
        if (is_nan(r)) {
            c.fpscr |= mask | FPSCR_IOC;
            return default_nan<F>();
        }
        if ((c.fpscr & FPSCR_FZ) && (is_denormal(r) || (mask & FPSCR_UFC))) {
            c.fpscr |= (mask & ~FPSCR_IXC) | FPSCR_UFC;
            return from_bits<F>(bits_of(r) & Tr<F>::sign);
        }
        c.fpscr |= mask;
        return r;
    }
};

template <typename F>
F flush_in(Core &c, F f) {
    if ((c.fpscr & FPSCR_FZ) && is_denormal(f)) {
        c.fpscr |= FPSCR_IDC;
        return from_bits<F>(bits_of(f) & Tr<F>::sign);
    }
    return f;
}

template <typename F>
F nan_pick(Core &c, bool any_signaling, F r) {
    if (any_signaling)
        c.fpscr |= FPSCR_IOC;
    return (c.fpscr & FPSCR_DN) ? default_nan<F>() : r;
}

template <typename F>
F nan2(Core &c, F a, F b) {
    if (is_snan(a))
        return nan_pick(c, true, quiet(a));
    if (is_snan(b))
        return nan_pick(c, true, quiet(b));
    return nan_pick(c, false, is_nan(a) ? a : b);
}

// The operations are kept apart, with volatile operands, so that the compiler can't move them
// across the exception flag handling
template <typename F>
__attribute__((noinline)) F op_add(F a, F b) {
    volatile F x = a, y = b;
    volatile F r = x + y;
    return r;
}
template <typename F>
__attribute__((noinline)) F op_sub(F a, F b) {
    volatile F x = a, y = b;
    volatile F r = x - y;
    return r;
}
template <typename F>
__attribute__((noinline)) F op_mul(F a, F b) {
    volatile F x = a, y = b;
    volatile F r = x * y;
    return r;
}
template <typename F>
__attribute__((noinline)) F op_div(F a, F b) {
    volatile F x = a, y = b;
    volatile F r = x / y;
    return r;
}
template <typename F>
__attribute__((noinline)) F op_sqrt(F a) {
    volatile F x = a;
    volatile F r = std::sqrt(x);
    return r;
}
template <typename F>
__attribute__((noinline)) F op_fma(F a, F b, F c) {
    volatile F x = a, y = b, z = c;
    volatile F r = std::fma(x, y, z);
    return r;
}

enum Arith { ADD,
    SUB,
    MUL,
    DIV };

// The common case without the host floating point environment: round to nearest, finite operands and a
// result that is zero or normal. Whether the result is inexact comes from the exact error of the operation.
template <typename F>
bool fast_arith(Core &c, Arith kind, F a, F b, F &out) {
    if ((c.fpscr >> 22) & 3)
        return false;
    if (!std::isfinite(a) || !std::isfinite(b))
        return false;
    F r, err;
    switch (kind) {
    case ADD: {
        volatile F s = a + b;
        r = s;
        const F bb = r - a;
        err = (a - (r - bb)) + (b - bb);
        break;
    }
    case SUB: {
        const F nb = -b;
        volatile F s = a + nb;
        r = s;
        const F bb = r - a;
        err = (a - (r - bb)) + (nb - bb);
        break;
    }
    case MUL: {
        volatile F p = a * b;
        r = p;
        if (r == 0 && !(a == 0 || b == 0))
            return false;
        err = std::fma(a, b, -r);
        break;
    }
    default: {
        if (b == 0)
            return false;
        volatile F q = a / b;
        r = q;
        if (r == 0 && a != 0)
            return false;
        if (a != 0 && std::fabs(a) < std::numeric_limits<F>::min() * static_cast<F>(std::uint64_t(1) << (std::numeric_limits<F>::digits + 2)))
            return false;
        err = std::fma(-r, b, a);
        break;
    }
    }
    if (!std::isfinite(r))
        return false;
    if (r != 0 && std::fabs(r) < std::numeric_limits<F>::min())
        return false;
    // The error of a product or a quotient is only exact while it is not itself a denormal
    if ((kind == MUL || kind == DIV) && r != 0
        && std::fabs(r) < std::numeric_limits<F>::min() * static_cast<F>(std::uint64_t(1) << (std::numeric_limits<F>::digits + 2)))
        return false;
    if (err != 0)
        c.fpscr |= FPSCR_IXC;
    out = r;
    return true;
}

template <typename F>
F arith(Core &c, Arith kind, F a, F b) {
    if (c.fpscr & FPSCR_FZ) {
        a = flush_in(c, a);
        b = flush_in(c, b);
    }
    if (is_nan(a) || is_nan(b))
        return nan2(c, a, b);
    {
        F fast;
        if (fast_arith(c, kind, a, b, fast))
            return fast;
    }
    Env env(c);
    F r;
    switch (kind) {
    case ADD: r = op_add(a, b); break;
    case SUB: r = op_sub(a, b); break;
    case MUL: r = op_mul(a, b); break;
    default: r = op_div(a, b); break;
    }
    return env.finish(r);
}

template <typename F>
F fp_sqrt(Core &c, F a) {
    a = flush_in(c, a);
    if (is_nan(a))
        return nan_pick(c, is_snan(a), quiet(a));
    Env env(c);
    F r = op_sqrt(a);
    return env.finish(r);
}

// The fused multiply and add: addend + op1 * op2
template <typename F>
F fp_fma(Core &c, F addend, F op1, F op2) {
    if (c.fpscr & FPSCR_FZ) {
        addend = flush_in(c, addend);
        op1 = flush_in(c, op1);
        op2 = flush_in(c, op2);
    }
    const bool invalid_mul = (is_zero(op1) && is_inf(op2)) || (is_inf(op1) && is_zero(op2));
    if (is_nan(addend) && !is_snan(addend) && !is_snan(op1) && !is_snan(op2) && invalid_mul) {
        c.fpscr |= FPSCR_IOC;
        return default_nan<F>();
    }
    if (is_nan(addend) || is_nan(op1) || is_nan(op2)) {
        F pick;
        bool signaling = true;
        if (is_snan(op1))
            pick = quiet(op1);
        else if (is_snan(op2))
            pick = quiet(op2);
        else if (is_snan(addend))
            pick = quiet(addend);
        else {
            signaling = false;
            pick = is_nan(op1) ? op1 : is_nan(op2) ? op2 : addend;
        }
        return nan_pick(c, signaling, pick);
    }
    Env env(c);
    F r = op_fma(op1, op2, addend);
    return env.finish(r);
}

// Compares into the flags of the FPSCR
template <typename F>
void fp_compare(Core &c, F a, F b, bool signal_nan) {
    a = flush_in(c, a);
    b = flush_in(c, b);
    uint32_t nzcv;
    if (is_nan(a) || is_nan(b)) {
        nzcv = 0x3;
        if (is_snan(a) || is_snan(b) || signal_nan)
            c.fpscr |= FPSCR_IOC;
    } else if (a == b) {
        nzcv = 0x6;
    } else if (a < b) {
        nzcv = 0x8;
    } else {
        nzcv = 0x2;
    }
    c.fpscr = (c.fpscr & 0x0FFFFFFFu) | (nzcv << 28);
}

template <typename F>
F expand_imm(uint32_t imm8) {
    const uint64_t sign = (imm8 >> 7) & 1, b6 = (imm8 >> 6) & 1;
    if constexpr (sizeof(F) == 4) {
        const uint32_t u = static_cast<uint32_t>(sign << 31 | (b6 ? 0u : 1u) << 30 | (b6 ? 0x1Fu : 0u) << 25
            | ((imm8 >> 4) & 3u) << 23 | (imm8 & 0xFu) << 19);
        return from_bits<F>(u);
    } else {
        const uint64_t u = sign << 63 | (b6 ? 0ull : 1ull) << 62 | (b6 ? 0xFFull : 0ull) << 54
            | static_cast<uint64_t>((imm8 >> 4) & 3u) << 52 | static_cast<uint64_t>(imm8 & 0xFu) << 48;
        return from_bits<F>(u);
    }
}

enum Sub : uint8_t {
    S_MLA,
    S_MLS,
    S_NMLA,
    S_NMLS,
    S_MUL,
    S_NMUL,
    S_ADD,
    S_SUB,
    S_DIV,
    S_FMA,
    S_FMS,
    S_FNMA,
    S_FNMS,
    S_IMM,
    S_MOV,
    S_ABS,
    S_NEG,
    S_SQRT,
    S_CMP,
    S_CMPE,
    S_CMPZ,
    S_CMPEZ,
};

template <typename F>
void h_arith(Core &c, const Inst &i) {
    const F n = get<F>(c, i.rn), m = get<F>(c, i.rm);
    const F d = get<F>(c, i.rd);
    F r;
    switch (i.sub) {
    case S_MLA: r = arith(c, ADD, d, arith(c, MUL, n, m)); break;
    case S_MLS: r = arith(c, ADD, d, negate(arith(c, MUL, n, m))); break;
    case S_NMLA: r = arith(c, ADD, negate(d), negate(arith(c, MUL, n, m))); break;
    case S_NMLS: r = arith(c, ADD, negate(d), arith(c, MUL, n, m)); break;
    case S_MUL: r = arith(c, MUL, n, m); break;
    case S_NMUL: r = negate(arith(c, MUL, n, m)); break;
    case S_ADD: r = arith(c, ADD, n, m); break;
    case S_SUB: r = arith(c, SUB, n, m); break;
    case S_DIV: r = arith(c, DIV, n, m); break;
    case S_FMA: r = fp_fma(c, d, n, m); break;
    case S_FMS: r = fp_fma(c, d, negate(n), m); break;
    case S_FNMA: r = fp_fma(c, negate(d), negate(n), m); break;
    case S_FNMS: r = fp_fma(c, negate(d), n, m); break;
    case S_IMM: r = expand_imm<F>(i.aux); break;
    case S_MOV: r = m; break;
    case S_ABS: r = from_bits<F>(bits_of(m) & ~Tr<F>::sign); break;
    case S_NEG: r = negate(m); break;
    case S_SQRT: r = fp_sqrt(c, m); break;
    case S_CMP:
    case S_CMPE:
        fp_compare(c, d, m, i.sub == S_CMPE);
        return;
    default: // the comparisons with zero
        fp_compare(c, d, static_cast<F>(0), i.sub == S_CMPEZ);
        return;
    }
    put(c, i.rd, r);
}

// Conversions

template <typename F>
F nan_convert_same(Core &c, F a) {
    return nan_pick(c, is_snan(a), quiet(a));
}

void h_f32_to_f64(Core &c, const Inst &i) {
    float a = get<float>(c, i.rm);
    a = flush_in(c, a);
    double r;
    if (is_nan(a)) {
        const uint32_t u = bits_of(a) | 0x00400000u;
        const uint64_t w = (static_cast<uint64_t>(u & 0x80000000u) << 32) | 0x7FF0000000000000ull
            | (static_cast<uint64_t>(u & 0x007FFFFFu) << 29);
        r = nan_pick(c, is_snan(a), from_bits<double>(w));
    } else {
        r = static_cast<double>(a); // exact
    }
    put(c, i.rd, r);
}

void h_f64_to_f32(Core &c, const Inst &i) {
    double a = get<double>(c, i.rm);
    a = flush_in(c, a);
    float r;
    if (is_nan(a)) {
        const uint64_t u = bits_of(a) | 0x0008000000000000ull;
        const uint32_t w = static_cast<uint32_t>(u >> 32 & 0x80000000u) | 0x7F800000u
            | static_cast<uint32_t>((u >> 29) & 0x007FFFFFu);
        r = nan_pick(c, is_snan(a), from_bits<float>(w));
    } else {
        Env env(c);
        volatile double x = a;
        volatile float y = static_cast<float>(x);
        r = env.finish(static_cast<float>(y));
    }
    put(c, i.rd, r);
}

// The conversions of half precision, B is the bottom half of the register and T the top
uint32_t f16_to_f32_bits(Core &c, uint16_t h) {
    const uint32_t sign = (h & 0x8000u) << 16, exp = (h >> 10) & 0x1F, frac = h & 0x3FF;
    uint32_t out;
    if (exp == 0x1F) {
        if (frac == 0) {
            out = sign | 0x7F800000u;
        } else {
            out = sign | 0x7FC00000u | (frac << 13);
            if (!(frac & 0x200))
                c.fpscr |= FPSCR_IOC;
            if (c.fpscr & FPSCR_DN)
                out = 0x7FC00000u;
        }
    } else if (exp == 0) {
        if (frac == 0) {
            out = sign;
        } else {
            // A denormal half is a normal single
            int e = -14;
            uint32_t f = frac;
            while (!(f & 0x400)) {
                f <<= 1;
                --e;
            }
            out = sign | static_cast<uint32_t>(e + 127) << 23 | (f & 0x3FF) << 13;
        }
    } else {
        out = sign | (exp + 112) << 23 | frac << 13;
    }
    return out;
}

void h_f16_to_f32(Core &c, const Inst &i) {
    const uint32_t reg = c.v.s[i.rm];
    c.v.s[i.rd] = f16_to_f32_bits(c, static_cast<uint16_t>(i.aux ? reg >> 16 : reg));
}

uint16_t f32_to_f16_bits(Core &c, float a) {
    a = flush_in(c, a);
    const uint32_t u = bits_of(a);
    const uint32_t sign = (u >> 16) & 0x8000u;
    uint16_t h;
    if (is_nan(a)) {
        h = static_cast<uint16_t>(sign | 0x7E00u | ((u >> 13) & 0x1FFu));
        if (is_snan(a))
            c.fpscr |= FPSCR_IOC;
        if (c.fpscr & FPSCR_DN)
            h = 0x7E00;
    } else if (is_inf(a)) {
        h = static_cast<uint16_t>(sign | 0x7C00u);
    } else {
        // Rounds the magnitude by hand with the rounding mode of the FPSCR
        const unsigned mode = (c.fpscr >> 22) & 3;
        const bool neg = sign != 0;
        const double mag = std::fabs(static_cast<double>(a));
        // Units of the smallest half denormal, 2^-24, give the integer part below
        int e;
        std::frexp(mag, &e);
        // The exponent of the half result, at least -14
        int hexp = e - 1 < -14 ? -14 : e - 1;
        const double ulp = std::ldexp(1.0, hexp - 10);
        const double q = mag / ulp; // exact, a power of two
        double fl = std::floor(q);
        const double rem = q - fl;
        bool up = false;
        if (rem != 0) {
            c.fpscr |= FPSCR_IXC;
            switch (mode) {
            case 0: up = rem > 0.5 || (rem == 0.5 && std::fmod(fl, 2.0) != 0); break;
            case 1: up = !neg; break;
            case 2: up = neg; break;
            default: up = false; break;
            }
            if (up)
                fl += 1;
        }
        double val = fl * ulp;
        if (mag != 0 && val < std::ldexp(1.0, -14) && (rem != 0 || fl < 1024))
            if (rem != 0 || mag < std::ldexp(1.0, -14))
                c.fpscr |= (rem != 0) ? FPSCR_UFC : 0;
        if (val >= 65520.0 || (val > 65504.0)) {
            c.fpscr |= FPSCR_OFC | FPSCR_IXC;
            const bool to_inf = mode == 0 || (mode == 1 && !neg) || (mode == 2 && neg);
            h = static_cast<uint16_t>(sign | (to_inf ? 0x7C00u : 0x7BFFu));
        } else {
            int he;
            const double m = std::frexp(val, &he);
            if (val == 0) {
                h = static_cast<uint16_t>(sign);
            } else if (val < std::ldexp(1.0, -14)) {
                h = static_cast<uint16_t>(sign | static_cast<uint32_t>(val / std::ldexp(1.0, -24)));
            } else {
                const uint32_t frac = static_cast<uint32_t>((m * 2 - 1) * 1024);
                h = static_cast<uint16_t>(sign | static_cast<uint32_t>(he - 1 + 15) << 10 | frac);
            }
        }
    }
    return h;
}

void h_f32_to_f16(Core &c, const Inst &i) {
    const uint16_t h = f32_to_f16_bits(c, get<float>(c, i.rm));
    uint32_t &reg = c.v.s[i.rd];
    if (i.aux)
        reg = (reg & 0xFFFFu) | static_cast<uint32_t>(h) << 16;
    else
        reg = (reg & 0xFFFF0000u) | h;
}

// Float to integer. i.aux bit 0 is for signed, bit 1 for rounding toward zero. bit 2: fixed point.
template <typename F>
void h_f2i(Core &c, const Inst &i) {
    F a = get<F>(c, i.rm);
    const bool is_signed = i.aux & 1;
    unsigned mode = (i.aux & 2) ? 3 : (c.fpscr >> 22) & 3;
    const bool fixed = i.aux & 4;
    const unsigned size = i.sub; // 16 or 32 for fixed point, 32 else
    const unsigned fbits = fixed ? i.imm : 0;
    if (fixed)
        mode = 3;
    a = flush_in(c, a);
    uint32_t result;
    if (is_nan(a)) {
        c.fpscr |= FPSCR_IOC;
        result = 0;
    } else {
        double x = static_cast<double>(a);
        if (fixed)
            x = std::ldexp(x, static_cast<int>(fbits));
        double r;
        switch (mode) {
        case 0: r = std::nearbyint(x); break;
        case 1: r = std::ceil(x); break;
        case 2: r = std::floor(x); break;
        default: r = std::trunc(x); break;
        }
        const bool inexact = r != x;
        double lo, hi;
        if (is_signed) {
            lo = -std::ldexp(1.0, size - 1);
            hi = std::ldexp(1.0, size - 1);
        } else {
            lo = 0;
            hi = std::ldexp(1.0, size);
        }
        if (r >= hi) {
            c.fpscr |= FPSCR_IOC;
            result = is_signed ? static_cast<uint32_t>((1ull << (size - 1)) - 1) : static_cast<uint32_t>((1ull << size) - 1);
        } else if (r < lo) {
            c.fpscr |= FPSCR_IOC;
            result = is_signed ? static_cast<uint32_t>(-(1ll << (size - 1))) : 0;
        } else {
            if (inexact)
                c.fpscr |= FPSCR_IXC;
            result = is_signed ? static_cast<uint32_t>(static_cast<int64_t>(r)) : static_cast<uint32_t>(static_cast<uint64_t>(r));
        }
    }
    if (fixed && size == 16 && is_signed)
        result = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(result)));
    c.v.s[i.rs] = result;
    if (fixed && sizeof(F) == 8)
        c.v.s[i.rs + 1] = is_signed ? static_cast<uint32_t>(static_cast<int32_t>(result) >> 31) : 0;
}

// Integer to float, i.aux bit 0 for signed. With fixed point (bit 2) the number of fraction bits is imm.
template <typename F>
void h_i2f(Core &c, const Inst &i) {
    uint32_t raw = c.v.s[i.rs];
    const bool is_signed = i.aux & 1;
    const bool fixed = i.aux & 4;
    int64_t value;
    if (fixed && i.sub == 16)
        value = is_signed ? static_cast<int16_t>(raw) : static_cast<uint16_t>(raw);
    else
        value = is_signed ? static_cast<int64_t>(static_cast<int32_t>(raw)) : static_cast<int64_t>(raw);
    Env env(c);
    F r;
    if (fixed) {
        volatile double exact = std::ldexp(static_cast<double>(value), -static_cast<int>(i.imm));
        volatile F y = static_cast<F>(exact);
        r = y;
    } else {
        volatile int64_t v = value;
        volatile F y = static_cast<F>(v);
        r = y;
    }
    r = env.finish(r);
    put(c, i.rd, r);
}

// Transfers

void h_mov_core_s(Core &c, const Inst &i) {
    if (i.aux) // to the core register
        c.r[i.rs] = c.v.s[i.rn];
    else
        c.v.s[i.rn] = c.r[i.rs];
}

void h_vmrs(Core &c, const Inst &i) {
    uint32_t value;
    switch (i.rn) {
    case 0: value = 0x41033090; break; // FPSID of a Cortex-A9
    case 1: value = c.fpscr; break;
    case 6: value = 0x00011111; break; // MVFR1
    case 7: value = 0x11111111; break; // MVFR0
    case 8: value = 0x40000000; break; // FPEXC with EN
    default: value = 0; break;
    }
    if (i.rs == 15) {
        if (i.rn == 1)
            c.nzcv = value & 0xF0000000u;
    } else {
        if (i.rn == 1)
            value = c.fpscr;
        c.r[i.rs] = value;
    }
}

void h_vmsr(Core &c, const Inst &i) {
    if (i.rn == 1)
        c.set_fpscr(c.r[i.rs]);
}

void h_mov64(Core &c, const Inst &i) {
    // i.rm is the first register in the file, aux the double flag, rs and rd the core registers
    if (i.aux) {
        if (i.sub) { // to the core
            c.r[i.rs] = static_cast<uint32_t>(c.v.d[i.rm]);
            c.r[i.rd] = static_cast<uint32_t>(c.v.d[i.rm] >> 32);
        } else {
            c.v.d[i.rm] = static_cast<uint64_t>(c.r[i.rs]) | static_cast<uint64_t>(c.r[i.rd]) << 32;
        }
    } else {
        if (i.sub) {
            c.r[i.rs] = c.v.s[i.rm];
            c.r[i.rd] = c.v.s[i.rm + 1];
        } else {
            c.v.s[i.rm] = c.r[i.rs];
            c.v.s[i.rm + 1] = c.r[i.rd];
        }
    }
}

// VMOV between a core register and a lane of a D register. sub is the lane size in bytes, imm the
// lane, aux is bit 0 for to the core, bit 1 for unsigned.
void h_mov_scalar(Core &c, const Inst &i) {
    uint8_t *base = c.v.b + i.rn * 8;
    if (i.aux & 1) {
        uint32_t value;
        if (i.sub == 1) {
            const uint8_t b = base[i.imm];
            value = (i.aux & 2) ? b : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(b)));
        } else if (i.sub == 2) {
            uint16_t h;
            std::memcpy(&h, base + i.imm * 2, 2);
            value = (i.aux & 2) ? h : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(h)));
        } else {
            std::memcpy(&value, base + i.imm * 4, 4);
        }
        c.r[i.rs] = value;
    } else {
        const uint32_t value = c.r[i.rs];
        if (i.sub == 1)
            base[i.imm] = static_cast<uint8_t>(value);
        else if (i.sub == 2) {
            const uint16_t h = static_cast<uint16_t>(value);
            std::memcpy(base + i.imm * 2, &h, 2);
        } else {
            std::memcpy(base + i.imm * 4, &value, 4);
        }
    }
}

// VDUP of a core register. sub is the element size in bytes, aux the number of D registers.
void h_dup_core(Core &c, const Inst &i) {
    const uint32_t value = c.r[i.rs];
    for (unsigned r = 0; r < i.aux; ++r) {
        uint8_t *base = c.v.b + (i.rd + r) * 8;
        for (unsigned k = 0; k < 8 / i.sub; ++k) {
            if (i.sub == 1)
                base[k] = static_cast<uint8_t>(value);
            else if (i.sub == 2) {
                const uint16_t h = static_cast<uint16_t>(value);
                std::memcpy(base + k * 2, &h, 2);
            } else
                std::memcpy(base + k * 4, &value, 4);
        }
    }
}

// VLDR and VSTR. rn is the base, imm the offset (with the sign), aux set for a load, sub for a double
void h_ldr_str(Core &c, const Inst &i) {
    const uint32_t addr = c.r[i.rs] + i.imm;
    if (i.sub) {
        if (i.aux) {
            uint64_t v;
            if (c.read_mem(addr, v))
                c.v.d[i.rd] = v;
        } else {
            c.write_mem<uint64_t>(addr, c.v.d[i.rd]);
        }
    } else {
        if (i.aux) {
            uint32_t v;
            if (c.read_mem(addr, v))
                c.v.s[i.rd] = v;
        } else {
            c.write_mem<uint32_t>(addr, c.v.s[i.rd]);
        }
    }
}

// VLDM and VSTM. rd is the first register, rm the number of words, aux bit 0 for a load, bit 1 for
// a decrement (the address is the base minus the size), bit 2 for writeback, sub for double.
void h_ldm_stm(Core &c, const Inst &i) {
    const uint32_t base = c.r[i.rs];
    const uint32_t words = i.imm;
    const uint32_t start = (i.aux & 2) ? base - words * 4 : base;
    const uint32_t regs_words = i.sub ? (words & ~1u) : words;
    // The register file holds 64 words
    const uint32_t first_word = i.sub ? i.rd * 2u : i.rd;
    uint32_t n = regs_words;
    if (first_word + n > 64)
        n = 64 - first_word;
    if (n) {
        if (i.aux & 1) {
            if (!c.read_bytes(start, &c.v.s[first_word], n * 4))
                return;
        } else {
            if (!c.write_bytes(start, &c.v.s[first_word], n * 4))
                return;
        }
    }
    if (i.aux & 4)
        c.r[i.rs] = (i.aux & 2) ? base - words * 4 : base + words * 4;
}

} // namespace

bool decode_vfp(uint32_t w, bool, Inst &i) {
    const bool dbl = bit(w, 8);
    const uint32_t kind = bits(w, 27, 24);
    auto sreg = [&](uint32_t field4, uint32_t b) { return static_cast<uint8_t>((field4 << 1) | b); };
    auto dreg = [&](uint32_t field4, uint32_t b) { return static_cast<uint8_t>((b << 4) | field4); };
    auto reg = [&](uint32_t field4, uint32_t b) { return dbl ? dreg(field4, b) : sreg(field4, b); };

    if (kind == 0xE && !bit(w, 4)) {
        // Data processing
        const uint32_t key = (bit(w, 23) << 2) | bits(w, 21, 20);
        const bool s = bit(w, 6);
        i.rd = reg(bits(w, 15, 12), bit(w, 22));
        i.rn = reg(bits(w, 19, 16), bit(w, 7));
        i.rm = reg(bits(w, 3, 0), bit(w, 5));
        Sub sub;
        switch (key) {
        case 0: sub = s ? S_MLS : S_MLA; break;
        case 1: sub = s ? S_NMLA : S_NMLS; break;
        case 2: sub = s ? S_NMUL : S_MUL; break;
        case 3: sub = s ? S_SUB : S_ADD; break;
        case 4:
            if (s)
                return false;
            sub = S_DIV;
            break;
        case 5: sub = s ? S_FNMA : S_FNMS; break;
        case 6: sub = s ? S_FMS : S_FMA; break;
        default: {
            const uint32_t opc2 = bits(w, 19, 16);
            const uint32_t opc3 = bits(w, 7, 6);
            if (!(opc3 & 1)) {
                // VMOV immediate
                sub = S_IMM;
                i.aux = (bits(w, 19, 16) << 4) | bits(w, 3, 0);
                break;
            }
            const bool e = bit(w, 7);
            i.rn = i.rd;
            switch (opc2) {
            case 0:
                sub = e ? S_ABS : S_MOV;
                break;
            case 1:
                if (!e) {
                    sub = S_NEG;
                } else {
                    sub = S_SQRT;
                }
                break;
            case 2:
            case 3: {
                // Half precision: the registers are single
                if (dbl)
                    return false;
                i.rd = sreg(bits(w, 15, 12), bit(w, 22));
                i.rm = sreg(bits(w, 3, 0), bit(w, 5));
                i.aux = bit(w, 7);
                i.fn = opc2 == 2 ? h_f16_to_f32 : h_f32_to_f16;
                return true;
            }
            case 4:
                sub = e ? S_CMPE : S_CMP;
                break;
            case 5:
                if (bits(w, 3, 0) != 0)
                    return false;
                sub = e ? S_CMPEZ : S_CMPZ;
                break;
            case 7: {
                if (!e)
                    return false;
                if (dbl) {
                    i.rd = sreg(bits(w, 15, 12), bit(w, 22));
                    i.rm = dreg(bits(w, 3, 0), bit(w, 5));
                    i.fn = h_f64_to_f32;
                } else {
                    i.rd = dreg(bits(w, 15, 12), bit(w, 22));
                    i.rm = sreg(bits(w, 3, 0), bit(w, 5));
                    i.fn = h_f32_to_f64;
                }
                return true;
            }
            case 8: {
                // Integer to float
                i.rd = reg(bits(w, 15, 12), bit(w, 22));
                i.rs = sreg(bits(w, 3, 0), bit(w, 5));
                i.aux = e ? 1 : 0;
                i.sub = 32;
                i.fn = dbl ? h_i2f<double> : h_i2f<float>;
                return true;
            }
            case 10:
            case 11:
            case 14:
            case 15: {
                // Fixed point
                const bool to_fixed = opc2 & 4;
                const bool is_unsigned = opc2 & 1;
                const unsigned size = bit(w, 7) ? 32 : 16;
                const unsigned frac = size - ((bits(w, 3, 0) << 1) | bit(w, 5));
                if (frac > size)
                    return false;
                i.rd = reg(bits(w, 15, 12), bit(w, 22));
                i.rm = i.rd;
                i.sub = static_cast<uint8_t>(size);
                i.imm = frac;
                i.aux = (is_unsigned ? 0 : 1) | 4;
                i.rs = dbl ? static_cast<uint8_t>(i.rd * 2) : i.rd;
                if (to_fixed)
                    i.fn = dbl ? h_f2i<double> : h_f2i<float>;
                else
                    i.fn = dbl ? h_i2f<double> : h_i2f<float>;
                return true;
            }
            case 12:
            case 13: {
                // Float to integer, the result is a single register
                i.rs = sreg(bits(w, 15, 12), bit(w, 22));
                i.rm = dbl ? dreg(bits(w, 3, 0), bit(w, 5)) : sreg(bits(w, 3, 0), bit(w, 5));
                i.aux = (opc2 & 1 ? 1 : 0) | (e ? 2 : 0);
                i.sub = 32;
                i.fn = dbl ? h_f2i<double> : h_f2i<float>;
                return true;
            }
            default:
                return false;
            }
            break;
        }
        }
        i.sub = sub;
        if (sub == S_CMP || sub == S_CMPE || sub == S_CMPZ || sub == S_CMPEZ) {
            // d is compared with m
            i.rd = reg(bits(w, 15, 12), bit(w, 22));
        }
        i.fn = dbl ? h_arith<double> : h_arith<float>;
        return true;
    }

    if (kind == 0xE) {
        // Transfers of a core register
        const uint32_t a = bits(w, 23, 21);
        const bool l = bit(w, 20);
        const uint32_t rt = bits(w, 15, 12);
        if (!dbl) {
            if (a == 0) {
                if (bits(w, 6, 0) != 0x10)
                    return false;
                i.rn = sreg(bits(w, 19, 16), bit(w, 7));
                i.rs = static_cast<uint8_t>(rt);
                i.aux = l;
                i.fn = h_mov_core_s;
                return true;
            }
            if (a == 7) {
                if (bits(w, 11, 0) != 0xA10)
                    return false;
                i.rn = static_cast<uint8_t>(bits(w, 19, 16));
                i.rs = static_cast<uint8_t>(rt);
                i.fn = l ? h_vmrs : h_vmsr;
                return true;
            }
            return false;
        }
        // cp11: scalar moves and VDUP
        if (bits(w, 3, 0) != 0 || bits(w, 11, 8) != 0xB)
            return false;
        const uint32_t d = bit(w, 7);
        if (!l && bit(w, 23)) {
            // VDUP
            const uint32_t b = bit(w, 22), e = bit(w, 5);
            if (bit(w, 6))
                return false;
            if (b && e)
                return false;
            i.sub = b ? 1 : (e ? 2 : 4);
            i.rd = static_cast<uint8_t>((d << 4) | bits(w, 19, 16));
            i.aux = bit(w, 21) ? 2 : 1;
            if (bit(w, 21) && (i.rd & 1))
                return false;
            i.rs = static_cast<uint8_t>(rt);
            i.fn = h_dup_core;
            return true;
        }
        const uint32_t opc = (bits(w, 22, 21) << 2) | bits(w, 6, 5);
        if (opc & 8) {
            i.sub = 1;
            i.imm = opc & 7;
        } else if (opc & 1) {
            i.sub = 2;
            i.imm = (opc >> 1) & 3;
        } else if ((opc & 3) == 0) {
            i.sub = 4;
            i.imm = (opc >> 2) & 1;
        } else {
            return false;
        }
        if (!l && bit(w, 23))
            return false;
        if (l && bit(w, 23) && i.sub == 4)
            return false;
        i.rn = static_cast<uint8_t>((d << 4) | bits(w, 19, 16));
        i.rs = static_cast<uint8_t>(rt);
        i.aux = (l ? 1 : 0) | (bit(w, 23) ? 2 : 0);
        i.fn = h_mov_scalar;
        return true;
    }

    // Loads, stores and the 64 bit transfers
    if (bits(w, 27, 21) == 0x62) {
        // The 64 bit transfers: cp10 for two singles, cp11 for a double
        if (bits(w, 7, 6) != 0)
            return false;
        i.aux = dbl;
        i.sub = bit(w, 20);
        i.rs = static_cast<uint8_t>(bits(w, 15, 12));
        i.rd = static_cast<uint8_t>(bits(w, 19, 16));
        i.rm = dbl ? dreg(bits(w, 3, 0), bit(w, 5)) : sreg(bits(w, 3, 0), bit(w, 5));
        if (!dbl && i.rm >= 63)
            return false;
        i.fn = h_mov64;
        return true;
    }
    if (kind == 0xC || kind == 0xD) {
        const bool p = bit(w, 24), u = bit(w, 23), wb = bit(w, 21), l = bit(w, 20);
        const uint32_t imm8 = bits(w, 7, 0);
        i.rs = static_cast<uint8_t>(bits(w, 19, 16));
        i.rd = reg(bits(w, 15, 12), bit(w, 22));
        i.sub = dbl;
        if (p && !wb) {
            i.imm = u ? imm8 * 4 : 0u - imm8 * 4;
            i.aux = l;
            i.fn = h_ldr_str;
            return true;
        }
        if ((!p && u) || (p && !u && wb)) {
            if (!p && u == 0)
                return false;
            if (wb && i.rs == 15)
                return false;
            i.imm = imm8;
            i.aux = (l ? 1 : 0) | (p ? 2 : 0) | (wb ? 4 : 0);
            i.fn = h_ldm_stm;
            return true;
        }
        return false;
    }
    return false;
}

// The helpers of the Advanced SIMD instructions

uint16_t neon_f32_to_f16(Core &c, float a) { return f32_to_f16_bits(c, a); }
uint32_t neon_f16_to_f32(Core &c, uint16_t h) { return f16_to_f32_bits(c, h); }

float neon_fadd(Core &c, float a, float b) { return arith(c, ADD, a, b); }
float neon_fsub(Core &c, float a, float b) { return arith(c, SUB, a, b); }
float neon_fmul(Core &c, float a, float b) { return arith(c, MUL, a, b); }

float neon_fmax(Core &c, float a, float b, bool is_min) {
    a = flush_in(c, a);
    b = flush_in(c, b);
    if (is_nan(a) || is_nan(b))
        return nan2(c, a, b);
    if (a == b) {
        // Zeros of different signs
        const bool na = bits_of(a) >> 31, nb = bits_of(b) >> 31;
        if (is_zero(a) && na != nb)
            return is_min ? (na ? a : b) : (na ? b : a);
        return a;
    }
    return is_min ? (a < b ? a : b) : (a > b ? a : b);
}

int neon_fcmp(Core &c, float a, float b, bool signal_quiet_nan) {
    a = flush_in(c, a);
    b = flush_in(c, b);
    if (is_nan(a) || is_nan(b)) {
        if (is_snan(a) || is_snan(b) || signal_quiet_nan)
            c.fpscr |= FPSCR_IOC;
        return 3;
    }
    return a == b ? 0 : (a < b ? 1 : 2);
}

namespace {
unsigned recip_estimate(unsigned a) {
    a = a * 2 + 1;
    const unsigned b = (1u << 19) / a;
    return (b + 1) / 2;
}
unsigned rsqrt_estimate(unsigned a) {
    if (a < 256)
        a = a * 2 + 1;
    else {
        a = (a >> 1) << 1;
        a = (a + 1) * 2;
    }
    unsigned b = 512;
    while (static_cast<uint64_t>(a) * (b + 1) * (b + 1) < (1ull << 28))
        ++b;
    return (b + 1) / 2;
}
} // namespace

float neon_frecpe(Core &c, float a) {
    a = flush_in(c, a);
    const uint32_t u = bits_of(a);
    const uint32_t sign = u & 0x80000000u;
    uint32_t exp = (u >> 23) & 0xFF, frac = u & 0x7FFFFF;
    if (is_nan(a))
        return nan_pick(c, is_snan(a), quiet(a));
    if (is_inf(a))
        return from_bits<float>(sign);
    if (is_zero(a)) {
        c.fpscr |= FPSCR_DZC;
        return from_bits<float>(sign | 0x7F800000u);
    }
    if (exp == 0 && (frac & 0x400000) == 0) {
        // Too small: the reciprocal overflows
        c.fpscr |= FPSCR_OFC | FPSCR_IXC;
        return from_bits<float>(sign | 0x7F800000u);
    }
    if ((c.fpscr & FPSCR_FZ) && exp >= 253) {
        c.fpscr |= FPSCR_UFC;
        return from_bits<float>(sign);
    }
    if (exp == 0) {
        // Scale the denormal
        if (frac & 0x400000) {
            frac = (frac << 1) & 0x7FFFFF;
            exp = static_cast<uint32_t>(-1);
        } else {
            frac = (frac << 2) & 0x7FFFFF;
            exp = static_cast<uint32_t>(-2);
        }
    }
    const unsigned scaled = 0x100 | (frac >> 15);
    int result_exp = 253 - static_cast<int>(exp);
    const unsigned estimate = recip_estimate(scaled);
    uint32_t fraction = (estimate & 0xFF) << 15;
    if (result_exp == 0)
        fraction = 0x400000 | (fraction >> 1);
    else if (result_exp == -1) {
        fraction = 0x200000 | (fraction >> 2);
        result_exp = 0;
    }
    return from_bits<float>(sign | static_cast<uint32_t>(result_exp & 0xFF) << 23 | fraction);
}

float neon_frsqrte(Core &c, float a) {
    a = flush_in(c, a);
    const uint32_t u = bits_of(a);
    const uint32_t sign = u & 0x80000000u;
    uint32_t exp = (u >> 23) & 0xFF, frac = u & 0x7FFFFF;
    if (is_nan(a))
        return nan_pick(c, is_snan(a), quiet(a));
    if (is_zero(a)) {
        c.fpscr |= FPSCR_DZC;
        return from_bits<float>(sign | 0x7F800000u);
    }
    if (sign) {
        c.fpscr |= FPSCR_IOC;
        return default_nan<float>();
    }
    if (is_inf(a))
        return 0.0f;
    if (exp == 0) {
        while (!(frac & 0x400000)) {
            frac = (frac << 1) & 0x7FFFFF;
            exp = exp - 1;
        }
        frac = (frac << 1) & 0x7FFFFF;
        exp = exp - 1;
    }
    unsigned scaled;
    if ((exp & 1) == 0)
        scaled = 0x100 | (frac >> 15);
    else
        scaled = 0x80 | (frac >> 16);
    const int result_exp = (380 - static_cast<int>(exp)) / 2;
    const unsigned estimate = rsqrt_estimate(scaled);
    return from_bits<float>(static_cast<uint32_t>(result_exp & 0xFF) << 23 | (estimate & 0xFF) << 15);
}

float neon_frecps(Core &c, float a, float b) {
    a = flush_in(c, a);
    b = flush_in(c, b);
    if (is_nan(a) || is_nan(b))
        return nan2(c, a, b);
    if ((is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b)))
        return 2.0f;
    return arith(c, SUB, 2.0f, arith(c, MUL, a, b));
}

float neon_frsqrts(Core &c, float a, float b) {
    a = flush_in(c, a);
    b = flush_in(c, b);
    if (is_nan(a) || is_nan(b))
        return nan2(c, a, b);
    if ((is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b)))
        return 1.5f;
    const float p = arith(c, MUL, a, b);
    const float s = arith(c, SUB, 3.0f, p);
    // The halving is exact unless the result is denormal
    return from_bits<float>(bits_of(s)) == s && !is_nan(s) ? arith(c, MUL, s, 0.5f) : s;
}

uint32_t neon_f2i(Core &c, float a, bool is_signed, unsigned fbits) {
    a = flush_in(c, a);
    if (is_nan(a)) {
        c.fpscr |= FPSCR_IOC;
        return 0;
    }
    double x = std::ldexp(static_cast<double>(a), static_cast<int>(fbits));
    const double r = std::trunc(x);
    const double lo = is_signed ? -2147483648.0 : 0.0;
    const double hi = is_signed ? 2147483648.0 : 4294967296.0;
    if (r >= hi) {
        c.fpscr |= FPSCR_IOC;
        return is_signed ? 0x7FFFFFFFu : 0xFFFFFFFFu;
    }
    if (r < lo) {
        c.fpscr |= FPSCR_IOC;
        return is_signed ? 0x80000000u : 0u;
    }
    if (r != x)
        c.fpscr |= FPSCR_IXC;
    return is_signed ? static_cast<uint32_t>(static_cast<int32_t>(r)) : static_cast<uint32_t>(r);
}

float neon_i2f(Core &c, uint32_t v, bool is_signed, unsigned fbits) {
    const double exact = std::ldexp(is_signed ? static_cast<double>(static_cast<int32_t>(v)) : static_cast<double>(v), -static_cast<int>(fbits));
    float r = static_cast<float>(exact);
    if (static_cast<double>(r) != exact)
        c.fpscr |= FPSCR_IXC;
    if ((c.fpscr & FPSCR_FZ) && is_denormal(r)) {
        c.fpscr |= FPSCR_UFC;
        r = from_bits<float>(bits_of(r) & 0x80000000u);
    }
    return r;
}

uint32_t neon_urecpe(uint32_t a) {
    if (!(a & 0x80000000u))
        return 0xFFFFFFFFu;
    return (recip_estimate(a >> 23) & 0x1FF) << 23;
}

uint32_t neon_ursqrte(uint32_t a) {
    if ((a & 0xC0000000u) == 0)
        return 0xFFFFFFFFu;
    return (rsqrt_estimate(a >> 23) & 0x1FF) << 23;
}

} // namespace interp
