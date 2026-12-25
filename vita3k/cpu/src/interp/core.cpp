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

#include "alu.h"
#include "core.h"
#include "decode.h"

#include <algorithm>
#include <unordered_set>

namespace interp {

namespace {

constexpr size_t MAX_BLOCK_INSTS = 64;
constexpr size_t MAX_CACHED_BLOCKS = 1u << 18;
constexpr size_t MAX_CORES = 256;

constexpr std::array<uint16_t, 16> make_cond_table() {
    std::array<uint16_t, 16> table{};
    for (unsigned cond = 0; cond < 16; cond++) {
        uint16_t mask = 0;
        for (unsigned f = 0; f < 16; f++) {
            const bool n = f & 8, z = f & 4, c = f & 2, v = f & 1;
            bool pass = false;
            switch (cond) {
            case 0: pass = z; break;
            case 1: pass = !z; break;
            case 2: pass = c; break;
            case 3: pass = !c; break;
            case 4: pass = n; break;
            case 5: pass = !n; break;
            case 6: pass = v; break;
            case 7: pass = !v; break;
            case 8: pass = c && !z; break;
            case 9: pass = !c || z; break;
            case 10: pass = n == v; break;
            case 11: pass = n != v; break;
            case 12: pass = !z && n == v; break;
            case 13: pass = z || n != v; break;
            default: pass = true; break;
            }
            if (pass)
                mask |= static_cast<uint16_t>(1u << f);
        }
        table[cond] = mask;
    }
    return table;
}

constexpr std::array<uint16_t, 16> COND_TABLE_DATA = make_cond_table();


// Prepares the instructions to run and ends them with a marker
void finish_block(Block &b) {
    for (Inst &in : b.insts)
        in.pre = (in.cond != 14 || (in.flags & F_PCREAD)) ? 1 : 0;
    b.n = static_cast<uint32_t>(b.insts.size());
    Inst end;
    end.op = OP_X_END;
    end.pc = b.end;
    b.insts.push_back(end);
}


// Picks a faster op for the common cases. Anything unusual stays as it is.
void specialize(Inst &i) {
    switch (i.op) {
    case OP_DP_IMM:
    case OP_DP_RSI: {
        const bool imm = i.op == OP_DP_IMM;
        // No shift, or an immediate whose rotation leaves the carry alone
        const bool plain = imm || (i.aux == SHIFT_LSL && i.imm == 0);
        const bool s = i.flags & F_S;
        const bool compare = i.sub == 8 || i.sub == 10 || i.sub == 11;
        if (i.rd == 15 && !compare)
            return;
        if (!s) {
            if (compare)
                return;
            if (plain) {
                int idx = -1;
                switch (i.sub) {
                case 0: idx = 2; break; // AND
                case 1: idx = 4; break; // EOR
                case 2: idx = 1; break; // SUB
                case 4: idx = 0; break; // ADD
                case 12: idx = 3; break; // ORR
                case 13: idx = 6; break; // MOV
                case 14: idx = 5; break; // BIC
                case 15: idx = 7; break; // MVN
                default: break;
                }
                if (idx >= 0)
                    i.op = static_cast<uint16_t>((imm ? OP_X_ADD_I : OP_X_ADD_R) + idx);
            } else if (!imm && (i.sub == 0 || i.sub == 1 || i.sub == 2 || i.sub == 4 || i.sub == 12 || i.sub == 13 || i.sub == 14 || i.sub == 15) && i.aux <= SHIFT_ROR && !(i.sub == 13 && i.imm >= 1 && i.imm <= 31 && i.aux <= SHIFT_ASR) && !(i.sub == 4 && i.aux == SHIFT_LSL && i.imm >= 1 && i.imm <= 31)) {
                i.op = OP_X_DPS;
            } else if (!imm && i.sub == 13 && i.imm >= 1 && i.imm <= 31 && i.aux <= SHIFT_ASR) {
                i.op = static_cast<uint16_t>(OP_X_LSL_I + i.aux);
            } else if (!imm && i.sub == 4 && i.aux == SHIFT_LSL && i.imm >= 1 && i.imm <= 31) {
                i.op = OP_X_ADD_LSL;
            }
            return;
        }
        if (!plain)
            return;
        int idx = -1;
        switch (i.sub) {
        case 10: idx = 0; break; // CMP
        case 11: idx = 1; break; // CMN
        case 8: idx = 2; break; // TST
        case 4: idx = 3; break; // ADDS
        case 2: idx = 4; break; // SUBS
        default: break;
        }
        if (idx < 0)
            return;
        if (idx == 2 && imm && i.aux != 0)
            return; // TST sets C from the rotation
        i.op = static_cast<uint16_t>((imm ? OP_X_CMP_I : OP_X_CMP_R) + idx);
        return;
    }
    case OP_MUL:
        if (!(i.flags & F_S) && i.rd != 15)
            i.op = OP_X_MUL;
        return;
    case OP_MLA:
        if (!(i.flags & F_S) && i.rd != 15)
            i.op = OP_X_MLA;
        return;
    case OP_LDM:
    case OP_STM:
        i.sub = static_cast<uint8_t>(__builtin_popcount(i.imm & 0xFFFF));
        return;
    case OP_LDST: {
        if (i.rd != 15 && (i.aux & LS_W) && !(i.aux & LS_REG) && (i.sub == LS_LDR || i.sub == LS_LDRB || i.sub == LS_STR || i.sub == LS_STRB)) {
            // Write back, with the offset added or subtracted before (pre-indexed) or after
            const bool pre = i.aux & LS_P;
            if (!(i.aux & LS_U))
                i.imm = 0u - i.imm;
            i.aux = pre ? 1 : 0;
            static const uint16_t map[4] = { OP_X_STR_WB, OP_X_STRB_WB, 0, 0 };
            i.op = i.sub == LS_LDR ? OP_X_LDR_WB : i.sub == LS_LDRB ? OP_X_LDRB_WB : i.sub == LS_STR ? OP_X_STR_WB : OP_X_STRB_WB;
            (void)map;
            return;
        }
        if (i.sub > LS_LDRH || (i.aux & LS_W) || !(i.aux & LS_P))
            return;
        if (i.rd == 15 && i.sub >= LS_LDR)
            return;
        static const uint16_t map[6] = { OP_X_STR, OP_X_STRB, OP_X_STRH, OP_X_LDR, OP_X_LDRB, OP_X_LDRH };
        if (!(i.aux & LS_REG)) {
            if (!(i.aux & LS_U))
                i.imm = 0u - i.imm;
            i.op = map[i.sub];
            return;
        }
        // Register offset, added, shifted left
        if (!(i.aux & LS_U) || ((i.aux >> LS_SHIFT_SHIFT) & 7) != SHIFT_LSL || i.imm > 31)
            return;
        if (i.sub == LS_LDR)
            i.op = OP_X_LDR_RO;
        else if (i.sub == LS_STR)
            i.op = OP_X_STR_RO;
        else if (i.sub == LS_LDRB)
            i.op = OP_X_LDRB_RO;
        else
            return;
        i.aux = 0; // the shift is in imm
        return;
    }
    default:
        return;
    }
}

} // namespace

const uint16_t Core::COND_TABLE[16] = {
    COND_TABLE_DATA[0], COND_TABLE_DATA[1], COND_TABLE_DATA[2], COND_TABLE_DATA[3],
    COND_TABLE_DATA[4], COND_TABLE_DATA[5], COND_TABLE_DATA[6], COND_TABLE_DATA[7],
    COND_TABLE_DATA[8], COND_TABLE_DATA[9], COND_TABLE_DATA[10], COND_TABLE_DATA[11],
    COND_TABLE_DATA[12], COND_TABLE_DATA[13], COND_TABLE_DATA[14], COND_TABLE_DATA[15]
};

// The exclusive monitor that all the cores share. A load marks the address and remembers what it
// read, a store succeeds when its address is marked and the memory still holds that value.
class ExclusiveMonitor {
public:
    struct Slot {
        bool marked = false;
        uint32_t addr = 0;
        uint64_t value = 0;
    };

