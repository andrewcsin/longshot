"""Short runs of the renderer split's fuzzers (the renderer process plan's section 9 and phase 7), game-free:
- tests/fuzz/stream_fuzz.cpp: a hostile recording in a render arena, copied by the renderer's process (rp_rec_copy.h),
  checked (stream_check.h) and walked with the replay's own indexed binds (cut out of gpu/vk/vk_replay.cpp) against a
  guarded state, every pointer a record holds through rec_guest_obj;
- tests/fuzz/transport_fuzz.c: every op the renderer's process serves and every callback the game's serves, their checks
  and their decoders (generated from gpu/vk/rp_calls.def, and gpu/proc/rp_custom.c's by hand), on hostile payloads and
  arguments.
Each is built with clang's libFuzzer under ASan and UBSan and run for --seconds (5 by default) from an empty corpus;
where libFuzzer is missing, with tests/fuzz/standalone.c's loop (sanitizers when the compiler has them) for --runs
inputs. Any crash, sanitizer report or timeout fails the check. No game data: every input is made here.

Longer runs, kept corpora (under ~/.cache/longshot-dev, not /tmp), as the phase 7 runs were made:
    python -I -B tests/test_fuzz_checks.py --seconds 3600 --corpus ~/.cache/longshot-dev/fuzz
The shader translator's fuzzer is tests/test_shader_fuzz.py.

    python -I -B tests/test_fuzz_checks.py [--seconds N] [--runs N] [--corpus DIR] [--only stream|transport]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, between   # noqa: E402

RUN_ALL_SKIP = {"windows": "clang's libFuzzer and the transport's sources are Linux's here"}


def fail(why):
    raise SystemExit("FAIL: " + why)


def cut_cases(tmp):
    """the replay's indexed binds, as tests/test_stream_bounds.py cuts them"""
    replay = (ROOT / "gpu/vk/vk_replay.cpp").read_text(encoding="utf-8")
    cases = "\n".join([between(replay, "case NOP_VIEWPORTS: {", "case NOP_SCISSOR:"),
                       between(replay, "case NOP_BIND_VBUF: {", "case NOP_BIND_BUFS:"),
                       between(replay, "case NOP_BIND_TEX: case NOP_BIND_SAMP: case NOP_BIND_IMG: {", "case NOP_STENCIL:")])
    (tmp / "stream_bounds_cases.inc").write_text(cases + "\n", encoding="utf-8")
    (tmp / "stream_bounds_cut.inc").write_text(block(replay, "bool handles_unchanged(") + "\n", encoding="utf-8")


def compiles(cmd):
    return subprocess.run(cmd, capture_output=True, text=True, timeout=600)


def build(name, src, lang, tmp):
    """the fuzzer with libFuzzer, else the standalone loop; (exe, libfuzzer?)"""
    exe = tmp / name
    std = ["-std=c++20"] if lang == "c++" else ["-std=gnu11"]
    inc = ["-I" + str(ROOT), "-I" + str(ROOT / "gpu/proc"), "-I" + str(tmp)]
    quiet = ["-w"]   # (the sources' own warnings are their checks' business: tests/test_rp_marshal.py, test_stream_bounds.py)
    clang = shutil.which("clang++" if lang == "c++" else "clang")
    san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all"]
    if clang:
        r = compiles([clang, *std, "-O1", "-g", "-fsanitize=fuzzer", *san, *quiet, *inc, str(src), "-o", str(exe)])
        if not r.returncode:
            return exe, True
    cc = clang or shutil.which("g++" if lang == "c++" else "gcc") or shutil.which("cc")
    if not cc:
        fail("no compiler for " + name)
    loop = tmp / ("standalone_%s.o" % name)
    for extra in (san, []):
        c = [cc, "-x", "c", "-O1", "-g", *extra, "-c", str(ROOT / "tests/fuzz/standalone.c"), "-o", str(loop)]
        f = [cc, *std, "-O1", "-g", *extra, *quiet, *inc, str(src), str(loop), "-o", str(exe)]
        if not compiles(c).returncode:
            r = compiles(f)
            if not r.returncode:
                if not extra:
                    print("(%s: no sanitizers with %s)" % (name, cc))
                return exe, False
    fail("%s did not build:\n%s" % (name, r.stdout + r.stderr))


def run(name, exe, libfuzzer, args, corpus, tmp):
    if libfuzzer:
        corp = Path(corpus) / name if corpus else tmp / ("corpus_" + name)
        corp.mkdir(parents=True, exist_ok=True)
        art = tmp / ("crashes_" + name)
        art.mkdir(exist_ok=True)
        cmd = [str(exe), "-max_total_time=%d" % args.seconds, "-rss_limit_mb=4096", "-timeout=10", "-print_final_stats=1",
               "-artifact_prefix=%s/" % art, str(corp)]
        timeout = args.seconds + 300
    else:
        cmd = [str(exe), "-runs=%d" % args.runs]
        timeout = 1800
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
    out = r.stdout + r.stderr
    runs = [line for line in out.splitlines() if line.startswith(("stat::number_of_executed_units", "standalone:"))]
    cov = [line for line in out.splitlines() if " cov: " in line][-1:]
    print("ok %s (%s): %s%s" % (name, "libFuzzer" if libfuzzer else "standalone loop", " ".join(runs).strip(),
                                (" | " + cov[0].strip()) if cov else ""))
    if r.returncode:
        fail("%s found a crash (exit %d):\n%s" % (name, r.returncode, out[-6000:]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seconds", type=int, default=5, help="libFuzzer's time per fuzzer")
    parser.add_argument("--runs", type=int, default=200000, help="the standalone loop's inputs per fuzzer")
    parser.add_argument("--corpus", help="a folder to keep each fuzzer's corpus in (made when missing)")
    parser.add_argument("--only", choices=["stream", "transport"])
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="fuzz-checks-", dir=os.environ.get("LONGSHOT_SCRATCH")) as temporary:
        tmp = Path(temporary)
        cut_cases(tmp)
        for name, src, lang in (("stream", ROOT / "tests/fuzz/stream_fuzz.cpp", "c++"),
                                ("transport", ROOT / "tests/fuzz/transport_fuzz.c", "c")):
            if args.only and args.only != name:
                continue
            exe, libfuzzer = build(name, src, lang, tmp)
            run(name, exe, libfuzzer, args, args.corpus, tmp)
    print("PASS: the op stream's checks and walk, and the transport's decoders, fuzzed with no crash")


if __name__ == "__main__":
    main()
