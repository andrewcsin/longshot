"""mods.json, the one list of which mods are on and in which order: the game (host/mods.c, host/mods_list.c) and the build
(nx2/exefs_patches.py) read one file by one rule. No game: made-up game folders with empty mods and authored texts.

host/mods.c, host/mods_list.c and host/options_path.c are built as the game builds them (Windows with its own headers and
the game's manifest, so its file names are UTF-8 as the game's are; Linux with the POSIX shim) into a program that stands in
a made-up game folder, starts the mods as the game does, takes the Mods tab's changes from its command line and prints the
list before and after. Checked:

- where the file is: beside the settings file (the game folder when the game is started by itself, the user folder with
  --user, the folder of HOS_OPTIONS_FILE), and the build names the same file (given --user, the same environment, or neither:
  the game's note in the game folder says where it read its list, and is taken away when that is the game folder again);
- the order and the switches written at a change and read at the next start, the cheats' switches with them;
- what the game does not know is kept when it writes the file: keys beside "mods" and "cheats", keys in a mod's entry (they
  go with their mod when it moves), values as they are written, a cheat that is not a switch, the entry of a mod that is not
  there (in its place), what the launcher wrote while the game ran; a mod the file does not name is on, after the named ones,
  and gets an entry;
- longshot_mods.txt, the list of builds before mods.json: read once into mods.json (in the user folder too), the log saying
  so in one line, the old file left as it is and not read again; the build reads it while there is no mods.json and writes
  nothing;
- a mods.json that is not a list: every mod on, by name, in the game and in the build; the file is left as it is until the
  Mods tab changes something, and is then kept as mods.json.bad beside the new one;
- a folder name outside ASCII is the same id in the game and in the build (UTF-8 in the file); a name that is not UTF-8
  (Windows: the program built without the manifest) is never written, the file stays a list, and the mod is on after the
  named ones in the game and in the build;
- the build's own entry (exefs_patches.collect, which nx2/make_game.py calls with its --user) lists the mods' patch files in
  that order, with those switches, and says which list it read;
- host/mods_list.c and exefs_patches.parse_list take and refuse the same texts, with the same mods and switches: authored
  texts for each rule, and a few hundred texts made from valid ones by changing bytes; what the game writes is a list
  again, and writing that changes nothing.

python -I -B tests/test_mods_list.py [--cc gcc]
"""
import argparse
import json
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import types

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "nx2"))
import exefs_patches as ep  # noqa: E402
import win_manifest  # noqa: E402

WINDOWS = sys.platform == "win32"
EXE = "longshot.exe" if WINDOWS else "longshot"

HOS_H = ("#pragma once\n#include <stddef.h>\n#include <stdint.h>\nvoid hos_log(const char *f, ...);\n"
         "int64_t hos_now_ns(void);\n")

