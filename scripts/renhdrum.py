"""renhdrum.dll, the DualSense haptics' back end (host/haptic.c), built from the RenHDrum source in third_party/renhdrum.

    python -I scripts/renhdrum.py build [--llvm-mingw <folder>] [--cache <folder>] [--out <dll>]
    python -I scripts/renhdrum.py check <dll>

`build` compiles third_party/renhdrum (RenHDrum v0.4.0, MIT OR Apache-2.0, no crate dependencies) for
x86_64-pc-windows-gnullvm with a pinned Rust (RUST below: each part's SHA-256 checked, kept in --cache) and llvm-mingw as
its linker, the same llvm-mingw the game is built with (--llvm-mingw, else LONGSHOT_MINGW). The C runtime is the UCRT
the game itself uses, so a player needs nothing installed. Its output (--out, default third_party/renhdrum/renhdrum.dll,
which .gitignore leaves out) is checked as `check` checks it. Linux or Windows, x86-64.

The Builder's release makes it in CI (.forgejo/workflows/build-windows.yml) and puts it in the package
(scripts/builder_package.py --renhdrum), so a player's build places it beside the game (nx2/build.py, nx2/make_game.py)
with no Rust on their PC. A build without it plays the standard rumble and says so.

`check` reads the DLL's PE headers only (nothing in it is loaded or run): x86-64, the six exports host/haptic.c binds,
and no import outside Windows' own libraries (a C++ or unwinder runtime, a VC++ Runtime, would need installing).
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "third_party", "renhdrum")
DLL = os.path.join(SRC, "renhdrum.dll")
TARGET = "x86_64-pc-windows-gnullvm"
RUST_VERSION = "1.99.1"
DIST = "https://static.rust-lang.org/dist/"
# (the parts of a Rust that cross-compiles a crate with no dependencies: rustc and cargo for this system, and the target's
# standard library. No build script or proc macro is involved, so the host's own standard library is not needed)
RUST = {
    "linux": [
        ("rustc-%s-x86_64-unknown-linux-gnu" % RUST_VERSION, "2ff05ff9c08a90861e7f6e4065b40a8b87463b4576186fd613871c3e37f2091f"),
        ("cargo-%s-x86_64-unknown-linux-gnu" % RUST_VERSION, "53f3521949404d595efb06a55c12c5658d4ed1c75566f33d3d514eaebe70bd8a"),
    ],
    "windows": [
        ("rustc-%s-x86_64-pc-windows-gnullvm" % RUST_VERSION, "00eb55f0c1fd330a0f7b82d288b32648b867bd523e55039d69c5914804dd7ad5"),
        ("cargo-%s-x86_64-pc-windows-gnullvm" % RUST_VERSION, "44753601667a1b201c9e2e4233d8311e2e7d3321273d6041a07e3d4e7966025b"),
    ],
}
RUST_STD = ("rust-std-%s-%s" % (RUST_VERSION, TARGET), "8ddc26705e13c46530c898524b0d2657b7d416a25e8d9ffe369a97b23a619bf6")
EXPORTS = ("renhdrum_version", "renhdrum_dualsense_dsp_create", "renhdrum_dualsense_dsp_destroy",
           "renhdrum_dualsense_dsp_set_half_target", "renhdrum_dualsense_dsp_fill_f32", "renhdrum_set_nx2_mode")
# (Windows' own: present on every Windows 10 and 11, as they are for longshot.exe, which llvm-mingw links to the UCRT too)
SYSTEM_IMPORT = re.compile(r"^(kernel32|ntdll|advapi32|bcrypt|bcryptprimitives|userenv|ws2_32|ucrtbase|"
                           r"api-ms-win-[a-z0-9-]+)\.dll$")


def shown(path):
    try:
        return os.path.relpath(path, ROOT)
    except ValueError:
        return os.path.abspath(path)


def fail(message):
    print("renhdrum: " + message, file=sys.stderr)
    raise SystemExit(1)


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


# ---- the PE's own headers: no tool, and nothing loaded ----

def pe_info(data):
    """(machine, imported DLL names in lower case, exported names) of a PE image's bytes; SystemExit when it is not one"""
    try:
        if data[:2] != b"MZ":
            raise ValueError("no MZ header")
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        if data[pe:pe + 4] != b"PE\0\0":
            raise ValueError("no PE header")
        machine, sections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, pe + 4)
        opt = pe + 24
        magic = struct.unpack_from("<H", data, opt)[0]
        if magic not in (0x10B, 0x20B):
            raise ValueError("optional header magic %#x" % magic)
        dirs = opt + (112 if magic == 0x20B else 96)
        table = opt + opt_size

        def at(rva):
            for i in range(sections):
                _, vsize, vaddr, rawsize, rawptr = struct.unpack_from("<8sIIII", data, table + i * 40)
                if vaddr <= rva < vaddr + max(vsize, rawsize):
                    return rawptr + (rva - vaddr)
            raise ValueError("%#x is in no section" % rva)

        def name(rva):
            start = at(rva)
            return data[start:data.index(b"\0", start)].decode("ascii", "replace")

        imports = []
        rva = struct.unpack_from("<I", data, dirs + 8)[0]
        if rva:
            off = at(rva)
            while len(data[off:off + 20]) == 20 and data[off:off + 20] != b"\0" * 20:
                n = struct.unpack_from("<I", data, off + 12)[0]
                if n:
                    imports.append(name(n).lower())
                off += 20
        exports = []
        rva = struct.unpack_from("<I", data, dirs)[0]
        if rva:
            d = at(rva)
            count, names = struct.unpack_from("<I", data, d + 24)[0], struct.unpack_from("<I", data, d + 32)[0]
            if names:
                base = at(names)
                exports = [name(struct.unpack_from("<I", data, base + 4 * i)[0]) for i in range(min(count, 4096))]
        return machine, imports, exports
    except (struct.error, ValueError) as e:
        fail("not a usable PE image (%s)" % e)


