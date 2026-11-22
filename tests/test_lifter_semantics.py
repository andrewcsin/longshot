"""The new lifter's instruction semantics against Unicorn, instruction by instruction: random words over every integer,
memory and system encoding group, each lifted as a function of its own (`longshot-lift words`), compiled with clang
and run from random register, flag and memory states; Unicorn (its "max" CPU: LSE, FlagM, CRC32) runs the same word
from the same state; every general register, SP, the flags and the memory page must come out the same. Game-free:
every word is generated.

    python -I tests/test_lifter_semantics.py --cargo <cargo> --cxx <clang++> [--words N] [--trials N] [--seed N]

Not compared, because there the lifter follows the old lifter's host model rather than the architecture (or Unicorn
models what the Switch does not): pointer authentication (the identity here), the exclusive monitor (the host
runtime's), the system registers other than NZCV and TPIDR_EL0, and literal loads (they read near the code address,
which only Unicorn maps).

Unicorn 2.1 compares the byte, halfword and word forms of LDSMAX and LDSMIN unsigned (its QEMU base gives the
operation no sign: LDSMAXH of 0xffff and 1 stores 0xffff). For those the memory they leave is the Arm ARM's, worked
out here (signed_minmax), not Unicorn's.
"""
import argparse
import collections
import ctypes
import os
import random
import struct
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cargo", "{cargo}", "--cxx", "{cxx}"]
RUN_ALL_MODULES = ["unicorn"]
RUN_ALL_SKIP = {"windows": "maps a page at a fixed host address (POSIX mmap): checked on Linux"}

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CODE = 0x80000000          # (the words' addresses: f_<CODE + 4 i>)
PAGE = 0x20000000          # (the memory the accesses use, mapped in both)
PAGE_SIZE = 0x40000
BASE_AT = PAGE + 0x10000   # (where a base register points: offsets reach -0x1000 .. +0x10000 from it)
CTX_SIZE = 864
NZCV_AT = 264
TPIDR_AT = 784

# (mask, value) of the encoding groups the words are drawn from: as tests of the decoder (lifter/crates/a64/tests),
# without the SIMD and floating-point ones
GROUPS = [
    (0x1E000000, 0x10000000),   # data processing, immediate
    (0x0E000000, 0x0A000000),   # data processing, register
    (0x0A000000 | 1 << 26, 0x08000000),   # loads and stores of general registers
    (0x3F000000, 0x08000000),   # exclusive, ordered, compare and swap
    (0x3F200C00 | 1 << 26, 0x38200000),   # atomics
    (0x3F200C00 | 1 << 26, 0x38200800),   # register offset
    (0x3B000000 | 1 << 26, 0x39000000),   # unsigned offset
    (0x3A000000 | 1 << 26, 0x28000000),   # pairs
    (0x7FE00000, 0x5AC00000),   # data processing, 1 source
    (0x5FE00000, 0x1AC00000),   # data processing, 2 sources
    (0x1FE00000, 0x1A000000),   # carry, RMIF, SETF
    (0x1FE00000, 0x1A400000),   # conditional compare
    (0x1FE00000, 0x1A800000),   # conditional select
    (0x1F000000, 0x1B000000),   # 3 sources
    (0xFFFFF01F, 0xD503301F),   # barriers, CLREX
]
# (forms whose behaviour is the host model's, not the architecture's: see the docstring)
LEFT_OUT = ("pac", "aut", "xpac", "ldraa", "ldrab", "hint", "ldxr", "ldaxr", "stxr", "stlxr", "ldxp", "ldaxp", "stxp",
            "stlxp", "clrex", "mrs", "msr", "sys")
SPECIAL = [0, 1, 0xFFFFFFFFFFFFFFFF, 0x8000000000000000, 0x7FFFFFFFFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0xFFFFFFFF]


def words(rng, per_group):
    out = []
    for mask, value in GROUPS:
        for _ in range(per_group):
            out.append((rng.getrandbits(32) & ~mask & 0xFFFFFFFF) | value)
    return out


def reg_value(rng):
    r = rng.random()
    if r < 0.15:
        return rng.choice(SPECIAL)
    if r < 0.4:
        return rng.getrandbits(8)
    if r < 0.55:
        return rng.getrandbits(32)
    return rng.getrandbits(64)