MAIN = r'''
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mods_list.h"
#include "options_path.h"
#ifdef _WIN32
#include <windows.h>
#endif
void hos_log(const char *fmt, ...) { va_list ap; va_start(ap, fmt); printf("log: "); vprintf(fmt, ap); printf("\n"); va_end(ap); }
int64_t hos_now_ns(void) { return 0; }
const char *hos_romfs_dir;   /* (no game RomFS: no size table to merge) */
uint8_t *hos_zs_read(const char *path, size_t *n, size_t limit) { (void)path; (void)n; (void)limit; return NULL; }
uint64_t hos_zs_content_size(const char *path) { (void)path; return 0; }
int hos_zs_write(const char *path, const uint8_t *data, size_t n) { (void)path; (void)data; (void)n; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
void hos_mods_init(const char *image_path);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
void hos_mod_edit(int i, int op);
uint64_t hos_mods_changed(void);
int hos_mods_cheat_switch(const char *key, int otherwise);
void hos_mods_cheat_set(const char *key, int on);

static void hex(const char *s, size_t n) { for (size_t i = 0; i < n; i++) printf("%02x", (unsigned char)s[i]); }
static void show(const char *when) {
    const char *name, *detail, *note;
    int on;
    for (int i = 0; hos_mod_info(i, &name, &detail, &note, &on); i++) {
        printf("%s %s ", when, on ? "on" : "off");
        hex(name, strlen(name));
        printf("\n");
    }
}
/* T_PARSE=<folder> <count>: <folder>/<i>.json through mods_list_parse; its mods, and what is written from it */
static int parse_files(const char *dir, int count) {
    static char buf[1 << 20];
    for (int i = 0; i < count; i++) {
        char path[4096];
        snprintf(path, sizeof path, "%s/%d.json", dir, i);
        FILE *f = fopen(path, "rb");
        if (!f) return 3;
        const size_t n = fread(buf, 1, sizeof buf, f);
        fclose(f);
        ModsList list, again;
        const char *why = "";
        if (!mods_list_parse(&list, buf, n, &why)) {
            printf("file %d bad %s\n", i, why);
            continue;
        }
        printf("file %d ok\n", i);
        for (int k = 0; k < list.nmods; k++) {
            printf("entry %d ", list.mods[k].enabled);
            hex(list.mods[k].id, strlen(list.mods[k].id));
            printf("\n");
        }
        size_t len = 0, len2 = 0;
        char *text = mods_list_write(&list, &len);
        if (!text) return 4;
        printf("text ");
        hex(text, len);
        printf("\n");
        if (!mods_list_parse(&again, text, len, &why)) {
            printf("again bad %s\n", why);
        } else {
            char *text2 = mods_list_write(&again, &len2);
            printf("again %s\n", text2 && len == len2 && !memcmp(text, text2, len) ? "same" : "differs");
            free(text2);
            mods_list_free(&again);
        }
        free(text);
        mods_list_free(&list);
    }
    return 0;
}
int main(int argc, char **argv) {
    if (getenv("T_PARSE")) return argc == 2 ? parse_files(getenv("T_PARSE"), atoi(argv[1])) : 2;
    int split = argc;   /* (the game's own arguments, then "--" and the Mods tab's changes) */
    for (int i = 1; i < argc && split == argc; i++)
        if (!strcmp(argv[i], "--")) split = i;
#ifdef _WIN32
    printf("names %s\n", GetACP() == 65001 ? "utf-8" : "mbcs");   /* (the code page of this program's file names) */
#else
    printf("names utf-8\n");
#endif
    hos_options_choose(split, argv);
    hos_options_carry();
    hos_mods_init(NULL);
    show("start");
    for (int i = split + 1; i < argc; i++) {
        if (!strcmp(argv[i], "edit") && i + 2 < argc) {
            hos_mod_edit(atoi(argv[i + 1]), atoi(argv[i + 2]));
            i += 2;
        } else if (!strcmp(argv[i], "cheat") && i + 2 < argc) {
            hos_mods_cheat_set(argv[i + 1], atoi(argv[i + 2]));
            i += 2;
        } else if (!strcmp(argv[i], "switch") && i + 1 < argc) {
            printf("switch %s %d\n", argv[i + 1], hos_mods_cheat_switch(argv[i + 1], -1));
            i += 1;
        } else if (!strcmp(argv[i], "copy") && i + 2 < argc) {   /* (another program writes a file while the game runs) */
            static char buf[1 << 16];
            FILE *from = fopen(argv[i + 1], "rb"), *to = fopen(argv[i + 2], "wb");
            if (!from || !to) return 5;
            fwrite(buf, 1, fread(buf, 1, sizeof buf, from), to);
            fclose(from), fclose(to);
            i += 2;
        } else {
            return 2;
        }
    }
    show("end");
    printf("changed %d\n", hos_mods_changed() != 0);
    return 0;
}
'''


def need(ok, what):
    if not ok:
        raise SystemExit("test_mods_list: " + what)


def build(cc, tmp):
    """The program: host/mods.c (beside a hos.h of the test's), mods_list.c, options_path.c and restbl.c as they are. On
    Windows (the program, the same without the game's manifest: its file names in the system's code page, as on a Windows
    from before the manifest's); elsewhere (the program, None)"""
    src = tmp / "src"
    src.mkdir()
    (src / "mods.c").write_bytes((ROOT / "host" / "mods.c").read_bytes())
    (src / "hos.h").write_text(HOS_H)
    (tmp / "main.c").write_text(MAIN)
    host = ROOT / "host"
    inc = ["-std=gnu11"] + ([] if WINDOWS else ["-D_GNU_SOURCE", "-I", str(host / "posix")]) + ["-I", str(host)]
    objs = []
    for name, c, strict in (("mods_list", host / "mods_list.c", True), ("mods", src / "mods.c", False),
                            ("options_path", host / "options_path.c", True), ("restbl", host / "restbl.c", False),
                            ("main", tmp / "main.c", True)):
        obj = tmp / (name + ".o")
        subprocess.run([cc, *inc, *(["-Wall", "-Wextra", "-Werror"] if strict else ["-w"]), "-c", str(c), "-o", str(obj)], check=True)
        objs.append(str(obj))
    built = tmp / EXE
    if not WINDOWS:   # (the shim as tests/test_options_path.py builds it)
        subprocess.run([cc, "-std=gnu11", "-I", str(host / "posix"), "-I", str(host), *objs, str(host / "posix" / "win32_posix.c"),
                        "-o", str(built), "-lpthread", "-ldl"], check=True)
        return built, None
    plain = tmp / ("plain-" + EXE)
    subprocess.run([cc, *objs, "-o", str(plain)], check=True)
    res = win_manifest.write(str(tmp / "longshot_manifest.res"))   # (nx2/build.py links it into the game)
    if subprocess.run([cc, *objs, res, "-fuse-ld=lld", "-o", str(built)]).returncode:
        print("note: this compiler does not link the game's manifest: the program's file names are the system code page's")
        return plain, plain
    return built, plain


