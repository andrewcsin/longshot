"""A renderer built since, staged beside the game for HOS_DEV_DLL_SWAP (scripts/stage_renderer.py, host/rx_backend.c
dev_dll_swap; the dev-loop proposal's B1).

stage_renderer.py's readers of nm and llvm-objdump output, on the lines those print: the names a renderer leaves for the
loader (weak ones too, not the runtime's versioned ones), the names an executable defines, a PE file's imports from one
module and its exports. A renderer that needs a name the executable does not give is not staged, and the name is said;
one that pairs is copied whole to <name>.new beside the executable (bin/ when the game has one). On Linux a real pair is
built (an executable exporting some host functions, a shared object wanting them, weak and strong): the one missing is
named. The vk interface versions, the renderer's exported mkwvk_api_version and the executable's
mkwvk_host_api_version, are read from real files the compiler makes (a DLL and an EXE on Windows, a shared object and an
executable on Linux), without loading them: one built for another version, or with no version, is not staged. dev_dll_swap
is cut out of host/rx_backend.c with its file reader and run (Windows, and Linux over host/posix/win32_posix.c, where it
swaps the .so): with the switch, a staged renderer of this game's version takes the old one's place and the old one is
kept as .old (--undo puts it back); one of another version, or with none, is left where it is; without the switch, or
with none staged, nothing changes.

    python -I -B tests/test_stage_renderer.py [--cc gcc]
"""
import argparse
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from unittest import mock

RUN_ALL_ARGS = ["--cc", "gcc"]
EXPORT = "#ifdef _WIN32\n__declspec(dllexport)\n#else\n__attribute__((visibility(\"default\"), used))\n#endif\n"

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import stage_renderer as sr  # noqa: E402

NM_UNDEFINED = """                 U hos_log
                 w hos_present_count
                 U memcpy@GLIBC_2.14
                 U _ZSt4cout@GLIBCXX_3.4
                 w __gmon_start__
                 w _ITM_deregisterTMCloneTable
                 w __cxa_finalize
                 U vkGetInstanceProcAddr
"""
NM_DEFINED = """0000000000401000 T hos_log
0000000000402000 B hos_present_count
0000000000403000 T main@@SOME_1.0
"""
OBJDUMP_DLL = """The Import Tables:
  lookup 009f8a40 time 00000000 fwd 00000000 name 009fb1b0 addr 009f9468

    DLL Name: USER32.dll
    Hint/Ord  Name
           0  CloseClipboard
           0  DispatchMessageA

    DLL Name: longshot.exe
    Hint/Ord  Name
           0  hos_log
           0  hos_gone
"""
OBJDUMP_EXE = """Export Table:
 DLL name: longshot.exe
 Ordinal base: 1
 Ordinal      RVA  Name
       1 0x199500dc  AmdPowerXpressRequestHighPerformance
       2 0x199500d8  hos_log

The Import Tables:
"""


def check_readers():
    # (not the runtime's versioned names, nor the start files' own weak ones)
    assert sr.nm_left(NM_UNDEFINED) == {"hos_log", "hos_present_count", "vkGetInstanceProcAddr"}
    assert sr.nm_defined(NM_DEFINED) == {"hos_log", "hos_present_count", "main"}
    assert sr.pe_imports(OBJDUMP_DLL, "longshot.exe") == {"hos_log", "hos_gone"}
    assert sr.pe_imports(OBJDUMP_DLL, "LONGSHOT.EXE") == {"hos_log", "hos_gone"}
    assert sr.pe_imports(OBJDUMP_DLL, "other.exe") == set()
    assert sr.pe_exports(OBJDUMP_EXE) == {"AmdPowerXpressRequestHighPerformance", "hos_log"}


def api_version():
    return int(re.search(r"#define MKWVK_API_VERSION (\d+)", (ROOT / "gpu" / "vk" / "vk_api.h").read_text(encoding="utf-8")).group(1))


