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

#include <cpu/impl/interpreter_cpu.h>

#include "interp/core.h"

#include <cpu/arm.h>
#include <mem/functions.h>
#include <mem/ptr.h>
#include <util/log.h>

#include <algorithm>
#include <bit>
#include <cstring>

namespace {

// The callbacks of the core. ctx is the InterpreterCPU.

// Runs fn on each piece of [addr, addr + size) that is in one guest page. With a page table the
// pages are in separate host blocks, without it the whole range is in one.
template <typename Fn>
bool for_each_chunk(const MemState &mem, uint32_t addr, uint32_t size, Fn &&fn) {
    if (!is_valid_addr_len(mem, addr, size))
        return false;
    if (!mem.use_page_table) {
        fn(Ptr<uint8_t>(addr).get(mem), 0u, size);
        return true;
    }
    uint32_t done = 0;
    while (done < size) {
        const uint32_t at = addr + done;
        const uint32_t chunk = std::min(size - done, GUEST_PAGE_SIZE - at % GUEST_PAGE_SIZE);
        fn(Ptr<uint8_t>(at).get(mem), done, chunk);
        done += chunk;
    }
    return true;
}

bool host_read(void *ctx, uint32_t addr, void *dst, uint32_t size) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    const bool ok = for_each_chunk(cpu.mem, addr, size, [&](const uint8_t *src, uint32_t offset, uint32_t count) {
        std::memcpy(static_cast<uint8_t *>(dst) + offset, src, count);
    });
    if (ok && cpu.log_mem) {
        uint64_t value = 0;
        std::memcpy(&value, dst, std::min<uint32_t>(size, 8));
        LOG_TRACE("Read {} bytes at address: 0x{:x}, val = 0x{:x}", size, addr, value);
    }
    return ok;
}

bool host_write(void *ctx, uint32_t addr, const void *src, uint32_t size) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    const bool ok = for_each_chunk(cpu.mem, addr, size, [&](uint8_t *dst, uint32_t offset, uint32_t count) {
        std::memcpy(dst, static_cast<const uint8_t *>(src) + offset, count);
    });
    if (ok && cpu.log_mem) {
        uint64_t value = 0;
        std::memcpy(&value, src, std::min<uint32_t>(size, 8));
        LOG_TRACE("Write {} bytes at addr: 0x{:x}, val = 0x{:x}", size, addr, value);
    }
    return ok;
}

bool host_cas(void *ctx, uint32_t addr, uint32_t size, uint64_t desired, uint64_t expected) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    // The core checked the alignment, the access may still be to memory the guest can't use
    if (addr % size != 0 || !is_valid_addr_len(cpu.mem, addr, size))
        return false;
    switch (size) {
    case 1: return Ptr<uint8_t>(addr).atomic_compare_and_swap(cpu.mem, static_cast<uint8_t>(desired), static_cast<uint8_t>(expected));
    case 2: return Ptr<uint16_t>(addr).atomic_compare_and_swap(cpu.mem, static_cast<uint16_t>(desired), static_cast<uint16_t>(expected));
    case 4: return Ptr<uint32_t>(addr).atomic_compare_and_swap(cpu.mem, static_cast<uint32_t>(desired), static_cast<uint32_t>(expected));
    default: return Ptr<uint64_t>(addr).atomic_compare_and_swap(cpu.mem, desired, expected);
    }
}

void host_fault(void *ctx, const char *kind, uint32_t addr, uint32_t pc) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    MemState &mem = cpu.mem;
    if (std::strcmp(kind, "fetch") == 0) {
        // Code can't run from a page that isn't mapped, like the null pages or a block that was
        // freed, and the fetch ends the app
        LOG_CRITICAL("PC is 0x{:x} in thread {}, ending the app\n{}", pc, cpu.thread_id, cpu.get_context().description());
        return;
    }
    if (!mem.invalid_access_logged.test_and_set())
        LOG_ERROR("Invalid {} at 0x{:x} by thread {} (pc 0x{:x}). Set LOG_INVALID_ACCESS for full reports", kind, addr, cpu.thread_id, pc);
    else
        LOG_ERROR("Invalid {} at 0x{:x} by thread {} (pc 0x{:x})", kind, addr, cpu.thread_id, pc);
}

void host_trace(void *ctx, uint32_t pc, bool thumb) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    const bool valid = is_valid_addr(cpu.mem, pc);
    const std::string disassembly = valid ? cpu.disassemble(pc, thumb) : "invalid address";
    LOG_TRACE("{} ({}): {} {}", log_hex(reinterpret_cast<uint64_t>(ctx)), cpu.thread_id, log_hex(pc), disassembly);
}

void host_undefined(void *ctx, uint32_t pc, bool thumb, uint32_t word) {
    InterpreterCPU &cpu = *static_cast<InterpreterCPU *>(ctx);
    LOG_WARN("Undefined instruction at address 0x{:X}, instruction 0x{:X} ({})", pc, word, cpu.disassemble(pc, thumb));
    LOG_ERROR("Unimplemented instruction at address {}:\n{}", log_hex(pc), cpu.get_context().description());
}

} // namespace

