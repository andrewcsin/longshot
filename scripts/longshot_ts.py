"""longshot_ts (liblongshot_ts.a), the game's TypeScript compiler: host/ts, a small crate around oxc's parser, transformer
and code generator (third_party/oxc/vendor, oxc 0.157.0), built as a static library that a player's build links into the
game (nx2/build.py), so a script mod's TypeScript runs with no build step and no Rust on the player's PC.

    python -I scripts/longshot_ts.py build [--target windows|linux] [--llvm-mingw <folder>] [--linker <cc>]
                                           [--cache <folder>] [--out <file>]
    python -I scripts/longshot_ts.py check <file>
    python -I scripts/longshot_ts.py vendor-check
    python -I scripts/longshot_ts.py licences <folder>

`build` compiles host/ts with the Rust scripts/renhdrum.py pins (RUST_VERSION; each part's SHA-256 checked, kept in
--cache), offline, from the vendored crates alone (Cargo.lock --locked; nothing is downloaded but the Rust itself):
- windows (the default on Windows): x86_64-pc-windows-gnullvm, the archive llvm-mingw's lld links into longshot.exe, as
  RenHDrum's target (--llvm-mingw, else LONGSHOT_MINGW: its clang links the crates' build scripts on a Windows PC);
- linux (the default elsewhere): x86_64-unknown-linux-gnu (--linker, default cc, links the build scripts and proc macros).
The crates' build scripts and proc macros run on this PC, so this PC's standard library comes too when the target is
another system's (a Windows library made on Linux, as CI does). No time stamp and no path of this machine go in. Its output
(--out, default host/ts/lib/<target>/liblongshot_ts.a, which .gitignore leaves out) is checked as `check` checks it.

CI makes both (.forgejo/workflows/build-windows.yml, build-linux.yml): the Builder's package carries the Windows one as
tools/host/ts/lib/windows/liblongshot_ts.a (scripts/builder_package.py --longshot-ts), the AppImage the Linux one
(scripts/linux/appimage.sh), where nx2/build.py finds it. A build without it is a game whose TypeScript mods fail to
start, saying why (host/modapi/ts.c); JavaScript mods run as before.

`check` reads the archive's own bytes (nothing is loaded): an ar archive, x86-64 objects of the target's format, and the
three functions of host/ts/longshot_ts.h. `vendor-check` checks that third_party/oxc/vendor is exactly Cargo.lock's crates
(scripts/check_third_party.py checks their bytes against crates.io's archives with --upstream oxc). `licences` copies
what goes with the library where it is shipped (the AppImage's licenses/oxc/, the Builder's tools/third_party/oxc/):
third_party/oxc's PROVENANCE.md, its licenses/ and each vendored crate's licence and notice files, at their paths there.
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # (python -I leaves the script's folder off the path)
import helpers  # noqa: E402
import renhdrum  # noqa: E402   (the pinned Rust: one pin for both libraries)
from helpers import ROOT  # noqa: E402

CRATE = os.path.join(ROOT, "host", "ts")
VENDOR = os.path.join(ROOT, "third_party", "oxc", "vendor")
TARGETS = renhdrum.TARGETS
NAME = "liblongshot_ts.a"   # (cargo's name of a staticlib for both targets, and the one nx2/build.py links)
EXPORTS = ("lsts_transform", "lsts_free", "lsts_version")
# (what the library needs from the system at the game's link: rustc --print native-static-libs for each target, which
# `build` checks against what it prints. nx2/build.py's ts_libs links them)
NATIVE_LIBS = {
    "linux": ["-lgcc_s", "-lutil", "-lrt", "-lpthread", "-lm", "-ldl", "-lc"],
    "windows": ["-lkernel32", "-lntdll", "-luserenv", "-lws2_32", "-ldbghelp", "-lunwind"],
}


def shown(path):
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return os.path.abspath(path)


def fail(message):
    print("longshot_ts: " + message, file=sys.stderr)
    raise SystemExit(1)


def default_out(target):
    return os.path.join(CRATE, "lib", target, NAME)


# ---- the archive's own bytes ----

def ar_members(data):
    """[(name, bytes)] of an ar archive (GNU or BSD names; the symbol tables included as "/" and "/SYM64/"); ValueError
    when it is not one"""
    if data[:8] != b"!<arch>\n":
        raise ValueError("not an ar archive")
    out, at, longnames = [], 8, b""
    while at + 60 <= len(data):
        head = data[at:at + 60]
        if head[58:60] != b"`\n":
            raise ValueError("a member header at %d is broken" % at)
        name = head[:16].rstrip(b" ")
        size = int(head[48:58].strip() or b"0")
        body = data[at + 60:at + 60 + size]
        if name == b"//":
            longnames = body
        elif name.startswith(b"/") and name[1:].isdigit() and longnames:
            off = int(name[1:])
            name = longnames[off:longnames.index(b"\n", off)].rstrip(b"/")
        elif name.startswith(b"#1/"):   # (BSD: the name at the body's start)
            n = int(name[3:])
            name, body = body[:n].rstrip(b"\0"), body[n:]
        else:
            name = name.rstrip(b"/") if name not in (b"/", b"/SYM64/") else name
        out.append((name.decode("utf-8", "replace"), body))
        at += 60 + size + (size & 1)
    return out


def problems(data, target=None):
    """What makes the archive unusable by nx2/build.py's link of the game: [] when nothing does"""
    try:
        members = ar_members(data)
    except (ValueError, IndexError) as e:
        return ["%s (scripts/longshot_ts.py build makes it)" % e]
    objs = [(n, b) for n, b in members if n not in ("/", "/SYM64/", "//", "__.SYMDEF", "__.SYMDEF SORTED")]
    if not objs:
        return ["no object in it"]
    out = []
    elf = [b[:4] == b"\x7fELF" for _, b in objs]
    if target == "linux" and not all(elf):
        out.append("not Linux (ELF) objects (scripts/longshot_ts.py build --target linux)")
    if target == "windows" and any(elf):
        out.append("Linux (ELF) objects, not Windows (COFF) ones (scripts/longshot_ts.py build --target windows)")
    for name, body in objs[:64]:
        machine = int.from_bytes(body[18:20], "little") if body[:4] == b"\x7fELF" else int.from_bytes(body[0:2], "little")
        if machine not in (62, 0x8664) and body[:4] != b"\x7fELF" and body[:2] != b"\0\0":
            out.append("%s: machine %#x, not x86-64" % (name, machine))
            break
    symtab = b"".join(b for n, b in members if n in ("/", "/SYM64/", "__.SYMDEF", "__.SYMDEF SORTED"))
    for e in EXPORTS:
        if not re.search(rb"(?<![A-Za-z0-9_$])" + e.encode() + rb"\0", symtab):
            out.append("no %s in its symbol table (host/ts/longshot_ts.h)" % e)
    return out


