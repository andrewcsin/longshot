"""mods.json, the one list of which mods are on and in which order: the game (host/mods.c, host/mods_list.c) and the build
(nx2/exefs_patches.py) read one file by one rule. No game: made-up game folders with empty mods and authored texts.

host/mods.c, host/mods_list.c and host/options_path.c are built as the game builds them (Windows with its own headers and
the game's manifest, so its file names are UTF-8 as the game's are; Linux with the POSIX shim) into a program that stands in
a made-up game folder, starts the mods as the game does, takes the Mods tab's changes from its command line and prints the
list before and after. Checked:

- where the file is: beside the settings file (the game folder when the game is started by itself, the user folder with
  --user, the folder of HOS_OPTIONS_FILE), and the build names the same file (given --user, the same environment, or neither:
  the game's note in the game folder says where it read its list, with or without mods, and is taken away when that is the
  game folder again); the build follows a note only to a whole path that is there, and says so;
- HOS_MODS_LIST=<path> (the launcher's list for an instance): that file is read and written ahead of the settings file's
  folder (HOS_OPTIONS_FILE's too); nothing is carried into it (not the game folder's list, not longshot_mods.txt, which is
  left as it is) and no note is left for the build;
- a system mod's switch (assets/modding/docs/system-mods.md#on-off-and-required): mods.json's entry, with or without mods of the
  player's and in Safe start (read there, never written); without an entry, its "system"."legacySwitch" line of
  longshot_options.ini once (system/discord's discord_status=0), written then as its entry when it is not the default; the
  line not read again once there is an entry (the stub of the loader tells host/mods.c of one, T_SYSTEM_MOD);
- HOS_NO_MODS=1 (the launcher's Safe start): no mod is loaded, the log says so in one line, the list is not read or
  written and nothing is counted as changed; =0 is as unset;
- a mod with code (ExeFS patch files, code modules exefs/subsdk*) is off when found and asks first: the Mods tab's warning
  (hos_mod_code), On refused, Accept (op 4) turns it on and keeps its code's hash in its entry ("accepted"); a changed code
  file asks again, a changed file that is not code does not; a mod without code is on when found; the migration from the
  builds before: a mod whose patch files the last build applied (exefs_patches.txt) and whose entry has no "accepted" is
  taken once, the hash kept;
- exefs_patches.txt's names: the build leaves out the line of a mod or file whose name holds a tab, a carriage return or a
  line feed (a name that forges another mod's line), and its first line is LIST_HEADER's; the migration, in the game and in
  the build, reads only a list without that line (a build's from before), so this branch's lists never take a mod's code
  unasked; a mod whose name, or a code file's, holds a tab or a line break or is not UTF-8 (Linux) is never accepted, on
  both sides, and its warning says why; the migration's kinds are one rule on both sides (code, data or empty exactly,
  never code+switch<n>); "accepted" twice in an entry: the first counts on both sides, in either order, and one that is
  not a string (null too) matches nothing and is no migration; a folder in atmosphere/exefs_patches/ that also has a
  romfs, exefs or cheats folder is no patch set on either side, and the game's hash is the build's for each layout;
  the files of a mod not accepted, or with a code file over 64 MB, are not read by the build (listed without their
  FNV-1a, a module too) or at the game's start, and an accepted mod's are read once for a whole build;
- a mod that is on and whose code the build did not take (not built yet, edited since) is held back whole: none of its
  RomFS files or cheats is loaded and the Mods tab says it waits for a build (Modding API spec 8.4); built in, it loads
  whole; off with its code built in for good, its files go and the tab says its code stays until the next build; a mod
  whose patch writes where Longshot hooks is refused whole by the build (files and modules) and held back whole;
- the order and the switches written at a change and read at the next start, the cheats' switches with them; the file is
  replaced whole (a new file moved over it);
- what the game does not know is kept when it writes the file: keys beside "mods" and "cheats", keys in a mod's entry (they
  go with their mod when it moves), values as they are written, a cheat that is not a switch, the entry of a mod that is not
  there (in its place); a mod the file does not name is on, after the named ones, and gets an entry;
- what the launcher wrote while the game ran stays: the game writes only what the Mods tab changed in this run (a switch the
  tab changed, the whole order when the tab moved a mod) onto the file as it is then; a mod both changed takes the tab's;
- the game folder's list is copied into the user folder once when that has none, as the settings are (not a file that is no
  list, not with HOS_OPTIONS_FILE), and the build reads the game folder's until then;
- longshot_mods.txt, the list of builds before mods.json: read once into mods.json (in the user folder too), the log saying
  so in one line, the old file renamed longshot_mods.txt.imported and never read again; the build reads it while there is
  no mods.json, with the game's line ends, and writes and renames nothing;
- a mods.json that is not a list: every mod on, by name, in the game and in the build, and the Mods tab's note says so; the
  file is left as it is until the Mods tab changes something, and is then kept as mods.json.bad beside the new one; a file
  of 1 MB or more is not a list, on both sides;
- the mods no list names are in the same order in the game and in the build (capitals, letters outside ASCII); an id is a
  folder's name byte for byte; an id twice: its first entry counts, the second stays in the file;
- a folder name outside ASCII is the same id in the game and in the build (UTF-8 in the file); a name that is not UTF-8
  (Windows: the program built without the manifest) is never written, the file stays a list, and the mod is on after the
  named ones in the game and in the build;
- a folder that takes no new file while mods.json itself may be written (the game confined: the sandbox gives the file
  alone): the list is written in place and read at the next start; with no file there, the change is kept and said;
- (Windows) another program has mods.json open: the write is tried again for a moment; when it still fails the change is
  kept, the Mods tab's note says so, and the next change writes both; a file that cannot be opened is not moved aside;
- the build's own entry (exefs_patches.collect, which nx2/make_game.py calls with its --user and --mods) lists the mods'
  patch files in that order, with those switches, and says which list it read; given --mods, that file ahead of the rest;
  it takes a mod's code only as the player accepted it (its code_hash is the game's), leaves out one not accepted or
  changed since ("unaccepted", in exefs_patches.txt with why), and takes once one whose patch files the last build applied;
- host/mods_list.c and exefs_patches.parse_list take and refuse the same texts, with the same mods and switches: authored
  texts for each rule, and a few hundred texts made from valid ones by changing bytes; what the game writes is a list
  again, and writing that changes nothing.

python -I -B tests/test_mods_list.py [--cc gcc]
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import tempfile
import types

RUN_ALL_ARGS = ["--cc", "gcc"]
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
import mods_build  # noqa: E402  (what a build of host/mods.c links beside it)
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
uint8_t *hos_zs_decode(const uint8_t *z, size_t zn, size_t *n, size_t limit) { (void)z; (void)zn; (void)n; (void)limit; return NULL; }
size_t hos_zs_head(const char *path, uint8_t *out, size_t want) { (void)path; (void)out; (void)want; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
void hos_mods_init(const char *image_path);
int hos_mod_info(int i, const char **name, const char **detail, const char **note, int *enabled);
void hos_mod_edit(int i, int op);
uint64_t hos_mods_changed(void);
int hos_mods_cheat_switch(const char *key, int otherwise);
int hos_mod_code(int i, const char **warning);
void hos_mods_cheat_set(const char *key, int on);
void modrt_stub_phase_run(uint64_t frame);   /* (tests/modrt_stub.py: the acquire phase's steps, as the main thread runs them) */
int hos_romfs_resolve(const char *rel, char *out, size_t cap);
int hos_mod_build(int i);
int hos_mod_cheats_dir(int i, char *out, size_t cap, const char **name);

#ifdef _WIN32
static HANDLE held = INVALID_HANDLE_VALUE;   /* (a file another program has open) */
static DWORD WINAPI release_later(void *ms) {
    Sleep((DWORD)(uintptr_t)ms);
    CloseHandle(held);
    return 0;
}
#endif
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
            hos_mods_cheat_set(argv[i + 1], atoi(argv[i + 2]));   /* (the menu's thread: queued) */
            modrt_stub_phase_run(0);   /* (made at the main thread's next acquire step, host/mods.c menu_phase) */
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
        } else if (!strcmp(argv[i], "code") && i + 1 < argc) {   /* (whether a mod's code waits for acceptance: the warning) */
            const char *warning = "";
            const int asks = hos_mod_code(atoi(argv[i + 1]), &warning);
            printf("code %s %d %s\n", argv[i + 1], asks, warning);
            i += 1;
        } else if (!strcmp(argv[i], "romfs") && i + 1 < argc) {   /* (whether a mod serves a RomFS path) */
            char out[4096];
            printf("romfs %s %d\n", argv[i + 1], hos_romfs_resolve(argv[i + 1], out, sizeof out));
            i += 1;
        } else if (!strcmp(argv[i], "build") && i + 1 < argc) {   /* (whether a mod's code needs a build: the restart texts) */
            printf("build %s %d\n", argv[i + 1], hos_mod_build(atoi(argv[i + 1])));
            i += 1;
        } else if (!strcmp(argv[i], "cheats") && i + 1 < argc) {   /* (whether a mod's cheats are loaded) */
            char out[4096];
            const char *name = "";
            printf("cheats %s %d\n", argv[i + 1], hos_mod_cheats_dir(atoi(argv[i + 1]), out, sizeof out, &name));
            i += 1;
        } else if (!strcmp(argv[i], "note") && i + 1 < argc) {   /* (the Mods tab's second line of a mod) */
            const char *name, *detail, *note = "";
            int on;
            hos_mod_info(atoi(argv[i + 1]), &name, &detail, &note, &on);
            printf("note %s\n", note);
            i += 1;
#ifdef _WIN32
        } else if (!strcmp(argv[i], "hold") && i + 3 < argc) {   /* (hold <path> <share> <ms>: another program has the file open,
                                                                    letting others read it (1) or not (0), for ms or until "release") */
            held = CreateFileA(argv[i + 1], GENERIC_READ, atoi(argv[i + 2]) ? FILE_SHARE_READ : 0, NULL, OPEN_EXISTING, 0, NULL);
            if (held == INVALID_HANDLE_VALUE) return 6;
            if (atoi(argv[i + 3])) CloseHandle(CreateThread(NULL, 0, release_later, (void *)(uintptr_t)atoi(argv[i + 3]), 0, NULL));
            i += 3;
        } else if (!strcmp(argv[i], "release")) {
            CloseHandle(held);
#endif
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
    layers = [(Path(f).stem, Path(f), False) for f in mods_build.copy_host(host, src) + mods_build.pure(host)]
    for name, c, strict in [("mods_list", host / "mods_list.c", True), ("mods", src / "mods.c", False),
                            ("options_path", host / "options_path.c", True), ("restbl", host / "restbl.c", False),
                            ("main", tmp / "main.c", True)] + layers:   # (layers: with modrt_stub.c, mods_build.copy_host)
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
        e = {k: v for k, v in os.environ.items() if k not in ("HOS_OPTIONS_FILE", "HOS_MODS", "HOS_MODS_LIST", "HOS_NO_MODS", "T_PARSE")}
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

    def build_order(self, user=None, log=None, mods=None, **env):
        """What a build of this game folder reads: [(name, on)] of nx2/exefs_patches.py, and the file it names (the calls
        exefs_patches.collect makes: build_entry checks collect itself). mods: make_game.py --mods"""
        path = ep.list_file(str(self.dir), user, env, log, mods)
        given = env.get("HOS_OPTIONS_FILE") or mods
        beside = None if given or same_file(path, self.dir / "mods.json") else str(self.dir / "mods.json")
        old = None if given else str(self.dir / ep.OLD_LIST_NAME)
        mods = ep.ordered(ep.find_mods(str(self.dir / "mods")), path, old, log, beside)
        return [(name, on) for name, _, on in mods], Path(path)


def build_entry(built, tmp):
    """exefs_patches.collect, the build's entry (nx2/make_game.py): the patch files in the list's order, with its switches"""
    g = Game(built, tmp / "collect", ["a", "b", "c"])
    for name in "abc":
        (g.dir / "mods" / name / "exefs").mkdir()
        (g.dir / "mods" / name / "exefs" / "x.pchtxt").write_text("@nsobid-00\n")
    user = g.top / "user-folder"
    user.mkdir()
    g.run("--user", str(user), ops=["edit", 0, 4, "edit", 1, 4, "edit", 2, 4,   # (their code accepted: off when found)
                                    "edit", 2, 2, "edit", 1, 2, "edit", 1, 0])   # (c first; a off)
    fakes = {"kit": types.ModuleType("kit"), "nso2": types.ModuleType("nso2"), "nso": types.ModuleType("nso")}
    fakes["nso"].Nso = lambda path: None   # (no game code here: every file counts as one that changes code)
    kept = {name: sys.modules.get(name) for name in fakes}, ep.Main, ep.classify_file, os.environ.pop("HOS_OPTIONS_FILE", None)
    sys.modules.update(fakes)
    ep.Main, ep.classify_file = (lambda nso_main: None), (lambda main, name, raw: ("code", "", {}))
    # (the passes after the classification read main's image: no game code, no bytes written, nothing for them to do)
    passes = {"port_sites": lambda main: [], "parse_file": lambda main, name, raw: {}, "make_returns": lambda main, files, log=print: [],
              "refuse_site_clashes": lambda main, files: []}
    kept_passes = {name: getattr(ep, name) for name in passes if hasattr(ep, name)}
    for name in kept_passes:
        setattr(ep, name, passes[name])
    try:
        said = []
        want = [("c", True), ("a", False), ("b", True)]
        for told in (str(user), None):   # (told the user folder, or not: the game's note)
            got = [(f["mod"], f["on"]) for f in ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=told)]
            need(got == want, "the build's patch files, %s: %r" % ("told the user folder" if told else "not told", got))
        need(any("the mods' order and switches: " in line and line.rstrip().endswith("mods.json") for line in said),
             "the build does not say which list it read: %r" % said)
        need(any("where the game last read it" in line for line in said), "the build does not say it followed the note: %r" % said)
        # (told a user folder that has no list yet: the game folder's, which the game copies there at its next start)
        (g.dir / "mods.json").write_text(json.dumps({"mods": [entry("b", False), entry("c", True)]}), encoding="utf-8")
        fresh = g.top / "fresh-user"
        fresh.mkdir()
        got = [(f["mod"], f["on"]) for f in ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=str(fresh))]
        need(got == [("b", False), ("c", True), ("a", True)] and not (fresh / "mods.json").exists(),
             "the build's patch files, the user folder without a list: %r" % got)
        # (given the list, make_game.py --mods: that file, ahead of --user; one not there yet is no list, not the game folder's)
        given = g.top / "instance.json"
        given.write_text(json.dumps({"mods": [entry("a", True), entry("c", False)]}), encoding="utf-8")
        for mods_file, want in ((given, [("a", True), ("c", False), ("b", True)]),
                                (g.top / "none.json", [("a", True), ("b", True), ("c", True)])):
            got = [(f["mod"], f["on"]) for f in ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=str(user),
                                                           mods=str(mods_file))]
            need(got == want, "the build's patch files, given --mods %s: %r" % (mods_file.name, got))
        # (the code the player accepted, and only that: the user folder's mods-trust.json holds the hashes the game kept at
        # Accept, and its mods.json none)
        need(not any("accepted" in e for e in read(user / "mods.json")["mods"]) and
             sorted(trusted(user / "mods.json")) == ["local/a", "local/b", "local/c"],
             "Accept keeps its hashes in mods.json, not mods-trust.json: %r" % trusted(user / "mods.json"))
        for name in "abc":
            need(ep.code_hash(str(g.dir / "mods" / name)) == code_hash(g.dir / "mods" / name / "exefs"),
                 "nx2/exefs_patches.py code_hash is not the game's for %s" % name)
        kinds = lambda files: [(f["mod"], f["kind"], f["note"]) for f in files]   # noqa: E731
        # (a, accepted and off: built in behind its switch (nx2/exefs_switch.py plan), its kind kept, off at the start)
        files = ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=str(user))
        got = kinds(files)
        switched = {f["mod"]: (f["on"], f["switch"] is not None) for f in files}
        need(got == [("c", "code", ""), ("a", "code", ""), ("b", "code", "")] and switched["a"] == (False, True),
             "accepted mods are taken: %r %r" % (got, switched))
        (g.dir / "mods" / "d" / "exefs").mkdir(parents=True)   # (found after: not accepted)
        (g.dir / "mods" / "d" / "exefs" / "x.pchtxt").write_text("@nsobid-00\n")
        (g.dir / "mods" / "c" / "exefs" / "x.pchtxt").write_text("@nsobid-00\n@flag offset_shift 0x100\n")   # (changed)
        files = ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=str(user))
        need(kinds(files) == [("c", "unaccepted", "not accepted yet: its code changed since it was accepted, and the Mods tab asks "
                                                  "again"),
                              ("a", "code", ""), ("b", "code", ""), ("d", "unaccepted", "not accepted yet: the Mods tab asks first")]
             and not any(f["writes"] for f in files if f["kind"] == "unaccepted"),
             "a mod not accepted, or changed since, is not left out: %r" % kinds(files))
        listing = g.top / "exefs_patches.txt"
        ep.write_list(files, str(listing))
        need("d\tx.pchtxt\t\tunaccepted\tnot accepted yet: the Mods tab asks first\n"   # (not read: no FNV-1a)
             in listing.read_text(encoding="utf-8"), "exefs_patches.txt does not say a mod was left out as not accepted")
        # (the migration: d's patch file applied by the last build, and no "accepted" in its entry; c has one: not taken)
        (g.dir / "exefs_patches.txt").write_text("# list\nd\tx.pchtxt\t%08x\tcode\t\n" % fnv32(b"@nsobid-00\n"), encoding="utf-8")
        got = kinds(ep.collect(str(g.top / "exefs"), str(g.dir), said.append, user=str(user)))
        need(got[0][1] == "unaccepted" and got[3] == ("d", "code", "") and any("taken as accepted" in line for line in said),
             "the build's migration: %r" % got)
        (g.dir / "exefs_patches.txt").unlink()
    finally:
        for name, module in kept[0].items():
            if module is None:
                del sys.modules[name]
            else:
                sys.modules[name] = module
        ep.Main, ep.classify_file = kept[1], kept[2]
        for name, value in kept_passes.items():
            setattr(ep, name, value)
        if kept[3] is not None:
            os.environ["HOS_OPTIONS_FILE"] = kept[3]
    make = (ROOT / "nx2" / "make_game.py").read_text(encoding="utf-8")
    need('p.add_argument("--user"' in make and 'exefs_patches.collect(exefs, out, user=getattr(a, "user", None),' in make,
         "nx2/make_game.py does not take --user or does not give it to the patches' collection")
    need('p.add_argument("--mods"' in make and 'mods=getattr(a, "mods", None))' in make,
         "nx2/make_game.py does not take --mods or does not give it to the patches' collection")
    modules = make[make.index("exefs_modules.collect(exefs, out, work"):][:300]
    need('user=getattr(a, "user", None)' in modules and 'mods=getattr(a, "mods", None)' in modules,
         "nx2/make_game.py does not give --user and --mods to the code modules' collection (their list and acceptance)")
    # (longshot_version.txt's mods_switches=: exactly the mods' switches the game reads that a launcher sets, each read)
    stamp = make[make.index('with open(os.path.join(out, "longshot_version.txt")'):]
    switches = re.search(r'^MODS_SWITCHES = \(([^)]*)\)', make, re.M)
    mods_c = (ROOT / "host" / "mods.c").read_text(encoding="utf-8")
    named = re.findall(r'"([A-Z_]+)"', switches.group(1)) if switches else []
    need(named == ["HOS_MODS_LIST", "HOS_NO_MODS"] and all('getenv("%s")' % n in mods_c for n in named) and
         'f.write("mods_switches=%s\\n" % ",".join(MODS_SWITCHES))' in stamp[:stamp.index("PHASES.part(")],
         "nx2/make_game.py does not stamp mods_switches= with the switches host/mods.c reads: %r" % named)
    # (the lift's key is the bytes the patches apply, exefs_patches.bytes_key, not the JSON's hash: tests/test_exefs_lift_key.py
    # checks that a mod that is off, left out or not accepted does not change it)
    ep_src = (ROOT / "nx2" / "exefs_patches.py").read_text(encoding="utf-8")
    need("exefs_patches.lift_env(patch_files, " in make and 'ENV + "_SHA1": bytes_key(files)' in ep_src,
         "nx2/make_game.py's lift key is not the bytes the patches apply (exefs_patches.lift_env, bytes_key): a mod that is "
         "off, left out or not accepted would change the key")
    print("ok: the build's collection of patch files follows the same list, told the user folder (make_game.py --user) or not")


def same_file(a, b):
    return os.path.normcase(os.path.normpath(str(a))) == os.path.normcase(os.path.normpath(str(b)))


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def entry(name, on, **more):
    return dict({"id": "local/" + name, "enabled": on}, **more)


def trust_of(list_path):
    """The trust file beside a list (host/mods_trust.c mods_trust_path, nx2/exefs_patches.py trust_file): mods.json's is
    mods-trust.json, an instance's x.json x-trust.json"""
    p = Path(list_path)
    return p.with_name((p.name[:-5] if p.name.endswith(".json") else p.name) + "-trust.json")