class Game:
    """A made-up game folder: the program as its executable, a placeholder image, mods that are empty folders"""

    def __init__(self, built, top, mods):
        self.top = top
        self.dir = top / "game"
        self.dir.mkdir(parents=True)
        (self.dir / "image.bin").write_text("image")
        shutil.copy2(built, self.dir / EXE)
        for name in mods:
            (self.dir / "mods" / name / "romfs").mkdir(parents=True)
        self.cwd = top / "cwd"
        self.cwd.mkdir()

    def run(self, *args, ops=(), **env):
        """The game started with args, the Mods tab's changes ops: ([(name, on)] at the start, the same at the end, the log)"""
        e = {k: v for k, v in os.environ.items() if k not in ("HOS_OPTIONS_FILE", "HOS_MODS", "T_PARSE")}
        e.update(env)
        r = subprocess.run([str(self.dir / EXE), *args, "--", *map(str, ops)], cwd=self.cwd, env=e, capture_output=True, timeout=60)
        self.names = "mbcs" if b"names mbcs" in r.stdout else "utf-8"   # (how the program's file names and log are text)
        out = r.stdout.decode(self.names, "replace")
        need(r.returncode == 0, "the program failed (exit %d):\n%s%s" % (r.returncode, out, r.stderr.decode(self.names, "replace")))
        lists = {"start": [], "end": []}
        for line in out.splitlines():
            word = line.split(" ")
            if word[0] in lists:
                lists[word[0]].append((bytes.fromhex(word[2]).decode(self.names, "replace"), word[1] == "on"))
        return lists["start"], lists["end"], out

    def build_order(self, user=None, log=None, **env):
        """What a build of this game folder reads: [(name, on)] of nx2/exefs_patches.py, and the file it names"""
        path = ep.list_file(str(self.dir), user, env)
        mods = ep.ordered(ep.find_mods(str(self.dir / "mods")), path, str(self.dir / ep.OLD_LIST_NAME), log)
        return [(name, on) for name, _, on in mods], Path(path)


def build_entry(built, tmp):
    """exefs_patches.collect, the build's entry (nx2/make_game.py): the patch files in the list's order, with its switches"""
    g = Game(built, tmp / "collect", ["a", "b", "c"])
    for name in "abc":
        (g.dir / "mods" / name / "exefs").mkdir()
        (g.dir / "mods" / name / "exefs" / "x.pchtxt").write_text("@nsobid-00\n")
    user = g.top / "user-folder"
    user.mkdir()
    g.run("--user", str(user), ops=["edit", 2, 2, "edit", 1, 2, "edit", 1, 0])   # (c first; a off)
    fakes = {"kit": types.ModuleType("kit"), "nso2": types.ModuleType("nso2"), "nso": types.ModuleType("nso")}
    fakes["nso"].Nso = lambda path: None   # (no game code here: every file counts as one that changes code)
    kept = {name: sys.modules.get(name) for name in fakes}, ep.Main, ep.classify_file, os.environ.pop("HOS_OPTIONS_FILE", None)
    sys.modules.update(fakes)
    ep.Main, ep.classify_file = (lambda nso_main: None), (lambda main, name, raw: ("code", "", {}))
    try:
        said = []
        want = [("c", True), ("a", False), ("b", True)]
        for told in (str(user), None):   # (told the user folder, or not: the game's note)
            got = [(f["mod"], f["on"]) for f in ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=told)]
            need(got == want, "the build's patch files, %s: %r" % ("told the user folder" if told else "not told", got))
        need(any("the mods' order and switches: " in line and line.rstrip().endswith("mods.json") for line in said),
             "the build does not say which list it read: %r" % said)
    finally:
        for name, module in kept[0].items():
            if module is None:
                del sys.modules[name]
            else:
                sys.modules[name] = module
        ep.Main, ep.classify_file = kept[1], kept[2]
        if kept[3] is not None:
            os.environ["HOS_OPTIONS_FILE"] = kept[3]
    make = (ROOT / "nx2" / "make_game.py").read_text(encoding="utf-8")
    need('p.add_argument("--user"' in make and 'exefs_patches.collect(exefs, out, user=getattr(a, "user", None))' in make,
         "nx2/make_game.py does not take --user or does not give it to the patches' collection")
    print("ok: the build's collection of patch files follows the same list, told the user folder (make_game.py --user) or not")


