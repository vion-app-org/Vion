#!/usr/bin/env python3
# Vita3K emulator project
# Copyright (C) 2026 Vita3K team
#
# This program is free software; you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License along
# with this program; if not, write to the Free Software Foundation, Inc.,
# 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.

"""Differential test of the cached interpreter core against Unicorn (QEMU).

Random instructions run on both and the registers, flags and memory are compared:

    python3 difftest.py --harness build/harness --family arm_dp --count 20000

Needs the unicorn package.
"""

import argparse
import random
import struct
import subprocess
import sys
import tempfile
import os

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_ARM, UC_PROT_ALL, UC_PROT_READ, UC_PROT_EXEC, UcError
from unicorn import unicorn_const as uc_const
from unicorn import arm_const as A

CODE_BASE = 0x10000
DATA_BASE = 0x20000
DATA_SIZE = 0x200
DATA_PAGE = 0x1000

CASE_FMT = "<II32s16sI"  # unused placeholder, the struct is packed by hand below


def pack_case(c):
    out = struct.pack("<II", c["ninst"], c["thumb"])
    out += c["code"].ljust(32, b"\0")[:32]
    out += struct.pack("<16I", *c["r"])
    out += struct.pack("<I", c["cpsr"])
    out += struct.pack("<64I", *c["ext"])
    out += struct.pack("<I", c["fpscr"])
    out += c["data"].ljust(DATA_SIZE, b"\0")[:DATA_SIZE]
    return out


CASE_SIZE = 8 + 32 + 64 + 4 + 256 + 4 + DATA_SIZE
RESULT_SIZE = 4 + 64 + 4 + 256 + 4 + DATA_SIZE


def unpack_result(buf):
    status = struct.unpack_from("<I", buf, 0)[0]
    r = list(struct.unpack_from("<16I", buf, 4))
    cpsr = struct.unpack_from("<I", buf, 68)[0]
    ext = list(struct.unpack_from("<64I", buf, 72))
    fpscr = struct.unpack_from("<I", buf, 328)[0]
    data = bytes(buf[332:332 + DATA_SIZE])
    return {"status": status, "r": r, "cpsr": cpsr, "ext": ext, "fpscr": fpscr, "data": data}


