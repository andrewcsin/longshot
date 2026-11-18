"""(longshot) The instruction check without the game: a64-kit's tests/insn_test.py over encodings drawn from the instruction
set, not from the game's code (milestone C0 of the wiki's CPU rework plan).

nx2/test_insn.py runs every instruction form the game uses in Unicorn and as lifted C and compares them, but it samples the
game's own code, so it is skipped everywhere (it needs the game's modules). This draws its encodings instead: seeded random
words in the data-processing, load/store and SIMD/FP encoding classes, kept when the lifter's classify takes them as plain
ops and Capstone decodes them, grouped by form (mnemonic and vector arrangement) as insn_test.sample groups the game's, up to
--per of each. Everything after that is insn_test's own run (Unicorn's AArch64 "max" CPU, nx2/test_insn.py's memory-operand
fix and identity forms) with Longshot's instruction forms installed (nx2/insn.py).

A form the game never uses may fail on main: such forms are listed in tests/insn_free_known.txt, one a line. The check fails
on a form that fails and is not listed (a new translation bug, or one the draw found), and names the listed forms that now
pass, to take off the list. Nothing here comes from the game: the words are random, the forms are the instruction set's.

    python -I -B tests/test_insn_free.py [--per 2] [--states 6] [--seed 1] [--tries 400000] [--write-known]
"""
import contextlib
import io
import os
import random
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
sys.path.insert(0, os.path.join(ROOT, "third_party", "a64-kit", "tests"))
RUN_ALL_MODULES = ["unicorn", "capstone"]
KNOWN = os.path.join(ROOT, "tests", "insn_free_known.txt")
# (op0, bits 28:25, of the classes drawn: loads and stores x1x0, data processing on an immediate 100x, on registers x101,
# SIMD and floating point x111)
CLASSES = [0b0100, 0b0110, 0b1100, 0b1110, 0b1000, 0b1001, 0b0101, 0b1101, 0b0111, 0b1111]
SKIP = ("msr", "mrs", "sys", "dc", "ic", "hint", "yield", "wfe", "wfi", "sev", "sevl", "udf", "brk", "hlt", "prfm",
        "prfum", "clrex", "dmb", "dsb", "isb", "nop")


def opt(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default


def draw(per, rng, tries):
    import a64_lift
    import capstone
    import insn
    import insn_test
    md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
    md.detail = True
    groups = {}
    for _ in range(tries):
        w = (rng.getrandbits(32) & ~(0xF << 25)) | (rng.choice(CLASSES) << 25)
        if a64_lift.classify(w, insn_test.CODE)[0] != "op" or insn.is_identity_model(w):
            continue
        ins = next(md.disasm(struct.pack("<I", w), insn_test.CODE), None)
        if ins is None or ins.mnemonic in SKIP:
            continue
        arr = tuple(sorted(set(op.vas for op in ins.operands if getattr(op, "vas", 0))))
        ws = groups.setdefault((ins.mnemonic, arr), [])
        if len(ws) < per:
            ws.append(w)
    return [(k, w) for k in sorted(groups) for w in groups[k]]


def main():
    per, states, seed, tries = opt("--per", 2), opt("--states", 6), opt("--seed", 1), opt("--tries", 400000)
    write_known = "--write-known" in sys.argv   # (read now: sys.argv becomes insn_test's below)
    import test_insn   # (nx2/test_insn.py: Unicorn's "max" CPU, the memory-operand fix; its module level sets the kit's paths
    #                    and installs nx2/insn.py)
    import insn_test
    import toolchain
    insn_test.unicorn = test_insn._Unicorn
    insn_test.mem_regs = test_insn.mem_regs
    base_target = toolchain.native_target
    toolchain.native_target = lambda *a, **k: base_target(*a, **k) + ["-mcx16"]
    picked = draw(per, random.Random(seed), tries)
    insn_test.sample = lambda image_dir, modules, per_, rng: picked
    sys.argv = [sys.argv[0], "(drawn, no image)", "--per", str(per), "--states", str(states), "--seed", str(seed), "--list"]
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        insn_test.main()
    text = out.getvalue()
    failing = set(m.group(1).strip() for m in re.finditer(r"^\s*FAIL (\S+(?: \([^)]*\))?)\s", text, re.M))
    summary = next((l for l in text.splitlines() if " cases, " in l), "")
    if write_known:
        with open(KNOWN, "w", encoding="utf-8", newline="\n") as f:
            f.write("# Instruction forms that fail tests/test_insn_free.py on main (drawn, not the game's): one a line.\n"
                    "# Most are forms the translator leaves unhandled (halted 7), which the game does not use. The signed\n"
                    "# LSE min/max forms (ldsmax*, ldsmin*, stsmax*, stsmin*) are Unicorn's: version 2.1.4 compares them\n"
                    "# unsigned (memory -1, register 1: its LDSMAX writes -1), where nx2/insn.py's C is right.\n")
            f.writelines(k + "\n" for k in sorted(failing))
        print("wrote %d forms to %s; %s" % (len(failing), KNOWN, summary))
        return 0
    known = set()
    if os.path.exists(KNOWN):
        known = set(l.strip() for l in open(KNOWN, encoding="utf-8") if l.strip() and not l.startswith("#"))
    new, fixed = sorted(failing - known), sorted(known - failing)
    print("instruction check without the game: %s; %d forms fail, %d of them listed as known" % (
        summary, len(failing), len(failing & known)))
    for k in fixed:
        print("  now passes (take it off tests/insn_free_known.txt): " + k)
    if new:
        for line in text.splitlines():
            if any(line.strip().startswith("FAIL " + k) for k in new):
                print("  NEW " + line.strip())
        print("instruction check without the game: FAIL (%d new failing forms)" % len(new))
        return 1
    print("instruction check without the game: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
