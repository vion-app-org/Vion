#!/usr/bin/env python3
"""Fuzzes the VFP add, subtract, multiply and divide with operands over the whole exponent range, against Unicorn.
    fparith.py --harness build/harness [--count N] [--seed S]
"""
import argparse, os, random, struct, subprocess, tempfile
import difftest as d
from unicorn import arm_const as A

ap = argparse.ArgumentParser()
ap.add_argument("--harness", required=True)
ap.add_argument("--count", type=int, default=20000)
ap.add_argument("--seed", type=int, default=1)
args = ap.parse_args()
rng = random.Random(args.seed)


def f32():
    k = rng.random()
    sign = rng.getrandbits(1) << 31
    if k < 0.05:
        return sign | rng.choice([0, 0x7F800000, 0x00800000, 0x7F7FFFFF, 0x00000001, 0x007FFFFF, 0x3F800000])
    if k < 0.15:
        return sign | rng.getrandbits(23)  # denormal
    if k < 0.5:
        return sign | (rng.randrange(1, 255) << 23) | rng.getrandbits(23)
    # exponents near each other and near the ends, with few mantissa bits so that results are often exact
    e = rng.choice([1, 2, 3, 20, 100, 127, 128, 150, 200, 252, 253, 254, rng.randrange(1, 255)])
    m = rng.getrandbits(23) if rng.random() < 0.5 else (rng.getrandbits(rng.randrange(0, 8)) << 15)
    return sign | (e << 23) | m


def f64():
    k = rng.random()
    sign = rng.getrandbits(1) << 63
    if k < 0.05:
        return sign | rng.choice([0, 0x7FF0000000000000, 0x0010000000000000, 0x7FEFFFFFFFFFFFFF, 1, 0x000FFFFFFFFFFFFF, 0x3FF0000000000000])
    if k < 0.15:
        return sign | rng.getrandbits(52)
    if k < 0.5:
        return sign | (rng.randrange(1, 2047) << 52) | rng.getrandbits(52)
    e = rng.choice([1, 2, 3, 50, 500, 1023, 1024, 1100, 1500, 2044, 2045, 2046, rng.randrange(1, 2047)])
    m = rng.getrandbits(52) if rng.random() < 0.5 else (rng.getrandbits(rng.randrange(0, 12)) << 40)
    return sign | (e << 52) | m


# vadd, vsub, vmul, vdiv: Sd = Sn op Sm, d0 = d1 op d2 and s0 = s2 op s4
OPS = {
    ("f32", "add"): 0xEE300A00 | (1 << 16) | 2,   # vadd.f32 s0, s2, s1
    ("f32", "sub"): 0xEE300A40 | (1 << 16) | 2,
    ("f32", "mul"): 0xEE200A00 | (1 << 16) | 2,
    ("f32", "div"): 0xEE800A00 | (1 << 16) | 2,
    ("f64", "add"): 0xEE300B00 | (1 << 16) | 2,
    ("f64", "sub"): 0xEE300B40 | (1 << 16) | 2,
    ("f64", "mul"): 0xEE200B00 | (1 << 16) | 2,
    ("f64", "div"): 0xEE800B00 | (1 << 16) | 2,
}
cases = []
for i in range(args.count):
    kind = rng.choice(list(OPS))
    word = OPS[kind]
    r, cpsr, ext = d.rnd_state(rng, False)
    ext = list(ext)
    if kind[0] == "f32":
        for k in range(64):
            ext[k] = f32()
    else:
        for k in range(0, 64, 2):
            v = f64()
            ext[k], ext[k + 1] = v & 0xFFFFFFFF, v >> 32
    fpscr = rng.choice([0, 0, 0x01000000, 0x02000000, 0x03000000, 0x04000000, 0x00C00000, 0x00800000])
    cases.append({"code": struct.pack("<I", word), "ninst": 1, "thumb": 0, "r": r, "cpsr": cpsr, "ext": ext, "fpscr": fpscr,
                  "data": bytes(rng.getrandbits(8) for _ in range(d.DATA_SIZE)), "kind": kind})
with tempfile.TemporaryDirectory() as tmp:
    cf, rf = os.path.join(tmp, "c"), os.path.join(tmp, "r")
    open(cf, "wb").write(b"".join(d.pack_case(c) for c in cases))
    subprocess.run([args.harness, cf, rf], check=True)
    raw = open(rf, "rb").read()
size = len(raw) // len(cases)
ref = d.Reference(A.UC_CPU_ARM_CORTEX_A9)
bad = 0
by = {}
for i, c in enumerate(cases):
    mine = d.unpack_result(raw[i * size:(i + 1) * size])
    exp = ref.run(c)
    if mine["ext"] != exp["ext"] or mine["fpscr"] != exp["fpscr"]:
        bad += 1
        by[c["kind"]] = by.get(c["kind"], 0) + 1
        if bad <= 5:
            print("MISMATCH", c["kind"], "fpscr in %08x mine %08x ref %08x" % (c["fpscr"], mine["fpscr"], exp["fpscr"]))
            print("  s/d regs in:", " ".join("%08x" % x for x in c["ext"][:6]))
            print("  mine:", " ".join("%08x" % x for x in mine["ext"][:2]), " ref:", " ".join("%08x" % x for x in exp["ext"][:2]))
print("%d cases, %d mismatches %s" % (len(cases), bad, by))
