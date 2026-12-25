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

#pragma once

#include "core.h"

namespace interp {

constexpr uint32_t bits(uint32_t w, unsigned hi, unsigned lo) {
    return (w >> lo) & ((2u << (hi - lo)) - 1u);
}

constexpr bool bit(uint32_t w, unsigned n) {
    return (w >> n) & 1;
}

// Decodes the A32 instruction w at pc. It always gives an instruction, an OP_UNDEF for an encoding
// it doesn't know.
void decode_a32(uint32_t pc, uint32_t w, Inst &i);

// Decodes the Thumb instruction at pc, whose first halfword is hw1 and whose second, when it is a
// 32-bit one, is hw2. it is the IT state it runs with and is advanced past it. Gives the size.
unsigned decode_t32(uint32_t pc, uint16_t hw1, uint16_t hw2, uint8_t &it, Inst &i);

inline bool thumb_is_32bit(uint16_t hw1) {
    return (hw1 & 0xF800) >= 0xE800;
}

// Sets the flag that the PC is read when an operand is r15
inline void note_pc_use(Inst &i) {
    if (i.rd == 15 || i.rn == 15 || i.rm == 15 || i.rs == 15)
        i.flags |= F_PCREAD;
}

// Common to both decoders, in decode_common.cpp. They fill the instruction for the encodings
// that A32 and T32 share after the fields are pulled out.
void decode_coproc_arm_form(uint32_t arm_word, bool thumb, Inst &i);

} // namespace interp