def problems(data):
    """What makes a DLL unusable by host/haptic.c on a player's PC: [] when nothing does"""
    machine, imports, exports = pe_info(data)
    out = []
    if machine != 0x8664:
        out.append("machine %#x, not x86-64" % machine)
    out += ["no export %s (host/haptic.c binds it)" % n for n in EXPORTS if n not in exports]
    out += ["imports %s, which is not part of Windows: a player would need it installed" % i
            for i in imports if not SYSTEM_IMPORT.match(i)]
    return out


def cmd_check(a):
    if not os.path.isfile(a.dll):
        fail("%s is not there (python -I scripts/renhdrum.py build makes it)" % shown(a.dll))
    with open(a.dll, "rb") as f:
        data = f.read()
    _, imports, _ = pe_info(data)
    print("%s: %d bytes, sha256 %s" % (shown(a.dll), len(data), hashlib.sha256(data).hexdigest()))
    print("  imports: %s" % (", ".join(sorted(imports)) or "(none)"))
    bad = problems(data)
    for p in bad:
        print("  " + p)
    print("  usable" if not bad else "  not usable")
    return 1 if bad else 0


# ---- the build ----

def host():
    import platform
    if platform.machine().lower() not in ("x86_64", "amd64"):
        fail("Rust is pinned for x86-64 Linux and Windows only, not %s" % platform.machine())
    return "windows" if os.name == "nt" else "linux"


def fetch(name, want, cache):
    """<cache>/<name>.tar.xz, downloaded when missing or not the pinned bytes; SystemExit when the download is not them"""
    path = os.path.join(cache, name + ".tar.xz")
    if os.path.isfile(path) and sha256_of(path) == want:
        return path
    os.makedirs(cache, exist_ok=True)
    tmp = path + ".part"
    print("renhdrum: downloading %s.tar.xz" % name, flush=True)
    req = urllib.request.Request(DIST + name + ".tar.xz", headers={"User-Agent": "longshot-renhdrum"})
    with urllib.request.urlopen(req, timeout=300) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f)
    got = sha256_of(tmp)
    if got != want:
        os.remove(tmp)
        fail("%s.tar.xz is not the pinned one (sha256 %s, want %s)" % (name, got, want))
    os.replace(tmp, path)
    return path


def unpack_component(archive, name, prefix):
    """A Rust dist part's files into prefix: each component folder inside it (rustc/, cargo/, rust-std-<target>/) holds a
    tree laid out as the installed one (bin/, lib/), which install.sh would copy; merged here without running it"""
    with tempfile.TemporaryDirectory(dir=os.path.dirname(prefix)) as tmp:
        with tarfile.open(archive) as t:
            if hasattr(tarfile, "data_filter"):
                t.extractall(tmp, filter="data")
            else:
                t.extractall(tmp)
        top = os.path.join(tmp, name)
        with open(os.path.join(top, "components"), encoding="utf-8") as f:
            components = f.read().split()
        for c in components:
            src = os.path.join(top, c)
            for dirpath, _, files in os.walk(src):
                rel = os.path.relpath(dirpath, src)
                for fn in files:
                    if rel == "." and fn == "manifest.in":
                        continue
                    dst = os.path.join(prefix, rel, fn)
                    os.makedirs(os.path.dirname(dst), exist_ok=True)
                    shutil.copy2(os.path.join(dirpath, fn), dst)