def trusted(list_path):
    """{id: what the trust file keeps ("accepted", "granted")} of the trust file beside a list, {} with none"""
    t = trust_of(list_path)
    return {e["id"]: {k: v for k, v in e.items() if k != "id"} for e in read(t)["mods"]} if t.exists() else {}


def put_list(list_path, entries):
    """mods.json at list_path with entries, each one's "accepted" put in the trust file beside it instead, where the game and
    the build read acceptance (the confined game cannot write it)"""
    trust = [{"id": e["id"], "accepted": e["accepted"]} for e in entries if "accepted" in e]
    Path(list_path).write_text(json.dumps({"mods": [{k: v for k, v in e.items() if k != "accepted"} for e in entries]}),
                               encoding="utf-8")
    trust_of(list_path).write_text(json.dumps({"mods": trust}), encoding="utf-8")


def no_mods(built, tmp):
    # no mods folder, and a mods folder with nothing in it: nothing counts as changed since the start (the menu asked to
    # restart at every close), and nothing is written
    for name, make in (("none", False), ("empty", True)):
        g = Game(built, tmp / ("nomods-" + name), [])
        if make:
            (g.dir / "mods").mkdir()
        start, end, log = g.run()
        need(start == end == [] and "changed 0" in log, "no mods (%s): the mods count as changed:\n%s" % (name, log))
        need(not (g.dir / "mods.json").exists() and not (g.dir / "modcache").exists(),
             "no mods (%s): something was written: %r" % (name, sorted(p.name for p in g.dir.iterdir())))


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
    was = os.stat(path).st_ino   # (written whole: a new file moved over the old one, never the old one written into)
    g.run(ops=["edit", 0, 1])
    need(read(path)["mods"][0] == entry("a", True) and os.stat(path).st_ino != was and not (g.dir / "mods.json.new").exists(),
         "mods.json was written in place, or its new file was left behind")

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
    # (no mods and no list in the user folder: no note is written into the game folder; the build reads the game folder's
    # list, as it does when a note names a file that is not there)
    g = Game(built, tmp / "no-mods", [])
    user = g.top / "user-folder"
    user.mkdir()
    note = g.dir / "modcache" / "mods_json.txt"
    g.run("--user", str(user))
    need(not note.exists(), "no mods: a note was written with no list to name")
    order, named = g.build_order()
    need(order == [] and same_file(named, g.dir / "mods.json"), "no mods: the build after: %r %s" % (order, named))
    g.run()
    need(not note.exists(), "no mods: the note stays when the game is started by itself")
    print("ok: mods.json beside the settings file (the game folder, --user, HOS_OPTIONS_FILE); the build names the same file")