def build_renderer(cc, d, name, version):
    """a shared library exporting mkwvk_api_version = version (None: no such export), as the renderer does"""
    c = Path(d) / (name + ".c")
    body = (EXPORT + "const unsigned mkwvk_api_version = %d;\n" % version) if version is not None else ""
    c.write_text(body + "int renderer_%s(void) { return 7; }\n" % name.replace(".", "_"), encoding="utf-8")
    out = Path(d) / name
    subprocess.run([cc, "-shared"] + ([] if os.name == "nt" else ["-fPIC"]) + [str(c), "-o", str(out)], check=True)
    return out


def build_game(cc, d, version):
    """an executable exporting mkwvk_host_api_version = version, as host/rx_backend.c does (Linux: build.py's
    --export-dynamic-symbol)"""
    c = Path(d) / "game.c"
    c.write_text(EXPORT + "const unsigned mkwvk_host_api_version = %d;\nint main(void) { return 0; }\n" % version,
                 encoding="utf-8")
    out = Path(d) / sr.EXE
    subprocess.run([cc, str(c), "-o", str(out)] + ([] if os.name == "nt" else
                                                   ["-Wl,--export-dynamic-symbol=mkwvk_host_api_version"]), check=True)
    return out


def check_versions(cc, tmp):
    """the versions read from real files; a renderer of another version, or with none, not staged"""
    d = Path(tmp) / "versions"
    (d / "bin").mkdir(parents=True)
    v = api_version()
    exe = build_game(cc, d / "bin", v)
    same, other, none = (build_renderer(cc, d, n, ver) for n, ver in
                         (("same_" + sr.NAME, v), ("other_" + sr.NAME, v + 1), ("none_" + sr.NAME, None)))
    assert sr.exported_u32(str(exe), "mkwvk_host_api_version") == v
    assert sr.exported_u32(str(same), "mkwvk_api_version") == v
    assert sr.exported_u32(str(other), "mkwvk_api_version") == v + 1
    assert sr.exported_u32(str(none), "mkwvk_api_version") is None
    (d / "not_a_binary").write_bytes(b"MZ, but no more of a PE file than this")
    assert sr.exported_u32(str(d / "not_a_binary"), "mkwvk_api_version") is None
    assert sr.version_problem(str(same), str(exe)) is None
    assert "built for vk interface %d" % (v + 1) in sr.version_problem(str(other), str(exe))
    assert "exports no mkwvk_api_version" in sr.version_problem(str(none), str(exe))
    with mock.patch.object(sr, "missing", return_value=set()):
        for renderer in (other, none):
            try:
                sr.stage(str(d), str(renderer))
            except SystemExit as e:
                assert "not staged" in str(e), e
            else:
                raise AssertionError("%s was staged" % renderer.name)
        assert not list((d / "bin").glob("*.new"))
        assert Path(sr.stage(str(d), str(same))).read_bytes() == same.read_bytes()
    old_exe = build_game(cc, Path(tmp), v)   # (an executable from before the export: no mkwvk_host_api_version)
    old_exe.write_bytes(old_exe.read_bytes().replace(b"mkwvk_host_api_version", b"mkwvk_hostXapi_version"))
    assert "exports no mkwvk_host_api_version" in sr.version_problem(str(same), str(old_exe))
    return same, other, none


def check_undo(tmp):
    game = Path(tmp) / "undo"
    game.mkdir()
    (game / sr.EXE).write_bytes(b"exe")
    try:
        sr.undo(str(game))
    except SystemExit as e:
        assert "no swap to undo" in str(e), e
    else:
        raise AssertionError("an undo with no .old")
    (game / sr.NAME).write_bytes(b"bad new")
    (game / (sr.NAME + ".old")).write_bytes(b"old")
    assert sr.undo(str(game)) == str(game / sr.NAME)
    assert (game / sr.NAME).read_bytes() == b"old" and not (game / (sr.NAME + ".old")).exists()


