// Advanced SIMD (NEON) for the interpreter: the data processing instructions and the loads and
// stores of vectors and structures.
//
// The registers are 32 D registers as bytes in Core::v. A Q register is the two D registers that
// follow each other, so the lanes of a Q operation are the lanes of 16 bytes in a row. Every
// handler reads its operands into local copies first, so that a destination that overlaps a source
// is not a problem.

#include "alu.h"
#include "core.h"
#include "decode.h"
#include "fp.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

namespace interp {
namespace {

using i128 = __int128;
constexpr uint32_t FPSCR_QC = 1u << 27;

template <typename T>
T ldl(const uint8_t *p, unsigned k) {
    T v;
    std::memcpy(&v, p + k * sizeof(T), sizeof(T));
    return v;
}
template <typename T>
void stl(uint8_t *p, unsigned k, T v) {
    std::memcpy(p + k * sizeof(T), &v, sizeof(T));
}

template <typename F>
void by_type(unsigned size, bool u, F &&f) {
    switch (size | (u ? 4u : 0u)) {
    case 0: f(int8_t{}); break;
    case 1: f(int16_t{}); break;
    case 2: f(int32_t{}); break;
    case 3: f(int64_t{}); break;
    case 4: f(uint8_t{}); break;
    case 5: f(uint16_t{}); break;
    case 6: f(uint32_t{}); break;
    default: f(uint64_t{}); break;
    }
}

template <typename T>
T sat(Core &c, i128 v) {
    constexpr i128 lo = std::numeric_limits<T>::min(), hi = std::numeric_limits<T>::max();
    if (v < lo) {
        c.fpscr |= FPSCR_QC;
        return std::numeric_limits<T>::min();
    }
    if (v > hi) {
        c.fpscr |= FPSCR_QC;
        return std::numeric_limits<T>::max();
    }
    return static_cast<T>(v);
}

// A shift of a lane by a signed amount (negative is to the right), as VSHL by register does it
template <typename T>
T shift_lane(Core &c, T a, int shift, bool round, bool saturate) {
    constexpr int bits = sizeof(T) * 8;
    const i128 v = a;
    if (shift >= 0) {
        if (shift >= bits) {
            if (saturate && a != 0)
                return sat<T>(c, std::is_signed_v<T> ? (a < 0 ? i128(std::numeric_limits<T>::min()) - 1 : i128(std::numeric_limits<T>::max()) + 1) : i128(std::numeric_limits<T>::max()) + 1);
            return 0;
        }
        const i128 r = v * (static_cast<i128>(1) << shift);
        if (saturate)
            return sat<T>(c, r);
        return static_cast<T>(r);
    }
    const int s = -shift;
    i128 r;
    if (s > 100)
        r = round ? 0 : (v < 0 ? -1 : 0);
    else {
        r = v;
        if (round)
            r += static_cast<i128>(1) << (s - 1);
        r >>= s;
    }
    return static_cast<T>(r);
}

struct Ops {
    Core &c;
    const Inst &i;
    unsigned size;
    bool u, q;
    unsigned nb; // bytes in an operand
    alignas(16) uint8_t A[16] = {}, B[16] = {}, D[16] = {}, O[16] = {};

