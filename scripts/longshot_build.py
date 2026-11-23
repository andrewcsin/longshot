"""longshot-build, the builder players' builders run (rust/README.md, "longshot-build"), built from rust/ as one program
per system with the pinned Rust (scripts/renhdrum.py's RUST: each part's SHA-256 checked, kept in --cache) and the
crates rust/Cargo.lock pins (each checked by its SHA-256; nothing else is asked of the network). Python's standard
library only.

    python -I scripts/longshot_build.py build [--target linux|windows] [--profile dist|release] [--llvm-mingw <folder>]
                                              [--linker <cc>] [--cache <folder>] [--out <file>] [--jobs N]
    python -I scripts/longshot_build.py check <file>

`build` compiles the longshot-build package with rust/Cargo.toml's profile (dist, the release's: fat LTO, one codegen
unit; release, a developer's quicker one):
- linux (the default elsewhere): x86_64-unknown-linux-musl, static, so it runs on any Linux system whatever its C
  library (the AppImage's, the Steam Deck's); linked by --linker (default cc), with Rust's own musl start files;
- windows (the default on Windows): x86_64-pc-windows-gnullvm, linked by llvm-mingw (--llvm-mingw, else LONGSHOT_MINGW),
  the one the game is built with, its unwinder linked in and the C runtime Windows' own UCRT.
No time stamp and no path of this machine go in. Its output (--out, default build-<system>/longshot-build[.exe]) is
checked as `check` checks it: x86-64, and a Linux program with no library to load, a Windows one with Windows' own only.

The release builds both in CI (.forgejo/workflows/build-linux.yml, build-windows.yml): the AppImage carries the Linux
one as usr/bin/longshot-build, the Windows builder's zip the Windows one as LongshotBuilder\\tools\\bin\\longshot-build.exe,
beside the sources it builds the game from (rust/README.md, layout::tree_root). A developer runs `cargo build --release
-p longshot-build` in rust/ with mise's Rust instead (scripts/devtools/build.py does).
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import renhdrum  # noqa: E402
from helpers import ROOT  # noqa: E402

RUST_DIR = os.path.join(ROOT, "rust")
TARGETS = {"linux": "x86_64-unknown-linux-musl", "windows": "x86_64-pc-windows-gnullvm"}
STD = {"linux": "linux-musl", "windows": "windows"}   # (renhdrum.RUST_STD's keys)
NAMES = {"linux": "longshot-build", "windows": "longshot-build.exe"}
PROFILES = ("dist", "release")
PT_INTERP = 3


def fail(message):
    print("longshot_build: " + message, file=sys.stderr)
    raise SystemExit(1)


def elf_interpreter(data):
    """Whether a 64-bit ELF asks for a program interpreter (a dynamic one: ld-linux, which a static program has none of)"""
    phoff = int.from_bytes(data[32:40], "little")
    phentsize, phnum = int.from_bytes(data[54:56], "little"), int.from_bytes(data[56:58], "little")
    return any(int.from_bytes(data[phoff + i * phentsize:phoff + i * phentsize + 4], "little") == PT_INTERP
               for i in range(phnum))


def problems(data, target):
    """What makes the program unusable on a player's PC of target's system: [] when nothing does"""
    is_elf = data[:4] == b"\x7fELF"
    if target == "windows":
        if is_elf:
            return ["a Linux (ELF) program, not a Windows one (--target windows)"]
        machine, imports, _ = renhdrum.pe_info(data)
        out = [] if machine == 0x8664 else ["machine %#x, not x86-64" % machine]
        return out + ["needs %s, which is not part of Windows: a player would need it installed" % i
                      for i in imports if not renhdrum.SYSTEM_IMPORT.match(i)]
    if not is_elf:
        return ["not a Linux (ELF) program (--target linux)"]
    machine, needed, _ = renhdrum.elf_info(data)
    out = [] if machine == 62 else ["machine %#x, not x86-64" % machine]
    out += ["needs %s: a static program needs no library" % n for n in needed]
    if elf_interpreter(data):
        out.append("asks for a program interpreter: not a static program")
    return out


def cmd_check(a):
    if not os.path.isfile(a.file):
        fail("%s is not there (python -I scripts/longshot_build.py build makes it)" % a.file)
    with open(a.file, "rb") as f:
        data = f.read()
    target = a.target or ("windows" if a.file.lower().endswith(".exe") else "linux")
    print("%s: %d bytes, sha256 %s" % (a.file, len(data), hashlib.sha256(data).hexdigest()))
    bad = problems(data, target)
    for p in bad:
        print("  " + p)
    print("  usable" if not bad else "  not usable")
    return 1 if bad else 0


def cmd_build(a):
    target = a.target or renhdrum.host()
    triple = TARGETS[target]
    exe = ".exe" if os.name == "nt" else ""
    if target == "windows":
        mingw = a.llvm_mingw or os.environ.get("LONGSHOT_MINGW", "")
        linker = os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe)
        if not mingw or not os.path.isfile(linker):
            fail("no llvm-mingw: pass --llvm-mingw <folder> or set LONGSHOT_MINGW (%s is not there)" % (linker or "its clang"))
    else:
        linker = shutil.which(a.linker or "cc")
        if not linker:
            fail("no %s to link with: pass --linker <cc>" % (a.linker or "cc"))
    cache = os.path.abspath(a.cache or os.path.join(ROOT, "build", "longshot-build-rust"))
    bin_dir = renhdrum.toolchain(cache, STD[target])
    out = os.path.abspath(a.out or os.path.join(ROOT, "build-windows" if target == "windows" else "build-linux",
                                                NAMES[target]))
    # (the crates, offline: a cargo directory source in a cargo home of its own, made again each time from the checked
    # downloads; the target folder is kept in the cache, so a second build compiles only what changed)
    work = os.path.join(cache, "work")
    shutil.rmtree(os.path.join(work, "cargo-home"), ignore_errors=True)
    shutil.rmtree(os.path.join(work, "crates"), ignore_errors=True)
    home = os.path.join(work, "cargo-home")
    renhdrum.vendor_crates(cache, os.path.join(work, "crates"), lock=os.path.join(RUST_DIR, "Cargo.lock"))
    os.makedirs(home)
    with open(os.path.join(home, "config.toml"), "w", encoding="utf-8") as f:
        f.write('[source.crates-io]\nreplace-with = "pinned"\n\n[source.pinned]\ndirectory = "%s"\n'
                % os.path.join(work, "crates").replace("\\", "/"))
    # (no path of this machine in it: the tree's and the crates' folders by a name of their own. Windows: crt-static
    # links llvm-mingw's unwinder in, the C runtime staying Windows' UCRT; no time stamp in the PE header. Linux: musl's
    # own start files and C library, linked in; no build id)
    flags = "--remap-path-prefix=%s=rust --remap-path-prefix=%s=crates" % (RUST_DIR, os.path.join(work, "crates"))
    flags += (" -C target-feature=+crt-static -C link-arg=-Wl,--no-insert-timestamp" if target == "windows"
              else " -C target-feature=+crt-static -C link-arg=-Wl,--build-id=none")
    under = triple.replace("-", "_")
    env = dict(os.environ)
    env.update({
        "PATH": os.pathsep.join([bin_dir] + ([os.path.dirname(linker)] if target == "windows" else [])
                                + [env.get("PATH", "")]),
        "RUSTC": os.path.join(bin_dir, "rustc" + exe),
        "CARGO_HOME": home,
        "CARGO_TARGET_DIR": os.path.join(cache, "target"),
        "CARGO_TARGET_%s_LINKER" % under.upper(): linker,
        "RUSTFLAGS": flags,
    })
    for k in ("RUSTUP_TOOLCHAIN", "CARGO_BUILD_TARGET", "CARGO_ENCODED_RUSTFLAGS", "CARGO_PROFILE_DIST_LTO"):
        env.pop(k, None)
    cmd = [os.path.join(bin_dir, "cargo" + exe), "build", "--profile", a.profile, "--locked", "--offline",
           "-p", "longshot-build", "--target", triple] + (["--jobs", str(a.jobs)] if a.jobs else [])
    print("longshot_build: %s (Rust %s, linker %s)" % (" ".join(cmd[1:]), renhdrum.RUST_VERSION, linker), flush=True)
    if subprocess.run(cmd, cwd=RUST_DIR, env=env).returncode:
        fail("cargo build failed")
    built = os.path.join(cache, "target", triple, a.profile, NAMES[target])
    if not os.path.isfile(built):
        fail("cargo made no %s" % built)
    with open(built, "rb") as f:
        data = f.read()
    bad = problems(data, target)
    if bad:
        fail("what was built is not usable: " + "; ".join(bad))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    shutil.copyfile(built, out + ".new")
    os.chmod(out + ".new", 0o755)
    os.replace(out + ".new", out)
    print("longshot_build: %s, %d bytes, sha256 %s" % (out, len(data), hashlib.sha256(data).hexdigest()))
    return 0


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(dest="what", required=True)
    b = s.add_parser("build", help="build longshot-build from rust/ with the pinned Rust")
    b.add_argument("--target", choices=sorted(TARGETS), help="linux or windows (default: this system's)")
    b.add_argument("--profile", choices=PROFILES, default="dist", help="rust/Cargo.toml's profile (default: dist)")
    b.add_argument("--llvm-mingw", help="windows: llvm-mingw's folder (default: LONGSHOT_MINGW)")
    b.add_argument("--linker", help="linux: the C compiler that links it (default: cc)")
    b.add_argument("--cache", help="where the pinned Rust and the build are kept (default: build/longshot-build-rust)")
    b.add_argument("--out", help="its path (default: build-linux/longshot-build or build-windows/longshot-build.exe)")
    b.add_argument("--jobs", type=int, help="cargo's jobs")
    b.set_defaults(fn=cmd_build)
    c = s.add_parser("check", help="check a longshot-build program's headers: x86-64, and no library a player lacks")
    c.add_argument("file")
    c.add_argument("--target", choices=sorted(TARGETS), help="its system (default: by its name)")
    c.set_defaults(fn=cmd_check)
    a = p.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