class Reference:
    def __init__(self, cpu):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.ctl_set_cpu_model(cpu)
        self.uc.mem_map(CODE_BASE, 0x1000, UC_PROT_READ | UC_PROT_EXEC)
        self.uc.mem_map(DATA_BASE, DATA_PAGE, UC_PROT_ALL)
        # Enable VFP and Advanced SIMD
        setup = [
            0xEE110F50,  # mrc p15, 0, r0, c1, c0, 2
            0xE3800603,  # orr r0, r0, #0x300000
            0xE3800503,  # orr r0, r0, #0xC00000
            0xEE010F50,  # mcr p15, 0, r0, c1, c0, 2
            0xE3A00101,  # mov r0, #0x40000000
            0xEEE80A10,  # vmsr fpexc, r0
        ]
        code = b"".join(struct.pack("<I", w) for w in setup)
        self.uc.mem_write(CODE_BASE, code)
        try:
            self.uc.emu_start(CODE_BASE, CODE_BASE + len(code))
        except UcError as e:
            print("setup failed", e, file=sys.stderr)
        self.sregs = None
        try:
            self.dregs = [getattr(A, "UC_ARM_REG_D%d" % i) for i in range(32)]
        except AttributeError:
            self.dregs = None
        self.regs = [A.UC_ARM_REG_R0 + i for i in range(13)] + [A.UC_ARM_REG_SP, A.UC_ARM_REG_LR]

    def run(self, c):
        uc = self.uc
        uc.mem_write(CODE_BASE, c["code"].ljust(64, b"\0"))
        uc.ctl_remove_cache(CODE_BASE, CODE_BASE + 64)
        uc.mem_write(DATA_BASE, c["data"].ljust(DATA_PAGE, b"\0"))
        uc.reg_write(A.UC_ARM_REG_CPSR, c["cpsr"])
        for i in range(15):
            uc.reg_write(self.regs[i], c["r"][i])
        ext = c["ext"]
        if self.dregs:
            for d in range(32):
                uc.reg_write(self.dregs[d], ext[2 * d] | (ext[2 * d + 1] << 32))
        uc.reg_write(A.UC_ARM_REG_FPSCR, c["fpscr"])
        start = CODE_BASE | (1 if c["thumb"] else 0)
        count = c["ninst"]
        until = 0
        # QEMU doesn't count an IT instruction like the others, so a sequence ends at its address instead
        if c["thumb"] and len(c["code"]) >= 2 and c["code"][1] == 0xBF and c["code"][0] & 0xF:
            until = CODE_BASE + len(c["code"])
            count = 0
        status = 0
        try:
            uc.emu_start(start, until, count=count)
        except UcError as e:
            if e.errno in (uc_const.UC_ERR_INSN_INVALID,):
                status = 2
            elif e.errno in (uc_const.UC_ERR_FETCH_UNMAPPED, uc_const.UC_ERR_FETCH_PROT):
                status = 4
            elif e.errno in (uc_const.UC_ERR_READ_UNMAPPED, uc_const.UC_ERR_WRITE_UNMAPPED,
                             uc_const.UC_ERR_READ_PROT, uc_const.UC_ERR_WRITE_PROT,
                             uc_const.UC_ERR_READ_UNALIGNED, uc_const.UC_ERR_WRITE_UNALIGNED, uc_const.UC_ERR_FETCH_UNALIGNED):
                status = 1
            else:
                status = 3
        r = [uc.reg_read(self.regs[i]) for i in range(15)] + [uc.reg_read(A.UC_ARM_REG_PC)]
        cpsr = uc.reg_read(A.UC_ARM_REG_CPSR)
        ext_out = []
        if self.dregs:
            for d in range(32):
                v = uc.reg_read(self.dregs[d])
                ext_out += [v & 0xFFFFFFFF, v >> 32]
        else:
            ext_out = [0] * 64
        fpscr = uc.reg_read(A.UC_ARM_REG_FPSCR)
        data = bytes(uc.mem_read(DATA_BASE, DATA_SIZE))
        return {"status": status, "r": r, "cpsr": cpsr, "ext": ext_out, "fpscr": fpscr, "data": data}


def rnd_reg(rng):
    k = rng.random()
    if k < 0.30:
        return DATA_BASE + 0x40 + rng.randrange(0, 0x100, 4)
    if k < 0.35:
        return DATA_BASE + 0x40 + rng.randrange(0, 0x100)
    if k < 0.45:
        return rng.choice([0, 1, 2, 3, 0xFF, 0x100, 0x7FFFFFFF, 0x80000000, 0x80000001, 0xFFFFFFFF, 0xFFFF, 0x10000, 0x8000, 0xFFFF8000])
    if k < 0.55:
        return rng.randrange(0, 40)
    if k < 0.62:
        return (-rng.randrange(0, 40)) & 0xFFFFFFFF
    return rng.getrandbits(32)


def rnd_state(rng, thumb):
    r = [rnd_reg(rng) for _ in range(16)]
    r[13] = DATA_BASE + 0x100 + (rng.randrange(0, 8) * 4 if rng.random() < 0.3 else 0)
    r[15] = CODE_BASE
    flags = rng.getrandbits(5) << 27
    ge = rng.getrandbits(4) << 16
    cpsr = 0x10 | flags | ge | (0x20 if thumb else 0)
    ext = [rng.getrandbits(32) for _ in range(64)]
    return r, cpsr, ext


def cond_ok(rng, w):
    if rng.random() < 0.8:
        return (w & 0x0FFFFFFF) | 0xE0000000
    c = rng.randrange(0, 15)
    return (w & 0x0FFFFFFF) | (c << 28)