LAUNCHER = '''{ "profile": "randomizer",
  "mods": [ { "id": "local/b", "enabled": true, "version": "1.2.0", "pin": {"a":[1,2.50,"x"]} },
            { "id": "mooki/heart-tracker", "enabled": true, "version": "1.2.0" },
            { "id": "local/gone", "note": "kept", "enabled": false },
            { "id": "local/a", "enabled": false } ],
  "cheats": { "cheat_00000001": false, "cheat_00000002": "later" },
  "room": { "sync": [true, null] } }
'''


def named_list(built, tmp):
    """HOS_MODS_LIST: the launcher names the list for an instance; nothing is carried into it, no note is left, and a note an
    earlier start left is taken away (a build without --mods must not read another list's acceptance)"""
    g = Game(built, tmp / "named", ["a", "b", "c"])
    user, inst, own = g.top / "user-folder", g.top / "instance", g.top / "own"
    for d in (user, inst, own):
        d.mkdir()
    mine = [("a", False), ("c", True), ("b", True)]
    start, end, log = g.run(ops=["edit", 0, 0, "edit", 2, 2])   # (by itself first: the game folder's list)
    need(end == mine, "by itself: %r" % end)
    # (a start through another user folder (the game folder's list copied there) leaves the note a build follows;
    # HOS_MODS_LIST's next start takes it away)
    other = g.top / "other-user"
    other.mkdir()
    g.run("--user", str(other))
    need((g.dir / "modcache" / "mods_json.txt").exists(), "a start with a user folder left no note for the build")
    beside = (g.dir / "mods.json").read_bytes()
    old_text = "off b\n"
    (g.dir / "longshot_mods.txt").write_text(old_text, encoding="utf-8")
    named = inst / "mods.json"
    by_name = [("a", True), ("b", True), ("c", True)]
    start, end, log = g.run("--user", str(user), ops=["edit", 2, 0], HOS_MODS_LIST=str(named))
    need(start == by_name and end == [("a", True), ("b", True), ("c", False)],
         "HOS_MODS_LIST with no file yet: every mod on, by name (nothing carried): %r -> %r" % (start, end))
    need(read(named) == {"mods": [entry("a", True), entry("b", True), entry("c", False)]}, "HOS_MODS_LIST: the file written")
    need((g.dir / "mods.json").read_bytes() == beside and not (user / "mods.json").exists() and "copied" not in log and
         (g.dir / "longshot_mods.txt").read_text(encoding="utf-8") == old_text and not (g.dir / "longshot_mods.txt.imported").exists(),
         "HOS_MODS_LIST: another list was written, carried or imported:\n" + log)
    need(not (g.dir / "modcache" / "mods_json.txt").exists() and "mods_json.txt is taken away" in log,
         "HOS_MODS_LIST: an older note was left for the build:\n" + log)
    need("the list (the order and the switches) is" not in log and "no list yet (%s)" % named in log, "the log of the first start:\n" + log)
    # (the build given the same file, make_game.py --mods: it counts before --user and HOS_OPTIONS_FILE, and the game folder's
    # lists are not read in its place)
    for told in ({}, {"user": str(user)}, {"HOS_OPTIONS_FILE": str(own / "own.ini")}):
        order, path = g.build_order(mods=str(named), **told)
        need(order == end and same_file(path, named), "the build given --mods (%r) reads %r from %s" % (told, order, path))
    gone = inst / "gone.json"
    order, path = g.build_order(mods=str(gone))
    need(order == by_name and same_file(path, gone), "the build given a --mods file that is not there yet: %r" % order)
    # (the next start reads it; it counts before a settings file of the run's own, whose folder's list is left alone)
    start, end, log = g.run("--user", str(user), HOS_MODS_LIST=str(named), HOS_OPTIONS_FILE=str(own / "own.ini"))
    need(start == [("a", True), ("b", True), ("c", False)] and "the list (the order and the switches) is %s" % named in log,
         "HOS_MODS_LIST, the next start: %r\n%s" % (start, log))
    need(not (own / "mods.json").exists(), "HOS_MODS_LIST: HOS_OPTIONS_FILE's folder got a list")
    # (without it again: the game folder's list, as it was)
    start, end, log = g.run()
    need(start == mine, "by itself after HOS_MODS_LIST: %r" % start)
    print("ok: HOS_MODS_LIST names the list, ahead of the settings file's folder; nothing is carried into it, no note is left "
          "and an older one is taken away")


def safe_start(built, tmp):
    """HOS_NO_MODS: a start with no mods, the list left as it is"""
    g = Game(built, tmp / "safe", ["a", "b"])
    inst = g.top / "instance"
    inst.mkdir()
    named = inst / "mods.json"
    start, end, log = g.run(ops=["edit", 0, 0], HOS_MODS_LIST=str(named))
    need(end == [("a", False), ("b", True)] and named.exists(), "before the safe start: %r" % end)
    was = named.read_bytes()
    for env in ({"HOS_NO_MODS": "1"}, {"HOS_NO_MODS": "1", "HOS_MODS_LIST": str(named)}):
        start, end, log = g.run(ops=["edit", 0, 1, "edit", 1, 2], **env)
        need(start == end == [] and "changed 0" in log, "HOS_NO_MODS: mods were loaded: %r\n%s" % (start, log))
        told = [line for line in log.splitlines() if "HOS_NO_MODS" in line]
        need(len(told) == 1 and told[0].startswith("log: mods: off for this start (HOS_NO_MODS)") and "built into the game" in told[0],
             "HOS_NO_MODS: the log does not say it in one line:\n" + log)
        need(named.read_bytes() == was and not (g.dir / "mods.json").exists() and not (g.dir / "modcache").exists(),
             "HOS_NO_MODS: a list was written: %r" % sorted(p.name for p in g.dir.iterdir()))
    start, end, log = g.run(HOS_NO_MODS="0", HOS_MODS_LIST=str(named))
    need(start == [("a", False), ("b", True)] and "HOS_NO_MODS" not in log, "HOS_NO_MODS=0: %r\n%s" % (start, log))
    print("ok: HOS_NO_MODS starts with no mods and leaves the list as it is")


def system_switch(built, tmp):
    """A system mod's one switch: mods.json's entry, else its legacySwitch's line once, else its default"""
    sysmod = {"T_SYSTEM_MOD": "system/discord 1 discord_status"}
    for players in ([], ["a"]):
        g = Game(built, tmp / ("system-%d" % len(players)), players)
        ini = g.dir / "longshot_options.ini"
        ini.write_text("game_frame_rate_cap=2\ndiscord_status=0\n", encoding="utf-8")
        start, end, log = g.run(**sysmod)
        what = "%s mods of the player's" % ("with" if players else "no")
        need(start[:1] == [("system/discord", False)], "legacySwitch (%s): discord_status=0 is not its switch: %r\n%s"
             % (what, start, log))
        need(any("discord_status=0, its switch before it was a mod, carried over once" in l for l in log.splitlines()),
             "legacySwitch (%s): the log does not say it was carried over:\n%s" % (what, log))
        listed = [e for e in read(g.dir / "mods.json")["mods"] if e["id"] == "system/discord"]
        need(listed == [{"id": "system/discord", "enabled": False}], "legacySwitch (%s): not written once as its entry: %r"
             % (what, read(g.dir / "mods.json")))
        ini.write_text("discord_status=1\n", encoding="utf-8")   # (changed since: mods.json's entry is the switch now)
        start, end, log = g.run(**sysmod)
        need(start[:1] == [("system/discord", False)] and "carried over" not in log,
             "legacySwitch (%s): the line is read again over mods.json's entry: %r" % (what, start))
        start, end, log = g.run(ops=["edit", 0, 1], **sysmod)   # (the Mods tab's switch, then the next start)
        start, end, log = g.run(**sysmod)
        need(start[:1] == [("system/discord", True)], "the system mod's switch (%s) is not mods.json's at the next start: %r"
             % (what, start))
    # the default (discord_status=1, a mod on by default): nothing written; no legacySwitch: the line means nothing
    for env, line in ((sysmod, "discord_status=1"), ({"T_SYSTEM_MOD": "system/discord 1 -"}, "discord_status=0")):
        g = Game(built, tmp / ("system-default-" + env["T_SYSTEM_MOD"][-1]), [])
        (g.dir / "longshot_options.ini").write_text(line + "\n", encoding="utf-8")
        start, end, log = g.run(**env)
        need(start == [("system/discord", True)] and not (g.dir / "mods.json").exists(),
             "%s with %s: %r, mods.json %s" % (line, env, start, (g.dir / "mods.json").exists()))
    # Safe start: mods.json's switch is read, nothing is written; the line taken for this start alone
    g = Game(built, tmp / "system-safe", ["a"])
    (g.dir / "longshot_options.ini").write_text("discord_status=0\n", encoding="utf-8")
    start, end, log = g.run(HOS_NO_MODS="1", ops=["edit", 0, 1], **sysmod)
    need(start == [("system/discord", False)] and not (g.dir / "mods.json").exists(),
         "Safe start, no mods.json: %r, written %s" % (start, (g.dir / "mods.json").exists()))
    (g.dir / "mods.json").write_text(json.dumps({"mods": [{"id": "system/discord", "enabled": True}]}), encoding="utf-8")
    was = (g.dir / "mods.json").read_bytes()
    start, end, log = g.run(HOS_NO_MODS="1", ops=["edit", 0, 0], **sysmod)
    need(start == [("system/discord", True)] and (g.dir / "mods.json").read_bytes() == was,
         "Safe start: mods.json's switch not read, or written: %r" % start)
    print("ok: a system mod's switch is mods.json's (with or without mods, Safe start reading it only); its legacySwitch "
          "line taken once, written as its entry")