def same_file(a, b):
    return os.path.normcase(os.path.normpath(str(a))) == os.path.normcase(os.path.normpath(str(b)))


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def entry(name, on, **more):
    return dict({"id": "local/" + name, "enabled": on}, **more)


def where_and_round_trip(built, tmp):
    # started by itself: the list beside the game, written at a change, read at the next start; the build reads the same
    g = Game(built, tmp / "beside", ["b", "a", "c"])
    start, end, log = g.run(ops=["edit", 2, 2, "edit", 0, 0, "cheat", "cheat_0badf00d", 1, "switch", "cheat_0badf00d"])
    need(start == [("a", True), ("b", True), ("c", True)], "no list: the mods by name, on: %r" % start)
    need(end == [("a", False), ("c", True), ("b", True)] and "changed 1" in log, "the Mods tab's changes: %r" % end)
    need("no list yet" in log and "switch cheat_0badf00d 1" in log, "the log of a first start:\n" + log)
    path = g.dir / "mods.json"
    need(read(path) == {"mods": [entry("a", False), entry("c", True), entry("b", True)], "cheats": {"cheat_0badf00d": True}},
         "mods.json after the changes: %s" % path.read_text(encoding="utf-8"))
    need(not (g.dir / "longshot_mods.txt").exists() and not (g.dir / "modcache").exists() and not (g.dir / "mods.json.bad").exists()
         and not (g.dir / "mods.json.new").exists(), "more than mods.json was written: %r" % sorted(p.name for p in g.dir.iterdir()))
    start, end, log = g.run(ops=["switch", "cheat_0badf00d", "switch", "cheat_other"])
    need(start == end == [("a", False), ("c", True), ("b", True)] and "changed 0" in log, "the next start: %r" % start)
    need("switch cheat_0badf00d 1" in log and "switch cheat_other -1" in log and "the list (the order and the switches) is" in log,
         "the next start's cheats or log:\n" + log)
    order, named = g.build_order()
    need(order == start and same_file(named, path), "the build reads %r from %s" % (order, named))

    # --user: the list in the user folder, as the settings file; the build is told, or reads the game's note
    g = Game(built, tmp / "user", ["a", "b"])
    user = g.top / "user-folder"
    user.mkdir()
    start, end, log = g.run("--user", str(user), ops=["edit", 0, 3, "edit", 1, 0])
    need(end == [("b", True), ("a", False)], "--user: the changes: %r" % end)
    need(read(user / "mods.json") == {"mods": [entry("b", True), entry("a", False)]} and not (g.dir / "mods.json").exists(),
         "--user: mods.json is not in the user folder alone")
    order, named = g.build_order(user=str(user))
    need(order == end and same_file(named, user / "mods.json"), "the build, given --user, reads %r from %s" % (order, named))
    note = g.dir / "modcache" / "mods_json.txt"
    need(note.exists() and same_file(note.read_text(encoding="utf-8").strip(), user / "mods.json"), "the game's note for the build")
    order, named = g.build_order()
    need(order == end and same_file(named, user / "mods.json"), "the build, not told, reads %r from %s" % (order, named))
    # (a relative --user: the game folder's, started with nothing; the build's is whole against the game folder too)
    (g.dir / "rel").mkdir()   # (the game makes its user folder: host/hos_main.c)
    start, end, log = g.run("--user", "rel", ops=["edit", 1, 0])
    need(read(g.dir / "rel" / "mods.json") == {"mods": [entry("a", True), entry("b", False)]}, "--user relative")
    order, named = g.build_order(user="rel")
    need(order == end and same_file(named, g.dir / "rel" / "mods.json"), "the build with a relative --user: %s" % named)
    order, named = g.build_order(user=str(user))   # (what the build is told counts before the game's note, now rel's)
    need(order == [("b", True), ("a", False)] and same_file(named, user / "mods.json"), "the build, told another folder: %s" % named)
    # (a settings file of the run's own: the list beside it, the note left as it is; the build with the same environment)
    own = g.top / "own"
    own.mkdir()
    start, end, log = g.run("--user", str(user), ops=["edit", 0, 0], HOS_OPTIONS_FILE=str(own / "own.ini"))
    need(read(own / "mods.json") == {"mods": [entry("a", False), entry("b", True)]}, "HOS_OPTIONS_FILE: the list beside it")
    need(same_file(note.read_text(encoding="utf-8").strip(), g.dir / "rel" / "mods.json"), "HOS_OPTIONS_FILE changed the note")
    order, named = g.build_order(user=str(user), HOS_OPTIONS_FILE=str(own / "own.ini"))
    need(order == end and same_file(named, own / "mods.json"), "the build with HOS_OPTIONS_FILE: %s" % named)
    # (by itself again: the game folder's list, and the note is gone)
    start, end, log = g.run(ops=["edit", 1, 0])
    need(start == [("a", True), ("b", True)] and not note.exists(), "started by itself after --user: %r" % start)
    order, named = g.build_order()
    need(order == end == [("a", True), ("b", False)] and same_file(named, g.dir / "mods.json"), "the build after: %s" % named)
    print("ok: mods.json beside the settings file (the game folder, --user, HOS_OPTIONS_FILE); the build names the same file")


