"""The renderer's process is on by default (LONGSHOT_RENDER_PROCESS), so a split that cannot start must never stop the
game's start: on Windows, under Wine, the builder's start of the game (build_core::run_game_with, through
synthetic-game's rp-stand-in `fallback`, built for x86_64-pc-windows-gnullvm) with

- no longshot_render.dll beside it: the game starts in-process at once, the reason "no longshot_render.dll";
- a longshot_render.dll that is no library: the role starts, cannot load it and ends before ready; the game starts
  in-process, the reason logged;
- LONGSHOT_RENDER_PROCESS=0: the game starts in-process, no split tried, no fallback said.

Linux's are synthetic-game's tests/render_process.rs (the default, =0, no library, every refusal before ready).

    python -I -B tests/test_rp_fallback_wine.py     (needs LONGSHOT_MINGW, llvm-mingw's folder, wine and cargo)
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    mingw = os.environ.get("LONGSHOT_MINGW")
    if not sys.platform.startswith("linux"):
        print("SKIP: runs Windows' start under Wine, on Linux")
        return 0
    if not mingw or not Path(mingw, "bin").is_dir():
        print("SKIP: needs LONGSHOT_MINGW (llvm-mingw's folder)")
        return 0
    wine = shutil.which("wine")
    if not wine or not shutil.which("cargo"):
        print("SKIP: needs wine and cargo on PATH")
        return 0
    targets = subprocess.run(["rustup", "target", "list", "--installed"], capture_output=True, text=True, timeout=60) \
        if shutil.which("rustup") else None
    if targets is not None and "x86_64-pc-windows-gnullvm" not in targets.stdout:
        print("SKIP: the Rust target x86_64-pc-windows-gnullvm is not installed")
        return 0
    target = Path(os.environ.get("CARGO_TARGET_DIR") or ROOT / "target")
    target = target if target.is_absolute() else ROOT / target
    env = dict(os.environ, PATH=str(Path(mingw, "bin")) + os.pathsep + os.environ.get("PATH", ""))
    built = subprocess.run(["cargo", "build", "--quiet", "-p", "synthetic-game", "--bin", "rp-stand-in", "--target",
                            "x86_64-pc-windows-gnullvm"], cwd=ROOT / "builder", env=env, capture_output=True, text=True,
                           timeout=3600)
    if built.returncode != 0:
        print(built.stderr[-4000:])
        print("FAIL: rp-stand-in not built for Windows")
        return 1
    exe = target / "x86_64-pc-windows-gnullvm" / "debug" / "rp-stand-in.exe"
    if not exe.is_file():
        exe = ROOT / "builder" / "target" / "x86_64-pc-windows-gnullvm" / "debug" / "rp-stand-in.exe"
    failures = 0
    scratch = Path(os.environ.get("LONGSHOT_SCRATCH", tempfile.gettempdir()))
    scratch.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="rp-fallback-wine-", dir=scratch) as t:
        tmp = Path(t)
        shutil.copy(exe, tmp / "rp-stand-in.exe")
        # (beside the llvm-mingw runtime's DLLs the gnullvm build loads: without them Wine exits 53)
        for dll in ("libunwind.dll", "libc++.dll", "libwinpthread-1.dll"):
            there = Path(mingw, "x86_64-w64-mingw32", "bin", dll)
            if there.is_file():
                shutil.copy2(there, tmp / dll)
        bogus = tmp / "bogus" / "longshot_render.dll"
        bogus.parent.mkdir()
        bogus.write_bytes(b"not a library\n" * 64)
        wenv = dict(os.environ, WINEDEBUG="-all", WINEPREFIX=str(tmp / "prefix"))
        for name, lib, switch, said in (
            ("no library", tmp / "none" / "longshot_render.dll", "unset", "no longshot_render.dll"),
            ("not a library", bogus, "unset", "could not be loaded"),
            ("=0", bogus, "0", None),
        ):
            out = tmp / ("out-%d.txt" % len(name))
            r = subprocess.run([wine, str(tmp / "rp-stand-in.exe"), "fallback", "Z:" + str(lib).replace("/", "\\"),
                                "Z:" + str(out).replace("/", "\\"), switch], cwd=tmp, env=wenv, capture_output=True,
                               text=True, timeout=300)
            got = out.read_text(encoding="utf-8", errors="replace") if out.exists() else ""
            fields = dict(line.split("=", 1) for line in got.splitlines() if "=" in line)
            why = fields.get("fallback", "")
            bad = []
            if fields.get("ok") != "1":
                bad.append("the game did not start and end well")
            if fields.get("split") != "0":
                bad.append("the game was split (%s)" % fields.get("split"))
            if said is None and why != "none":
                bad.append("a fallback said with the split off: %s" % why)
            if said is not None and (why == "none" or said not in why):
                bad.append("the fallback's reason: %r" % why)
            if int(fields.get("ms", "999999")) > 15000:
                bad.append("the start took %s ms" % fields.get("ms"))
            if bad:
                failures += 1
                print("FAIL %s: %s\n%s\n%s" % (name, "; ".join(bad), got, r.stderr[-3000:]))
            else:
                print("ok %s: in-process (%s ms; %s)" % (name, fields.get("ms"), why))
    if failures:
        return 1
    print("PASS: a split that cannot start never stops the game's start on Windows (Wine)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
