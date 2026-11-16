"""Game-free: the mods' ExeFS patches switched at a start, the game's side (host/mod_switch.c, host/mods.c's switches).

The build translates the code a mod's patches change both ways and writes a table of the switches, their patch files
and every byte they write (nx2/exefs_switch.py tables: a64_switch.c). At a start the host tells mods.c which patch
files are behind a switch, sets each switch as its mod is switched, and writes the game's memory to match, before the
game's code runs. Here: host/mods.c and host/mod_switch.c as they are, the table made by exefs_switch.tables() from a
made-up plan, made-up mods on disk and 4 KiB of made-up memory that starts as image.bin has it (every switch on).

The plan: A (on at the build), B (off at the build: built in too; it writes one of A's bytes, lower in the list), C (on;
its file is edited after the build), D (two files, one edited after the build), and X, a mod built in as before whose
patch writes one of A's bytes and wins it. Checks:

- the first start (A on, B off): hos_patch_on is 1, 0, 0, 0; the memory is the game's bytes with A's and X's, B's
  left out; C's and D's switches stay off (the code in the game is not these files') and the Mods tab says their
  files wait for a build; B's lines say neither that its patches stay in the game nor that they wait;
- B switched on and A off (longshot_mods.txt): the next start has B's bytes and the game's own where A wrote;
- A's folder renamed: its switch is still its (the file's name and bytes are what the code was made from);
- every byte is what exefs_switch.Sets.byte gives for the state, and bytes no switch writes are never touched.

python -I -B tests/test_mods_switch.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import exefs_patches as ep  # noqa: E402
import exefs_switch as sw  # noqa: E402

ZSTD = ROOT / "third_party/zstd/lib"
ZSTD_SOURCES = ["common/debug.c", "common/entropy_common.c", "common/error_private.c", "common/fse_decompress.c",
                "common/xxhash.c", "common/zstd_common.c", "decompress/huf_decompress.c", "decompress/zstd_ddict.c",
                "decompress/zstd_decompress.c", "decompress/zstd_decompress_block.c"]
WINDOWS = os.name == "nt"
BASE, SIZE = 0x80000000, 0x1000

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
uint8_t test_mem[%(size)d];
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
int64_t hos_now_ns(void) { return 0; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
void hos_patch_switch_offer(void);
void hos_patch_switch_apply(void);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
extern const uint32_t hos_patch_count;
extern uint8_t hos_patch_on[];
static const struct { unsigned at; unsigned char byte; } image[] = {%(image)s};   /* (image.bin: every switch on) */
int main(void) {
    hos_romfs_dir = getenv("TEST_ROMFS");
    for (size_t i = 0; i < sizeof image / sizeof *image; i++) test_mem[image[i].at] = image[i].byte;
    hos_patch_switch_offer();   /* (as host/hos_main.c: before and after hos_mods_init) */
    hos_mods_init(NULL);
    hos_patch_switch_apply();
    for (unsigned k = 0; k < hos_patch_count; k++) printf("on %%u %%d\n", k, hos_patch_on[k]);
    for (unsigned a = 0; a < sizeof test_mem; a++)
        if (test_mem[a]) printf("mem %%x %%x\n", a, test_mem[a]);
    const char *name, *detail, *note;
    int on;
    for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++) printf("mod %%s|%%d|%%s|%%s\n", name, on, detail, note);
    return 0;
}
'''

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "extern uint8_t test_mem[%d];\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) {\n"
         "    return a >= %#xull && n <= %#xull - (a - %#xull) ? (void *)(test_mem + (a - %#xull)) : NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n" % (SIZE, BASE, SIZE, BASE, BASE))


def check(cond, what):
    if not cond:
        raise SystemExit("test_mods_switch: FAIL: " + what)


def block(text, marker):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def build(cc, tmp, exe, tables, image):
    src = tmp / "src"
    src.mkdir()
    for f in ("mods.c", "mod_switch.c", "zs.c"):   # (beside a hos.h of the test's: the log, and the made-up memory)
        (src / f).write_bytes((ROOT / "host" / f).read_bytes())
    (src / "hos.h").write_text(HOS_H, encoding="utf-8")
    (tmp / "main.c").write_text(MAIN % {"size": SIZE, "image": ", ".join("{%#x, %d}" % x for x in sorted(image.items()))},
                                encoding="utf-8")
    (tmp / "tables.c").write_text("#include <stdint.h>\n" + tables, encoding="utf-8")
    sources = [str(src / "mods.c"), str(src / "mod_switch.c"), str(src / "zs.c"), str(ROOT / "host/restbl.c"),
               str(tmp / "tables.c"), str(tmp / "main.c")]
    flags = ["-std=gnu11", "-DZSTD_DISABLE_ASM", "-DZSTD_LEGACY_SUPPORT=0", "-DZSTD_MULTITHREAD=0", "-Wno-comment",
             "-I", str(ROOT / "host"), "-I", str(ZSTD)]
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
                                     "{ (void)m; return (DWORD)snprintf(out, cap, \"%s\", getenv(\"TEST_GAME_EXE\")); }\n",
                                     encoding="utf-8")
        sources.append(str(tmp / "posix.c"))
        flags[1:1] = ["-D_GNU_SOURCE", "-I", str(ROOT / "host/posix")]
    subprocess.run([cc] + flags + sources + [str(ZSTD / f) for f in ZSTD_SOURCES] + ["-o", str(exe)], check=True)


def put(path, data=b""):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)


class FakeMain:
    """What exefs_switch.Sets reads of the lift's main after exefs_patches.apply"""
    name = "main"
    base = BASE
    segments = [(0, 0x800, ".text"), (0x800, 0x400, ".rodata"), (0xC00, 0x400, ".data")]


