"""Game-free: a mod's code modules (host/mods.c exefs_module, exefs_status, mod_text). A mod made for the console or an emulator
may ship a compiled code module in its exefs folder (subsdk0 to subsdk9, or the game's main, rtld or sdk replaced whole).
Longshot compiles the game's code ahead of time and runs no module, so such a module does nothing; before, the mod was
listed and that part was silently left out. Now the log names each module and the Mods tab's two lines say it is not loaded.

host/mods.c as it is (with host/zs.c, host/restbl.c and zstd's decoder) over made-up folders, no game data: Windows' own file
calls on Windows, host/posix's on Linux. Checks:

- a mod with only a module: listed, its lines name the module, say it is not loaded and that the mod does nothing here;
- a module beside a built patch file and RomFS files: both counted, the note says the patches may do nothing without it;
- module names in any case, two at once; main.npdm, subsdk10, subsdk9.stub, a folder named subsdk1 and a text file are
  not modules; a mod with cheats is not said to do nothing;
- a patch-only mod and a RomFS-only mod say nothing of modules; a mod switched off keeps the note;
- one log line per module, naming the mod and the file.

python -I -B tests/test_mods_modules.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
WINDOWS = os.name == "nt"

# (Linux: host/posix's file calls, cut out of win32_posix.c as tests/test_mods_size_table.py does)
POSIX_PIECES = ["static DWORD error_of(int e) {", "static void slashes(char *dst, size_t cap, const char *src) {",
                "DWORD GetFileAttributesA(LPCSTR name) {", "static BOOL find_next(HFind *f, WIN32_FIND_DATAA *fd) {",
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
const char *hos_options_file(void) { return ""; }   /* (host/options_path.c: no settings file, so mods.json is the game folder's) */
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
int main(void) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    const char *name, *detail, *note;
    int on;
    for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++) printf("mod %s|%d|%s|%s\n", name, on, detail, note);
    return 0;
}
'''

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n")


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
    sources = [str(src / "mods.c"), str(src / "zs.c"), str(ROOT / "host/restbl.c"), str(ROOT / "host/mods_list.c"), str(tmp / "main.c")]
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
        module = b"NSO0" + bytes(60)   # (made-up bytes: only the file's name makes it a module)
        put(m / "01-module-only/exefs/subsdk9", module)
        patch = b"PATCH" + b"EOF"
        put(m / "02-module-and-patch/exefs/subsdk9", module)
        put(m / "02-module-and-patch/exefs/0123456789ABCDEF.ips", patch)
        put(m / "02-module-and-patch/romfs/Example/a.txt", b"made up\n")
        for name in ("main", "SUBSDK0", "main.npdm", "subsdk10", "subsdk9.stub", "readme.txt"):
            put(m / "03-several/exefs" / name, module)
        (m / "03-several/exefs/subsdk1").mkdir()
        (m / "03-several/cheats").mkdir()
        put(m / "04-patch-only/exefs/new.ips", patch)
        put(m / "05-romfs-only/romfs/Example/b.txt", b"made up\n")
        put(m / "06-switched-off/exefs/rtld", module)
        put(m / "-off-by-name/exefs/subsdk9", module)
        (game / "exefs_patches.txt").write_text("# made up\n02-module-and-patch\t0123456789ABCDEF.ips\t%08x\tcode\t\n" % fnv32(patch),
                                                encoding="utf-8")
        (game / "longshot_mods.txt").write_text("off 06-switched-off\n", encoding="utf-8")
        env = dict(os.environ, HOS_MODS=str(m), TEST_ROMFS=str(game / "romfs"), TEST_GAME_EXE=str(exe))
        r = subprocess.run([str(exe)], env=env, cwd=game, capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        out = r.stdout
        mods = {}
        for line in out.splitlines():
            if line.startswith("mod "):
                name, on, detail, note = line[4:].split("|")
                mods[name] = (on == "1", detail, note)
        check(set(mods) == {"01-module-only", "02-module-and-patch", "03-several", "04-patch-only", "05-romfs-only",
                            "06-switched-off"}, "the mods listed: %s\n%s" % (sorted(mods), out))

        on, detail, note = mods["01-module-only"]
        check(on and detail == "ExeFS: a code module (subsdk9).", "a module only, its detail: %r" % detail)
        check(note == "Its code module (subsdk9) is not loaded: Longshot cannot run code modules, only ExeFS patch files. "
                      "This mod does nothing here.", "a module only, its note: %r" % note)

        on, detail, note = mods["02-module-and-patch"]
        check("ExeFS: 1 patch file, built into the game." in detail and "ExeFS: a code module (subsdk9)." in detail
              and detail.startswith("RomFS: 1 file"), "a module and a patch, its detail: %r" % detail)
        check("Its code module (subsdk9) is not loaded" in note and "Its patch files may do nothing without it." in note
              and "does nothing here" not in note, "a module and a patch, its note: %r" % note)

        on, detail, note = mods["03-several"]
        names = detail[detail.index("(") + 1:detail.index(")")].split(", ") if "(" in detail else []
        check(detail.startswith("ExeFS: code modules (") and sorted(names) == ["SUBSDK0", "main"],
              "two modules, the rest not: %r" % detail)
        check("Cheats: no file for this game version." in detail, "two modules, its cheats folder: %r" % detail)
        check(note.startswith("Its code modules (") and ") are not loaded: Longshot cannot run code modules" in note
              and "does nothing here" not in note and "without" not in note, "two modules, its note: %r" % note)

        for name in ("04-patch-only", "05-romfs-only"):
            on, detail, note = mods[name]
            check("module" not in detail and "module" not in note, "%s speaks of modules: %r %r" % (name, detail, note))
        check(mods["04-patch-only"][2] == "1 ExeFS patch file is not in the game yet: build the game again (Longshot Builder) to "
                                          "apply it.", "a patch only, its note: %r" % mods["04-patch-only"][2])

        on, detail, note = mods["06-switched-off"]
        check(not on and detail == "ExeFS: a code module (rtld)." and "Its code module (rtld) is not loaded" in note,
              "a mod switched off: %r %r" % (detail, note))

        logged = sorted(line for line in out.splitlines() if "a code module: not loaded" in line)
        want = sorted("log: mods: %s: ExeFS %s: a code module: not loaded" % (mod, f)
                      for mod, f in (("01-module-only", "subsdk9"), ("02-module-and-patch", "subsdk9"), ("03-several", "main"),
                                     ("03-several", "SUBSDK0"), ("06-switched-off", "rtld")))
        check(len(logged) == len(want) and all(line.startswith(w) for line, w in zip(logged, want)),
              "the log's module lines:\n%s" % "\n".join(logged))
        check("-off-by-name: ExeFS" not in out, "a mod off by its name was looked into")
    print("PASS: code modules: named in the log and on the Mods tab (one, several, beside patches, switched off); main.npdm, "
          "subsdk10, .stub, a folder and a text file are not modules; patch-only and RomFS-only mods unchanged")


if __name__ == "__main__":
    main()
