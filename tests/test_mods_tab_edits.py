"""Game-free: the Mods tab's edits by id and its snapshot (MkwVkHost version 46) in host/mods.c as it is, with no script mod
running: only RomFS mods, and a Safe start (HOS_NO_MODS). The renderer sends an edit by its row's id (hos_mod_edit_id) and
takes the newest snapshot (hos_mods_snapshot); host/mods.c makes the edits and builds the snapshot on the game's main
thread at the acquire phase, at a step of its own (game_phase_add: the script runtime's steps are added only when a script
mod starts, so the edits must not wait on them). host/mods.c is built over a game folder of made-up mods with the script
runtime's stand-ins (tests/modrt_stub.py, which keeps the phase's steps for this check to run as the game would), and
driven by commands on its stdin. Checks:

- with only RomFS mods, an acquire phase step is there, and the edits sent before it are made at it: in the order they were
  sent (an Off then an On of a mod: on), each by its id wherever the list has it by then (a move first, then a switch of
  the moved mod), one that names no mod dropped and counted; mods.json is written with them, and the next snapshot counts
  every edit and says what the restart question asks (hos_mods_changed's answer, carried in it);
- the snapshot is built again at once after an edit, and while the renderer reads its rows at most every quarter second;
  while it takes snapshots without reading rows (the tab closed), none is built;
- a Safe start: the step is there too and the first snapshot is published, though no mod's files load;
- a start with no mod of the player's, with only an "always" system mod or with none: the first snapshot is published too.

python -I -B tests/test_mods_tab_edits.py [--cc gcc]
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
import test_mods_archives as arch  # noqa: E402  (its build of host/mods.c over folders)

WINDOWS = os.name == "nt"


RUNNING = []   # (the fixtures started: stopped at a failure, so none is left waiting on its stdin)


def check(cond, what):
    if not cond:
        for p in RUNNING:
            p.kill()
        raise SystemExit("test_mods_tab_edits: FAIL: " + what)


MAIN = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "%MODPAGE%"
void hos_log(const char *f, ...) { va_list ap; va_start(ap, f); printf("log: "); vprintf(f, ap); printf("\n"); va_end(ap); }
static int64_t now_ns;   /* (the check's clock: "time <ms>") */
int64_t hos_now_ns(void) { return now_ns; }
int hos_regions(uint64_t (*out)[2], int cap) { (void)out; (void)cap; return 0; }
int hos_prompts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
int hos_texts_romfs(const char *key, const char *mod, char *out, size_t cap) { (void)key; (void)mod; (void)out; (void)cap; return 0; }
uint32_t hos_prompts_font_entry(uint32_t entry) { (void)entry; return 0; }   /* (prompts.c: no prompts' font) */
const char *hos_options_file(void) { return ""; }
const char *hos_romfs_dir;
void hos_mods_init(const char *image_path);
const MkwVkModsSnapshot *hos_mods_snapshot(int reading);
void hos_mod_edit_id(const char *id, int op);
void hos_mods_cheat_set(const char *key, int on);   /* (host/cheats.c hos_cheat_set's, on the menu's thread) */
extern int modrt_stub_phases;
void modrt_stub_phase_run(uint64_t frame);

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    hos_romfs_dir = getenv("TEST_ROMFS");
    hos_mods_init(NULL);
    printf("phases %d\n", modrt_stub_phases);
    char line[1024];
    uint64_t frame = 0;
    while (fgets(line, sizeof line, stdin)) {
        line[strcspn(line, "\r\n")] = 0;
        char *arg = strchr(line, ' ');
        if (arg) *arg++ = 0;
        if (!strcmp(line, "time")) {
            now_ns = (int64_t)atoll(arg) * 1000000;
        } else if (!strcmp(line, "phase")) {   /* (the game's main thread at the acquire phase) */
            modrt_stub_phase_run(frame++);
        } else if (!strcmp(line, "snap") || !strcmp(line, "peek")) {   /* (the renderer's take: reading its rows, or not) */
            const MkwVkModsSnapshot *s = hos_mods_snapshot(!strcmp(line, "snap"));
            if (!s) {
                printf("snap none\n");
            } else {
#if HAVE_CHANGED
                const int changed = s->changed != 0;
#else
                const int changed = -1;   /* (a snapshot that does not carry it) */
#endif
                printf("snap serial %llu edits %llu changed %d rows %d\n", (unsigned long long)s->serial,
                       (unsigned long long)s->edits, changed, s->count);
                for (int i = 0; i < s->count; i++) printf("row %s %d\n", s->rows[i].id, s->rows[i].enabled);
            }
        } else if (!strcmp(line, "cheat")) {   /* "cheat <key> <0|1>": the cheats' switch in the tab (the menu's thread) */
            char key[256];
            int on = 0;
            if (arg && sscanf(arg, "%255s %d", key, &on) == 2) hos_mods_cheat_set(key, on);
        } else if (!strcmp(line, "edit")) {   /* "edit <id> <op>": the tab's switch (0, 1) or move (2 up, 3 down) */
            char id[256];
            int op = 0;
            if (arg && sscanf(arg, "%255s %d", id, &op) == 2) hos_mod_edit_id(id, op);
        }
        printf(".\n");
    }
    return 0;
}
'''


class Game:
    """host/mods.c started in the game folder g, kept running: each command's lines back"""

    def __init__(self, exe, g, env=None):
        e = dict(os.environ, HOS_MODS=str(g / "mods"), TEST_ROMFS=str(g / "romfs"), TEST_GAME_EXE=str(exe))
        for k in ("HOS_MODS_WATCH", "HOS_MODS_LIST", "HOS_NO_MODS"):
            e.pop(k, None)
        e.update(env or {})
        self.p = subprocess.Popen([str(exe)], env=e, cwd=g, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True)
        RUNNING.append(self.p)
        first = self.p.stdout.readline()
        while first and not first.startswith("phases "):
            first = self.p.stdout.readline()
        if not first:
            check(False, "the fixture stopped at the start:\n%s" % self.p.stderr.read())
        self.phases = int(first.split()[1])

    def cmd(self, *lines):
        got = []
        for line in lines:
            self.p.stdin.write(line + "\n")
            self.p.stdin.flush()
            while True:
                ln = self.p.stdout.readline()
                if not ln:
                    check(False, "the fixture stopped at %r\n%s\n%s" % (line, "\n".join(got), self.p.stderr.read()))
                ln = ln.rstrip("\n")
                if ln == ".":
                    break
                got.append(ln)
        return got

    def snap(self, how="snap"):
        """(serial, edits, changed, [(id, on)]) of the snapshot taken, None when none is newer"""
        lines = self.cmd(how)
        head = [ln for ln in lines if ln.startswith("snap ")][0].split()
        if head[1] == "none":
            return None
        rows = [(ln.split()[1], int(ln.split()[2])) for ln in lines if ln.startswith("row ")]
        return int(head[2]), int(head[4]), int(head[6]), rows

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=60)
        if self.p.returncode:
            check(False, "the fixture exited %d\n%s" % (self.p.returncode, self.p.stderr.read()))