def fnv32(raw):
    h = 0x811C9DC5
    for b in raw:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h


def code_hash(folder):
    """A mod's code as mods-trust.json's "accepted" keeps it, worked out here on its own (host/mods.c code_hash, nx2/exefs_patches.py
    code_hash): SHA-256 over each .ips, .pchtxt and subsdk* file of the exefs folder by its name's bytes, each as its name, a
    0 byte, its size (8 bytes, little-endian) and its bytes: "sha256:<64 hex>" (a hash an update cannot be made to collide
    with, as it could with FNV-1a)"""
    h = hashlib.sha256()
    names = sorted((n for n in os.listdir(folder) if n.lower().endswith((".ips", ".pchtxt")) or n.lower().startswith("subsdk")),
                   key=lambda n: n.encode("utf-8"))
    for n in names:
        raw = (Path(folder) / n).read_bytes()
        h.update(n.encode("utf-8") + b"\0" + len(raw).to_bytes(8, "little") + raw)
    return "sha256:" + h.hexdigest()


def code_mods(built, tmp):
    """A mod with code is off when found and asks first; accepted, its hash is kept and a change asks again"""
    g = Game(built, tmp / "code", ["files", "patch"])
    exefs = g.dir / "mods" / "patch" / "exefs"
    exefs.mkdir()
    (exefs / "a.pchtxt").write_text("@nsobid-00\n")
    (exefs / "subsdk9").write_bytes(b"a code module")
    (exefs / "readme.txt").write_text("not code")
    start, end, log = g.run(ops=["code", 1, "code", 0, "note", 1])
    need(start == end == [("files", True), ("patch", False)], "a mod with code is not off when found: %r" % start)
    need("code 1 1 This mod changes the game's code (1 patch file and 1 code module in its exefs folder)" in log and
         "code 0 0" in log and "patch: off: it changes the game's code" in log and "Off until you accept its warning" in log,
         "the warning, the log or the note of a mod that asks:\n" + log)
    need(not (g.dir / "mods.json").exists(), "a mod that asks wrote the list")
    start, end, log = g.run(ops=["edit", 1, 1])
    need(end == [("files", True), ("patch", False)] and "not switched on" in log and not (g.dir / "mods.json").exists(),
         "On turned a mod that asks on:\n" + log)
    want = code_hash(exefs)
    start, end, log = g.run(ops=["edit", 1, 4, "code", 1])
    need(end == [("files", True), ("patch", True)] and "code 1 0" in log and "changed 1" in log, "Accept:\n" + log)
    need(read(g.dir / "mods.json") == {"mods": [entry("files", True), entry("patch", True)]} and
         read(trust_of(g.dir / "mods.json")) == {"mods": [{"id": "local/patch", "accepted": want}]},
         "Accept does not keep the code's hash in mods-trust.json alone: %s" % trusted(g.dir / "mods.json"))
    start, end, log = g.run(ops=["code", 1])
    need(start == [("files", True), ("patch", True)] and "code 1 0" in log, "accepted, the next start: %r\n%s" % (start, log))
    (exefs / "readme.txt").write_text("changed, still not code")
    start, end, log = g.run()
    need(start == [("files", True), ("patch", True)], "a file that is not code asked again: %r" % start)
    # (its code changes: off, asked again; the file is left as it is until Accept)
    (exefs / "a.pchtxt").write_text("@nsobid-00\n@flag offset_shift 0x100\n")
    was = (g.dir / "mods.json").read_bytes(), trust_of(g.dir / "mods.json").read_bytes()
    start, end, log = g.run(ops=["code", 1, "note", 1])
    need(start == [("files", True), ("patch", False)] and "code 1 1 Its code has changed since you accepted it." in log and
         "has changed since it was accepted" in log and
         ((g.dir / "mods.json").read_bytes(), trust_of(g.dir / "mods.json").read_bytes()) == was,
         "a changed patch file does not ask again:\n" + log)
    g.run(ops=["edit", 1, 4])
    need(trusted(g.dir / "mods.json")["local/patch"] == {"accepted": code_hash(exefs)}, "accepted again")
    print("ok: a mod with code is off when found, asks first, keeps its accepted hash, and asks again when its code changes")


def code_migration(built, tmp):
    """The builds before the warning: a mod whose patch files the last build applied is taken once, its hash kept"""
    for case in ("listed", "no-list", "changed", "accepted-other"):
        g = Game(built, tmp / ("migrate-" + case), ["old"])
        exefs = g.dir / "mods" / "old" / "exefs"
        exefs.mkdir()
        raw = b"@nsobid-00\n"
        (exefs / "x.pchtxt").write_bytes(raw)
        (g.dir / "exefs_patches.txt").write_text("# list\nold\tx.pchtxt\t%08x\tcode\t\n" % fnv32(raw), encoding="utf-8")
        if case != "no-list":
            more = {"accepted": "fnv1a64:0000000000000000"} if case == "accepted-other" else {}
            put_list(g.dir / "mods.json", [entry("old", True, **more)])
        if case == "changed":   # (changed since the build: not what the game runs, asked)
            (exefs / "x.pchtxt").write_bytes(raw + b"@flag offset_shift 0x100\n")
        before = (g.dir / "mods.json").read_bytes() if (g.dir / "mods.json").exists() else None
        start, end, log = g.run()
        if case in ("listed", "no-list"):
            need(start == [("old", True)] and "taken as accepted" in log and
                 ((g.dir / "mods.json").read_bytes() if (g.dir / "mods.json").exists() else None) == before and
                 trusted(g.dir / "mods.json") == {"local/old": {"accepted": code_hash(exefs)}},
                 "migration (%s): %r\n%s" % (case, start, log))
            start, end, log = g.run()
            need(start == [("old", True)] and "taken as accepted" not in log, "migration (%s) is not once:\n%s" % (case, log))
        else:
            need(start == [("old", False)] and "taken as accepted" not in log and
                 (g.dir / "mods.json").read_bytes() == before, "no migration (%s): %r\n%s" % (case, start, log))
    print("ok: the migration: a mod the last build applied is taken once, its hash kept; a changed one or one accepted "
          "otherwise asks")


def trust_file(built, tmp):
    """Code acceptance and the unsafe tier's grants are read from mods-trust.json only, which the confined game cannot write
    (docs/dev/reference/mods.md, the trust file): an "accepted" in mods.json is no acceptance, in the game and in the build,
    and the mod asks once more; a "granted" in mods.json gives none of native, memory.read, memory.write or hooks.unsafe,
    which the trust file's "granted" gives (what the loader is told: the stub's T_MANIFEST mods, tests/modrt_stub.py)"""
    g = Game(built, tmp / "trust", ["files"])
    exefs = g.dir / "mods" / "patch" / "exefs"
    exefs.mkdir(parents=True)
    (exefs / "a.pchtxt").write_text("@nsobid-00\n")
    want = code_hash(exefs)
    (g.dir / "mods.json").write_text(json.dumps({"mods": [entry("files", True), entry("patch", True, accepted=want)]}),
                                     encoding="utf-8")
    start, end, log = g.run(ops=["code", 1])
    need(start == [("files", True), ("patch", False)] and "code 1 1" in log and "it has not been accepted" in log,
         "an acceptance in mods.json is taken: %r\n%s" % (start, log))
    with clean_env():
        need("patch" in ep.mods_in_order(str(g.dir))[1], "the build takes an acceptance in mods.json")
    trust_of(g.dir / "mods.json").write_text(json.dumps({"mods": [{"id": "local/patch", "accepted": want}]}), encoding="utf-8")
    start, end, log = g.run(ops=["code", 1])
    need(start == [("files", True), ("patch", True)] and "code 1 0" in log, "an acceptance in mods-trust.json is not taken:\n" + log)
    with clean_env():
        need("patch" not in ep.mods_in_order(str(g.dir))[1], "the build does not take an acceptance in mods-trust.json")
    # (a manifest mod, as the stub's loader names it: its native/ code is accepted in the trust file alone, and its unsafe
    # grants are the trust file's, its others mods.json's)
    nat = g.dir / "mods" / "nat"
    (nat / "native").mkdir(parents=True)
    (nat / "mod.json").write_text("{}")
    (nat / "native" / "a.c").write_text("int a;")
    (g.dir / "mods.json").write_text(json.dumps({"mods": [entry("files", True), {"id": "t/nat", "enabled": True,
                                     "accepted": "x", "granted": ["storage", "native", "memory.write"]}]}), encoding="utf-8")
    trust_of(g.dir / "mods.json").write_text(json.dumps({"mods": [{"id": "t/nat", "granted": ["hooks.unsafe", "storage"]}]}),
                                             encoding="utf-8")
    start, end, log = g.run(T_MANIFEST="1")
    listed = [l for l in log.splitlines() if l.startswith("listed t/nat ")]
    need(listed and json.loads(listed[0].split(" ", 2)[2]) == ["storage", "hooks.unsafe"],
         "the loader is told grants of mods.json's unsafe tier, or not the trust file's: %r" % listed)
    need("t/nat: off: it changes the game's code" in log, "a native mod accepted in mods.json is taken:\n" + log)
    print("ok: code acceptance and the unsafe grants are mods-trust.json's: in mods.json they count for nothing")


class clean_env:
    """The build's readers (nx2/exefs_patches.py) with none of the run's switches that move the mods or their list"""
    NAMES = ("HOS_OPTIONS_FILE", "HOS_MODS", "HOS_MODS_LIST", "HOS_NO_MODS")

    def __enter__(self):
        self.kept = {n: os.environ.pop(n) for n in self.NAMES if n in os.environ}

    def __exit__(self, *exc):
        os.environ.update(self.kept)


