// Vita3K emulator project
// Copyright (C) 2026 Vita3K team
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation; either version 2 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along
// with this program; if not, write to the Free Software Foundation, Inc.,
// 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

// Runs the decoded blocks

#include "alu.h"
#include "core.h"

#include <bit>
#include <cstring>
#include <mutex>

// Threaded dispatch needs the labels as values extension of GCC and Clang
#if defined(__GNUC__) || defined(__clang__)
#define INTERP_THREADED 1
#else
#define INTERP_THREADED 0
#endif

namespace interp {

namespace {

constexpr uint32_t N_BIT = 1u << 31;
constexpr uint32_t Z_BIT = 1u << 30;
constexpr uint32_t C_BIT = 1u << 29;
constexpr uint32_t V_BIT = 1u << 28;

inline void set_nz(Core &c, uint32_t result) {
    c.nzcv = (c.nzcv & (C_BIT | V_BIT)) | (result & N_BIT) | (result == 0 ? Z_BIT : 0);
}

inline void set_nzcv(Core &c, uint32_t result, uint32_t carry, uint32_t overflow) {
    c.nzcv = (result & N_BIT) | (result == 0 ? Z_BIT : 0) | (carry ? C_BIT : 0) | (overflow ? V_BIT : 0);
}

inline int32_t s16_lo(uint32_t v) {
    return static_cast<int16_t>(v);
}

inline int32_t s16_hi(uint32_t v) {
    return static_cast<int16_t>(v >> 16);
}

// The result of a data processing instruction. Gives false for a test, which writes nothing.
inline bool dp_compute(Core &c, uint32_t opcode, uint32_t a, uint32_t b, uint32_t carry_out, bool s, uint32_t &res) {
    const uint32_t carry_in = (c.nzcv >> 29) & 1;
    CarryResult ar{};
    bool arithmetic = false;
    bool write = true;
    switch (opcode) {
    case 0: res = a & b; break; // AND
    case 1: res = a ^ b; break; // EOR
    case 2: ar = add_with_carry(a, ~b, 1); arithmetic = true; break; // SUB
    case 3: ar = add_with_carry(b, ~a, 1); arithmetic = true; break; // RSB
    case 4: ar = add_with_carry(a, b, 0); arithmetic = true; break; // ADD
    case 5: ar = add_with_carry(a, b, carry_in); arithmetic = true; break; // ADC
    case 6: ar = add_with_carry(a, ~b, carry_in); arithmetic = true; break; // SBC
    case 7: ar = add_with_carry(b, ~a, carry_in); arithmetic = true; break; // RSC
    case 8: res = a & b; write = false; break; // TST
    case 9: res = a ^ b; write = false; break; // TEQ
    case 10: ar = add_with_carry(a, ~b, 1); arithmetic = true; write = false; break; // CMP
    case 11: ar = add_with_carry(a, b, 0); arithmetic = true; write = false; break; // CMN
    case 12: res = a | b; break; // ORR
    case 13: res = b; break; // MOV
    case 14: res = a & ~b; break; // BIC
    case 15: res = ~b; break; // MVN
    default: res = a | ~b; break; // ORN
    }
    if (arithmetic) {
        res = ar.value;
        if (s)
            set_nzcv(c, res, ar.carry, ar.overflow);
    } else if (s) {
        set_nzcv(c, res, carry_out, (c.nzcv >> 28) & 1);
    }
    return write;
}

inline uint32_t reg_offset(Core &c, const Inst &i) {
    if (!(i.aux & LS_REG))
        return i.imm;
    uint32_t carry = (c.nzcv >> 29) & 1;
    return shift_c(c.r[i.rm], (i.aux >> LS_SHIFT_SHIFT) & 7, i.imm, carry);
}

// SWP and SWPB, as a compare and swap that goes on until nothing wrote the address meanwhile
bool do_swap(Core &c, const Inst &i) {
    const uint32_t addr = c.r[i.rn];
    const uint32_t size = i.sub == LS_SWP ? 4 : 1;
    const uint32_t value = i.sub == LS_SWP ? c.r[i.rm] : (c.r[i.rm] & 0xFF);
    for (;;) {
        uint64_t old = 0;
        if (!c.read_bytes(addr, &old, size))
            return false;
        if (c.host.cas(c.host.ctx, addr, size, value, old)) {
            c.r[i.rd] = static_cast<uint32_t>(old);
            return true;
        }
    }
}

bool do_ldst(Core &c, const Inst &i) {
    if (i.sub >= LS_SWP)
        return do_swap(c, i);
    if (i.sub >= LS_LDREX) {
        const uint32_t addr = c.r[i.rn] + i.imm;
        switch (i.sub) {
        case LS_LDREX:
        case LS_LDREXB:
        case LS_LDREXH:
        case LS_LDREXD: {
            const uint32_t size = i.sub == LS_LDREX ? 4 : i.sub == LS_LDREXB ? 1 : i.sub == LS_LDREXH ? 2 : 8;
            uint64_t value;
            if (!exclusive_load(c, addr, size, value))
                return false;
            if (i.sub == LS_LDREXD)
                c.r[i.rs] = static_cast<uint32_t>(value >> 32);
            if (i.rd == 15)
                c.bx_to(static_cast<uint32_t>(value));
            else
                c.r[i.rd] = static_cast<uint32_t>(value);
            return true;
        }
        default: {
            const uint32_t size = i.sub == LS_STREX ? 4 : i.sub == LS_STREXB ? 1 : i.sub == LS_STREXH ? 2 : 8;
            uint64_t value = c.r[i.rm];
            if (size == 1)
                value &= 0xFF;
            else if (size == 2)
                value &= 0xFFFF;
            else if (size == 8)
                value |= static_cast<uint64_t>(c.r[i.rs]) << 32;
            const uint32_t result = exclusive_store(c, addr, size, value);
            if (result == 2)
                return false;
            c.r[i.rd] = result;
            return true;
        }
        }
    }
    const uint32_t base = c.r[i.rn];
    const uint32_t offset = reg_offset(c, i);
    const uint32_t addr = (i.aux & LS_U) ? base + offset : base - offset;
    const uint32_t ea = (i.aux & LS_P) ? addr : base;
    const bool wb = i.aux & LS_W;
    switch (i.sub) {
    case LS_STR:
        if (!c.write_mem<uint32_t>(ea, c.r[i.rd]))
            return false;
        break;
    case LS_STRB:
        if (!c.write_mem<uint8_t>(ea, static_cast<uint8_t>(c.r[i.rd])))
            return false;
        break;
    case LS_STRH:
        if (!c.write_mem<uint16_t>(ea, static_cast<uint16_t>(c.r[i.rd])))
            return false;
        break;
    case LS_STRD: {
        const uint32_t pair[2] = { c.r[i.rd], c.r[i.rs] };
        if (!c.write_bytes(ea, pair, 8))
            return false;
        break;
    }
    case LS_LDRD: {
        uint32_t pair[2];
        if (!c.read_bytes(ea, pair, 8))
            return false;
        if (wb)
            c.r[i.rn] = addr;
        c.r[i.rd] = pair[0];
        if (i.rs == 15)
            c.bx_to(pair[1]);
        else
            c.r[i.rs] = pair[1];
        return true;
    }
    default: {
        uint32_t value;
        switch (i.sub) {
        case LS_LDR: {
            uint32_t v;
            if (!c.read_mem<uint32_t>(ea, v))
                return false;
            value = v;
            break;
        }
        case LS_LDRB: {
            uint8_t v;
            if (!c.read_mem<uint8_t>(ea, v))
                return false;
            value = v;
            break;
        }
        case LS_LDRH: {
            uint16_t v;
            if (!c.read_mem<uint16_t>(ea, v))
                return false;
            value = v;
            break;
        }
        case LS_LDRSB: {
            int8_t v;
            if (!c.read_mem<int8_t>(ea, v))
                return false;
            value = static_cast<uint32_t>(static_cast<int32_t>(v));
            break;
        }
        default: {
            int16_t v;
            if (!c.read_mem<int16_t>(ea, v))
                return false;
            value = static_cast<uint32_t>(static_cast<int32_t>(v));
            break;
        }
        }
        if (wb)
            c.r[i.rn] = addr;
        if (i.rd == 15)
            c.bx_to(value);
        else
            c.r[i.rd] = value;
        return true;
    }
    }
    if (wb)
        c.r[i.rn] = addr;
    return true;
}

bool do_ldm_stm(Core &c, const Inst &i, bool load) {
    const uint32_t list = i.imm;
    const uint32_t count = i.sub; // set at decode
    const uint32_t base = c.r[i.rn];
    const bool p = i.aux & LS_P, u = i.aux & LS_U;
    uint32_t addr;
    if (u)
        addr = p ? base + 4 : base;
    else
        addr = p ? base - 4 * count : base - 4 * count + 4;
    const uint32_t new_base = u ? base + 4 * count : base - 4 * count;
    // All of it in one readable page is a direct copy
    if (count != 0) {
        if (uint8_t *m = c.fast_ptr(addr, 4 * count)) {
            uint32_t rest = list & 0xFFFF;
            if (!load) {
                if (rest & 0x8000) {
                    // The stored PC is the address of the instruction plus 8 or 4
                    c.r[15] = i.pc + ((i.flags & F_THUMB) ? 4 : 8);
                }
                while (rest) {
                    const uint32_t reg = static_cast<uint32_t>(__builtin_ctz(rest));
                    rest &= rest - 1;
                    std::memcpy(m, &c.r[reg], 4);
                    m += 4;
                }
                if (i.aux & LS_W)
                    c.r[i.rn] = new_base;
                return true;
            }
            uint32_t values[16];
            while (rest) {
                const uint32_t reg = static_cast<uint32_t>(__builtin_ctz(rest));
                rest &= rest - 1;
                std::memcpy(&values[reg], m, 4);
                m += 4;
            }
            if (i.aux & LS_W)
                c.r[i.rn] = new_base;
            rest = list & 0x7FFF;
            while (rest) {
                const uint32_t reg = static_cast<uint32_t>(__builtin_ctz(rest));
                rest &= rest - 1;
                c.r[reg] = values[reg];
            }
            if ((list >> 15) & 1)
                c.bx_to(values[15]);
            return true;
        }
    }
    if (!load) {
        for (uint32_t reg = 0; reg < 16; reg++) {
            if (!((list >> reg) & 1))
                continue;
            const uint32_t value = reg == 15 ? i.pc + ((i.flags & F_THUMB) ? 4 : 8) : c.r[reg];
            if (!c.write_mem<uint32_t>(addr, value))
                return false;
            addr += 4;
        }
        if (i.aux & LS_W)
            c.r[i.rn] = new_base;
        return true;
    }
    uint32_t values[16];
    for (uint32_t reg = 0; reg < 16; reg++) {
        if (!((list >> reg) & 1))
            continue;
        if (!c.read_mem<uint32_t>(addr, values[reg]))
            return false;
        addr += 4;
    }
    if (i.aux & LS_W)
        c.r[i.rn] = new_base;
    for (uint32_t reg = 0; reg < 15; reg++) {
        if ((list >> reg) & 1)
            c.r[reg] = values[reg];
    }
    if ((list >> 15) & 1)
        c.bx_to(values[15]);
    return true;
}

uint32_t rev16(uint32_t v) {
    return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
}

uint32_t rbit(uint32_t v) {
    v = ((v >> 1) & 0x55555555u) | ((v & 0x55555555u) << 1);
    v = ((v >> 2) & 0x33333333u) | ((v & 0x33333333u) << 2);
    v = ((v >> 4) & 0x0F0F0F0Fu) | ((v & 0x0F0F0F0Fu) << 4);
    return std::byteswap(v);
}

// The parallel add and subtract instructions. prefix is the op1 field of the A32 encoding: 1 S, 2 Q,
// 3 SH, 5 U, 6 UQ, 7 UH. op is the op2 field: 0 ADD16, 1 ASX, 2 SAX, 3 SUB16, 4 ADD8, 7 SUB8.
uint32_t parallel(Core &c, uint32_t prefix, uint32_t op, uint32_t a, uint32_t b) {
    const bool is_signed = prefix < 4;
    const uint32_t kind = prefix & 3; // 1 plain, 2 saturating, 3 halving
    uint32_t result = 0;
    uint32_t ge = 0;
    if (op == 4 || op == 7) {
        for (int lane = 0; lane < 4; lane++) {
            const int shift = lane * 8;
            const int32_t x = is_signed ? static_cast<int8_t>(a >> shift) : static_cast<int32_t>((a >> shift) & 0xFF);
            const int32_t y = is_signed ? static_cast<int8_t>(b >> shift) : static_cast<int32_t>((b >> shift) & 0xFF);
            const int32_t sum = op == 4 ? x + y : x - y;
            int32_t out;
            if (kind == 2) {
                bool sat = false;
                out = is_signed ? sat_signed(sum, 8, sat) : static_cast<int32_t>(sat_unsigned(sum, 8, sat));
            } else if (kind == 3) {
                out = sum >> 1;
            } else {
                out = sum;
                const bool ge_bit = (op == 4 && !is_signed) ? sum >= 0x100 : sum >= 0;
                ge |= static_cast<uint32_t>(ge_bit) << lane;
            }
            result |= (static_cast<uint32_t>(out) & 0xFF) << shift;
        }
    } else {
        const int32_t a0 = is_signed ? s16_lo(a) : static_cast<int32_t>(a & 0xFFFF);
        const int32_t a1 = is_signed ? s16_hi(a) : static_cast<int32_t>(a >> 16);
        const int32_t b0 = is_signed ? s16_lo(b) : static_cast<int32_t>(b & 0xFFFF);
        const int32_t b1 = is_signed ? s16_hi(b) : static_cast<int32_t>(b >> 16);
        int32_t sums[2];
        bool add_lane[2];
        switch (op) {
        case 0: sums[0] = a0 + b0; sums[1] = a1 + b1; add_lane[0] = add_lane[1] = true; break;
        case 1: sums[0] = a0 - b1; sums[1] = a1 + b0; add_lane[0] = false; add_lane[1] = true; break;
        case 2: sums[0] = a0 + b1; sums[1] = a1 - b0; add_lane[0] = true; add_lane[1] = false; break;
        default: sums[0] = a0 - b0; sums[1] = a1 - b1; add_lane[0] = add_lane[1] = false; break;
        }
        for (int lane = 0; lane < 2; lane++) {
            const int32_t sum = sums[lane];
            int32_t out;
            if (kind == 2) {
                bool sat = false;
                out = is_signed ? sat_signed(sum, 16, sat) : static_cast<int32_t>(sat_unsigned(sum, 16, sat));
            } else if (kind == 3) {
                out = sum >> 1;
            } else {
                out = sum;
                const bool ge_bit = (add_lane[lane] && !is_signed) ? sum >= 0x10000 : sum >= 0;
                ge |= (ge_bit ? 3u : 0u) << (lane * 2);
            }
            result |= (static_cast<uint32_t>(out) & 0xFFFF) << (lane * 16);
        }
    }
    if (kind == 1)
        c.ge = ge;
    return result;
}

uint32_t extend(uint32_t kind, uint32_t value, uint32_t rotation, uint32_t addend, bool has_addend) {
    const uint32_t v = std::rotr(value, static_cast<int>(rotation));
    switch (kind) {
    case 0: return (has_addend ? addend : 0) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v)));
    case 1: return (has_addend ? addend : 0) + (v & 0xFF);
    case 2: return (has_addend ? addend : 0) + static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(v)));
    case 3: return (has_addend ? addend : 0) + (v & 0xFFFF);
    case 4: {
        const uint32_t lo = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v))) & 0xFFFF;
        const uint32_t hi = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(v >> 16))) & 0xFFFF;
        if (!has_addend)
            return lo | (hi << 16);
        return ((lo + addend) & 0xFFFF) | ((hi + (addend >> 16)) << 16);
    }
    default: {
        const uint32_t lo = v & 0xFF, hi = (v >> 16) & 0xFF;
        if (!has_addend)
            return lo | (hi << 16);
        return ((lo + addend) & 0xFFFF) | ((hi + (addend >> 16)) << 16);
    }
    }
}

