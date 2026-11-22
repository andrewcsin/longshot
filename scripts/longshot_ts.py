"""longshot_ts (liblongshot_ts.a), the game's TypeScript compiler: host/ts, a small crate around oxc's parser, transformer
and code generator (third_party/oxc/vendor, oxc 0.157.0), built as a static library that a player's build links into the
game (nx2/build.py), so a script mod's TypeScript runs with no build step and no Rust on the player's PC.

    python -I scripts/longshot_ts.py build [--target windows|linux] [--llvm-mingw <folder>] [--linker <cc>]
                                           [--cache <folder>] [--out <file>]
    python -I scripts/longshot_ts.py ensure [--target windows|linux] [--cache <folder>] [--dry-run]
    python -I scripts/longshot_ts.py check <file> [--target windows|linux]
    python -I scripts/longshot_ts.py vendor-check
    python -I scripts/longshot_ts.py licences <folder>

`build` compiles host/ts with the Rust scripts/renhdrum.py pins (RUST_VERSION; each part's SHA-256 checked, kept in
--cache), offline, from the vendored crates alone (Cargo.lock --locked; nothing is downloaded but the Rust itself):
- windows (the default on Windows): x86_64-pc-windows-gnullvm, the archive llvm-mingw's lld links into longshot.exe, as
  RenHDrum's target (--llvm-mingw, else LONGSHOT_MINGW: its clang links the crates' build scripts on a Windows PC);
- linux (the default elsewhere): x86_64-unknown-linux-gnu (--linker, default cc, links the build scripts and proc macros).
The crates' build scripts and proc macros run on this PC, so this PC's standard library comes too when the target is
another system's (a Windows library made on Linux, as CI does). No time stamp and no path of this machine go in. Its output
(--out, default host/ts/lib/<target>/liblongshot_ts.a, which .gitignore leaves out) is checked as `check` checks it, then
renamed into place whole, with its stamp beside it (<file>.key: source_key, what it was built from). Builds may share a
--cache at once: each works in a folder of its own there, and the Rust is installed under the cache's lock, once. On
Linux with LONGSHOT_SYSROOT set and no --linker (a player's build), the build scripts are linked by the tools' clang
against that sysroot, as the game is: a player's PC may have no cc.

`ensure` is what a player's build does (nx2/ts_compiler.py, from nx2/make_game.py and nx2/build.py; plan below):
LONGSHOT_TS_A as given (none: JavaScript mods only, warned); else the archive whose stamp is these sources' key, the
tree's or the cache's (--cache, a build's <work>/longshot_ts); else, when the sources are here, one built into the cache
(the pinned Rust fetched first when absent); with no sources, the archive the tools carry. Presence is never enough
while the sources are here: a pull request's tools keep the nightly's archive, built from other sources. What cannot be
had stops the build, saying what is missing and what to do.

CI makes both (.forgejo/workflows/build-windows.yml, build-linux.yml; .circleci/shared.yml's builder jobs): the Builder's
package carries the Windows one as tools/host/ts/lib/windows/liblongshot_ts.a (scripts/builder_package.py --longshot-ts),
the AppImage the Linux one (scripts/linux/appimage.sh, LONGSHOT_TS_A), where nx2/build.py finds it. Both stop without it
(none says to go on without, for a local try): a game built without it is one whose TypeScript mods, the built-in Discord
one too, fail to start, saying why (host/modapi/ts.c); JavaScript mods run as before.

`check` reads the archive's own bytes (nothing is loaded): an ar archive, x86-64 objects of the target's format, and the
three functions of host/ts/longshot_ts.h. `vendor-check` checks that third_party/oxc/vendor is exactly Cargo.lock's crates
(scripts/check_third_party.py checks their bytes against crates.io's archives with --upstream oxc). `licences` copies
what goes with the library where it is shipped (the AppImage's licenses/oxc/, the Builder's tools/third_party/oxc/):
third_party/oxc's PROVENANCE.md, its licenses/ and each vendored crate's licence and notice files, at their paths there.
"""
import argparse
import contextlib
import glob
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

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
        rel = os.path.relpath(path, ROOT)
    except ValueError:
        return os.path.abspath(path)
    return os.path.abspath(path) if rel.startswith(os.pardir) else rel   # (a work folder elsewhere: its own path)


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
    target = getattr(a, "target", None) or ("windows" if "windows" in parts else "linux" if "linux" in parts else None)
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