def toolchain(cache):
    """The pinned Rust, unpacked once under cache (a folder named by the parts' hashes): its bin/ folder"""
    parts = RUST[host()] + [RUST_STD]
    key = hashlib.sha256("".join(h for _, h in parts).encode()).hexdigest()[:16]
    prefix = os.path.join(cache, "rust-%s-%s" % (RUST_VERSION, key))
    done = os.path.join(prefix, ".complete")
    if not os.path.isfile(done):
        shutil.rmtree(prefix, ignore_errors=True)
        os.makedirs(prefix)
        for name, want in parts:
            unpack_component(fetch(name, want, cache), name, prefix)
        with open(done, "w") as f:
            f.write("\n".join(n for n, _ in parts) + "\n")
    return os.path.join(prefix, "bin")


def cmd_build(a):
    mingw = a.llvm_mingw or os.environ.get("LONGSHOT_MINGW", "")
    exe = ".exe" if os.name == "nt" else ""
    linker = os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe)
    if not mingw or not os.path.isfile(linker):
        fail("no llvm-mingw: pass --llvm-mingw <folder> or set LONGSHOT_MINGW (%s is not there)" % (linker or "its clang"))
    cache = os.path.abspath(a.cache or os.path.join(ROOT, "build", "renhdrum-rust"))
    bin_dir = toolchain(cache)
    out = os.path.abspath(a.out or DLL)
    # (the tracked source only, copied out of the tree: target/ and the cargo home are not written into third_party/. One
    # fixed folder, emptied first, so two builds of the same source are the same bytes)
    work = os.path.join(cache, "work")
    shutil.rmtree(work, ignore_errors=True)
    try:
        crate = os.path.join(work, "renhdrum")
        os.makedirs(crate)
        for f in ("Cargo.toml", "Cargo.lock"):
            shutil.copy2(os.path.join(SRC, f), crate)
        shutil.copytree(os.path.join(SRC, "src"), os.path.join(crate, "src"))
        env = dict(os.environ)
        env.update({
            "PATH": bin_dir + os.pathsep + env.get("PATH", ""),
            "RUSTC": os.path.join(bin_dir, "rustc" + exe),
            "CARGO_HOME": os.path.join(work, "cargo-home"),
            "CARGO_TARGET_DIR": os.path.join(work, "target"),
            "CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER": linker,
            # (crt-static: llvm-mingw's unwinder linked in, not libunwind.dll, which a player does not have; the C runtime
            # stays Windows' own UCRT. No time stamp in the PE header, and no path of this machine in the DLL)
            "RUSTFLAGS": "-C target-feature=+crt-static -C link-arg=-Wl,--no-insert-timestamp "
                         "--remap-path-prefix=%s=renhdrum" % crate,
        })
        for k in ("RUSTUP_TOOLCHAIN", "CARGO_BUILD_TARGET", "CARGO_ENCODED_RUSTFLAGS"):
            env.pop(k, None)
        cmd = [os.path.join(bin_dir, "cargo" + exe), "build", "--release", "--locked", "--offline", "--lib",
               "--target", TARGET]
        print("renhdrum: %s (Rust %s, linker %s)" % (" ".join(cmd[1:]), RUST_VERSION, linker), flush=True)
        if subprocess.run(cmd, cwd=crate, env=env).returncode:
            fail("cargo build failed")
        built = os.path.join(work, "target", TARGET, "release", "renhdrum.dll")
        if not os.path.isfile(built):
            fail("cargo made no %s" % built)
        with open(built, "rb") as f:
            data = f.read()
        bad = problems(data)
        if bad:
            fail("the DLL built is not usable: " + "; ".join(bad))
        os.makedirs(os.path.dirname(out), exist_ok=True)
        shutil.copyfile(built, out)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print("renhdrum: %s, %d bytes, sha256 %s" % (shown(out), len(data), hashlib.sha256(data).hexdigest()))
    return 0


def main(argv=None):
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(errors="replace")
        except (AttributeError, ValueError):
            pass
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    s = p.add_subparsers(dest="what", required=True)
    b = s.add_parser("build", help="build renhdrum.dll from third_party/renhdrum with the pinned Rust")
    b.add_argument("--llvm-mingw", help="llvm-mingw's folder (default: LONGSHOT_MINGW)")
    b.add_argument("--cache", help="where the pinned Rust is kept (default: build/renhdrum-rust)")
    b.add_argument("--out", help="the DLL's path (default: third_party/renhdrum/renhdrum.dll)")
    b.set_defaults(fn=cmd_build)
    c = s.add_parser("check", help="check a renhdrum.dll's headers: x86-64, the six exports, Windows' own imports only")
    c.add_argument("dll")
    c.set_defaults(fn=cmd_check)
    a = p.parse_args(argv)
    return a.fn(a)


if __name__ == "__main__":
    sys.exit(main())
