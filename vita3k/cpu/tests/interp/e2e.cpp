// End to end test of the interpreter backend through the CPUState interface, on a real MemState.
// It runs small guest programs the way the kernel does: an import is an SVC stub, a call returns at
// a WFI, and the cache is invalidated by the host.
#include <cpu/arm.h>
#include <cpu/state.h>
#include <mem/functions.h>
#include <mem/ptr.h>
#include <mem/state.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

static int failures = 0;
#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::printf("FAIL line %d: %s\n", __LINE__, #cond);                    \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

static void put(MemState &mem, Address at, const std::vector<uint32_t> &words) {
    std::memcpy(Ptr<uint8_t>(at).get(mem), words.data(), words.size() * 4);
}

int main() {
    MemState mem;
    if (!init(mem, std::getenv("PAGE_TABLE") != nullptr)) {
        std::printf("mem init failed\n");
        return 1;
    }
    const Address code = alloc(mem, 0x10000, "code", 0x1000);
    const Address data = alloc(mem, 0x10000, "data", 0x1000);
    const Address stack = alloc(mem, 0x10000, "stack", 0x1000);
    CHECK(code && data && stack);

    set_cpu_backend(CPUBackend::interpreter);
    CPUStatePtr cpu = init_cpu(true, 1, 0, mem);
    CHECK(cpu != nullptr);
    if (!cpu)
        return 1;

    // The halt instruction the kernel uses: Thumb NOP, WFI
    const Address halt = code + 0xF00;
    put(mem, halt, { 0xBF30BF00 });
    cpu->return_pc = halt | 1;

    // 1. A loop that sums 1..100, stores it, and returns through the halt
    //      mov r0, #0; mov r1, #100; loop: add r0, r0, r1; subs r1, r1, #1; bne loop;
    //      ldr r2, =data; str r0, [r2]; bx lr
    const Address prog = code;
    put(mem, prog, { 0xE3A00000, 0xE3A01064, 0xE0800001, 0xE2511001, 0x1AFFFFFC, 0xE5820000, 0xE12FFF1E });
    cpu->set_context(CPUContext{});
    cpu->set_pc(prog);
    cpu->set_lr(halt | 1);
    cpu->set_sp(stack + 0x8000);
    cpu->set_reg(2, data);
    GuestExit exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned);
    CHECK(exit.value == 5050);
    CHECK(*Ptr<uint32_t>(data).get(mem) == 5050);

    // 2. A second run of the same code hits the cache, and gives the same result
    cpu->set_pc(prog);
    cpu->set_lr(halt | 1);
    cpu->set_reg(2, data + 8);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned && exit.value == 5050);
    CHECK(*Ptr<uint32_t>(data + 8).get(mem) == 5050);

    // 3. Self-modifying code needs an invalidation: mov r0, #1 becomes mov r0, #2
    const Address smc = code + 0x100;
    put(mem, smc, { 0xE3A00001, 0xE12FFF1E });
    cpu->set_pc(smc);
    cpu->set_lr(halt | 1);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned && exit.value == 1);
    put(mem, smc, { 0xE3A00002 });
    cpu->invalidate_jit_cache(smc, 4);
    cpu->set_pc(smc);
    cpu->set_lr(halt | 1);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned && exit.value == 2);

    // 4. An import: the stub is SVC, MOV pc, lr, NID
    const Address stub = code + 0x200;
    put(mem, stub, { 0xEF000000, 0xE1A0F00E, 0xDEADBEEF });
    cpu->set_pc(stub);
    cpu->set_lr(halt | 1);
    cpu->set_reg(0, 7);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::import);
    CHECK(exit.value == 0xDEADBEEF);
    CHECK(!exit.debugger_stop);
    // The kernel writes the result and runs on, the MOV returns to the halt
    cpu->set_reg(0, 42);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned && exit.value == 42);

    // 5. Thumb: movs r0, #5; adds r0, r0, r0; bx lr
    const Address th = code + 0x300;
    const uint16_t thumb_code[] = { 0x2005, 0x1800, 0x4770 };
    std::memcpy(Ptr<uint8_t>(th).get(mem), thumb_code, sizeof thumb_code);
    cpu->set_pc(th | 1);
    CHECK(cpu->is_thumb_mode());
    cpu->set_lr(halt | 1);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned && exit.value == 10);

    // 6. Single step
    cpu->set_pc(prog);
    cpu->set_lr(halt | 1);
    exit = cpu->run(CPUState::RunMode::single_step);
    CHECK(exit.kind == GuestExit::Kind::stopped && exit.debugger_stop);
    CHECK(cpu->get_pc() == prog + 4);

    // 7. A request to stop ends a loop that never ends (b .)
    const Address spin = code + 0x400;
    put(mem, spin, { 0xEAFFFFFE });
    cpu->set_pc(spin);
    cpu->request_stop();
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::stopped);

    // 8. A read of unmapped memory is a fault
    const Address bad = code + 0x500;
    put(mem, bad, { 0xE3A01000, 0xE5911000, 0xE12FFF1E }); // mov r1,#0; ldr r1,[r1]
    cpu->set_pc(bad);
    cpu->set_lr(halt | 1);
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::fault);

    // 9. VFP
    const Address fp = code + 0x600;
    // vmov s0, r0; vmov s1, r1; vadd.f32 s2, s2, s1; vmov r0, s2; bx lr
    put(mem, fp, { 0xEE000A10, 0xEE001A90, 0xEE311A20, 0xEE110A10, 0xE12FFF1E });
    cpu->set_pc(fp);
    cpu->set_lr(halt | 1);
    cpu->set_reg(0, std::bit_cast<uint32_t>(1.5f));
    cpu->set_reg(1, std::bit_cast<uint32_t>(2.25f));
    exit = cpu->run(CPUState::RunMode::run);
    CHECK(exit.kind == GuestExit::Kind::returned);
    // s2 starts as 0, so the sum is s1
    CHECK(exit.value == std::bit_cast<uint32_t>(2.25f));

    // 10. Context round trip
    CPUContext ctx = cpu->get_context();
    ctx.cpu_registers[5] = 0x1234;
    ctx.fpu_registers[7] = 3.5f;
    cpu->set_context(ctx);
    CHECK(cpu->get_reg(5) == 0x1234);
    CHECK(cpu->get_float_reg(7) == 3.5f);

    std::printf(failures ? "%d FAILURES\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
