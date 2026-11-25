"""(longshot) AMD FSR 4 on Linux: a native Vulkan library made on the player's own PC.

AMD publishes FSR 4's Vulkan runtime as a Windows DLL only (FSR SDK 2.4: amd_fidelityfx_upscaler_vk.dll), so a Linux game
folder has had no FSR 4 unless the player found a library to put beside the game (gpu/vk/vk_fsr4.cpp looks for
amd_fidelityfx_upscaler_vk.so). fsr4up-vk (github.com/auz466/fsr4up-vk, MIT) is an independent library for that place: it
answers the same FSR API calls on Linux, with AMD's own SPIR-V shaders and network data, which its build reads out of AMD's
DLL as data. Nothing taken from AMD's file is in fsr4up-vk's repository, and nothing made from it is in Longshot's or in a
download: the library exists only on the PC that built it.

make_game.py --fsr --build-fsr-linux --accept-amd-license does that build here, off unless asked:

    1. AMD's DLL and license from AMD's own repository, at scripts/fetch.py's pinned commit and SHA-256 (the same file a
       Windows build's --fetch-fsr-runtime puts beside the game);
    2. fsr4up-vk's sources at one pinned commit, each file checked against its SHA-256 (scripts/fetch.py FSR4UP);
    3. its tools/setup.py, which packs the shaders and data it finds in the DLL (assets.bin, assets_gen.h);
    4. one compile and link with the builder's own clang++, sysroot and Vulkan headers: no CMake, nothing to install;
    5. the library, fsr4up-vk's notices and AMD's license into the game folder.

It is not AMD's library and AMD does not support it. AMD's FSR SDK license lists amd_fidelityfx_upscaler_vk.dll among the
files under its MIT terms (docs/license.md, the list that ends "are subject to the following license"), which is what
allows reading it; the license is shown and has to be accepted first all the same, as for the Windows runtime.

Plain functions over paths and command lines, so tests/test_fsr4_linux.py runs them without a compiler or the network.
"""
import hashlib
import os
import shutil
import subprocess
import sys

LIBRARY = "amd_fidelityfx_upscaler_vk.so"   # (the name gpu/vk/vk_fsr4.cpp loads on Linux)
NOTICES = "THIRD-PARTY-FSR4UP-VK.md"        # (fsr4up-vk's notices, beside the library: its license asks for them)
LICENSE = "LICENSE-FSR4UP-VK.txt"
STAMP = ".longshot_fsr4up"                  # (in the game folder: what the library there was made from)

NOTICE = """\
AMD FSR 4 on Linux: AMD publishes FSR 4 for Vulkan as a Windows DLL only. This makes a Linux library on this PC with
fsr4up-vk (github.com/auz466/fsr4up-vk), an independent project that is not AMD's and that AMD does not support:
  - it downloads AMD's amd_fidelityfx_upscaler_vk.dll (FSR SDK v2.4.0) from AMD's own repository;
  - fsr4up-vk's build reads AMD's shaders and network data out of that DLL and puts them in the library it makes;
  - the library stays in your game folder. It carries AMD's data: do not pass it on without AMD's license and
    fsr4up-vk's notices, which are put beside it.
AMD's FSR SDK license lists that DLL among its MIT-licensed files; read it before you go on."""


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def stamp_text(commit, dll_digest, compiler):
    """What a built library is made from: fsr4up-vk's commit, AMD's DLL and the compiler. Another one of the three: built again"""
    return "fsr4up-vk %s\namd_fidelityfx_upscaler_vk.dll %s\n%s\n" % (commit, dll_digest, compiler.strip())


def current(game, stamp):
    """Whether game holds a library made from exactly this stamp"""
    mark = os.path.join(game, STAMP)
    if not os.path.isfile(os.path.join(game, LIBRARY)) or not os.path.isfile(mark):
        return False
    with open(mark, encoding="utf-8") as f:
        return f.read() == stamp


def foreign(game):
    """A library in game that this build did not make (the player's own: fsr4-vk's, another fsr4up-vk): never replaced"""
    return os.path.isfile(os.path.join(game, LIBRARY)) and not os.path.isfile(os.path.join(game, STAMP))


def setup_cmd(python, src, dll, gen):
    """fsr4up-vk's own asset step: AMD's shaders and network data out of the DLL (read as data) into gen"""
    return [python, "-I", os.path.join(src, "tools", "setup.py"), "--dll", dll, "--out", gen]


def compile_cmd(cxx, target, src, gen, vulkan_include, so):
    """The library in one compile and link, as fsr4up-vk's CMakeLists.txt builds it (C++20, hidden symbols, no fused
    multiply-adds: its constants are computed as AMD's are), with the C++ runtime inside as longshot_vk.so has it, so the
    game folder runs where the builder's sysroot is older than the system"""
    return [cxx] + list(target) + [
        "-std=c++20", "-O2", "-fPIC", "-shared", "-fvisibility=hidden", "-fvisibility-inlines-hidden", "-ffp-contract=off",
        "-Wno-missing-field-initializers", "-Wno-deprecated-declarations", "-Wno-unknown-pragmas",
        "-I", os.path.join(src, "third_party", "amd-fidelityfx-api"), "-I", gen, "-I", vulkan_include, "-Wa,-I" + gen,
        os.path.join(src, "src", "fsr4up.cpp"), os.path.join(src, "src", "assets.S"),
        "-fuse-ld=lld", "-Wl,--no-undefined", "-Wl,-z,defs", "-static-libstdc++", "-static-libgcc", "-ldl", "-lm",
        "-o", so]


def build(src, dll, work, cxx, target, vulkan_include, python=sys.executable, run=subprocess.run, say=print):
    """The library made in work from fsr4up-vk's sources (src) and AMD's DLL. Returns its path; RuntimeError says which
    step failed, with the tool's own output"""
    gen = os.path.join(work, "gen")
    so = os.path.join(work, LIBRARY)
    os.makedirs(gen, exist_ok=True)
    for what, cmd in (("reading AMD's shaders and network data from its DLL", setup_cmd(python, src, dll, gen)),
                      ("compiling the library", compile_cmd(cxx, target, src, gen, vulkan_include, so + ".part"))):
        say("AMD FSR 4 for Linux: %s" % what)
        r = run(cmd, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if r.returncode:
            raise RuntimeError("%s failed (%d):\n%s" % (what, r.returncode, ((r.stdout or "") + (r.stderr or "")).strip()))
    os.replace(so + ".part", so)
    return so


def install(so, src, amd_license, game, stamp):
    """The library, fsr4up-vk's license and notices and AMD's license into game, then the stamp. Returns the library's path"""
    os.makedirs(game, exist_ok=True)
    dst = os.path.join(game, LIBRARY)
    shutil.copyfile(so, dst + ".part")
    os.replace(dst + ".part", dst)
    shutil.copyfile(os.path.join(src, "THIRD_PARTY_NOTICES.md"), os.path.join(game, NOTICES))
    shutil.copyfile(os.path.join(src, "LICENSE"), os.path.join(game, LICENSE))
    if amd_license and os.path.isfile(amd_license):
        shutil.copyfile(amd_license, os.path.join(game, os.path.basename(amd_license)))
    with open(os.path.join(game, STAMP), "w", encoding="utf-8") as f:
        f.write(stamp)
    return dst