LAUNCHER = '''{ "profile": "randomizer",
  "mods": [ { "id": "local/b", "enabled": true, "version": "1.2.0", "pin": {"a":[1,2.50,"x"]} },
            { "id": "mooki/heart-tracker", "enabled": true, "version": "1.2.0" },
            { "id": "local/gone", "note": "kept", "enabled": false },
            { "id": "local/a", "enabled": false } ],
  "cheats": { "cheat_00000001": false, "cheat_00000002": "later" },
  "room": { "sync": [true, null] } }
'''


def unknown_kept(built, tmp):
    g = Game(built, tmp / "kept", ["a", "b", "new"])
    path = g.dir / "mods.json"
    path.write_text(LAUNCHER, encoding="utf-8")
    start, end, log = g.run(ops=["switch", "cheat_00000001", "switch", "cheat_00000002", "edit", 0, 3, "edit", 2, 0,
                                 "cheat", "cheat_00000001", 1])
    need(start == [("b", True), ("a", False), ("new", True)], "the named mods first, a new one after them, on: %r" % start)
    need("switch cheat_00000001 0" in log and "switch cheat_00000002 -1" in log, "the cheats' switches:\n" + log)
    need(end == [("a", False), ("b", True), ("new", False)], "the changes: %r" % end)
    text = path.read_text(encoding="utf-8")
    need(read(path) == {
        "profile": "randomizer", "room": {"sync": [True, None]},
        "mods": [entry("a", False),
                 {"id": "mooki/heart-tracker", "enabled": True, "version": "1.2.0"},
                 {"id": "local/gone", "enabled": False, "note": "kept"},
                 entry("b", True, version="1.2.0", pin={"a": [1, 2.5, "x"]}),
                 entry("new", False)],
        "cheats": {"cheat_00000001": True, "cheat_00000002": "later"}}, "what the game wrote:\n" + text)
    need('{"a":[1,2.50,"x"]}' in text and '{ "sync": [true, null] }' in text, "a value is not kept as it was written:\n" + text)
    order, _ = g.build_order()
    need(order == end, "the build reads %r" % order)
    # (the launcher writes the file while the game runs: its new key is in what the game writes after it)
    later = g.top / "later.json"
    later.write_text(json.dumps({"profile": "vanilla", "mods": [entry("new", False, version="3.0.0"), entry("a", False)]}),
                     encoding="utf-8")
    start, end, log = g.run(ops=["copy", later, path, "edit", 1, 0])
    need(end == [("a", False), ("b", False), ("new", False)], "the list after the launcher's write: %r" % end)
    need(read(path) == {"profile": "vanilla", "mods": [entry("a", False), entry("b", False), entry("new", False, version="3.0.0")]},
         "the launcher's write is not in what the game wrote after it:\n" + path.read_text(encoding="utf-8"))
    print("ok: unknown keys, values as written, a missing mod's entry and the launcher's later write are kept; a new mod is added")


def migration(built, tmp):
    g = Game(built, tmp / "old", ["a", "b", "c"])
    old = g.dir / "longshot_mods.txt"
    old_text = "# Longshot's mods\noff b\non c\non gone\ncheat cheat_0badf00d on\n"
    old.write_text(old_text, encoding="utf-8")
    user = g.top / "user-folder"
    user.mkdir()
    want = [("b", False), ("c", True), ("a", True)]
    order, _ = g.build_order(user=str(user))
    need(order == want and not (user / "mods.json").exists(), "the build before the game's first start reads %r" % order)
    start, end, log = g.run("--user", str(user), ops=["switch", "cheat_0badf00d"])
    need(start == end == want and "switch cheat_0badf00d 1" in log, "the old file's order and switches: %r" % start)
    told = [line for line in log.splitlines() if "longshot_mods.txt" in line]
    need(len(told) == 1 and "mods.json" in told[0], "the log does not say it in one line:\n" + log)
    need(read(user / "mods.json") == {"mods": [entry("b", False), entry("c", True), entry("gone", True), entry("a", True)],
                                      "cheats": {"cheat_0badf00d": True}}, "mods.json made from the old file")
    need(old.read_text(encoding="utf-8") == old_text and not (g.dir / "mods.json").exists(), "the old file was changed")
    old.write_text("on a\noff c\n", encoding="utf-8")   # (no longer read)
    start, end, log = g.run("--user", str(user))
    need(start == want and "longshot_mods.txt" not in log, "the old file is read again: %r" % start)
    for told_user in (str(user), None):
        order, _ = g.build_order(user=told_user)
        need(order == want, "the build after the move reads %r" % order)
    print("ok: longshot_mods.txt is read once into mods.json, said in one log line, left as it is and not read again")


