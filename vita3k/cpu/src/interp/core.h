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

// The cached interpreter core. It runs ARMv7-A guest code (A32 and T32, VFPv3-D32, Advanced SIMD)
// without generating any host code, so it works where a JIT can't: iOS and iPadOS, or any host
// that forbids writable and executable memory.
//
// Guest code is decoded once into blocks of pre-decoded instructions. The blocks are cached by
// the address, the instruction set and the IT state they start at, so a loop decodes only on its
// first iteration. The core only depends on the standard library, so the Vita3K glue is in
// interpreter_cpu.cpp and the core can be tested on its own.

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace interp {

inline constexpr unsigned PAGE_SHIFT = 12;
inline constexpr uint32_t PAGE_SIZE = 1u << PAGE_SHIFT;

// What the core needs from its host. All the functions get ctx.
struct Host {
    void *ctx = nullptr;
    // Reads size bytes of guest memory, false when the guest may not read them. A read may cross a page.
    bool (*read)(void *ctx, uint32_t addr, void *dst, uint32_t size) = nullptr;
    bool (*write)(void *ctx, uint32_t addr, const void *src, uint32_t size) = nullptr;
    // Stores desired at addr if it still holds expected, one atomic access of size 1, 2, 4 or 8
    bool (*cas)(void *ctx, uint32_t addr, uint32_t size, uint64_t desired, uint64_t expected) = nullptr;
    // Reports a faulting access. kind is "read", "write", "exclusive write" or "fetch".
    void (*fault)(void *ctx, const char *kind, uint32_t addr, uint32_t pc) = nullptr;
    // Called before each instruction when tracing is on
    void (*trace)(void *ctx, uint32_t pc, bool thumb) = nullptr;
    // Called for an encoding that is undefined. The core goes on with the next instruction.
    void (*undefined)(void *ctx, uint32_t pc, bool thumb, uint32_t word) = nullptr;
};

enum class ExitKind : uint8_t {
    returned, // WFI, which is where the return address of a call points
    import, // SVC, the NID is the word after the instruction that follows it
    stopped,
    fault,
};

struct Exit {
    ExitKind kind = ExitKind::stopped;
    uint32_t value = 0;
    bool debugger_stop = false;
};

// The decoded operations. The operands of each are in the comments of the decoders.
enum Op : uint16_t {
    OP_UNDEF,
    OP_NOP,
    OP_FETCH_FAULT,
    OP_IT,
    // Data processing, sub is the opcode: AND EOR SUB RSB ADD ADC SBC RSC TST TEQ CMP CMN ORR MOV BIC MVN
    OP_DP_IMM, // second operand imm, aux the carry out of a rotated immediate: 0 keep C, 1 clear, 2 set
    OP_DP_RSI, // second operand rm shifted by an immediate: aux the shift type, imm the amount
    OP_DP_RSR, // second operand rm shifted by the bottom byte of rs
    OP_MOVW,
    OP_MOVT,
    // Branches
    OP_B,
    OP_BL,
    OP_BLX_I,
    OP_BX,
    OP_BLX_R,
    OP_CBZ, // sub 1 for CBNZ
    OP_TBB,
    OP_TBH,
    // Loads and stores, sub is a LsKind and aux has the LS_ bits
    OP_LDST,
    OP_LDM, // imm the register list, aux the LS_ bits P U W
    OP_STM,
    // Multiplies and divides
    OP_MUL,
    OP_MLA,
    OP_MLS,
    OP_UMULL,
    OP_UMLAL,
    OP_SMULL,
    OP_SMLAL,
    OP_UMAAL,
    OP_SMULXY, // sub: bit 0 is y, bit 1 is x
    OP_SMLAXY,
    OP_SMULWY,
    OP_SMLAWY,
    OP_SMLALXY,
    OP_SMUAD, // sub bit 0: the second operand is swapped. rs is the accumulator, 15 for none
    OP_SMUSD,
    OP_SMLALD,
    OP_SMLSLD,
    OP_SMMUL, // sub bit 0 is the rounding bit, rs the accumulator, 15 for none
    OP_SMMLS,
    OP_SDIV,
    OP_UDIV,
    OP_USAD8, // rs the accumulator, 15 for none
    // Saturating and packing
    OP_QADD,
    OP_QSUB,
    OP_QDADD,
    OP_QDSUB,
    OP_SSAT, // imm the bit count, shift in sub (type) and aux (amount)
    OP_USAT,
    OP_SSAT16,
    OP_USAT16,
    OP_PKH, // sub 1 for PKHTB, imm the shift
    OP_SEL,
    OP_PAR, // parallel add and subtract. sub the op1 field, aux the op2 field of the A32 encoding
    // Bit manipulation
    OP_CLZ,
    OP_RBIT,
    OP_REV,
    OP_REV16,
    OP_REVSH,
    OP_BFC, // imm the lsb, aux the width
    OP_BFI,
    OP_SBFX,
    OP_UBFX,
    // Extends. sub: 0 SXTB 1 UXTB 2 SXTH 3 UXTH 4 SXTB16 5 UXTB16, rn the addend, 15 for none, imm the rotation
    OP_EXT,
    // Status registers
    OP_MRS,
    OP_MSR, // imm the mask of fields, rm or the immediate in aux with F_IMM
    OP_CPS,
    // Exceptions and system
    OP_SVC,
    OP_BKPT,
    OP_WFI,
    OP_CLREX,
    OP_CP15_MRC, // imm the raw instruction
    OP_CP15_MCR,
    OP_CP15_MRRC,
    OP_CP15_MCRR,
    // Floating point and Advanced SIMD run a handler picked at decode time
    OP_HANDLER,
    // Common instructions that decode turns into these, the same results as the general ops with less work.
    // _I take imm as the second operand, _R take r[rm]. rd is never 15. Only the first of the flag setting ones that set them.
    OP_X_ADD_I, OP_X_SUB_I, OP_X_AND_I, OP_X_ORR_I, OP_X_EOR_I, OP_X_BIC_I, OP_X_MOV_I, OP_X_MVN_I,
    OP_X_ADD_R, OP_X_SUB_R, OP_X_AND_R, OP_X_ORR_R, OP_X_EOR_R, OP_X_BIC_R, OP_X_MOV_R, OP_X_MVN_R,
    OP_X_ADD_LSL, // r[rn] + (r[rm] << imm)
    OP_X_LSL_I, OP_X_LSR_I, OP_X_ASR_I, // r[rm] shifted by imm, 1 to 31
    OP_X_CMP_I, OP_X_CMN_I, OP_X_TST_I, OP_X_ADDS_I, OP_X_SUBS_I,
    OP_X_CMP_R, OP_X_CMN_R, OP_X_TST_R, OP_X_ADDS_R, OP_X_SUBS_R,
    // Loads and stores at r[rn] + imm (imm negated for a subtract) without write back, and at r[rn] + (r[rm] << aux)
    OP_X_LDR, OP_X_LDRB, OP_X_LDRH, OP_X_STR, OP_X_STRB, OP_X_STRH, OP_X_LDR_RO, OP_X_STR_RO, OP_X_LDRB_RO,
    OP_X_MUL, OP_X_MLA,
    OP_X_DPS, // non flag setting AND EOR SUB ADD ORR MOV BIC MVN with a shifted register, the shift in aux and imm
    OP_X_LDR_WB, OP_X_LDRB_WB, OP_X_STR_WB, OP_X_STRB_WB, // imm the signed offset, aux 1 for pre-indexed, else post-indexed
    OP_X_END, // after the last instruction of a block
    OP_COUNT,
};

enum LsKind : uint8_t {
    LS_STR,
    LS_STRB,
    LS_STRH,
    LS_LDR,
    LS_LDRB,
    LS_LDRH,
    LS_LDRSB,
    LS_LDRSH,
    LS_LDRD,
    LS_STRD,
    LS_LDREX,
    LS_LDREXB,
    LS_LDREXH,
    LS_LDREXD,
    LS_STREX,
    LS_STREXB,
    LS_STREXH,
    LS_STREXD,
    LS_SWP,
    LS_SWPB,
};

// aux bits of the loads and stores
inline constexpr uint32_t LS_P = 1; // offset or pre-indexed
inline constexpr uint32_t LS_U = 2; // add the offset
inline constexpr uint32_t LS_W = 4; // write back
inline constexpr uint32_t LS_REG = 8; // register offset in rm, shifted by the type in bits 4 to 6, the amount in imm
inline constexpr uint32_t LS_SHIFT_SHIFT = 4;

// flags of an instruction
inline constexpr uint8_t F_S = 1; // sets the flags
inline constexpr uint8_t F_PCREAD = 2; // reads the PC, so r[15] is set before it runs
inline constexpr uint8_t F_PCALIGN = 4; // the PC it reads is aligned down to 4
inline constexpr uint8_t F_T16 = 8; // a 16-bit Thumb instruction
inline constexpr uint8_t F_THUMB = 16;
inline constexpr uint8_t F_END = 32; // ends its block, the next pc is in next_pc

class Core;

struct Inst {
    uint16_t op = OP_UNDEF;
    uint8_t cond = 14;
    uint8_t flags = 0;
    uint8_t rd = 0, rn = 0, rm = 0, rs = 0;
    uint8_t sub = 0;
    // The IT state the instruction runs with
    uint8_t it = 0;
    uint32_t imm = 0;
    uint32_t aux = 0;
    uint32_t pc = 0;
    void (*fn)(Core &, const Inst &) = nullptr;
    const void *label = nullptr; // the dispatch address of the op, set when the block first runs
    uint8_t pre = 0; // the condition or the PC read needs work before it runs

    uint32_t size() const { return (flags & F_T16) ? 2 : 4; }
};

struct Block {
    uint64_t key = 0;
    uint32_t start = 0;
    uint32_t end = 0; // the address after its last instruction
    uint8_t end_it = 0; // the IT state after the last instruction
    bool end_thumb = false;
    std::vector<Inst> insts; // then one OP_X_END
    uint32_t n = 0; // how many instructions, not counting the OP_X_END
    bool resolved = false;

    // The last targets it went to, valid while their epoch is the core's
    struct Link {
        uint64_t key = ~0ull;
        Block *block = nullptr;
    };
    std::array<Link, 2> links;
    uint32_t link_epoch = 0;
    uint8_t link_next = 0;
};

constexpr uint8_t it_advance(uint8_t it) {
    return (it & 7) == 0 ? 0 : static_cast<uint8_t>((it & 0xE0) | ((it << 1) & 0x1F));
}

// Wide enough for the 16 bit halfword pairs of the D registers
union VRegs {
    uint32_t s[64];
    uint64_t d[32];
    uint8_t b[256];
};

inline uint64_t make_key(uint32_t pc, bool thumb, uint8_t it) {
    return pc | (static_cast<uint64_t>(thumb) << 32) | (static_cast<uint64_t>(it) << 33);
}

class Core {
public:
    Core(const Host &host, uint32_t processor_id);
    ~Core();
    Core(const Core &) = delete;
    Core &operator=(const Core &) = delete;

    // Runs from the PC until the guest returns, calls an import, faults or a stop is asked for. With
    // step, one instruction.
    Exit run(bool step);
    // Callable from any thread and from a signal handler
    void request_stop() { stop_requested.store(true, std::memory_order_relaxed); }
    // Callable from any thread. The cache drops the code at the next safe point.
    void invalidate(uint32_t start, uint64_t length);
    void clear_exclusive();
    void set_trace(bool on) { trace = on; }

    // Architectural state
    uint32_t r[16] = {};
    uint32_t nzcv = 0; // as bits 31 to 28 of the CPSR
    uint32_t q = 0; // 0 or 1
    uint32_t ge = 0; // 4 bits
    bool thumb = false;
    uint8_t itstate = 0;
    uint32_t cpsr_misc = 0x10; // mode, A, I, F and E
    alignas(16) VRegs v{};
    uint32_t fpscr = 0;
    uint32_t tpidrurw = 0;
    uint32_t tpidruro = 0;
    uint32_t sctlr = 0;
    uint32_t dacr = 0;

    uint32_t cpsr() const;
    void set_cpsr(uint32_t value);
    void set_fpscr(uint32_t value);

    // For the instruction handlers
    Host host;
    uint32_t processor_id;
    uint32_t next_pc = 0;
    bool faulted = false;

    void branch_to(uint32_t addr) { next_pc = addr & (thumb ? ~1u : ~3u); }
    void bx_to(uint32_t addr) {
        if (addr & 1) {
            thumb = true;
            next_pc = addr & ~1u;
        } else {
            thumb = false;
            next_pc = addr & ~3u;
        }
    }
    // PC write by data processing: interworking in ARM state
    void alu_write_pc(uint32_t addr) {
        if (thumb)
            branch_to(addr);
        else
            bx_to(addr);
    }

    bool cond_passed(uint32_t cond) const {
        return (COND_TABLE[cond] >> (nzcv >> 28)) & 1;
    }

    // Direct access to guest memory, set by the host before a run. The fast paths are off while pages is null.
    // A page may be read when bit 0 of its state is set. Without a table the guest memory is one block at base.
    const volatile uint8_t *fast_pages = nullptr;
    uint8_t *fast_base = nullptr;
    uint8_t *const *fast_table = nullptr;
    uint32_t fast_min = 0; // the lowest address that is guest memory

    // The host address of size bytes at addr when they are in one readable page, else null
    inline uint8_t *fast_ptr(uint32_t addr, uint32_t size) const {
        const uint32_t off = addr & (PAGE_SIZE - 1);
        if (fast_pages && off + size <= PAGE_SIZE && addr >= fast_min && (fast_pages[addr >> PAGE_SHIFT] & 1)) {
            return fast_table ? fast_table[addr >> PAGE_SHIFT] + addr : fast_base + addr;
        }
        return nullptr;
    }

    template <typename T>
    inline bool read_mem(uint32_t addr, T &value) {
        if (const uint8_t *p = fast_ptr(addr, sizeof(T))) {
            std::memcpy(&value, p, sizeof(T));
            return true;
        }
        return read_mem_slow(addr, value);
    }
    template <typename T>
    inline bool write_mem(uint32_t addr, T value) {
        if (uint8_t *p = fast_ptr(addr, sizeof(T))) {
            std::memcpy(p, &value, sizeof(T));
            return true;
        }
        return write_mem_slow(addr, value);
    }
    template <typename T>
    bool read_mem_slow(uint32_t addr, T &value) {
        if (host.read(host.ctx, addr, &value, sizeof(T)))
            return true;
        return fail_access("read", addr);
    }
    template <typename T>
    bool write_mem_slow(uint32_t addr, T value) {
        if (host.write(host.ctx, addr, &value, sizeof(T)))
            return true;
        return fail_access("write", addr);
    }
    bool read_bytes(uint32_t addr, void *dst, uint32_t size) {
        if (const uint8_t *p = fast_ptr(addr, size)) {
            std::memcpy(dst, p, size);
            return true;
        }
        return host.read(host.ctx, addr, dst, size) || fail_access("read", addr);
    }
    bool write_bytes(uint32_t addr, const void *src, uint32_t size) {
        if (uint8_t *p = fast_ptr(addr, size)) {
            std::memcpy(p, src, size);
            return true;
        }
        return host.write(host.ctx, addr, src, size) || fail_access("write", addr);
    }
    bool fail_access(const char *kind, uint32_t addr);

    Block *last_block = nullptr; // the block that exec ended in, which may be one it chained to
    uint32_t current_pc = 0; // the address of the instruction that runs, for the fault report

    // Condition masks: bit n is set when the condition passes with NZCV = n
    static const uint16_t COND_TABLE[16];

private:
    friend struct Decoder;

    Block *lookup(uint32_t pc, bool thumb_state, uint8_t it);
    Block *decode_block(uint32_t pc, bool thumb_state, uint8_t it);
    void apply_invalidations();
    void erase_block(Block *block);
    // Runs a block, true when that ends the run
    bool exec(Block *block, bool step, Exit &exit);

    bool trace = false;
    std::atomic<bool> stop_requested{ false };
    std::atomic<bool> invalidate_pending{ false };
    std::mutex invalidate_mutex;
    std::vector<std::pair<uint32_t, uint64_t>> invalidate_ranges;

    std::unordered_map<uint64_t, std::unique_ptr<Block>> blocks;
    std::unordered_map<uint32_t, std::vector<Block *>> page_index;
    static constexpr size_t L1_SIZE = 4096;
    std::array<Block *, L1_SIZE> l1{};
    uint32_t epoch = 1;
    Block fault_block;
};

// The exclusive monitor, in core.cpp. A load gives its value. A store gives 0 when it happened,
// 1 when it didn't, and 2 when it faulted.
bool exclusive_load(Core &core, uint32_t addr, uint32_t size, uint64_t &value);
uint32_t exclusive_store(Core &core, uint32_t addr, uint32_t size, uint64_t desired);

// Floating point and Advanced SIMD, in vfp.cpp and neon.cpp. They set fn of the instruction, and
// return false for an encoding they don't know.
bool decode_vfp(uint32_t word, bool thumb, Inst &inst);
bool decode_neon(uint32_t word, bool thumb, Inst &inst);

} // namespace interp