@contextlib.contextmanager
def cache_lock(path):
    """The block run while this process holds path's lock (the whole file's, released when it ends or the process does):
    one at a time among the builds that share a cache"""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a+b") as f:
        if os.name == "nt":
            import msvcrt
            while True:
                f.seek(0)
                try:
                    msvcrt.locking(f.fileno(), msvcrt.LK_LOCK, 1)
                    break
                except OSError:   # (LK_LOCK gives up after 10 s: asked again)
                    pass
        else:
            import fcntl
            fcntl.flock(f.fileno(), fcntl.LOCK_EX)
        try:
            yield
        finally:
            if os.name == "nt":
                f.seek(0)
                msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(f.fileno(), fcntl.LOCK_UN)


def toolchain(cache, target):
    """The pinned Rust (renhdrum.py's pins) for target, unpacked once under cache: its bin/ folder. The host's standard
    library too when the target is another system's: build scripts and proc macros run here. Installed under the cache's
    lock: a build that asks while another installs it waits, then uses that install"""
    host = renhdrum.host()
    parts = renhdrum.RUST[host] + [renhdrum.RUST_STD[target]] + ([renhdrum.RUST_STD[host]] if host != target else [])
    key = hashlib.sha256("".join(h for _, h in parts).encode()).hexdigest()[:16]
    prefix = os.path.join(cache, "rust-%s-%s" % (renhdrum.RUST_VERSION, key))
    done = os.path.join(prefix, ".complete")
    if os.path.isfile(done):
        return os.path.join(prefix, "bin")
    with cache_lock(prefix + ".lock"):
        if not os.path.isfile(done):   # (another build may have installed it while this one waited)
            install(cache, parts, prefix)
    return os.path.join(prefix, "bin")


def install(cache, parts, prefix):
    """parts unpacked into prefix, marked complete last (toolchain, under the cache's lock)"""
    shutil.rmtree(prefix, ignore_errors=True)   # (one an install that stopped half way left)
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
    with open(os.path.join(prefix, ".complete"), "w") as f:
        f.write("\n".join(n for n, _ in parts) + "\n")


def publish(built, out):
    """built copied to out whole: written beside it under a name of this build's own, then renamed over it, so what is at
    out is the archive before or this one, never part of one"""
    os.makedirs(os.path.dirname(out), exist_ok=True)
    part = "%s.%d.part" % (out, os.getpid())
    try:
        shutil.copyfile(built, part)
        os.replace(part, out)
    finally:
        if os.path.exists(part):
            os.remove(part)


# ---- a player's build: the archive for this build's sources, made when there is none ----

# (what the archive is made with beyond the sources and the Rust: cmd_build's flags. One more when they change what it is)
SCHEME = 1
STAMP = ".key"   # (<archive>.key beside it: the sources' key it was built from, source_key)
CACHE_NAME = "longshot_ts"   # (the folder of the build's work folder that holds the Rust and the archives: ensure)
# (sizes, for what the first build says it fetches: the three parts of a build for this PC's own system, 1.99.1 (rustc
# 81 MB, cargo 11, rust-std 31); another system's standard library is about 30 more)
DOWNLOAD_MB = 125


def rust_downloads(host, target):
    """[(name, url, sha256)] of the pinned Rust's parts a build for target on host fetches (scripts/renhdrum.py's pins:
    rustc and cargo for host, the target's standard library, and host's own when the target is another system's)"""
    parts = renhdrum.RUST[host] + [renhdrum.RUST_STD[target]] + ([renhdrum.RUST_STD[host]] if host != target else [])
    return [(name, renhdrum.DIST + name + ".tar.xz", sha) for name, sha in parts]


