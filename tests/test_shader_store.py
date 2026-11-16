"""One shader cache store for every game folder (gpu/vk/shader_store.h, LONGSHOT_SHADER_CACHE; no game or GPU needed): the header
compiled and run against a temporary folder (tests/test_shader_store.cpp: off and on, the stamp's folder and the shared one, what a
game folder's cache/ gives the store, the record for the launcher, a part another run holds), and checks that the renderer takes
its shader cache files through it: the stamped ones by shader_cache_path, the lists for any build by shared_cache_path, and the game
folder's own markers still by cache_path; that the store's part for the stamp takes the stamp only when there is a store; and that
make_game.py's shader preparation keeps the switch and scripts/dev_packs.py names the same files.

python -I -B tests/test_shader_store.py [--cxx g++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def text(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def fail(why):
    raise SystemExit("test_shader_store: " + why)


def check_paths():
    paths = text("gpu/vk/vk_paths.h")
    if '#include "shader_store.h"' not in paths:
        fail("vk_paths.h does not include shader_store.h")
    for fn in ("inline std::string shader_cache_path(const char* name)", "inline std::string shared_cache_path(const char* name)"):
        if fn not in paths:
            fail("vk_paths.h has no " + fn)
    # (off, nothing takes the stamp at the first path: as before the store, whose stamp the game took later and itself)
    if "shader_store::root_from_env(env).empty() ? 0 : program_cache_stamp()" not in paths:
        fail("vk_paths.h's shader_cache_path takes the stamp without a store")


def check_sites():
    draw, prog, progs, main = (text("gpu/vk/" + f) for f in ("vk_draw.cpp", "vk_progcache.cpp", "vk_programs.cpp", "vk_main.cpp"))
    wanted = [
        (draw, 'std::string pipe_notes_path() { return shader_cache_path("longshot_pipelines.bin"); }', "the pipeline notes"),
        (draw, 'std::string prepared_path() { return shader_cache_path("longshot_prepared.bin"); }', "the prepare's record"),
        (draw, 'const std::string dir = pcache_dir = shader_cache_path("");', "the driver's pipeline cache"),
        (draw, 'const std::string dir = shader_cache_path("");   // (where pcache_init keeps them', "the pipeline cache's stamp check"),
        (draw, 'std::string computes_path() { return shared_cache_path("longshot_computes.bin"); }', "the compute list"),
        (draw, ': shared_cache_path(name);', "the pipeline-state lists"),
        (prog, 'shader_cache_path(disk_zstd ? "longshot_programs.zst.bin" : "longshot_programs.bin")', "the program cache"),
        (progs, 'ids.open(shader_cache_path("longshot_module_ids.bin")', "the module ids"),
        # (the game folder's own: the watchdog's marker and the driver's faults stay beside the game)
        (main, 'std::string skipped_path() { return cache_path("longshot_prepare_skipped"); }', "the prepare-skipped marker"),
        (draw, 'std::string driver_faults_path() { return cache_path("longshot_driver_faults.txt"); }', "the driver faults"),
        # (and the loads' marker: its first use is right after vkCreateDevice, before coopmat_init. Beside the notes it opened the
        # store and took the stamp before the device's translation settings: every file of the run had a stamp no build has)
        (draw, 'std::string load_fallback_path() { return cache_path("longshot_load_start.txt"); }', "the loads' marker"),
    ]
    paths = text("gpu/vk/vk_paths.h")
    for src, needle, what in [
        (paths, "if (!translation_settings_ready.load(std::memory_order_acquire)) {", "shader_cache_path's wait for the device's translation settings"),
        (prog, "if (!translation_settings_ready.load(std::memory_order_acquire)) {", "program_cache_stamp's wait for them"),
        (main, "    coopmat_init();\n    translation_settings_ready.store(true, std::memory_order_release);", "the settings marked in right after coopmat_init"),
    ]:
        if needle not in src:
            fail("%s: no longer there (%s)" % (what, needle.strip()))
    # (shader_cache_path's wait comes before the store's part opens, so no stamp is taken before the settings)
    if paths.index("translation_settings_ready.load") > paths.index("shader_store::open_stamped"):
        fail("shader_cache_path opens the store's part before it checks the device's translation settings")
    for src, needle, what in wanted:
        if needle not in src:
            fail("%s: no longer %s" % (what, needle))
    # (no shader cache file left on cache_path beside the game folder's own: one would split from its stamp's folder)
    for name, src in (("vk_draw.cpp", draw), ("vk_progcache.cpp", prog), ("vk_programs.cpp", progs)):
        for m in re.finditer(r'(?<![_a-z])cache_path\("([^"]*)"\)', src):
            if m.group(1) not in ("longshot_driver_faults.txt", "longshot_load_start.txt", "longshot_load_start.txt.waited"):
                fail("%s still takes %r by cache_path, not the shader store's paths" % (name, m.group(1)))


def store_names():
    store = text("gpu/vk/shader_store.h")
    def names(var):
        m = re.search(r"inline const char\* const %s\[\] = \{(.*?)\};" % var, store, re.S)
        return re.findall(r'"([^"]+)"', m.group(1)) if m else fail("shader_store.h has no " + var)
    return names("kStamped"), names("kShared")


def check_tools():
    stamped, shared = store_names()
    sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]
    import importlib.util
    spec = importlib.util.spec_from_file_location("make_game_store", ROOT / "nx2" / "make_game.py")
    make_game = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(make_game)
    if make_game.game_env({"LONGSHOT_SHADER_CACHE": "/s", "LONGSHOT_X": "1"}) != {"LONGSHOT_SHADER_CACHE": "/s"}:
        fail("make_game.py's game_env drops LONGSHOT_SHADER_CACHE: the build's preparation would never use the store")
    packs = text("scripts/dev_packs.py")
    m = re.search(r"^CACHES = \((.*?)\)\n", packs, re.S | re.M)
    caches = set(re.findall(r'"([^"]+)"', m.group(1))) if m else fail("dev_packs.py has no CACHES")
    missing = [n for n in stamped + shared if n not in caches]
    if missing:
        fail("dev_packs.py's CACHES lacks the store's " + ", ".join(missing))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_paths()
    check_sites()
    check_tools()
    with tempfile.TemporaryDirectory(prefix="shader store ") as tmp:   # (a space in the path, as on Windows)
        exe = Path(tmp) / ("shader-store.exe" if sys.platform == "win32" else "shader-store")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests/test_shader_store.cpp"), "-o",
                        str(exe)], check=True)
        work = Path(tmp) / "work"
        work.mkdir()
        r = subprocess.run([str(exe), str(work).replace("\\", "/")], capture_output=True, text=True)
        sys.stdout.write(r.stdout)
        if r.returncode:
            fail("the header's checks failed")
    print("test_shader_store: ok")


if __name__ == "__main__":
    main()