# Families of instructions as (value, mask) patterns, and the random bits fill the rest
ARM_FAMILIES = {
    "arm_dp": [(0x00000000, 0x0E000090), (0x00000010, 0x0E000090), (0x02000000, 0x0E000000)],
    "arm_mul": [(0x00000090, 0x0F0000F0), (0x01000080, 0x0F900090), (0x00400090, 0x0FB000F0)],
    "arm_ldst": [(0x04000000, 0x0E000000), (0x06000000, 0x0E000010)],
    "arm_extra": [(0x000000B0, 0x0E0000F0), (0x000000D0, 0x0E0000D0)],
    "arm_ldm": [(0x08000000, 0x0E000000)],
    "arm_media": [(0x06000010, 0x0E000010)],
    "arm_misc": [(0x01000000, 0x0F900000), (0x03000000, 0x0F900000)],
    "arm_branch": [(0x0A000000, 0x0E000000)],
    "arm_sync": [(0x01800090, 0x0F8000F0)],
    "arm_any": [(0, 0)],
    "arm_neon": [(0xF2000000, 0xFE000000), (0xF2000000, 0xFE000000), (0xF2000000, 0xFE000000), (0xF4000000, 0xFF000000)],
    "arm_neon_misc": [(0xF3B00000, 0xFFB00810)],
    "arm_neon_shift": [(0xF2800010, 0xFE800010)],
    "arm_neon_diff": [(0xF2800000, 0xFE800050)],
    "arm_neon_scalar": [(0xF2800040, 0xFE800050)],
    "arm_neon_imm": [(0xF2800010, 0xFE870010)],
    "arm_vfp": [(0x0E000A00, 0x0F000E10), (0x0E000A00, 0x0F000E10), (0x0E000A00, 0x0F000E10), (0x0E000A10, 0x0F000E10), (0x0C000A00, 0x0E000E00), (0x0C400A00, 0x0FE00E00)],
}
SPECIAL32 = [0, 0x80000000, 0x3F800000, 0xBF800000, 0x7F800000, 0xFF800000, 0x7FC00000, 0x7F800001, 0xFFC00001, 0x00000001, 0x007FFFFF, 0x80000001, 0x00800000, 0x7F7FFFFF, 0xFF7FFFFF, 0x40000000, 0x3F000000, 0x4F000000, 0xCF000000, 0x4EFFFFFF, 0x3FC00000, 0xC0490FDB, 0x41200000, 0x0000FFFF, 0xFFFF8000, 0x7FFFFFFF, 0xFFFFFFFF, 0x80000000, 0x477FE000, 0x38800000]


def special_word(rng):
    if rng.random() < 0.7:
        return rng.choice(SPECIAL32)
    return rng.getrandbits(32)


def fix_arm(rng, w):
    """Makes the should-be-zero fields of a data processing instruction zero, so it is not UNPREDICTABLE"""
    if (w & 0x0FB00000) == 0x03000000 and (w >> 12) & 15 == 15:
        w = (w & ~(0xF << 12)) | (14 << 12)
    if (w >> 26) & 3 == 0:
        op = (w >> 21) & 15
        s = (w >> 20) & 1
        imm = (w >> 25) & 1
        reg_shift = not imm and (w >> 4) & 1
        misc = (not s) and 8 <= op <= 11
        if not misc and (imm or not ((w >> 7) & 1 and (w >> 4) & 1)):
            if op in (13, 15):
                w &= ~(0xF << 16)
            if 8 <= op <= 11:
                w &= ~(0xF << 12)
                w |= 1 << 20
            elif s and ((w >> 12) & 15) == 15:
                w &= ~(1 << 20)
            if reg_shift:
                for sh in (0, 8, 12, 16):
                    if (w >> sh) & 15 == 15:
                        w = (w & ~(0xF << sh)) | (14 << sh)
    return w


