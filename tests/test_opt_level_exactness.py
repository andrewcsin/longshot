"""The hot pieces split at their labels, and -O1 with the light passes against -O2: the same lifted function computes the
same thing, game-free.

Two codegen changes are landing and neither may change what the game computes. This check is the proof that does not need
the game, and it reuses tests/test_split_giants.py's harness (its compiler finder, its lifter-shaped function, its
programs folder with nx2/rtgen.py's guest model, and its driver's random states) rather than writing a second one:

  1. The hot pieces' path. A giant lifter-shaped function (test_split_giants.gen_function, > split_giants.MIN_KB) is
     compiled twice through nx2/build.py's compile_one, as the build compiles code_hot*.c:
       - the reference: the whole function at the hot pieces' flags (the chunk flags with -O2, as build.py's hot_fl);
       - the one under test: the same function through split_giants.FLAG, so compile_one compiles split_giants' copy:
         the giants cut at top-level labels into static noinline pieces and a dispatcher under the function's own name.
     Both objects go into test_split_giants' DRIVER, which runs them from 300 random Ctx/memory states and compares every
     byte of the context, the whole guest window, the page marks, the calls out (with a hash of the context), the setjmp
     resumes and the interrupt polls. (That driver compares within one binary; a hot piece is only "the same" if it computes
     what the whole -O2 function computes, which is exactly that.)

  2. -O1 with build.LIGHT_FLAGS against -O2. The same lifter-shaped function is compiled into two programs, one object at
     -O1 + LIGHT_FLAGS (the ordinary chunks' level, without -O1's module passes) and one at -O2 (the hot pieces' level), each
     linked with the same driver, which runs one function from the same 300 states and prints an FNV-1a digest of the final
     context bytes, every guest-memory byte, the page marks, the event log, the polls, the setjmp resumes and the setjmp
     stack's depth. The two executables' lines must be equal, and the state count, polls and events are checked to be more
     than nothing, so a digest cannot be equal because nothing ran.

What this proves: for this made-up function, on this host and compiler, the split hot path and the lighter -O1 passes do not
change the computed registers, memory or events. What it does not prove: a real game function (only the emitter test in
tests/test_split_giants.py covers the real lifter's output), every instruction shape (the function here is the integer and
guest-memory shapes the lifter writes, no FP helpers), that nx2/build.py's hot flags carry the split flag on their own (the
flag-surface check covers that, in another test), and nothing about the game: a game run is still needed before a build
change ships.

A compiler that is missing or is not Clang fails the check (run_all.py skips it instead when it has no clang, or fails it
with --strict: RUN_ALL_ARGS below). A compiler that does not take LIGHT_FLAGS (-opt-disable is LLVM 22's) still gets the
-O1 against -O2 comparison, at plain -O1, and says so: the level change is what is checked.

    python -I -B tests/test_opt_level_exactness.py [--cc clang]
"""
import argparse
import importlib.util
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "nx2"))
import split_giants as SG  # noqa: E402

RUN_ALL_ARGS = ["--cc", "clang"]


