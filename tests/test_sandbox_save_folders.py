"""Game-free: the sandbox lets the confined game write every folder the host writes in the user folder. #607's staged saves
work in <user>/save-work/ (the work copy, <uid>.lock, <uid>.journal and its .tmp) beside the committed <user>/save/; with
save-work/ missing from the sandbox's user folders, a confined game (every game is, by default) could not take its save's
lock ("fs: save: work copy unavailable"), every save:/ file was an unknown mount and the game never reached play. The
input recordings (host/input_movie.c) are kept in <user>/recordings/ the same way.

The folders are read from host/nn_fs.c's and host/input_movie.c's sources, so a folder either starts writing later fails
here until the sandbox has it: each "%s\\<folder>..." or "%s/<folder>..." path made from hos_user_dir, and each folder
user_mount mounts by name. Then:

- Linux (host/sandbox_plan.h): sbx_rules_build over a made-up user folder, compiled here, gives each of them a rule with
  every right of SBX_RW (and the builder, build_core::sandbox_linux, makes each before the rules, from the same sbx_user_subdirs);
- Windows (the builder's plan, builder/crates/build-core/src/sandbox_windows/plan.rs): USER_SUBDIRS, which plan() grants
  Access::Write and makes first, names each of them;
- docs/dev/reference/sandbox.md's tables name each of them, for both systems.

    python -I -B tests/test_sandbox_save_folders.py [--cc gcc]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
USER = "/home/p/.local/share/longshot"
WIN_PLAN = "builder/crates/build-core/src/sandbox_windows/plan.rs"   # (the builder's Windows plan)

DRIVER = r'''
#include "sandbox_plan.h"
#include <stdio.h>
#include <string.h>
int main(void) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.game_dir = "/home/p/Games/Longshot";
    in.exe_dir = "/home/p/Games/Longshot/bin";
    in.user_dirs[0] = "''' + USER + r'''";
    static SbxRule out[256];
    int dropped = -1;
    const SbxAbiPlan p = sbx_abi_plan(6);
    const int n = sbx_rules_build(&in, p.fs, out, 256, &dropped);
    printf("rw %llu\n", (unsigned long long)(SBX_RW & p.fs));
    for (int i = 0; i < n; i++) printf("rule %llu %s\n", (unsigned long long)out[i].access, out[i].path);
    return 0;
}
'''


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


SAVES = set()   # (the folders host/nn_fs.c writes in the saves' folder, hos_saves_root(): a launcher profile's saves/ when it has one)


def save_dir_rules():
    """A launcher profile's saves/ (host/save_dir.h): the sandbox grants it every folder host/nn_fs.c writes there, on both
    systems, and nothing else"""
    check(SAVES == {"save", "save-work"}, "host/nn_fs.c's folders in the saves' folder are not save/ and save-work/: %s" % sorted(SAVES))
    # (and modstore/: the mods' per-save data, which the game side keeps there with the saves, longshot-game's runtime.rs
    # save_storage_root)
    runtime = (ROOT / "game/crates/longshot-game/src/runtime.rs").read_text(encoding="utf-8")
    check('saves.join("modstore")' in runtime, "longshot-game's runtime no longer keeps the mods' per-save data in the profile's saves/modstore/")
    want = SAVES | {"modstore"}
    linux = (ROOT / "host/sandbox_plan.h").read_text(encoding="utf-8")
    granted = set(re.findall(r'sbx_add_in\(&r, in->save_dir, "([^"]+)", SBX_RW,', linux))
    check(granted == want, "Linux: the profile saves' rules (host/sandbox_plan.h) grant %s, the game writes %s" % (sorted(granted), sorted(want)))
    win = (ROOT / WIN_PLAN).read_text(encoding="utf-8")
    granted = set(re.findall(r'p\.add_in\(i, saves\.as_deref\(\), "([^"]+)", Access::Write, true,', win))
    check(granted == want, "Windows: the profile saves' grants (%s) are %s, the game writes %s" % (WIN_PLAN, sorted(granted), sorted(want)))


def nn_fs_folders():
    """The top folders host/nn_fs.c writes in the user folder (hos_user_dir), from its source"""
    src = (ROOT / "host/nn_fs.c").read_text(encoding="utf-8")
    found = set()
    for call in re.finditer(r'snprintf\(\s*\w+\s*,[^;]*?"%s\\\\([A-Za-z0-9_.-]+)[^"]*"\s*,\s*(hos_user_dir\b|hos_saves_root\(\))', src, re.S):
        found.add(call.group(1))
        if call.group(2) != "hos_user_dir":
            SAVES.add(call.group(1))
    for call in re.finditer(r'\buser_mount\(\s*[^,;]+,\s*"([A-Za-z0-9_.-]+)"\s*\)', src):
        found.add(call.group(1))
    check({"save", "save-work", "cache", "temp"} <= found,
          "host/nn_fs.c's user folders were not all found (the patterns no longer fit its source): %s" % sorted(found))
    movies = (ROOT / "host/input_movie.c").read_text(encoding="utf-8")
    recorded = set(re.findall(r'"%s/([A-Za-z0-9_.-]+)"\s*,\s*hos_user_dir\b', movies))
    check("recordings" in recorded,
          "host/input_movie.c's recordings folder was not found (the pattern no longer fits its source): %s" % sorted(recorded))
    return sorted(found | recorded)


def linux(cc, folders):
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / "plan.c", Path(tmp) / "plan"
        src.write_text(DRIVER, encoding="utf-8")
        subprocess.run([cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o", str(exe)],
                       check=True, timeout=120)
        lines = subprocess.run([str(exe)], capture_output=True, text=True, check=True, timeout=60).stdout.splitlines()
    rw = int(lines[0].split()[1])
    rules = {}
    for line in lines[1:]:
        _, acc, path = line.split(" ", 2)
        rules[path] = rules.get(path, 0) | int(acc)
    missing = [f for f in folders if rules.get(USER + "/" + f, 0) & rw != rw]
    check(not missing, "Linux: the sandbox's rules do not let the game write %s in the user folder (host/sandbox_plan.h "
          "sbx_user_subdirs): host/nn_fs.c writes there" % ", ".join(f + "/" for f in missing))


def windows(folders):
    src = (ROOT / WIN_PLAN).read_text(encoding="utf-8")
    m = re.search(r'pub const USER_SUBDIRS: \[&str; \d+\] =\s*\[([^\]]*)\]', src)
    check(m, "%s has no USER_SUBDIRS" % WIN_PLAN)
    listed = set(re.findall(r'"([^"]+)"', m.group(1)))
    check(re.search(r'for sub in USER_SUBDIRS \{\s*p\.add_in\(i, user\.as_deref\(\), sub, Access::Write, true,', src),
          "%s: plan() no longer grants each of USER_SUBDIRS Access::Write, made first" % WIN_PLAN)
    missing = [f for f in folders if f not in listed]
    check(not missing, "Windows: USER_SUBDIRS (%s) lacks %s, which host/nn_fs.c writes in the user "
          "folder" % (WIN_PLAN, ", ".join(f + "\\" for f in missing)))


def docs(folders):
    text = (ROOT / "docs/dev/reference/sandbox.md").read_text(encoding="utf-8")
    for slash in ("/", "\\"):
        missing = [f for f in folders if "`%s%s`" % (f, slash) not in text]
        check(not missing, "docs/dev/reference/sandbox.md does not list the user folder's %s" % ", ".join(f + slash for f in missing))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    folders = nn_fs_folders()
    save_dir_rules()
    linux(args.cc, folders)
    windows(folders)
    docs(folders)
    print("PASS: the sandbox grants the user folder's %s, every folder host/nn_fs.c and host/input_movie.c write there, on "
          "Linux and Windows, and the docs list them" % ", ".join(f + "/" for f in folders))


if __name__ == "__main__":
    sys.exit(main())
