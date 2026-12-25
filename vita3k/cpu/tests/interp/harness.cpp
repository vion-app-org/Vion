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

// Runs batches of instruction sequences through the interpreter core, for the differential test
// against Unicorn (see difftest.py). It reads a file of cases and writes a file of results.

#include "core.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

constexpr uint32_t CODE_BASE = 0x10000;
constexpr uint32_t CODE_SIZE = 0x1000;
constexpr uint32_t DATA_BASE = 0x20000;
constexpr uint32_t DATA_SIZE = 0x200;

struct Case {
    uint32_t ninst;
    uint32_t thumb;
    uint8_t code[32];
    uint32_t r[16];
    uint32_t cpsr;
    uint32_t ext[64];
    uint32_t fpscr;
    uint8_t data[DATA_SIZE];
};

struct Result {
    uint32_t status; // 0 ran, 1 fault, 2 undefined, 3 other exit
    uint32_t r[16];
    uint32_t cpsr;
    uint32_t ext[64];
    uint32_t fpscr;
    uint8_t data[DATA_SIZE];
};

constexpr uint32_t DATA_PAGE = 0x1000;

struct Memory {
    uint8_t code[CODE_SIZE];
    uint8_t data[DATA_PAGE];
    bool undefined = false;
};

static uint8_t *map(Memory &m, uint32_t addr, uint32_t size) {
    if (addr >= CODE_BASE && static_cast<uint64_t>(addr) + size <= CODE_BASE + CODE_SIZE)
        return m.code + (addr - CODE_BASE);
    if (addr >= DATA_BASE && static_cast<uint64_t>(addr) + size <= DATA_BASE + DATA_PAGE)
        return m.data + (addr - DATA_BASE);
    return nullptr;
}

static bool mem_read(void *ctx, uint32_t addr, void *dst, uint32_t size) {
    uint8_t *p = map(*static_cast<Memory *>(ctx), addr, size);
    if (!p)
        return false;
    std::memcpy(dst, p, size);
    return true;
}

static bool mem_write(void *ctx, uint32_t addr, const void *src, uint32_t size) {
    Memory &m = *static_cast<Memory *>(ctx);
    if (addr >= CODE_BASE && addr < CODE_BASE + CODE_SIZE)
        return false; // the code is not writable
    uint8_t *p = map(m, addr, size);
    if (!p)
        return false;
    std::memcpy(p, src, size);
    return true;
}

static bool mem_cas(void *ctx, uint32_t addr, uint32_t size, uint64_t desired, uint64_t expected) {
    uint8_t *p = map(*static_cast<Memory *>(ctx), addr, size);
    if (!p)
        return false;
    uint64_t cur = 0;
    std::memcpy(&cur, p, size);
    if (cur != expected)
        return false;
    std::memcpy(p, &desired, size);
    return true;
}