def not_a_list(built, tmp):
    g = Game(built, tmp / "bad", ["a", "b", "c"])
    path = g.dir / "mods.json"
    bad = '{ "profile": "x", "mods": [ { "id": "local/b", "enabled": false }, ] }\n'   # (a comma too many)
    path.write_text(bad, encoding="utf-8")
    by_name = [("a", True), ("b", True), ("c", True)]
    start, end, log = g.run()
    need(start == end == by_name and "is not a list of mods" in log, "a file that is not a list: %r\n%s" % (start, log))
    need(path.read_text(encoding="utf-8") == bad and not (g.dir / "mods.json.bad").exists(), "the file was touched at a start")
    said = []
    order, _ = g.build_order(log=said.append)
    need(order == by_name and len(said) == 1 and "is not a list of mods" in said[0], "the build: %r, %r" % (order, said))
    start, end, log = g.run(ops=["edit", 1, 0])
    need((g.dir / "mods.json.bad").read_text(encoding="utf-8") == bad and "was not a list of mods" in log and "kept as" in log,
         "the file is not kept aside:\n" + log)
    need(read(path) == {"mods": [entry("a", True), entry("b", False), entry("c", True)]}, "the new list")
    start, end, log = g.run()
    need(start == [("a", True), ("b", False), ("c", True)] and "is not a list" not in log, "the start after: %r" % start)
    print("ok: a mods.json that is not a list: every mod on by name, left as it is, then kept as mods.json.bad at a change")


def other_names(built, plain, tmp):
    name = "caf\u00e9 \u30b2\u30fc\u30e0"
    try:
        g = Game(built, tmp / "names", ["a", name])
        start, end, log = g.run(ops=["edit", 1, 2, "edit", 1, 0])
        if g.names != "utf-8":
            raise UnicodeError
    except (OSError, UnicodeError):
        print("skip: a folder name outside ASCII (this system's file names, or the program's, cannot hold %r)" % name)
    else:
        need(end == [(name, True), ("a", False)], "a name outside ASCII: %r" % end)
        need(read(g.dir / "mods.json") == {"mods": [entry(name, True), entry("a", False)]}, "its id in mods.json is not its name")
        order, _ = g.build_order()
        start, end, log = g.run()
        need(order == start == [(name, True), ("a", False)], "the build reads %r, the game %r" % (order, start))
        print("ok: a folder name outside ASCII is one id in the game and in the build")
    # a name that is not UTF-8 in the program (its file names in the system's code page): never in the file
    name = "caf\u00e9"
    try:
        if plain is None or name.encode("mbcs").decode("mbcs") != name or name.encode("mbcs") == name.encode("utf-8"):
            raise UnicodeError
    except UnicodeError:
        print("skip: a folder name that is not UTF-8 (needs the program without the manifest, and a code page with %r)" % name)
        return
    g = Game(plain, tmp / "bytes", ["b", name, "z"])
    start, end, log = g.run(ops=["edit", 2, 2, "edit", 0, 0])   # (z over the name; b off)
    need(g.names == "mbcs" and start == [("b", True), (name, True), ("z", True)] and "cannot name this folder" in log,
         "a name that is not UTF-8 at the start: %r\n%s" % (start, log))
    need(end == [("b", False), ("z", True), (name, True)], "the changes: %r" % end)
    need(read(g.dir / "mods.json") == {"mods": [entry("b", False), entry("z", True)]}, "the file with a name it cannot hold")
    start, end, log = g.run()
    order, _ = g.build_order()
    need(start == order == [("b", False), ("z", True), (name, True)], "the next start reads %r, the build %r" % (start, order))
    print("ok: a folder name that is not UTF-8 is never written: the file stays a list, the mod is on after the named ones")


