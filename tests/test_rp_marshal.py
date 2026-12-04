"""The renderer process split's marshalling (phase 3), game-free: gpu/proc/rp_calls_gen.{h,c} current with
scripts/gen_rp_calls.py and gpu/vk/rp_calls.def; then tests/rp_marshal_test.c, built with -Wall -Wextra -Werror by every C
compiler here and once more under ASan and UBSan, run as a game process and a renderer process over one control arena
(the real generated proxies on both sides, a fake renderer behind the stub, a fake host behind the proxy):
- every call and callback the generator marshals round-trips its arguments, outputs and return value (a conformance
  suite written here from the generator's own shapes: each argument checked where it arrives, each output where it
  returns), callbacks both nested inside a call (back on the calling game thread) and from a renderer thread of its own;
- the hand-written members: nesting three deep (nvn_present -> ui_present -> startup_view), a callback on the same game
  thread inside nvn_submit_q, the shot's done and the trial's apply as tickets, texels by address and by copy, page lists,
  RomFS fonts from the builder's pack, never the game's, pack pictures past a slot's 64 KB, translations returned by identity, the S counters (fence after a
  submit, replayed from the publisher) and nvn_wait answered from them, the R lookups (gpu_guest, gpu_read, gpu_write
  through a virtual pool's page table in a render arena at its real address, with the write's marks sent to the game);
- the blobs the game side hands over (a UI frame with pages, pixels and images, the world layer's models, the settings
  rows with their choices, the effects' passes, the program hooks, a texture replacement, a renderer action) rebuilt and
  checked;
- hostile payloads refused before any renderer code runs: an address outside the guest window and the render arena, a
  string without its NUL, a count larger than its array, trailing bytes, a blob whose regions overlap or run out, a
  second start, an unknown op, a staged request never put.
With LONGSHOT_MINGW (llvm-mingw's folder): the game's and the renderer's sides compiled for Windows too.

    python -I -B tests/test_rp_marshal.py [--cc CC]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from compiler_command import compiler_command, parse_compiler  # noqa: E402
import gen_rp_calls as gen  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the processes are Linux ones; the Windows build is compiled with llvm-mingw on Linux"}

ROOT = Path(__file__).resolve().parents[1]
FLAGS = ["-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
         "-I", str(ROOT / "gpu/proc"), "-I", str(ROOT / "tests")]

SIMPLE = {"word", "str", "shared", "in", "keep", "out", "fix_in", "fix_out", "arr_in", "arr_out", "buf_out", "bytes_in",
          "null"}
# (tested by hand in rp_marshal_test.c: the fake renderer's start and nvn_finish run the callbacks' suite; the wrapped
# members, kept or answered locally, by their own checks)
HAND = {"start", "nvn_finish"}
BIG = {"clipboard_put": 100000, "ui_font": 200000, "builder_save_download": 90000}


def conformance(members):
    """C: for each member the generator marshals with simple shapes, a fake (the callee: every argument checked, every
    output written, a known return) and a caller (the outputs and the return checked)"""
    out = ["/* written by tests/test_rp_marshal.py from scripts/gen_rp_calls.py's shapes */"]
    calls, cbs = [], []
    for m in members:
        if m.crossing not in ("T", "A") or m.custom or m.name in HAND or m.name in gen.WRAPPED:
            continue
        if any(s[0] not in SIMPLE for s in m.shapes.values()) or m.ret_shape[0] not in ("void", "word", "str", "copy"):
            continue
        seed = (1000 if m.kind == "RP_CALL" else 2000) + m.index
        counts = {}
        for n, s in m.shapes.items():
            if s[0] in ("arr_in", "bytes_in"):
                counts[s[2] if s[0] == "arr_in" else s[1]] = BIG.get(m.name, 3)
            elif s[0] == "arr_out":
                counts[s[2]] = 3
            elif s[0] == "buf_out":
                counts[s[1]] = 40

        def value(k, name, t):
            if name in counts:
                return "(%s)%d" % (t, counts[name])
            if t == "float":
                return "%d.5f" % (seed + k)
            return "(%s)%d" % (t, seed * 7 + k + 1)

        def nbytes(name, s):
            k = s[0]
            if k in ("shared",):
                return "(%s * sizeof(%s))" % (s[2] if len(s) > 2 else "1", gen.ctype(s[1]))
            if k in ("in", "keep", "out"):
                return "sizeof(%s)" % gen.ctype(s[1])
            if k in ("fix_in", "fix_out"):
                return "(%s * sizeof(%s))" % (s[2], gen.ctype(s[1]))
            if k in ("arr_in", "arr_out"):
                return "((size_t)%d * sizeof(%s))" % (counts[s[2]], gen.ctype(s[1]))
            if k in ("buf_out", "bytes_in"):
                return "(size_t)%d" % counts[s[1]]
            return "0"

        # the callee
        f = ["static %s fake_%s(%s) {" % (m.ret, m.name, m.arglist if m.arglist.strip() else "void")]
        f.append("    conf_seen(\"%s\");" % m.name)
        for k, (name, t, _) in enumerate(m.args):
            s = m.shapes[name]
            pat = seed + k
            if s[0] == "word":
                f.append("    if (%s != %s) conf_fail(\"%s\", \"%s\");" % (name, value(k, name, s[1]), m.name, name))
            elif s[0] == "null":
                f.append("    if (%s) conf_fail(\"%s\", \"%s\");" % (name, m.name, name))
            elif s[0] == "str":
                f.append("    if (!%s || strcmp(%s, \"m%da%d\")) conf_fail(\"%s\", \"%s\");" % (name, name, seed, k, m.name, name))
            else:
                f.append("    if (!%s || !conf_same(%s, %s, %d)) conf_fail(\"%s\", \"%s\");" % (name, name, nbytes(name, s), pat, m.name, name))
                if s[0] == "shared":   # (a one-way call's structs always come as copies)
                    want = "0" if m.crossing == "A" else "(%d %% 2)" % pat
                    f.append("    if (%s && %s != conf_in_guest(%s)) conf_fail(\"%s\", \"%s (by address)\");" % (name, want, name, m.name, name))
                if s[0] in ("out", "fix_out", "arr_out", "buf_out"):
                    f.append("    if (%s) conf_fill((void *)%s, %s, %d);" % (name, name, nbytes(name, s), pat + 100))
        rs = m.ret_shape
        if rs[0] == "word":
            f.append("    return (%s)%s;" % (m.ret, "%d.25f" % seed if rs[1] == "float" else str(seed * 3 + 1)))
        elif rs[0] == "str":
            f.append("    return \"r%d\";" % seed)
        elif rs[0] == "copy":
            f.append("    static %s r;" % gen.ctype(rs[1]))
            f.append("    conf_fill(&r, sizeof r, %d);" % (seed + 200))
            f.append("    return &r;")
        f.append("}")
        # the caller
        c = ["static void conf_%s(const %s *t) {" % (m.name, m.table)]
        argv = []
        for k, (name, t, _) in enumerate(m.args):
            s = m.shapes[name]
            pat = seed + k
            if s[0] == "word":
                argv.append(value(k, name, s[1]))
            elif s[0] == "null":
                argv.append("NULL")
            elif s[0] == "str":
                argv.append("\"m%da%d\"" % (seed, k))
            else:
                n = nbytes(name, s)
                if s[0] == "shared":
                    c.append("    void *v_%s = conf_alloc(%s, %d %% 2, %d);" % (name, n, pat, k))
                else:
                    c.append("    void *v_%s = conf_alloc(%s, 0, %d);" % (name, n, k))
                c.append("    conf_fill(v_%s, %s, %d);" % (name, n, pat))
                argv.append("(%s)v_%s" % (t, name))
        call = "t->%s(%s)" % (m.name, ", ".join(argv))
        if rs[0] == "void":
            c.append("    %s;" % call)
        else:
            c.append("    %s const r = %s;" % (m.ret, call))
            if rs[0] == "word":
                c.append("    if (r != (%s)%s) conf_fail(\"%s\", \"return\");" % (m.ret, "%d.25f" % seed if rs[1] == "float" else str(seed * 3 + 1), m.name))
            elif rs[0] == "str":
                c.append("    if (!r || strcmp(r, \"r%d\")) conf_fail(\"%s\", \"return\");" % (seed, m.name))
            elif rs[0] == "copy":
                c.append("    if (!r || !conf_same(r, sizeof *r, %d)) conf_fail(\"%s\", \"return\");" % (seed + 200, m.name))
                c.append("    if (r != %s) conf_fail(\"%s\", \"the same bytes kept once\");" % (call, m.name))
        for k, (name, t, _) in enumerate(m.args):
            s = m.shapes[name]
            if s[0] in ("out", "fix_out", "arr_out", "buf_out"):
                c.append("    if (!conf_same(v_%s, %s, %d)) conf_fail(\"%s\", \"%s (out)\");" % (name, nbytes(name, s), seed + k + 100, m.name, name))
        c.append("    conf_ran(\"%s\");" % m.name)
        c.append("}")
        out += f + c
        (calls if m.kind == "RP_CALL" else cbs).append(m.name)
    out.append("#define CONF_NCALLS %d" % len(calls))
    out.append("static void conf_fill_renderer(MkwVkRenderer *t) {")
    out += ["    t->%s = fake_%s;" % (n, n) for n in calls]
    out.append("}")
    out.append("static void conf_fill_host(MkwVkHost *t) {")
    out += ["    t->%s = fake_%s;" % (n, n) for n in cbs]
    out.append("}")
    out.append("static int conf_calls(const MkwVkRenderer *t) {")
    out += ["    conf_%s(t);" % n for n in calls]
    out.append("    return %d;" % len(calls))
    out.append("}")
    out.append("static int conf_callbacks(const MkwVkHost *t) {")
    out += ["    conf_%s(t);" % n for n in cbs]
    out.append("    return %d;" % len(cbs))
    out.append("}")
    return "\n".join(out) + "\n", len(calls), len(cbs)


def run(cmd, what, timeout=300):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
    lines = r.stdout.splitlines()
    bad = [line for line in lines if line.startswith("FAIL")]
    if r.returncode or bad or not any(line.startswith("PASS") for line in lines):
        print("\n".join(lines[-60:]))
        print(r.stderr[-4000:], file=sys.stderr)
        raise SystemExit("FAIL %s: %s" % (what, "; ".join(bad[:8]) or "ended with %d" % r.returncode))
    return lines


def compilers(first):
    seen, out = set(), []
    for cc in [first] + [[name] for name in ("gcc", "clang")]:
        if cc and shutil.which(cc[0]) and Path(cc[0]).name not in seen:
            seen.add(Path(cc[0]).name)
            out.append(cc)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    args = parser.parse_args()
    h, c = gen.generate(gen.DEF.read_text(encoding="utf-8"))
    stale = [p.name for p, text in ((gen.OUT_H, h), (gen.OUT_C, c)) if not p.exists() or p.read_text(encoding="utf-8") != text]
    if stale:
        raise SystemExit("FAIL: %s not current with gpu/vk/rp_calls.def: python -I scripts/gen_rp_calls.py" % ", ".join(stale))
    print("ok the generated marshalling is current (RP_CALLS_HASH %s)" % h.split("RP_CALLS_HASH ", 1)[1].split()[0])
    try:
        gen.check_max_lens(["    [RP_OP_CLOSE_ASKED] = {rps_close_asked, NULL, 0},"])
        raise SystemExit("FAIL: the generator let an op with no room for a payload by (it carries queued one-way calls)")
    except SystemExit as e:
        if str(e).startswith("FAIL"):
            raise
    gen.check_max_lens(["    [RP_OP_GET] = {rpx_op_get, NULL, 0},"])
    print("ok the generator refuses an op with no room for the one-way calls it carries")
    if not sys.platform.startswith("linux"):
        print("SKIP: the two processes are Linux ones")
        return 0
    first = parse_compiler(args.cc) if args.cc else compiler_command("CC", "clang", "gcc", "cc")
    members = gen.parse(gen.DEF.read_text(encoding="utf-8"))
    text, ncalls, ncbs = conformance(members)
    checks = 1
    scratch = Path(os.environ.get("LONGSHOT_SCRATCH", tempfile.gettempdir()))
    with tempfile.TemporaryDirectory(prefix="rp-marshal-", dir=scratch if scratch.is_dir() else None) as tmp:
        tmp = Path(tmp)
        (tmp / "rp_conformance.inc").write_text(text, encoding="utf-8")
        src = [str(ROOT / "tests/rp_marshal_test.c")]
        inc = ["-I", str(tmp)]
        builds = [(cc, []) for cc in compilers(first)]
        if shutil.which("clang"):
            builds.append((["clang"], ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]))
        for cc, extra in builds:
            exe = tmp / ("rpm-" + Path(cc[0]).name + ("-asan" if extra else ""))
            built = subprocess.run(cc + FLAGS + inc + extra + ["-pthread", *src, "-o", str(exe)], capture_output=True,
                                   text=True, timeout=600)
            if built.returncode:
                if extra:
                    print("(no sanitizers with this clang: %s)" % built.stderr.strip().splitlines()[-1:])
                    continue
                print(built.stderr[-6000:], file=sys.stderr)
                raise SystemExit("FAIL: %s did not build tests/rp_marshal_test.c" % " ".join(cc))
            lines = run([str(exe)], " ".join(cc + extra))
            n = len([line for line in lines if line.startswith("ok ")])
            print("ok %s%s: %d checks (%d calls and %d callbacks round-trip)" % (
                " ".join(cc), " with ASan and UBSan" if extra else "", n, ncalls, ncbs))
            checks += n
        checks += mingw_build(tmp)
    print("PASS: the renderer split's marshalling: %d checks" % checks)
    return 0


def mingw_build(tmp):
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    if not clang or not clang.exists():
        print("(Windows build skipped: needs LONGSHOT_MINGW, llvm-mingw's folder)")
        return 0
    n = 0
    for side in ("RP_GEN_GAME", "RP_GEN_RENDER"):
        unit = tmp / ("win-%s.c" % side)
        unit.write_text("#define %s\n#include \"rp_transport.c\"\n#include \"rp_marshal.c\"\n#include \"rp_calls_gen.c\"\n"
                        "#include \"rp_custom.c\"\n" % side, encoding="utf-8")
        subprocess.run([str(clang)] + FLAGS + ["-c", str(unit), "-o", str(tmp / (unit.stem + ".o"))], check=True, timeout=600)
        n += 1
    print("ok the game's and the renderer's sides compile for Windows (llvm-mingw)")
    return n


if __name__ == "__main__":
    sys.exit(main())