def cmd_check(a):
    if not os.path.isfile(a.file):
        fail("%s is not there (python -I scripts/longshot_ts.py build makes it)" % shown(a.file))
    with open(a.file, "rb") as f:
        data = f.read()
    parts = os.path.normpath(a.file).split(os.sep)
    target = "windows" if "windows" in parts else "linux" if "linux" in parts else None
    print("%s: %d bytes, sha256 %s" % (shown(a.file), len(data), hashlib.sha256(data).hexdigest()))
    bad = problems(data, target)
    for p in bad:
        print("  " + p)
    print("  usable" if not bad else "  not usable")
    return 1 if bad else 0


# ---- the vendored crates against Cargo.lock ----

LOCK_PACKAGE = re.compile(r'^\[\[package\]\]\nname = "([^"]+)"\nversion = "([^"]+)"\n(?:source = "([^"]+)"\n)?'
                          r'(?:checksum = "([0-9a-f]{64})"\n)?', re.M)


def locked(lock_text=None):
    """[(name, version, checksum)] of Cargo.lock's crates from crates.io (host/ts's own package left out)"""
    if lock_text is None:
        with open(os.path.join(CRATE, "Cargo.lock"), encoding="utf-8") as f:
            lock_text = f.read()
    out = []
    for name, version, source, checksum in LOCK_PACKAGE.findall(lock_text):
        if source:
            if not source.startswith("registry+https://github.com/rust-lang/crates.io-index") or not checksum:
                raise ValueError("Cargo.lock: %s %s is not a crates.io crate with a checksum (%s)" % (name, version, source))
            out.append((name, version, checksum))
    return out


def vendor_problems(vendor=VENDOR, lock_text=None):
    import json
    want = {"%s-%s" % (n, v): c for n, v, c in locked(lock_text)}
    have = sorted(d for d in os.listdir(vendor) if os.path.isdir(os.path.join(vendor, d))) if os.path.isdir(vendor) else []
    out = ["third_party/oxc/vendor/%s: not in host/ts/Cargo.lock" % d for d in have if d not in want]
    out += ["third_party/oxc/vendor has no %s (host/ts/Cargo.lock names it: cargo vendor --versioned-dirs)" % d
            for d in sorted(want) if d not in have]
    for d in have:
        if d not in want:
            continue
        try:
            with open(os.path.join(vendor, d, ".cargo-checksum.json"), encoding="utf-8") as f:
                package = json.load(f).get("package")
        except (OSError, ValueError):
            package = None
        if package != want[d]:
            out.append("third_party/oxc/vendor/%s: its .cargo-checksum.json's package is %s, Cargo.lock's checksum %s"
                       % (d, package, want[d]))
    return out