def sources_present(crate=CRATE, vendor=VENDOR):
    """The archive can be built here: host/ts's crate and the vendored crates are in the tree (the AppImage and the
    Builder carry the built archive and leave the crates out; a checkout and a pull request's source have them)"""
    return (os.path.isfile(os.path.join(crate, "Cargo.toml")) and os.path.isfile(os.path.join(crate, "Cargo.lock"))
            and os.path.isdir(os.path.join(crate, "src")) and os.path.isdir(vendor)
            and any(os.path.isfile(os.path.join(vendor, d, ".cargo-checksum.json")) for d in os.listdir(vendor)))


def source_key(target, crate=CRATE, vendor=VENDOR):
    """What an archive for target is made of, as one SHA-256: SCHEME, the target, the pinned Rust (its version and the
    target's standard library's SHA-256), host/ts's Cargo.toml, Cargo.lock and src/, and each vendored crate's
    .cargo-checksum.json (the SHA-256 of every file of it, which cargo checks the crate against at the build)"""
    h = hashlib.sha256()
    h.update(("longshot_ts %d %s rust %s %s\n" % (SCHEME, TARGETS[target], renhdrum.RUST_VERSION,
                                                  renhdrum.RUST_STD[target][1])).encode())
    files = [os.path.join(crate, "Cargo.toml"), os.path.join(crate, "Cargo.lock")]
    for dirpath, dirs, names in os.walk(os.path.join(crate, "src")):
        dirs.sort()
        files += [os.path.join(dirpath, n) for n in sorted(names)]
    files += [os.path.join(vendor, d, ".cargo-checksum.json") for d in sorted(os.listdir(vendor))
              if os.path.isfile(os.path.join(vendor, d, ".cargo-checksum.json"))]
    for path in files:
        with open(path, "rb") as f:
            data = f.read()
        h.update(("%s %d\n" % (os.path.relpath(path, os.path.dirname(crate)).replace(os.sep, "/"), len(data))).encode())
        h.update(data)
    return h.hexdigest()


def read_stamp(lib):
    try:
        with open(lib + STAMP, encoding="utf-8") as f:
            return f.read().strip()
    except OSError:
        return None


def write_stamp(lib, key):
    part = "%s%s.%d.part" % (lib, STAMP, os.getpid())
    with open(part, "w", encoding="utf-8") as f:
        f.write(key + "\n")
    os.replace(part, lib + STAMP)


def usable(lib, target):
    """lib is there and an archive nx2/build.py can link for target"""
    if not lib or not os.path.isfile(lib):
        return False
    with open(lib, "rb") as f:
        return not problems(f.read(), target)


def cached_path(cache, target, key):
    """Where the build's own archive for these sources goes: <cache>/lib/<target>-<key>/liblongshot_ts.a (a folder per
    key: two builds of other sources never write one archive)"""
    return os.path.join(cache, "lib", "%s-%s" % (target, key[:16]), NAME)


NO_TS = ("the game would run JavaScript mods only: its TypeScript mods, the built-in Discord one too, would not start")


