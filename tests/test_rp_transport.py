"""The renderer process split's transport (gpu/proc/rp_transport.c), game-free: tests/rp_transport_test.c built with
-Wall -Wextra -Werror by every C compiler here (gcc and clang, --cc's first), and run. A driver stands in for the
builder and starts two worker processes (the game's side and the renderer's): round trips with payloads up to a slot's
64 KB, nesting (each level back on the thread that made the call), 64 threads at once, a worker killed at each point of
a call (before it reads it, in its handler, while the other side runs its call back, after it answered; the game and
the renderer each the one to die), noticed through the peer's process and through the builder's mark, never a hang.
Then in one process: the layout checks, hostile slot contents (bad ops, lengths, offsets, kinds, owners, a payload
changed under its handler, nesting without end) and a fuzzer over random slot contents, under ASan and UBSan when
clang has them. With LONGSHOT_MINGW (llvm-mingw's folder) and wine: the same, built for Windows (sections, events,
process handles), run under Wine; Wine proves the code, not Windows' kernel.

    python -I -B tests/test_rp_transport.py [--cc CC] [--fuzz N] [--bench]
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compiler_command import compiler_command, parse_compiler  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}"]
RUN_ALL_SKIP = {"windows": "the workers are Linux processes here; the Windows build runs under Wine on Linux"}

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [str(ROOT / "tests/rp_transport_test.c"), str(ROOT / "gpu/proc/rp_transport.c")]
FLAGS = ["-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "gpu/proc")]


def run(cmd, what, timeout, env=None):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout, env=env)
    out = r.stdout.replace("\r", "")
    lines = [line for line in out.splitlines() if line.startswith(("ok ", "FAIL ", "side ", "checks "))]
    bad = [line for line in lines if not line.startswith(("ok ", "checks "))]
    if r.returncode or bad:
        print("\n".join(lines[-80:]))
        print(r.stderr[-3000:], file=sys.stderr)
        raise SystemExit("FAIL %s: %s" % (what, "; ".join(bad[:5]) or "ended with %d" % r.returncode))
    return lines


def compilers(first):
    seen, out = set(), []
    for cc in [first] + [[name] for name in ("gcc", "clang")]:
        if cc and shutil.which(cc[0]) and cc[0] not in seen:
            seen.add(cc[0])
            out.append(cc)
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc")
    parser.add_argument("--fuzz", type=int, default=1500, help="fuzzer iterations (Linux; a fifth of them under Wine)")
    parser.add_argument("--bench", action="store_true", help="also print round-trip times (not checked)")
    args = parser.parse_args()
    first = parse_compiler(args.cc) if args.cc else compiler_command("CC", "clang", "gcc", "cc")
    if not sys.platform.startswith("linux"):
        print("SKIP: Linux only (the Windows build runs under Wine)")
        return 0
    checks = 0
    with tempfile.TemporaryDirectory(prefix="rp-transport-") as tmp:
        tmp = Path(tmp)
        for cc in compilers(first):
            exe = tmp / ("rpt-" + Path(cc[0]).name)
            subprocess.run(cc + FLAGS + ["-pthread", *SOURCES, "-o", str(exe)], check=True, timeout=300)
            checks += len([line for line in run([str(exe), "all"], " ".join(cc), 300) if line.startswith("ok ")])
            if args.bench:
                print(subprocess.run([str(exe), "bench"], capture_output=True, text=True, timeout=600).stdout)
        clang = shutil.which("clang")
        if clang:
            exe = tmp / "rpt-asan"
            san = ["-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-g"]
            built = subprocess.run([clang] + FLAGS + san + ["-pthread", *SOURCES, "-o", str(exe)], capture_output=True,
                                   text=True, timeout=300)
            if built.returncode == 0:
                checks += len([line for line in run([str(exe), "all"], "ASan", 600) if line.startswith("ok ")])
                print(run([str(exe), "fuzz", str(args.fuzz), "11"], "fuzz (ASan)", 900)[-1])
                checks += 1
            else:
                print("(no sanitizers with this clang: the fuzzer runs unsanitized)")
                exe = tmp / ("rpt-" + Path(compilers(first)[0][0]).name)
                print(run([str(exe), "fuzz", str(args.fuzz), "11"], "fuzz", 900)[-1])
                checks += 1
        checks += wine_run(tmp, args)
    print("PASS: the transport's round trips, nesting, threads, deaths, hostile contents and fuzzer: %d checks" % checks)
    return 0


def wine_run(tmp, args):
    mingw = os.environ.get("LONGSHOT_MINGW")
    clang = Path(mingw, "bin", "x86_64-w64-mingw32-clang") if mingw else None
    wine = shutil.which("wine")
    if not clang or not clang.exists() or not wine:
        print("(Windows build skipped: needs LONGSHOT_MINGW, llvm-mingw's folder, and wine)")
        return 0
    exe = tmp / "rpt.exe"
    subprocess.run([str(clang)] + FLAGS + [*SOURCES, "-o", str(exe)], check=True, timeout=300)
    env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
    env.update(WINEDEBUG="-all", WINEPREFIX=str(tmp / "prefix"), WINEDLLOVERRIDES="mscoree,mshtml=")
    try:
        n = len([line for line in run([wine, str(exe), "all"], "Windows build under Wine", 900, env)
                 if line.startswith("ok ")])
        print(run([wine, str(exe), "fuzz", str(max(50, args.fuzz // 5)), "13"], "fuzz under Wine", 900, env)[-1])
        if args.bench:
            print(subprocess.run([wine, str(exe), "bench", "5000"], capture_output=True, text=True, env=env,
                                 timeout=600).stdout)
    finally:
        for how in ("-k", "-w"):
            subprocess.run(["wineserver", how], env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=60)
    print("ok the Windows build under Wine: %d checks" % n)
    return n + 1


if __name__ == "__main__":
    sys.exit(main())