def _load_harness():
    """tests/test_split_giants.py as a module: its find_cc, gen_function, big_source, Programs and DRIVER"""
    path = os.path.join(ROOT, "tests", "test_split_giants.py")
    spec = importlib.util.spec_from_file_location("test_split_giants", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


TSG = _load_harness()
check = TSG.check   # (the same FAILS list and the same "FAIL: ..." lines as the harness it reuses)


# (test_split_giants' driver minus its main: the guest window, the page marks, the event log, the poll counters, the calls,
# and host/hos_setjmp.c's own assembly setjmp/longjmp. One function is run from the same states, and the final state is
# printed as a digest, so two executables compiled at different levels can be compared.)
DIGEST = r"""
static uint64_t mix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}
static uint64_t mix64(uint64_t h, uint64_t v) { return mix(h, &v, sizeof v); }

int main(void) {
    static uint8_t mem0[1 << 16];
    uint64_t dg = 1469598103934665603ULL;   /* FNV-1a 64 */
    long long npolls = 0, nevents = 0, nresumes = 0;
    for (int s = 1; s <= 300; s++) {
        Ctx st; memset(&st, 0, sizeof st); srand(s);
        for (int i = 0; i < 32; i++) st.x[i] = ((uint64_t)rand() << 20) ^ rand();
        for (int i = 0; i < 32; i++) { st.vreg[i][0] = rand(); st.vreg[i][1] = (uint64_t)rand() << 33; }
        st.x[1] = 0x1000 + 8 * (rand() % 512); st.x[2] = 0x6000 + 8 * (rand() % 512);   /* (the loads' and stores' bases) */
        st.x[28] = 40 + rand() % 40; st.n = rand() & 1; st.z = rand() & 1; st.c = rand() & 1; st.v = rand() & 1; st.poll = s & 1;
        for (size_t i = 0; i < sizeof mem0; i++) mem0[i] = (uint8_t)rand();
        Ctx a = st;
        memcpy(guest_mem, mem0, sizeof mem0); memset(a64_dirty, 0, 64); nlog = 0; polls = 0; resumes = 0; sjd = 0;
        FN_A(&a);
        dg = mix(dg, &a, sizeof a);              /* every register, NZCV, the FP control/status words, the exclusive monitor */
        dg = mix(dg, guest_mem, sizeof guest_mem);   /* every byte the function wrote, and every byte it left */
        dg = mix(dg, a64_dirty, 64);             /* the page marks of its guest stores */
        dg = mix(dg, log_, (size_t)nlog * 8);    /* the calls, tail calls, indirect jumps and setjmp owner calls, in order */
        dg = mix64(dg, (uint64_t)polls); dg = mix64(dg, (uint64_t)resumes); dg = mix64(dg, (uint64_t)sjd);
        npolls += polls; nevents += nlog; nresumes += resumes;
    }
    printf("%016llx states 300 polls %lld events %lld resumes %lld\n",
           (unsigned long long)dg, npolls, nevents, nresumes);
    return 0;
}
"""


def digest_source(stubs):
    """The digest driver, test_split_giants' own driver text with the functions the lifted one calls left to stubs"""
    return TSG.DRIVER.split("int main(void) {")[0].replace("@@STUBS@@", stubs) + DIGEST


def digest_fields(line):
    """(digest, polls, events) from a digest driver's line"""
    w = line.split()
    return w[0], int(w[4]), int(w[6])


def compile_and_run(P, tag, fn_src, fn_name, fn_fl, stubs):
    """The lifted function's own translation unit at fn_fl, the driver's at the harness's flags, linked: the digest line"""
    d = P.d
    fsrc, dsrc = os.path.join(d, "fn_" + tag + ".c"), os.path.join(d, "driver_" + tag + ".c")
    fo, dro, exe = os.path.join(d, "fn_" + tag + ".o"), os.path.join(d, "driver_" + tag + ".o"), os.path.join(d, tag + ".exe")
    open(fsrc, "w", newline="\n").write(fn_src)
    open(dsrc, "w", newline="\n").write(digest_source(stubs))
    for what, cmd in (("the function at " + " ".join(fn_fl), [P.cc] + fn_fl + ["-DFN_A=" + fn_name, "-c", fsrc, "-o", fo]),
                      ("the driver", [P.cc] + P.fl + ["-DFN_A=" + fn_name, "-c", dsrc, "-o", dro]),
                      ("the link", [P.cc, fo, dro, "-o", exe])):
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            check(False, "%s: %s compiles: %s" % (tag, what, (r.stdout + r.stderr)[-2000:]))
            return None
    r = subprocess.run([exe], capture_output=True, text=True, timeout=600)
    if r.returncode:
        check(False, "%s runs: exit %d: %s" % (tag, r.returncode, (r.stdout + r.stderr)[-2000:]))
        return None
    line = r.stdout.strip()
    print("%s: %s" % (tag, line))
    return line


# (1) the hot pieces' path: a giant through compile_one at the hot flags, split, against the whole function at the same level
def hot_split_check(P, cc, stubs):
    import build
    big = TSG.big_source("f_00002000")
    # (the hot pieces' level is RX_HOT_OPT, -O2 as it ships: this check is that level, whatever the environment asks for)
    hot_fl = ["-O2" if f == "-" + build.OPT else f for f in P.fl]
    check("-O2" in hot_fl and "-" + build.OPT not in hot_fl,
          "the hot pieces' flags are the chunk flags at -O2: %s" % " ".join(hot_fl))
    whole = os.path.join(P.d, "hot_whole.c")
    hot = os.path.join(P.d, "code_hot_0.c")
    open(whole, "w", newline="\n").write(big.replace("f_00002000", "f_00002001"))
    open(hot, "w", newline="\n").write(big)
    wobj, sobj = os.path.join(P.d, "hot_whole.o"), os.path.join(P.d, "code_hot_0.o")
    err_whole = err_split = "not compiled"
    old_cache = build.OBJ_CACHE
    build.OBJ_CACHE = os.path.join(P.d, "objcache")
    try:
        _, _, err_whole = build.compile_one((cc, whole, wobj, hot_fl, b""))
        _, _, err_split = build.compile_one((cc, hot, sobj, hot_fl + [SG.flag(SG.PIECE_KB)], b""))
    finally:
        build.OBJ_CACHE = old_cache
    check(err_whole is None and os.path.exists(wobj),
          "compile_one compiles the whole function at the hot flags: %s" % (err_whole or "")[-1500:])
    check(err_split is None and os.path.exists(sobj),
          "compile_one compiles the hot chunk with the split flag: %s" % (err_split or "")[-1500:])
    check(not os.path.exists(sobj[:-2] + ".split.c"), "compile_one removes the split copy")
    check(os.path.exists(sobj) and b"s_00002000_" in open(sobj, "rb").read(),
          "the hot chunk's object holds the pieces: it compiled the split copy")
    if err_whole is None and err_split is None and os.path.exists(wobj) and os.path.exists(sobj):
        P.run("hot + split at -O2 (compile_one)", {}, "f_00002001", "f_00002000", stubs, objects=[wobj, sobj])


# (2) -O1 with LIGHT_FLAGS against -O2: two programs, one digest line each
def opt_level_check(P, cc, stubs):
    import build
    fn = TSG.gen_function("f_00003001", random.Random(5), blocks=240)
    src = '#include "a64.h"\nvoid f_callee(Ctx *A64_NOESC);\nvoid f_tail(Ctx *A64_NOESC);\n' + fn + "\n"
    o2_fl = ["-O2" if f == "-O1" else f for f in P.fl]
    light = build.light_flags_work(cc)
    if light:
        o1_fl = P.fl + build.LIGHT_FLAGS
        what = "-O1 with LIGHT_FLAGS"
    else:
        o1_fl = list(P.fl)
        what = "-O1 (this compiler does not take LIGHT_FLAGS)"
        print("light passes: not taken by this compiler, comparing plain -O1 against -O2")
    a = compile_and_run(P, "o2", src, "f_00003001", o2_fl, stubs)
    b = compile_and_run(P, "o1", src, "f_00003001", o1_fl, stubs)
    check(a is not None and b is not None, "%s and -O2 both ran on the 300 states" % what)
    check(a is not None and b is not None and a == b,
          "%s and -O2 print the same digest (context, memory, page marks, events, polls, resumes): %s vs %s" % (what, a, b))
    if a is not None:
        digest, polls, events = digest_fields(a)
        check(len(digest) == 16, "the digest line has a digest: %s" % a)
        check(polls > 0 and events > 0, "the 300 states polled and made calls (polls %d, events %d): the digest is not of "
                                       "nothing running" % (polls, events))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc", help="Clang (default: $CC, clang on PATH, or LONGSHOT_MINGW's)")
    a = ap.parse_args()
    cc = TSG.find_cc(a.cc)
    stubs = "void f_callee(Ctx *A64_NOESC c) { ev(c, 1); }\nvoid f_tail(Ctx *A64_NOESC c) { ev(c, 2); }\n"
    if not cc:
        check(False, "no Clang to compile with (%s): the build compiles lifted code with clang; give --cc, $CC, PATH or "
                     "LONGSHOT_MINGW" % (a.cc or "none found"))
    elif sys.maxsize <= 2 ** 32:
        check(False, "a 64-bit host is needed (the guest model's window)")
    else:
        with tempfile.TemporaryDirectory() as d:
            P = TSG.Programs(cc, d)
            hot_split_check(P, cc, stubs)
            opt_level_check(P, cc, stubs)
    print("opt_level_exactness: %s" % ("FAILED (%d)" % len(TSG.FAILS) if TSG.FAILS else "OK"))
    sys.exit(1 if TSG.FAILS else 0)


if __name__ == "__main__":
    main()