    Ops(Core &core, const Inst &inst)
        : c(core)
        , i(inst)
        , size(inst.aux & 3)
        , u((inst.aux >> 2) & 1)
        , q((inst.aux >> 3) & 1)
        , nb(q ? 16 : 8) {
    }
    void load_n() { std::memcpy(A, c.v.b + i.rn * 8, nb); }
    void load_m() { std::memcpy(B, c.v.b + i.rm * 8, nb); }
    void load_d() { std::memcpy(D, c.v.b + i.rd * 8, nb); }
    void store(unsigned bytes) { std::memcpy(c.v.b + i.rd * 8, O, bytes); }
    void store() { store(nb); }
};

// The 3 registers of the same length

template <typename T>
void int_3same(Ops &o) {
    using U = std::make_unsigned_t<T>;
    constexpr unsigned bits = sizeof(T) * 8;
    const unsigned lanes = o.nb / sizeof(T);
    const unsigned sub = o.i.sub;
    Core &c = o.c;
    for (unsigned k = 0; k < lanes; ++k) {
        const T a = ldl<T>(o.A, k), b = ldl<T>(o.B, k), d = ldl<T>(o.D, k);
        T r = 0;
        switch (sub) {
        case 0: r = static_cast<T>((static_cast<i128>(a) + b) >> 1); break; // VHADD
        case 1: r = sat<T>(c, static_cast<i128>(a) + b); break; // VQADD
        case 2: r = static_cast<T>((static_cast<i128>(a) + b + 1) >> 1); break; // VRHADD
        case 4: r = static_cast<T>((static_cast<i128>(a) - b) >> 1); break; // VHSUB
        case 5: r = sat<T>(c, static_cast<i128>(a) - b); break; // VQSUB
        case 6: r = a > b ? static_cast<T>(~T{ 0 }) : T{ 0 }; break; // VCGT
        case 7: r = a >= b ? static_cast<T>(~T{ 0 }) : T{ 0 }; break; // VCGE
        case 8: r = shift_lane<T>(c, b, static_cast<int8_t>(static_cast<uint8_t>(a)), false, false); break; // VSHL
        case 9: r = shift_lane<T>(c, b, static_cast<int8_t>(static_cast<uint8_t>(a)), false, true); break; // VQSHL
        case 10: r = shift_lane<T>(c, b, static_cast<int8_t>(static_cast<uint8_t>(a)), true, false); break; // VRSHL
        case 11: r = shift_lane<T>(c, b, static_cast<int8_t>(static_cast<uint8_t>(a)), true, true); break; // VQRSHL
        case 12: r = std::max(a, b); break; // VMAX
        case 13: r = std::min(a, b); break; // VMIN
        case 14: r = static_cast<T>(a > b ? static_cast<i128>(a) - b : static_cast<i128>(b) - a); break; // VABD
        case 15: r = static_cast<T>(d + static_cast<T>(a > b ? static_cast<i128>(a) - b : static_cast<i128>(b) - a)); break; // VABA
        case 16: r = static_cast<T>(static_cast<U>(a) + static_cast<U>(b)); break; // VADD
        case 17: r = static_cast<T>(static_cast<U>(a) - static_cast<U>(b)); break; // VSUB
        case 18: r = (a & b) ? static_cast<T>(~T{ 0 }) : T{ 0 }; break; // VTST
        case 19: r = a == b ? static_cast<T>(~T{ 0 }) : T{ 0 }; break; // VCEQ
        case 20: r = static_cast<T>(static_cast<U>(d) + static_cast<U>(static_cast<U>(a) * static_cast<U>(b))); break; // VMLA
        case 21: r = static_cast<T>(static_cast<U>(d) - static_cast<U>(static_cast<U>(a) * static_cast<U>(b))); break; // VMLS
        case 22: r = static_cast<T>(static_cast<U>(static_cast<U>(a) * static_cast<U>(b))); break; // VMUL
        case 23: { // VQDMULH
            const i128 p = 2 * static_cast<i128>(a) * b;
            r = sat<T>(c, p >> bits);
            break;
        }
        case 24: { // VQRDMULH
            const i128 p = 2 * static_cast<i128>(a) * b + (static_cast<i128>(1) << (bits - 1));
            r = sat<T>(c, p >> bits);
            break;
        }
        }
        stl<T>(o.O, k, r);
    }
}

template <typename T>
void int_pairwise(Ops &o) {
    const unsigned lanes = o.nb / sizeof(T);
    const unsigned half = lanes / 2;
    for (unsigned k = 0; k < half; ++k) {
        T a0 = ldl<T>(o.A, 2 * k), a1 = ldl<T>(o.A, 2 * k + 1);
        T b0 = ldl<T>(o.B, 2 * k), b1 = ldl<T>(o.B, 2 * k + 1);
        T ra, rb;
        switch (o.i.sub) {
        case 30: ra = std::max(a0, a1), rb = std::max(b0, b1); break;
        case 31: ra = std::min(a0, a1), rb = std::min(b0, b1); break;
        default:
            ra = static_cast<T>(static_cast<std::make_unsigned_t<T>>(a0) + static_cast<std::make_unsigned_t<T>>(a1));
            rb = static_cast<T>(static_cast<std::make_unsigned_t<T>>(b0) + static_cast<std::make_unsigned_t<T>>(b1));
            break;
        }
        stl<T>(o.O, k, ra);
        stl<T>(o.O, half + k, rb);
    }
}

uint8_t pmul8(uint8_t a, uint8_t b) {
    unsigned r = 0;
    for (int k = 0; k < 8; ++k)
        if ((b >> k) & 1)
            r ^= static_cast<unsigned>(a) << k;
    return static_cast<uint8_t>(r);
}

// The sub codes of the 3 same operations that are not integer lane operations
enum : uint8_t {
    SM_AND = 40,
    SM_BIC,
    SM_ORR,
    SM_ORN,
    SM_EOR,
    SM_BSL,
    SM_BIT,
    SM_BIF,
    SM_PMUL,
    SM_FADD,
    SM_FSUB,
    SM_FMUL,
    SM_FMLA,
    SM_FMLS,
    SM_FABD,
    SM_FPADD,
    SM_FMAX,
    SM_FMIN,
    SM_FPMAX,
    SM_FPMIN,
    SM_FCEQ,
    SM_FCGE,
    SM_FCGT,
    SM_FACGE,
    SM_FACGT,
    SM_FRECPS,
    SM_FRSQRTS,
    SM_FFMA,
    SM_FFMS,
};

void h_3same(Core &c, const Inst &i) {
    Ops o(c, i);
    o.load_n();
    o.load_m();
    o.load_d();
    const unsigned sub = i.sub;
    if (sub >= SM_AND && sub <= SM_BIF) {
        for (unsigned k = 0; k < o.nb / 8; ++k) {
            const uint64_t n = ldl<uint64_t>(o.A, k), m = ldl<uint64_t>(o.B, k), d = ldl<uint64_t>(o.D, k);
            uint64_t r = 0;
            switch (sub) {
            case SM_AND: r = n & m; break;
            case SM_BIC: r = n & ~m; break;
            case SM_ORR: r = n | m; break;
            case SM_ORN: r = n | ~m; break;
            case SM_EOR: r = n ^ m; break;
            case SM_BSL: r = (n & d) | (m & ~d); break;
            case SM_BIT: r = (n & m) | (d & ~m); break;
            default: r = (d & m) | (n & ~m); break;
            }
            stl<uint64_t>(o.O, k, r);
        }
    } else if (sub == SM_PMUL) {
        for (unsigned k = 0; k < o.nb; ++k)
            o.O[k] = pmul8(o.A[k], o.B[k]);
    } else if (sub >= SM_FADD) {
        StdFp std_fp(c);
        const unsigned lanes = o.nb / 4;
        auto F = [&](const uint8_t *p, unsigned k) { return ldl<float>(p, k); };
        if (sub == SM_FPADD || sub == SM_FPMAX || sub == SM_FPMIN) {
            const unsigned half = lanes / 2;
            for (unsigned k = 0; k < half; ++k) {
                float ra, rb;
                const float a0 = F(o.A, 2 * k), a1 = F(o.A, 2 * k + 1), b0 = F(o.B, 2 * k), b1 = F(o.B, 2 * k + 1);
                if (sub == SM_FPADD)
                    ra = neon_fadd(c, a0, a1), rb = neon_fadd(c, b0, b1);
                else
                    ra = neon_fmax(c, a0, a1, sub == SM_FPMIN), rb = neon_fmax(c, b0, b1, sub == SM_FPMIN);
                stl<float>(o.O, k, ra);
                stl<float>(o.O, half + k, rb);
            }
        } else {
            for (unsigned k = 0; k < lanes; ++k) {
                const float a = F(o.A, k), b = F(o.B, k), d = F(o.D, k);
                float r = 0;
                uint32_t mask = 0;
                bool is_mask = false;
                switch (sub) {
                case SM_FADD: r = neon_fadd(c, a, b); break;
                case SM_FSUB: r = neon_fsub(c, a, b); break;
                case SM_FMUL: r = neon_fmul(c, a, b); break;
                case SM_FMLA: r = neon_fadd(c, d, neon_fmul(c, a, b)); break;
                case SM_FMLS: r = neon_fadd(c, d, std::bit_cast<float>(std::bit_cast<uint32_t>(neon_fmul(c, a, b)) ^ 0x80000000u)); break;
                case SM_FABD: r = std::bit_cast<float>(std::bit_cast<uint32_t>(neon_fsub(c, a, b)) & 0x7FFFFFFFu); break;
                case SM_FMAX: r = neon_fmax(c, a, b, false); break;
                case SM_FMIN: r = neon_fmax(c, a, b, true); break;
                case SM_FCEQ: is_mask = true; mask = neon_fcmp(c, a, b, false) == 0 ? ~0u : 0; break;
                case SM_FCGE: {
                    is_mask = true;
                    const int r2 = neon_fcmp(c, a, b, true);
                    mask = (r2 == 0 || r2 == 2) ? ~0u : 0;
                    break;
                }
                case SM_FCGT: is_mask = true; mask = neon_fcmp(c, a, b, true) == 2 ? ~0u : 0; break;
                case SM_FACGE: {
                    is_mask = true;
                    const int r2 = neon_fcmp(c, std::bit_cast<float>(std::bit_cast<uint32_t>(a) & 0x7FFFFFFFu), std::bit_cast<float>(std::bit_cast<uint32_t>(b) & 0x7FFFFFFFu), true);
                    mask = (r2 == 0 || r2 == 2) ? ~0u : 0;
                    break;
                }
                case SM_FACGT: {
                    is_mask = true;
                    const int r2 = neon_fcmp(c, std::bit_cast<float>(std::bit_cast<uint32_t>(a) & 0x7FFFFFFFu), std::bit_cast<float>(std::bit_cast<uint32_t>(b) & 0x7FFFFFFFu), true);
                    mask = r2 == 2 ? ~0u : 0;
                    break;
                }
                case SM_FRECPS: r = neon_frecps(c, a, b); break;
                case SM_FRSQRTS: r = neon_frsqrts(c, a, b); break;
                default: r = a; break;
                }
                if (is_mask)
                    stl<uint32_t>(o.O, k, mask);
                else
                    stl<float>(o.O, k, r);
            }
        }
    } else if (sub == 30 || sub == 31 || sub == 32) {
        by_type(o.size, o.u, [&](auto t) { int_pairwise<decltype(t)>(o); });
    } else {
        by_type(o.size, o.u, [&](auto t) { int_3same<decltype(t)>(o); });
    }
    o.store();
}

// Three registers of different lengths. aux has the size of the narrow lanes.
template <typename T, typename W>
void diff_ops(Ops &o) {
    const unsigned lanes = 8 / sizeof(T);
    constexpr unsigned bits = sizeof(T) * 8;
    Core &c = o.c;
    for (unsigned k = 0; k < lanes; ++k) {
        const i128 n = ldl<T>(o.A, k), m = ldl<T>(o.B, k);
        const W qn = ldl<W>(o.A, k);
        const W d = ldl<W>(o.D, k);
        W r = 0;
        switch (o.i.sub) {
        case 0: r = static_cast<W>(n + m); break; // VADDL
        case 1: r = static_cast<W>(static_cast<i128>(qn) + m); break; // VADDW
        case 2: r = static_cast<W>(n - m); break; // VSUBL
        case 3: r = static_cast<W>(static_cast<i128>(qn) - m); break; // VSUBW
        case 5: r = static_cast<W>(d + static_cast<W>(n > m ? n - m : m - n)); break; // VABAL
        case 7: r = static_cast<W>(n > m ? n - m : m - n); break; // VABDL
        case 8: r = static_cast<W>(d + static_cast<W>(n * m)); break; // VMLAL
        case 10: r = static_cast<W>(d - static_cast<W>(n * m)); break; // VMLSL
        case 9:
        case 11: { // VQDMLAL, VQDMLSL
            using S = std::make_signed_t<W>;
            const S prod = sat<S>(c, 2 * n * m);
            const i128 base = static_cast<S>(d);
            r = static_cast<W>(sat<S>(c, o.i.sub == 9 ? base + prod : base - prod));
            break;
        }
        case 12: r = static_cast<W>(n * m); break; // VMULL
        case 13: r = static_cast<W>(sat<std::make_signed_t<W>>(c, 2 * n * m)); break; // VQDMULL
        default: break;
        }
        (void)bits;
        stl<W>(o.O, k, r);
    }
}

template <typename T, typename W>
void diff_narrow(Ops &o) {
    // T is the narrow type, the sources are two Q registers of W lanes
    const unsigned lanes = 8 / sizeof(T);
    constexpr unsigned bits = sizeof(T) * 8;
    const bool round = o.u;
    for (unsigned k = 0; k < lanes; ++k) {
        const std::make_unsigned_t<W> qn = ldl<W>(o.A, k), qm = ldl<W>(o.B, k);
        std::make_unsigned_t<W> r = o.i.sub == 4 ? qn + qm : qn - qm;
        if (round)
            r += static_cast<std::make_unsigned_t<W>>(1) << (bits - 1);
        stl<T>(o.O, k, static_cast<T>(r >> bits));
    }
}

void h_3diff(Core &c, const Inst &i) {
    Ops o(c, i);
    const unsigned sub = i.sub;
    // The operands of the long forms are D registers, the first one is a Q register for the wide forms
    if (sub == 4 || sub == 6) {
        o.nb = 16;
        o.load_n();
        o.load_m();
        switch (o.size) {
        case 0: diff_narrow<uint8_t, uint16_t>(o); break;
        case 1: diff_narrow<uint16_t, uint32_t>(o); break;
        default: diff_narrow<uint32_t, uint64_t>(o); break;
        }
        o.store(8);
        return;
    }
    o.nb = (sub == 1 || sub == 3) ? 16 : 8;
    o.load_n();
    o.nb = 8;
    o.load_m();
    o.nb = 16;
    o.load_d();
    if (sub == 14) {
        for (unsigned k = 0; k < 8; ++k) {
            // VMULL.P8: the 16 bit carry-less product
            unsigned r = 0;
            for (int b = 0; b < 8; ++b)
                if ((o.B[k] >> b) & 1)
                    r ^= static_cast<unsigned>(o.A[k]) << b;
            stl<uint16_t>(o.O, k, static_cast<uint16_t>(r));
        }
    } else {
        by_type(o.size, o.u, [&](auto t) {
            using T = decltype(t);
            if constexpr (sizeof(T) < 8) {
                using W = std::conditional_t<std::is_signed_v<T>, std::make_signed_t<typename std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>, std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>;
                diff_ops<T, W>(o);
            }
        });
    }
    o.store(16);
}

// Two registers and a scalar. The scalar is in rm, the lane in imm.
template <typename T>
void scalar_ops(Ops &o) {
    using U = std::make_unsigned_t<T>;
    constexpr unsigned bits = sizeof(T) * 8;
    const unsigned lanes = o.nb / sizeof(T);
    const T s = ldl<T>(o.B, o.i.imm);
    Core &c = o.c;
    for (unsigned k = 0; k < lanes; ++k) {
        const T a = ldl<T>(o.A, k), d = ldl<T>(o.D, k);
        T r = 0;
        switch (o.i.sub) {
        case 0: r = static_cast<T>(static_cast<U>(d) + static_cast<U>(static_cast<U>(a) * static_cast<U>(s))); break;
        case 4: r = static_cast<T>(static_cast<U>(d) - static_cast<U>(static_cast<U>(a) * static_cast<U>(s))); break;
        case 8: r = static_cast<T>(static_cast<U>(static_cast<U>(a) * static_cast<U>(s))); break;
        case 12: r = sat<T>(c, (2 * static_cast<i128>(a) * s) >> bits); break;
        case 13: r = sat<T>(c, (2 * static_cast<i128>(a) * s + (static_cast<i128>(1) << (bits - 1))) >> bits); break;
        }
        stl<T>(o.O, k, r);
    }
}

template <typename T, typename W>
void scalar_long(Ops &o) {
    const unsigned lanes = 8 / sizeof(T);
    const i128 s = ldl<T>(o.B, o.i.imm);
    Core &c = o.c;
    for (unsigned k = 0; k < lanes; ++k) {
        const i128 a = ldl<T>(o.A, k);
        const W d = ldl<W>(o.D, k);
        W r = 0;
        switch (o.i.sub) {
        case 2: r = static_cast<W>(d + static_cast<W>(a * s)); break;
        case 6: r = static_cast<W>(d - static_cast<W>(a * s)); break;
        case 10: r = static_cast<W>(a * s); break;
        case 3:
        case 7: {
            using S = std::make_signed_t<W>;
            const S prod = sat<S>(c, 2 * a * s);
            const i128 base = static_cast<S>(d);
            r = static_cast<W>(sat<S>(c, o.i.sub == 3 ? base + prod : base - prod));
            break;
        }
        case 11: r = static_cast<W>(sat<std::make_signed_t<W>>(c, 2 * a * s)); break;
        }
        stl<W>(o.O, k, r);
    }
}

void h_scalar(Core &c, const Inst &i) {
    Ops o(c, i);
    o.load_n();
    o.nb = 8;
    o.load_m();
    o.nb = o.q ? 16 : 8;
    o.load_d();
    const unsigned sub = i.sub;
    const bool is_long = sub == 2 || sub == 3 || sub == 6 || sub == 7 || sub == 10 || sub == 11;
    if (is_long) {
        o.nb = 8;
        o.load_n();
        o.nb = 16;
        o.load_d();
        if (o.size == 1) {
            if (o.u)
                scalar_long<uint16_t, uint32_t>(o);
            else
                scalar_long<int16_t, int32_t>(o);
        } else {
            if (o.u)
                scalar_long<uint32_t, uint64_t>(o);
            else
                scalar_long<int32_t, int64_t>(o);
        }
        o.store(16);
        return;
    }
    if (sub == 1 || sub == 5 || sub == 9) {
        StdFp std_fp(c);
        const float s = ldl<float>(o.B, i.imm);
        for (unsigned k = 0; k < o.nb / 4; ++k) {
            const float a = ldl<float>(o.A, k), d = ldl<float>(o.D, k);
            float p = neon_fmul(c, a, s), r;
            if (sub == 9)
                r = p;
            else if (sub == 1)
                r = neon_fadd(c, d, p);
            else
                r = neon_fadd(c, d, std::bit_cast<float>(std::bit_cast<uint32_t>(p) ^ 0x80000000u));
            stl<float>(o.O, k, r);
        }
    } else if (o.size == 1) {
        scalar_ops<int16_t>(o);
    } else {
        scalar_ops<int32_t>(o);
    }
    o.store();
}

// Shifts by an immediate. sub is the opcode, imm the shift, size the size of the lanes (those of
// the destination for the narrowing forms and of the source for the others), aux bit 4 is bit 6 of
// the instruction.

template <typename T>
void shift_ops(Ops &o) {
    using U = std::make_unsigned_t<T>;
    constexpr unsigned bits = sizeof(T) * 8;
    const unsigned lanes = o.nb / sizeof(T);
    const int sh = static_cast<int>(o.i.imm);
    Core &c = o.c;
    for (unsigned k = 0; k < lanes; ++k) {
        const T m = ldl<T>(o.B, k), d = ldl<T>(o.D, k);
        const i128 v = m;
        T r = 0;
        const U um = static_cast<U>(m);
        switch (o.i.sub) {
        case 0: r = static_cast<T>(v >> sh); break; // VSHR (the right shift of a lane value)
        case 1: r = static_cast<T>(d + static_cast<T>(v >> sh)); break;
        case 2: r = static_cast<T>((v + (static_cast<i128>(1) << (sh - 1))) >> sh); break;
        case 3: r = static_cast<T>(d + static_cast<T>((v + (static_cast<i128>(1) << (sh - 1))) >> sh)); break;
        case 4: { // VSRI
            const U mask = sh >= static_cast<int>(bits) ? U{ 0 } : static_cast<U>(static_cast<U>(~U{ 0 }) >> sh);
            const U shifted = sh >= static_cast<int>(bits) ? U{ 0 } : static_cast<U>(um >> sh);
            r = static_cast<T>((static_cast<U>(d) & ~mask) | (shifted & mask));
            break;
        }
        case 5: // VSHL
            r = static_cast<T>(static_cast<U>(um << sh));
            break;
        case 15: { // VSLI
            const U mask = static_cast<U>(static_cast<U>(~U{ 0 }) << sh);
            r = static_cast<T>((static_cast<U>(d) & ~mask) | (static_cast<U>(um << sh) & mask));
            break;
        }
        case 6: { // VQSHLU: signed input, unsigned result
            using S = std::make_signed_t<T>;
            const i128 x = static_cast<S>(m) * (static_cast<i128>(1) << sh);
            r = static_cast<T>(sat<U>(c, x));
            break;
        }
        case 7: r = sat<T>(c, v * (static_cast<i128>(1) << sh)); break; // VQSHL
        }
        stl<T>(o.O, k, r);
    }
}

template <typename N, typename W>
void shift_narrow(Ops &o) {
    // Q source lanes of W, D result lanes of N
    const unsigned lanes = 8 / sizeof(N);
    const int sh = static_cast<int>(o.i.imm);
    const bool round = (o.i.aux >> 4) & 1;
    Core &c = o.c;
    const unsigned kind = o.i.sub; // 8 or 9
    for (unsigned k = 0; k < lanes; ++k) {
        // The source is signed for the saturating narrowing that doesn't ask for unsigned
        i128 v;
        const bool src_signed = (kind == 8 && o.u) || (kind == 9 && !o.u);
        const W raw = ldl<W>(o.B, k);
        v = src_signed ? static_cast<i128>(static_cast<std::make_signed_t<W>>(raw)) : static_cast<i128>(raw);
        if (round)
            v += static_cast<i128>(1) << (sh - 1);
        v >>= sh;
        N r;
        if (kind == 8 && !o.u)
            r = static_cast<N>(v);
        else if (kind == 8)
            r = sat<std::make_unsigned_t<N>>(c, v);
        else if (o.u)
            r = sat<std::make_unsigned_t<N>>(c, v);
        else
            r = static_cast<N>(sat<std::make_signed_t<N>>(c, v));
        stl<N>(o.O, k, r);
    }
}

void h_shift(Core &c, const Inst &i) {
    Ops o(c, i);
    o.load_m();
    o.load_d();
    const unsigned sub = i.sub;
    if (sub == 8 || sub == 9) {
        o.nb = 16;
        o.load_m();
        switch (o.size) {
        case 0: shift_narrow<uint8_t, uint16_t>(o); break;
        case 1: shift_narrow<uint16_t, uint32_t>(o); break;
        default: shift_narrow<uint32_t, uint64_t>(o); break;
        }
        o.store(8);
        return;
    }
    if (sub == 10) { // VSHLL and VMOVL
        o.nb = 8;
        o.load_m();
        const int sh = static_cast<int>(i.imm);
        by_type(o.size, o.u, [&](auto t) {
            using T = decltype(t);
            if constexpr (sizeof(T) < 8) {
                using W = std::conditional_t<std::is_signed_v<T>, std::make_signed_t<typename std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>, std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>;
                for (unsigned k = 0; k < 8 / sizeof(T); ++k)
                    stl<W>(o.O, k, static_cast<W>(static_cast<std::make_unsigned_t<W>>(static_cast<W>(ldl<T>(o.B, k))) << sh));
            }
        });
        o.store(16);
        return;
    }
    if (sub == 14 || sub == 15 + 1) {
        // VCVT with fixed point, the lanes are 32 bit
        StdFp std_fp(c);
        for (unsigned k = 0; k < o.nb / 4; ++k) {
            if (sub == 14)
                stl<float>(o.O, k, neon_i2f(c, ldl<uint32_t>(o.B, k), !o.u, i.imm));
            else
                stl<uint32_t>(o.O, k, neon_f2i(c, ldl<float>(o.B, k), !o.u, i.imm));
        }
        o.store();
        return;
    }
    by_type(o.size, o.u, [&](auto t) { shift_ops<decltype(t)>(o); });
    o.store();
}

// One register and a modified immediate: sub is 0 for a move, 1 for ORR and 2 for BIC. The
// expanded immediate is in imm and aux, the register in rd and Q in rn.
void h_imm(Core &c, const Inst &i) {
    const uint64_t imm = i.imm | (static_cast<uint64_t>(i.aux) << 32);
    const unsigned n = i.rn ? 2 : 1;
    for (unsigned k = 0; k < n; ++k) {
        uint64_t &d = c.v.d[i.rd + k];
        switch (i.sub) {
        case 0: d = imm; break;
        case 1: d |= imm; break;
        default: d &= ~imm; break;
        }
    }
}

// Two registers, miscellaneous
enum : uint8_t {
    M_REV64,
    M_REV32,
    M_REV16,
    M_PADDL,
    M_PADAL,
    M_CLS,
    M_CLZ,
    M_CNT,
    M_MVN,
    M_QABS,
    M_QNEG,
    M_CGT0,
    M_CGE0,
    M_CEQ0,
    M_CLE0,
    M_CLT0,
    M_ABS,
    M_NEG,
    M_SWP,
    M_TRN,
    M_UZP,
    M_ZIP,
    M_MOVN,
    M_QMOVUN,
    M_QMOVN,
    M_SHLL,
    M_CVT_H2S,
    M_CVT_S2H,
    M_RECPE,
    M_RSQRTE,
    M_CVT_FI,
};

template <typename T>
void misc_lane(Ops &o) {
    using U = std::make_unsigned_t<T>;
    constexpr unsigned bits = sizeof(T) * 8;
    const unsigned lanes = o.nb / sizeof(T);
    Core &c = o.c;
    const bool fl = (o.i.aux >> 4) & 1;
    for (unsigned k = 0; k < lanes; ++k) {
        const T m = ldl<T>(o.B, k);
        T r = 0;
        switch (o.i.sub) {
        case M_CLS: {
            const U x = static_cast<U>(m ^ static_cast<T>(m >> (bits - 1)));
            r = static_cast<T>(static_cast<unsigned>(std::countl_zero(x)) - 1);
            break;
        }
        case M_CLZ: r = static_cast<T>(std::countl_zero(static_cast<U>(m))); break;
        case M_CNT: r = static_cast<T>(std::popcount(static_cast<U>(m))); break;
        case M_MVN: r = static_cast<T>(~m); break;
        case M_QABS: r = sat<T>(c, m < 0 ? -static_cast<i128>(m) : static_cast<i128>(m)); break;
        case M_QNEG: r = sat<T>(c, -static_cast<i128>(m)); break;
        case M_CGT0: r = m > 0 ? static_cast<T>(~T{ 0 }) : T{ 0 }; break;
        case M_CGE0: r = m >= 0 ? static_cast<T>(~T{ 0 }) : T{ 0 }; break;
        case M_CEQ0: r = m == 0 ? static_cast<T>(~T{ 0 }) : T{ 0 }; break;
        case M_CLE0: r = m <= 0 ? static_cast<T>(~T{ 0 }) : T{ 0 }; break;
        case M_CLT0: r = m < 0 ? static_cast<T>(~T{ 0 }) : T{ 0 }; break;
        case M_ABS: r = m < 0 ? static_cast<T>(U{ 0 } - static_cast<U>(m)) : m; break;
        case M_NEG: r = static_cast<T>(U{ 0 } - static_cast<U>(m)); break;
        }
        (void)fl;
        stl<T>(o.O, k, r);
    }
}

template <typename T, typename W>
void misc_pairwise(Ops &o) {
    // Adds pairs of lanes into wide lanes, per D register
    const unsigned dregs = o.nb / 8;
    const bool acc = o.i.sub == M_PADAL;
    for (unsigned r = 0; r < dregs; ++r) {
        for (unsigned k = 0; k < 4 / sizeof(T); ++k) {
            const W a = static_cast<W>(ldl<T>(o.B + r * 8, 2 * k));
            const W b = static_cast<W>(ldl<T>(o.B + r * 8, 2 * k + 1));
            W s = static_cast<W>(a + b);
            if (acc)
                s = static_cast<W>(s + ldl<W>(o.D + r * 8, k));
            stl<W>(o.O + r * 8, k, s);
        }
    }
}

void h_misc(Core &c, const Inst &i) {
    Ops o(c, i);
    o.load_m();
    o.load_d();
    const unsigned sub = i.sub;
    const bool fl = (i.aux >> 4) & 1;
    switch (sub) {
    case M_REV64:
    case M_REV32:
    case M_REV16: {
        const unsigned esz = 1u << o.size;
        const unsigned cont = sub == M_REV64 ? 8 : (sub == M_REV32 ? 4 : 2);
        const unsigned per = cont / esz;
        for (unsigned b = 0; b < o.nb; b += esz) {
            const unsigned idx = b / esz;
            const unsigned group = idx / per * per, within = idx % per;
            std::memcpy(o.O + (group + (per - 1 - within)) * esz, o.B + b, esz);
        }
        break;
    }
    case M_PADDL:
    case M_PADAL:
        by_type(o.size, o.u, [&](auto t) {
            using T = decltype(t);
            if constexpr (sizeof(T) < 8) {
                using W = std::conditional_t<std::is_signed_v<T>, std::make_signed_t<typename std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>, std::conditional_t<sizeof(T) == 1, uint16_t, std::conditional_t<sizeof(T) == 2, uint32_t, uint64_t>>>;
                misc_pairwise<T, W>(o);
            }
        });
        break;
    case M_ABS:
    case M_NEG:
    case M_CGT0:
    case M_CGE0:
    case M_CEQ0:
    case M_CLE0:
    case M_CLT0:
        if (fl) {
            StdFp std_fp(c);
            for (unsigned k = 0; k < o.nb / 4; ++k) {
                const float m = ldl<float>(o.B, k);
                const uint32_t bitsv = std::bit_cast<uint32_t>(m);
                uint32_t r = 0;
                if (sub == M_ABS)
                    r = bitsv & 0x7FFFFFFFu;
                else if (sub == M_NEG)
                    r = bitsv ^ 0x80000000u;
                else {
                    const int cmp = neon_fcmp(c, m, 0.0f, sub != M_CEQ0);
                    bool t = false;
                    switch (sub) {
                    case M_CGT0: t = cmp == 2; break;
                    case M_CGE0: t = cmp == 2 || cmp == 0; break;
                    case M_CEQ0: t = cmp == 0; break;
                    case M_CLE0: t = cmp == 1 || cmp == 0; break;
                    default: t = cmp == 1; break;
                    }
                    r = t ? ~0u : 0;
                }
                stl<uint32_t>(o.O, k, r);
            }
        } else {
            by_type(o.size, false, [&](auto t) { misc_lane<decltype(t)>(o); });
        }
        break;
    case M_CLS:
    case M_CLZ:
    case M_CNT:
    case M_MVN:
    case M_QABS:
    case M_QNEG:
        by_type(o.size, false, [&](auto t) { misc_lane<decltype(t)>(o); });
        break;
    case M_SWP: {
        uint8_t X[16], Y[16];
        std::memcpy(X, c.v.b + i.rd * 8, o.nb);
        std::memcpy(Y, c.v.b + i.rm * 8, o.nb);
        std::memcpy(c.v.b + i.rd * 8, Y, o.nb);
        std::memcpy(c.v.b + i.rm * 8, X, o.nb);
        return;
    }
    case M_TRN:
    case M_UZP:
    case M_ZIP: {
        // Both registers are read and written
        const unsigned esz = 1u << o.size;
        const unsigned lanes = o.nb / esz;
        uint8_t X[16], Y[16];
        std::memcpy(X, o.D, o.nb);
        std::memcpy(Y, o.B, o.nb);
        uint8_t RX[16], RY[16];
        auto cp = [&](uint8_t *dst, unsigned di, const uint8_t *src, unsigned si) { std::memcpy(dst + di * esz, src + si * esz, esz); };
        for (unsigned k = 0; k < lanes; ++k) {
            if (sub == M_TRN) {
                if (k % 2 == 0) {
                    cp(RX, k, X, k);
                    cp(RX, k + 1, Y, k);
                    cp(RY, k, X, k + 1);
                    cp(RY, k + 1, Y, k + 1);
                }
            } else if (sub == M_ZIP) {
                // The concatenation of the pairs, low half to X
                const unsigned idx = k;
                const unsigned half = lanes / 2;
                // lane k of the zipped sequence x0 y0 x1 y1 ...
                if (idx < half) {
                    cp(RX, 2 * idx, X, idx);
                    cp(RX, 2 * idx + 1, Y, idx);
                } else {
                    cp(RY, 2 * (idx - half), X, idx);
                    cp(RY, 2 * (idx - half) + 1, Y, idx);
                }
            } else {
                // UZP: the even lanes of x then y into X, the odd ones into Y
                const unsigned half = lanes / 2;
                if (k < half) {
                    cp(RX, k, X, 2 * k);
                    cp(RY, k, X, 2 * k + 1);
                } else {
                    cp(RX, k, Y, 2 * (k - half));
                    cp(RY, k, Y, 2 * (k - half) + 1);
                }
            }
        }
        std::memcpy(c.v.b + i.rd * 8, RX, o.nb);
        std::memcpy(c.v.b + i.rm * 8, RY, o.nb);
        return;
    }
    case M_MOVN:
    case M_QMOVUN:
    case M_QMOVN: {
        o.nb = 16;
        o.load_m();
        auto run = [&](auto nt, auto wt) {
            using N = decltype(nt);
            using W = decltype(wt);
            for (unsigned k = 0; k < 8 / sizeof(N); ++k) {
                const W raw = ldl<W>(o.B, k);
                N r;
                if (sub == M_MOVN)
                    r = static_cast<N>(raw);
                else if (sub == M_QMOVUN)
                    r = sat<N>(c, static_cast<i128>(static_cast<std::make_signed_t<W>>(raw)));
                else if (o.u)
                    r = sat<N>(c, static_cast<i128>(raw));
                else
                    r = sat<N>(c, static_cast<i128>(static_cast<std::make_signed_t<W>>(raw)));
                stl<N>(o.O, k, r);
            }
        };
        // aux bit 3 is not Q here, bit 2 is for unsigned
        if (sub == M_MOVN) {
            switch (o.size) {
            case 0: run(uint8_t{}, uint16_t{}); break;
            case 1: run(uint16_t{}, uint32_t{}); break;
            default: run(uint32_t{}, uint64_t{}); break;
            }
        } else if (sub == M_QMOVUN) {
            switch (o.size) {
            case 0: run(uint8_t{}, int16_t{}); break;
            case 1: run(uint16_t{}, int32_t{}); break;
            default: run(uint32_t{}, int64_t{}); break;
            }
        } else if (o.u) {
            switch (o.size) {
            case 0: run(uint8_t{}, uint16_t{}); break;
            case 1: run(uint16_t{}, uint32_t{}); break;
            default: run(uint32_t{}, uint64_t{}); break;
            }
        } else {
            switch (o.size) {
            case 0: run(int8_t{}, int16_t{}); break;
            case 1: run(int16_t{}, int32_t{}); break;
            default: run(int32_t{}, int64_t{}); break;
            }
        }
        o.store(8);
        return;
    }
    case M_SHLL: {
        o.nb = 8;
        o.load_m();
        const unsigned esz = 1u << o.size;
        for (unsigned k = 0; k < 8 / esz; ++k) {
            switch (o.size) {
            case 0: stl<uint16_t>(o.O, k, static_cast<uint16_t>(ldl<uint8_t>(o.B, k)) << 8); break;
            case 1: stl<uint32_t>(o.O, k, static_cast<uint32_t>(ldl<uint16_t>(o.B, k)) << 16); break;
            default: stl<uint64_t>(o.O, k, static_cast<uint64_t>(ldl<uint32_t>(o.B, k)) << 32); break;
            }
        }
        o.store(16);
        return;
    }
    case M_CVT_H2S: { // VCVT.F32.F16 q, d
        StdFp std_fp(c);
        o.nb = 8;
        o.load_m();
        for (unsigned k = 0; k < 4; ++k)
            stl<uint32_t>(o.O, k, neon_f16_to_f32(c, ldl<uint16_t>(o.B, k)));
        o.store(16);
        return;
    }
    case M_CVT_S2H: { // VCVT.F16.F32 d, q
        StdFp std_fp(c);
        o.nb = 16;
        o.load_m();
        for (unsigned k = 0; k < 4; ++k)
            stl<uint16_t>(o.O, k, neon_f32_to_f16(c, ldl<float>(o.B, k)));
        o.store(8);
        return;
    }
    case M_RECPE:
    case M_RSQRTE: {
        StdFp std_fp(c);
        for (unsigned k = 0; k < o.nb / 4; ++k) {
            if (fl) {
                const float m = ldl<float>(o.B, k);
                stl<float>(o.O, k, sub == M_RECPE ? neon_frecpe(c, m) : neon_frsqrte(c, m));
            } else {
                const uint32_t m = ldl<uint32_t>(o.B, k);
                stl<uint32_t>(o.O, k, sub == M_RECPE ? neon_urecpe(m) : neon_ursqrte(m));
            }
        }
        break;
    }
    case M_CVT_FI: {
        StdFp std_fp(c);
        // size holds the op: 0 and 1 to float, 2 and 3 to integer
        for (unsigned k = 0; k < o.nb / 4; ++k) {
            const uint32_t m = ldl<uint32_t>(o.B, k);
            switch (i.imm) {
            case 0: stl<float>(o.O, k, neon_i2f(c, m, true, 0)); break;
            case 1: stl<float>(o.O, k, neon_i2f(c, m, false, 0)); break;
            case 2: stl<uint32_t>(o.O, k, neon_f2i(c, std::bit_cast<float>(m), true, 0)); break;
            default: stl<uint32_t>(o.O, k, neon_f2i(c, std::bit_cast<float>(m), false, 0)); break;
            }
        }
        break;
    }
    }
    o.store();
}

// VEXT: imm is the byte offset
void h_ext(Core &c, const Inst &i) {
    Ops o(c, i);
    o.load_n();
    o.load_m();
    uint8_t cat[32];
    std::memcpy(cat, o.A, o.nb);
    std::memcpy(cat + o.nb, o.B, o.nb);
    std::memcpy(o.O, cat + i.imm, o.nb);
    o.store();
}

// VTBL and VTBX. imm is the number of registers of the table, aux bit 0 is for VTBX.
void h_tbl(Core &c, const Inst &i) {
    uint8_t table[32];
    const unsigned len = i.imm;
    for (unsigned k = 0; k < len; ++k)
        std::memcpy(table + k * 8, c.v.b + ((i.rn + k) & 31) * 8, 8);
    uint8_t idx[8], out[8];
    std::memcpy(idx, c.v.b + i.rm * 8, 8);
    std::memcpy(out, c.v.b + i.rd * 8, 8);
    for (unsigned k = 0; k < 8; ++k) {
        if (idx[k] < len * 8)
            out[k] = table[idx[k]];
        else if (!(i.aux & 1))
            out[k] = 0;
    }
    std::memcpy(c.v.b + i.rd * 8, out, 8);
}

// VDUP from a scalar: sub is the size in bytes, imm the lane, rn the source register, aux the number of D registers
void h_dup_scalar(Core &c, const Inst &i) {
    uint8_t v[4];
    std::memcpy(v, c.v.b + i.rn * 8 + i.imm * i.sub, i.sub);
    for (unsigned r = 0; r < i.aux; ++r) {
        uint8_t *d = c.v.b + (i.rd + r) * 8;
        for (unsigned k = 0; k < 8 / i.sub; ++k)
            std::memcpy(d + k * i.sub, v, i.sub);
    }
}

// Loads and stores of vectors and structures.
//
// The decoder gives: rn = base register, rm = the index register (15 for no write back), rd = first D
// register, sub = the kind, aux = flags, imm = the details. The kinds are
//   0 multiple structures, 1 single lane, 2 all lanes (load only).
// For a multiple structures transfer, imm holds n (the number of the registers of a structure, 1 to
// 4), the number of the repeated registers is in the high bits, and the step.

void h_vldst(Core &c, const Inst &i) {
    const bool load = i.aux & 1;
    const unsigned n = (i.imm >> 0) & 7;     // structure size 1 to 4
    const unsigned regs = (i.imm >> 3) & 7;  // registers per structure element (multiple form)
    const unsigned inc = (i.imm >> 6) & 3;   // 1 or 2
    const unsigned esz = 1u << ((i.imm >> 8) & 3);
    const unsigned index = (i.imm >> 10) & 7;
    const uint32_t base = c.r[i.rn];
    uint32_t transfer = 0;

    auto reg_bytes = [&](unsigned r) { return c.v.b + (((i.rd + r) & 31) * 8); };

    if (i.sub == 0 && n == 1) {
        // VLD1 and VST1 are the registers one after the other
        transfer = 8 * regs;
        uint8_t buf[32];
        if (!load) {
            for (unsigned r = 0; r < regs; ++r)
                std::memcpy(buf + 8 * r, reg_bytes(r), 8);
            if (!c.write_bytes(base, buf, transfer))
                return;
        } else {
            if (!c.read_bytes(base, buf, transfer))
                return;
            for (unsigned r = 0; r < regs; ++r)
                std::memcpy(reg_bytes(r), buf + 8 * r, 8);
        }
    } else if (i.sub == 0) {
        // The memory holds, for each group of registers, the elements of the structure one after the other
        const unsigned elems = 8 / esz;
        transfer = 8 * n * regs;
        uint8_t buf[8 * 4 * 4];
        auto place = [&](bool to_regs) {
            unsigned off = 0;
            for (unsigned r = 0; r < regs; ++r) {
                for (unsigned e = 0; e < elems; ++e) {
                    for (unsigned s = 0; s < n; ++s) {
                        uint8_t *reg = reg_bytes(r + s * inc) + e * esz;
                        if (to_regs)
                            std::memcpy(reg, buf + off, esz);
                        else
                            std::memcpy(buf + off, reg, esz);
                        off += esz;
                    }
                }
            }
        };
        if (!load) {
            place(false);
            if (!c.write_bytes(base, buf, transfer))
                return;
        } else {
            if (!c.read_bytes(base, buf, transfer))
                return;
            place(true);
        }
    } else if (i.sub == 1) {
        transfer = n * esz;
        uint8_t buf[16];
        if (!load) {
            for (unsigned s = 0; s < n; ++s)
                std::memcpy(buf + s * esz, reg_bytes(s * inc) + index * esz, esz);
            if (!c.write_bytes(base, buf, transfer))
                return;
        } else {
            if (!c.read_bytes(base, buf, transfer))
                return;
            for (unsigned s = 0; s < n; ++s)
                std::memcpy(reg_bytes(s * inc) + index * esz, buf + s * esz, esz);
        }
    } else {
        // All lanes: the same element in every lane of the registers
        transfer = n * esz;
        uint8_t buf[16];
        if (!c.read_bytes(base, buf, transfer))
            return;
        const unsigned count = n == 1 ? regs : n;
        for (unsigned s = 0; s < count; ++s) {
            uint8_t *d = reg_bytes(s * inc);
            const uint8_t *src = buf + (n == 1 ? 0 : s) * esz;
            for (unsigned e = 0; e < 8 / esz; ++e)
                std::memcpy(d + e * esz, src, esz);
        }
    }
    if (i.rm != 15) {
        const uint32_t rm = c.r[i.rm];
        c.r[i.rn] = base + (i.rm == 13 ? transfer : rm);
    }
}

} // namespace

// The decoder

namespace {

uint8_t vd_of(uint32_t w) { return static_cast<uint8_t>((bit(w, 22) << 4) | bits(w, 15, 12)); }
uint8_t vn_of(uint32_t w) { return static_cast<uint8_t>((bit(w, 7) << 4) | bits(w, 19, 16)); }
uint8_t vm_of(uint32_t w) { return static_cast<uint8_t>((bit(w, 5) << 4) | bits(w, 3, 0)); }

uint32_t pack(unsigned size, bool u, bool q, bool x = false) {
    return size | (u ? 4u : 0u) | (q ? 8u : 0u) | (x ? 16u : 0u);
}

bool decode_3same(uint32_t w, Inst &i) {
    const bool u = bit(w, 24), q = bit(w, 6), b = bit(w, 4);
    const unsigned a = bits(w, 11, 8), size = bits(w, 21, 20);
    i.rd = vd_of(w);
    i.rn = vn_of(w);
    i.rm = vm_of(w);
    i.aux = pack(size, u, q);
    i.fn = h_3same;
    if (q && ((i.rd | i.rn | i.rm) & 1))
        return false;
    auto sz3_ok = [&] { return size != 3; };
    switch (a) {
    case 0:
        if (!sz3_ok() && !b)
            return false;
        i.sub = b ? 1 : 0;
        return true;
    case 1:
        if (b) {
            if (!u) {
                static const uint8_t t[] = { SM_AND, SM_BIC, SM_ORR, SM_ORN };
                i.sub = t[size];
            } else {
                static const uint8_t t[] = { SM_EOR, SM_BSL, SM_BIT, SM_BIF };
                i.sub = t[size];
            }
            return true;
        }
        i.sub = 2;
        return sz3_ok();
    case 2:
        if (!b && !sz3_ok())
            return false;
        i.sub = b ? 5 : 4;
        return true;
    case 3:
        i.sub = b ? 7 : 6;
        return sz3_ok();
    case 4:
        i.sub = b ? 9 : 8;
        // The shift amount is Vn, and the value is Vm
        return true;
    case 5:
        i.sub = b ? 11 : 10;
        return true;
    case 6:
        i.sub = b ? 13 : 12;
        return sz3_ok();
    case 7:
        i.sub = b ? 15 : 14;
        return sz3_ok() && (b ? true : true);
    case 8:
        if (!b) {
            i.sub = u ? 17 : 16;
            return true;
        }
        if (!sz3_ok())
            return false;
        i.sub = u ? 19 : 18;
        return true;
    case 9:
        if (!sz3_ok())
            return false;
        if (!b) {
            i.sub = u ? 21 : 20;
            return true;
        }
        if (u) {
            if (size != 0)
                return false;
            i.sub = SM_PMUL;
            return true;
        }
        i.sub = 22;
        return true;
    case 10:
        if (q || !sz3_ok())
            return false;
        i.sub = b ? 31 : 30;
        return true;
    case 11:
        if (!b) {
            if (size == 0 || size == 3)
                return false;
            i.sub = u ? 24 : 23;
            i.aux = pack(size, false, q); // always signed
            return true;
        }
        if (u || q || !sz3_ok())
            return false;
        i.sub = 32;
        return true;
    case 12:
        if (!b || u || bit(w, 20))
            return false;
        i.sub = bit(w, 21) ? SM_FFMS : SM_FFMA;
        // VFMA and VFMS are not in the Cortex-A9. They are done like the multiply and add that rounds once.
        return false;
    case 13: {
        if (bit(w, 20))
            return false;
        const bool v = bit(w, 21);
        if (!b) {
            if (!u)
                i.sub = v ? SM_FSUB : SM_FADD;
            else {
                if (q && !v)
                    return false;
                i.sub = v ? SM_FABD : SM_FPADD;
                if (!v && q)
                    return false;
            }
        } else {
            if (!u)
                i.sub = v ? SM_FMLS : SM_FMLA;
            else {
                if (v)
                    return false;
                i.sub = SM_FMUL;
            }
        }
        return true;
    }
    case 14: {
        if (bit(w, 20))
            return false;
        const bool v = bit(w, 21);
        if (!b) {
            if (!u) {
                if (v)
                    return false;
                i.sub = SM_FCEQ;
            } else
                i.sub = v ? SM_FCGT : SM_FCGE;
        } else {
            if (!u)
                return false;
            i.sub = v ? SM_FACGT : SM_FACGE;
        }
        return true;
    }
    case 15: {
        if (bit(w, 20))
            return false;
        const bool v = bit(w, 21);
        if (!b) {
            if (!u)
                i.sub = v ? SM_FMIN : SM_FMAX;
            else {
                if (q)
                    return false;
                i.sub = v ? SM_FPMIN : SM_FPMAX;
            }
        } else {
            if (u)
                return false;
            i.sub = v ? SM_FRSQRTS : SM_FRECPS;
        }
        return true;
    }
    }
    return false;
}

bool decode_3diff(uint32_t w, Inst &i) {
    const bool u = bit(w, 24);
    const unsigned op = bits(w, 11, 8), size = bits(w, 21, 20);
    if (op > 14)
        return false;
    i.rd = vd_of(w);
    i.rn = vn_of(w);
    i.rm = vm_of(w);
    i.sub = static_cast<uint8_t>(op);
    i.aux = pack(size, u, false);
    i.fn = h_3diff;
    if (op == 14) {
        if (u || size != 0)
            return false;
    } else if (size == 3) {
        return false;
    }
    if ((op == 9 || op == 11 || op == 13) && (u || size == 0))
        return false;
    // The narrowing ones have Q sources and the wide ones a Q first operand
    if (op == 4 || op == 6) {
        i.sub = static_cast<uint8_t>(op);
        if ((i.rn | i.rm) & 1)
            return false;
    } else {
        if (i.rd & 1)
            return false;
        if ((op == 1 || op == 3) && (i.rn & 1))
            return false;
    }
    return true;
}

bool decode_scalar(uint32_t w, Inst &i) {
    const unsigned op = bits(w, 11, 8), size = bits(w, 21, 20);
    const bool b24 = bit(w, 24);
    if (size == 0 || size == 3)
        return false;
    const bool is_long = op == 2 || op == 3 || op == 6 || op == 7 || op == 10 || op == 11;
    const bool q = !is_long && b24;
    if (!is_long && op != 0 && op != 1 && op != 4 && op != 5 && op != 8 && op != 9 && op != 12 && op != 13)
        return false;
    if (op == 1 || op == 5 || op == 9) {
        if (size != 2)
            return false;
    }
    i.rd = vd_of(w);
    i.rn = vn_of(w);
    if (size == 1) {
        i.rm = static_cast<uint8_t>(bits(w, 2, 0));
        i.imm = (bit(w, 5) << 1) | bit(w, 3);
    } else {
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        i.imm = bit(w, 5);
    }
    i.sub = static_cast<uint8_t>(op);
    i.aux = pack(size, b24, q);
    if (is_long) {
        if ((op == 3 || op == 7 || op == 11) && b24)
            return false;
        if (i.rd & 1)
            return false;
    } else if (q && ((i.rd | i.rn) & 1)) {
        return false;
    }
    i.fn = h_scalar;
    return true;
}

bool decode_shift(uint32_t w, Inst &i) {
    const bool u = bit(w, 24), l = bit(w, 7), q = bit(w, 6);
    const unsigned op = bits(w, 11, 8);
    const unsigned imm7 = (l << 6) | bits(w, 21, 16);
    unsigned size;
    if (imm7 >> 6)
        size = 3;
    else if (imm7 >> 5)
        size = 2;
    else if (imm7 >> 4)
        size = 1;
    else if (imm7 >> 3)
        size = 0;
    else
        return false;
    const unsigned esize = 8u << size;
    const unsigned right = 2 * esize - imm7;
    const unsigned left = imm7 - esize;
    i.rd = vd_of(w);
    i.rm = vm_of(w);
    i.rn = 0;
    i.fn = h_shift;
    i.aux = pack(size, u, q, bit(w, 6));
    switch (op) {
    case 0: case 1: case 2: case 3:
        i.sub = static_cast<uint8_t>(op);
        i.imm = right;
        break;
    case 4:
        if (!u)
            return false;
        i.sub = 4;
        i.imm = right;
        break;
    case 5:
        i.sub = u ? 15 : 5;
        i.imm = left;
        break;
    case 6:
        if (!u)
            return false;
        i.sub = 6;
        i.imm = left;
        break;
    case 7:
        i.sub = 7;
        i.imm = left;
        break;
    case 8:
    case 9:
        if (l || q) {
            // For these, bit 6 selects rounding and not Q
            if (l)
                return false;
        }
        i.sub = static_cast<uint8_t>(op);
        i.imm = right;
        i.aux = pack(size, u, false, bit(w, 6));
        if (i.rm & 1)
            return false;
        return !(i.rd & 0) && size != 3;
    case 10:
        if (l || q)
            return false;
        i.sub = 10;
        i.imm = left;
        i.aux = pack(size, u, false);
        return !(i.rd & 1) && size != 3;
    case 14:
    case 15:
        if (!bit(w, 21) || l)
            return false;
        i.sub = static_cast<uint8_t>(op == 14 ? 14 : 16);
        i.imm = 64 - bits(w, 21, 16);
        i.aux = pack(2, u, q);
        break;
    default:
        return false;
    }
    if (op < 8 || op >= 14) {
        if (q && ((i.rd | i.rm) & 1))
            return false;
    }
    return true;
}

bool decode_modimm(uint32_t w, Inst &i) {
    const unsigned cmode = bits(w, 11, 8);
    const bool op = bit(w, 5), q = bit(w, 6);
    const uint32_t imm8 = (bit(w, 24) << 7) | (bits(w, 18, 16) << 4) | bits(w, 3, 0);
    uint64_t imm;
    unsigned kind = 0;
    switch (cmode >> 1) {
    case 0: imm = imm8; imm |= imm << 32; break;
    case 1: imm = static_cast<uint64_t>(imm8) << 8; imm |= imm << 32; break;
    case 2: imm = static_cast<uint64_t>(imm8) << 16; imm |= imm << 32; break;
    case 3: imm = static_cast<uint64_t>(imm8) << 24; imm |= imm << 32; break;
    case 4: imm = imm8; imm |= imm << 16; imm |= imm << 32; break;
    case 5: imm = static_cast<uint64_t>(imm8) << 8; imm |= imm << 16; imm |= imm << 32; break;
    case 6:
        if (!(cmode & 1))
            imm = (static_cast<uint64_t>(imm8) << 8) | 0xFF;
        else
            imm = (static_cast<uint64_t>(imm8) << 16) | 0xFFFF;
        imm |= imm << 32;
        break;
    default:
        if (!(cmode & 1)) {
            if (!op) {
                imm = imm8;
                imm *= 0x0101010101010101ull;
            } else {
                imm = 0;
                for (int k = 0; k < 8; ++k)
                    if ((imm8 >> k) & 1)
                        imm |= 0xFFull << (k * 8);
            }
        } else {
            if (op)
                return false;
            const uint32_t f = ((imm8 & 0x80) << 24) | ((imm8 & 0x40) ? 0x3E000000u : 0x40000000u) | ((imm8 & 0x3F) << 19);
            imm = f | (static_cast<uint64_t>(f) << 32);
        }
        break;
    }
    // The operation
    if (cmode < 12 || cmode == 12 || cmode == 13) {
        if (!op) {
            if ((cmode & 1) && cmode < 12)
                kind = 1; // ORR
            else
                kind = 0;
        } else {
            if ((cmode & 1) && cmode < 12)
                kind = 2; // BIC
            else {
                kind = 0;
                imm = ~imm;
            }
        }
    } else {
        kind = 0;
    }
    if (q && (vd_of(w) & 1))
        return false;
    i.sub = static_cast<uint8_t>(kind);
    i.rd = vd_of(w);
    i.rn = q;
    i.imm = static_cast<uint32_t>(imm);
    i.aux = static_cast<uint32_t>(imm >> 32);
    i.fn = h_imm;
    return true;
}

bool decode_misc(uint32_t w, Inst &i) {
    const unsigned size = bits(w, 19, 18), opa = bits(w, 17, 16), opb = bits(w, 10, 7);
    const bool q = bit(w, 6);
    i.rd = vd_of(w);
    i.rm = vm_of(w);
    i.rn = 0;
    i.fn = h_misc;
    unsigned u = 0;
    bool fl = false;
    unsigned sub;
    bool dq = q; // D or Q operands
    switch (opa) {
    case 0:
        switch (opb) {
        case 0: sub = M_REV64; if (size == 3) return false; break;
        case 1: sub = M_REV32; if (size > 1) return false; break;
        case 2: sub = M_REV16; if (size != 0) return false; break;
        case 4: case 5: sub = M_PADDL; u = opb & 1; if (size == 3) return false; break;
        case 8: sub = M_CLS; if (size == 3) return false; break;
        case 9: sub = M_CLZ; if (size == 3) return false; break;
        case 10: sub = M_CNT; if (size != 0) return false; break;
        case 11: sub = M_MVN; if (size != 0) return false; break;
        case 12: case 13: sub = M_PADAL; u = opb & 1; if (size == 3) return false; break;
        case 14: sub = M_QABS; if (size == 3) return false; break;
        case 15: sub = M_QNEG; if (size == 3) return false; break;
        default: return false;
        }
        break;
    case 1: {
        fl = bit(w, 10);
        switch (opb & 7) {
        case 0: sub = M_CGT0; break;
        case 1: sub = M_CGE0; break;
        case 2: sub = M_CEQ0; break;
        case 3: sub = M_CLE0; break;
        case 4: sub = M_CLT0; break;
        case 6: sub = M_ABS; break;
        case 7: sub = M_NEG; break;
        default: return false;
        }
        if (fl ? size != 2 : size == 3)
            return false;
        break;
    }
    case 2:
        switch (opb) {
        case 0: sub = M_SWP; if (size != 0) return false; break;
        case 1: sub = M_TRN; if (size == 3) return false; break;
        case 2: sub = M_UZP; if (size == 3 || (!q && size == 2)) return false; break;
        case 3: sub = M_ZIP; if (size == 3 || (!q && size == 2)) return false; break;
        case 4:
            if (size == 3)
                return false;
            sub = q ? M_QMOVUN : M_MOVN;
            dq = false;
            if (i.rm & 1)
                return false;
            i.aux = pack(size, false, false);
            i.sub = static_cast<uint8_t>(sub);
            return !(false);
        case 5:
            if (size == 3)
                return false;
            sub = M_QMOVN;
            if (i.rm & 1)
                return false;
            i.aux = pack(size, q, false);
            i.sub = static_cast<uint8_t>(sub);
            return true;
        case 6:
            if (q || size == 3)
                return false;
            sub = M_SHLL;
            if (i.rd & 1)
                return false;
            i.aux = pack(size, false, false);
            i.sub = static_cast<uint8_t>(sub);
            return true;
        case 12:
            if (size != 1 || q)
                return false;
            i.sub = M_CVT_S2H;
            i.aux = pack(size, false, false);
            return !(i.rm & 1);
        case 14:
            if (size != 1 || q)
                return false;
            i.sub = M_CVT_H2S;
            i.aux = pack(size, false, false);
            return !(i.rd & 1);
        default:
            return false;
        }
        break;
    case 3:
        switch (opb) {
        case 8: case 10: sub = M_RECPE; fl = opb & 2; break;
        case 9: case 11: sub = M_RSQRTE; fl = opb & 2; break;
        case 12: case 13: case 14: case 15:
            sub = M_CVT_FI;
            i.imm = opb & 3;
            if (size != 2)
                return false;
            break;
        default: return false;
        }
        if (sub != M_CVT_FI && size != 2)
            return false;
        break;
    default:
        return false;
    }
    if (dq && ((i.rd | i.rm) & 1))
        return false;
    i.sub = static_cast<uint8_t>(sub);
    i.aux = pack(size, u, q, fl);
    return true;
}

bool decode_vldst(uint32_t w, Inst &i) {
    const bool l = bit(w, 21);
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rm = static_cast<uint8_t>(bits(w, 3, 0));
    i.rd = vd_of(w);
    i.aux = l;
    i.fn = h_vldst;
    if (!bit(w, 23)) {
        const unsigned type = bits(w, 11, 8), size = bits(w, 7, 6);
        if (size == 3 && false)
            return false;
        unsigned n, regs, inc;
        switch (type) {
        case 7: n = 1; regs = 1; inc = 1; break;
        case 10: n = 1; regs = 2; inc = 1; break;
        case 6: n = 1; regs = 3; inc = 1; break;
        case 2: n = 1; regs = 4; inc = 1; break;
        case 8: n = 2; regs = 1; inc = 1; break;
        case 9: n = 2; regs = 1; inc = 2; break;
        case 3: n = 2; regs = 2; inc = 2; break;
        case 4: n = 3; regs = 1; inc = 1; break;
        case 5: n = 3; regs = 1; inc = 2; break;
        case 0: n = 4; regs = 1; inc = 1; break;
        case 1: n = 4; regs = 1; inc = 2; break;
        default: return false;
        }
        if (n == 1 && (type == 7 && bit(w, 5))) {
            // alignment bit that isn't allowed
        }
        if (size == 3 && n != 1)
            return false;
        i.sub = 0;
        // For a structure of n elements the registers are d, d + inc, ... ; with the two registers
        // forms (VLD2 type 3) the second pair follows at d + 2.
        i.imm = n | (regs << 3) | (inc << 6) | (size << 8);
        if (n == 1) {
            // VLD1: consecutive registers
            i.imm = 1 | (regs << 3) | (1 << 6) | (size << 8);
            i.sub = 0;
        }
        return true;
    }
    const unsigned size = bits(w, 11, 10), n = bits(w, 9, 8) + 1;
    if (size == 3) {
        if (!l)
            return false;
        // All lanes
        unsigned sz = bits(w, 7, 6);
        const bool t = bit(w, 5);
        if (sz == 3) {
            if (n != 4)
                return false;
            sz = 2;
        }
        unsigned regs = 1;
        if (n == 1) {
            if (sz == 3 && false)
                return false;
            regs = t ? 2 : 1;
        }
        i.sub = 2;
        i.imm = n | (regs << 3) | ((n == 1 ? 1u : (t ? 2u : 1u)) << 6) | (sz << 8);
        if (n == 1)
            i.imm = n | (regs << 3) | (1u << 6) | (sz << 8);
        if (n == 3 && bit(w, 4))
            return false;
        return true;
    }
    i.sub = 1;
    unsigned index, inc = 1;
    if (size == 0)
        index = bits(w, 7, 5);
    else if (size == 1) {
        index = bits(w, 7, 6);
        inc = bit(w, 5) ? 2 : 1;
    } else {
        index = bit(w, 7);
        inc = bit(w, 6) ? 2 : 1;
        if (bit(w, 5) && false)
            return false;
    }
    i.imm = n | (1u << 3) | (inc << 6) | (size << 8) | (index << 10);
    return true;
}

} // namespace

bool decode_neon(uint32_t w, bool, Inst &i) {
    i.cond = 14;
    if (bits(w, 27, 24) == 4)
        return decode_vldst(w, i);
    // Data processing
    if (!bit(w, 23))
        return decode_3same(w, i);
    if (bit(w, 4)) {
        if (bits(w, 21, 19) == 0 && !bit(w, 7))
            return decode_modimm(w, i);
        return decode_shift(w, i);
    }
    if (bits(w, 21, 20) == 3) {
        if (!bit(w, 24)) {
            // VEXT
            const bool q = bit(w, 6);
            const unsigned imm = bits(w, 11, 8);
            if (!q && imm >= 8)
                return false;
            i.rd = vd_of(w);
            i.rn = vn_of(w);
            i.rm = vm_of(w);
            if (q && ((i.rd | i.rn | i.rm) & 1))
                return false;
            i.imm = imm;
            i.aux = pack(0, false, q);
            i.fn = h_ext;
            return true;
        }
        const unsigned b = bits(w, 11, 8);
        if ((b & 0xC) == 0x8) {
            // VTBL and VTBX
            if (bit(w, 6) && false)
                return false;
            i.rd = vd_of(w);
            i.rn = vn_of(w);
            i.rm = vm_of(w);
            i.imm = bits(w, 9, 8) + 1;
            i.aux = bit(w, 6);
            i.fn = h_tbl;
            if (i.rn + i.imm > 32)
                return false;
            return !bit(w, 7) || true;
        }
        if (b == 0xC && !bit(w, 7)) {
            // VDUP of a scalar
            const unsigned imm4 = bits(w, 19, 16);
            const bool q = bit(w, 6);
            i.rd = vd_of(w);
            i.rn = vm_of(w);
            if (imm4 & 1) {
                i.sub = 1;
                i.imm = imm4 >> 1;
            } else if (imm4 & 2) {
                i.sub = 2;
                i.imm = imm4 >> 2;
            } else if (imm4 & 4) {
                i.sub = 4;
                i.imm = imm4 >> 3;
            } else {
                return false;
            }
            if (q && (i.rd & 1))
                return false;
            i.aux = q ? 2 : 1;
            i.fn = h_dup_scalar;
            return true;
        }
        if ((b & 0x8) == 0)
            return decode_misc(w, i);
        return false;
    }
    if (!bit(w, 6))
        return decode_3diff(w, i);
    return decode_scalar(w, i);
}

} // namespace interp