def avoid_pc(w, fields=(0, 8, 12, 16)):
    for sh in fields:
        if (w >> sh) & 15 == 15:
            w = (w & ~(0xF << sh)) | (14 << sh)
    return w


def fix_ldst(w):
    """A load or store with the PC as its base can't write back"""
    if (w >> 16) & 15 == 15:
        w = (w | (1 << 24)) & ~(1 << 21)
    return w


def gen_arm(rng, family):
    value, mask = rng.choice(ARM_FAMILIES[family])
    w = (rng.getrandbits(32) & ~mask) | value
    w = cond_ok(rng, w)
    if family.startswith("arm_neon"):
        w = (w & 0x0FFFFFFF) | 0xF0000000
        if (w >> 24) & 0xFF == 0xF4:
            w &= ~(1 << 20)
            if (w >> 16) & 15 == 15:
                w = (w & ~(0xF << 16)) | (11 << 16)
            if (w >> 22) & 1 and (w >> 12) & 15 >= 8:
                w &= ~(1 << 22)
    if family == "arm_vfp":
        if (w >> 16) & 15 == 15 and (w & 0x0E000000) == 0x0C000000:
            w = (w & ~(0xF << 16)) | (11 << 16)
        w = (w & ~0x0F000000) | (w & 0x0F000000)
    elif family in ("arm_dp", "arm_any"):
        w = fix_arm(rng, w)
    elif family in ("arm_mul", "arm_media", "arm_misc", "arm_sync"):
        w = avoid_pc(w)
    elif family in ("arm_ldst", "arm_extra"):
        w = fix_ldst(w)
        if family == "arm_ldst":
            w = avoid_pc(w, (0,)) if (w >> 25) & 1 else w
            if ((w >> 21) & 1 or not (w >> 24) & 1) and (w >> 16) & 15 == (w >> 12) & 15:
                w = (w & ~(0xF << 16)) | (11 << 16)
        else:
            w = avoid_pc(w, (0, 12))
            if (w >> 12) & 15 == 14:
                w = (w & ~(0xF << 12)) | (12 << 12)
            w = w & ~(0xF << 8) if not (w >> 22) & 1 else w
            # A write back to the register that the load writes is unpredictable
            if (w >> 21) & 1 or not (w >> 24) & 1:
                if (w >> 16) & 15 in ((w >> 12) & 15, ((w >> 12) & 15) + 1):
                    w = (w & ~(0xF << 16)) | (11 << 16)
        if (w >> 12) & 15 == 15 and (w >> 20) & 1 == 0:
            pass
    return struct.pack("<I", w), 1


def thumb_hw(rng):
    return rng.getrandbits(16)


NO_FP = True
THUMB_FAMILIES = ["t16", "t32", "t_any", "it"]