def listed(g):
    """mods.json's (name, on), in its order"""
    data = json.loads((g / "mods.json").read_text(encoding="utf-8"))
    return [(m["id"].split("/", 1)[1], bool(m["enabled"])) for m in data["mods"]]


def game_folder(tmp, name):
    g = tmp / name
    for mod in ("a", "b", "c"):
        arch.put(g / "mods" / mod / "romfs" / "Made" / ("%s.bin" % mod), b"made up " + mod.encode())
    (g / "romfs").mkdir(parents=True)
    arch.write_list(g, [("a", True), ("b", False), ("c", True)])
    return g


def edit_checks(built, tmp):
    g = game_folder(tmp, "game")
    exe = g / built.name   # (host/mods.c's game folder is its executable's)
    shutil.copy2(built, exe)
    f = Game(exe, g)
    check(f.phases >= 1, "with no script mod running, host/mods.c added no step of the acquire phase: the Mods tab's edits "
          "are never made (%d steps)" % f.phases)
    first = f.snap()
    check(first and first[3] == [("a", 1), ("b", 0), ("c", 1)] and first[1] == 0 and first[2] == 0,
          "the start's snapshot: %s" % (first,))
    # (sent in this order: b off then on, c up a place, then c off, now at b's old place; a mod that is not there)
    f.cmd("edit b 0", "edit b 1", "edit c 2", "edit c 0", "edit nobody 1", "phase")
    check(listed(g) == [("a", True), ("c", False), ("b", True)],
          "the edits by id, made at the acquire phase with no script mod running, in the order sent: mods.json is %s"
          % listed(g))
    s = f.snap()
    check(s and s[3] == [("a", 1), ("c", 0), ("b", 1)], "the snapshot after the edits: %s" % (s,))
    check(s[1] == 5, "the snapshot does not count every edit taken (the one naming no mod too): %s" % (s,))
    check(s[2] == 1, "the snapshot does not carry the restart question's answer (the order and switches changed): %s" % (s,))
    check(f.snap() is None, "a snapshot taken twice")
    # (no edit: the tab reading its rows gets a new one every quarter second, not sooner; the tab closed, none)
    f.cmd("time 100", "phase")
    check(f.snap() is None, "a snapshot built again before a quarter second, with nothing changed")
    f.cmd("time 300", "phase")
    again = f.snap("peek")
    check(again and again[0] > s[0], "the tab reading its rows: no snapshot after a quarter second")
    f.cmd("time 2000", "phase", "time 2300", "phase", "time 2600", "phase")
    check(f.snap("peek") is None, "snapshots built while the renderer took them without reading their rows")
    f.cmd("edit b 0", "phase")
    s = f.snap("peek")
    check(s and s[3] == [("a", 1), ("c", 0), ("b", 0)] and s[1] == 6, "an edit's snapshot not built at once: %s" % (s,))
    # (a cheat switched in the tab, on the menu's thread: queued as the others are, mods.json written at the main thread's
    #  step and never on the menu's, where it raced a permission answer's or a rescan's write of the list)
    before = (g / "mods.json").read_bytes()
    f.cmd("cheat a/x.txt/Moon_Jump 1")
    check((g / "mods.json").read_bytes() == before, "a cheat's switch wrote mods.json on the menu's thread")
    f.cmd("phase")
    cheats = json.loads((g / "mods.json").read_text(encoding="utf-8")).get("cheats")
    check(cheats and "a/x.txt/Moon_Jump" in json.dumps(cheats), "a cheat's switch not kept in mods.json at the acquire "
          "step: %s" % (cheats,))
    s = f.snap("peek")
    check(s and s[1] == 7, "the cheat's switch is not counted with the tab's edits: %s" % (s,))
    f.close()
    print("ok: the Mods tab's edits by id are made at host/mods.c's own acquire step, with no script mod: in order, by id, "
          "mods.json written; the snapshot counts them, carries the restart question, and is built only when wanted")