def plan(target, environ, in_tree, key, cache, ok=None):
    """What a build does for its TypeScript compiler: (action, archive, why), action one of
    - "use": link archive;
    - "none": LONGSHOT_TS_A=none, a build that asked for no TypeScript (why: the warning to print);
    - "build": no archive fits these sources: build one at archive;
    - "error": none can be had (why: what is missing).
    LONGSHOT_TS_A=<file> (the release paths, a test) is used as given, checked. Otherwise, when the sources are here (key:
    source_key, else None), an archive is used only when its stamp is these sources' key: the tree's own
    (host/ts/lib/<target>/, scripts/longshot_ts.py build) or the build's (cache), never one only because it is there (a
    pull request's tools keep the nightly's, built from other sources). With no sources (the AppImage's and the Builder's
    tools), the tree's archive, which the release built from them. ok(path): usable (default: usable for target)"""
    ok = ok or (lambda p: usable(p, target))
    given = environ.get("LONGSHOT_TS_A", "")
    if given.strip().lower() == "none":
        return "none", None, "LONGSHOT_TS_A=none: no TypeScript compiler: " + NO_TS
    if given:
        if ok(given):
            return "use", given, "LONGSHOT_TS_A"
        return "error", None, ("LONGSHOT_TS_A=%s is not a usable liblongshot_ts.a for %s (python -I scripts/longshot_ts.py "
                               "check --target %s %s)" % (given, target, target, given))
    if key is None:
        if ok(in_tree):
            return "use", in_tree, "the archive the tools carry"
        return "error", None, ("no %s, and not the sources to build it from (host/ts and third_party/oxc/vendor): these "
                               "tools are incomplete" % shown(in_tree))
    if ok(in_tree) and read_stamp(in_tree) == key:
        return "use", in_tree, "built from these sources"
    built = cached_path(cache, target, key)
    if ok(built) and read_stamp(built) == key:
        return "use", built, "built from these sources"
    if ok(in_tree):
        why = ("%s was built from other sources" if read_stamp(in_tree) else
               "%s does not say which sources it was built from") % shown(in_tree)
    else:
        why = "no archive built from these sources"
    return "build", built, why


def rust_ready(cache, target):
    """The pinned Rust for target is installed under cache already (toolchain's folder, marked complete)"""
    host = renhdrum.host()
    parts = renhdrum.RUST[host] + [renhdrum.RUST_STD[target]] + ([renhdrum.RUST_STD[host]] if host != target else [])
    key = hashlib.sha256("".join(h for _, h in parts).encode()).hexdigest()[:16]
    return os.path.isfile(os.path.join(cache, "rust-%s-%s" % (renhdrum.RUST_VERSION, key), ".complete"))


def ensure(target, cache, environ=None, dry_run=False, linker=None, llvm_mingw=None, fetch_only=False):
    """The archive this build links (plan), built into cache first when none fits: its path, or None for
    LONGSHOT_TS_A=none (said loudly). SystemExit(str) with what to do when none can be had: the build stops, never goes
    on to a game whose TypeScript mods do not start. dry_run: said, nothing fetched or built. fetch_only: only the pinned
    Rust fetched when a build is needed (a player's build does that first, so an offline PC hears it before the long
    part), None returned then"""
    environ = os.environ if environ is None else environ
    key = source_key(target) if sources_present() else None
    action, lib, why = plan(target, environ, default_out(target), key, cache)
    if action == "none":
        print("WARNING: " + why, flush=True)
        return None
    if action == "error":
        raise SystemExit("The game's TypeScript compiler (liblongshot_ts.a for %s): %s. Without it %s, so the build "
                         "stops (LONGSHOT_TS_A=none: build that game anyway)." % (target, why, NO_TS))
    if action == "use":
        if not fetch_only:
            print("the TypeScript compiler: %s (%s)" % (shown(lib), why), flush=True)
        return lib
    parts = rust_downloads(renhdrum.host(), target)
    rust = os.path.join(cache, "rust")
    ready = rust_ready(rust, target)
    if not (fetch_only and ready):   # (said once: before the game is read, or at the compile when the Rust is there)
        print("the TypeScript compiler: liblongshot_ts.a for %s is built from host/ts and the vendored crates (%s), "
              "into %s%s" % (target, why, shown(lib), "" if ready else
                             "; first the pinned Rust %s: %d parts, about %d MB, each checked by its SHA-256, from %s"
                             % (renhdrum.RUST_VERSION, len(parts), DOWNLOAD_MB + 30 * (len(parts) - 3), renhdrum.DIST)),
              flush=True)
    if dry_run:
        print("dry run: the TypeScript compiler neither fetched nor built", flush=True)
        return lib
    if not ready:
        try:
            toolchain(rust, target)
        except SystemExit as e:
            raise SystemExit("The pinned Rust %s, which builds the game's TypeScript compiler, could not be downloaded "
                             "(%s). Without that compiler %s, so the build stops. The first build needs the internet "
                             "once for it (%s; kept in %s after): connect and build again, or set LONGSHOT_TS_A=none "
                             "to build that game anyway." % (renhdrum.RUST_VERSION, e.code if isinstance(e.code, str)
                                                             else "above", NO_TS, ", ".join(u for _, u, _ in parts),
                                                             shown(rust)))
    if fetch_only:
        return None
    t = time.time()
    try:
        cmd_build(argparse.Namespace(target=target, llvm_mingw=llvm_mingw, linker=linker, cache=rust, out=lib, key=key))
    except SystemExit as e:
        raise SystemExit("The game's TypeScript compiler (liblongshot_ts.a for %s) did not build (%s). Without it %s, "
                         "so the build stops (LONGSHOT_TS_A=none: build that game anyway)."
                         % (target, e.code if isinstance(e.code, str) else "the lines above say why", NO_TS))
    print("the TypeScript compiler: built in %.0f s" % (time.time() - t), flush=True)
    for d in glob.glob(os.path.join(cache, "lib", target + "-*")):   # (the archives of earlier sources: 10-14 MB each)
        if os.path.normcase(os.path.abspath(d)) != os.path.normcase(os.path.dirname(os.path.abspath(lib))):
            shutil.rmtree(d, ignore_errors=True)
    return lib