def forged_lines(built, tmp):
    """exefs_patches.txt's names, and the migration only from a list a build before wrote: a mod named so that its line forges
    another mod's ("x\\nb_victim\\tv.pchtxt\\t<fnv32>\\tcode\\tz") gets no line, and a list with LIST_HEADER is never migrated
    from, in the game and in the build; a mod whose name or a code file's holds a tab or a line break, or is not UTF-8, is
    never accepted"""
    raw = b"@nsobid-00\n"
    forged = "x\nb_victim\tv.pchtxt\t%08x\tcode\tz" % fnv32(raw)
    # (the build's list: no line for a name with a tab or a line break, a comment counting them, a note's breaks as spaces)
    listing = tmp / "forged-list.txt"
    said = []
    ep.write_list([{"mod": forged, "file": "z.pchtxt", "hash": "", "kind": "unaccepted", "note": "", "on": True, "switch": None},
                   {"mod": "ok", "file": "a\tb.pchtxt", "hash": "", "kind": "unaccepted", "note": "", "on": True, "switch": None},
                   {"mod": "ok", "file": "x.pchtxt", "hash": "%08x" % fnv32(raw), "kind": "code", "note": "one\ttwo\nthree\rfour",
                    "on": True, "switch": None}], str(listing), said.append)
    lines = listing.read_text(encoding="utf-8").split("\n")
    need(lines[0].startswith(ep.LIST_HEADER + "%d:" % ep.LIST_FORMAT) and lines[1].startswith("# 2 files left out") and
         lines[2:] == ["ok\tx.pchtxt\t%08x\tcode\tone two three four" % fnv32(raw), ""] and len(said) == 2,
         "exefs_patches.txt with names that hold tabs or line breaks: %r %r" % (lines, said))
    # (the migration: from a list of a build before, once; never from one with the header, whatever lines it has)
    g = Game(built, tmp / "forged", ["b_victim"])
    victim = g.dir / "mods" / "b_victim"
    (victim / "exefs").mkdir()
    (victim / "exefs" / "v.pchtxt").write_bytes(raw)
    line = "b_victim\tv.pchtxt\t%08x\tcode\t\n" % fnv32(raw)
    with clean_env():
        for head, taken in (("# list\n", True), (ep.LIST_HEADER + "2: a list of this branch's builds\n", False)):
            (g.dir / "exefs_patches.txt").write_text(head + line, encoding="utf-8")
            for kept in (g.dir / "mods.json", trust_of(g.dir / "mods.json")):   # (no acceptance of the run before)
                kept.unlink(missing_ok=True)
            need(ep.taken_before(str(g.dir), "b_victim", str(victim)) == taken and
                 ("b_victim" in ep.mods_in_order(str(g.dir))[1]) != taken,
                 "the build migrates (%s) from %r" % (not taken, head))
            start, end, log = g.run()
            need(start == [("b_victim", taken)] and ("taken as accepted" in log) == taken,
                 "the game migrates (%s) from %r: %r\n%s" % (not taken, head, start, log))
        if WINDOWS:   # (a tab, a line break or a name that is not UTF-8 in a folder's name: not on Windows)
            print("ok: exefs_patches.txt leaves out names with tabs or line breaks; a list with the header is never migrated from")
            return
        (g.dir / "mods.json").unlink(missing_ok=True)   # (the start before wrote none: a mod that asks writes no list)
        trust_of(g.dir / "mods.json").unlink(missing_ok=True)
        (g.dir / "exefs_patches.txt").write_text("# list\n" + line, encoding="utf-8")   # (a build's from before: b_victim taken)
        odd = b"\xffodd".decode("utf-8", "surrogateescape")
        for name, code in ((forged, "z.pchtxt"), ("tabbed", "a\tb.pchtxt"), (odd, "a.pchtxt")):
            (g.dir / "mods" / name / "exefs").mkdir(parents=True)
            (g.dir / "mods" / name / "exefs" / code).write_bytes(raw)
        asks = ep.mods_in_order(str(g.dir))[1]
        need(sorted(asks) == sorted([forged, "tabbed", odd]) and all(asks[n] == ep.UNNAMED for n in asks),
             "the build takes a mod whose name, or a code file's, holds a tab or a line break or is not UTF-8: %r" % asks)
        start, end, log = g.run(ops=["code", 1, "code", 2, "code", 3, "edit", 1, 4, "edit", 2, 4, "edit", 3, 4])
        need(start[0] == ("b_victim", True) and [on for _, on in start[1:]] == [False] * 3 and
             [on for _, on in end[1:]] == [False] * 3, "a mod whose name the lists cannot hold is on, or accepted: %r %r" % (start, end))
        for i in (1, 2, 3):
            need("code %d 1 This mod changes the game's code (1 patch file in its exefs folder), and its folder's name or the name "
                 "of one of those files is not UTF-8 text or holds a tab or a line break, so it cannot be accepted" % i in log,
                 "the warning of mod %d does not say why it cannot be accepted:\n%s" % (i, log))
        taken_lines = [line for line in log.splitlines() if "taken as accepted" in line]
        need(len(taken_lines) == 1 and taken_lines[0].startswith("log: mods: b_victim:") and
             (not (g.dir / "mods.json").exists() or "accepted" not in json.dumps(read(g.dir / "mods.json")["mods"])) and
             sorted(trusted(g.dir / "mods.json")) == ["local/b_victim"],
             "a mod whose name the lists cannot hold was taken or accepted:\n" + log)
    print("ok: exefs_patches.txt leaves out names with tabs or line breaks; a list with the header is never migrated from; a "
          "mod whose names the lists cannot hold is never accepted, in the game and in the build")


def migration_kinds(built, tmp):
    """The migration's one rule, in the game (built_before) and in the build (taken_before): a line's kind exactly code, data or
    empty, then a tab or the line's end (a carriage return before the line feed too); not code+switch<n> or any other word
    that starts like one; the first line for a file counts; a line starting with '#' is a comment; a list with a line of
    more fields than the format's five (a name held a tab) is not migrated from"""
    raw = b"@nsobid-00\n"
    h = fnv32(raw)
    cases = [("code\t\n", True), ("data\t\n", True), ("empty\t\n", True), ("code\n", True), ("code\r\n", True), ("code", True),
             ("code+switch0\t\n", False), ("codex\t\n", False), ("data+switch3\t\n", False), ("emptyish\t\n", False),
             ("module\t\n", False), ("unaccepted\t\n", False), ("other\t\n", False), ("code\rx\t\n", False),
             ("unaccepted\t\n{line}code\t\n", False), ("code\t\n{line}unaccepted\t\n", True),
             # (another line with more fields than the format has: a name with a tab, which may forge lines: the whole list
             # is refused, on both sides)
             ("code\t\nx\tb\tz.ips\t00000000\tcode\t\n", False), ("code\tnote with spaces\n", True)]
    with clean_env():
        for i, (tail, taken) in enumerate(cases):
            g = Game(built, tmp / ("kinds-%d" % i), ["old"])
            mod = g.dir / "mods" / "old"
            (mod / "exefs").mkdir()
            (mod / "exefs" / "x.pchtxt").write_bytes(raw)
            line = "old\tx.pchtxt\t%08x\t" % h
            (g.dir / "exefs_patches.txt").write_bytes(("# list\n" + line + tail.replace("{line}", line)).encode("utf-8"))
            build = ep.taken_before(str(g.dir), "old", str(mod))
            start, end, log = g.run()
            need(build == taken and start == [("old", taken)] and ("taken as accepted" in log) == taken,
                 "the migration from a line %r: the build %s, the game %r (want %s)\n%s" % (tail, build, start, taken, log))
        g = Game(built, tmp / "kinds-hash", ["#hash"])   # (a mod named like a comment: never taken, on either side)
        mod = g.dir / "mods" / "#hash"
        (mod / "exefs").mkdir()
        (mod / "exefs" / "x.pchtxt").write_bytes(raw)
        (g.dir / "exefs_patches.txt").write_text("# list\n#hash\tx.pchtxt\t%08x\tcode\t\n" % h, encoding="utf-8")
        start, end, log = g.run()
        need(not ep.taken_before(str(g.dir), "#hash", str(mod)) and start == [("#hash", False)] and "taken as accepted" not in log,
             "a mod whose name starts with # is taken from a comment line: %r\n%s" % (start, log))
    print("ok: the migration's kinds are one rule in the game and the build: code, data or empty exactly")


def accepted_twice(built, tmp):
    """"accepted" twice in a mod's entry: the first counts, in the game (mods_list_mod_string) and in the build (parse_entries),
    in either order; one that is not a string (null too) matches no hash and is no migration, on both sides"""
    raw = b"@nsobid-00\n"
    with clean_env():
        for i, (values, old_list, taken) in enumerate((
                (("{right}", "{wrong}"), False, True), (("{wrong}", "{right}"), False, False),
                (("{right}", None), False, True), ((None, "{right}"), False, False),
                ((None,), True, False), ((7,), True, False))):
            g = Game(built, tmp / ("twice-%d" % i), ["twice"])
            exefs = g.dir / "mods" / "twice" / "exefs"
            exefs.mkdir()
            (exefs / "x.pchtxt").write_bytes(raw)
            right, wrong = code_hash(exefs), "fnv1a64:0000000000000000"
            if old_list:   # (the last build applied it: an entry whose "accepted" is there but no string is still no migration)
                (g.dir / "exefs_patches.txt").write_text("# list\ntwice\tx.pchtxt\t%08x\tcode\t\n" % fnv32(raw), encoding="utf-8")
            keys = "".join(', "accepted": %s' % json.dumps(v.format(right=right, wrong=wrong) if isinstance(v, str) else v)
                           for v in values)
            (g.dir / "mods.json").write_text('{"mods": [{"id": "local/twice", "enabled": true}]}', encoding="utf-8")
            trust_of(g.dir / "mods.json").write_text('{"mods": [{"id": "local/twice"%s}]}' % keys, encoding="utf-8")
            first = values[0].format(right=right, wrong=wrong) if isinstance(values[0], str) else ""
            need(ep.read_entries(str(trust_of(g.dir / "mods.json"))) == [("local/twice", True, first)],
                 "the build's reader takes another \"accepted\" than the first: %r" %
                 ep.read_entries(str(trust_of(g.dir / "mods.json"))))
            build = "twice" not in ep.mods_in_order(str(g.dir))[1]
            start, end, log = g.run()
            need(build == taken and start == [("twice", taken)] and "taken as accepted" not in log,
                 "\"accepted\" %r: the build takes it %s, the game %r (want %s)\n%s" % (keys, build, start, taken, log))
    print("ok: \"accepted\" twice: the first counts in the game and the build; one that is not a string matches nothing")


def patch_sets(built, tmp):
    """A folder in atmosphere/exefs_patches/ is a patch set (its patch files right in it its code) only without a romfs, exefs
    or cheats folder, in the game (find_mods) and in the build (patch_set): one that has such a folder is a mod of the usual
    layout, its code in its exefs folder. The game's hash (kept at Accept) is the build's for each layout"""
    g = Game(built, tmp / "sets", [])
    sets = g.dir / "mods" / "pack" / "atmosphere" / "exefs_patches"
    put = lambda path, data: (path.parent.mkdir(parents=True, exist_ok=True), path.write_bytes(data))   # noqa: E731
    put(sets / "both" / "x.ips", b"PATCH" + b"EOF")         # (a romfs folder beside it: no code, x.ips is not its code)
    put(sets / "both" / "romfs" / "a.txt", b"a file")
    put(sets / "pure" / "w.ips", b"PATCH" + b"EOF")         # (a patch set: w.ips is its code)
    put(sets / "withexefs" / "y.ips", b"PATCH" + b"EOF")    # (an exefs folder: its z.pchtxt is the code, y.ips is not)
    put(sets / "withexefs" / "exefs" / "z.pchtxt", b"@nsobid-00\n")
    with clean_env():
        found = dict(ep.find_mods(str(g.dir / "mods")))
        names = ["pack/atmosphere/exefs_patches/" + n for n in ("both", "pure", "withexefs")]
        need(sorted(found) == names and [ep.patch_set(found[n]) for n in names] == [False, True, False],
             "the build's patch sets: %r" % {n: ep.patch_set(p) for n, p in found.items()})
        hashes = [ep.code_hash(found[n]) for n in names]
        need(hashes == [None, code_hash(sets / "pure"), code_hash(sets / "withexefs" / "exefs")],
             "the build's code of each layout: %r" % hashes)
        start, end, log = g.run(ops=["code", 0, "edit", 1, 4, "edit", 2, 4])
        need(start == [(names[0], True), (names[1], False), (names[2], False)] and "code 0 0" in log and
             end == [(n, True) for n in names], "the game's patch sets: %r %r\n%s" % (start, end, log))
        kept = {i: e.get("accepted") for i, e in trusted(g.dir / "mods.json").items()}
        need(kept.get("local/" + names[1]) == hashes[1] and kept.get("local/" + names[2]) == hashes[2],
             "the game's hash is not the build's: game %r, build %r" % (kept, hashes))
        asks = ep.mods_in_order(str(g.dir))[1]
        need(not asks, "the build does not take what the game accepted: %r" % asks)
    print("ok: a patch set is one with no romfs, exefs or cheats folder, in the game and the build, and their hashes agree")


