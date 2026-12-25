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

// Integer helpers named after the pseudocode of the Arm Architecture Reference Manual

#pragma once

#include <bit>
#include <cstdint>

namespace interp {

struct CarryResult {
    uint32_t value;
    uint32_t carry;
    uint32_t overflow;
};

inline constexpr uint32_t SHIFT_LSL = 0;
inline constexpr uint32_t SHIFT_LSR = 1;
inline constexpr uint32_t SHIFT_ASR = 2;
inline constexpr uint32_t SHIFT_ROR = 3;
inline constexpr uint32_t SHIFT_RRX = 4;

inline CarryResult add_with_carry(uint32_t x, uint32_t y, uint32_t carry_in) {
    const uint64_t unsigned_sum = static_cast<uint64_t>(x) + y + carry_in;
    const int64_t signed_sum = static_cast<int64_t>(static_cast<int32_t>(x)) + static_cast<int32_t>(y) + carry_in;
    const uint32_t result = static_cast<uint32_t>(unsigned_sum);
    return { result, static_cast<uint32_t>(unsigned_sum >> 32) & 1,
        static_cast<uint32_t>(static_cast<int64_t>(static_cast<int32_t>(result)) != signed_sum) };
}

// A shift by an amount that a register or an immediate gave. amount is 0 to 255 and for the
// immediate forms the caller has made the amount 32 for LSR and ASR #0 and RRX for ROR #0.
inline uint32_t shift_c(uint32_t value, uint32_t type, uint32_t amount, uint32_t &carry) {
    switch (type) {
    case SHIFT_LSL:
        if (amount == 0)
            return value;
        if (amount < 32) {
            carry = (value >> (32 - amount)) & 1;
            return value << amount;
        }
        carry = amount == 32 ? (value & 1) : 0;
        return 0;
    case SHIFT_LSR:
        if (amount == 0)
            return value;
        if (amount < 32) {
            carry = (value >> (amount - 1)) & 1;
            return value >> amount;
        }
        carry = amount == 32 ? (value >> 31) : 0;
        return 0;
    case SHIFT_ASR:
        if (amount == 0)
            return value;
        if (amount < 32) {
            carry = (value >> (amount - 1)) & 1;
            return static_cast<uint32_t>(static_cast<int32_t>(value) >> amount);
        }
        carry = value >> 31;
        return static_cast<uint32_t>(static_cast<int32_t>(value) >> 31);
    case SHIFT_ROR: {
        if (amount == 0)
            return value;
        const uint32_t n = amount & 31;
        const uint32_t result = std::rotr(value, static_cast<int>(n));
        carry = result >> 31;
        return result;
    }
    default: // RRX
        {
            const uint32_t result = (carry << 31) | (value >> 1);
            carry = value & 1;
            return result;
        }
    }
}

inline int32_t sat_signed(int64_t value, unsigned bits, bool &saturated) {
    const int64_t max = (int64_t{ 1 } << (bits - 1)) - 1;
    const int64_t min = -(int64_t{ 1 } << (bits - 1));
    if (value > max) {
        saturated = true;
        return static_cast<int32_t>(max);
    }
    if (value < min) {
        saturated = true;
        return static_cast<int32_t>(min);
    }
    return static_cast<int32_t>(value);
}

inline uint32_t sat_unsigned(int64_t value, unsigned bits, bool &saturated) {
    const int64_t max = (int64_t{ 1 } << bits) - 1;
    if (value > max) {
        saturated = true;
        return static_cast<uint32_t>(max);
    }
    if (value < 0) {
        saturated = true;
        return 0;
    }
    return static_cast<uint32_t>(value);
}

inline uint32_t sign_extend(uint32_t value, unsigned bits) {
    const uint32_t shift = 32 - bits;
    return static_cast<uint32_t>(static_cast<int32_t>(value << shift) >> shift);
}

// Thumb and A32 modified immediates
inline uint32_t arm_expand_imm(uint32_t imm12) {
    return std::rotr(imm12 & 0xFF, static_cast<int>((imm12 >> 8) * 2));
}

inline uint32_t thumb_expand_imm(uint32_t imm12, uint32_t &carry_ctl) {
    carry_ctl = 0;
    const uint32_t low = imm12 & 0xFF;
    if ((imm12 >> 10) == 0) {
        switch ((imm12 >> 8) & 3) {
        case 0: return low;
        case 1: return (low << 16) | low;
        case 2: return (low << 24) | (low << 8);
        default: return (low << 24) | (low << 16) | (low << 8) | low;
        }
    }
    const uint32_t unrotated = 0x80 | (imm12 & 0x7F);
    const uint32_t result = std::rotr(unrotated, static_cast<int>(imm12 >> 7));
    carry_ctl = (result >> 31) ? 2 : 1;
    return result;
}

} // namespace interp