class Start:
    """one start of the fixture: the switches, the memory, the mods' lines, the log"""

    def __init__(self, exe, game):
        env = dict(os.environ, HOS_MODS=str(game / "mods"), TEST_ROMFS=str(game / "romfs"), TEST_GAME_EXE=str(exe))
        r = subprocess.run([str(exe)], env=env, cwd=game, capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "the fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        self.out = r.stdout
        self.on, self.mem, self.mods = [], {}, {}
        self.log = [line[5:] for line in self.out.splitlines() if line.startswith("log: ")]
        for line in self.out.splitlines():
            if line.startswith("on "):
                self.on.append(int(line.split()[2]))
            elif line.startswith("mem "):
                self.mem[int(line.split()[1], 16)] = int(line.split()[2], 16)
            elif line.startswith("mod "):
                name, on, detail, note = line[4:].split("|")
                self.mods[name] = (on == "1", detail, note)

    def logged(self, text):
        return any(text in line for line in self.log)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
        return
    with tempfile.TemporaryDirectory(prefix="mods-switch-") as tmp:
        tmp = Path(tmp)
        game = tmp / "game"
        (game / "romfs").mkdir(parents=True)
        m = game / "mods"
        raw = {name: b"PATCH made up " + name.encode() + b"EOF" for name in ("a", "b", "c", "d1", "d2", "x")}
        put(m / "01-a/exefs/a.ips", raw["a"])
        put(m / "02-b/exefs/b.ips", raw["b"])
        put(m / "03-c/exefs/c.pchtxt", raw["c"] + b" edited since the build")
        put(m / "04-d/exefs/d1.ips", raw["d1"])
        put(m / "04-d/exefs/d2.ips", raw["d2"] + b" edited since the build")
        put(m / "05-x/exefs/x.ips", raw["x"])

        def entry(mod, f, key, on, switch, writes):
            return {"mod": mod, "file": f, "hash": "%08x" % ep.fnv32(raw[key]), "kind": "code", "note": "", "on": on,
                    "switch": switch, "writes": [list(w) for w in writes]}
        files = [entry("01-a", "a.ips", "a", True, 0, [(0x10, 0xA1), (0x11, 0xA2), (0x20, 0xA3)]),
                 entry("02-b", "b.ips", "b", False, 1, [(0x11, 0xB1), (0x30, 0xB2), (0x900, 0xB3)]),   # (0x900: a byte of data)
                 entry("03-c", "c.pchtxt", "c", True, 2, [(0x40, 0xC1)]),
                 entry("04-d", "d1.ips", "d1", True, 3, [(0x60, 0xD1)]),
                 entry("04-d", "d2.ips", "d2", True, 3, [(0x61, 0xD2)]),
                 entry("05-x", "x.ips", "x", True, None, [(0x20, 0xF1), (0x50, 0xF2)])]
        main_ = FakeMain()
        main_.exefs_files = files
        main_.exefs_game = {0x10: 1, 0x11: 2, 0x20: 3, 0x30: 4, 0x40: 5, 0x50: 6, 0x60: 7, 0x61: 8, 0x900: 9}
        sets = sw.Sets(main_)
        switch = sw.Switch(sets)
        image = dict(main_.exefs_game)   # (image.bin: the game's bytes with every file's, in the list's order)
        for f in files:
            image.update(dict(f["writes"]))
        exe = game / ("longshot.exe" if WINDOWS else "longshot")
        build(a.cc, tmp, exe, sw.tables(switch), image)
        ep.write_list(files, str(game / "exefs_patches.txt"))   # (the mods that were on, as the build lists them)
        (game / "longshot_mods.txt").write_text("on 01-a\noff 02-b\n", encoding="utf-8")

        def want(on):
            """the memory with these switches on: every place a switch writes by Sets.byte, the others as image.bin"""
            off = frozenset(k for k in range(len(sets.sets)) if k not in on)
            mem = dict(image)
            mem.update({x - BASE: sets.byte(x, off) for x in sets.at})
            return mem

        # ---- the first start: A on, B off; C's and D's files are not the ones the code was made from
        s = Start(exe, game)
        check(s.on == [1, 0, 0, 0], "the switches at the first start: %r\n%s" % (s.on, s.out))
        check(s.mem == want({0}) and s.mem[0x10] == 0xA1 and s.mem[0x11] == 0xA2 and s.mem[0x20] == 0xF1 and s.mem[0x30] == 4
              and s.mem[0x40] == 5 and s.mem[0x50] == 0xF2 and s.mem[0x60] == 7 and s.mem[0x900] == 9,
              "the memory at the first start: %r, not %r" % (s.mem, want({0})))
        on, detail, note = s.mods["01-a"]
        check(on and detail == "ExeFS: 1 patch file, built into the game." and not note, "A's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["02-b"]
        check(not on and detail == "ExeFS: 1 patch file, built into the game." and not note, "B's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["03-c"]
        check(on and note.startswith("1 ExeFS patch file is not in the game yet"), "C's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["04-d"]
        check(on and note.startswith("2 ExeFS patch files are not in the game yet"), "D's lines: %r %r" % (detail, note))
        check(s.logged("04-d: 1 of its 2 ExeFS patch files are as built: its patches are off until the game is built again"),
              "the log's line for a switch with an edited file:\n" + s.out)
        check(s.logged("01-a: its ExeFS patches are on at this start") and s.logged("02-b: its ExeFS patches are off at this start")
              and s.logged("ExeFS patches: 1 of 4 switched mods on") and s.logged("02-b: ExeFS b.ips: built into the game, switched with its mod"),
              "the log's lines for the switches:\n" + s.out)

        # ---- B switched on, A off: the next start, no build
        (game / "longshot_mods.txt").write_text("off 01-a\non 02-b\n", encoding="utf-8")
        s = Start(exe, game)
        check(s.on == [0, 1, 0, 0] and s.mem == want({1}) and s.mem[0x10] == 1 and s.mem[0x11] == 0xB1 and s.mem[0x20] == 0xF1
              and s.mem[0x30] == 0xB2 and s.mem[0x900] == 0xB3, "B on and A off: %r %r, not %r" % (s.on, s.mem, want({1})))
        check(not s.mods["01-a"][2] and not s.mods["02-b"][2], "B on and A off: the notes: %r %r" % (s.mods["01-a"], s.mods["02-b"]))

        # ---- both on (B is lower in the list: its byte at 0x11); A's folder renamed
        (m / "01-a").rename(m / "09-renamed")
        (game / "longshot_mods.txt").write_text("on 02-b\n", encoding="utf-8")
        s = Start(exe, game)
        check(s.on == [1, 1, 0, 0] and s.mem == want({0, 1}) and s.mem[0x11] == 0xB1 and s.mem[0x10] == 0xA1,
              "A renamed, and B: %r %r, not %r" % (s.on, s.mem, want({0, 1})))
    print("PASS: the switches at a start: set as the mods are switched (a mod off at the build too, a renamed one), the memory "
          "written to match in the list's order, a switch off while its files are not the build's")


if __name__ == "__main__":
    main()