class fake_build:
    """exefs_patches.collect and exefs_modules.collect with no game code (as build_entry has them): every file read counts as
    one that changes code; .opened holds the names of the files the build opens through nx2/exefs_patches.py (code_bytes,
    which nx2/exefs_modules.py reads modules with too)"""

    def __enter__(self):
        import builtins
        self.opened = []
        fakes = {"kit": types.ModuleType("kit"), "nso2": types.ModuleType("nso2"), "nso": types.ModuleType("nso")}
        fakes["nso"].Nso = lambda path: None
        self.modules = {name: sys.modules.get(name) for name in fakes}
        sys.modules.update(fakes)
        self.kept = {name: getattr(ep, name) for name in ("Main", "classify_file", "port_sites", "parse_file", "make_returns",
                                                          "refuse_site_clashes")}
        ep.Main, ep.classify_file = (lambda nso_main: None), (lambda main, name, raw: ("code", "", {}))
        ep.port_sites, ep.parse_file = (lambda main: []), (lambda main, name, raw: {})
        ep.make_returns = lambda main, files, log=print: []
        ep.refuse_site_clashes = lambda main, files: []   # (the hook sites are found in the game's code: there is none here)
        ep.open = lambda path, *a, **k: (self.opened.append(os.path.basename(str(path))), builtins.open(path, *a, **k))[1]
        ep._read.clear()
        return self

    def __exit__(self, *exc):
        for name, module in self.modules.items():
            if module is None:
                sys.modules.pop(name, None)
            else:
                sys.modules[name] = module
        for name, value in self.kept.items():
            setattr(ep, name, value)
        del ep.open


def patch_set_modules(built, tmp):
    """A subsdk, main, rtld or sdk file in a patch set's folder is no code module, in the game (exefs_status) as in the build
    (nx2/exefs_modules.py module_files reads exefs folders only) and in the hash (code_hash: a patch set's patch files)"""
    g = Game(built, tmp / "set-modules", [])
    folder = g.dir / "mods" / "pack" / "atmosphere" / "exefs_patches" / "set"
    folder.mkdir(parents=True)
    (folder / "w.ips").write_bytes(b"PATCH" + b"EOF")
    for name in ("subsdk0", "main", "sdk"):
        (folder / name).write_bytes(b"NSO0" + bytes(60))
    import exefs_modules
    with clean_env():
        need(ep.code_hash(str(folder)) == code_hash_of(folder, ["w.ips"]) and exefs_modules.module_files(str(folder)) == ([], []),
             "the build takes a patch set's subsdk or main as code")
        start, end, log = g.run(ops=["edit", 0, 4, "note", 0])
        need(end == [("pack/atmosphere/exefs_patches/set", True)] and
             trusted(g.dir / "mods.json")["local/pack/atmosphere/exefs_patches/set"]["accepted"] == ep.code_hash(str(folder)), "the game's hash of a patch set with a subsdk file is not the build's:\n" + log)
        need("a code module" not in log and "replaces the game's own module" not in log and "cannot be loaded" not in log,
             "the game reads a patch set's subsdk or main as a module:\n" + log)
    print("ok: a subsdk, main or sdk file in a patch set is no module, in the game and the build")


def code_hash_of(folder, names):
    """code_hash over these files of folder only"""
    h = hashlib.sha256()
    for n in sorted(names, key=lambda n: n.encode("utf-8")):
        raw = (Path(folder) / n).read_bytes()
        h.update(n.encode("utf-8") + b"\0" + len(raw).to_bytes(8, "little") + raw)
    return "sha256:" + h.hexdigest()


def unread_files(built, tmp):
    """The files of a mod whose code is not accepted, or cannot be read (a code file over 64 MB), are not read: not by the
    build (listed without their FNV-1a, a module too) nor at the game's start; an accepted mod's files are read once for a
    whole build (its hash, the patch files' and the modules' collection), and those bytes are the ones built in"""
    g = Game(built, tmp / "unread", [])
    mods = g.dir / "mods"
    for name, files in (("big", ("a.pchtxt", "b.ips")), ("good", ("g.pchtxt",)), ("new", ("c.pchtxt", "subsdk0"))):
        (mods / name / "exefs").mkdir(parents=True)
        for f in files:
            (mods / name / "exefs" / f).write_bytes(b"@nsobid-00\n")
    with open(mods / "big" / "exefs" / "b.ips", "r+b") as f:   # (over 64 MB, sparse where the disk can)
        f.truncate((64 << 20) + 1)
    put_list(g.dir / "mods.json", [entry("big", True, accepted="fnv1a64:0000000000000000"),
                                   entry("good", True, accepted=code_hash(mods / "good" / "exefs"))])
    import exefs_modules
    with clean_env(), fake_build() as b:
        files = ep.collect(str(g.top / "exefs"), str(g.dir), lambda *_: None)
        modules = exefs_modules.collect(str(g.top / "exefs"), str(g.dir), None, lambda *_: None)
        got = [(f["mod"], f["file"], f["kind"], f["hash"]) for f in files]
        need(got == [("big", "a.pchtxt", "unaccepted", ""), ("big", "b.ips", "unaccepted", ""),
                     ("good", "g.pchtxt", "code", "%08x" % fnv32(b"@nsobid-00\n")), ("new", "c.pchtxt", "unaccepted", "")],
             "the build's patch files of mods not accepted, or unreadable: %r" % got)
        need([(f["mod"], f["file"], f["kind"], f["hash"], f["sha1"]) for f in modules] == [("new", "subsdk0", "unaccepted", "", "")],
             "the build's code module of a mod not accepted: %r" % modules)
        need(b.opened.count("g.pchtxt") == 1 and not set(b.opened) & {"a.pchtxt", "b.ips", "c.pchtxt", "subsdk0"},
             "the build reads files of mods not accepted, or an accepted one's more than once: %r" % b.opened)
    start, end, log = g.run(ops=["code", 0, "note", 0])
    need("code 0 1 This mod changes the game's code (2 patch files in its exefs folder), and one of those files cannot be read"
         in log and "big: ExeFS a.pchtxt: not applied, and not read: a code file of its mod cannot be read or is over 64 MB" in log
         and "big: ExeFS b.ips: not applied, and not read" in log, "the game's start with a code file over 64 MB:\n" + log)
    print("ok: the files of a mod not accepted or unreadable are not read, by the build or the game; an accepted one's once")


def held_whole(built, tmp):
    """Modding API spec 8.4: a mod that is on and whose code the build did not take (not built yet, edited since) is held
    back whole until a build: no RomFS file and no cheats of it are loaded, the Mods tab says it waits for a build, and the
    restart texts count it as needing one. Built in, it loads whole. Switched off with its code built in for good: its files
    go, and the tab says its code stays until the next build"""
    g = Game(built, tmp / "held", ["held"])
    mod = g.dir / "mods" / "held"
    (mod / "romfs" / "a.txt").write_text("a file")
    (mod / "cheats").mkdir()
    (mod / "exefs").mkdir()
    (mod / "exefs" / "x.pchtxt").write_bytes(b"@nsobid-00\n")
    accept = lambda on: put_list(g.dir / "mods.json", [entry("held", on, accepted=code_hash(mod / "exefs"))])   # noqa: E731
    built_list = lambda: (g.dir / "exefs_patches.txt").write_text(   # noqa: E731
        ep.LIST_HEADER + "2: made up\nheld\tx.pchtxt\t%08x\tcode\t\n" % fnv32((mod / "exefs" / "x.pchtxt").read_bytes()),
        encoding="utf-8")
    ops = ["romfs", "a.txt", "note", 0, "build", 0, "cheats", 0]
    waits = "note Waits for a build: its code is not in the game yet, so none of this mod is used, its files and cheats neither"
    accept(True)   # (accepted, never built: held)
    start, end, log = g.run(ops=ops)
    need(start == [("held", True)] and "romfs a.txt 0" in log and waits in log and "build 0 1" in log and "cheats 0 0" in log and
         "held: waits for a build" in log, "a mod whose code is not built in yet is not held back whole:\n" + log)
    built_list()   # (built in: loaded whole)
    start, end, log = g.run(ops=ops)
    need(start == [("held", True)] and "romfs a.txt 1" in log and "Waits for a build" not in log and "build 0 0" in log and
         "cheats 0 1" in log, "a mod whose code is built in is not loaded whole:\n" + log)
    (mod / "exefs" / "x.pchtxt").write_bytes(b"@nsobid-00\n@flag offset_shift 0x100\n")   # (edited since the build, accepted again)
    accept(True)
    start, end, log = g.run(ops=ops)
    need(start == [("held", True)] and "romfs a.txt 0" in log and waits in log and "build 0 1" in log and "cheats 0 0" in log,
         "a mod edited since the build is not held back whole:\n" + log)
    built_list()
    accept(False)   # (switched off, its code built in for good (no switch here): its files go, its code stays until a build)
    start, end, log = g.run(ops=ops)
    need(start == [("held", False)] and "romfs a.txt 0" in log and "build 0 1" in log and "cheats 0 0" in log and
         "note Off: its files and cheats are not used, but its code (ExeFS patches) stays in the game until the next build" in log,
         "a mod off with its code built in does not say its code stays until the next build:\n" + log)
    print("ok: a mod whose code the build did not take is held back whole, files and cheats too, and says it waits for a build")