def check_stage(tmp):
    game = Path(tmp) / "game"
    (game / "bin").mkdir(parents=True)
    (game / "bin" / sr.EXE).write_bytes(b"exe")
    renderer = Path(tmp) / sr.NAME
    renderer.write_bytes(b"the renderer built since")
    no_version_check = mock.patch.object(sr, "version_problem", return_value=None)   # (the versions: check_versions)
    no_version_check.start()
    with mock.patch.object(sr, "missing", return_value={"hos_gone", "hos_older"}):
        try:
            sr.stage(str(game), str(renderer))
        except SystemExit as e:
            assert "hos_gone, hos_older" in str(e) and "not staged" in str(e), e
        else:
            raise AssertionError("a renderer that does not pair was staged")
    assert not list((game / "bin").glob("*.new"))
    with mock.patch.object(sr, "missing", return_value=set()):
        dest = sr.stage(str(game), str(renderer))
    assert dest == str(game / "bin" / (sr.NAME + ".new")) and Path(dest).read_bytes() == b"the renderer built since"
    assert sorted(p.name for p in (game / "bin").iterdir()) == sorted([sr.EXE, sr.NAME + ".new"])   # (no temporary left)
    flat = Path(tmp) / "flat"   # (a game with no bin/: beside the executable)
    flat.mkdir()
    (flat / sr.EXE).write_bytes(b"exe")
    with mock.patch.object(sr, "missing", return_value=set()):
        assert sr.stage(str(flat), str(renderer)) == str(flat / (sr.NAME + ".new"))
    no_version_check.stop()


def check_linux_pair(cc, tmp):
    """a real executable and shared object: the weak and strong names the exe does not export are the ones named"""
    d = Path(tmp) / "pair"
    d.mkdir()
    (d / "exe.c").write_text("int hos_log(void) { return 1; }\nint hos_present_count;\nint main(void) { return 0; }\n")
    (d / "so.c").write_text("extern int hos_log(void);\nextern int hos_gone(void) __attribute__((weak));\n"
                            "extern int hos_present_count;\nextern int hos_older;\n"
                            "int f(void) { return hos_log() + (hos_gone ? hos_gone() : 0) + hos_present_count + hos_older; }\n")
    subprocess.run([cc, "-rdynamic", str(d / "exe.c"), "-o", str(d / sr.EXE)], check=True)
    subprocess.run([cc, "-shared", "-fPIC", str(d / "so.c"), "-o", str(d / sr.NAME)], check=True)
    assert sr.missing(str(d / sr.NAME), str(d / sr.EXE)) == {"hos_gone", "hos_older"}
    (d / "exe.c").write_text("int hos_log(void) { return 1; }\nint hos_present_count, hos_older;\n"
                             "int hos_gone(void) { return 2; }\nint main(void) { return 0; }\n")
    subprocess.run([cc, "-rdynamic", str(d / "exe.c"), "-o", str(d / sr.EXE)], check=True)
    assert sr.missing(str(d / sr.NAME), str(d / sr.EXE)) == set()


SWAP = r"""
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "longshot_env.h"
#include "vk_api.h"
static void hos_log(const char *f, ...) { (void)f; }
%SWAP%
int main(int argc, char **argv) { (void)argc; dev_dll_swap(argv[1]); return 0; }
"""