LICENCE_FILE = re.compile(r"^(licen[cs]e|copying|notice|unlicense|copyright)", re.I)


def licence_files():
    """[path relative to third_party/oxc] of what goes with the library: its note, licenses/, each crate's licence files"""
    top = os.path.dirname(VENDOR)
    out = ["PROVENANCE.md"] + ["licenses/" + n for n in sorted(os.listdir(os.path.join(top, "licenses")))]
    for d in sorted(os.listdir(VENDOR)):
        out += ["vendor/%s/%s" % (d, n) for n in sorted(os.listdir(os.path.join(VENDOR, d)))
                if LICENCE_FILE.match(n) and os.path.isfile(os.path.join(VENDOR, d, n))]
    return out


def cmd_licences(a):
    top = os.path.dirname(VENDOR)
    for rel in licence_files():
        dst = os.path.join(a.folder, *rel.split("/"))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(top, *rel.split("/")), dst)
    print("longshot_ts: %d licence files in %s" % (len(licence_files()), a.folder))
    return 0


def cmd_vendor_check(a):
    bad = vendor_problems()
    for p in bad:
        print("error: " + p, file=sys.stderr)
    if not bad:
        print("third_party/oxc/vendor: the %d crates of host/ts/Cargo.lock" % len(locked()))
    return 1 if bad else 0


# ---- the build ----

def toolchain(cache, target):
    """The pinned Rust (renhdrum.py's pins) for target, unpacked once under cache: its bin/ folder. The host's standard
    library too when the target is another system's: build scripts and proc macros run here"""
    host = renhdrum.host()
    parts = renhdrum.RUST[host] + [renhdrum.RUST_STD[target]] + ([renhdrum.RUST_STD[host]] if host != target else [])
    key = hashlib.sha256("".join(h for _, h in parts).encode()).hexdigest()[:16]
    prefix = os.path.join(cache, "rust-%s-%s" % (renhdrum.RUST_VERSION, key))
    done = os.path.join(prefix, ".complete")
    if not os.path.isfile(done):
        shutil.rmtree(prefix, ignore_errors=True)
        os.makedirs(prefix)
        for name, want in parts:
            print("longshot_ts: %s" % name, flush=True)
            path = os.path.join(cache, name + ".tar.xz")
            if not (os.path.isfile(path) and helpers.sha256_file(path) == want):
                print("longshot_ts: downloading %s.tar.xz" % name, flush=True)
                try:
                    helpers.download(renhdrum.DIST + name + ".tar.xz", path, want, timeout=300)
                except (OSError, ValueError) as e:
                    fail(str(e))
            renhdrum.unpack_component(path, name, prefix)
        with open(done, "w") as f:
            f.write("\n".join(n for n, _ in parts) + "\n")
    return os.path.join(prefix, "bin")


