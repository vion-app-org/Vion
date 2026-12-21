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

// The A32 decoder. Register fields use the names of the manual: rn, rm, rd, and rs for the
// accumulator or low half of a multiply. The shift amount of the immediate forms is already
// normalized: LSR and ASR #0 are #32 and ROR #0 is RRX.

#include "alu.h"
#include "decode.h"

namespace interp {

namespace {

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

void decode_dp(uint32_t w, Inst &i) {
    const uint32_t opcode = bits(w, 24, 21);
    i.sub = static_cast<uint8_t>(opcode);
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rd = static_cast<uint8_t>(bits(w, 15, 12));
    const bool test = opcode >= 8 && opcode <= 11;
    if (bit(w, 20) || test)
        i.flags |= F_S;
    if (!test && i.rd == 15)
        i.flags |= F_END;
    if (bit(w, 25)) {
        const uint32_t imm12 = bits(w, 11, 0);
        i.op = OP_DP_IMM;
        i.imm = arm_expand_imm(imm12);
        i.aux = (imm12 >> 8) ? ((i.imm >> 31) ? 2 : 1) : 0;
    } else if (!bit(w, 4)) {
        i.op = OP_DP_RSI;
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        uint32_t type, amount;
        norm_imm_shift(bits(w, 6, 5), bits(w, 11, 7), type, amount);
        i.aux = type;
        i.imm = amount;
    } else {
        i.op = OP_DP_RSR;
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        i.rs = static_cast<uint8_t>(bits(w, 11, 8));
        i.aux = bits(w, 6, 5);
    }
}

void decode_extra_ldst(uint32_t w, Inst &i) {
    const bool p = bit(w, 24), u = bit(w, 23), imm = bit(w, 22), wb = bit(w, 21), l = bit(w, 20);
    const uint32_t sh = bits(w, 6, 5);
    i.op = OP_LDST;
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rd = static_cast<uint8_t>(bits(w, 15, 12));
    if (l) {
        i.sub = sh == 1 ? LS_LDRH : sh == 2 ? LS_LDRSB : LS_LDRSH;
    } else {
        i.sub = sh == 1 ? LS_STRH : sh == 2 ? LS_LDRD : LS_STRD;
    }
    i.aux = (p ? LS_P : 0) | (u ? LS_U : 0) | ((!p || wb) ? LS_W : 0);
    if (imm) {
        i.imm = (bits(w, 11, 8) << 4) | bits(w, 3, 0);
    } else {
        i.aux |= LS_REG;
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        i.imm = 0; // LSL #0
    }
    if (i.sub == LS_LDRD || i.sub == LS_STRD) {
        if (i.rd & 1) { // Rt must be even
            undef(i, w);
            return;
        }
        i.rs = static_cast<uint8_t>((i.rd + 1) & 15);
    }
    if (l && i.rd == 15)
        i.flags |= F_END;
}

void decode_multiply(uint32_t w, Inst &i) {
    i.rd = static_cast<uint8_t>(bits(w, 19, 16));
    i.rs = static_cast<uint8_t>(bits(w, 15, 12));
    i.rm = static_cast<uint8_t>(bits(w, 11, 8));
    i.rn = static_cast<uint8_t>(bits(w, 3, 0));
    if (bit(w, 20))
        i.flags |= F_S;
    switch (bits(w, 23, 21)) {
    case 0: i.op = OP_MUL; break;
    case 1: i.op = OP_MLA; break;
    case 2:
        if (bit(w, 20))
            return undef(i, w);
        i.op = OP_UMAAL;
        break;
    case 3:
        if (bit(w, 20))
            return undef(i, w);
        i.op = OP_MLS;
        break;
    case 4: i.op = OP_UMULL; break;
    case 5: i.op = OP_UMLAL; break;
    case 6: i.op = OP_SMULL; break;
    default: i.op = OP_SMLAL; break;
    }
    // UMAAL and MLS at bits 23:21 = 2 and 3 only exist with bit 20 clear, bits 23:21 = 2 is UMAAL (0100) and 3 is MLS (0110)
}

void decode_sync(uint32_t w, Inst &i) {
    const uint32_t op = bits(w, 23, 20);
    i.op = OP_LDST;
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    switch (op) {
    case 8: // STREX Rd, Rt, [Rn]
    case 10:
    case 12:
    case 14:
        i.sub = static_cast<uint8_t>(op == 8 ? LS_STREX : op == 10 ? LS_STREXD : op == 12 ? LS_STREXB : LS_STREXH);
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        break;
    case 9:
    case 11:
    case 13:
    case 15:
        i.sub = static_cast<uint8_t>(op == 9 ? LS_LDREX : op == 11 ? LS_LDREXD : op == 13 ? LS_LDREXB : LS_LDREXH);
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        break;
    default:
        return undef(i, w);
    }
    if (i.sub == LS_LDREXD || i.sub == LS_STREXD) {
        const uint32_t rt = i.sub == LS_LDREXD ? i.rd : i.rm;
        if (rt & 1)
            return undef(i, w);
        i.rs = static_cast<uint8_t>((rt + 1) & 15);
    }
    if (i.sub >= LS_LDREX && i.sub <= LS_LDREXD && i.rd == 15)
        i.flags |= F_END;
}

void decode_misc(uint32_t w, Inst &i) {
    const uint32_t op2 = bits(w, 6, 4);
    const uint32_t op = bits(w, 22, 21);
    switch (op2) {
    case 0:
        if (bit(w, 21)) { // MSR register
            i.op = OP_MSR;
            i.rn = static_cast<uint8_t>(bits(w, 3, 0));
            i.imm = bits(w, 19, 16);
            i.sub = bit(w, 22) ? 2 : 0; // 2 for SPSR, ignored
        } else {
            i.op = OP_MRS;
            i.rd = static_cast<uint8_t>(bits(w, 15, 12));
            i.sub = bit(w, 22);
        }
        return;
    case 1:
        if (op == 1) {
            i.op = OP_BX;
            i.rm = static_cast<uint8_t>(bits(w, 3, 0));
            i.flags |= F_END;
        } else if (op == 3) {
            i.op = OP_CLZ;
            i.rd = static_cast<uint8_t>(bits(w, 15, 12));
            i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        } else {
            undef(i, w);
        }
        return;
    case 2: // BXJ acts as BX
        if (op == 1) {
            i.op = OP_BX;
            i.rm = static_cast<uint8_t>(bits(w, 3, 0));
            i.flags |= F_END;
        } else {
            undef(i, w);
        }
        return;
    case 3:
        if (op == 1) {
            i.op = OP_BLX_R;
            i.rm = static_cast<uint8_t>(bits(w, 3, 0));
            i.flags |= F_END;
        } else {
            undef(i, w);
        }
        return;
    case 5: {
        static constexpr uint16_t ops[4] = { OP_QADD, OP_QSUB, OP_QDADD, OP_QDSUB };
        i.op = ops[op];
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        i.rn = static_cast<uint8_t>(bits(w, 19, 16));
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        return;
    }
    case 7:
        if (op == 1) {
            i.op = OP_BKPT;
            i.imm = (bits(w, 19, 8) << 4) | bits(w, 3, 0);
            i.flags |= F_END;
        } else {
            undef(i, w);
        }
        return;
    default:
        undef(i, w);
    }
}

void decode_half_multiply(uint32_t w, Inst &i) {
    const uint32_t op = bits(w, 22, 21);
    const uint32_t x = bit(w, 5), y = bit(w, 6);
    i.rd = static_cast<uint8_t>(bits(w, 19, 16));
    i.rs = static_cast<uint8_t>(bits(w, 15, 12));
    i.rm = static_cast<uint8_t>(bits(w, 11, 8));
    i.rn = static_cast<uint8_t>(bits(w, 3, 0));
    switch (op) {
    case 0:
        i.op = OP_SMLAXY;
        i.sub = static_cast<uint8_t>(y | (x << 1));
        break;
    case 1:
        i.op = x ? OP_SMULWY : OP_SMLAWY;
        i.sub = static_cast<uint8_t>(y);
        break;
    case 2:
        i.op = OP_SMLALXY;
        i.sub = static_cast<uint8_t>(y | (x << 1));
        break;
    default:
        i.op = OP_SMULXY;
        i.sub = static_cast<uint8_t>(y | (x << 1));
        break;
    }
}

void decode_ldst(uint32_t w, Inst &i) {
    const bool reg = bit(w, 25);
    const bool p = bit(w, 24), u = bit(w, 23), b = bit(w, 22), wb = bit(w, 21), l = bit(w, 20);
    i.op = OP_LDST;
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rd = static_cast<uint8_t>(bits(w, 15, 12));
    i.sub = l ? (b ? LS_LDRB : LS_LDR) : (b ? LS_STRB : LS_STR);
    i.aux = (p ? LS_P : 0) | (u ? LS_U : 0) | ((!p || wb) ? LS_W : 0);
    if (reg) {
        i.aux |= LS_REG;
        i.rm = static_cast<uint8_t>(bits(w, 3, 0));
        uint32_t type, amount;
        norm_imm_shift(bits(w, 6, 5), bits(w, 11, 7), type, amount);
        i.aux |= type << LS_SHIFT_SHIFT;
        i.imm = amount;
    } else {
        i.imm = bits(w, 11, 0);
    }
    if (l && i.rd == 15)
        i.flags |= F_END;
}

void decode_parallel(uint32_t w, Inst &i) {
    i.op = OP_PAR;
    i.sub = static_cast<uint8_t>(bits(w, 22, 20));
    i.aux = bits(w, 7, 5);
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rd = static_cast<uint8_t>(bits(w, 15, 12));
    i.rm = static_cast<uint8_t>(bits(w, 3, 0));
    const uint32_t group = bits(w, 22, 20);
    if (group == 0 || group == 4 || i.aux == 5 || i.aux == 6)
        undef(i, w);
}

void decode_media(uint32_t w, Inst &i) {
    const uint32_t op8 = bits(w, 27, 20);
    const uint32_t lo = bits(w, 7, 4);
    i.rd = static_cast<uint8_t>(bits(w, 15, 12));
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.rm = static_cast<uint8_t>(bits(w, 3, 0));
    if (op8 < 0x68) {
        if (op8 >= 0x61)
            return decode_parallel(w, i);
        return undef(i, w);
    }
    // Extends: rn is the addend, 15 for none, and rm the source
    auto ext = [&](uint32_t kind) {
        i.op = OP_EXT;
        i.sub = static_cast<uint8_t>(kind);
        i.imm = bits(w, 11, 10) * 8;
    };
    if (op8 == 0x68) {
        if (lo == 7) {
            ext(4);
        } else if (lo == 0xB) {
            i.op = OP_SEL;
        } else if (!bit(w, 5) && bit(w, 4)) {
            i.op = OP_PKH;
            i.sub = static_cast<uint8_t>(bit(w, 6));
            i.imm = bits(w, 11, 7);
            if (bit(w, 6) && i.imm == 0)
                i.imm = 32;
        } else {
            undef(i, w);
        }
        return;
    }
    if (op8 == 0x6C) {
        if (lo == 7)
            ext(5);
        else
            undef(i, w);
        return;
    }
    const uint32_t top7 = bits(w, 27, 21);
    if (top7 == 0x35 || top7 == 0x37) { // 0x6A and 0x6B, 0x6E and 0x6F
        const bool sat_signed = top7 == 0x35;
        const bool low = !bit(w, 20); // 0x6A and 0x6E
        if (bits(w, 5, 4) == 1) { // SSAT, USAT
            i.op = sat_signed ? OP_SSAT : OP_USAT;
            i.imm = bits(w, 20, 16) + (sat_signed ? 1 : 0);
            i.sub = bit(w, 6) ? SHIFT_ASR : SHIFT_LSL;
            uint32_t amount = bits(w, 11, 7);
            if (bit(w, 6) && amount == 0)
                amount = 32;
            i.aux = amount;
            i.rn = static_cast<uint8_t>(bits(w, 3, 0));
            return;
        }
        if (lo == 3) {
            if (low) {
                i.op = sat_signed ? OP_SSAT16 : OP_USAT16;
                i.imm = bits(w, 19, 16) + (sat_signed ? 1 : 0);
                i.rn = static_cast<uint8_t>(bits(w, 3, 0));
            } else {
                i.op = sat_signed ? OP_REV : OP_RBIT;
            }
            return;
        }
        if (lo == 7) {
            ext(sat_signed ? (low ? 0 : 2) : (low ? 1 : 3));
            return;
        }
        if (lo == 0xB && !low) {
            i.op = sat_signed ? OP_REV16 : OP_REVSH;
            return;
        }
        return undef(i, w);
    }
    i.rd = static_cast<uint8_t>(bits(w, 19, 16));
    i.rs = static_cast<uint8_t>(bits(w, 15, 12));
    i.rm = static_cast<uint8_t>(bits(w, 11, 8));
    i.rn = static_cast<uint8_t>(bits(w, 3, 0));
    switch (op8) {
    case 0x70:
        if ((lo & 1) == 0)
            return undef(i, w);
        i.op = bit(w, 6) ? OP_SMUSD : OP_SMUAD;
        i.sub = static_cast<uint8_t>(bit(w, 5));
        return;
    case 0x71:
    case 0x73:
        if (bits(w, 15, 12) != 15 || lo != 1)
            return undef(i, w);
        i.op = op8 == 0x71 ? OP_SDIV : OP_UDIV;
        return;
    case 0x74:
        if ((lo & 1) == 0)
            return undef(i, w);
        i.op = bit(w, 6) ? OP_SMLSLD : OP_SMLALD;
        i.sub = static_cast<uint8_t>(bit(w, 5));
        return;
    case 0x75:
        if ((lo & 1) == 0)
            return undef(i, w);
        if (bits(w, 7, 6) == 0) {
            i.op = OP_SMMUL;
            i.sub = static_cast<uint8_t>(bit(w, 5));
        } else if (bits(w, 7, 6) == 3) {
            i.op = OP_SMMLS;
            i.sub = static_cast<uint8_t>(bit(w, 5));
        } else {
            undef(i, w);
        }
        return;
    case 0x78:
        if (lo != 1)
            return undef(i, w);
        i.op = OP_USAD8;
        return;
    default:
        break;
    }
    if (bits(w, 27, 21) == 0x3D && bits(w, 6, 4) == 5) { // SBFX
        i.op = OP_SBFX;
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        i.rn = static_cast<uint8_t>(bits(w, 3, 0));
        i.imm = bits(w, 11, 7);
        i.aux = bits(w, 20, 16) + 1;
        return;
    }
    if (bits(w, 27, 21) == 0x3F && bits(w, 6, 4) == 5) { // UBFX
        i.op = OP_UBFX;
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        i.rn = static_cast<uint8_t>(bits(w, 3, 0));
        i.imm = bits(w, 11, 7);
        i.aux = bits(w, 20, 16) + 1;
        return;
    }
    if (bits(w, 27, 21) == 0x3E && bits(w, 6, 4) == 1) { // BFC, BFI
        const uint32_t lsb = bits(w, 11, 7), msb = bits(w, 20, 16);
        if (msb < lsb)
            return undef(i, w);
        i.rd = static_cast<uint8_t>(bits(w, 15, 12));
        i.rn = static_cast<uint8_t>(bits(w, 3, 0));
        i.rm = 0;
        i.op = i.rn == 15 ? OP_BFC : OP_BFI;
        i.imm = lsb;
        i.aux = msb - lsb + 1;
        return;
    }
    undef(i, w);
}

void decode_ldm(uint32_t w, Inst &i) {
    const bool p = bit(w, 24), u = bit(w, 23), wb = bit(w, 21), l = bit(w, 20);
    i.op = l ? OP_LDM : OP_STM;
    i.rn = static_cast<uint8_t>(bits(w, 19, 16));
    i.imm = bits(w, 15, 0);
    i.aux = (p ? LS_P : 0) | (u ? LS_U : 0) | (wb ? LS_W : 0);
    if (l && bit(w, 15))
        i.flags |= F_END;
}

void decode_coproc(uint32_t w, Inst &i) {
    const uint32_t cp = bits(w, 11, 8);
    const bool is_vfp = cp == 10 || cp == 11;
    if (bits(w, 27, 24) == 0xF) {
        i.op = OP_SVC;
        i.imm = bits(w, 23, 0);
        i.flags |= F_END;
        return;
    }
    if (is_vfp) {
        i.op = OP_HANDLER;
        i.imm = w;
        // A load or store with the PC as its base
        if (bits(w, 27, 25) == 6)
            i.flags |= F_PCREAD | F_PCALIGN;
        if (decode_vfp(w, false, i))
            return;
        return undef(i, w);
    }
    if (cp == 15) {
        const uint32_t kind = bits(w, 27, 24);
        i.imm = w;
        if (kind == 0xE) {
            if (bit(w, 4)) {
                i.op = bit(w, 20) ? OP_CP15_MRC : OP_CP15_MCR;
                i.rd = static_cast<uint8_t>(bits(w, 15, 12));
                return;
            }
        } else if (kind == 0xC && bits(w, 27, 21) == 0x62) {
            i.op = bit(w, 20) ? OP_CP15_MRRC : OP_CP15_MCRR;
            return;
        }
    }
    undef(i, w);
}

void decode_uncond(uint32_t pc, uint32_t w, Inst &i) {
    i.cond = 14;
    const uint32_t top = bits(w, 27, 25);
    if (top == 5) { // BLX immediate
        i.op = OP_BLX_I;
        const uint32_t off = (sign_extend(bits(w, 23, 0), 24) << 2) + (bit(w, 24) ? 2 : 0);
        i.imm = (pc + 8 + off) | 1;
        i.flags |= F_END;
        return;
    }
    if (top == 1) { // Advanced SIMD data processing
        i.op = OP_HANDLER;
        i.imm = w;
        if (!decode_neon(w, false, i))
            undef(i, w);
        return;
    }
    if (bits(w, 27, 24) == 4 && bit(w, 20)) {
        // PLI with an immediate offset is a hint, the rest of this space is undefined
        if ((w & 0x0F700000) == 0x04500000) {
            i.op = OP_NOP;
            return;
        }
        return undef(i, w);
    }
    if (bits(w, 27, 24) == 4) { // Advanced SIMD element and structure loads and stores
        i.op = OP_HANDLER;
        i.imm = w;
        i.flags |= F_PCREAD | F_PCALIGN;
        if (!decode_neon(w, false, i))
            undef(i, w);
        return;
    }
    if (bits(w, 27, 25) == 2 || bits(w, 27, 25) == 3) {
        // Memory hints and barriers
        if ((w & 0xFFFFFFF0) == 0xF57FF010) {
            i.op = OP_CLREX;
            return;
        }
        i.op = OP_NOP;
        return;
    }
    if (bits(w, 27, 20) == 0x10) { // CPS
        i.op = OP_NOP;
        return;
    }
    undef(i, w);
}

} // namespace

void decode_a32(uint32_t pc, uint32_t w, Inst &i) {
    i = Inst{};
    i.pc = pc;
    i.cond = static_cast<uint8_t>(w >> 28);
    if (i.cond == 15) {
        decode_uncond(pc, w, i);
        note_pc_use(i);
        return;
    }
    switch (bits(w, 27, 25)) {
    case 0: {
        const uint32_t op1 = bits(w, 24, 20);
        const bool misc_space = (op1 & 0x19) == 0x10; // 10xx0
        if (!bit(w, 4) || !bit(w, 7)) {
            if (misc_space) {
                if (!bit(w, 7))
                    decode_misc(w, i);
                else
                    decode_half_multiply(w, i);
            } else {
                decode_dp(w, i);
            }
        } else if (bits(w, 6, 5) != 0) {
            decode_extra_ldst(w, i);
        } else if (op1 & 0x10) {
            if (op1 == 0x10 || op1 == 0x14) {
                i.op = OP_LDST;
                i.sub = op1 == 0x10 ? LS_SWP : LS_SWPB;
                i.rn = static_cast<uint8_t>(bits(w, 19, 16));
                i.rd = static_cast<uint8_t>(bits(w, 15, 12));
                i.rm = static_cast<uint8_t>(bits(w, 3, 0));
                i.imm = 0;
            } else {
                decode_sync(w, i);
            }
        } else {
            decode_multiply(w, i);
        }
        break;
    }
    case 1: {
        const uint32_t op1 = bits(w, 24, 20);
        if ((op1 & 0x1B) == 0x10) { // 10x00: MOVW, MOVT
            i.op = bit(w, 22) ? OP_MOVT : OP_MOVW;
            i.rd = static_cast<uint8_t>(bits(w, 15, 12));
            i.imm = (bits(w, 19, 16) << 12) | bits(w, 11, 0);
            if (i.op == OP_MOVW && i.rd == 15)
                i.flags |= F_END;
        } else if ((op1 & 0x1B) == 0x12) { // 10x10: MSR immediate and hints
            if (!bit(w, 21) || (bit(w, 22) == 0 && bits(w, 19, 16) == 0)) {
                // Hints
                const uint32_t hint = bits(w, 7, 0);
                i.op = hint == 3 ? OP_WFI : OP_NOP;
                if (hint == 3)
                    i.flags |= F_END;
            } else {
                i.op = OP_MSR;
                i.sub = bit(w, 22) ? 3 : 1; // immediate form
                i.imm = bits(w, 19, 16);
                i.aux = arm_expand_imm(bits(w, 11, 0));
            }
        } else {
            decode_dp(w, i);
        }
        break;
    }
    case 2:
        decode_ldst(w, i);
        break;
    case 3:
        if (bit(w, 4))
            decode_media(w, i);
        else
            decode_ldst(w, i);
        break;
    case 4:
        decode_ldm(w, i);
        break;
    case 5:
        i.op = bit(w, 24) ? OP_BL : OP_B;
        i.imm = pc + 8 + (sign_extend(bits(w, 23, 0), 24) << 2);
        i.flags |= F_END;
        break;
    default: // 6 and 7
        decode_coproc(w, i);
        break;
    }
    note_pc_use(i);
}

} // namespace interp