def hooked_whole(built, tmp):
    """Modding API spec 8.4: a mod whose patch writes where Longshot hooks is refused whole by the build (every file and module
    of it "unsupported+hooked", exefs_patches.port_hooks; its modules by nx2/exefs_modules.py collect), and the game holds it
    back whole: no RomFS file and no cheats, the tab says why, and no build would change that (hos_mod_build 0)"""
    g = Game(built, tmp / "hooked", ["hooked"])
    mod = g.dir / "mods" / "hooked"
    (mod / "romfs" / "a.txt").write_text("a file")
    (mod / "cheats").mkdir()
    (mod / "exefs").mkdir()
    (mod / "exefs" / "x.pchtxt").write_bytes(b"@nsobid-00\n")
    (mod / "exefs" / "subsdk0").write_bytes(b"NSO0" + bytes(60))
    put_list(g.dir / "mods.json", [entry("hooked", True, accepted=code_hash(mod / "exefs"))])
    note = "its x.pchtxt changes main+1234, where Longshot hooks the game's code for widescreen: the whole mod is left out"
    import exefs_modules
    with clean_env(), fake_build():
        files = ep.collect(str(g.top / "exefs"), str(g.dir), lambda *_: None)
        ep.hooked_mods["hooked"] = note   # (as port_hooks leaves it for a mod it refused: no game code here to refuse it)
        modules = exefs_modules.collect(str(g.top / "exefs"), str(g.dir), None, lambda *_: None)
        need([(m["file"], m["kind"], m["note"], m.get("hooked")) for m in modules] == [("subsdk0", "unsupported", note, True)]
             and modules[0]["hash"], "the module of a mod refused for writing where Longshot hooks: %r" % modules)
        for f in files:   # (the patch file, as port_hooks refuses it)
            f["kind"], f["writes"], f["note"], f["hooked"] = "unsupported", [], note, True
        ep.write_list(files + modules, str(g.dir / "exefs_patches.txt"), log=lambda *_: None)
    text = (g.dir / "exefs_patches.txt").read_text(encoding="utf-8")
    need(text.count("\tunsupported+hooked\t" + note + "\n") == 2, "exefs_patches.txt's lines of a refused mod:\n" + text)
    start, end, log = g.run(ops=["romfs", "a.txt", "note", 0, "build", 0, "cheats", 0])
    need(start == [("hooked", True)] and "romfs a.txt 0" in log and "cheats 0 0" in log and "build 0 0" in log and
         "note Left out: " + note in log and "Waits for a build" not in log and
         "left out by the build" not in next(line for line in log.splitlines() if line.startswith("note "))
         and "hooked: left out whole: " + note in log, "a mod refused for writing where Longshot hooks is not held back whole:\n" + log)
    print("ok: a mod whose patch writes where Longshot hooks is refused whole, modules too, and held back whole by the game")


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
    # (the launcher writes the file while the game runs: its keys, its order and its switches are in what the game writes after it)
    later = g.top / "later.json"
    later.write_text(json.dumps({"profile": "vanilla", "mods": [entry("new", False, version="3.0.0"), entry("a", False)]}),
                     encoding="utf-8")
    start, end, log = g.run(ops=["copy", later, path, "edit", 1, 0])
    need(end == [("a", False), ("b", False), ("new", False)], "the list after the launcher's write: %r" % end)
    need(read(path) == {"profile": "vanilla", "mods": [entry("new", False, version="3.0.0"), entry("a", False), entry("b", False)]},
         "the launcher's write is not in what the game wrote after it:\n" + path.read_text(encoding="utf-8"))
    print("ok: unknown keys, values as written and a missing mod's entry are kept; a new mod is added")


def launcher_meanwhile(built, tmp):
    """The launcher changes the list while the game runs: the game's next write keeps it, but for what the tab changed"""
    g = Game(built, tmp / "meanwhile", ["a", "b", "c"])
    path, theirs = g.dir / "mods.json", g.top / "launcher.json"
    all_on = {"mods": [entry("a", True), entry("b", True), entry("c", True)]}

    def case(launcher, ops):
        path.write_text(json.dumps(all_on), encoding="utf-8")
        theirs.write_text(json.dumps(launcher), encoding="utf-8")
        start, end, log = g.run(ops=["copy", theirs, path, *ops])
        need(start == [("a", True), ("b", True), ("c", True)], "the start: %r" % start)
        return read(path), log

    moved = {"profile": "p", "mods": [entry("c", True), entry("a", True), entry("b", False, version="2")]}
    got, log = case(moved, ["cheat", "cheat_0badf00d", 1])   # (the player switches a cheat: no mod is the tab's to write)
    need(got == dict(moved, cheats={"cheat_0badf00d": True}) and "changed 0" in log, "after a cheat's switch: %r" % got)
    start, end, log = g.run()
    need(start == [("c", True), ("a", True), ("b", False)], "the next start does not have the launcher's list: %r" % start)
    got, log = case(moved, ["edit", 0, 0])   # (the player switches another mod off: that switch, and nothing else)
    need(got == {"profile": "p", "mods": [entry("c", True), entry("a", False), entry("b", False, version="2")]},
         "after a switch of another mod: %r" % got)
    off = {"mods": [entry("c", True), entry("a", False), entry("b", False)]}
    got, log = case(off, ["edit", 0, 0, "edit", 0, 1])   # (both changed a, the player last, off and on again: the tab's)
    need(got == {"mods": [entry("c", True), entry("a", True), entry("b", False)]}, "a mod both changed: %r" % got)
    all_off = {"mods": [entry("a", False), entry("b", False), entry("c", False)]}
    got, log = case(all_off, ["edit", 2, 2])   # (the player moves a mod: the tab's order, the launcher's switches)
    need(got == {"mods": [entry("a", False), entry("c", False), entry("b", False)]}, "after a move in the tab: %r" % got)
    print("ok: what the launcher wrote while the game ran stays; the game writes only what the Mods tab changed")


def migration(built, tmp):
    g = Game(built, tmp / "old", ["a", "b", "c"])
    old, aside = g.dir / "longshot_mods.txt", g.dir / "longshot_mods.txt.imported"
    old_text = "# Longshot's mods\noff b\non c\non gone\ncheat cheat_0badf00d on\n"
    old.write_text(old_text, encoding="utf-8")
    user = g.top / "user-folder"
    user.mkdir()
    want = [("b", False), ("c", True), ("a", True)]
    order, _ = g.build_order(user=str(user))
    need(order == want and not (user / "mods.json").exists() and old.read_text(encoding="utf-8") == old_text and not aside.exists(),
         "the build before the game's first start reads %r, or writes or renames something" % order)
    start, end, log = g.run("--user", str(user), ops=["switch", "cheat_0badf00d"])
    need(start == end == want and "switch cheat_0badf00d 1" in log, "the old file's order and switches: %r" % start)
    told = [line for line in log.splitlines() if "longshot_mods.txt" in line]
    need(len(told) == 1 and "mods.json" in told[0] and "longshot_mods.txt.imported" in told[0],
         "the log does not say it in one line:\n" + log)
    need(read(user / "mods.json") == {"mods": [entry("b", False), entry("c", True), entry("gone", True), entry("a", True)],
                                      "cheats": {"cheat_0badf00d": True}}, "mods.json made from the old file")
    need(not old.exists() and aside.read_text(encoding="utf-8") == old_text and not (g.dir / "mods.json").exists(),
         "the old file is not put aside as it was")
    start, end, log = g.run("--user", str(user))
    need(start == want and "longshot_mods.txt" not in log, "the start after: %r" % start)
    for told_user in (str(user), None):
        order, _ = g.build_order(user=told_user)
        need(order == want, "the build after the move reads %r" % order)
    # (the player deletes mods.json to start over: the old list does not come back, in the game or in the build)
    (user / "mods.json").unlink()
    by_name = [("a", True), ("b", True), ("c", True)]
    start, end, log = g.run("--user", str(user))
    order, _ = g.build_order(user=str(user))
    need(start == order == by_name and "no list yet" in log and aside.exists(), "mods.json deleted: %r, the build %r" % (start, order))
    # (the old file's lines end at \r and \n only, in the game and in the build)
    g = Game(built, tmp / "old-lines", ["a", "b", "c"])
    (g.dir / "longshot_mods.txt").write_bytes(b"off c\x0boff b\r\non a\roff gone\n")
    order, _ = g.build_order()
    start, end, log = g.run()
    need(order == start == by_name, "the old file's odd lines: the build %r, the game %r" % (order, start))
    print("ok: longshot_mods.txt is read once into mods.json, said in one log line, renamed .imported and never read again")


def carried(built, tmp):
    """The game folder's list goes to the user folder once, as the settings do; the build reads the game folder's until then"""
    g = Game(built, tmp / "carried", ["a", "b", "c"])
    user = g.top / "user-folder"
    user.mkdir()
    mine = [("a", False), ("c", True), ("b", True)]
    start, end, log = g.run(ops=["edit", 0, 0, "edit", 2, 2])   # (by itself: a off, c up)
    need(end == mine and "copied" not in log, "by itself: %r" % end)
    (g.dir / "longshot_mods.txt").write_text("off b\n", encoding="utf-8")   # (an old file there too: not read, the list is newer)
    said = []
    order, named = g.build_order(user=str(user), log=said.append)
    need(order == mine and not (user / "mods.json").exists() and any(str(g.dir / "mods.json") in line for line in said),
         "the build before the launcher's first start reads %r (%r)" % (order, said))
    start, end, log = g.run("--user", str(user), ops=["edit", 0, 1])   # (through the launcher: the same list; a on there)
    need(start == mine and log.count("was copied to") == 1, "the first start with --user: %r\n%s" % (start, log))
    theirs = [("a", True), ("c", True), ("b", True)]
    need(read(g.dir / "mods.json") == {"mods": [entry(n, on) for n, on in mine]} and
         read(user / "mods.json") == {"mods": [entry(n, on) for n, on in theirs]} and (g.dir / "longshot_mods.txt").exists(),
         "the copy does not leave the game folder's list as it is")
    start, end, log = g.run()
    need(start == mine and "copied" not in log, "by itself again, the game folder's: %r" % start)
    start, end, log = g.run("--user", str(user))
    order, _ = g.build_order(user=str(user))
    need(start == order == theirs and "copied" not in log, "with --user again, the user folder's, not copied twice: %r" % start)
    # (a settings file of the run's own: nothing is copied, in the game or for the build)
    own = g.top / "own"
    own.mkdir()
    by_name = [("a", True), ("b", True), ("c", True)]
    start, end, log = g.run(HOS_OPTIONS_FILE=str(own / "own.ini"))
    order, _ = g.build_order(HOS_OPTIONS_FILE=str(own / "own.ini"))
    need(start == order == by_name and not (own / "mods.json").exists() and "copied" not in log, "HOS_OPTIONS_FILE: %r" % start)
    # (a game folder's file that is not a list is not copied; the build does not read it either)
    g = Game(built, tmp / "carried-bad", ["a", "b"])
    user = g.top / "user-folder"
    user.mkdir()
    (g.dir / "mods.json").write_text('{"mods": [{"id": "local/b", "enabled": 0}]}', encoding="utf-8")
    said = []
    order, _ = g.build_order(user=str(user), log=said.append)
    start, end, log = g.run("--user", str(user))
    need(start == order == [("a", True), ("b", True)] and not (user / "mods.json").exists() and "not copied" in log
         and any("not read" in line for line in said), "a file that is not a list was carried: %r\n%s" % (start, log))
    print("ok: the game folder's list is copied into the user folder once, as the settings are; the build reads it until then")


