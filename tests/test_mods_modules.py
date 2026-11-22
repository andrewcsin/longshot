"""Game-free: a mod's code modules on the Mods tab and in the log (host/mods.c exefs_module, exefs_status, mod_text). A mod's
exefs folder may hold code modules (subsdk0 to subsdk9), which the build builds into the game or leaves out with why
(nx2/exefs_modules.py), writing a line for each into exefs_patches.txt as for a patch file; or the game's own main, rtld or
sdk replaced whole, which nothing can load. The game reads each module's state from that line, as a patch file's.

host/mods.c as it is (with host/zs.c, host/restbl.c, host/mods_list.c and zstd's decoder) over made-up folders and a made-up
exefs_patches.txt, no game data: Windows' own file calls on Windows, host/posix's on Linux. Checks:

- a module the build built in: "built into the game", no note;
- a module the build left out beside a built patch file and RomFS files: the line's reason in the note, and that the patches
  may do nothing without it;
- a module the list does not have yet: not in the game yet (build again); the same for one the build left out as not
  accepted then and accepted since; module names in any case; main.npdm, subsdk10, subsdk9.stub, a folder named subsdk1
  and a text file are not modules; a replaced main by its name alone, "cannot be loaded"; a mod with cheats or a module
  waiting is not said to do nothing;
- a patch-only mod and a RomFS-only mod say nothing of modules; a mod with only a replaced rtld, switched off: "cannot be
  loaded" and "does nothing here";
- a mod switched off: its built-in module stays in the game until it is built again, counted in the log's "stay in it until
  it is built again" with the module line of a mod that is gone; one not built in is "not built in while it is off";
- a mod whose code is not accepted: the warning's note, no module state of its own, and the log says why;
- a code module or a patch file built in for good and edited since: the old version stays in the game until a build (on:
  the mod waits whole; off: its code stays), never "not built in", and hos_mod_build is true either way;
- ten modules and the three game modules in one mod: every name in the detail line; on Linux, four more in another case,
  said as "and 4 more" (the names that do not fit are counted, not dropped);
- one log line per module, naming the mod and the file.

python -I -B tests/test_mods_modules.py [--cc gcc]
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "nx2"))
import exefs_patches  # noqa: E402  (code_hash: mods-trust.json's "accepted", as host/mods.c makes it)

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import mods_build  # noqa: E402  (what a build of host/mods.c links beside it)
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
WINDOWS = os.name == "nt"

# (Linux: host/posix's file calls, cut out of win32_posix.c as tests/test_mods_size_table.py does)
POSIX_PIECES = ["static DWORD error_of(int e) {", "static void slashes(char *dst, size_t cap, const char *src) {",
                "DWORD GetFileAttributesA(LPCSTR name) {",
                "static void filetime_of(FILETIME *ft, struct timespec ts) {",   # (find_next's times)
                "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {",
                "HANDLE FindFirstFileA(LPCSTR pattern, WIN32_FIND_DATAA *fd) {",
                "BOOL FindNextFileA(HANDLE h, WIN32_FIND_DATAA *fd) {", "BOOL FindClose(HANDLE h) {",
                "BOOL CreateDirectoryA(LPCSTR name, void *attr) {", "BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {"]

MAIN = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
int64_t hos_now_ns(void) { return 0; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
const char *hos_options_file(void) { return ""; }   /* (host/options_path.c: no settings file, so mods.json is the game folder's) */
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
int hos_mod_build(int i);
int main(void) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    const char *name, *detail, *note;
    int on;
    for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++)
        printf("mod %s|%d|%s|%s|%d\n", name, on, detail, note, hos_mod_build(i));
    return 0;
}
'''

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n")

# (host/mods.c mod_text: a mod that is on and whose code the build has not taken is held back whole, Modding API spec 8.4)
WAITS = ("Waits for a build: its code is not in the game yet, so none of this mod is used, its files and cheats neither, "
         "until the game is built again (Longshot Builder). ")


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_modules: FAIL: " + what)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def fnv32(data):
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def build(cc, tmp, exe):
    src = tmp / "src"
    src.mkdir()
    for f in ("mods.c", "zs.c"):   # (beside a hos.h of the test's: hos_log and the time, nothing of the game's)
        (src / f).write_bytes((ROOT / "host" / f).read_bytes())
    (src / "hos.h").write_text(HOS_H, encoding="utf-8")
    (tmp / "main.c").write_text(MAIN, encoding="utf-8")
    sources = [str(src / "mods.c"), str(src / "zs.c"), *mods_build.copy_host(ROOT / "host", src), *mods_build.pure(ROOT / "host"), str(ROOT / "host/restbl.c"),
               str(ROOT / "host/mods_list.c"), str(tmp / "main.c")]
    flags = ["-std=gnu11", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-I", str(ROOT / "host"),
             "-I", str(ZSTD)]
    if not WINDOWS:
        posix = (ROOT / "host/posix/win32_posix.c").read_text(encoding="utf-8")
        pieces = [block(posix, m) for m in POSIX_PIECES]
        pieces.insert(1, "static BOOL fail_errno(void) { last_error = error_of(errno); return FALSE; }\n"
                         "enum { H_THREAD = 0x48540001, H_EVENT, H_SEMA, H_TIMER, H_FILE, H_FIND };\n"
                         "typedef struct { int type; } HObj;\n"
                         "static int is(HANDLE h, int type) { return h && h != INVALID_HANDLE_VALUE && (uintptr_t)h > 0x10000 && "
                         "((HObj *)h)->type == type; }")
        pieces.insert(4, "typedef struct { HObj h; DIR *d; char dir[PATH_MAX], pat[256]; } HFind;")
        (tmp / "posix.c").write_text("#include <windows.h>\n#include <dirent.h>\n#include <errno.h>\n#include <fnmatch.h>\n"
                                     "#include <limits.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n"
                                     "#include <string.h>\n#include <sys/stat.h>\n#include <unistd.h>\nstatic DWORD last_error;\n"
                                     + "\n".join(pieces) + "\nDWORD GetModuleFileNameA(HMODULE m, LPSTR out, DWORD cap) "
                                     "{ (void)m; return (DWORD)snprintf(out, cap, \"%s\", getenv(\"TEST_GAME_EXE\")); }\n"
                                     "void Sleep(DWORD ms) { usleep(ms * 1000); }\n",   # (host/mods.c waits before it tries a write again)
                                     encoding="utf-8")
        sources.append(str(tmp / "posix.c"))
        flags[1:1] = ["-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")]
    subprocess.run([cc] + flags + sources + [str(ZSTD / f) for f in ZSTD_SOURCES] + ["-o", str(exe)], check=True)


def put(path, data=b""):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
        return
    with tempfile.TemporaryDirectory(prefix="mods-modules-") as tmp:
        tmp = Path(tmp)
        game = tmp / "game"
        (game / "romfs").mkdir(parents=True)   # (a RomFS without a size table: nothing to merge)
        # (Windows: the game folder is the program's own; Linux: host/posix answers GetModuleFileNameA with TEST_GAME_EXE)
        exe = game / ("longshot.exe" if WINDOWS else "longshot")
        build(a.cc, tmp, exe)
        m = game / "mods"
        module = b"NSO0" + bytes(60)   # (made-up bytes: the build's line says what became of it)
        patch = b"PATCH" + b"EOF"
        put(m / "01-built/exefs/subsdk9", module)
        put(m / "02-left-out/exefs/subsdk9", module + b"\1")
        put(m / "02-left-out/exefs/0123456789ABCDEF.ips", patch)
        put(m / "02-left-out/romfs/Example/a.txt", b"made up\n")
        for name in ("main", "SUBSDK0", "main.npdm", "subsdk10", "subsdk9.stub", "readme.txt"):
            put(m / "03-several/exefs" / name, module)
        (m / "03-several/exefs/subsdk1").mkdir()
        (m / "03-several/cheats").mkdir()
        put(m / "04-patch-only/exefs/new.ips", patch)
        put(m / "05-romfs-only/romfs/Example/b.txt", b"made up\n")
        put(m / "06-switched-off/exefs/rtld", module)
        put(m / "07-off-built/exefs/subsdk7", module)
        put(m / "08-off-waiting/exefs/subsdk7", module)
        put(m / "09-not-accepted/exefs/subsdk7", module)
        put(m / "10-accepted-since/exefs/subsdk7", module)
        put(m / "12-edited-on/exefs/subsdk7", module + b"edited")    # (built in as `module`, edited since: on, and off)
        put(m / "13-edited-off/exefs/subsdk7", module + b"edited")
        put(m / "14-patch-edited-off/exefs/p.ips", patch + b"edited")   # (a patch file applied for good, edited since)
        for i in range(10):
            put(m / "11-many/exefs" / ("subsdk%d" % i), module)
        for name in ("main", "sdk", "rtld") + (() if WINDOWS else ("SUBSDK0", "SUBSDK1", "SUBSDK2", "SUBSDK3")):
            put(m / "11-many/exefs" / name, module)
        put(m / "-off-by-name/exefs/subsdk9", module)

        def line(mod, f, data, kind, note=""):
            return "%s\t%s\t%08x\t%s\t%s\n" % (mod, f, fnv32(data), kind, note)
        why = "it changes the game's code while the game runs (MapProcessMemory): not possible in a translated game"
        (game / "exefs_patches.txt").write_text(
            "# made up\n" + line("01-built", "subsdk9", module, "module") +
            line("02-left-out", "0123456789ABCDEF.ips", patch, "code") + line("02-left-out", "subsdk9", module + b"\1", "unsupported", why) +
            line("07-off-built", "subsdk7", module, "module") + line("10-accepted-since", "subsdk7", module, "unaccepted",
                                                                     "not accepted yet: the Mods tab asks first") +
            line("12-edited-on", "subsdk7", module, "module") + line("13-edited-off", "subsdk7", module, "module") +
            line("14-patch-edited-off", "p.ips", patch, "code") +
            line("99-gone", "subsdk7", module, "module"), encoding="utf-8")

        def entry(name, on=True, accept=True):
            h = exefs_patches.code_hash(str(m / name))
            return dict({"id": "local/" + name, "enabled": on}, **({"accepted": h} if accept and h else {}))
        listed = [entry("01-built"), entry("02-left-out"), entry("03-several"), entry("04-patch-only"), entry("05-romfs-only"),
                  entry("06-switched-off", False), entry("07-off-built", False), entry("08-off-waiting", False),
                  entry("09-not-accepted", accept=False), entry("10-accepted-since"), entry("11-many"), entry("12-edited-on"),
                  entry("13-edited-off", False), entry("14-patch-edited-off", False)]
        mods_build.write_lists(game / "mods.json", listed)
        env = dict(os.environ, HOS_MODS=str(m), TEST_ROMFS=str(game / "romfs"), TEST_GAME_EXE=str(exe))
        r = subprocess.run([str(exe)], env=env, cwd=game, capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        out = r.stdout
        mods, builds = {}, {}
        for text in out.splitlines():
            if text.startswith("mod "):
                name, on, detail, note, needs = text[4:].split("|")
                mods[name] = (on == "1", detail, note)
                builds[name] = needs == "1"
        check(set(mods) == {"01-built", "02-left-out", "03-several", "04-patch-only", "05-romfs-only", "06-switched-off",
                            "07-off-built", "08-off-waiting", "09-not-accepted", "10-accepted-since", "11-many", "12-edited-on",
                            "13-edited-off", "14-patch-edited-off"},
              "the mods listed: %s\n%s" % (sorted(mods), out))

        # (a module or patch file built in for good and edited since: the version the build took runs until the next build.
        # On: the mod waits whole for the build; off: its code stays. Never "not built in" while the old version runs)
        changed = "1 of its ExeFS files changed since the build: the version built in then stays in the game until it is built again."
        on, detail, note = mods["12-edited-on"]
        check(on and note.startswith(WAITS) and changed in note and "not built in" not in note and builds["12-edited-on"],
              "an edited built-in module, on: %r %r" % (note, builds["12-edited-on"]))
        on, detail, note = mods["13-edited-off"]
        check(not on and changed in note and "its code (code modules) stays in the game until the next build" in note and
              "not built in" not in note and builds["13-edited-off"], "an edited built-in module, off: %r %r" % (note, builds))
        on, detail, note = mods["14-patch-edited-off"]
        check(not on and changed in note and "its code (ExeFS patches) stays in the game until the next build" in note and
              "not applied while it is off" not in note and builds["14-patch-edited-off"],
              "an edited patch file applied for good, off: %r %r" % (note, builds))
        check("log: mods: 14-patch-edited-off: ExeFS p.ips: edited since the build: the version built in before stays" in out and
              "log: mods: 13-edited-off: ExeFS subsdk7: a code module: edited since the build" in out, "the edited files' log:\n" + out)

        on, detail, note = mods["01-built"]
        check(on and detail == "ExeFS: 1 code module (subsdk9), built into the game." and note == "",
              "a module built in: %r %r" % (detail, note))

        on, detail, note = mods["02-left-out"]
        check("ExeFS: 1 patch file, built into the game." in detail and "ExeFS: 1 code module (subsdk9)." in detail
              and detail.startswith("RomFS: 1 file"), "a module left out beside a patch, its detail: %r" % detail)
        check("1 code module is left out by the build: " + why + "." in note and "Its patch files may do nothing without it." in note
              and "does nothing here" not in note and "cannot be loaded" not in note, "a module left out, its note: %r" % note)

        on, detail, note = mods["03-several"]
        check(detail.startswith("ExeFS: 1 code module (SUBSDK0). ExeFS: replaces the game's main (cannot be loaded).") and
              "Cheats: no file for this game version." in detail, "a module waiting and a replaced main: %r" % detail)
        check(note.startswith(WAITS + "1 code module is not in the game yet: build the game again (Longshot Builder) to build it in. ") and
              "Its replacement of the game's own module cannot be loaded" in note and "does nothing here" not in note,
              "a module waiting and a replaced main, its note: %r" % note)

        for name in ("04-patch-only", "05-romfs-only"):
            on, detail, note = mods[name]
            check("module" not in detail and "module" not in note, "%s speaks of modules: %r %r" % (name, detail, note))
        check(mods["04-patch-only"][2] == WAITS + "1 ExeFS patch file is not in the game yet: build the game again (Longshot Builder) "
                                                  "to apply it.", "a patch only, its note: %r" % mods["04-patch-only"][2])

        on, detail, note = mods["06-switched-off"]
        check(not on and detail == "ExeFS: replaces the game's rtld (cannot be loaded)." and
              note == "Its replacement of the game's own module cannot be loaded: Longshot compiles the game's code ahead of time. "
                      "This mod does nothing here.", "a replaced rtld, switched off: %r %r" % (detail, note))

        on, detail, note = mods["07-off-built"]
        check(not on and detail == "ExeFS: 1 code module (subsdk7), built into the game." and
              note == "Off: its files and cheats are not used, but its code (code modules) stays in the game until the next build "
                      "(Longshot Builder).", "a built-in module switched off: %r %r" % (detail, note))
        on, detail, note = mods["08-off-waiting"]
        check(not on and detail == "ExeFS: 1 code module (subsdk7)." and note == "Its code module is not built in while it is off.",
              "a module switched off before a build: %r %r" % (detail, note))
        on, detail, note = mods["09-not-accepted"]
        check(not on and detail == "ExeFS: 1 code module (subsdk7)." and note.startswith("It changes the game's code. Off until you "
              "accept its warning") and "not in the game yet" not in note and "nothing" not in note,
              "a module whose mod is not accepted: %r %r" % (detail, note))
        on, detail, note = mods["10-accepted-since"]
        check(on and note == WAITS + "1 code module is not in the game yet: build the game again (Longshot Builder) to build it in.",
              "a module the build left out as not accepted, accepted since: %r" % note)

        on, detail, note = mods["11-many"]
        names = detail[detail.index("(") + 1:detail.index(")")]
        more = "" if WINDOWS else " and 4 more"   # (ten names fill the line's room: the rest are counted)
        shown = (names[:-len(more)] if more else names).split(", ")
        every = ["subsdk%d" % i for i in range(10)] + ([] if WINDOWS else ["SUBSDK0", "SUBSDK1", "SUBSDK2", "SUBSDK3"])
        check(detail.startswith("ExeFS: %d code modules (" % len(every)) and names.endswith(more) and len(shown) == 10 and
              len(set(shown)) == 10 and set(shown) <= set(every), "ten modules and more, their names: %r" % detail)
        game_names = detail[detail.index("replaces the game's ") + 20:detail.index(" (cannot be loaded)")]
        check(sorted(game_names.split(", ")) == ["main", "rtld", "sdk"], "the three game modules replaced: %r" % detail)

        logged = sorted(text for text in out.splitlines() if ": a code module: " in text or "replaces the game's own module" in text)
        want = sorted([("01-built", "subsdk9", "built into the game"),
                       ("02-left-out", "subsdk9", "left out by the build: it cannot be built in: " + why),
                       ("03-several", "SUBSDK0", "not in the game yet"), ("03-several", "main", None),
                       ("06-switched-off", "rtld", None),
                       ("07-off-built", "subsdk7", "built into the game: it stays there while its mod is off"),
                       ("08-off-waiting", "subsdk7", "not built in: its mod is off"),
                       ("09-not-accepted", "subsdk7", "not built in: its mod's warning is not accepted"),
                       ("10-accepted-since", "subsdk7", "not in the game yet")])
        for mod, f, said in want:
            start = "log: mods: %s: ExeFS %s: %s" % (mod, f, ("a code module: " + said) if said else "replaces the game's own module")
            check(any(text.startswith(start) for text in logged), "no log line %r in:\n%s" % (start, "\n".join(logged)))
        check(sum(text.startswith("log: mods: 11-many: ") for text in logged) == (13 if WINDOWS else 17), "a log line a module of 11-many")
        check("log: mods: 4 ExeFS files (patch files and code modules) built into the game belong to mods that are off or gone" in out,
              "the built-in modules of a mod switched off and of a gone mod are not counted as staying until a build:\n" + out)
        check("-off-by-name: ExeFS" not in out, "a mod off by its name was looked into")
    print("PASS: code modules on the Mods tab and in the log by the build's list: built in, left out with why, waiting, off, "
          "not accepted, accepted since, stays until a build, a replaced main/rtld cannot be loaded, many names counted")


if __name__ == "__main__":
    main()