static void mem_undefined(void *ctx, uint32_t, bool, uint32_t) {
    static_cast<Memory *>(ctx)->undefined = true;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: harness cases results\n");
        return 2;
    }
    FILE *in = std::fopen(argv[1], "rb");
    FILE *out = std::fopen(argv[2], "wb");
    if (!in || !out)
        return 2;
    Case c;
    const bool check_fast = std::getenv("HARNESS_FAST") != nullptr;
    // Runs a case. With stop_pc it runs freely, as the emulator does, until a breakpoint it put there.
    auto run_case = [&](const Case &c, bool fast, uint32_t &final_pc, Result &res) {
        Memory mem;
        std::memset(mem.code, 0, sizeof(mem.code));
        std::memset(mem.data, 0, sizeof(mem.data));
        std::memcpy(mem.data, c.data, DATA_SIZE);
        std::memcpy(mem.code, c.code, sizeof(c.code));
        if (fast) {
            // A breakpoint after the last instruction ends the run
            const uint32_t off = final_pc - CODE_BASE;
            if (off + 4 <= sizeof(mem.code)) {
                const uint32_t bkpt = c.thumb ? 0xBE00BE00u : 0xE1200070u;
                std::memcpy(mem.code + off, &bkpt, 4);
            }
        }
        interp::Host host;
        host.ctx = &mem;
        host.read = mem_read;
        host.write = mem_write;
        host.cas = mem_cas;
        host.undefined = mem_undefined;
        interp::Core core(host, 0);
        for (int i = 0; i < 16; i++)
            core.r[i] = c.r[i];
        core.set_cpsr(c.cpsr);
        std::memcpy(core.v.s, c.ext, sizeof(c.ext));
        core.set_fpscr(c.fpscr);
        core.thumb = c.thumb;
        res = Result{};
        res.status = 0;
        if (fast) {
            const interp::Exit e = core.run(false);
            if (e.kind == interp::ExitKind::fault)
                res.status = 1;
            else if (e.kind == interp::ExitKind::import || core.faulted || (e.kind == interp::ExitKind::stopped && !e.debugger_stop))
                res.status = 3;
            else if (mem.undefined)
                res.status = 2;
        } else {
            for (uint32_t n = 0; n < c.ninst; n++) {
                const interp::Exit e = core.run(true);
                if (e.kind == interp::ExitKind::fault) {
                    res.status = 1;
                    break;
                }
                if (e.kind == interp::ExitKind::import || (e.kind == interp::ExitKind::stopped && !e.debugger_stop) || core.faulted) {
                    res.status = 3;
                    break;
                }
                if (mem.undefined) {
                    res.status = 2;
                    break;
                }
            }
            if (res.status == 0 && mem.undefined)
                res.status = 2;
        }
        final_pc = core.r[15];
        for (int i = 0; i < 16; i++)
            res.r[i] = core.r[i];
        res.cpsr = core.cpsr();
        std::memcpy(res.ext, core.v.s, sizeof(res.ext));
        res.fpscr = core.fpscr;
        std::memcpy(res.data, mem.data, DATA_SIZE);
    };
    while (std::fread(&c, sizeof(c), 1, in) == 1) {
        Result res{};
        uint32_t final_pc = 0;
        run_case(c, false, final_pc, res);
        if (check_fast && res.status == 0 && final_pc >= CODE_BASE && static_cast<uint64_t>(final_pc) + 4 <= static_cast<uint64_t>(CODE_BASE) + CODE_SIZE) {
            Result fast_res{};
            uint32_t pc2 = final_pc;
            run_case(c, true, pc2, fast_res);
            // The breakpoint stops with the pc at it, the same as the steps end
            if (fast_res.status != 0 || std::memcmp(fast_res.r, res.r, sizeof res.r) != 0 || fast_res.cpsr != res.cpsr
                || std::memcmp(fast_res.ext, res.ext, sizeof res.ext) != 0 || fast_res.fpscr != res.fpscr
                || std::memcmp(fast_res.data, res.data, DATA_SIZE) != 0)
            {
                if (std::getenv("HARNESS_VERBOSE"))
                    std::fprintf(stderr, "fast differs: status %d regs %d cpsr %d ext %d fpscr %d data %d\n", fast_res.status, std::memcmp(fast_res.r, res.r, sizeof res.r) != 0, fast_res.cpsr != res.cpsr, std::memcmp(fast_res.ext, res.ext, sizeof res.ext) != 0, fast_res.fpscr != res.fpscr, std::memcmp(fast_res.data, res.data, DATA_SIZE) != 0);
                if (std::getenv("HARNESS_VERBOSE"))
                    for (int k = 0; k < 16; k++)
                        if (fast_res.r[k] != res.r[k])
                            std::fprintf(stderr, "  r%d step %08x fast %08x\n", k, res.r[k], fast_res.r[k]);
                res.status = 9;
            }
        }
        std::fwrite(&res, sizeof(res), 1, out);
    }
    std::fclose(in);
    std::fclose(out);
    return 0;
}