def signed_minmax(mnemonic, word, size, x, sp, rn, page):
    """The page as the Arm ARM leaves it after LDSMAX* / LDSMIN* of `size` bytes (below 8): where Unicorn is wrong.
    None for any other instruction"""
    if not mnemonic.startswith(("ldsmax", "ldsmin")) or size >= 8:
        return None
    at = (sp if rn == 31 else x[rn]) - PAGE
    bits = 8 * size

    def signed(v):
        v &= (1 << bits) - 1
        return v - (1 << bits) if v >> (bits - 1) else v
    rs = (word >> 16) & 31
    old = signed(int.from_bytes(page[at:at + size], "little"))
    operand = signed(0 if rs == 31 else x[rs])
    new = max(old, operand) if mnemonic.startswith("ldsmax") else min(old, operand)
    return page[:at] + (new & ((1 << bits) - 1)).to_bytes(size, "little") + page[at + size:]


def build(a, tmp, word_list):
    lifter = os.path.join(ROOT, "lifter")
    subprocess.run([a.cargo, "build", "--locked", "--release", "-q", "-p", "longshot-lift"], cwd=lifter, check=True)
    exe = os.path.join(os.environ.get("CARGO_TARGET_DIR", os.path.join(lifter, "target")), "release", "longshot-lift")
    words_in, ll, listing = (os.path.join(tmp, n) for n in ("words.txt", "words.ll", "list.txt"))
    with open(words_in, "w") as f:
        f.write("".join("%08x\n" % w for w in word_list))
    subprocess.run([exe, "words", "--in", words_in, "--pc", "%x" % CODE, "--out", ll, "--list", listing], check=True)
    so = os.path.join(tmp, "words.so")
    rt = os.path.join(ROOT, "tests", "lifter_semantics_rt.c")
    subprocess.run([a.cxx, "-shared", "-fPIC", "-O1", "-mcx16", "-Wno-override-module", "-x", "ir", ll, "-x", "c", rt,
                    "-o", so], check=True)
    rows = []
    with open(listing) as f:
        for line in f:
            i, w, kind, rn, rm, size, text = line.rstrip("\n").split(" ", 6)
            rows.append((int(i), int(w, 16), kind, None if rn == "-" else int(rn), None if rm == "-" else int(rm),
                         None if size == "-" else int(size), text))
    return ctypes.CDLL(so), rows


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--cargo", required=True)
    ap.add_argument("--cxx", required=True)
    ap.add_argument("--words", type=int, default=3000, help="random words per encoding group (3000)")
    ap.add_argument("--trials", type=int, default=3, help="random states per word (3)")
    ap.add_argument("--seed", type=int, default=20261122)
    a = ap.parse_args()
    if "clang" not in os.path.basename(a.cxx):
        print("test_lifter_semantics: skipped, %s is no clang (the lifted code is LLVM IR)" % a.cxx)
        return 0
    from unicorn import Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM
    from unicorn import arm64_const as A

    rng = random.Random(a.seed)
    tmp = tempfile.mkdtemp(prefix="longshot-lifter-sem-")
    lib, rows = build(a, tmp, words(rng, a.words))
    if lib.map_window(ctypes.c_uint64(PAGE), ctypes.c_uint64(PAGE_SIZE)) != 0:
        print("test_lifter_semantics: could not map the window page at the host base")
        return 1
    uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
    uc.ctl_set_cpu_model(A.UC_CPU_ARM64_MAX)
    code_end = CODE + 4 * (max(r[0] for r in rows) + 1)
    uc.mem_map(CODE, (code_end - CODE + 0xFFF) & ~0xFFF)
    uc.mem_map(PAGE, PAGE_SIZE)
    for i, w, *_ in rows:
        uc.mem_write(CODE + 4 * i, struct.pack("<I", w))
    xregs = [getattr(A, "UC_ARM64_REG_X%d" % n) for n in range(31)]

    failures = collections.defaultdict(list)
    compared = skipped = emulator_faults = 0
    for i, w, kind, rn, rm, size, text in rows:
        mnemonic = text.split(" ")[0]
        if kind == "lit" or mnemonic.startswith(LEFT_OUT):
            skipped += 1
            continue
        fn = getattr(lib, "f_%08x" % (CODE + 4 * i))
        fn.argtypes = [ctypes.c_void_p]
        for _ in range(a.trials):
            x = [reg_value(rng) for _ in range(31)]
            sp = BASE_AT + 16 * rng.randrange(0, 0x100)
            if kind == "mem":
                if rm is not None and rm == rn:
                    continue
                base = BASE_AT + 16 * rng.randrange(0, 0x100)
                if rn == 31:
                    sp = base
                else:
                    x[rn] = base
                if rm is not None and rm != 31:
                    x[rm] = rng.randrange(0, 0x40)
            nzcv = rng.getrandbits(4)
            tpidr = rng.getrandbits(64)
            page = bytes(rng.getrandbits(8) for _ in range(256)) * (PAGE_SIZE // 256)

            ctx = (ctypes.c_uint8 * CTX_SIZE)()
            struct.pack_into("<31Q", ctx, 0, *x)
            struct.pack_into("<Q", ctx, 31 * 8, sp)
            struct.pack_into("<4B", ctx, NZCV_AT, nzcv >> 3 & 1, nzcv >> 2 & 1, nzcv >> 1 & 1, nzcv & 1)
            struct.pack_into("<Q", ctx, TPIDR_AT, tpidr)
            lib.window_write(ctypes.c_uint64(PAGE), page, ctypes.c_uint64(PAGE_SIZE))
            ctypes.c_int.in_dll(lib, "trapped").value = 0
            fn(ctypes.addressof(ctx))
            ours_x = list(struct.unpack_from("<31Q", ctx, 0))
            ours_sp = struct.unpack_from("<Q", ctx, 31 * 8)[0]
            f = struct.unpack_from("<4B", ctx, NZCV_AT)
            ours_nzcv = (f[0] & 1) << 3 | (f[1] & 1) << 2 | (f[2] & 1) << 1 | (f[3] & 1)
            ours_page = ctypes.create_string_buffer(PAGE_SIZE)
            lib.window_read(ctypes.c_uint64(PAGE), ours_page, ctypes.c_uint64(PAGE_SIZE))

            for n in range(31):
                uc.reg_write(xregs[n], x[n])
            uc.reg_write(A.UC_ARM64_REG_SP, sp)
            uc.reg_write(A.UC_ARM64_REG_NZCV, nzcv << 28)
            uc.reg_write(A.UC_ARM64_REG_TPIDR_EL0, tpidr)
            uc.mem_write(PAGE, page)
            try:
                uc.emu_start(CODE + 4 * i, CODE + 4 * i + 4, count=1)
            except UcError:
                emulator_faults += 1
                continue
            their_x = [uc.reg_read(r) for r in xregs]
            their_sp = uc.reg_read(A.UC_ARM64_REG_SP)
            their_nzcv = uc.reg_read(A.UC_ARM64_REG_NZCV) >> 28 & 15
            their_page = bytes(uc.mem_read(PAGE, PAGE_SIZE))
            their_page = signed_minmax(mnemonic, w, size or 0, x, sp, rn, page) or their_page
            compared += 1
            diffs = ["x%d %#x, Unicorn %#x" % (n, ours_x[n], their_x[n]) for n in range(31) if ours_x[n] != their_x[n]]
            if ours_sp != their_sp:
                diffs.append("sp %#x, Unicorn %#x" % (ours_sp, their_sp))
            if ours_nzcv != their_nzcv:
                diffs.append("nzcv %s, Unicorn %s" % (format(ours_nzcv, "04b"), format(their_nzcv, "04b")))
            if ours_page.raw != their_page:
                at = next(k for k in range(PAGE_SIZE) if ours_page.raw[k] != their_page[k])
                diffs.append("memory differs from %#x" % (PAGE + at))
            if diffs:
                failures[mnemonic].append("%08x %s: %s" % (w, text, "; ".join(diffs[:4])))
                break
    print("test_lifter_semantics: %d runs compared over %d words, %d words left out, %d emulator faults" % (
        compared, len(rows) - skipped, skipped, emulator_faults))
    if failures:
        total = sum(len(v) for v in failures.values())
        print("test_lifter_semantics: %d words differ from Unicorn, by mnemonic:" % total)
        for m, cases in sorted(failures.items(), key=lambda kv: -len(kv[1])):
            print("  %s: %d" % (m, len(cases)))
            for c in cases[:3]:
                print("    " + c)
        return 1
    print("test_lifter_semantics: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