def safe_start_checks(built, tmp):
    g = game_folder(tmp, "safe")
    exe = g / built.name
    shutil.copy2(built, exe)
    before = (g / "mods.json").read_bytes()
    f = Game(exe, g, {"HOS_NO_MODS": "1"})
    check(f.phases >= 1, "a Safe start added no step of the acquire phase (%d steps)" % f.phases)
    s = f.snap()
    check(s is not None, "a Safe start published no snapshot: the Mods tab has none to read")
    f.cmd("edit a 0", "phase")
    s = f.snap()
    check(s is not None and s[1] == 1, "a Safe start does not take the tab's edits: %s" % (s,))
    check((g / "mods.json").read_bytes() == before, "a Safe start wrote mods.json")
    f.close()
    print("ok: a Safe start has the step and a snapshot too, and leaves mods.json as it is")


def empty_start_checks(built, tmp):
    """a start with no mod of the player's: with only an "always" system mod (the shipped default, tests/modrt_stub.py's
    T_SYSTEM_MOD) and with none, the first snapshot is published before the renderer starts, as at every start: the tab
    keeps the start's list from it (gpu/vk/vk_menu.cpp mods_keep_start), and a mod found later is named on it"""
    for name, env, rows in (("only-system", {"T_SYSTEM_MOD": "system/always 1 -"}, [("system/always", 1)]),
                            ("none", {}, [])):
        g = tmp / ("empty-" + name)
        (g / "mods").mkdir(parents=True)
        (g / "romfs").mkdir(parents=True)
        exe = g / built.name
        shutil.copy2(built, exe)
        f = Game(exe, g, env)
        s = f.snap()
        check(s is not None and s[3] == rows, "a start with %s published no first snapshot of its rows: %s"
              % ("only an \"always\" system mod" if rows else "no mod", s))
        f.close()
    print("ok: a start with no mod of the player's (only system mods, or none) publishes its first snapshot")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    if sys.platform == "darwin":
        print("SKIP: host/mods.c's file calls are Windows' or host/posix's (Linux)")
        return
    with tempfile.TemporaryDirectory(prefix="mods-tab-edits-") as tmp:
        tmp = Path(tmp)
        (tmp / "fixture").mkdir()
        built = tmp / "fixture" / ("longshot.exe" if WINDOWS else "longshot")
        modpage = (ROOT / "gpu/vk/modpage.h").read_text(encoding="utf-8")
        snapshot = modpage[modpage.index("typedef struct MkwVkModsSnapshot {"):]
        have = "changed;" in snapshot[:snapshot.index("} MkwVkModsSnapshot;")]   # (hos_mods_changed's answer in it)
        main_c = "#define HAVE_CHANGED %d\n" % have + MAIN.replace("%MODPAGE%", (ROOT / "gpu/vk/modpage.h").as_posix())
        arch.build_mods(a.cc, tmp / "fixture", built, main=main_c, extra=[] if WINDOWS else ["-pthread"])
        edit_checks(built, tmp)
        safe_start_checks(built, tmp)
        empty_start_checks(built, tmp)
    print("PASS: the Mods tab's edits and snapshot in host/mods.c, with no script mod running and at a Safe start")


if __name__ == "__main__":
    main()