def check_swap(cc, tmp, same, other, none):
    """dev_dll_swap itself, with the file reader it calls. Windows: the Win32 calls it makes are the real ones. Linux: over
    host/posix/win32_posix.c, as the game builds it; given the .dll's name, as load_vulkan is, it swaps the .so"""
    src = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    start = src.index("static int file_at(FILE *f, uint64_t off, void *out, size_t n) {")
    end = src.index("static void dev_dll_swap(const char *path) {")
    fn = src[start:src.index("\n}\n", end) + 3]
    c, exe = Path(tmp) / "swap.c", Path(tmp) / "swap.exe"
    c.write_text(SWAP.replace("%SWAP%", fn), encoding="utf-8")
    compat, vk = str(ROOT / "gpu" / "vk" / "compat"), str(ROOT / "gpu" / "vk")
    if os.name == "nt":
        cmd = [cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", compat, "-I", vk, str(c)]
    else:   # (the shim is built with the game's own warnings, not these: -w, as the other checks over it do)
        cmd = [cc, "-std=gnu11", "-D_GNU_SOURCE", "-w", "-I", str(ROOT / "host" / "posix"), "-I", compat, "-I", vk, str(c),
               str(ROOT / "host" / "posix" / "win32_posix.c"), "-lpthread", "-ldl"]
    subprocess.run(cmd + ["-o", str(exe)], check=True)
    game = Path(tmp) / "swapgame"
    game.mkdir()
    given = game / "longshot_vk.dll"
    dll = given if os.name == "nt" else game / "longshot_vk.so"
    new, kept = dll.with_name(dll.name + ".new"), dll.with_name(dll.name + ".old")
    env = {k: v for k, v in os.environ.items() if k != "HOS_DEV_DLL_SWAP"}
    old = b"the old renderer"
    # (the switch, what is staged, and whether it takes the old one's place)
    for switch, staged, taken in ((None, same, False), ("0", same, False), ("1", None, False), ("1", same, True),
                                  ("1", other, False), ("1", none, False)):
        dll.write_bytes(old)
        for f in (new, kept):
            if f.exists():
                f.unlink()
        if staged:
            new.write_bytes(staged.read_bytes())
        e = dict(env, **({"HOS_DEV_DLL_SWAP": switch} if switch is not None else {}))
        subprocess.run([str(exe), str(given)], env=e, check=True)
        case = (switch, staged and staged.name)
        assert dll.read_bytes() == (same.read_bytes() if taken else old), case
        assert new.exists() == (staged is not None and not taken), case   # (another version: left where it is)
        assert kept.exists() == taken and (not taken or kept.read_bytes() == old), case   # (the old one kept as .old)


def check_source():
    src = (ROOT / "host" / "rx_backend.c").read_text(encoding="utf-8")
    load = src[src.index("static const MkwVkRenderer *load_vulkan(const char *dll) {"):]
    assert load.index("dev_dll_swap(path);") < load.index("LoadLibraryA(path)")
    fn = src[src.index("static void dev_dll_swap("):]
    assert fn.index('if (!env_on("HOS_DEV_DLL_SWAP")) return;') < fn.index("GetFileAttributesA(staged)")
    # (the version read before anything moves, and the old renderer kept, not deleted)
    assert fn.index('exported_u32(staged, "mkwvk_api_version")') < fn.index("MoveFileExA(real, old")
    assert fn.index("MoveFileExA(real, old") < fn.index("MoveFileExA(staged, real")
    assert "const unsigned mkwvk_host_api_version = MKWVK_API_VERSION;" in src
    vk_main = (ROOT / "gpu" / "vk" / "vk_main.cpp").read_text(encoding="utf-8")
    assert "const unsigned mkwvk_api_version = MKWVK_API_VERSION;" in vk_main
    build = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
    assert '"-Wl,--export-dynamic-symbol=mkwvk_host_api_version"' in build


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    check_source()
    check_readers()
    with tempfile.TemporaryDirectory(prefix="stage-renderer-") as tmp:
        check_stage(tmp)
        check_undo(tmp)
        if sr.LINUX and shutil.which("nm"):
            check_linux_pair(a.cc, tmp)
            print("linux: a real executable and shared object paired")
        if os.name == "nt" or sr.LINUX:
            built = check_versions(a.cc, tmp)
            print("the vk interface versions read from a real %s and executable" % ("DLL" if os.name == "nt" else "shared object"))
            check_swap(a.cc, tmp, *built)
            print("%s: dev_dll_swap run" % ("windows" if os.name == "nt" else "linux, over the POSIX shim"))
    print("stage_renderer: readers, staging, the swap under its switch only")


if __name__ == "__main__":
    main()