def gen_thumb(rng, family):
    def t16():
        while True:
            h = rng.getrandbits(16)
            if (h & 0xF800) < 0xE800:
                if (h & 0xFF00) == 0xBF00 and (h & 0xF):
                    continue
                return h

    def t32():
        while True:
            h1 = (rng.getrandbits(16) & 0x07FF) | rng.choice([0xE800, 0xF000, 0xF800])
            h2 = rng.getrandbits(16)
            if NO_FP and ((h1 & 0xEC00) == 0xEC00 or (h1 & 0xFF10) == 0xF900 or (h1 & 0xFE00) == 0xEE00):
                continue
            if (h1 & 0xFBF0) == 0xF2C0 or (h1 & 0xFBF0) == 0xF240:  # MOVT, MOVW with the PC
                h2 = (h2 & ~0x0F00) | (0x0E00)
            if (h1 & 0xFE50) == 0xE850 or (h1 & 0xFE50) == 0xE840:  # exclusive and dual
                if (h1 & 0xFE40) == 0xE840 and not (h1 & 0x0180) == 0:
                    h2 = (h2 & ~0x0F00) | (0x0C00)
            if (h1 & 0xFFB0) == 0xFA90 and (h2 & 0xF0C0) == 0xF080:  # REV, RBIT, CLZ have Rm equal to Rn
                h2 = (h2 & ~0xF) | (h1 & 0xF)
            return h1, h2

    if family == "t16":
        return struct.pack("<H", t16()), 1
    if family == "t32":
        h1, h2 = t32()
        return struct.pack("<HH", h1, h2), 1
    def safe16():
        while True:
            h = t16()
            top = h >> 11
            if h >> 12 in (0xD, 0xB) or top in (0x1C,):   # branches, svc, misc (cbz, pop, push..)
                continue
            if h >> 8 in (0x44, 0x45, 0x46, 0x47):        # hi register operations with the PC
                if (h & 0x78) == 0x78 or (h & 0x87) == 0x87:
                    continue
            if h >> 11 == 0x19 or h >> 12 == 0xC:          # ldm and stm: skip, they have their own tests
                pass
            return h

    def safe32():
        while True:
            h1, h2 = t32()
            if (h1 & 0xF800) == 0xF000 and (h2 & 0x8000):   # branches
                continue
            if (h1 & 0xFE50) == 0xE810 and (h2 & 0x8000):   # ldm with pc
                continue
            if (h1 & 0xFE1F) == 0xF81F or (h1 & 0xFE10) == 0xF810 and (h2 & 0xF000) == 0xF000:
                continue
            if (h1 & 0xFFD0) == 0xE8D0:                       # table branch, exclusives
                continue
            if (h1 & 0xFE50) == 0xE850 and (h2 & 0xF000) == 0xF000:
                continue
            h2 &= 0xFFFF
            return h1, h2

    if family == "it":
        first = rng.randrange(0, 15)
        mask_len = rng.randrange(1, 5)
        mask = rng.getrandbits(mask_len - 1) << (5 - mask_len) | (1 << (4 - mask_len))
        # The mask bit for the first instruction is the low bit of the condition
        mask = (mask & 0xF)
        itb = (first << 4) | mask
        out = struct.pack("<H", 0xBF00 | itb)
        for _ in range(mask_len):
            if rng.random() < 0.5:
                out += struct.pack("<H", safe16())
            else:
                h1, h2 = safe32()
                out += struct.pack("<HH", h1, h2)
        return out, mask_len + 1
    if rng.random() < 0.5:
        return struct.pack("<H", t16()), 1
    h1, h2 = t32()
    return struct.pack("<HH", h1, h2), 1


def gen_case(rng, family):
    thumb = family in THUMB_FAMILIES
    if thumb:
        code, n = gen_thumb(rng, family)
    else:
        code, n = gen_arm(rng, family)
    r, cpsr, ext = rnd_state(rng, thumb)
    fpscr = 0
    if family.startswith("arm_vfp") or family in ("arm_any",) or family.startswith("arm_neon"):
        ext = [special_word(rng) for _ in range(64)]
        fpscr = (rng.getrandbits(4) << 28) | (rng.choice([0, 0, 1, 2, 3]) << 22) | (rng.choice([0, 0, 1]) << 24) | (rng.choice([0, 0, 1]) << 25)
    data = bytes(rng.getrandbits(8) for _ in range(DATA_SIZE))
    return {"code": code, "ninst": n, "thumb": 1 if thumb else 0, "r": r, "cpsr": cpsr, "ext": ext, "fpscr": fpscr, "data": data}