void cp15_access(Core &c, const Inst &i, bool read) {
    const uint32_t w = i.imm;
    const uint32_t opc1 = (w >> 21) & 7, crn = (w >> 16) & 15, rt = (w >> 12) & 15, crm = w & 15, opc2 = (w >> 5) & 7;
    uint32_t *target = nullptr;
    if (opc1 == 0 && crm == 0) {
        if (crn == 13 && opc2 == 3)
            target = &c.tpidruro;
        else if (crn == 13 && opc2 == 2)
            target = &c.tpidrurw;
        else if (crn == 1 && opc2 == 0)
            target = &c.sctlr;
        else if (crn == 3 && opc2 == 0)
            target = &c.dacr;
    }
    if (read) {
        if (rt != 15)
            c.r[rt] = target ? *target : 0;
    } else if (target) {
        *target = c.r[rt];
    }
}

} // namespace

bool Core::exec(Block *block, bool step, Exit &exit) {
    next_pc = block->end;
    last_block = block;
    size_t count = block->n;
    const Inst *insts = block->insts.data();
    size_t index = 0;
    // Runs the common instructions with threaded dispatch. Anything else goes through the general loop for one
    // instruction and comes back here. Stepping and tracing use the general loop only.
#if INTERP_THREADED
    const bool fast_mode = !step && !(trace && host.trace);
    const Inst *ip = insts;
    if (fast_mode) {
        static const void *table[OP_COUNT];
        static std::atomic<bool> table_ready{ false };
        static std::mutex table_mutex;
        if (!table_ready.load(std::memory_order_acquire)) {
            const std::lock_guard<std::mutex> table_lock(table_mutex);
            if (!table_ready.load(std::memory_order_relaxed)) {
            for (auto &t : table)
                t = &&l_general;
            table[OP_X_END] = &&l_end;
            table[OP_X_MUL] = &&l_mul; table[OP_X_MLA] = &&l_mla; table[OP_X_DPS] = &&l_dps;
            table[OP_X_LDR_WB] = &&l_ldr_wb; table[OP_X_LDRB_WB] = &&l_ldrb_wb; table[OP_X_STR_WB] = &&l_str_wb; table[OP_X_STRB_WB] = &&l_strb_wb;
            table[OP_NOP] = &&l_nop;
            table[OP_B] = &&l_b;
            table[OP_BL] = &&l_bl;
            table[OP_LDST] = &&l_ldst;
            table[OP_LDM] = &&l_ldm;
            table[OP_STM] = &&l_stm;
            table[OP_HANDLER] = &&l_handler;
            table[OP_MOVW] = &&l_movw;
            table[OP_MOVT] = &&l_movt;
#define T(op, label) table[op] = &&label
            T(OP_X_ADD_I, l_add_i); T(OP_X_SUB_I, l_sub_i); T(OP_X_AND_I, l_and_i); T(OP_X_ORR_I, l_orr_i);
            T(OP_X_EOR_I, l_eor_i); T(OP_X_BIC_I, l_bic_i); T(OP_X_MOV_I, l_mov_i); T(OP_X_MVN_I, l_mvn_i);
            T(OP_X_ADD_R, l_add_r); T(OP_X_SUB_R, l_sub_r); T(OP_X_AND_R, l_and_r); T(OP_X_ORR_R, l_orr_r);
            T(OP_X_EOR_R, l_eor_r); T(OP_X_BIC_R, l_bic_r); T(OP_X_MOV_R, l_mov_r); T(OP_X_MVN_R, l_mvn_r);
            T(OP_X_ADD_LSL, l_add_lsl); T(OP_X_LSL_I, l_lsl_i); T(OP_X_LSR_I, l_lsr_i); T(OP_X_ASR_I, l_asr_i);
            T(OP_X_CMP_I, l_cmp_i); T(OP_X_CMP_R, l_cmp_r); T(OP_X_SUBS_I, l_subs_i); T(OP_X_SUBS_R, l_subs_r);
            T(OP_X_CMN_I, l_cmn_i); T(OP_X_CMN_R, l_cmn_r); T(OP_X_ADDS_I, l_adds_i); T(OP_X_ADDS_R, l_adds_r);
            T(OP_X_TST_I, l_tst_i); T(OP_X_TST_R, l_tst_r);
            T(OP_X_LDR, l_ldr); T(OP_X_LDRB, l_ldrb); T(OP_X_LDRH, l_ldrh);
            T(OP_X_STR, l_str); T(OP_X_STRB, l_strb); T(OP_X_STRH, l_strh);
            T(OP_X_LDR_RO, l_ldr_ro); T(OP_X_LDRB_RO, l_ldrb_ro); T(OP_X_STR_RO, l_str_ro);
#undef T
            table_ready.store(true, std::memory_order_release);
            }
        }
#define DISPATCH() do { if (ip->pre) goto pre_work; goto *ip->label; } while (0)
#define FNEXT() do { ++ip; DISPATCH(); } while (0)
#define RD r[ip->rd]
        if (!block->resolved) {
            for (Inst &in : block->insts)
                in.label = table[in.op];
            block->resolved = true;
        }
    dispatch:
        DISPATCH();
    pre_work:
        if (ip->cond != 14 && !cond_passed(ip->cond))
            FNEXT();
        if (ip->flags & F_PCREAD) {
            uint32_t pcv = ip->pc + ((ip->flags & F_THUMB) ? 4 : 8);
            if (ip->flags & F_PCALIGN)
                pcv &= ~3u;
            r[15] = pcv;
        }
        goto *ip->label;
    l_mul: RD = r[ip->rn] * r[ip->rm]; FNEXT();
    l_mla: RD = r[ip->rn] * r[ip->rm] + r[ip->rs]; FNEXT();
    l_dps: {
        uint32_t unused_carry = 0;
        const uint32_t a = r[ip->rn], b = shift_c(r[ip->rm], ip->aux, ip->imm, unused_carry);
        uint32_t res;
        switch (ip->sub) {
        case 0: res = a & b; break;
        case 1: res = a ^ b; break;
        case 2: res = a - b; break;
        case 4: res = a + b; break;
        case 12: res = a | b; break;
        case 13: res = b; break;
        case 14: res = a & ~b; break;
        default: res = ~b; break;
        }
        RD = res;
        FNEXT();
    }
    l_ldr_wb: {
        current_pc = ip->pc;
        const uint32_t base = r[ip->rn], addr = base + ip->imm;
        uint32_t v;
        if (!read_mem<uint32_t>((ip->aux & 1) ? addr : base, v)) goto fault;
        r[ip->rn] = addr; RD = v; FNEXT();
    }
    l_ldrb_wb: {
        current_pc = ip->pc;
        const uint32_t base = r[ip->rn], addr = base + ip->imm;
        uint8_t v;
        if (!read_mem<uint8_t>((ip->aux & 1) ? addr : base, v)) goto fault;
        r[ip->rn] = addr; RD = v; FNEXT();
    }
    l_str_wb: {
        current_pc = ip->pc;
        const uint32_t base = r[ip->rn], addr = base + ip->imm;
        if (!write_mem<uint32_t>((ip->aux & 1) ? addr : base, RD)) goto fault;
        r[ip->rn] = addr; FNEXT();
    }
    l_strb_wb: {
        current_pc = ip->pc;
        const uint32_t base = r[ip->rn], addr = base + ip->imm;
        if (!write_mem<uint8_t>((ip->aux & 1) ? addr : base, static_cast<uint8_t>(RD))) goto fault;
        r[ip->rn] = addr; FNEXT();
    }
    l_nop: FNEXT();
    l_add_i: RD = r[ip->rn] + ip->imm; FNEXT();
    l_sub_i: RD = r[ip->rn] - ip->imm; FNEXT();
    l_and_i: RD = r[ip->rn] & ip->imm; FNEXT();
    l_orr_i: RD = r[ip->rn] | ip->imm; FNEXT();
    l_eor_i: RD = r[ip->rn] ^ ip->imm; FNEXT();
    l_bic_i: RD = r[ip->rn] & ~ip->imm; FNEXT();
    l_mov_i: RD = ip->imm; FNEXT();
    l_mvn_i: RD = ~ip->imm; FNEXT();
    l_add_r: RD = r[ip->rn] + r[ip->rm]; FNEXT();
    l_sub_r: RD = r[ip->rn] - r[ip->rm]; FNEXT();
    l_and_r: RD = r[ip->rn] & r[ip->rm]; FNEXT();
    l_orr_r: RD = r[ip->rn] | r[ip->rm]; FNEXT();
    l_eor_r: RD = r[ip->rn] ^ r[ip->rm]; FNEXT();
    l_bic_r: RD = r[ip->rn] & ~r[ip->rm]; FNEXT();
    l_mov_r: RD = r[ip->rm]; FNEXT();
    l_mvn_r: RD = ~r[ip->rm]; FNEXT();
    l_add_lsl: RD = r[ip->rn] + (r[ip->rm] << ip->imm); FNEXT();
    l_lsl_i: RD = r[ip->rm] << ip->imm; FNEXT();
    l_lsr_i: RD = r[ip->rm] >> ip->imm; FNEXT();
    l_asr_i: RD = static_cast<uint32_t>(static_cast<int32_t>(r[ip->rm]) >> ip->imm); FNEXT();
#define SUBFLAGS(a, b, res) nzcv = ((res) & N_BIT) | ((res) == 0 ? Z_BIT : 0) | ((a) >= (b) ? C_BIT : 0) | ((((a) ^ (b)) & ((a) ^ (res))) >> 31 ? V_BIT : 0)
#define ADDFLAGS(a, b, res) nzcv = ((res) & N_BIT) | ((res) == 0 ? Z_BIT : 0) | ((res) < (a) ? C_BIT : 0) | ((((a) ^ (res)) & ((b) ^ (res))) >> 31 ? V_BIT : 0)
    l_cmp_i: { const uint32_t a = r[ip->rn], b = ip->imm, res = a - b; SUBFLAGS(a, b, res); FNEXT(); }
    l_cmp_r: { const uint32_t a = r[ip->rn], b = r[ip->rm], res = a - b; SUBFLAGS(a, b, res); FNEXT(); }
    l_subs_i: { const uint32_t a = r[ip->rn], b = ip->imm, res = a - b; SUBFLAGS(a, b, res); RD = res; FNEXT(); }
    l_subs_r: { const uint32_t a = r[ip->rn], b = r[ip->rm], res = a - b; SUBFLAGS(a, b, res); RD = res; FNEXT(); }
    l_cmn_i: { const uint32_t a = r[ip->rn], b = ip->imm, res = a + b; ADDFLAGS(a, b, res); FNEXT(); }
    l_cmn_r: { const uint32_t a = r[ip->rn], b = r[ip->rm], res = a + b; ADDFLAGS(a, b, res); FNEXT(); }
    l_adds_i: { const uint32_t a = r[ip->rn], b = ip->imm, res = a + b; ADDFLAGS(a, b, res); RD = res; FNEXT(); }
    l_adds_r: { const uint32_t a = r[ip->rn], b = r[ip->rm], res = a + b; ADDFLAGS(a, b, res); RD = res; FNEXT(); }
    l_tst_i: set_nz(*this, r[ip->rn] & ip->imm); FNEXT();
    l_tst_r: set_nz(*this, r[ip->rn] & r[ip->rm]); FNEXT();
#define MEMOP(label, body) label: current_pc = ip->pc; if (!(body)) goto fault; FNEXT();
    l_ldr: { current_pc = ip->pc; uint32_t v; if (!read_mem<uint32_t>(r[ip->rn] + ip->imm, v)) goto fault; RD = v; FNEXT(); }
    l_ldrb: { current_pc = ip->pc; uint8_t v; if (!read_mem<uint8_t>(r[ip->rn] + ip->imm, v)) goto fault; RD = v; FNEXT(); }
    l_ldrh: { current_pc = ip->pc; uint16_t v; if (!read_mem<uint16_t>(r[ip->rn] + ip->imm, v)) goto fault; RD = v; FNEXT(); }
    l_ldr_ro: { current_pc = ip->pc; uint32_t v; if (!read_mem<uint32_t>(r[ip->rn] + (r[ip->rm] << ip->imm), v)) goto fault; RD = v; FNEXT(); }
    l_ldrb_ro: { current_pc = ip->pc; uint8_t v; if (!read_mem<uint8_t>(r[ip->rn] + (r[ip->rm] << ip->imm), v)) goto fault; RD = v; FNEXT(); }
    MEMOP(l_str, write_mem<uint32_t>(r[ip->rn] + ip->imm, RD))
    MEMOP(l_strb, write_mem<uint8_t>(r[ip->rn] + ip->imm, static_cast<uint8_t>(RD)))
    MEMOP(l_strh, write_mem<uint16_t>(r[ip->rn] + ip->imm, static_cast<uint16_t>(RD)))
    MEMOP(l_str_ro, write_mem<uint32_t>(r[ip->rn] + (r[ip->rm] << ip->imm), RD))
    MEMOP(l_ldst, do_ldst(*this, *ip))
    MEMOP(l_ldm, do_ldm_stm(*this, *ip, true))
    MEMOP(l_stm, do_ldm_stm(*this, *ip, false))
    l_handler:
        current_pc = ip->pc;
        ip->fn(*this, *ip);
        if (faulted)
            goto fault;
        FNEXT();
    l_movw: RD = ip->imm; FNEXT();
    l_movt: RD = (RD & 0xFFFF) | (ip->imm << 16); FNEXT();
    l_b: branch_to(ip->imm); FNEXT();
    l_bl:
        r[14] = (ip->pc + ip->size()) | (thumb ? 1u : 0u);
        branch_to(ip->imm);
        FNEXT();
    l_end:
        r[15] = next_pc;
        itstate = block->end_it;
        // Goes on with the block this one links to, without leaving for the run loop
        if (block->link_epoch == epoch && !invalidate_pending.load(std::memory_order_relaxed) && !stop_requested.load(std::memory_order_relaxed)) {
            const uint64_t key = make_key(next_pc, thumb, itstate);
            for (const Block::Link &link : block->links) {
                if (link.key == key) {
                    block = link.block;
                    last_block = block;
                    next_pc = block->end;
                    count = block->n;
                    insts = block->insts.data();
                    ip = insts;
                    if (!block->resolved) {
                        for (Inst &in : block->insts)
                            in.label = table[in.op];
                        block->resolved = true;
                    }
                    goto dispatch;
                }
            }
        }
        return false;
    l_general:
        index = static_cast<size_t>(ip - insts);
    }
#endif
    for (; index < count; index++) {
        const Inst &i = insts[index];
        if (trace && host.trace)
            host.trace(host.ctx, i.pc, thumb);
        bool step_done_early = false;
        if (i.cond != 14 && !cond_passed(i.cond))
            goto next;
        if (i.flags & F_PCREAD) {
            uint32_t pcv = i.pc + ((i.flags & F_THUMB) ? 4 : 8);
            if (i.flags & F_PCALIGN)
                pcv &= ~3u;
            r[15] = pcv;
        }
        current_pc = i.pc;
        switch (i.op) {
        case OP_NOP:
            break;
        case OP_IT:
            itstate = static_cast<uint8_t>(i.imm);
            break;
        case OP_FETCH_FAULT:
            if (host.fault)
                host.fault(host.ctx, "fetch", i.pc, i.pc);
            faulted = true;
            goto fault;
        case OP_UNDEF:
            if (host.undefined)
                host.undefined(host.ctx, i.pc, thumb, i.imm);
            break;
        case OP_DP_IMM:
        case OP_DP_RSI:
        case OP_DP_RSR: {
            uint32_t b;
            uint32_t carry = (nzcv >> 29) & 1;
            if (i.op == OP_DP_IMM) {
                b = i.imm;
                if (i.aux == 1)
                    carry = 0;
                else if (i.aux == 2)
                    carry = 1;
            } else if (i.op == OP_DP_RSI) {
                b = shift_c(r[i.rm], i.aux, i.imm, carry);
            } else {
                b = shift_c(r[i.rm], i.aux, r[i.rs] & 0xFF, carry);
            }
            uint32_t res;
            if (dp_compute(*this, i.sub, r[i.rn], b, carry, i.flags & F_S, res)) {
                if (i.rd == 15)
                    alu_write_pc(res);
                else
                    r[i.rd] = res;
            }
            break;
        }
        case OP_X_ADD_I: r[i.rd] = r[i.rn] + i.imm; break;
        case OP_X_SUB_I: r[i.rd] = r[i.rn] - i.imm; break;
        case OP_X_AND_I: r[i.rd] = r[i.rn] & i.imm; break;
        case OP_X_ORR_I: r[i.rd] = r[i.rn] | i.imm; break;
        case OP_X_EOR_I: r[i.rd] = r[i.rn] ^ i.imm; break;
        case OP_X_BIC_I: r[i.rd] = r[i.rn] & ~i.imm; break;
        case OP_X_MOV_I: r[i.rd] = i.imm; break;
        case OP_X_MVN_I: r[i.rd] = ~i.imm; break;
        case OP_X_ADD_R: r[i.rd] = r[i.rn] + r[i.rm]; break;
        case OP_X_SUB_R: r[i.rd] = r[i.rn] - r[i.rm]; break;
        case OP_X_AND_R: r[i.rd] = r[i.rn] & r[i.rm]; break;
        case OP_X_ORR_R: r[i.rd] = r[i.rn] | r[i.rm]; break;
        case OP_X_EOR_R: r[i.rd] = r[i.rn] ^ r[i.rm]; break;
        case OP_X_BIC_R: r[i.rd] = r[i.rn] & ~r[i.rm]; break;
        case OP_X_MOV_R: r[i.rd] = r[i.rm]; break;
        case OP_X_MVN_R: r[i.rd] = ~r[i.rm]; break;
        case OP_X_ADD_LSL: r[i.rd] = r[i.rn] + (r[i.rm] << i.imm); break;
        case OP_X_LSL_I: r[i.rd] = r[i.rm] << i.imm; break;
        case OP_X_LSR_I: r[i.rd] = r[i.rm] >> i.imm; break;
        case OP_X_ASR_I: r[i.rd] = static_cast<uint32_t>(static_cast<int32_t>(r[i.rm]) >> i.imm); break;
        case OP_X_CMP_I:
        case OP_X_CMP_R:
        case OP_X_SUBS_I:
        case OP_X_SUBS_R: {
            const uint32_t a = r[i.rn];
            const uint32_t b = (i.op == OP_X_CMP_I || i.op == OP_X_SUBS_I) ? i.imm : r[i.rm];
            const uint32_t res = a - b;
            nzcv = (res & N_BIT) | (res == 0 ? Z_BIT : 0) | (a >= b ? C_BIT : 0) | ((((a ^ b) & (a ^ res)) >> 31) ? V_BIT : 0);
            if (i.op == OP_X_SUBS_I || i.op == OP_X_SUBS_R)
                r[i.rd] = res;
            break;
        }
        case OP_X_CMN_I:
        case OP_X_CMN_R:
        case OP_X_ADDS_I:
        case OP_X_ADDS_R: {
            const uint32_t a = r[i.rn];
            const uint32_t b = (i.op == OP_X_CMN_I || i.op == OP_X_ADDS_I) ? i.imm : r[i.rm];
            const uint32_t res = a + b;
            nzcv = (res & N_BIT) | (res == 0 ? Z_BIT : 0) | (res < a ? C_BIT : 0) | ((((a ^ res) & (b ^ res)) >> 31) ? V_BIT : 0);
            if (i.op == OP_X_ADDS_I || i.op == OP_X_ADDS_R)
                r[i.rd] = res;
            break;
        }
        case OP_X_TST_I:
        case OP_X_TST_R:
            set_nz(*this, r[i.rn] & (i.op == OP_X_TST_I ? i.imm : r[i.rm]));
            break;
        case OP_X_LDR: {
            uint32_t v;
            if (!read_mem<uint32_t>(r[i.rn] + i.imm, v))
                goto fault;
            r[i.rd] = v;
            break;
        }
        case OP_X_LDRB: {
            uint8_t v;
            if (!read_mem<uint8_t>(r[i.rn] + i.imm, v))
                goto fault;
            r[i.rd] = v;
            break;
        }
        case OP_X_LDRH: {
            uint16_t v;
            if (!read_mem<uint16_t>(r[i.rn] + i.imm, v))
                goto fault;
            r[i.rd] = v;
            break;
        }
        case OP_X_STR:
            if (!write_mem<uint32_t>(r[i.rn] + i.imm, r[i.rd]))
                goto fault;
            break;
        case OP_X_STRB:
            if (!write_mem<uint8_t>(r[i.rn] + i.imm, static_cast<uint8_t>(r[i.rd])))
                goto fault;
            break;
        case OP_X_STRH:
            if (!write_mem<uint16_t>(r[i.rn] + i.imm, static_cast<uint16_t>(r[i.rd])))
                goto fault;
            break;
        case OP_X_LDR_RO: {
            uint32_t v;
            if (!read_mem<uint32_t>(r[i.rn] + (r[i.rm] << i.imm), v))
                goto fault;
            r[i.rd] = v;
            break;
        }
        case OP_X_LDRB_RO: {
            uint8_t v;
            if (!read_mem<uint8_t>(r[i.rn] + (r[i.rm] << i.imm), v))
                goto fault;
            r[i.rd] = v;
            break;
        }
        case OP_X_STR_RO:
            if (!write_mem<uint32_t>(r[i.rn] + (r[i.rm] << i.imm), r[i.rd]))
                goto fault;
            break;
        case OP_X_MUL: r[i.rd] = r[i.rn] * r[i.rm]; break;
        case OP_X_MLA: r[i.rd] = r[i.rn] * r[i.rm] + r[i.rs]; break;
        case OP_X_DPS: {
            uint32_t unused_carry = 0;
            const uint32_t a = r[i.rn], b = shift_c(r[i.rm], i.aux, i.imm, unused_carry);
            uint32_t res;
            switch (i.sub) {
            case 0: res = a & b; break;
            case 1: res = a ^ b; break;
            case 2: res = a - b; break;
            case 4: res = a + b; break;
            case 12: res = a | b; break;
            case 13: res = b; break;
            case 14: res = a & ~b; break;
            default: res = ~b; break;
            }
            r[i.rd] = res;
            break;
        }
        case OP_X_LDR_WB:
        case OP_X_LDRB_WB: {
            const uint32_t base = r[i.rn], addr = base + i.imm;
            const uint32_t ea = (i.aux & 1) ? addr : base;
            uint32_t v;
            if (i.op == OP_X_LDR_WB) {
                if (!read_mem<uint32_t>(ea, v))
                    goto fault;
            } else {
                uint8_t b;
                if (!read_mem<uint8_t>(ea, b))
                    goto fault;
                v = b;
            }
            r[i.rn] = addr;
            r[i.rd] = v;
            break;
        }
        case OP_X_STR_WB:
        case OP_X_STRB_WB: {
            const uint32_t base = r[i.rn], addr = base + i.imm;
            const uint32_t ea = (i.aux & 1) ? addr : base;
            if (i.op == OP_X_STR_WB) {
                if (!write_mem<uint32_t>(ea, r[i.rd]))
                    goto fault;
            } else if (!write_mem<uint8_t>(ea, static_cast<uint8_t>(r[i.rd]))) {
                goto fault;
            }
            r[i.rn] = addr;
            break;
        }
        case OP_MOVW:
            r[i.rd] = i.imm;
            break;
        case OP_MOVT:
            r[i.rd] = (r[i.rd] & 0xFFFF) | (i.imm << 16);
            break;
        case OP_B:
            branch_to(i.imm);
            break;
        case OP_BL:
            r[14] = (i.pc + i.size()) | (thumb ? 1u : 0u);
            branch_to(i.imm);
            break;
        case OP_BLX_I:
            r[14] = (i.pc + i.size()) | (thumb ? 1u : 0u);
            bx_to(i.imm);
            break;
        case OP_BX:
            bx_to(r[i.rm]);
            break;
        case OP_BLX_R: {
            const uint32_t target = r[i.rm];
            r[14] = (i.pc + i.size()) | (thumb ? 1u : 0u);
            bx_to(target);
            break;
        }
        case OP_CBZ:
            if ((r[i.rn] == 0) != (i.sub != 0))
                branch_to(i.imm);
            break;
        case OP_TBB: {
            uint8_t offset;
            if (!read_mem<uint8_t>(r[i.rn] + r[i.rm], offset))
                goto fault;
            branch_to(i.pc + 4 + 2 * static_cast<uint32_t>(offset));
            break;
        }
        case OP_TBH: {
            uint16_t offset;
            if (!read_mem<uint16_t>(r[i.rn] + 2 * r[i.rm], offset))
                goto fault;
            branch_to(i.pc + 4 + 2 * static_cast<uint32_t>(offset));
            break;
        }
        case OP_LDST:
            if (!do_ldst(*this, i))
                goto fault;
            break;
        case OP_LDM:
            if (!do_ldm_stm(*this, i, true))
                goto fault;
            break;
        case OP_STM:
            if (!do_ldm_stm(*this, i, false))
                goto fault;
            break;
        case OP_MUL: {
            const uint32_t res = r[i.rn] * r[i.rm];
            r[i.rd] = res;
            if (i.flags & F_S)
                set_nz(*this, res);
            break;
        }
        case OP_MLA: {
            const uint32_t res = r[i.rn] * r[i.rm] + r[i.rs];
            r[i.rd] = res;
            if (i.flags & F_S)
                set_nz(*this, res);
            break;
        }
        case OP_MLS:
            r[i.rd] = r[i.rs] - r[i.rn] * r[i.rm];
            break;
        case OP_UMULL:
        case OP_UMLAL:
        case OP_UMAAL:
        case OP_SMULL:
        case OP_SMLAL: {
            uint64_t res;
            if (i.op == OP_SMULL || i.op == OP_SMLAL)
                res = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(r[i.rn])) * static_cast<int32_t>(r[i.rm]));
            else
                res = static_cast<uint64_t>(r[i.rn]) * r[i.rm];
            if (i.op == OP_UMLAL || i.op == OP_SMLAL)
                res += (static_cast<uint64_t>(r[i.rd]) << 32) | r[i.rs];
            else if (i.op == OP_UMAAL)
                res += static_cast<uint64_t>(r[i.rs]) + r[i.rd];
            r[i.rs] = static_cast<uint32_t>(res);
            r[i.rd] = static_cast<uint32_t>(res >> 32);
            if (i.flags & F_S) {
                nzcv = (nzcv & (C_BIT | V_BIT)) | static_cast<uint32_t>((res >> 63) << 31) | (res == 0 ? Z_BIT : 0);
            }
            break;
        }
        case OP_SMULXY:
        case OP_SMLAXY: {
            const int32_t a = (i.sub & 2) ? s16_hi(r[i.rn]) : s16_lo(r[i.rn]);
            const int32_t b = (i.sub & 1) ? s16_hi(r[i.rm]) : s16_lo(r[i.rm]);
            const int32_t product = a * b;
            if (i.op == OP_SMULXY) {
                r[i.rd] = static_cast<uint32_t>(product);
            } else {
                const int64_t sum = static_cast<int64_t>(product) + static_cast<int32_t>(r[i.rs]);
                if (sum != static_cast<int32_t>(sum))
                    q = 1;
                r[i.rd] = static_cast<uint32_t>(sum);
            }
            break;
        }
        case OP_SMULWY:
        case OP_SMLAWY: {
            const int32_t b = (i.sub & 1) ? s16_hi(r[i.rm]) : s16_lo(r[i.rm]);
            const int64_t product = (static_cast<int64_t>(static_cast<int32_t>(r[i.rn])) * b) >> 16;
            if (i.op == OP_SMULWY) {
                r[i.rd] = static_cast<uint32_t>(product);
            } else {
                const int64_t sum = product + static_cast<int32_t>(r[i.rs]);
                if (sum != static_cast<int32_t>(sum))
                    q = 1;
                r[i.rd] = static_cast<uint32_t>(sum);
            }
            break;
        }
        case OP_SMLALXY: {
            const int32_t a = (i.sub & 2) ? s16_hi(r[i.rn]) : s16_lo(r[i.rn]);
            const int32_t b = (i.sub & 1) ? s16_hi(r[i.rm]) : s16_lo(r[i.rm]);
            const uint64_t acc = (static_cast<uint64_t>(r[i.rd]) << 32) | r[i.rs];
            const uint64_t res = acc + static_cast<uint64_t>(static_cast<int64_t>(a) * b);
            r[i.rs] = static_cast<uint32_t>(res);
            r[i.rd] = static_cast<uint32_t>(res >> 32);
            break;
        }
        case OP_SMUAD:
        case OP_SMUSD: {
            const uint32_t m = (i.sub & 1) ? std::rotr(r[i.rm], 16) : r[i.rm];
            const int64_t p1 = static_cast<int64_t>(s16_lo(r[i.rn])) * s16_lo(m);
            const int64_t p2 = static_cast<int64_t>(s16_hi(r[i.rn])) * s16_hi(m);
            int64_t sum = i.op == OP_SMUAD ? p1 + p2 : p1 - p2;
            if (i.rs != 15)
                sum += static_cast<int32_t>(r[i.rs]);
            if (sum != static_cast<int32_t>(sum))
                q = 1;
            r[i.rd] = static_cast<uint32_t>(sum);
            break;
        }
        case OP_SMLALD:
        case OP_SMLSLD: {
            const uint32_t m = (i.sub & 1) ? std::rotr(r[i.rm], 16) : r[i.rm];
            const int64_t p1 = static_cast<int64_t>(s16_lo(r[i.rn])) * s16_lo(m);
            const int64_t p2 = static_cast<int64_t>(s16_hi(r[i.rn])) * s16_hi(m);
            const uint64_t acc = (static_cast<uint64_t>(r[i.rd]) << 32) | r[i.rs];
            const uint64_t res = acc + static_cast<uint64_t>(i.op == OP_SMLALD ? p1 + p2 : p1 - p2);
            r[i.rs] = static_cast<uint32_t>(res);
            r[i.rd] = static_cast<uint32_t>(res >> 32);
            break;
        }
        case OP_SMMUL:
        case OP_SMMLS: {
            const int64_t product = static_cast<int64_t>(static_cast<int32_t>(r[i.rn])) * static_cast<int32_t>(r[i.rm]);
            int64_t value;
            if (i.op == OP_SMMLS)
                value = static_cast<int64_t>(static_cast<uint64_t>(r[i.rs]) << 32) - product;
            else
                value = (i.rs != 15 ? static_cast<int64_t>(static_cast<uint64_t>(r[i.rs]) << 32) : 0) + product;
            if (i.sub & 1)
                value += 0x80000000ll;
            r[i.rd] = static_cast<uint32_t>(static_cast<uint64_t>(value) >> 32);
            break;
        }
        case OP_SDIV: {
            const int32_t n = static_cast<int32_t>(r[i.rn]), d = static_cast<int32_t>(r[i.rm]);
            int32_t res;
            if (d == 0)
                res = 0;
            else if (n == INT32_MIN && d == -1)
                res = INT32_MIN;
            else
                res = n / d;
            r[i.rd] = static_cast<uint32_t>(res);
            break;
        }
        case OP_UDIV:
            r[i.rd] = r[i.rm] == 0 ? 0 : r[i.rn] / r[i.rm];
            break;
        case OP_USAD8: {
            uint32_t sum = 0;
            for (int lane = 0; lane < 4; lane++) {
                const int32_t x = (r[i.rn] >> (lane * 8)) & 0xFF, y = (r[i.rm] >> (lane * 8)) & 0xFF;
                sum += static_cast<uint32_t>(x > y ? x - y : y - x);
            }
            if (i.rs != 15)
                sum += r[i.rs];
            r[i.rd] = sum;
            break;
        }
        case OP_QADD:
        case OP_QSUB:
        case OP_QDADD:
        case OP_QDSUB: {
            bool sat = false;
            int64_t second = static_cast<int32_t>(r[i.rn]);
            if (i.op == OP_QDADD || i.op == OP_QDSUB)
                second = sat_signed(second * 2, 32, sat);
            const int64_t first = static_cast<int32_t>(r[i.rm]);
            const int64_t sum = (i.op == OP_QADD || i.op == OP_QDADD) ? first + second : first - second;
            r[i.rd] = static_cast<uint32_t>(sat_signed(sum, 32, sat));
            if (sat)
                q = 1;
            break;
        }
        case OP_SSAT:
        case OP_USAT: {
            uint32_t carry = 0;
            const uint32_t operand = shift_c(r[i.rn], i.sub, i.aux, carry);
            bool sat = false;
            if (i.op == OP_SSAT)
                r[i.rd] = static_cast<uint32_t>(sat_signed(static_cast<int32_t>(operand), i.imm, sat));
            else
                r[i.rd] = sat_unsigned(static_cast<int32_t>(operand), i.imm, sat);
            if (sat)
                q = 1;
            break;
        }
        case OP_SSAT16:
        case OP_USAT16: {
            bool sat = false;
            uint32_t res = 0;
            for (int lane = 0; lane < 2; lane++) {
                const int32_t v = static_cast<int16_t>(r[i.rn] >> (lane * 16));
                const uint32_t out = i.op == OP_SSAT16 ? static_cast<uint32_t>(sat_signed(v, i.imm, sat)) : sat_unsigned(v, i.imm, sat);
                res |= (out & 0xFFFF) << (lane * 16);
            }
            r[i.rd] = res;
            if (sat)
                q = 1;
            break;
        }
        case OP_PKH: {
            if (i.sub == 0) {
                const uint32_t shifted = i.imm >= 32 ? 0 : r[i.rm] << i.imm;
                r[i.rd] = (shifted & 0xFFFF0000u) | (r[i.rn] & 0xFFFF);
            } else {
                const uint32_t shifted = static_cast<uint32_t>(static_cast<int32_t>(r[i.rm]) >> (i.imm >= 32 ? 31 : i.imm));
                r[i.rd] = (r[i.rn] & 0xFFFF0000u) | (shifted & 0xFFFF);
            }
            break;
        }
        case OP_SEL: {
            uint32_t res = 0;
            for (int lane = 0; lane < 4; lane++) {
                const uint32_t mask = 0xFFu << (lane * 8);
                res |= ((ge >> lane) & 1 ? r[i.rn] : r[i.rm]) & mask;
            }
            r[i.rd] = res;
            break;
        }
        case OP_PAR:
            r[i.rd] = parallel(*this, i.sub, i.aux, r[i.rn], r[i.rm]);
            break;
        case OP_CLZ:
            r[i.rd] = static_cast<uint32_t>(std::countl_zero(r[i.rm]));
            break;
        case OP_RBIT:
            r[i.rd] = rbit(r[i.rm]);
            break;
        case OP_REV:
            r[i.rd] = std::byteswap(r[i.rm]);
            break;
        case OP_REV16:
            r[i.rd] = rev16(r[i.rm]);
            break;
        case OP_REVSH:
            r[i.rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(std::byteswap(static_cast<uint16_t>(r[i.rm])))));
            break;
        case OP_BFC:
        case OP_BFI: {
            const uint32_t width = i.aux, lsb = i.imm;
            if (lsb + width > 32)
                break;
            const uint32_t mask = (width == 32 ? 0xFFFFFFFFu : ((1u << width) - 1)) << lsb;
            const uint32_t source = i.op == OP_BFI ? (r[i.rn] << lsb) : 0;
            r[i.rd] = (r[i.rd] & ~mask) | (source & mask);
            break;
        }
        case OP_SBFX:
        case OP_UBFX: {
            const uint32_t width = i.aux, lsb = i.imm;
            if (lsb + width > 32)
                break;
            const uint32_t value = r[i.rn] >> lsb;
            if (i.op == OP_UBFX)
                r[i.rd] = width == 32 ? value : (value & ((1u << width) - 1));
            else
                r[i.rd] = sign_extend(value, width);
            break;
        }
        case OP_EXT:
            r[i.rd] = extend(i.sub, r[i.rm], i.imm, i.rn == 15 ? 0 : r[i.rn], i.rn != 15);
            break;
        case OP_MRS:
            r[i.rd] = cpsr();
            break;
        case OP_MSR: {
            const uint32_t value = (i.sub & 1) ? i.aux : r[i.rn];
            if (i.sub & 2)
                break; // SPSR
            if (i.imm & 8) {
                nzcv = value & 0xF0000000u;
                q = (value >> 27) & 1;
            }
            if (i.imm & 4)
                ge = (value >> 16) & 0xF;
            break;
        }
        case OP_CLREX:
            clear_exclusive();
            break;
        case OP_CP15_MRC:
            cp15_access(*this, i, true);
            break;
        case OP_CP15_MCR:
            cp15_access(*this, i, false);
            break;
        case OP_CP15_MRRC:
        case OP_CP15_MCRR:
            break;
        case OP_HANDLER:
            i.fn(*this, i);
            if (faulted)
                goto fault;
            break;
        case OP_SVC:
            r[15] = i.pc + i.size();
            itstate = it_advance(i.it);
            exit = { ExitKind::import, 0, step };
            return true;
        case OP_BKPT:
            r[15] = i.pc;
            itstate = i.it;
            exit = { ExitKind::stopped, 0, true };
            return true;
        case OP_WFI:
            r[15] = i.pc + i.size();
            itstate = it_advance(i.it);
            exit = { ExitKind::returned, r[0], false };
            return true;
        default:
            break;
        }
    next:
        (void)step_done_early;
#if INTERP_THREADED
        if (fast_mode) {
            ip = insts + index + 1;
            goto dispatch;
        }
#endif
        if (step) {
            r[15] = (i.flags & F_END) ? next_pc : i.pc + i.size();
            itstate = i.op == OP_IT ? static_cast<uint8_t>(i.imm) : it_advance(i.it);
            return false;
        }
    }
    r[15] = next_pc;
    itstate = block->end_it;
    return false;

fault:
    // The instruction that faulted ran no further
    {
        const Inst *bad = nullptr;
        for (size_t index = 0; index < count; index++) {
            if (insts[index].pc == current_pc) {
                bad = &insts[index];
                break;
            }
        }
        r[15] = current_pc;
        itstate = bad ? bad->it : itstate;
    }
    faulted = false;
    exit = { ExitKind::fault, 0, false };
    return true;
}

} // namespace interp