# ---- one reader's rules, two readers: texts for each rule (True: a list), then texts made by changing bytes
DEEP = b"[" * 63 + b"]" * 63   # (as a value in the list's object: 64 deep, the most)
TEXTS = [
    (True, b"{}"), (True, b" \t\r\n{ } \n"), (True, b'{"mods":[]}'), (True, b'{"cheats":{}}'),
    (True, b"\xef\xbb\xbf" + LAUNCHER.encode()),
    (True, b'{"mods":[{"id":"local/a"}]}'), (True, b'{"mods":[{"enabled":false,"id":""}]}'),
    (True, b'{"mods":[{"id":"local\\/a\\u00e9\\ud83d\\ude00 \\"q\\" \\\\ \\b\\f\\n\\r\\t"}]}'),
    (True, '{"mods":[{"id":"local/caf\u00e9 \u4e2d\U0001F600"}]}'.encode()),
    (True, b'{"mods":[{"id":"a"},{"id":"a","enabled":false}],"x":1,"x":2}'),
    (True, b'{"n":[0,-0,1.5e+10,1E-2,-12.0e0,' + b"9" * 5000 + b'],"cheats":{"k":true,"k":false,"j":[1]}}'),
    (True, b'{"x":' + DEEP + b"}"), (True, b'{"\\u006dods":[{"\\u0069d":"local/a","enabled":false}]}'),
    (True, b'{"mods":[{"id":"a","version":"1.0","enabled":true,"\x7f":null}]}'),
    (False, b""), (False, b"  \n"), (False, b"\xef\xbb\xbf"), (False, b"[]"), (False, b"null"), (False, b'"mods"'), (False, b"1"),
    (False, b'{"mods":[{"id":"a"},]}'), (False, b'{"mods":[{"id":"a",}]}'), (False, b"{'mods':[]}"), (False, b'{mods:[]}'),
    (False, b'{"mods":[]} // x'), (False, b'{"mods":[]} x'), (False, b"{}{}"), (False, b"{}\x00"), (False, b'{"a":"\x00"}'),
    (False, b'{"mods":[{"id":"a","enabled":1}]}'), (False, b'{"mods":[{"id":"a","enabled":null}]}'),
    (False, b'{"mods":[{"id":"a","enabled":"true"}]}'), (False, b'{"mods":[{"id":7}]}'), (False, b'{"mods":[{"enabled":true}]}'),
    (False, b'{"mods":[{"id":"a","id":"a"}]}'), (False, b'{"mods":[{"id":"a","enabled":true,"enabled":true}]}'),
    (False, b'{"mods":[],"mods":[]}'), (False, b'{"cheats":{},"cheats":{}}'), (False, b'{"mods":{}}'), (False, b'{"mods":null}'),
    (False, b'{"cheats":[]}'), (False, b'{"cheats":true}'), (False, b'{"mods":["local/a"]}'), (False, b'{"mods":[[]]}'),
    (False, b'{"a":NaN}'), (False, b'{"a":Infinity}'), (False, b'{"a":-Infinity}'), (False, b'{"a":01}'), (False, b'{"a":1.}'),
    (False, b'{"a":.5}'), (False, b'{"a":+1}'), (False, b'{"a":1e}'), (False, b'{"a":-}'), (False, b'{"a":0x10}'),
    (False, b'{"a":True}'), (False, b'{"a":None}'), (False, b'{"a":"\t"}'), (False, b'{"a":"\n"}'), (False, b'{"a":"\\x41"}'),
    (False, b'{"a":"\\u12G4"}'), (False, b'{"a":"\\u12"}'), (False, b'{"a":"\\ud800"}'), (False, b'{"a":"\\udc00"}'),
    (False, b'{"a":"\\ud800\\u0041"}'), (False, b'{"a":"\\ud800x"}'), (False, b'{"a":"\\u0000"}'), (False, b'{"\\ud800":1}'),
    (False, b'{"a":"\xff"}'), (False, b'{"a":"\xc0\x80"}'), (False, b'{"a":"\xed\xa0\x80"}'), (False, b'{"a":"\xf5\x80\x80\x80"}'),
    (False, b'{"a":"\xe4\xb8"}'), (False, b"\xef\xbb\xbf\xef\xbb\xbf{}"), (False, b"{\xef\xbb\xbf}"), (False, b"{}\xc2\xa0"),
    (False, b"{}\x0c"), (False, b"\x0b{}"), (False, b'{"a":"x'), (False, b'{"a":[1,2'), (False, b'{"a" 1}'), (False, b'{"a":}'),
    (False, b"{,}"), (False, b'{"a":[1 2]}'), (False, b'{"x":[' + DEEP + b"]}"), (False, b'{"x":' + b"[" * 3000 + b"]" * 3000 + b"}"),
    (False, b'{"mods":[{"id":"a"}]'), (False, b'{"mods":[{"id":"a"}}'), (False, b'{"a":tru}'), (False, b'{"a":1,"mods":[{}]}'),
]
BYTES = (b'{}[]",:\\ \n\t01.eE+-ntfu/' b"\x00\x7f\x80\xc3\xa9\xed\xef\xff")