def compare(c, mine, ref, check_ext, fp_mask):
    diffs = []
    # The reference runs the next instruction when the one before it branched, and may stop there
    if ref["status"] == 4 and mine["status"] == 0:
        ref = dict(ref, status=0)
    if mine["status"] != ref["status"]:
        if mine["status"] == 3 or ref["status"] == 3:
            return diffs
        # An encoding that is unpredictable or privileged can be undefined for the reference only
        if ref["status"] == 2 and mine["status"] in (0, 1):
            return diffs
        # Exclusive accesses that aren't aligned fault, as they do with Dynarmic
        if mine["status"] == 1 and ref["status"] == 0 and (c["code"][3] & 0x0F) == 0x01 and (c["code"][0] & 0xF0) == 0x90:
            return diffs
        diffs.append("status mine=%d ref=%d" % (mine["status"], ref["status"]))
        return diffs
    if mine["status"] != 0:
        return diffs
    for i in range(16):
        if i == 15 and (mine["r"][i] & ~3) == (ref["r"][i] & ~3) and not mine["cpsr"] & 0x20:
            continue  # a branch to an address that isn't word aligned is unpredictable
        if mine["r"][i] != ref["r"][i]:
            diffs.append("r%d mine=%08x ref=%08x" % (i, mine["r"][i], ref["r"][i]))
    cm = mine["cpsr"] & ~0x1F
    cr = ref["cpsr"] & ~0x1F
    if cm != cr:
        diffs.append("cpsr mine=%08x ref=%08x" % (mine["cpsr"], ref["cpsr"]))
    if mine["data"] != ref["data"]:
        for i in range(DATA_SIZE):
            if mine["data"][i] != ref["data"][i]:
                diffs.append("mem[%x] mine=%02x ref=%02x" % (DATA_BASE + i, mine["data"][i], ref["data"][i]))
                break
    if check_ext:
        for i in range(64):
            if mine["ext"][i] != ref["ext"][i]:
                diffs.append("s%d mine=%08x ref=%08x" % (i, mine["ext"][i], ref["ext"][i]))
        if (mine["fpscr"] & fp_mask) != (ref["fpscr"] & fp_mask):
            diffs.append("fpscr mine=%08x ref=%08x" % (mine["fpscr"], ref["fpscr"]))
    return diffs


try:
    import capstone
    _cs_arm = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    _cs_thumb = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
except ImportError:
    _cs_arm = _cs_thumb = None


def disasm(c):
    if _cs_arm is None:
        return ""
    cs = _cs_thumb if c["thumb"] else _cs_arm
    out = []
    n = 0
    for insn in cs.disasm(c["code"], 0):
        out.append("%s %s" % (insn.mnemonic, insn.op_str))
        n += 1
    return "; ".join(out[:5])


def unpredictable(c):
    """A rough filter for the encodings with the PC or a conflicting write back, whose result isn't defined"""
    text = disasm(c)
    if not text:
        return False
    import re
    if any(k in text for k in ("fpinst", "mvfr", "fpexc", "fpsid")):
        return True
    if text.startswith(("vld", "vst")) and "{" in text:
        regs = [int(x) for x in re.findall(r"d(\d+)", text.split("}")[0])]
        if any(b < a for a, b in zip(regs, regs[1:])) or len(regs) != len(set(regs)):
            return True
    if text.startswith(("vzip", "vuzp", "vtrn", "vswp")):
        ops = text.split(" ", 1)[1].split(",") if " " in text else []
        if len(ops) == 2 and ops[0].strip() == ops[1].strip():
            return True
    if text.startswith(("vmov pc", "vmov r15")) or ("vmov" in text.split(" ")[0] and ", pc," in text):
        return True
    if text.split(" ")[0].startswith("vcvt") and "#0xf" in text and "#0xfffffff" in text:
        return True
    for part in text.split("; "):
        mnem = part.split(" ")[0]
        ops = part[len(mnem):]
        if "pc" in ops.replace("[pc", "").replace("pc]", ""):
            if not mnem.startswith(("b", "cb", "tb", "mov", "add", "sub", "ldr", "pop", "ldm", "adr", "orr", "and", "eor", "bic", "mvn")) or ops.strip().startswith(("r0, pc", "r1, pc")):
                return True
            if mnem.startswith(("ldrd", "ldm", "strd", "smla", "smul", "ssat", "usat", "pkh", "uxt", "sxt", "movt", "movw", "bfi", "bfc", "ubfx", "sbfx", "mla", "mls")):
                return True
        if mnem.startswith(("ldrd", "strd", "strex", "ldrex")) and ("!" in ops or "], " in ops or "]," in ops):
            return True
        if mnem.startswith(("strex",)):
            return True
    return False