    static constexpr uint32_t GRANULE_MASK = ~0xFu;

    bool mark(Core &core, uint32_t addr, uint32_t size, uint64_t &value) {
        const std::lock_guard<std::mutex> lock(mutex);
        value = 0;
        if (!core.host.read(core.host.ctx, addr, &value, size))
            return false;
        Slot &slot = slots[core.processor_id % MAX_CORES];
        slot.marked = true;
        slot.addr = addr & GRANULE_MASK;
        slot.value = value;
        return true;
    }

    // Returns 0 when the store happened, 1 when not
    uint32_t store(Core &core, uint32_t addr, uint32_t size, uint64_t desired) {
        const std::lock_guard<std::mutex> lock(mutex);
        Slot &slot = slots[core.processor_id % MAX_CORES];
        if (!slot.marked || slot.addr != (addr & GRANULE_MASK))
            return 1;
        const uint64_t expected = slot.value;
        // The store ends every reservation on the block
        for (Slot &other : slots) {
            if (other.marked && other.addr == slot.addr)
                other.marked = false;
        }
        return core.host.cas(core.host.ctx, addr, size, desired, expected) ? 0 : 1;
    }

    void clear(uint32_t processor_id) {
        const std::lock_guard<std::mutex> lock(mutex);
        slots[processor_id % MAX_CORES].marked = false;
    }

private:
    std::mutex mutex;
    std::array<Slot, MAX_CORES> slots{};
};

static ExclusiveMonitor &monitor() {
    static ExclusiveMonitor instance;
    return instance;
}

bool exclusive_load(Core &core, uint32_t addr, uint32_t size, uint64_t &value) {
    if (monitor().mark(core, addr, size, value))
        return true;
    return core.fail_access("read", addr);
}

// 0 for a store that happened, 1 for one that didn't, 2 for a fault
uint32_t exclusive_store(Core &core, uint32_t addr, uint32_t size, uint64_t desired) {
    if (addr % size != 0) {
        core.fail_access("exclusive write", addr);
        return 2;
    }
    return monitor().store(core, addr, size, desired);
}

Core::Core(const Host &host_, uint32_t processor_id_)
    : host(host_)
    , processor_id(processor_id_) {
}

Core::~Core() = default;

bool Core::fail_access(const char *kind, uint32_t addr) {
    faulted = true;
    if (host.fault)
        host.fault(host.ctx, kind, addr, current_pc);
    return false;
}

uint32_t Core::cpsr() const {
    return (nzcv & 0xF0000000u) | (q << 27) | (static_cast<uint32_t>(itstate & 3) << 25) | (static_cast<uint32_t>(itstate >> 2) << 10)
        | (ge << 16) | (thumb ? (1u << 5) : 0) | (cpsr_misc & 0x3DFu);
}

void Core::set_cpsr(uint32_t value) {
    nzcv = value & 0xF0000000u;
    q = (value >> 27) & 1;
    ge = (value >> 16) & 0xF;
    itstate = static_cast<uint8_t>(((value >> 25) & 3) | (((value >> 10) & 0x3F) << 2));
    thumb = (value >> 5) & 1;
    cpsr_misc = value & 0x3DFu;
}

void Core::set_fpscr(uint32_t value) {
    fpscr = value & 0xFFF7009Fu;
}

void Core::clear_exclusive() {
    monitor().clear(processor_id);
}

void Core::invalidate(uint32_t start, uint64_t length) {
    {
        const std::lock_guard<std::mutex> lock(invalidate_mutex);
        invalidate_ranges.emplace_back(start, length);
    }
    invalidate_pending.store(true, std::memory_order_release);
}

void Core::erase_block(Block *block) {
    // The page index is cleaned by the caller
    blocks.erase(block->key);
}

void Core::apply_invalidations() {
    std::vector<std::pair<uint32_t, uint64_t>> ranges;
    {
        const std::lock_guard<std::mutex> lock(invalidate_mutex);
        ranges.swap(invalidate_ranges);
        invalidate_pending.store(false, std::memory_order_relaxed);
    }
    if (ranges.empty())
        return;
    std::unordered_set<Block *> victims;
    for (const auto &[start, length] : ranges) {
        if (length == 0)
            continue;
        const uint64_t end = std::min<uint64_t>(static_cast<uint64_t>(start) + length, 1ull << 32);
        const uint32_t first_page = start >> PAGE_SHIFT;
        const uint32_t last_page = static_cast<uint32_t>((end - 1) >> PAGE_SHIFT);
        auto check_page = [&](uint32_t page) {
            const auto it = page_index.find(page);
            if (it == page_index.end())
                return;
            for (Block *block : it->second) {
                if (block->start < end && block->end > start)
                    victims.insert(block);
            }
        };
        if (static_cast<uint64_t>(last_page) - first_page < page_index.size()) {
            for (uint64_t page = first_page; page <= last_page; page++)
                check_page(static_cast<uint32_t>(page));
        } else {
            for (const auto &entry : page_index) {
                if (entry.first >= first_page && entry.first <= last_page)
                    check_page(entry.first);
            }
        }
    }
    if (victims.empty())
        return;
    for (auto it = page_index.begin(); it != page_index.end();) {
        auto &vec = it->second;
        std::erase_if(vec, [&](Block *block) { return victims.contains(block); });
        if (vec.empty())
            it = page_index.erase(it);
        else
            ++it;
    }
    for (Block *block : victims)
        erase_block(block);
    // A block that was linked to one of them looks it up again
    epoch++;
    l1.fill(nullptr);
}


Block *Core::decode_block(uint32_t pc, bool thumb_state, uint8_t it) {
    auto block = std::make_unique<Block>();
    block->key = make_key(pc, thumb_state, it);
    block->start = pc;
    uint32_t addr = pc;
    uint8_t cur_it = it;
    bool fault = false;
    while (block->insts.size() < MAX_BLOCK_INSTS) {
        Inst inst;
        unsigned size;
        if (thumb_state) {
            uint16_t h1 = 0, h2 = 0;
            if (!host.read(host.ctx, addr, &h1, 2)) {
                fault = true;
                break;
            }
            if (thumb_is_32bit(h1) && !host.read(host.ctx, addr + 2, &h2, 2)) {
                fault = true;
                break;
            }
            size = decode_t32(addr, h1, h2, cur_it, inst);
        } else {
            uint32_t word = 0;
            if (!host.read(host.ctx, addr, &word, 4)) {
                fault = true;
                break;
            }
            decode_a32(addr, word, inst);
            inst.it = 0;
            size = 4;
        }
        specialize(inst);
        block->insts.push_back(inst);
        addr += size;
        if (inst.flags & F_END)
            break;
        if ((addr >> PAGE_SHIFT) != (pc >> PAGE_SHIFT))
            break;
    }
    if (block->insts.empty()) {
        (void)fault;
        // The code can't be fetched. This block isn't cached.
        fault_block = Block{};
        fault_block.start = pc;
        fault_block.end = pc;
        fault_block.end_thumb = thumb_state;
        Inst inst;
        inst.op = OP_FETCH_FAULT;
        inst.pc = pc;
        inst.it = it;
        inst.flags = F_END | (thumb_state ? (F_THUMB | F_T16) : 0);
        fault_block.insts.push_back(inst);
        fault_block.end = pc;
        finish_block(fault_block);
        return &fault_block;
    }
    block->end = addr;
    finish_block(*block);
    block->end_it = cur_it;
    block->end_thumb = thumb_state;
    if (blocks.size() >= MAX_CACHED_BLOCKS) {
        blocks.clear();
        page_index.clear();
        l1.fill(nullptr);
        epoch++;
    }
    Block *raw = block.get();
    const uint32_t first_page = raw->start >> PAGE_SHIFT, last_page = (raw->end - 1) >> PAGE_SHIFT;
    for (uint32_t page = first_page; page <= last_page; page++)
        page_index[page].push_back(raw);
    blocks.emplace(raw->key, std::move(block));
    return raw;
}

Block *Core::lookup(uint32_t pc, bool thumb_state, uint8_t it) {
    const uint64_t key = make_key(pc, thumb_state, it);
    const size_t slot = ((pc >> 1) ^ (pc >> 13)) & (L1_SIZE - 1);
    Block *cached = l1[slot];
    if (cached && cached->key == key)
        return cached;
    const auto found = blocks.find(key);
    Block *block;
    if (found != blocks.end())
        block = found->second.get();
    else
        block = decode_block(pc, thumb_state, it);
    if (block != &fault_block)
        l1[slot] = block;
    return block;
}

Exit Core::run(bool step) {
    Block *prev = nullptr;
    uint32_t prev_epoch = 0;
    for (;;) {
        if (invalidate_pending.load(std::memory_order_acquire)) {
            apply_invalidations();
            prev = nullptr;
        }
        if (stop_requested.load(std::memory_order_relaxed)) {
            stop_requested.store(false, std::memory_order_relaxed);
            return { ExitKind::stopped, 0, false };
        }
        const uint64_t key = make_key(r[15], thumb, itstate);
        Block *block = nullptr;
        if (prev && prev_epoch == epoch) {
            if (prev->link_epoch != epoch) {
                prev->links = {};
                prev->link_epoch = epoch;
            }
            for (const Block::Link &link : prev->links) {
                if (link.key == key) {
                    block = link.block;
                    break;
                }
            }
        }
        if (!block) {
            const uint32_t epoch_before = epoch;
            block = lookup(r[15], thumb, itstate);
            if (prev && prev_epoch == epoch && epoch_before == epoch && block != &fault_block) {
                prev->links[prev->link_next++ & 1] = { key, block };
            }
        }
        Exit exit;
        if (exec(block, step, exit)) {
            // WFI ends a run, but a step over it is only a step
            if (step && exit.kind == ExitKind::returned)
                return { ExitKind::stopped, 0, true };
            return exit;
        }
        if (step)
            return { ExitKind::stopped, 0, true };
        prev = last_block == &fault_block ? nullptr : last_block;
        prev_epoch = epoch;
    }
}

} // namespace interp