InterpreterCPU::InterpreterCPU(MemState &mem, SceUID thread_id, std::size_t processor_id)
    : CPUState(mem, thread_id, processor_id) {
    interp::Host host;
    host.ctx = this;
    host.read = host_read;
    host.write = host_write;
    host.cas = host_cas;
    host.fault = host_fault;
    host.trace = host_trace;
    host.undefined = host_undefined;
    core = std::make_unique<interp::Core>(host, static_cast<uint32_t>(processor_id));
}

InterpreterCPU::~InterpreterCPU() = default;

GuestExit InterpreterCPU::run(RunMode mode) {
    const bool step = mode == RunMode::single_step;
    // Direct guest memory access for the core. Refreshed here as the memory is made anew for each game.
    // Off while memory is logged, as the host callbacks log it.
    if (mem.pages && !log_mem) {
        core->fast_pages = reinterpret_cast<const volatile uint8_t *>(mem.pages.get());
        core->fast_base = mem.memory.get();
        core->fast_table = mem.use_page_table ? mem.page_table.get() : nullptr;
        core->fast_min = std::max<uint32_t>(mem.host_page_size, GUEST_PAGE_SIZE);
    } else {
        core->fast_pages = nullptr;
    }
    const interp::Exit exit = core->run(step);
    switch (exit.kind) {
    case interp::ExitKind::fault:
        return { GuestExit::Kind::fault };
    case interp::ExitKind::import: {
        // The NID is the word after the instruction that follows the SVC
        const uint32_t nid = *Ptr<uint32_t>(core->r[arm::REG_PC] + arm::ARM_INSTRUCTION_SIZE).get(mem);
        return { GuestExit::Kind::import, nid, step };
    }
    case interp::ExitKind::returned:
        // A step never returns
        if (!step)
            return { GuestExit::Kind::returned, core->r[0] };
        return { GuestExit::Kind::stopped, 0, true };
    default:
        return { GuestExit::Kind::stopped, 0, exit.debugger_stop };
    }
}

void InterpreterCPU::request_stop() {
    core->request_stop();
}

void InterpreterCPU::invalidate_jit_cache(Address start, size_t length) {
    core->invalidate(start, length);
}

void InterpreterCPU::clear_exclusive() {
    core->clear_exclusive();
}

uint32_t InterpreterCPU::get_reg(uint8_t idx) {
    return core->r[idx];
}

void InterpreterCPU::set_reg(uint8_t idx, uint32_t val) {
    core->r[idx] = val;
}

uint32_t InterpreterCPU::get_cpsr() {
    return core->cpsr();
}

void InterpreterCPU::set_cpsr(uint32_t val) {
    core->set_cpsr(val);
}

uint32_t InterpreterCPU::get_tpidruro() {
    return core->tpidruro;
}

void InterpreterCPU::set_tpidruro(uint32_t val) {
    core->tpidruro = val;
}

uint32_t InterpreterCPU::get_tpidrurw() {
    return core->tpidrurw;
}

void InterpreterCPU::set_tpidrurw(uint32_t val) {
    core->tpidrurw = val;
}

float InterpreterCPU::get_float_reg(uint8_t idx) {
    return std::bit_cast<float>(core->v.s[idx]);
}

void InterpreterCPU::set_float_reg(uint8_t idx, float val) {
    core->v.s[idx] = std::bit_cast<uint32_t>(val);
}

uint32_t InterpreterCPU::get_fpscr() {
    return core->fpscr;
}

void InterpreterCPU::set_fpscr(uint32_t val) {
    core->set_fpscr(val);
}

CPUContext InterpreterCPU::get_context() {
    CPUContext ctx;
    std::copy(std::begin(core->r), std::end(core->r), ctx.cpu_registers.begin());
    for (size_t i = 0; i < ctx.fpu_registers.size(); ++i)
        ctx.fpu_registers[i] = std::bit_cast<float>(core->v.s[i]);
    ctx.cpsr = core->cpsr();
    ctx.fpscr = core->fpscr;
    ctx.tpidrurw = core->tpidrurw;
    return ctx;
}

void InterpreterCPU::set_context(const CPUContext &ctx) {
    std::copy(ctx.cpu_registers.begin(), ctx.cpu_registers.end(), core->r);
    for (size_t i = 0; i < ctx.fpu_registers.size(); ++i)
        core->v.s[i] = std::bit_cast<uint32_t>(ctx.fpu_registers[i]);
    core->set_cpsr(ctx.cpsr);
    core->set_fpscr(ctx.fpscr);
    core->tpidrurw = ctx.tpidrurw;
}

void InterpreterCPU::set_log_code(bool log) {
    log_code = log;
    core->set_trace(log);
}

void InterpreterCPU::set_log_mem(bool log) {
    log_mem = log;
}

bool InterpreterCPU::get_log_mem() {
    return log_mem;
}
