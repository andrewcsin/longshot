"""Game-free: the mods' ExeFS patches switched at a start, the game's side (host/mod_switch.c, host/mods.c's switches).

The build translates the code a mod's patches change both ways and writes a table of what became of each switch of its
plan and every byte the switches write (nx2/exefs_switch.py tables: a64_switch.c); which patch file is of which switch
is in the build's list (exefs_patches.txt, "code+switch<n>"), which every build writes again while the translated game
may be kept. At a start the host sets each switch as its mod is switched and writes the game's memory to match, before
the game's code runs. Here: host/mods.c and host/mod_switch.c as they are, the table made by exefs_switch.tables() and
the list by exefs_patches.write_list() from a made-up plan, made-up mods on disk and 4 KiB of made-up memory that
starts as image.bin has it (every switch on).

The plan: A (on at the build), B (off at the build: built in too; it writes one of A's bytes, lower in the list, and one
byte outside the made-up memory), C (on; its file is edited after the build), D (two files, one edited after the
build), E (off at the build and left out for good by the lift: the cap), G (built in for good as applied, over one of
B's bytes), S1 (off, two files) and S2 (on) that ship the same file, and X, a mod with no switch whose patch writes one
of A's bytes and wins it. Checks:

- the first start: hos_patch_on is 1 for A and S2 alone; the memory is the game's bytes with A's, S2's, G's and X's;
  E's byte is set back to the game's; C's and D's switches stay off (the code in the game is not these files') and the
  Mods tab says their files wait for a build; B's lines say neither that its patches stay in the game nor that they
  wait; S2's one file is its own switch's, not counted for S1's (the review's finding 6); a byte outside the game's
  memory is left and said; hos_mod_build (the Mods tab's "needs a build") for each mod as switched and switched the other
  way: a switched mod's code needs none either way, C, D and E need one to be on with their code, X and G to be off without it;
- A's file saved again with other bytes, then a build that keeps the translated game (the same table, a new list):
  A's switch is on (finding 1: with the names and hashes in the table it stayed off for good);
- B switched on and A off (mods.json): the next start has B's bytes and the game's own where A wrote;
- A's folder renamed: its switch is still its (the file's name and bytes are what the code was made from);
- S2's folder deleted: its switch is off, its byte the game's, and the log does not say its code stays in the game
  (finding 7);
- every byte is what exefs_switch.Sets.byte gives for the state, and bytes no switch writes are never touched.

python -I -B tests/test_mods_switch.py [--cc gcc]
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import mods_build  # noqa: E402  (what a build of host/mods.c links beside it)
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
uint8_t test_mem[%(size)d];
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
int64_t hos_now_ns(void) { return 0; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
const char *hos_romfs_dir;
const char *hos_options_file(void) { return ""; }   /* (host/options_path.c: no settings file, so mods.json is the game folder's) */
void hos_mods_init(const char *image_path);
void hos_patch_switch_offer(void);
void hos_patch_switch_apply(void);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
void hos_mod_edit(int i, int op);
int hos_mod_build(int i);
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
    for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++)
        printf("mod %%s|%%d|%%s|%%s|%%d\n", name, on, detail, note, hos_mod_build(i));
    if (getenv("TEST_FLIP"))   /* (each mod switched the other way, as the Mods tab would, and back: whether its code then waits) */
        for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++) {
            hos_mod_edit(i, !on);
            printf("flip %%s|%%d\n", name, hos_mod_build(i));
            hos_mod_edit(i, on);
        }
    return 0;
}
'''

# (hos_guest_range as host/hos.h has it, over the made-up memory: NULL unless every byte lies in it)
HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "#define HOS_WRITTEN(p, n) ((void)0)\n"
         "extern uint8_t test_mem[%d];\n"
         "static inline void *hos_guest_range(uint64_t a, uint64_t n) {\n"
         "    return a >= %#xull && a - %#xull < %#xull && n <= %#xull - (a - %#xull) ? (void *)(test_mem + (a - %#xull)) : NULL; }\n"
         "int hos_regions(uint64_t (*out)[2], int cap);\nint64_t hos_now_ns(void);\n" % (SIZE, BASE, BASE, SIZE, SIZE, BASE, BASE))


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
    sources = [str(src / "mods.c"), str(src / "mod_switch.c"), str(src / "zs.c"), *mods_build.copy_host(ROOT / "host", src), *mods_build.pure(ROOT / "host"),
               str(ROOT / "host/restbl.c"), str(ROOT / "host/mods_list.c"), str(tmp / "tables.c"), str(tmp / "main.c")]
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
                                     "{ (void)m; return (DWORD)snprintf(out, cap, \"%s\", getenv(\"TEST_GAME_EXE\")); }\n"
                                     "void Sleep(DWORD ms) { usleep(ms * 1000); }   /* (host/mods.c waits before it tries a write again) */\n",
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

    def __init__(self, exe, game, flip=False):
        env = dict(os.environ, HOS_MODS=str(game / "mods"), TEST_ROMFS=str(game / "romfs"), TEST_GAME_EXE=str(exe))
        if flip:   # (the fixture switches each mod and back, which writes mods.json: kept as it was for the next start)
            env["TEST_FLIP"] = "1"
            kept = (game / "mods.json").read_bytes()
        r = subprocess.run([str(exe)], env=env, cwd=game, capture_output=True, text=True, timeout=60)
        if flip:
            (game / "mods.json").write_bytes(kept)
        check(r.returncode == 0, "the fixture failed (exit %d)\n%s%s" % (r.returncode, r.stdout, r.stderr))
        self.out = r.stdout
        self.on, self.mem, self.mods = [], {}, {}
        self.build, self.flip = {}, {}   # (hos_mod_build: as the mod is switched, and switched the other way)
        self.log = [line[5:] for line in self.out.splitlines() if line.startswith("log: ")]
        for line in self.out.splitlines():
            if line.startswith("on "):
                self.on.append(int(line.split()[2]))
            elif line.startswith("mem "):
                self.mem[int(line.split()[1], 16)] = int(line.split()[2], 16)
            elif line.startswith("mod "):
                name, on, detail, note, build = line[4:].split("|")
                self.mods[name] = (on == "1", detail, note)
                self.build[name] = build == "1"
            elif line.startswith("flip "):
                name, build = line[5:].split("|")
                self.flip[name] = build == "1"

    def logged(self, text):
        return any(text in line for line in self.log)


BUILT = "ExeFS: 1 patch file, built into the game."
STATE = "on 01-a\noff 02-b\non 03-c\non 04-d\non 05-x\noff 06-e\non 07-g\noff 08-s1\non 09-s2\n"   # (the list's order)


def write_state(game, text):
    """mods.json in the game folder (the list host/mods.c reads, with no settings file: host/mods_list.c) from "on <name>" /
    "off <name>" lines, in their order"""
    mods = [{"id": "local/" + name, "enabled": how == "on"} for how, name in (line.split(" ", 1) for line in text.splitlines())]
    for entry in mods:   # (each mod's code as it is now accepted: the Mods tab's warning, which host/mods.c checks first)
        code = ep.code_hash(str(game / "mods" / entry["id"][len("local/"):]))
        if code:
            entry["accepted"] = code
    mods_build.write_lists(game / "mods.json", mods)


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
        raw = {name: b"PATCH made up " + name.encode() + b"EOF" for name in ("a", "b", "c", "d1", "d2", "x", "e", "g", "same", "more")}
        put(m / "01-a/exefs/a.ips", raw["a"])
        put(m / "02-b/exefs/b.ips", raw["b"])
        put(m / "03-c/exefs/c.pchtxt", raw["c"] + b" edited since the build")
        put(m / "04-d/exefs/d1.ips", raw["d1"])
        put(m / "04-d/exefs/d2.ips", raw["d2"] + b" edited since the build")
        put(m / "05-x/exefs/x.ips", raw["x"])
        put(m / "06-e/exefs/e.ips", raw["e"])
        put(m / "07-g/exefs/g.ips", raw["g"])
        put(m / "08-s1/exefs/same.ips", raw["same"])   # (two mods that ship the same file)
        put(m / "08-s1/exefs/more.ips", raw["more"])
        put(m / "09-s2/exefs/same.ips", raw["same"])

        def entry(mod, f, key, on, switch, writes):
            return {"mod": mod, "file": f, "hash": "%08x" % ep.fnv32(raw[key]), "kind": "code", "note": "", "on": on,
                    "switch": switch, "writes": [list(w) for w in writes]}
        files = [entry("01-a", "a.ips", "a", True, 0, [(0x10, 0xA1), (0x11, 0xA2), (0x20, 0xA3)]),
                 # (0x900: a byte of data; 0x2000: outside the made-up memory)
                 entry("02-b", "b.ips", "b", False, 1, [(0x11, 0xB1), (0x30, 0xB2), (0x900, 0xB3), (0x2000, 0xB4)]),
                 entry("03-c", "c.pchtxt", "c", True, 2, [(0x40, 0xC1)]),
                 entry("04-d", "d1.ips", "d1", True, 3, [(0x60, 0xD1)]),
                 entry("04-d", "d2.ips", "d2", True, 3, [(0x61, 0xD2)]),
                 dict(entry("05-x", "x.ips", "x", True, None, [(0x20, 0xF1), (0x50, 0xF2)]),
                      order=[["over", 0]]),   # (as exefs_patches.overlaps marks it: lower than A's switch, where both write)
                 entry("06-e", "e.ips", "e", False, 4, [(0x70, 0xE1)]),
                 entry("07-g", "g.ips", "g", True, 5, [(0x30, 0x91)]),
                 entry("08-s1", "more.ips", "more", False, 6, [(0x90, 0x61)]),
                 entry("08-s1", "same.ips", "same", False, 6, [(0x91, 0x62)]),
                 entry("09-s2", "same.ips", "same", True, 7, [(0x92, 0x71)])]
        main_ = FakeMain()
        main_.exefs_files = files
        main_.exefs_game = {0x10: 1, 0x11: 2, 0x20: 3, 0x30: 4, 0x40: 5, 0x50: 6, 0x60: 7, 0x61: 8, 0x70: 10, 0x90: 11, 0x91: 12,
                            0x92: 13, 0x900: 9, 0x2000: 14}
        sets = sw.Sets(main_)
        sets.state[4], sets.state[5] = "off", "on"   # (what the lift's cap makes of E and G: left out, built in for good)
        switch = sw.Switch(sets)
        image = dict(main_.exefs_game)   # (image.bin: the game's bytes with every file's, in the list's order)
        for f in files:
            image.update(dict(f["writes"]))
        del image[0x2000]
        exe = game / ("longshot.exe" if WINDOWS else "longshot")
        tables = sw.tables(switch)
        check("a.ips" not in tables and "01-a" not in tables and files[0]["hash"] not in tables.lower(),
              "the table names a mod, a file or a hash: the lift's key does not cover them\n" + tables[:400])
        build(a.cc, tmp, exe, tables, image)
        ep.write_list(files, str(game / "exefs_patches.txt"))   # (as the build lists them: with each file's switch)
        write_state(game, STATE)
        # (the build reads the same mods.json: its order and switches are the plan's above, an off mod listed too)
        listed = [(n, on) for n, _, on in ep.ordered(ep.find_mods(str(m)), str(game / "mods.json"))]
        planned = list(dict.fromkeys((f["mod"], f["on"]) for f in files))
        check(listed == planned, "the build's reading of mods.json is not the plan's: %r, not %r" % (listed, planned))
        live = {0: 0, 1: 1, 2: 2, 3: 3, 6: 4, 7: 5}   # (the plan's numbers of the live switches -> their bytes)

        def want(on):
            """the memory with these switches (plan numbers) on: every place a switch writes by Sets.byte, the others as
            image.bin"""
            off = frozenset(k for k in range(len(sets.sets)) if k not in on and sets.state[k] != "on")
            mem = dict(image)
            mem.update({x - BASE: sets.byte(x, off) for x in sets.at if x - BASE < SIZE})
            return mem

        def bytes_on(on):
            return [int(k in on) for k in sorted(live, key=live.get)]

        # ---- the first start: A and S2 on, B and S1 off, E left out; C's and D's files are not the ones the code was made from
        s = Start(exe, game, flip=True)
        check(s.on == bytes_on({0, 7}), "the switches at the first start: %r\n%s" % (s.on, s.out))
        check(s.mem == want({0, 7}) and s.mem[0x10] == 0xA1 and s.mem[0x11] == 0xA2 and s.mem[0x20] == 0xF1 and s.mem[0x30] == 0x91
              and s.mem[0x40] == 5 and s.mem[0x50] == 0xF2 and s.mem[0x60] == 7 and s.mem[0x900] == 9 and s.mem[0x70] == 10
              and s.mem[0x92] == 0x71 and s.mem[0x91] == 12,
              "the memory at the first start: %r, not %r" % (s.mem, want({0, 7})))
        on, detail, note = s.mods["01-a"]
        check(on and detail == BUILT and not note, "A's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["02-b"]
        check(not on and detail == BUILT and not note, "B's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["03-c"]
        # (on, with a file the build did not take: held back whole until a build, Modding API spec 8.4)
        check(on and note.startswith("Waits for a build: ") and "1 ExeFS patch file is not in the game yet" in note,
              "C's lines: %r %r" % (detail, note))
        on, detail, note = s.mods["04-d"]
        check(on and note.startswith("Waits for a build: ") and "2 ExeFS patch files are not in the game yet" in note,
              "D's lines: %r %r" % (detail, note))
        check(s.logged("04-d: 1 of its 2 ExeFS patch files are as built: its patches are off until the game is built again"),
              "the log's line for a switch with an edited file:\n" + s.out)
        on, detail, note = s.mods["06-e"]
        check(not on and note == "Its ExeFS patches are not applied while it is off." and "built into the game" not in detail
              and s.logged("06-e: ExeFS e.ips: left out of the game"), "E, left out for good: %r %r\n%s" % (detail, note, s.out))
        on, detail, note = s.mods["07-g"]
        check(on and detail == BUILT and not note, "G, built in for good: %r %r" % (detail, note))
        # (finding 6: S2's one file is S2's own switch's, though S1 ships a file of the same name and bytes)
        on, detail, note = s.mods["09-s2"]
        check(on and detail == BUILT and not note and not s.logged("09-s2: 1 of its"), "S2's lines: %r %r\n%s" % (detail, note, s.out))
        on, detail, note = s.mods["08-s1"]
        check(not on and detail == "ExeFS: 2 patch files, built into the game." and not note, "S1's lines: %r %r" % (detail, note))
        check(s.logged("01-a: its ExeFS patches are on at this start") and s.logged("02-b: its ExeFS patches are off at this start")
              and s.logged("ExeFS patches: 2 of 6 switched mods on") and s.logged("02-b: ExeFS b.ips: built into the game, switched with its mod")
              and s.logged("(some lie outside the game's memory: left)"), "the log's lines for the switches:\n" + s.out)
        check(not s.logged("belong to mods that are off or gone"), "the log says code stays in the game:\n" + s.out)
        # (hos_mod_build, the menu's "needs a build": a switched mod's code goes with a restart, either way; a mod whose files
        # are not the build's (C, D) or that was left out (E) needs one to be on with its code; a mod built in for good (X, G)
        # needs one to be off without it. Switched off, C and D need none: their code never went in)
        builds = {"01-a": (False, False), "02-b": (False, False), "03-c": (True, False), "04-d": (True, False),
                  "05-x": (False, True), "06-e": (False, True), "07-g": (False, True), "08-s1": (False, False),
                  "09-s2": (False, False)}
        check({n: (s.build[n], s.flip[n]) for n in builds} == builds,
              "hos_mod_build (as switched, switched the other way): %r, not %r"
              % ({n: (s.build.get(n), s.flip.get(n)) for n in builds}, builds))

        # ---- finding 1: A's file saved again (other bytes, the same writes), then a build that keeps the translated game:
        # the same table, the list written again with the file's new hash
        put(m / "01-a/exefs/a.ips", raw["a"] + b" saved again")
        s = Start(exe, game)
        # (its code changed since it was accepted: off, and the Mods tab asks again; phase B's rule, before the switch's)
        check(s.on == bytes_on({7}) and not s.mods["01-a"][0] and "Its code has changed since you accepted it" in s.mods["01-a"][2],
              "A's file saved again, before a build: %r %r" % (s.on, s.mods["01-a"]))
        write_state(game, STATE)   # (accepted again)
        s = Start(exe, game)
        check(s.on == bytes_on({7}) and s.mods["01-a"][2].startswith("Waits for a build: ") and
              "1 ExeFS patch file is not in the game yet" in s.mods["01-a"][2],
              "A's file saved again and accepted, before a build: %r %r" % (s.on, s.mods["01-a"]))
        files[0]["hash"] = "%08x" % ep.fnv32(raw["a"] + b" saved again")
        ep.write_list(files, str(game / "exefs_patches.txt"))
        s = Start(exe, game)
        check(s.on == bytes_on({0, 7}) and s.mem == want({0, 7}) and s.mods["01-a"] == (True, BUILT, ""),
              "A's file saved again and the game built again with the translation kept: its switch is %r, its lines %r"
              % (s.on, s.mods["01-a"]))

        # ---- B switched on, A off: the next start, no build
        write_state(game, STATE.replace("on 01-a", "off 01-a").replace("off 02-b", "on 02-b"))
        s = Start(exe, game)
        check(s.on == bytes_on({1, 7}) and s.mem == want({1, 7}) and s.mem[0x10] == 1 and s.mem[0x11] == 0xB1 and s.mem[0x20] == 0xF1
              and s.mem[0x30] == 0x91 and s.mem[0x900] == 0xB3, "B on and A off: %r %r, not %r" % (s.on, s.mem, want({1, 7})))
        check(not s.mods["01-a"][2] and not s.mods["02-b"][2], "B on and A off: the notes: %r %r" % (s.mods["01-a"], s.mods["02-b"]))

        # ---- review point 3 (spec 5.4): A and B both on, B above A in the list now, where the build had A above B. They both
        # write 0x11: the game keeps the build's order (B's byte, B's code in the versions), and both say it waits for a build
        write_state(game, "on 02-b\non 01-a\n" + "".join(line + "\n" for line in STATE.splitlines()[2:]))
        s = Start(exe, game)
        check(s.on == bytes_on({0, 1, 7}) and s.mem == want({0, 1, 7}) and s.mem[0x11] == 0xB1,
              "A and B swapped: %r %r, not %r" % (s.on, s.mem, want({0, 1, 7})))
        check("It and 02-b write the same bytes, and their order changed since the game was built" in s.mods["01-a"][2]
              and "(02-b's bytes)" in s.mods["01-a"][2] and "It and 01-a write the same bytes" in s.mods["02-b"][2]
              and "(02-b's bytes)" in s.mods["02-b"][2] and s.logged("02-b and 01-a write the same bytes"),
              "A and B swapped: not said: %r %r\n%s" % (s.mods["01-a"], s.mods["02-b"], s.out))
        write_state(game, STATE.replace("off 02-b", "on 02-b"))   # (the build's order again: nothing to say)
        s = Start(exe, game)
        check(s.mem == want({0, 1, 7}) and not s.mods["01-a"][2] and not s.mods["02-b"][2] and not s.logged("write the same bytes"),
              "A and B in the build's order: %r %r" % (s.mods["01-a"], s.mods["02-b"]))

        # ---- a switched mod and one built in for good that write the same byte, swapped: X (no switch, lower than A at the build:
        # its byte at 0x20, its line "code+over0") above A now. The game keeps the build's order, and both say it waits
        write_state(game, "on 05-x\n" + STATE.replace("on 05-x\n", ""))
        s = Start(exe, game)
        check(s.mem[0x20] == 0xF1 and "It and 01-a write the same bytes, and their order changed since the game was built" in
              s.mods["05-x"][2] and "(05-x's bytes)" in s.mods["05-x"][2] and "It and 05-x write the same bytes" in s.mods["01-a"][2]
              and s.build["01-a"] and s.build["05-x"] and s.logged("05-x (built into the game) and 01-a (switched) write the same"),
              "X above A: not said, or hos_mod_build not true: %r %r %r\n%s" % (s.mods["05-x"], s.mods["01-a"], s.build, s.out))
        write_state(game, STATE)   # (the build's order: nothing to say)
        s = Start(exe, game)
        check(not s.mods["05-x"][2] and not s.build["05-x"] and not s.logged("(built into the game) and"),
              "X below A, as at the build: %r %r" % (s.mods["05-x"], s.build))

        # ---- both on (B is lower in the build's list: its byte at 0x11); A's folder renamed
        (m / "01-a").rename(m / "10-renamed")
        write_state(game, STATE.replace("on 01-a\n", "").replace("off 02-b", "on 02-b") + "on 10-renamed\n")
        s = Start(exe, game)
        check(s.on == bytes_on({0, 1, 7}) and s.mem == want({0, 1, 7}) and s.mem[0x11] == 0xB1 and s.mem[0x10] == 0xA1,
              "A renamed, and B: %r %r, not %r" % (s.on, s.mem, want({0, 1, 7})))
        check(s.logged("10-renamed: its ExeFS patches are on at this start"), "the log's name for a renamed mod:\n" + s.out)
        # (renamed, A is last in the list now, below B: the order of the two changed since the build)
        check("It and 02-b write the same bytes" in s.mods["10-renamed"][2] and "It and 10-renamed write" in s.mods["02-b"][2],
              "A renamed below B: the changed order is not said: %r %r" % (s.mods["10-renamed"], s.mods["02-b"]))

        # ---- finding 7: S2's folder deleted: its switch off, its byte the game's, and nothing "stays in the game"
        shutil.rmtree(m / "09-s2")
        s = Start(exe, game)
        check(s.on == bytes_on({0, 1}) and s.mem == want({0, 1}) and s.mem[0x92] == 13, "S2 deleted: %r %r" % (s.on, s.mem))
        check(not s.logged("belong to mods that are off or gone") and s.logged("a mod the game was built with is not in the mods folder"),
              "S2 deleted: the log:\n" + s.out)
    print("PASS: the switches at a start: set as the mods are switched (off at the build, renamed, saved again and listed by a "
          "later build, the same file in two mods, deleted), the memory written to match in the list's order, a switch off "
          "while its files are not the build's, a left-out mod's bytes set back")


if __name__ == "__main__":
    main()