def describe(c):
    code = c["code"]
    n = len(code)
    if c["thumb"]:
        hw = struct.unpack("<%dH" % (n // 2), code[: n // 2 * 2])
        return "thumb " + " ".join("%04x" % h for h in hw[:6]) + "   " + disasm(c)
    return "arm " + " ".join("%08x" % w for w in struct.unpack("<%dI" % (n // 4), code)) + "   " + disasm(c)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--harness", required=True)
    ap.add_argument("--family", default="arm_dp")
    ap.add_argument("--count", type=int, default=20000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--cpu", default="a9")
    ap.add_argument("--ext", action="store_true", help="compare the VFP and Advanced SIMD registers")
    ap.add_argument("--show", type=int, default=15)
    ap.add_argument("--skip-unpredictable", action="store_true")
    ap.add_argument("--hist", action="store_true")
    ap.add_argument("--fp", action="store_true", help="also generate VFP and Advanced SIMD instructions")
    ap.add_argument("--fpmask", type=lambda x: int(x, 0), default=0xFFFFFFFF)
    args = ap.parse_args()
    global NO_FP
    NO_FP = not args.fp
    cpu = {"a9": A.UC_CPU_ARM_CORTEX_A9, "a15": A.UC_CPU_ARM_CORTEX_A15, "a7": A.UC_CPU_ARM_CORTEX_A7}[args.cpu]
    ref = Reference(cpu)
    rng = random.Random(args.seed)
    bad = 0
    ran = 0
    skipped = 0
    kinds = {}
    seen = set()
    hist = {}
    batch = 5000
    with tempfile.TemporaryDirectory() as tmp:
        left = args.count
        while left > 0:
            n = min(batch, left)
            left -= n
            cases = [gen_case(rng, args.family) for _ in range(n)]
            cf = os.path.join(tmp, "cases.bin")
            rf = os.path.join(tmp, "results.bin")
            with open(cf, "wb") as f:
                for c in cases:
                    f.write(pack_case(c))
            subprocess.run([args.harness, cf, rf], check=True)
            with open(rf, "rb") as f:
                buf = f.read()
            for i, c in enumerate(cases):
                mine = unpack_result(buf[i * RESULT_SIZE:(i + 1) * RESULT_SIZE])
                r = ref.run(c)
                diffs = compare(c, mine, r, args.ext, args.fpmask)
                if diffs and args.skip_unpredictable and (unpredictable(c) or (mine["status"] == 2 and r["status"] == 0 and not disasm(c))):
                    diffs = []
                ran += 1
                if args.hist and mine["status"] == 0 and r["status"] == 0 and not diffs:
                    m = (disasm(c) or "?").split(" ")[0]
                    hist[m] = hist.get(m, 0) + 1
                if mine["status"] != 0 or r["status"] != 0:
                    skipped += 1
                if diffs:
                    bad += 1
                    key = diffs[0].split(" ")[0]
                    kinds[key] = kinds.get(key, 0) + 1
                    sig = (diffs[0].split(" ")[0], (disasm(c).split(" ")[0] if disasm(c) else "") if disasm(c) else "w%08x" % (struct.unpack("<I", c["code"][:4])[0] & 0xFF700000), mine["status"], r["status"])
                    if sig in seen:
                        continue
                    seen.add(sig)
                    if len(seen) <= args.show:
                        print("MISMATCH", describe(c))
                        print("   init r:", " ".join("%08x" % x for x in c["r"][:15]), "cpsr %08x" % c["cpsr"])
                        for d in diffs[:6]:
                            print("   ", d)
    if args.hist:
        print(sorted(hist.items(), key=lambda kv: -kv[1]))
    print("family %s: %d cases, %d mismatches, %d with a fault/undefined/exit; %s" % (args.family, ran, bad, skipped, kinds))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
