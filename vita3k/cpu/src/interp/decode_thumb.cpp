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

// The T32 decoder, for the 16-bit and 32-bit Thumb instructions. They decode to the same
// operations as A32, so the executor doesn't know which set an instruction came from.

#include "alu.h"
#include "decode.h"

namespace interp {

namespace {

constexpr uint8_t DP_AND = 0, DP_EOR = 1, DP_SUB = 2, DP_RSB = 3, DP_ADD = 4, DP_ADC = 5, DP_SBC = 6,
                  DP_TST = 8, DP_TEQ = 9, DP_CMP = 10, DP_CMN = 11, DP_ORR = 12, DP_MOV = 13, DP_BIC = 14,
                  DP_MVN = 15, DP_ORN = 16;

void undef(Inst &i, uint32_t w) {
    i.op = OP_UNDEF;
    i.imm = w;
    i.flags |= F_END;
}

void norm_imm_shift(uint32_t type, uint32_t amount, uint32_t &out_type, uint32_t &out_amount) {
    out_type = type;
    out_amount = amount;
    if (amount == 0) {
        if (type == SHIFT_LSR || type == SHIFT_ASR)
            out_amount = 32;
        else if (type == SHIFT_ROR)
            out_type = SHIFT_RRX;
    }
}

// rd = rn op imm
void dp_imm(Inst &i, uint32_t opcode, uint32_t rd, uint32_t rn, uint32_t imm, uint32_t carry, bool s) {
    i.op = OP_DP_IMM;
    i.sub = static_cast<uint8_t>(opcode);
    i.rd = static_cast<uint8_t>(rd);
    i.rn = static_cast<uint8_t>(rn);
    i.imm = imm;
    i.aux = carry;
    if (s || (opcode >= DP_TST && opcode <= DP_CMN))
        i.flags |= F_S;
    if (!(opcode >= DP_TST && opcode <= DP_CMN) && rd == 15)
        i.flags |= F_END;
}

// rd = rn op (rm shifted by an immediate)
void dp_rsi(Inst &i, uint32_t opcode, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type, uint32_t amount, bool s) {
    i.op = OP_DP_RSI;
    i.sub = static_cast<uint8_t>(opcode);
    i.rd = static_cast<uint8_t>(rd);
    i.rn = static_cast<uint8_t>(rn);
    i.rm = static_cast<uint8_t>(rm);
    uint32_t t, a;
    norm_imm_shift(type, amount, t, a);
    i.aux = t;
    i.imm = a;
    if (s || (opcode >= DP_TST && opcode <= DP_CMN))
        i.flags |= F_S;
    if (!(opcode >= DP_TST && opcode <= DP_CMN) && rd == 15)
        i.flags |= F_END;
}

// rd = rn op (rm shifted by rs)
void dp_rsr(Inst &i, uint32_t opcode, uint32_t rd, uint32_t rn, uint32_t rm, uint32_t type, uint32_t rs, bool s) {
    i.op = OP_DP_RSR;
    i.sub = static_cast<uint8_t>(opcode);
    i.rd = static_cast<uint8_t>(rd);
    i.rn = static_cast<uint8_t>(rn);
    i.rm = static_cast<uint8_t>(rm);
    i.rs = static_cast<uint8_t>(rs);
    i.aux = type;
    if (s)
        i.flags |= F_S;
    if (rd == 15)
        i.flags |= F_END;
}

void ldst_imm(Inst &i, uint32_t kind, uint32_t rt, uint32_t rn, uint32_t imm, uint32_t aux) {
    i.op = OP_LDST;
    i.sub = static_cast<uint8_t>(kind);
    i.rd = static_cast<uint8_t>(rt);
    i.rn = static_cast<uint8_t>(rn);
    i.imm = imm;
    i.aux = aux;
    if (kind >= LS_LDR && kind <= LS_LDRSH && rt == 15)
        i.flags |= F_END;
}

void ldst_reg(Inst &i, uint32_t kind, uint32_t rt, uint32_t rn, uint32_t rm, uint32_t shift) {
    i.op = OP_LDST;
    i.sub = static_cast<uint8_t>(kind);
    i.rd = static_cast<uint8_t>(rt);
    i.rn = static_cast<uint8_t>(rn);
    i.rm = static_cast<uint8_t>(rm);
    i.imm = shift;
    i.aux = LS_P | LS_U | LS_REG;
    if (kind >= LS_LDR && kind <= LS_LDRSH && rt == 15)
        i.flags |= F_END;
}

void decode_t16(uint32_t pc, uint16_t h, uint8_t it, Inst &i, uint8_t &new_it) {
    const bool in_it = (it & 0xF) != 0;
    const bool s = !in_it;
    const uint32_t rd3 = bits(h, 2, 0), rm3 = bits(h, 5, 3);
    switch (bits(h, 15, 13)) {
    case 0: {
        const uint32_t op = bits(h, 12, 11);
        if (op != 3) { // LSL, LSR, ASR immediate
            dp_rsi(i, DP_MOV, rd3, 0, rm3, op, bits(h, 10, 6), s);
            return;
        }
        const uint32_t sub = bit(h, 9);
        if (bit(h, 10))
            dp_imm(i, sub ? DP_SUB : DP_ADD, rd3, rm3, bits(h, 8, 6), 0, s);
        else
            dp_rsi(i, sub ? DP_SUB : DP_ADD, rd3, rm3, bits(h, 8, 6), SHIFT_LSL, 0, s);
        return;
    }
    case 1: {
        static constexpr uint8_t ops[4] = { DP_MOV, DP_CMP, DP_ADD, DP_SUB };
        const uint32_t rd = bits(h, 10, 8);
        dp_imm(i, ops[bits(h, 12, 11)], rd, rd, bits(h, 7, 0), 0, s);
        return;
    }
    case 2:
        break;
    case 3: {
        // LDR, STR, LDRB, STRB with an immediate offset
        const bool byte = bit(h, 12), load = bit(h, 11);
        const uint32_t imm = bits(h, 10, 6) << (byte ? 0 : 2);
        ldst_imm(i, load ? (byte ? LS_LDRB : LS_LDR) : (byte ? LS_STRB : LS_STR), rd3, rm3, imm, LS_P | LS_U);
        return;
    }
    case 4:
        if (!bit(h, 12)) {
            ldst_imm(i, bit(h, 11) ? LS_LDRH : LS_STRH, rd3, rm3, bits(h, 10, 6) << 1, LS_P | LS_U);
        } else {
            ldst_imm(i, bit(h, 11) ? LS_LDR : LS_STR, bits(h, 10, 8), 13, bits(h, 7, 0) << 2, LS_P | LS_U);
        }
        return;
    case 5:
        if (!bit(h, 12)) { // ADR, ADD Rd, SP, #imm
            const uint32_t rd = bits(h, 10, 8), imm = bits(h, 7, 0) << 2;
            if (bit(h, 11)) {
                dp_imm(i, DP_ADD, rd, 13, imm, 0, false);
            } else {
                dp_imm(i, DP_ADD, rd, 15, imm, 0, false);
                i.flags |= F_PCREAD | F_PCALIGN;
            }
            return;
        }
        break;
    default:
        break;
    }
    // Everything that is left, by the top bits
    const uint32_t top = bits(h, 15, 10);
    if (top == 0x10) { // 010000 data processing
        const uint32_t op = bits(h, 9, 6);
        const uint32_t rd = rd3, rm = rm3;
        switch (op) {
        case 0: dp_rsi(i, DP_AND, rd, rd, rm, 0, 0, s); break;
        case 1: dp_rsi(i, DP_EOR, rd, rd, rm, 0, 0, s); break;
        case 2: dp_rsr(i, DP_MOV, rd, 0, rd, SHIFT_LSL, rm, s); break;
        case 3: dp_rsr(i, DP_MOV, rd, 0, rd, SHIFT_LSR, rm, s); break;
        case 4: dp_rsr(i, DP_MOV, rd, 0, rd, SHIFT_ASR, rm, s); break;
        case 5: dp_rsi(i, DP_ADC, rd, rd, rm, 0, 0, s); break;
        case 6: dp_rsi(i, DP_SBC, rd, rd, rm, 0, 0, s); break;
        case 7: dp_rsr(i, DP_MOV, rd, 0, rd, SHIFT_ROR, rm, s); break;
        case 8: dp_rsi(i, DP_TST, 0, rd, rm, 0, 0, true); break;
        case 9: dp_imm(i, DP_RSB, rd, rm, 0, 0, s); break;
        case 10: dp_rsi(i, DP_CMP, 0, rd, rm, 0, 0, true); break;
        case 11: dp_rsi(i, DP_CMN, 0, rd, rm, 0, 0, true); break;
        case 12: dp_rsi(i, DP_ORR, rd, rd, rm, 0, 0, s); break;
        case 13:
            i.op = OP_MUL;
            i.rd = static_cast<uint8_t>(rd);
            i.rn = static_cast<uint8_t>(rm);
            i.rm = static_cast<uint8_t>(rd);
            if (s)
                i.flags |= F_S;
            break;
        case 14: dp_rsi(i, DP_BIC, rd, rd, rm, 0, 0, s); break;
        default: dp_rsi(i, DP_MVN, rd, 0, rm, 0, 0, s); break;
        }
        return;
    }
    if (top == 0x11) { // 010001 special data and branch exchange
        const uint32_t op = bits(h, 9, 8);
        const uint32_t rm = bits(h, 6, 3);
        const uint32_t rdn = (bit(h, 7) << 3) | rd3;
        if (op == 3) {
            i.op = bit(h, 7) ? OP_BLX_R : OP_BX;
            i.rm = static_cast<uint8_t>(rm);
            i.flags |= F_END;
        } else if (op == 0) {
            dp_rsi(i, DP_ADD, rdn, rdn, rm, 0, 0, false);
        } else if (op == 1) {
            dp_rsi(i, DP_CMP, 0, rdn, rm, 0, 0, true);
        } else {
            dp_rsi(i, DP_MOV, rdn, 0, rm, 0, 0, false);
        }
        return;
    }
    if (bits(h, 15, 11) == 9) { // 01001 LDR literal
        ldst_imm(i, LS_LDR, bits(h, 10, 8), 15, bits(h, 7, 0) << 2, LS_P | LS_U);
        i.flags |= F_PCREAD | F_PCALIGN;
        return;
    }
    if (bits(h, 15, 12) == 5) { // 0101 load and store register offset
        static constexpr uint8_t kinds[8] = { LS_STR, LS_STRH, LS_STRB, LS_LDRSB, LS_LDR, LS_LDRH, LS_LDRB, LS_LDRSH };
        ldst_reg(i, kinds[bits(h, 11, 9)], rd3, rm3, bits(h, 8, 6), 0);
        return;
    }
    if (bits(h, 15, 12) == 0xB) { // miscellaneous
        const uint32_t m = bits(h, 11, 8);
        if (m == 0) { // ADD, SUB SP
            dp_imm(i, bit(h, 7) ? DP_SUB : DP_ADD, 13, 13, bits(h, 6, 0) << 2, 0, false);
        } else if ((m & 5) == 1) { // CBZ, CBNZ
            i.op = OP_CBZ;
            i.sub = static_cast<uint8_t>(bit(h, 11));
            i.rn = rd3;
            i.imm = pc + 4 + ((bit(h, 9) << 6) | (bits(h, 7, 3) << 1));
            i.flags |= F_END;
        } else if (m == 2) {
            i.op = OP_EXT;
            static constexpr uint8_t kinds[4] = { 2, 0, 3, 1 }; // SXTH, SXTB, UXTH, UXTB
            i.sub = kinds[bits(h, 7, 6)];
            i.rd = rd3;
            i.rm = rm3;
            i.rn = 15;
            i.imm = 0;
        } else if (m == 4 || m == 5) { // PUSH
            i.op = OP_STM;
            i.rn = 13;
            i.imm = bits(h, 7, 0) | (bit(h, 8) << 14);
            i.aux = LS_P | LS_W; // decrement before
        } else if (m == 0xC || m == 0xD) { // POP
            i.op = OP_LDM;
            i.rn = 13;
            i.imm = bits(h, 7, 0) | (bit(h, 8) << 15);
            i.aux = LS_U | LS_W;
            if (bit(h, 8))
                i.flags |= F_END;
        } else if (m == 0xA) {
            const uint32_t op = bits(h, 7, 6);
            if (op == 2) {
                undef(i, h);
                return;
            }
            i.op = op == 0 ? OP_REV : op == 1 ? OP_REV16 : OP_REVSH;
            i.rd = rd3;
            i.rm = rm3;
        } else if (m == 0xE) {
            i.op = OP_BKPT;
            i.imm = bits(h, 7, 0);
            i.flags |= F_END;
        } else if (m == 0xF) {
            const uint32_t mask = bits(h, 3, 0);
            if (mask != 0) {
                i.op = OP_IT;
                i.imm = bits(h, 7, 0);
                new_it = static_cast<uint8_t>(bits(h, 7, 0));
            } else if (bits(h, 7, 4) == 3) {
                i.op = OP_WFI;
                i.flags |= F_END;
            } else {
                i.op = OP_NOP;
            }
        } else if (m == 6) { // CPS
            i.op = OP_NOP;
        } else {
            undef(i, h);
        }
        return;
    }
    if (bits(h, 15, 12) == 0xC) { // LDM, STM
        i.op = bit(h, 11) ? OP_LDM : OP_STM;
        i.rn = static_cast<uint8_t>(bits(h, 10, 8));
        i.imm = bits(h, 7, 0);
        i.aux = LS_U | LS_W;
        // A load that has the base in the list keeps the loaded value
        if (bit(h, 11) && ((i.imm >> i.rn) & 1))
            i.aux &= ~LS_W;
        return;
    }
    if (bits(h, 15, 12) == 0xD) {
        const uint32_t cond = bits(h, 11, 8);
        if (cond == 0xE) {
            undef(i, h);
            return;
        }
        if (cond == 0xF) {
            i.op = OP_SVC;
            i.imm = bits(h, 7, 0);
            i.flags |= F_END;
            return;
        }
        i.op = OP_B;
        i.cond = static_cast<uint8_t>(cond);
        i.imm = pc + 4 + (sign_extend(bits(h, 7, 0), 8) << 1);
        i.flags |= F_END;
        return;
    }
    if (bits(h, 15, 11) == 0x1C) { // E000 B
        i.op = OP_B;
        i.imm = pc + 4 + (sign_extend(bits(h, 10, 0), 11) << 1);
        i.flags |= F_END;
        return;
    }
    undef(i, h);
}

// Maps a T32 coprocessor, VFP or Advanced SIMD instruction to the A32 word with the same fields
void decode_t32_coproc([[maybe_unused]] uint32_t pc, uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    if ((h1 & 0xEF00) == 0xEF00) {
        // Advanced SIMD data processing
        const uint32_t arm = 0xF2000000 | ((h1 & 0x1000u) << 12) | ((h1 & 0xFFu) << 16) | h2;
        i.op = OP_HANDLER;
        i.imm = arm;
        if (!decode_neon(arm, true, i))
            undef(i, w32);
        return;
    }
    if ((h1 & 0xFF10) == 0xF900) {
        const uint32_t arm = 0xF4000000 | ((h1 & 0xFFu) << 16) | h2;
        i.op = OP_HANDLER;
        i.imm = arm;
        i.flags |= F_PCREAD | F_PCALIGN;
        if (!decode_neon(arm, true, i))
            undef(i, w32);
        return;
    }
    if ((h1 >> 12) != 0xE) {
        undef(i, w32);
        return;
    }
    const uint32_t arm = 0xE0000000 | ((h1 & 0x0FFFu) << 16) | h2;
    const uint32_t cp = bits(arm, 11, 8);
    if (cp == 10 || cp == 11) {
        i.op = OP_HANDLER;
        i.imm = arm;
        if (bits(arm, 27, 25) == 6)
            i.flags |= F_PCREAD | F_PCALIGN;
        if (!decode_vfp(arm, true, i))
            undef(i, w32);
        return;
    }
    if (cp == 15) {
        const uint32_t kind = bits(arm, 27, 24);
        i.imm = arm;
        if (kind == 0xE && bit(arm, 4)) {
            i.op = bit(arm, 20) ? OP_CP15_MRC : OP_CP15_MCR;
            i.rd = static_cast<uint8_t>(bits(arm, 15, 12));
            return;
        }
        if (kind == 0xC && bits(arm, 27, 21) == 0x62) {
            i.op = bit(arm, 20) ? OP_CP15_MRRC : OP_CP15_MCRR;
            return;
        }
    }
    undef(i, w32);
}

void decode_t32_ldst_multiple(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t op = bits(h1, 8, 7);
    const bool wb = bit(h1, 5), load = bit(h1, 4);
    if (op == 0 || op == 3) { // SRS, RFE
        undef(i, w32);
        return;
    }
    i.op = load ? OP_LDM : OP_STM;
    i.rn = static_cast<uint8_t>(bits(h1, 3, 0));
    i.imm = h2;
    i.aux = (op == 1 ? LS_U : LS_P) | (wb ? LS_W : 0);
    if (load && bit(h2, 15))
        i.flags |= F_END;
}

void decode_t32_ldst_dual_excl(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const bool p = bit(h1, 8), u = bit(h1, 7), wb = bit(h1, 5), l = bit(h1, 4);
    const uint32_t rn = bits(h1, 3, 0);
    if (!p && !wb) {
        // Exclusive accesses and table branches
        if (bit(h1, 7) == 0) { // LDREX, STREX
            i.op = OP_LDST;
            i.rn = static_cast<uint8_t>(rn);
            i.imm = bits(h2, 7, 0) << 2;
            if (l) {
                i.sub = LS_LDREX;
                i.rd = static_cast<uint8_t>(bits(h2, 15, 12));
                if (i.rd == 15)
                    i.flags |= F_END;
            } else {
                i.sub = LS_STREX;
                i.rm = static_cast<uint8_t>(bits(h2, 15, 12));
                i.rd = static_cast<uint8_t>(bits(h2, 11, 8));
            }
            return;
        }
        const uint32_t op = bits(h2, 7, 4);
        if (l && bits(h2, 15, 8) == 0xF0 && op <= 1) { // TBB, TBH
            i.op = op == 0 ? OP_TBB : OP_TBH;
            i.rn = static_cast<uint8_t>(rn);
            i.rm = static_cast<uint8_t>(bits(h2, 3, 0));
            i.flags |= F_END;
            return;
        }
        const uint32_t kind = op & 3; // 0 B, 1 H, 3 D
        if (kind == 2) {
            undef(i, w32);
            return;
        }
        i.op = OP_LDST;
        i.rn = static_cast<uint8_t>(rn);
        i.imm = 0;
        if (l) {
            i.sub = static_cast<uint8_t>(kind == 0 ? LS_LDREXB : kind == 1 ? LS_LDREXH : LS_LDREXD);
            i.rd = static_cast<uint8_t>(bits(h2, 15, 12));
            i.rs = static_cast<uint8_t>(bits(h2, 11, 8));
            if (i.rd == 15)
                i.flags |= F_END;
        } else {
            i.sub = static_cast<uint8_t>(kind == 0 ? LS_STREXB : kind == 1 ? LS_STREXH : LS_STREXD);
            i.rm = static_cast<uint8_t>(bits(h2, 15, 12));
            i.rs = static_cast<uint8_t>(bits(h2, 11, 8));
            i.rd = static_cast<uint8_t>(bits(h2, 3, 0));
        }
        return;
    }
    // LDRD, STRD with an immediate
    i.op = OP_LDST;
    i.sub = l ? LS_LDRD : LS_STRD;
    i.rn = static_cast<uint8_t>(rn);
    i.rd = static_cast<uint8_t>(bits(h2, 15, 12));
    i.rs = static_cast<uint8_t>(bits(h2, 11, 8));
    i.imm = bits(h2, 7, 0) << 2;
    i.aux = (p ? LS_P : 0) | (u ? LS_U : 0) | ((wb || !p) ? LS_W : 0);
    if (rn == 15 && l) {
        i.flags |= F_PCREAD | F_PCALIGN;
        i.aux &= ~LS_W;
    }
    if (l && (i.rd == 15 || i.rs == 15))
        i.flags |= F_END;
}

// The shifted register and modified immediate data processing
void decode_t32_dp_common(uint32_t opc, bool s, uint32_t rn, uint32_t rd, bool imm_form, Inst &i, uint32_t imm_or_rm, uint32_t type, uint32_t amount, uint32_t carry_ctl) {
    uint32_t op;
    bool test = false;
    bool use_rn = true;
    switch (opc) {
    case 0:
        if (rd == 15 && s) {
            op = DP_TST;
            test = true;
        } else {
            op = DP_AND;
        }
        break;
    case 1: op = DP_BIC; break;
    case 2:
        if (rn == 15) {
            op = DP_MOV;
            use_rn = false;
        } else {
            op = DP_ORR;
        }
        break;
    case 3:
        if (rn == 15) {
            op = DP_MVN;
            use_rn = false;
        } else {
            op = DP_ORN;
        }
        break;
    case 4:
        if (rd == 15 && s) {
            op = DP_TEQ;
            test = true;
        } else {
            op = DP_EOR;
        }
        break;
    case 8:
        if (rd == 15 && s) {
            op = DP_CMN;
            test = true;
        } else {
            op = DP_ADD;
        }
        break;
    case 10: op = DP_ADC; break;
    case 11: op = DP_SBC; break;
    case 13:
        if (rd == 15 && s) {
            op = DP_CMP;
            test = true;
        } else {
            op = DP_SUB;
        }
        break;
    case 14: op = DP_RSB; break;
    default:
        i.op = OP_UNDEF;
        i.flags |= F_END;
        return;
    }
    const uint32_t d = test ? 0 : rd;
    const uint32_t n = use_rn ? rn : 0;
    if (imm_form)
        dp_imm(i, op, d, n, imm_or_rm, carry_ctl, s);
    else
        dp_rsi(i, op, d, n, imm_or_rm, type, amount, s);
}

void decode_t32_dp_shifted(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t opc = bits(h1, 8, 5);
    const bool s = bit(h1, 4);
    const uint32_t rn = bits(h1, 3, 0), rd = bits(h2, 11, 8), rm = bits(h2, 3, 0);
    const uint32_t amount = (bits(h2, 14, 12) << 2) | bits(h2, 7, 6);
    const uint32_t type = bits(h2, 5, 4);
    if (opc == 6) { // PKHBT, PKHTB
        if (s || bit(h2, 4)) {
            undef(i, (static_cast<uint32_t>(h1) << 16) | h2);
            return;
        }
        i.op = OP_PKH;
        i.sub = static_cast<uint8_t>(bit(h2, 5));
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        i.rm = static_cast<uint8_t>(rm);
        i.imm = (i.sub && amount == 0) ? 32 : amount;
        return;
    }
    decode_t32_dp_common(opc, s, rn, rd, false, i, rm, type, amount, 0);
}

void decode_t32_dp_modimm(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t opc = bits(h1, 8, 5);
    const bool s = bit(h1, 4);
    const uint32_t rn = bits(h1, 3, 0), rd = bits(h2, 11, 8);
    const uint32_t imm12 = (bit(h1, 10) << 11) | (bits(h2, 14, 12) << 8) | bits(h2, 7, 0);
    uint32_t carry;
    const uint32_t imm = thumb_expand_imm(imm12, carry);
    decode_t32_dp_common(opc, s, rn, rd, true, i, imm, 0, 0, carry);
}

void decode_t32_plain_imm(uint32_t pc, uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t op = bits(h1, 8, 4);
    const uint32_t rn = bits(h1, 3, 0), rd = bits(h2, 11, 8);
    const uint32_t imm12 = (bit(h1, 10) << 11) | (bits(h2, 14, 12) << 8) | bits(h2, 7, 0);
    const uint32_t imm5 = (bits(h2, 14, 12) << 2) | bits(h2, 7, 6);
    switch (op) {
    case 0x00: // ADDW, ADR
    case 0x0A: // SUBW
        dp_imm(i, op == 0 ? DP_ADD : DP_SUB, rd, rn, imm12, 0, false);
        if (rn == 15)
            i.flags |= F_PCREAD | F_PCALIGN;
        return;
    case 0x04: // MOVW
    case 0x0C: // MOVT
        i.op = op == 4 ? OP_MOVW : OP_MOVT;
        i.rd = static_cast<uint8_t>(rd);
        i.imm = (bits(h1, 3, 0) << 12) | imm12;
        return;
    case 0x10: // SSAT
    case 0x12:
    case 0x18: // USAT
    case 0x1A: {
        const bool sat_signed = op < 0x18;
        const bool sh = bit(h1, 5);
        if (sh && imm5 == 0 && !bit(h2, 7) && !bit(h2, 6)) {
            // SSAT16, USAT16
            i.op = sat_signed ? OP_SSAT16 : OP_USAT16;
            i.imm = bits(h2, 4, 0) + (sat_signed ? 1 : 0);
        } else {
            i.op = sat_signed ? OP_SSAT : OP_USAT;
            i.imm = bits(h2, 4, 0) + (sat_signed ? 1 : 0);
            i.sub = sh ? SHIFT_ASR : SHIFT_LSL;
            i.aux = (sh && imm5 == 0) ? 32 : imm5;
        }
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        return;
    }
    case 0x14: // SBFX
    case 0x1C: // UBFX
        i.op = op == 0x14 ? OP_SBFX : OP_UBFX;
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        i.imm = imm5;
        i.aux = bits(h2, 4, 0) + 1;
        return;
    case 0x16: { // BFI, BFC
        const uint32_t msb = bits(h2, 4, 0);
        if (msb < imm5) {
            undef(i, w32);
            return;
        }
        i.op = rn == 15 ? OP_BFC : OP_BFI;
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        i.imm = imm5;
        i.aux = msb - imm5 + 1;
        return;
    }
    default:
        undef(i, w32);
    }
    (void)pc;
}

void decode_t32_branch_misc(uint32_t pc, uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t op1 = bits(h2, 14, 12);
    const uint32_t s = bit(h1, 10);
    const uint32_t j1 = bit(h2, 13), j2 = bit(h2, 11);
    if ((op1 & 5) == 0) { // conditional branch or misc control
        if (bits(h1, 9, 7) == 7) {
            // Miscellaneous control
            if ((h1 & 0xFFE0) == 0xF380) { // MSR register
                i.op = OP_MSR;
                i.rn = static_cast<uint8_t>(bits(h1, 3, 0));
                i.imm = bits(h2, 11, 8);
                i.sub = bit(h1, 4) ? 2 : 0;
                return;
            }
            if (h1 == 0xF3AF) { // hints
                const uint32_t hint = bits(h2, 7, 0);
                i.op = hint == 3 ? OP_WFI : OP_NOP;
                if (hint == 3)
                    i.flags |= F_END;
                return;
            }
            if (h1 == 0xF3BF) { // barriers
                i.op = bits(h2, 7, 4) == 2 ? OP_CLREX : OP_NOP;
                return;
            }
            if ((h1 & 0xFFEF) == 0xF3EF) { // MRS
                i.op = OP_MRS;
                i.rd = static_cast<uint8_t>(bits(h2, 11, 8));
                i.sub = bit(h1, 4);
                return;
            }
            undef(i, w32);
            return;
        }
        // B<cond>
        i.op = OP_B;
        i.cond = static_cast<uint8_t>(bits(h1, 9, 6));
        const uint32_t imm = (s << 20) | (j2 << 19) | (j1 << 18) | (bits(h1, 5, 0) << 12) | (bits(h2, 10, 0) << 1);
        i.imm = pc + 4 + sign_extend(imm, 21);
        i.flags |= F_END;
        return;
    }
    // B, BL, BLX
    const uint32_t i1 = (j1 ^ s) ^ 1, i2 = (j2 ^ s) ^ 1;
    uint32_t imm = (s << 24) | (i1 << 23) | (i2 << 22) | (bits(h1, 9, 0) << 12) | (bits(h2, 10, 0) << 1);
    imm = sign_extend(imm, 25);
    i.flags |= F_END;
    if (bit(h2, 12) && !bit(h2, 14)) { // B.W
        i.op = OP_B;
        i.imm = pc + 4 + imm;
    } else if (bit(h2, 12)) { // BL
        i.op = OP_BL;
        i.imm = pc + 4 + imm;
    } else { // BLX
        i.op = OP_BLX_I;
        i.imm = ((pc + 4) & ~3u) + (imm & ~3u);
    }
}

void decode_t32_ldst_single(uint32_t pc, uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const bool signed_load = bit(h1, 8);
    const bool imm12 = bit(h1, 7);
    const uint32_t size = bits(h1, 6, 5);
    const bool load = bit(h1, 4);
    const uint32_t rn = bits(h1, 3, 0), rt = bits(h2, 15, 12);
    if (size == 3 || (signed_load && !load)) {
        undef(i, w32);
        return;
    }
    uint32_t kind;
    if (load) {
        static constexpr uint8_t u[3] = { LS_LDRB, LS_LDRH, LS_LDR };
        static constexpr uint8_t sg[3] = { LS_LDRSB, LS_LDRSH, LS_LDR };
        kind = signed_load ? sg[size] : u[size];
    } else {
        static constexpr uint8_t st[3] = { LS_STRB, LS_STRH, LS_STR };
        kind = st[size];
    }
    if (load && rn == 15) { // literal. A load with Rt = PC is a preload.
        if (rt == 15 && kind != LS_LDR) {
            i.op = OP_NOP;
            return;
        }
        ldst_imm(i, kind, rt, 15, bits(h2, 11, 0), LS_P | (imm12 ? LS_U : 0) | (bit(h1, 7) ? LS_U : 0));
        i.aux = LS_P | (bit(h1, 7) ? LS_U : 0);
        i.flags |= F_PCREAD | F_PCALIGN;
        return;
    }
    if (load && rt == 15 && kind != LS_LDR) { // PLD, PLI
        i.op = OP_NOP;
        return;
    }
    if (imm12) {
        ldst_imm(i, kind, rt, rn, bits(h2, 11, 0), LS_P | LS_U);
        return;
    }
    if (bit(h2, 11)) {
        const bool p = bit(h2, 10), u = bit(h2, 9), wb = bit(h2, 8);
        if (bits(h2, 11, 8) == 0xE) { // LDRT, STRT act as a plain offset in user mode
            ldst_imm(i, kind, rt, rn, bits(h2, 7, 0), LS_P | LS_U);
            return;
        }
        if (!p && !wb) {
            undef(i, w32);
            return;
        }
        ldst_imm(i, kind, rt, rn, bits(h2, 7, 0), (p ? LS_P : 0) | (u ? LS_U : 0) | ((wb || !p) ? LS_W : 0));
        return;
    }
    if (bits(h2, 11, 6) != 0) {
        undef(i, w32);
        return;
    }
    ldst_reg(i, kind, rt, rn, bits(h2, 3, 0), bits(h2, 5, 4));
    (void)pc;
}

void decode_t32_dp_register(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t rn = bits(h1, 3, 0), rd = bits(h2, 11, 8), rm = bits(h2, 3, 0);
    if (bits(h2, 15, 12) != 0xF) {
        undef(i, w32);
        return;
    }
    const uint32_t hi = bits(h1, 7, 4);
    if (!bit(h1, 7)) {
        if (!bit(h2, 7)) { // shifts by register
            if (bits(h2, 7, 4) != 0) {
                undef(i, w32);
                return;
            }
            dp_rsr(i, DP_MOV, rd, 0, rn, bits(h1, 6, 5), rm, bit(h1, 4));
            return;
        }
        // Extends
        if (bit(h2, 6)) {
            undef(i, w32);
            return;
        }
        i.op = OP_EXT;
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        i.rm = static_cast<uint8_t>(rm);
        i.imm = bits(h2, 5, 4) * 8;
        static constexpr int8_t kinds[8] = { 2, 3, 4, 5, 0, 1, -1, -1 }; // SXTH UXTH SXTB16 UXTB16 SXTB UXTB
        if (kinds[hi & 7] < 0) {
            undef(i, w32);
            return;
        }
        i.sub = static_cast<uint8_t>(kinds[hi & 7]);
        return;
    }
    const uint32_t op1 = bits(h1, 6, 4);
    if (!bit(h2, 7)) { // parallel add and subtract
        static constexpr int8_t prefix[8] = { 1, 2, 3, -1, 5, 6, 7, -1 };
        static constexpr int8_t operation[8] = { 4, 0, 1, -1, 7, 3, 2, -1 };
        const int p = prefix[bits(h2, 6, 4)], o = operation[op1];
        if (p < 0 || o < 0 || bit(h2, 7)) {
            undef(i, w32);
            return;
        }
        i.op = OP_PAR;
        i.sub = static_cast<uint8_t>(p);
        i.aux = static_cast<uint32_t>(o);
        i.rd = static_cast<uint8_t>(rd);
        i.rn = static_cast<uint8_t>(rn);
        i.rm = static_cast<uint8_t>(rm);
        return;
    }
    // Miscellaneous operations
    const uint32_t op2 = bits(h2, 5, 4);
    i.rd = static_cast<uint8_t>(rd);
    i.rn = static_cast<uint8_t>(rn);
    i.rm = static_cast<uint8_t>(rm);
    switch (op1 & 3) {
    case 0: {
        static constexpr uint16_t ops[4] = { OP_QADD, OP_QDADD, OP_QSUB, OP_QDSUB };
        i.op = ops[op2];
        return;
    }
    case 1: {
        static constexpr uint16_t ops[4] = { OP_REV, OP_REV16, OP_RBIT, OP_REVSH };
        i.op = ops[op2];
        i.rm = static_cast<uint8_t>(rn);
        return;
    }
    case 2:
        if (op2 == 0) {
            i.op = OP_SEL;
            return;
        }
        break;
    default:
        if (op2 == 0) {
            i.op = OP_CLZ;
            i.rm = static_cast<uint8_t>(rn);
            return;
        }
        break;
    }
    undef(i, w32);
}

void decode_t32_multiply(uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t op1 = bits(h1, 6, 4), op2 = bits(h2, 7, 4);
    const uint32_t rn = bits(h1, 3, 0), ra = bits(h2, 15, 12), rd = bits(h2, 11, 8), rm = bits(h2, 3, 0);
    i.rn = static_cast<uint8_t>(rn);
    i.rm = static_cast<uint8_t>(rm);
    if (!bit(h1, 7)) {
        i.rd = static_cast<uint8_t>(rd);
        i.rs = static_cast<uint8_t>(ra);
        switch (op1) {
        case 0:
            if (op2 == 0) {
                i.op = ra == 15 ? OP_MUL : OP_MLA;
            } else if (op2 == 1) {
                i.op = OP_MLS;
            } else {
                undef(i, w32);
            }
            return;
        case 1:
            if (op2 >> 2) {
                undef(i, w32);
                return;
            }
            i.op = ra == 15 ? OP_SMULXY : OP_SMLAXY;
            i.sub = static_cast<uint8_t>(bit(h2, 4) | (bit(h2, 5) << 1));
            return;
        case 2:
        case 4:
            if (op2 >> 1) {
                undef(i, w32);
                return;
            }
            i.op = op1 == 2 ? OP_SMUAD : OP_SMUSD;
            i.sub = static_cast<uint8_t>(bit(h2, 4));
            return;
        case 3:
            if (op2 >> 1) {
                undef(i, w32);
                return;
            }
            i.op = ra == 15 ? OP_SMULWY : OP_SMLAWY;
            i.sub = static_cast<uint8_t>(bit(h2, 4));
            return;
        case 5:
        case 6:
            if (op2 >> 1) {
                undef(i, w32);
                return;
            }
            i.op = op1 == 5 ? OP_SMMUL : OP_SMMLS;
            i.sub = static_cast<uint8_t>(bit(h2, 4));
            return;
        default:
            if (op2 != 0) {
                undef(i, w32);
                return;
            }
            i.op = OP_USAD8;
            return;
        }
    }
    // Long multiplies and divides
    i.rd = static_cast<uint8_t>(rd); // RdHi
    i.rs = static_cast<uint8_t>(ra); // RdLo
    switch (op1) {
    case 0:
        if (op2 == 0) {
            i.op = OP_SMULL;
            return;
        }
        break;
    case 1:
        if (op2 == 15) {
            i.op = OP_SDIV;
            i.rs = 0;
            return;
        }
        break;
    case 2:
        if (op2 == 0) {
            i.op = OP_UMULL;
            return;
        }
        break;
    case 3:
        if (op2 == 15) {
            i.op = OP_UDIV;
            i.rs = 0;
            return;
        }
        break;
    case 4:
        if (op2 == 0) {
            i.op = OP_SMLAL;
            return;
        }
        if ((op2 & 0xC) == 0x8) {
            i.op = OP_SMLALXY;
            i.sub = static_cast<uint8_t>(bit(h2, 4) | (bit(h2, 5) << 1));
            return;
        }
        if ((op2 & 0xE) == 0xC) {
            i.op = OP_SMLALD;
            i.sub = static_cast<uint8_t>(bit(h2, 4));
            return;
        }
        break;
    case 5:
        if ((op2 & 0xE) == 0xC) {
            i.op = OP_SMLSLD;
            i.sub = static_cast<uint8_t>(bit(h2, 4));
            return;
        }
        break;
    case 6:
        if (op2 == 0) {
            i.op = OP_UMLAL;
            return;
        }
        if (op2 == 6) {
            i.op = OP_UMAAL;
            return;
        }
        break;
    default:
        break;
    }
    undef(i, w32);
}

void decode_t32(uint32_t pc, uint16_t h1, uint16_t h2, Inst &i) {
    const uint32_t w32 = (static_cast<uint32_t>(h1) << 16) | h2;
    const uint32_t op1 = bits(h1, 12, 11);
    if ((h1 & 0xEF00) == 0xEF00 || (h1 & 0xFF10) == 0xF900) {
        decode_t32_coproc(pc, h1, h2, i);
        return;
    }
    switch (op1) {
    case 1: // 11101
        if (bit(h1, 10)) {
            decode_t32_coproc(pc, h1, h2, i);
        } else if (!bit(h1, 9)) {
            if (!bit(h1, 6))
                decode_t32_ldst_multiple(h1, h2, i);
            else
                decode_t32_ldst_dual_excl(h1, h2, i);
        } else {
            decode_t32_dp_shifted(h1, h2, i);
        }
        break;
    case 2: // 11110
        if (!bit(h2, 15)) {
            if (!bit(h1, 9))
                decode_t32_dp_modimm(h1, h2, i);
            else
                decode_t32_plain_imm(pc, h1, h2, i);
        } else {
            decode_t32_branch_misc(pc, h1, h2, i);
        }
        break;
    default: // 11111
        if (bit(h1, 10)) {
            decode_t32_coproc(pc, h1, h2, i);
        } else if (!bit(h1, 9)) {
            decode_t32_ldst_single(pc, h1, h2, i);
        } else if (!bit(h1, 8)) {
            decode_t32_dp_register(h1, h2, i);
        } else {
            decode_t32_multiply(h1, h2, i);
        }
        break;
    }
    (void)w32;
}

} // namespace

unsigned decode_t32(uint32_t pc, uint16_t hw1, uint16_t hw2, uint8_t &it, Inst &i) {
    i = Inst{};
    i.pc = pc;
    i.flags = F_THUMB;
    i.it = it;
    // The condition of an instruction in an IT block
    i.cond = (it & 0xF) ? static_cast<uint8_t>(it >> 4) : 14;
    unsigned size;
    uint8_t new_it = it_advance(it);
    if (thumb_is_32bit(hw1)) {
        size = 4;
        decode_t32(pc, hw1, hw2, i);
    } else {
        size = 2;
        i.flags |= F_T16;
        decode_t16(pc, hw1, it, i, new_it);
        // B<cond> in the top byte is an instruction that has its own condition
    }
    // The branch with its own condition can't be in an IT block, and one in it has the condition of the block
    if (i.op == OP_B && (i.flags & F_T16) && bits(hw1, 15, 12) == 0xD && (it & 0xF))
        i.cond = static_cast<uint8_t>(it >> 4);
    if (i.op == OP_B && size == 4 && bit(hw2, 12) == 0 && (it & 0xF))
        i.cond = static_cast<uint8_t>(it >> 4);
    it = new_it;
    note_pc_use(i);
    return size;
}

} // namespace interp
