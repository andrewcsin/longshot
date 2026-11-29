"""Game-free: a launcher profile's folder (LONGSHOT_PROFILE=<p>, docs/dev/reference/profiles.md) is granted to the confined
game as the profile needs it and no more: its mods/ read, its saves/ save tree written (save/, save-work/, modstore/, the
folder itself listed), its settings/ folder written (settings.ini written beside itself and moved over), its
profile.json written in place, its trust.json read alone (the broker
writes it), and nothing else of <p>.

The game's loader reads the profile's profile.json, trust.json and mods/ from LONGSHOT_PROFILE alone
(game/crates/api/src/loader), and so does the sandbox (builder/crates/build-core/src/sandbox_linux.rs, host/sandbox_windows.c: profile_part, by
host/longshot_profile.h), with each development mod's folder (LONGSHOT_DEV_MODS) read; the host chooses the settings file
and the save folder from LONGSHOT_PROFILE before it (host/options_path.c, host/nn_fs.c). This checks both halves:

- the sources: the profile's names (launcher-profile's, profile-mods', the loader's trust file) are the ones the sandbox
  grants; both sandboxes take the list, the trust file and mods/ from the profile and read the development mods; the
  settings file's and the save folder's choices take the profile's settings.ini and saves/ from longshot_profile.h, and
  both come before the sandbox, which grants what they chose (hos_options_file, hos_save_dir_chosen);
- the plans: Linux's sbx_rules_build (host/sandbox_plan.h) and Windows' sbxw_plan (host/sandbox_win_plan.h), compiled here
  with the host's gcc over a made-up profile, grant exactly the above under <p>.

    python -I -B tests/test_sandbox_profile.py [--cc gcc]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]
RUN_ALL_SKIP = {"windows": "builds the plans' plain C with the host's gcc"}

ROOT = Path(__file__).resolve().parents[1]
P = "/home/p/.local/share/longshot-launcher/profiles/ana"
PW = "C:\\Users\\p\\AppData\\Roaming\\LongshotLauncher\\profiles\\ana"

LINUX = r'''
#include "sandbox_plan.h"
#include <stdio.h>
#include <string.h>
#define P "''' + P + r'''"
int main(void) {
    SbxInput in;
    memset(&in, 0, sizeof in);
    in.home = "/home/p";
    in.game_dir = "/home/p/Games/Longshot";
    in.exe_dir = "/home/p/Games/Longshot/bin";
    in.user_dirs[0] = "/home/p/.local/share/longshot";
    in.save_dir = P "/saves";
    in.writable[0] = P "/settings";
    in.writable_files[0] = P "/profile.json";
    in.read_only[0] = P "/mods";
    in.read_only[1] = P "/trust.json";
    static SbxRule out[256];
    int dropped = -1;
    const SbxAbiPlan p = sbx_abi_plan(6);
    const int n = sbx_rules_build(&in, p.fs, out, 256, &dropped);
    printf("const rw %llu\n", (unsigned long long)(SBX_RW & p.fs));
    printf("const file_rw %llu\n", (unsigned long long)(SBX_FILE_RW & p.fs));
    printf("const read_file %llu\n", (unsigned long long)(SBX_FS_READ_FILE & p.fs));
    printf("const read_dir %llu\n", (unsigned long long)(SBX_FS_READ_DIR & p.fs));
    printf("const ro %llu\n", (unsigned long long)((SBX_RO | SBX_FS_EXECUTE) & p.fs));
    for (int i = 0; i < n; i++) printf("rule %llu %s\n", (unsigned long long)out[i].access, out[i].path);
    return 0;
}
'''

WINDOWS = r'''
#include "sandbox_win_plan.h"
#include <stdio.h>
#include <string.h>
#define P "''' + PW.replace("\\", "\\\\") + r'''"
int main(void) {
    SbxwInput in;
    memset(&in, 0, sizeof in);
    in.game_dir = "C:\\Games\\Longshot";
    in.user_dir = "C:\\Users\\p\\AppData\\Roaming\\Longshot";
    in.settings_dir = P "\\settings";
    in.mods_list = P "\\profile.json";
    in.mods_trust = P "\\trust.json";
    in.mods_dir = P "\\mods";
    in.save_dir = P "\\saves";
    in.romfs = "C:\\Games\\Longshot\\romfs";
    in.local_appdata = "C:\\Users\\p\\AppData\\Local";
    in.never[0] = "C:\\Users\\p", in.never[1] = "C:\\Users\\p\\AppData\\Roaming", in.never[2] = "C:\\Users\\p\\AppData\\Local";
    in.never[3] = "C:\\Windows";
    in.record_dir = "C:\\Users\\p\\AppData\\Local\\Longshot\\sandbox";
    static SbxwPlan p;
    if (!sbxw_plan(&in, &p) || p.full) return printf("no plan\n"), 1;
    for (int i = 0; i < p.n; i++) printf("grant %s %s\n", sbxw_access_name(p.g[i].access), p.g[i].path);
    for (int i = 0; i < p.ndropped; i++) printf("dropped %s\n", p.dropped[i].path);
    return 0;
}
'''


def check(cond, why):
    if not cond:
        raise SystemExit("FAIL: " + why)


def run_c(cc, source, tmp, name):
    src, exe = tmp / (name + ".c"), tmp / name
    src.write_text(source, encoding="utf-8")
    subprocess.run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                    str(src), "-o", str(exe)], check=True, timeout=120)
    out = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    check(out.returncode == 0, "%s: the driver ended with %d: %s" % (name, out.returncode, out.stdout))
    return out.stdout.splitlines()


def test_sources():
    lib = (ROOT / "game/crates/profile-mods/src/lib.rs").read_text(encoding="utf-8")
    consts = dict(re.findall(r'pub const (\w+): &str = "([^"]*)";', lib))
    base = (ROOT / "builder/crates/launcher-profile/src/lib.rs").read_text(encoding="utf-8")
    consts.update(re.findall(r'pub const (\w+): &str = "([^"]*)";', base))
    check(consts.get("FILE") == "profile.json" and consts.get("TRUST") == "trust.json" and consts.get("MODS") == "mods"
          and consts.get("SETTINGS") == "settings.toml"
          and consts.get("SETTINGS_OLD") == "settings.ini" and consts.get("SAVES") == "saves",
          "the profile's list, trust file, mods, settings and saves: %s" % consts)
    check('pub const FILE: &str = "trust.json";' in (ROOT / "game/crates/api/src/loader/trust.rs").read_text(encoding="utf-8"),
          "the game's trust file is no longer the profile's trust.json")
    # (Linux: the builder confines the game, build_core::sandbox_linux gather; host/sandbox_linux.c adds seccomp alone)
    rust = (ROOT / "builder/crates/build-core/src/sandbox_linux.rs").read_text(encoding="utf-8")
    for part in ("profile.json", "trust.json", "mods"):
        check('part("%s")' % part in rust, "the builder's Linux confinement no longer takes the profile's %s" % part)
    check('"LONGSHOT_DEV_MODS"' in rust and '"HOS_SYSTEM_MODS_DIR"' in rust,
          "the builder's Linux confinement no longer reads the development mods' or the system mods' folders")
    for f in ("host/sandbox_windows.c",):
        text = (ROOT / f).read_text(encoding="utf-8")
        for part in ("profile.json", "trust.json", "mods"):
            check('profile_part("%s")' % part in text, "%s no longer takes the profile's %s" % (f, part))
        check("env(LONGSHOT_DEV_MODS)" in text, f + " no longer reads the development mods' folders")
        check("longshot_settings_folder_of(options" in text,
              f + " no longer grants the settings' own folder (its file written whole, beside itself)")
        if f.endswith("linux.c"):
            # (the built-in script mods read from their sources, HOS_SYSTEM_MODS_DIR (game/crates/api/src/system.rs
            # DIR_SWITCH): unread, every system mod's mod.toml was "Permission denied" in a confined run, l8 run 5's reload)
            check('env("HOS_SYSTEM_MODS_DIR")' in text, f + " does not read HOS_SYSTEM_MODS_DIR's folder")
        check("HOS_MODS" not in text and "-trust.json" not in text, f + " reads a list or trust file of before profiles")
        check("hos_options_file()" in text and "hos_save_dir_chosen()" in text,
              f + " no longer grants the settings file and the save folder the host chose")
    check("longshot_profile_settings(getenv(LONGSHOT_PROFILE)" in (ROOT / "host/options_path.c").read_text(encoding="utf-8"),
          "host/options_path.c no longer takes the profile's settings.ini")
    check("longshot_profile_saves(getenv(LONGSHOT_PROFILE)" in (ROOT / "host/nn_fs.c").read_text(encoding="utf-8"),
          "host/nn_fs.c no longer takes the profile's saves/")
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    for body in (main[main.rindex("int main(int argc, char **argv) {"):], main[main.index("static int game_main("):]):
        sandbox = body.index("hos_sandbox_start(argc, argv)")
        check(body.index("game_start_args(argc, argv)") < sandbox and
              body.index("game_start_args(argc, argv)") < body.index("hos_options_choose()"),
              "game_start_args (the test mode's switches) no longer comes before the settings file and the sandbox")
        check(body.index("hos_options_choose()") < sandbox and body.index("hos_save_dir_choose()") < sandbox,
              "the settings file and the save folder are no longer chosen before the sandbox grants them")


def test_linux(cc, tmp):
    lines = run_c(cc, LINUX, tmp, "linux")
    const = {l.split()[1]: int(l.split()[2]) for l in lines if l.startswith("const ")}
    rules = {}
    for l in lines:
        if l.startswith("rule "):
            _, access, path = l.split(" ", 2)
            rules[path] = rules.get(path, 0) | int(access)
    mine = {p[len(P):]: a for p, a in rules.items() if p == P or p.startswith(P + "/")}
    want = {"/saves": const["read_dir"], "/saves/save": const["rw"], "/saves/save-work": const["rw"],
            "/saves/modstore": const["rw"], "/settings": const["rw"], "/profile.json": const["file_rw"]}
    for path, access in want.items():
        check(mine.get(path) == access, "Linux: %s: %r, not %r" % (path, mine.get(path), access))
    check(mine.get("/mods") and not mine["/mods"] & ~const["ro"], "Linux: mods/ read (and run) alone: %r" % mine.get("/mods"))
    check(mine.get("/trust.json") and not mine["/trust.json"] & ~const["ro"],
          "Linux: the trust file read alone: %r" % mine.get("/trust.json"))
    extra = set(mine) - set(want) - {"/mods", "/trust.json"}
    check(not extra, "Linux: more of the profile granted: %s" % sorted(extra))
    return len(mine)


def test_windows(cc, tmp):
    lines = run_c(cc, WINDOWS, tmp, "windows")
    check(not any(l.startswith("dropped") for l in lines), "Windows: a grant dropped: %s" % lines)
    grants = {}
    for l in lines:
        if l.startswith("grant "):
            _, access, path = l.split(" ", 2)
            grants[path] = access
    mine = {p[len(PW):]: a for p, a in grants.items() if p == PW or p.startswith(PW + "\\")}
    want = {"\\saves": "file-read", "\\saves\\save": "write", "\\saves\\save-work": "write", "\\saves\\modstore": "write",
            "\\settings": "write", "\\profile.json": "file-write", "\\trust.json": "file-read",
            "\\mods": "read"}
    check(mine == want, "Windows: the profile's grants are %s, not %s" % (mine, want))
    return len(mine)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    test_sources()
    with tempfile.TemporaryDirectory() as tmp:
        n = test_linux(args.cc, Path(tmp)) + test_windows(args.cc, Path(tmp))
    print("PASS: a launcher profile's folder: %d grants on Linux and Windows, exactly the profile's; the parts the "
          "loader reads are the ones the sandbox grants" % n)


if __name__ == "__main__":
    main()
