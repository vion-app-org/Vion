#!/usr/bin/env python3
"""Runs one instruction sequence on the interpreter core and on Unicorn, and prints both.
    one.py --harness build/harness --thumb "bf08 1734" [--n 2] [--r 0=12345678 ...] [--cpsr 0x...]
"""
import argparse, struct, subprocess, tempfile, os, random
import difftest as d
from unicorn import arm_const as A

ap = argparse.ArgumentParser()
ap.add_argument("--harness", required=True)
ap.add_argument("--thumb", default="")
ap.add_argument("--arm", default="")
ap.add_argument("--n", type=int, default=0)
ap.add_argument("--seed", type=int, default=1)
ap.add_argument("--r", nargs="*", default=[])
ap.add_argument("--cpsr", type=lambda x: int(x, 0), default=None)
ap.add_argument("--cpu", default="a9")
args = ap.parse_args()
rng = random.Random(args.seed)
thumb = bool(args.thumb)
words = (args.thumb or args.arm).split()
code = b"".join(struct.pack("<H" if thumb else "<I", int(w, 16)) for w in words)
r, cpsr, ext = d.rnd_state(rng, thumb)
for kv in args.r:
    k, v = kv.split("=")
    r[int(k)] = int(v, 16)
if args.cpsr is not None:
    cpsr = args.cpsr | (0x20 if thumb else 0)
n = args.n or len(words)
c = {"code": code, "ninst": n, "thumb": int(thumb), "r": r, "cpsr": cpsr, "ext": ext, "fpscr": 0, "data": bytes(rng.getrandbits(8) for _ in range(d.DATA_SIZE))}
with tempfile.TemporaryDirectory() as tmp:
    cf, rf = os.path.join(tmp, "c"), os.path.join(tmp, "r")
    open(cf, "wb").write(d.pack_case(c))
    subprocess.run([args.harness, cf, rf], check=True)
    mine = d.unpack_result(open(rf, "rb").read())
ref = d.Reference({"a9": A.UC_CPU_ARM_CORTEX_A9, "a15": A.UC_CPU_ARM_CORTEX_A15}[args.cpu]).run(c)
print("init r:", " ".join("%08x" % x for x in r), "cpsr %08x" % cpsr)
for name, res in (("mine", mine), ("ref ", ref)):
    print(name, "status", res["status"], "r:", " ".join("%08x" % x for x in res["r"]), "cpsr %08x" % res["cpsr"])