def changed_texts(count):
    """Texts made from valid ones by taking out, putting in, repeating and swapping bytes: most are not lists any more"""
    rng = random.Random(1337)
    seeds = [text for ok, text in TEXTS if ok and len(text) < 2000]
    out = []
    while len(out) < count:
        text = bytearray(rng.choice(seeds))
        for _ in range(rng.randint(1, 3)):
            at = rng.randrange(len(text) + 1)
            how = rng.randrange(5)
            if how == 0 and text:
                del text[min(at, len(text) - 1)]
            elif how == 1:
                text[at:at] = bytes([rng.choice(BYTES)])
            elif how == 2 and text:
                text[min(at, len(text) - 1)] = rng.choice(BYTES)
            elif how == 3:
                end = min(len(text), at + rng.randint(1, 12))
                text[at:at] = text[at:end]
            elif text:
                other = rng.randrange(len(text))
                at = min(at, len(text) - 1)
                text[at], text[other] = text[other], text[at]
        out.append(bytes(text))
    return out


def both_readers(built, tmp):
    folder = tmp / "texts"
    folder.mkdir()
    texts = TEXTS + [(None, text) for text in changed_texts(600)]
    for i, (_, text) in enumerate(texts):
        (folder / ("%d.json" % i)).write_bytes(text)
    r = subprocess.run([str(built), str(len(texts))], env=dict(os.environ, T_PARSE=str(folder)), capture_output=True, timeout=120)
    need(r.returncode == 0, "the program failed over the texts (exit %d)" % r.returncode)
    host = {}
    for line in r.stdout.decode("ascii").splitlines():
        word = line.split(" ")
        if word[0] == "file":
            at = host[int(word[1])] = {"ok": word[2] == "ok", "why": " ".join(word[3:]), "mods": []}
        elif word[0] == "entry":
            at["mods"].append((bytes.fromhex(word[2]).decode("utf-8"), word[1] == "1"))
        elif word[0] == "text":
            at["text"] = bytes.fromhex(word[1])
        elif word[0] == "again":
            at["again"] = " ".join(word[1:])
    lists = 0
    for i, (want, text) in enumerate(texts):
        try:
            build, why = ep.parse_list(text), ""
        except ValueError as e:
            build, why = None, str(e)
        got = host[i]
        need(got["ok"] == (build is not None), "the game and the build differ on %r: the game %s, the build %s"
             % (text[:200], got["why"] or "takes it", why or "takes it"))
        need(want is None or got["ok"] == want, "%r is %sa list for both" % (text[:200], "" if got["ok"] else "not "))
        if not got["ok"]:
            continue
        lists += 1
        need(got["mods"] == build, "the mods of %r: the game %r, the build %r" % (text[:200], got["mods"], build))
        need(got["again"] == "same" and ep.parse_list(got["text"]) == build, "written again, %r is %s: %r"
             % (text[:200], got["again"], got["text"][:300]))
        # (what the game does not know is what it writes: the other keys, their numbers by their digits)
        whole = json.loads(text.decode("utf-8-sig"), parse_int=str, parse_float=str)
        again = json.loads(got["text"].decode("utf-8"), parse_int=str, parse_float=str)
        for known in ("mods", "cheats"):
            whole.pop(known, None), again.pop(known, None)
        need(whole == again, "the other keys of %r are not kept: %r" % (text[:200], got["text"][:300]))
    need(lists >= 40, "only %d of the texts are lists: the changed ones do not test much" % lists)
    print("ok: the game and the build take and refuse the same %d texts (%d lists, with the same mods; written again, the same)"
          % (len(texts), lists))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    cc = shutil.which(a.cc) or shutil.which("clang") or a.cc
    with tempfile.TemporaryDirectory(prefix="longshot-mods-list-") as tmp:
        tmp = Path(tmp)
        built, plain = build(cc, tmp)
        where_and_round_trip(built, tmp)
        unknown_kept(built, tmp)
        migration(built, tmp)
        not_a_list(built, tmp)
        other_names(built, plain, tmp)
        build_entry(built, tmp)
        both_readers(built, tmp)
    print("PASS: mods.json: where it is, what is kept, the old file, a file that is not a list; the game and the build agree")


if __name__ == "__main__":
    main()