def cmd_ensure(a):
    host = renhdrum.host()
    target = a.target or host
    try:
        lib = ensure(target, os.path.abspath(a.cache or os.path.join(ROOT, "build", CACHE_NAME)), dry_run=a.dry_run,
                     linker=a.linker, llvm_mingw=a.llvm_mingw)
    except SystemExit as e:
        if isinstance(e.code, str):
            print("error: " + e.code, file=sys.stderr)
            return 1
        raise
    print("longshot_ts: %s" % (lib or "none"))
    return 0


def sysroot_linker(environ):
    """(clang, sysroot) that link the crates' build scripts and proc macros on a Linux player's PC, which may have no cc at
    all (a Steam Deck): the tools' own clang (EMSDK's, as the game's build finds it) against their C library
    (LONGSHOT_SYSROOT, glibc 2.35), as the game itself is linked. None without LONGSHOT_SYSROOT: cc, as before"""
    sysroot = environ.get("LONGSHOT_SYSROOT", "")
    if not sysroot or not os.path.isdir(sysroot):
        return None
    clang = os.path.join(environ.get("EMSDK", ""), "upstream", "bin", "clang") if environ.get("EMSDK") else ""
    if not os.path.isfile(clang):
        clang = shutil.which("clang") or ""
    return (clang, sysroot) if clang else None