def cmd_build(a):
    host = renhdrum.host()
    target = a.target or host
    triple = TARGETS[target]
    exe = ".exe" if os.name == "nt" else ""
    linkers = {}
    if host == "windows" or target == "windows":
        mingw = a.llvm_mingw or os.environ.get("LONGSHOT_MINGW", "")
        clang = os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe)
        if host == "windows" and (not mingw or not os.path.isfile(clang)):
            fail("no llvm-mingw: pass --llvm-mingw <folder> or set LONGSHOT_MINGW (%s is not there)" % (clang or "its clang"))
        if mingw and os.path.isfile(clang):
            linkers[TARGETS["windows"]] = clang
    if host == "linux":
        cc = shutil.which(a.linker or "cc")
        if not cc:
            fail("no %s to link the crates' build scripts with: pass --linker <cc>" % (a.linker or "cc"))
        linkers[TARGETS["linux"]] = cc
    problems_now = vendor_problems()
    if problems_now:
        fail("the vendored crates do not fit Cargo.lock: " + "; ".join(problems_now[:5]))
    cache = os.path.abspath(a.cache or os.path.join(ROOT, "build", "longshot-ts-rust"))
    bin_dir = toolchain(cache, target)
    out = os.path.abspath(a.out or default_out(target))
    # (the tracked source copied out of the tree, with a cargo home of its own that replaces crates.io by the vendored
    # crates: target/ and the cargo home are never written into host/ or third_party/. One fixed folder, emptied first)
    work = os.path.join(cache, "work-longshot_ts")
    shutil.rmtree(work, ignore_errors=True)
    try:
        crate = os.path.join(work, "longshot_ts")
        os.makedirs(crate)
        for f in ("Cargo.toml", "Cargo.lock"):
            shutil.copy2(os.path.join(CRATE, f), crate)
        shutil.copytree(os.path.join(CRATE, "src"), os.path.join(crate, "src"))
        home = os.path.join(work, "cargo-home")
        os.makedirs(home)
        with open(os.path.join(home, "config.toml"), "w", encoding="utf-8") as f:
            f.write('[source.crates-io]\nreplace-with = "vendored-sources"\n\n[source.vendored-sources]\n'
                    'directory = %s\n\n[net]\noffline = true\n' % _toml_str(VENDOR))
        # (no path of this machine in it; no build id. The library is linked by the game's own link)
        flags = "--remap-path-prefix=%s=longshot_ts --remap-path-prefix=%s=vendor --remap-path-prefix=%s=cargo" % (
            crate, VENDOR, home)
        env = dict(os.environ)
        env.update({
            "PATH": bin_dir + os.pathsep + env.get("PATH", ""),
            "RUSTC": os.path.join(bin_dir, "rustc" + exe),
            "CARGO_HOME": home,
            "CARGO_TARGET_DIR": os.path.join(work, "target"),
            "CARGO_ENCODED_RUSTFLAGS": "\x1f".join(flags.split(" ")),
            "SOURCE_DATE_EPOCH": "0",
        })
        for t, linker in linkers.items():
            env["CARGO_TARGET_%s_LINKER" % t.upper().replace("-", "_")] = linker
        for k in ("RUSTUP_TOOLCHAIN", "CARGO_BUILD_TARGET", "RUSTFLAGS", "CARGO_BUILD_RUSTFLAGS"):
            env.pop(k, None)
        cmd = [os.path.join(bin_dir, "cargo" + exe), "rustc", "--release", "--locked", "--offline", "--lib",
               "--target", triple, "--", "--print", "native-static-libs"]
        print("longshot_ts: cargo %s (Rust %s)" % (" ".join(cmd[1:]), renhdrum.RUST_VERSION), flush=True)
        r = subprocess.run(cmd, cwd=crate, env=env, stderr=subprocess.PIPE, text=True, encoding="utf-8", errors="replace")
        sys.stderr.write(r.stderr)
        if r.returncode:
            fail("cargo build failed")
        m = re.search(r"native-static-libs: (.*)", r.stderr)
        if m:
            said = m.group(1).split()
            missing = [l for l in said if l not in NATIVE_LIBS[target] and l not in ("-lmsvcrt", "-lucrt", "-lc")]
            if missing:
                fail("rustc says the library needs %s, which NATIVE_LIBS (and nx2/build.py's ts_libs) lack"
                     % " ".join(missing))
        built = os.path.join(work, "target", triple, "release", NAME)
        if not os.path.isfile(built):
            fail("cargo made no %s" % built)
        with open(built, "rb") as f:
            data = f.read()
        bad = problems(data, target)
        if bad:
            fail("what was built is not usable: " + "; ".join(bad))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        shutil.copyfile(built, out)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("longshot_ts: %s, %d bytes, sha256 %s" % (shown(out), len(data), hashlib.sha256(data).hexdigest()))
    return 0


def _toml_str(path):
    return '"%s"' % path.replace("\\", "/").replace('"', '\\"')


def main(argv=None):
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(dest="what", required=True)
    b = s.add_parser("build", help="build host/ts with the pinned Rust and the vendored crates")
    b.add_argument("--target", choices=sorted(TARGETS), help="windows or linux (default: this system's)")
    b.add_argument("--llvm-mingw", help="llvm-mingw's folder (default: LONGSHOT_MINGW)")
    b.add_argument("--linker", help="linux: the C compiler that links the build scripts (default: cc)")
    b.add_argument("--cache", help="where the pinned Rust is kept (default: build/longshot-ts-rust)")
    b.add_argument("--out", help="its path (default: host/ts/lib/<target>/liblongshot_ts.a)")
    b.set_defaults(fn=cmd_build)
    c = s.add_parser("check", help="check a liblongshot_ts.a: an ar archive of the target's objects with the three functions")
    c.add_argument("file")
    c.set_defaults(fn=cmd_check)
    v = s.add_parser("vendor-check", help="third_party/oxc/vendor holds exactly host/ts/Cargo.lock's crates")
    v.set_defaults(fn=cmd_vendor_check)
    lc = s.add_parser("licences", help="third_party/oxc's note and every crate's licence files into a folder")
    lc.add_argument("folder")
    lc.set_defaults(fn=cmd_licences)
    a = p.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
