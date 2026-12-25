# Interpreter backend tests

`e2e.cpp` runs small guest programs through `CPUState` on a real `MemState` (built as
`cpu-interpreter-tests`, run it with `PAGE_TABLE=1` as well to cover the page table mode).

`harness.cpp` and `difftest.py` compare the interpreter core with Unicorn (Cortex-A9, user mode)
on random instructions and random register and memory states:

    g++ -std=c++23 -O2 -I../../src/interp harness.cpp ../../src/interp/{core,decode_arm,decode_thumb,exec,vfp,neon}.cpp -o harness
    pip install unicorn capstone
    python3 difftest.py --harness ./harness --family arm_dp --count 20000 --skip-unpredictable
    python3 difftest.py --harness ./harness --family arm_neon --fp --ext --count 20000 --skip-unpredictable

Families: arm_dp arm_mul arm_ldst arm_extra arm_ldm arm_media arm_misc arm_branch arm_sync arm_vfp
arm_neon arm_neon_misc arm_neon_shift arm_neon_diff arm_neon_scalar arm_neon_imm t16 t32 it. Mismatches
that remain are encodings that the ARM manual calls UNPREDICTABLE (a PC destination, a write back
into the loaded register), which `--skip-unpredictable` leaves out.

## Fast path check and the FP arithmetic fuzz

The harness steps one instruction at a time, which uses the general loop of the core. The core runs blocks with
threaded dispatch and chains them, so `HARNESS_FAST=1 python3 difftest.py ...` also runs each case that way, after
the step run, and reports a case whose registers, flags or memory differ as status 9. The breakpoint it places after
the code can show up in a result when an instruction reads the code next to it, those are not failures. Set
`HARNESS_VERBOSE=1` to see which field differed.

`fparith.py --harness build/harness` fuzzes VFP add, subtract, multiply and divide with operands over the whole
exponent range, against Unicorn, including the FPSCR flags. It covers the exact inexact test of the fast path.