def write_linker(path, clang, sysroot):
    """A program at path that runs clang against sysroot with lld, the rest of its arguments rustc's: cargo's linker"""
    import shlex
    with open(path, "w", encoding="utf-8") as f:
        f.write('#!/bin/sh\nexec %s --sysroot=%s -fuse-ld=lld "$@"\n' % (shlex.quote(clang), shlex.quote(sysroot)))
    os.chmod(path, 0o755)
    return path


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
    sysroot_cc = None
    if host == "linux":
        sysroot_cc = None if a.linker else sysroot_linker(os.environ)
        cc = sysroot_cc[0] if sysroot_cc else shutil.which(a.linker or "cc")
        if not cc:
            fail("no %s to link the crates' build scripts with: pass --linker <cc>" % (a.linker or "cc"))
        linkers[TARGETS["linux"]] = cc
    problems_now = vendor_problems()
    if problems_now:
        fail("the vendored crates do not fit Cargo.lock: " + "; ".join(problems_now[:5]))
    key = getattr(a, "key", None) or source_key(target)   # (before the build: what its stamp says it was built from)
    cache = os.path.abspath(a.cache or os.path.join(ROOT, "build", "longshot-ts-rust"))
    bin_dir = toolchain(cache, target)
    out = os.path.abspath(a.out or default_out(target))
    # (the tracked source copied out of the tree, with a cargo home of its own that replaces crates.io by the vendored
    # crates: target/ and the cargo home are never written into host/ or third_party/. A folder of this build's own, so
    # builds sharing the cache (CI's Linux and Windows ones, two agents') never empty each other's; removed at its end)
    os.makedirs(cache, exist_ok=True)
    work = tempfile.mkdtemp(prefix="work-longshot_ts-", dir=cache)
    try:
        crate = os.path.join(work, "longshot_ts")
        os.makedirs(crate)
        for f in ("Cargo.toml", "Cargo.lock"):
            shutil.copy2(os.path.join(CRATE, f), crate)
        shutil.copytree(os.path.join(CRATE, "src"), os.path.join(crate, "src"))
        home = os.path.join(work, "cargo-home")
        os.makedirs(home)
        if sysroot_cc:   # (the tools' compiler and C library as one program: cargo's linker is a path alone)
            linkers[TARGETS["linux"]] = write_linker(os.path.join(work, "cc-sysroot"), *sysroot_cc)
        with open(os.path.join(home, "config.toml"), "w", encoding="utf-8") as f:
            f.write('[source.crates-io]\nreplace-with = "vendored-sources"\n\n[source.vendored-sources]\n'
                    'directory = %s\n\n[net]\noffline = true\n' % _toml_str(VENDOR))
        # (no path of this machine in it; no build id. The library is linked by the game's own link. One argument a remap,
        # joined by cargo's own separator: a path with a space in it, C:\Users\Jane Doe, stays one argument. The work
        # folder's name is this build's own: remapped first, so the folders in it, given after, win where they match)
        flags = ["--remap-path-prefix=%s=%s" % (path, to) for path, to in ((work, "work"), (crate, "longshot_ts"),
                                                                          (VENDOR, "vendor"), (home, "cargo"))]
        env = dict(os.environ)
        env.update({
            "PATH": bin_dir + os.pathsep + env.get("PATH", ""),
            "RUSTC": os.path.join(bin_dir, "rustc" + exe),
            "CARGO_HOME": home,
            "CARGO_TARGET_DIR": os.path.join(work, "target"),
            "CARGO_ENCODED_RUSTFLAGS": "\x1f".join(flags),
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
        # (the stamp after the archive, the old one gone first: an archive is never seen with another's stamp)
        with contextlib.suppress(FileNotFoundError):
            os.remove(out + STAMP)
        publish(built, out)
        write_stamp(out, key)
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
    e = s.add_parser("ensure", help="the archive for these sources: the tree's or the cache's when its stamp fits, else built "
                                    "into the cache (what a player's build does: nx2/ts_compiler.py)")
    e.add_argument("--target", choices=sorted(TARGETS), help="windows or linux (default: this system's)")
    e.add_argument("--llvm-mingw", help="llvm-mingw's folder (default: LONGSHOT_MINGW)")
    e.add_argument("--linker", help="linux: the C compiler that links the build scripts (default: the tools' clang "
                                    "against LONGSHOT_SYSROOT when it is set, else cc)")
    e.add_argument("--cache", help="the Rust and the built archives (default: build/longshot_ts)")
    e.add_argument("--dry-run", action="store_true", help="say what would be done, build nothing")
    e.set_defaults(fn=cmd_ensure)
    c = s.add_parser("check",help="check a liblongshot_ts.a: an ar archive of the target's objects with the three functions")
    c.add_argument("file")
    c.add_argument("--target", choices=sorted(TARGETS), help="the system it is for (default: a windows or linux folder in "
                                                              "its path, else either)")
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
