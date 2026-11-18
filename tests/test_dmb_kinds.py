"""(longshot) DMB by its kind (#1507): the store-only DMB orders stores as it asks, and no more.

suyu's translator writes recomp_barrier(), a sequentially consistent fence, for every DMB. nx2/insn.py writes the store-only
kinds (ISHST, OSHST, NSHST, ST) as A64_FENCE_ST(), whose definition nx2/rtgen.py adds to the generated a64.h; the load-only
kinds stay suyu's (both kinds lightened together crashed OoT at its start). This checks, game-free:
  - nx2/insn.py's emit, for every DMB option: store-only -> A64_FENCE_ST(), the load-only, full and reserved ones -> suyu's
    (None); DSB and ISB words are not taken;
  - with the C compiler (clang, x86-64, -O2), the macro exactly as nx2/rtgen.py defines it:
      * it is no fence instruction (no mfence, no locked op), while the full barrier's fence is one;
      * it does not let the compiler merge or drop guest stores across it: two stores to one address around
        A64_FENCE_ST() stay two stores (with nothing between, the compiler keeps one: the check would see it).

    python -I -B tests/test_dmb_kinds.py [--cxx clang++]
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "third_party", "a64-kit", "lift"))
sys.path.insert(0, os.path.join(ROOT, "third_party", "a64-kit", "tools"))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
RUN_ALL_ARGS = ["--cxx", "{cxx}"]

DMB = 0xD50330BF
OPTIONS = {0b0001: None, 0b0010: "ST", 0b0011: None, 0b0101: None, 0b0110: "ST", 0b0111: None, 0b1001: None,
           0b1010: "ST", 0b1011: None, 0b1101: None, 0b1110: "ST", 0b1111: None, 0b0000: None, 0b0100: None,
           0b1000: None, 0b1100: None}


def fail(msg):
    raise SystemExit("dmb kinds: " + msg)


def check_emit():
    import insn
    for crm, kind in OPTIONS.items():
        got = insn.emit(DMB | crm << 8)
        want = None if kind is None else "A64_FENCE_%s();" % kind
        if got != want:
            fail("DMB with option %s: %r, not %r" % (format(crm, "04b"), got, want))
    for w in (0xD5033B9F, 0xD5033F9F, 0xD5033FDF):   # DSB ISH, DSB SY, ISB
        if insn.emit(w) is not None:
            fail("%08x (a DSB or ISB) was taken: %r" % (w, insn.emit(w)))
    print("ok   every DMB option: the store-only kinds to their fence, the load-only, full and reserved ones left to suyu")


def macros():
    import rtgen
    text = "\n".join(l for l in rtgen.POLL_DECL.split("\n") if l.startswith("#define A64_FENCE_"))
    if text.count("#define") != 1 or "A64_FENCE_ST()" not in text:
        fail("nx2/rtgen.py does not define A64_FENCE_ST alone")
    return text


C = r"""%s
void st_fenced(volatile int *unused, int *p) { *p = 1; A64_FENCE_ST(); *p = 2; }
void st_plain(int *p) { *p = 1; *p = 2; }
void full(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); }
void st_only(void) { A64_FENCE_ST(); }
"""


def bodies(asm):
    """{function: its instructions}, from clang's assembly"""
    out, cur = {}, None
    for line in asm.split("\n"):
        m = re.match(r"^([A-Za-z_]\w*):", line)
        if m:
            cur = m.group(1)
            out[cur] = []
        elif cur and line.startswith("\t") and not line.strip().startswith("."):
            out[cur].append(line.strip())
    return out


def check_compiled(cxx):
    with tempfile.TemporaryDirectory() as d:
        src = os.path.join(d, "fences.c")
        with open(src, "w") as f:
            f.write(C % macros())
        r = subprocess.run([cxx, "-x", "c", "-O2", "-S", "-o", "-", "--target=x86_64-pc-windows-gnu", src],
                           capture_output=True, text=True)
        if r.returncode:
            r = subprocess.run([cxx, "-x", "c", "-O2", "-S", "-o", "-", src], capture_output=True, text=True)
        if r.returncode:
            fail("the compiler failed:\n" + r.stderr[-2000:])
    fns = bodies(r.stdout)
    fence = re.compile(r"\b(mfence|lfence|sfence)\b|\block\b|\bxchg")
    stores = lambda fn: sum(1 for i in fns[fn] if re.match(r"mov\w*\s+\$?\d+, \(%", i) or re.match(r"mov\w*\s+.*,\s*\(%r", i))
    for fn in ("st_only", "st_fenced"):
        if any(fence.search(i) for i in fns.get(fn, [])):
            fail("%s has a fence instruction on x86-64: %s" % (fn, fns[fn]))
    if not any(fence.search(i) for i in fns.get("full", [])):
        fail("the full barrier's fence is no fence instruction here, so this check cannot see one: %s" % fns.get("full"))
    if stores("st_plain") != 1:
        fail("with nothing between them the compiler kept %d of the two stores (expected 1): the check cannot see a merge"
             % stores("st_plain"))
    if stores("st_fenced") != 2:
        fail("A64_FENCE_ST() let the compiler merge the stores around it (%d left): %s" % (stores("st_fenced"), fns["st_fenced"]))
    print("ok   compiled for x86-64: the store-only kind is no fence instruction and keeps both stores around it; the full "
          "barrier is one")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cxx", default="clang++")
    a = ap.parse_args()
    check_emit()
    check_compiled(a.cxx)
    print("dmb kinds: ok")


if __name__ == "__main__":
    main()
