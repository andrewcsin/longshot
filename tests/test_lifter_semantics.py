"""The new lifter's instruction semantics against Unicorn, instruction by instruction: random words over every integer,
memory, system, floating-point and Advanced SIMD encoding group, each lifted as a function of its own (`longshot-builder
dev words`), compiled with clang and run from random register, flag, SIMD and FP register, FPCR and memory states (floats
rich in NaNs, infinities, zeros and subnormals; FPCR with FZ and DN at random; a register offset's index with the bits
its extend drops or sign-extends at random); Unicorn (its "max" CPU: LSE, FlagM, CRC32, FP16, RDM, the dot product,
AES, SHA) runs the same word from the same state; every general register, SP, the flags, TPIDR_EL0, the 32 V registers,
FPSR.QC and the memory page must come out the same, and every 4 KB page of it the word changed must be marked written
for the GPU (the runtime's a64_dirty), unless it wrote through SP. Game-free: every word is generated.

The float operations have a fast path (the host's IEEE operation) and a slow one (the exact semantics, out of line:
builder/crates/sem/src/fpfast.rs). The functions count how often each ran (`words --count-checks`), and the check fails
unless both did: the NaN-rich and subnormal-rich lanes, with FZ at random, send many runs down the slow path.

    python -I tests/test_lifter_semantics.py --cargo <cargo> --cxx <clang++> [--words N] [--trials N] [--seed N]

Not compared, because there the lifter follows the host model rather than the architecture (or Unicorn models what the
Switch does not): pointer authentication and its hints (the identity here: PAC*, AUT*, XPAC*, LDRAA, LDRAB, HINT), the
exclusive monitor (the host runtime's: LDXR, LDAXR, STXR, STLXR, LDXP, LDAXP, STXP, STLXP, CLREX), MRS and MSR of every
system register but NZCV and TPIDR_EL0 (FPCR and FPSR, the counters, the cache and ZVA identification), literal loads
(they read near the code address, which only Unicorn maps), and SYS of XZR (address 0, which neither maps). A word the
lifter does not lift (undefined here, or not covered: it traps there) is not listed by `words` and so not run. The
page marks are checked to cover the pages written; a mark of a page left unchanged (a compare and swap that failed, a
store of the bytes already there) is not an error.

Floating point follows the host model of builder/crates/sem/src/fp.rs, which differs from the architecture on purpose,
so these are not compared: FPCR.RMode other than round to nearest (FPCR is drawn with RMode 0; FRINTX and FRINTI round
to nearest), FPSR's cumulative exception flags (IOC, DZC, OFC, UFC, IXC, IDC: not raised; QC is compared), FPCR.AHP and
FZ16 (drawn clear), and the FP16 forms the lifter does not cover (fused, estimates, fixed point: it traps there, and
`words` leaves them out); FEAT_FP16's other arithmetic is compared. One difference can show and is not drawn on
purpose: under FZ, a result tiny before rounding that rounds to the smallest normal stays that normal (the architecture
flushes it to zero); the check lets that lane differ (min_normal_kept), and nothing else.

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
VREG_AT = 272
TPIDR_AT = 784
FPCR_AT = 800
FPSR_AT = 808
FPSR_QC = 1 << 27
FPCR_FZ, FPCR_DN = 1 << 24, 1 << 25
DIRTY_FIRST, DIRTY_PAGES = PAGE >> 12, PAGE_SIZE >> 12   # (the window's entries in the runtime's a64_dirty)

# (mask, value) of the encoding groups the words are drawn from: as tests of the decoder (builder/crates/a64/tests)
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
    (0xFFDFFFE0, 0xD51B4200),   # MRS and MSR of NZCV (Rt at random)
    (0xFFDFFFE0, 0xD51BD040),   # MRS and MSR of TPIDR_EL0
    (0xFFFFFFE0, 0xD50B7420),   # DC ZVA
    (0x1E000000, 0x0E000000),   # floating point and Advanced SIMD (x111)
    (0x5F200000, 0x1E200000),   # scalar FP
    (0x5F000000, 0x1F000000),   # FP 3 sources
    (0x5F200000, 0x1E000000),   # FP and fixed-point conversions
    (0x9F200400, 0x0E200400),   # vector three same
    (0x9F200C00, 0x0E200000),   # vector three different
    (0x9F3E0C00, 0x0E200800),   # vector two-register miscellaneous
    (0x9F3E0C00, 0x0E300800),   # across lanes
    (0x9F200400, 0x0E000400),   # copy, three same extra
    (0xBF208000, 0x0E000000),   # table, permute, extract
    (0x9F800400, 0x0F000400),   # shift by immediate, modified immediate
    (0x9F000400, 0x0F000000),   # by element
    (0xDF000000, 0x5E000000),   # scalar Advanced SIMD, crypto
    (0xDF000400, 0x5F000000),   # scalar shift, by element
    (0xBF800000, 0x0C000000),   # structure loads and stores, multiple
    (0xBF800000, 0x0C800000),   # the same, post-index
    (0xBF800000, 0x0D000000),   # structure loads and stores, single
    (0xBF800000, 0x0D800000),   # the same, post-index
    (0x3F000000, 0x3D000000),   # loads and stores of SIMD and FP registers, unsigned offset
    (0x3F000000, 0x3C000000),   # the same, other addressing
    (0x3E000000, 0x2C000000),   # pairs of SIMD and FP registers
]
# (forms whose behaviour is the host model's, not the architecture's: see the docstring)
LEFT_OUT = ("pac", "aut", "xpac", "ldraa", "ldrab", "hint", "ldxr", "ldaxr", "stxr", "stlxr", "ldxp", "ldaxp", "stxp",
            "stlxp", "clrex")
# (the system registers compared: the rest are the host model's)
SYSREGS_COMPARED = ("NZCV", "TPIDR_EL0")


def left_out(mnemonic, text):
    """Whether the form's behaviour is the host model's (the docstring's list), so that it is not compared"""
    if mnemonic in ("mrs", "msr"):
        return not any(r in text.replace(",", " ").split() for r in SYSREGS_COMPARED)
    if mnemonic == "sys" and text.endswith("xzr"):
        return True   # (a cache operation on XZR: address 0, which neither side maps)
    return mnemonic.startswith(LEFT_OUT)


def index_value(rng, text):
    """A register offset's index: small, so that the access stays in the page, with what the extend drops or
    sign-extends set at random (the upper 32 bits of a W index; a negative index of either width)"""
    small = rng.randrange(0, 0x40)
    negative = rng.random() < 0.5
    if "uxtw" in text:
        return rng.getrandbits(32) << 32 | small
    if "sxtw" in text:
        low = -small & 0xFFFFFFFF if negative else small
        return rng.getrandbits(32) << 32 | low
    return -small & (1 << 64) - 1 if negative else small
SPECIAL = [0, 1, 0xFFFFFFFFFFFFFFFF, 0x8000000000000000, 0x7FFFFFFFFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0xFFFFFFFF]


def min_normal_kept(ours, theirs):
    """Whether two V registers differ only where ours holds the smallest normal and the architecture's a zero of the
    same sign, in lanes of single or double precision: the docstring's one difference under FZ (a result tiny before
    rounding that rounds to the smallest normal)"""
    for bits, min_normal in ((64, 1 << 52), (32, 1 << 23)):
        mask, sign = (1 << bits) - 1, 1 << (bits - 1)
        ok = True
        for i in range(128 // bits):
            a, b = ours >> (bits * i) & mask, theirs >> (bits * i) & mask
            if a != b and not (a & ~sign == min_normal and b == a & sign):
                ok = False
                break
        if ok:
            return True
    return False


def fp_lane(rng, bits):
    """a float of `bits` bits worth testing: the special values, subnormals, the edges, small numbers, anything"""
    frac = {16: 10, 32: 23, 64: 52}[bits]
    exp_bits = bits - 1 - frac
    sign = rng.getrandbits(1) << (bits - 1)
    exp_all = ((1 << exp_bits) - 1) << frac
    bias = (1 << (exp_bits - 1)) - 1
    r = rng.random()
    if r < 0.08:
        return sign                                           # zero
    if r < 0.14:
        return sign | exp_all                                 # infinity
    if r < 0.20:
        return sign | exp_all | 1 << (frac - 1) | rng.getrandbits(frac - 1)      # quiet NaN
    if r < 0.25:
        return sign | exp_all | (rng.getrandbits(frac - 1) or 1)                  # signalling NaN
    if r < 0.33:
        return sign | rng.getrandbits(frac)                   # subnormal (or zero)
    if r < 0.37:
        return sign | rng.choice([1 << frac, exp_all - (1 << frac) | ((1 << frac) - 1), ((1 << frac) - 1)])
    if r < 0.55:
        e = bias + rng.randrange(-4, 34)                      # small numbers, integers among them
        return sign | e << frac | (rng.getrandbits(frac) & ~((1 << max(0, frac - rng.randrange(0, 12))) - 1))
    if r < 0.75:
        return sign | rng.randrange(1, (1 << exp_bits) - 1) << frac | rng.getrandbits(frac)
    return rng.getrandbits(bits)


def vreg_value(rng):
    """a SIMD and FP register's 128 bits: lanes of one float format, or integers"""
    r = rng.random()
    if r < 0.25:
        return rng.getrandbits(128)
    if r < 0.35:
        return sum(reg_value(rng) % (1 << 64) << 64 * k for k in range(2))
    bits = rng.choice([32, 32, 64, 16])
    return sum(fp_lane(rng, bits) << (bits * k) for k in range(128 // bits))


def fpcr_value(rng):
    """FPCR: round to nearest (the lifter's model), FZ and DN at random"""
    return rng.choice([0, 0, FPCR_FZ, FPCR_DN, FPCR_FZ | FPCR_DN])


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


def changed_pages(before, after):
    """The 4 KB pages (their indices) where two images of the window differ"""
    if before == after:
        return set()
    return {k for k in range(len(before) >> 12) if before[k << 12:(k + 1) << 12] != after[k << 12:(k + 1) << 12]}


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
    lifter = os.path.join(ROOT, "builder")
    subprocess.run([a.cargo, "build", "--locked", "--release", "-q", "-p", "longshot-builder"], cwd=lifter, check=True)
    exe = os.path.join(os.environ.get("CARGO_TARGET_DIR", os.path.join(lifter, "target")), "release", "longshot-builder")
    words_in, ll, listing = (os.path.join(tmp, n) for n in ("words.txt", "words.ll", "list.txt"))
    with open(words_in, "w") as f:
        f.write("".join("%08x\n" % w for w in word_list))
    subprocess.run([exe, "dev", "words", "--in", words_in, "--pc", "%x" % CODE, "--out", ll, "--list", listing,
                    "--count-checks"], check=True)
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
    qregs = [getattr(A, "UC_ARM64_REG_Q%d" % n) for n in range(32)]

    failures = collections.defaultdict(list)
    compared = skipped = emulator_faults = 0
    checks = ctypes.c_uint64.in_dll(lib, "lifter_fast_checks")
    dirty = (ctypes.c_uint8 * (1 << 27)).in_dll(lib, "a64_dirty")
    slow_checks = ctypes.c_uint64.in_dll(lib, "lifter_slow_checks")
    # (fast paths run and slow paths taken, with FZ set and without)
    paths = {fz: collections.Counter() for fz in (False, True)}
    by_mnemonic = collections.defaultdict(collections.Counter)
    faulted = collections.Counter()
    for i, w, kind, rn, rm, size, text in rows:
        mnemonic = text.split(" ")[0]
        if kind == "lit" or left_out(mnemonic, text):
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
                    x[rm] = index_value(rng, text)   # (rm: a register offset's index)
            nzcv = rng.getrandbits(4)
            tpidr = rng.getrandbits(64)
            v = [vreg_value(rng) for _ in range(32)]
            fpcr = fpcr_value(rng)
            page = bytes(rng.getrandbits(8) for _ in range(256)) * (PAGE_SIZE // 256)

            ctx = (ctypes.c_uint8 * CTX_SIZE)()
            struct.pack_into("<31Q", ctx, 0, *x)
            struct.pack_into("<Q", ctx, 31 * 8, sp)
            struct.pack_into("<4B", ctx, NZCV_AT, nzcv >> 3 & 1, nzcv >> 2 & 1, nzcv >> 1 & 1, nzcv & 1)
            struct.pack_into("<Q", ctx, TPIDR_AT, tpidr)
            for n in range(32):
                struct.pack_into("<QQ", ctx, VREG_AT + 16 * n, v[n] & (1 << 64) - 1, v[n] >> 64)
            struct.pack_into("<QQ", ctx, FPCR_AT, fpcr, 0)
            lib.window_write(ctypes.c_uint64(PAGE), page, ctypes.c_uint64(PAGE_SIZE))
            ctypes.c_int.in_dll(lib, "trapped").value = 0
            ctypes.memset(ctypes.addressof(dirty) + DIRTY_FIRST, 0, DIRTY_PAGES)
            checks.value = slow_checks.value = 0
            fn(ctypes.addressof(ctx))
            tally = paths[bool(fpcr & FPCR_FZ)]
            tally["runs"] += checks.value
            tally["slow"] += slow_checks.value
            by_mnemonic[mnemonic]["runs"] += checks.value
            by_mnemonic[mnemonic]["slow"] += slow_checks.value
            ours_x = list(struct.unpack_from("<31Q", ctx, 0))
            ours_sp = struct.unpack_from("<Q", ctx, 31 * 8)[0]
            f = struct.unpack_from("<4B", ctx, NZCV_AT)
            ours_nzcv = (f[0] & 1) << 3 | (f[1] & 1) << 2 | (f[2] & 1) << 1 | (f[3] & 1)
            ours_v = [lo | hi << 64 for lo, hi in (struct.unpack_from("<QQ", ctx, VREG_AT + 16 * n) for n in range(32))]
            ours_qc = struct.unpack_from("<Q", ctx, FPSR_AT)[0] & FPSR_QC
            ours_tpidr = struct.unpack_from("<Q", ctx, TPIDR_AT)[0]
            marked = bytes(dirty[DIRTY_FIRST:DIRTY_FIRST + DIRTY_PAGES])
            ours_page = ctypes.create_string_buffer(PAGE_SIZE)
            lib.window_read(ctypes.c_uint64(PAGE), ours_page, ctypes.c_uint64(PAGE_SIZE))

            for n in range(31):
                uc.reg_write(xregs[n], x[n])
            uc.reg_write(A.UC_ARM64_REG_SP, sp)
            uc.reg_write(A.UC_ARM64_REG_NZCV, nzcv << 28)
            uc.reg_write(A.UC_ARM64_REG_TPIDR_EL0, tpidr)
            for n in range(32):
                uc.reg_write(qregs[n], v[n])
            uc.reg_write(A.UC_ARM64_REG_FPCR, fpcr)
            uc.reg_write(A.UC_ARM64_REG_FPSR, 0)
            uc.mem_write(PAGE, page)
            try:
                uc.emu_start(CODE + 4 * i, CODE + 4 * i + 4, count=1)
            except UcError:
                emulator_faults += 1
                faulted[mnemonic] += 1
                continue
            their_x = [uc.reg_read(r) for r in xregs]
            their_sp = uc.reg_read(A.UC_ARM64_REG_SP)
            their_nzcv = uc.reg_read(A.UC_ARM64_REG_NZCV) >> 28 & 15
            their_page = bytes(uc.mem_read(PAGE, PAGE_SIZE))
            their_v = [uc.reg_read(r) for r in qregs]
            their_qc = uc.reg_read(A.UC_ARM64_REG_FPSR) & FPSR_QC
            their_tpidr = uc.reg_read(A.UC_ARM64_REG_TPIDR_EL0)
            their_page = signed_minmax(mnemonic, w, size or 0, x, sp, rn, page) or their_page
            compared += 1
            diffs = ["x%d %#x, Unicorn %#x" % (n, ours_x[n], their_x[n]) for n in range(31) if ours_x[n] != their_x[n]]
            if ours_sp != their_sp:
                diffs.append("sp %#x, Unicorn %#x" % (ours_sp, their_sp))
            diffs += ["v%d %#034x, Unicorn %#034x" % (n, ours_v[n], their_v[n]) for n in range(32)
                      if ours_v[n] != their_v[n] and not (fpcr & FPCR_FZ and min_normal_kept(ours_v[n], their_v[n]))]
            if ours_qc != their_qc:
                diffs.append("FPSR.QC %d, Unicorn %d" % (ours_qc != 0, their_qc != 0))
            if ours_tpidr != their_tpidr:
                diffs.append("tpidr_el0 %#x, Unicorn %#x" % (ours_tpidr, their_tpidr))
            if ours_nzcv != their_nzcv:
                diffs.append("nzcv %s, Unicorn %s" % (format(ours_nzcv, "04b"), format(their_nzcv, "04b")))
            if ours_page.raw != their_page:
                at = next(k for k in range(PAGE_SIZE) if ours_page.raw[k] != their_page[k])
                diffs.append("memory differs from %#x" % (PAGE + at))
            elif rn != 31:
                # (a store marks the pages it writes, for the GPU: unless through SP, whose stack the GPU never reads)
                unmarked = sorted(changed_pages(page, ours_page.raw) - {k for k in range(DIRTY_PAGES) if marked[k]})
                if unmarked:
                    diffs.append("page %#x written, not marked" % (PAGE + (unmarked[0] << 12)))
            if diffs:
                failures[mnemonic].append("%08x %s (fpcr %#x): %s" % (w, text, fpcr, "; ".join(diffs[:4])))
                break
    print("test_lifter_semantics: %d runs compared over %d words, %d words left out, %d emulator faults" % (
        compared, len(rows) - skipped, skipped, emulator_faults))
    if faulted:
        print("test_lifter_semantics: Unicorn faulted on %s" % ", ".join("%s %d" % kv for kv in faulted.most_common(12)))
    for fz in (False, True):
        t = paths[fz]
        print("test_lifter_semantics: FZ %s: %d float fast paths ran, %d took the slow path (%.1f%%)" % (
            "set" if fz else "clear", t["runs"], t["slow"], 100.0 * t["slow"] / max(1, t["runs"])))
    one_path = sorted(m for m, t in by_mnemonic.items() if t["runs"] and t["slow"] in (0, t["runs"]))
    print("test_lifter_semantics: %d mnemonics ran fast paths, %d of them only one of the two%s" % (
        sum(1 for t in by_mnemonic.values() if t["runs"]), len(one_path),
        (": " + ", ".join(one_path[:20])) if one_path else ""))
    if failures:
        total = sum(len(v) for v in failures.values())
        print("test_lifter_semantics: %d words differ from Unicorn, by mnemonic:" % total)
        for m, cases in sorted(failures.items(), key=lambda kv: -len(kv[1])):
            print("  %s: %d" % (m, len(cases)))
            for c in cases[:3]:
                print("    " + c)
        return 1
    for fz in (False, True):
        t = paths[fz]
        if t["slow"] == 0 or t["slow"] == t["runs"]:
            print("test_lifter_semantics: with FZ %s, %d of %d fast paths took the slow path: both must run" % (
                "set" if fz else "clear", t["slow"], t["runs"]))
            return 1
    print("test_lifter_semantics: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
