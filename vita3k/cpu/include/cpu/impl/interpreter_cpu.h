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

#include <cpu/state.h>

#include <memory>

namespace interp {
class Core;
}

// A CPU backend that interprets the guest code instead of generating host code. It decodes the
// code into cached blocks, so it is fast enough to be used, and it needs no writable and
// executable memory, which makes it the backend of iOS and iPadOS.
class InterpreterCPU : public CPUState {
public:
    InterpreterCPU(MemState &mem, SceUID thread_id, std::size_t processor_id);
    ~InterpreterCPU() override;

    GuestExit run(RunMode mode) override;
    void request_stop() override;
    void invalidate_jit_cache(Address start, size_t length) override;
    void clear_exclusive() override;

    uint32_t get_reg(uint8_t idx) override;
    void set_reg(uint8_t idx, uint32_t val) override;

    uint32_t get_cpsr() override;
    void set_cpsr(uint32_t val) override;

    uint32_t get_tpidruro() override;
    void set_tpidruro(uint32_t val) override;

    uint32_t get_tpidrurw() override;
    void set_tpidrurw(uint32_t val) override;

    float get_float_reg(uint8_t idx) override;
    void set_float_reg(uint8_t idx, float val) override;

    uint32_t get_fpscr() override;
    void set_fpscr(uint32_t val) override;

    CPUContext get_context() override;
    void set_context(const CPUContext &ctx) override;

    void set_log_code(bool log) override;
    void set_log_mem(bool log) override;
    bool get_log_mem() override;

    bool log_mem = false;
    bool log_code = false;

private:
    std::unique_ptr<interp::Core> core;
};