def not_a_list(built, tmp):
    g = Game(built, tmp / "bad", ["a", "b", "c"])
    path = g.dir / "mods.json"
    bad = '{ "profile": "x", "mods": [ { "id": "local/b", "enabled": false }, ] }\n'   # (a comma too many)
    path.write_text(bad, encoding="utf-8")
    by_name = [("a", True), ("b", True), ("c", True)]
    start, end, log = g.run()
    need(start == end == by_name and "is not a list of mods" in log, "a file that is not a list: %r\n%s" % (start, log))
    start, end, log = g.run(ops=["note", 0])
    need("note mods.json is not a list of mods, so every mod is on" in log, "the Mods tab's note does not say it:\n" + log)
    need(path.read_text(encoding="utf-8") == bad and not (g.dir / "mods.json.bad").exists(), "the file was touched at a start")
    said = []
    order, _ = g.build_order(log=said.append)
    need(order == by_name and sum("is not a list of mods" in line for line in said) == 1, "the build: %r, %r" % (order, said))
    start, end, log = g.run(ops=["edit", 1, 0, "note", 0])
    need("note mods.json is not" not in log, "the note stays after a new list is written:\n" + log)
    need((g.dir / "mods.json.bad").read_text(encoding="utf-8") == bad and "was not a list of mods" in log and "kept as" in log,
         "the file is not kept aside:\n" + log)
    need(read(path) == {"mods": [entry("a", True), entry("b", False), entry("c", True)]}, "the new list")
    start, end, log = g.run()
    need(start == [("a", True), ("b", False), ("c", True)] and "is not a list" not in log, "the start after: %r" % start)
    # (the size: a file one byte under the limit is a list, a file of the limit is not, in the game and in the build)
    g = Game(built, tmp / "size", ["a", "b"])
    text = json.dumps({"mods": [entry("b", False)]}).encode()
    for size, want in ((ep.LIST_MAX - 1, [("b", False), ("a", True)]), (ep.LIST_MAX, [("a", True), ("b", True)])):
        (g.dir / "mods.json").write_bytes(text + b" " * (size - len(text)))
        start, end, log = g.run()
        order, _ = g.build_order()
        need(start == order == want and ("too large" in log) == (size == ep.LIST_MAX),
             "a file of %d bytes: the game %r, the build %r" % (size, start, order))
    # (a file under the limit that the game's own way of writing, a line a mod and a cheat, would take past it: not written)
    near = ('{"cheats":{%s}}' % ",".join('"k%d":true' % i for i in range(74000))).encode()
    (g.dir / "mods.json").write_bytes(near)
    start, end, log = g.run(ops=["edit", 0, 0, "note", 0])
    need(len(near) < ep.LIST_MAX and "too large to be read again" in log and "not saved yet" in log
         and (g.dir / "mods.json").read_bytes() == near and ep.read_list(str(g.dir / "mods.json")) == [],
         "the game wrote a file too large to be read again, or does not say that it did not")
    print("ok: a mods.json that is not a list: every mod on by name, left as it is, then kept as mods.json.bad at a change")


def odd_lists(built, tmp):
    """Folder sets and lists where the two readers could part: the order of what no list names, ids, the note"""
    names = ["B", "a", "Zeta", "alpha"]
    g = Game(built, tmp / "sorted", names)
    if g.run()[0] and g.names == "utf-8":   # (letters outside ASCII where the program's file names are UTF-8)
        try:
            more = ["\u00c9mod", "\u00dfa", "\u00e4", "\u00e9dit"]
            for name in more:
                (g.dir / "mods" / name / "romfs").mkdir(parents=True)
            names += more
        except OSError:
            pass
    want = sorted(names, key=lambda n: bytes(c + 32 if 65 <= c <= 90 else c for c in n.encode("utf-8")))
    start, end, log = g.run()
    order, _ = g.build_order()
    need([n for n, _ in start] == [n for n, _ in order] == want and want[:2] == ["a", "alpha"],
         "the mods no list names: the game %r, the build %r" % (start, order))
    # (an id is the folder's name byte for byte: another case is another mod, in both)
    g = Game(built, tmp / "case", ["a", "b"])
    path = g.dir / "mods.json"
    path.write_text(json.dumps({"mods": [{"id": "local/A", "enabled": False}, entry("b", False)]}), encoding="utf-8")
    start, end, log = g.run()
    order, _ = g.build_order()
    need(start == order == [("b", False), ("a", True)], "an id in another case: the game %r, the build %r" % (start, order))
    # (an id twice: its first entry counts, in both; the second stays in the file. A cheat's key twice: the later one counts,
    # and both stay)
    twice = [entry("a", False), entry("b", True), entry("a", True, note="second")]
    path.write_text('{"mods": %s, "cheats": {"cheat_1": false, "cheat_1": true}}' % json.dumps(twice), encoding="utf-8")
    start, end, log = g.run(ops=["switch", "cheat_1", "edit", 1, 0])
    order, _ = g.build_order()
    need(start == [("a", False), ("b", True)] and order == end == [("a", False), ("b", False)], "an id twice: %r, %r" % (start, order))
    need(read(path) == {"mods": [entry("a", False), entry("b", False), entry("a", True, note="second")], "cheats": {"cheat_1": True}}
         and "switch cheat_1 1" in log and path.read_text(encoding="utf-8").count('"cheat_1"') == 2, "an id or a cheat's key twice, written")
    # (the note: followed only to a whole path that is there, and the build says what it did)
    g = Game(built, tmp / "noted", ["a", "b"])
    (g.dir / "modcache").mkdir()
    note, beside = g.dir / "modcache" / "mods_json.txt", g.dir / "mods.json"
    beside.write_text(json.dumps({"mods": [entry("b", False)]}), encoding="utf-8")
    elsewhere = g.top / "elsewhere"
    (elsewhere / "rel").mkdir(parents=True)
    (elsewhere / "rel" / "mods.json").write_text(json.dumps({"mods": [entry("b", True), entry("a", False)]}), encoding="utf-8")
    here = os.getcwd()
    os.chdir(elsewhere)   # (a path that is not whole would be found from here)
    try:
        for text, word in (("rel/mods.json\n", "does not hold a whole path"), ("\n", "does not hold a whole path"),
                           (str(g.top / "gone" / "mods.json") + "\n", "which is not there")):
            note.write_text(text, encoding="utf-8")
            said = []
            order, named = g.build_order(log=said.append)
            need(order == [("b", False), ("a", True)] and same_file(named, beside) and any("warning" in line and word in line for line in said),
                 "a note of %r: the build reads %s and says %r" % (text, named, said))
        note.write_text(str(elsewhere / "rel" / "mods.json") + "\n", encoding="utf-8")
        said = []
        order, named = g.build_order(log=said.append)
        need(order == [("b", True), ("a", False)] and any("where the game last read it" in line for line in said),
             "a note to a list that is there: %r, %r" % (order, said))
    finally:
        os.chdir(here)
    print("ok: the same order for what no list names; ids byte for byte, the first of two; a note followed only to a file that is there")


def held_open(built, tmp):
    """Another program has mods.json open when the game writes it (Windows: the new file cannot be moved over it)"""
    if not WINDOWS:
        print("skip: a file held open stops a write on Windows only")
        return
    g = Game(built, tmp / "held", ["a", "b"])
    path = g.dir / "mods.json"
    g.run(ops=["edit", 0, 0])
    was = path.read_bytes()
    # (held for longer than the game tries: the change is kept, the tab says so, and the next change writes both)
    start, end, log = g.run(ops=["hold", path, 1, 0, "edit", 1, 0, "note", 0, "copy", path, g.top / "then.json", "release",
                                 "cheat", "cheat_0badf00d", 1, "note", 0])
    notes = [line for line in log.splitlines() if line.startswith("note ")]
    need((g.top / "then.json").read_bytes() == was and "cannot write" in log and "not saved yet" in notes[0],
         "a write while the file is held:\n" + log)
    need(read(path) == {"mods": [entry("a", False), entry("b", False)], "cheats": {"cheat_0badf00d": True}}
         and "not saved" not in notes[1] and not (g.dir / "mods.json.new").exists() and not (g.dir / "mods.json.bad").exists(),
         "the change is not written with the next one:\n" + log)
    # (held for a moment: the game tries again and the change is written)
    start, end, log = g.run(ops=["hold", path, 1, 40, "edit", 1, 1, "note", 0])
    need(read(path)["mods"] == [entry("a", False), entry("b", True)] and "cannot write" not in log and "not saved" not in log,
         "a write while the file is held for a moment:\n" + log)
    # (held so that it cannot even be read: not a verdict on the file, which is not moved aside)
    start, end, log = g.run(ops=["hold", path, 0, 0, "edit", 0, 1, "note", 0, "release", "edit", 1, 0])
    need("cannot be opened now" in log and "not saved yet" in log and not (g.dir / "mods.json.bad").exists()
         and read(path)["mods"] == [entry("a", True), entry("b", False)], "a write while the file cannot be opened:\n" + log)
    print("ok: a write while another program has mods.json open is tried again, then kept for the next change and said on the tab")




def sealed_folder(built, tmp):
    """mods.json in a folder that takes no new file while the file itself may be written: the game confined (host/sandbox_linux.c
    gives the game folder read only and mods.json alone written; Windows' AppContainer the same, host/sandbox_win_plan.h).
    Made here with the folder's mode: the list is written in place, and the change is there at the next start"""
    if WINDOWS:
        print("skip: a folder that takes no new file is made here with its mode (POSIX)")
        return
    if os.geteuid() == 0:
        print("skip: root writes into a folder whatever its mode")
        return
    g = Game(built, tmp / "sealed", ["a", "b"])
    path = g.dir / "mods.json"
    g.run(ops=["edit", 0, 0])
    os.chmod(g.dir, 0o555)
    try:
        start, end, log = g.run(ops=["edit", 1, 0, "note", 0])
        need("cannot write" not in log and "not saved" not in log, "a folder that takes no new file: the change is not written:\n" + log)
        need(read(path) == {"mods": [entry("a", False), entry("b", False)]} and not (g.dir / "mods.json.new").exists(),
             "a folder that takes no new file: mods.json is %s" % path.read_text(encoding="utf-8"))
        start, end, log = g.run()
        need(start == [("a", False), ("b", False)], "a folder that takes no new file: the change is lost at quit: %r" % start)
    finally:
        os.chmod(g.dir, 0o755)
    # (no mods.json there, and none can be made: the change is kept for the run and the tab says so; the sandbox makes the
    # file before it confines the game, so it has a file to give: tests/test_sandbox_linux.py)
    g = Game(built, tmp / "sealed-none", ["a"])
    os.chmod(g.dir, 0o555)
    try:
        start, end, log = g.run(ops=["edit", 0, 0, "note", 0])
        need(end == [("a", False)] and "cannot write" in log and "not saved yet" in log and not (g.dir / "mods.json").exists(),
             "no mods.json in a folder that takes no new file:\n" + log)
    finally:
        os.chmod(g.dir, 0o755)
    print("ok: mods.json in a folder that takes no new file is written in place; with no file there the change is kept and said")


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
        no_mods(built, tmp)
        named_list(built, tmp)
        safe_start(built, tmp)
        system_switch(built, tmp)
        code_mods(built, tmp)
        code_migration(built, tmp)
        trust_file(built, tmp)
        forged_lines(built, tmp)
        migration_kinds(built, tmp)
        accepted_twice(built, tmp)
        patch_sets(built, tmp)
        patch_set_modules(built, tmp)
        unread_files(built, tmp)
        held_whole(built, tmp)
        hooked_whole(built, tmp)
        unknown_kept(built, tmp)
        launcher_meanwhile(built, tmp)
        migration(built, tmp)
        carried(built, tmp)
        not_a_list(built, tmp)
        odd_lists(built, tmp)
        held_open(built, tmp)
        sealed_folder(built, tmp)
        other_names(built, plain, tmp)
        build_entry(built, tmp)
        both_readers(built, tmp)
    print("PASS: mods.json: where it is, what is kept, the old file, a file that is not a list; the game and the build agree")


if __name__ == "__main__":
    main()
