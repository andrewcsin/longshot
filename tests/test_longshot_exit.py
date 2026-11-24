"""The game's side of play (docs/dev/reference/build.md, "Play: the version folder and the profile"): the rebuild exit
code the game and longshot-builder share (host/longshot_exit.h, build_driver::play::REBUILD_EXIT), and the hand-over of
a game started by itself in a version folder's game folder to the builder two folders up (longshot_handover, checked by
behaviour on made-up paths; hos_main.c's use of it, by source). No game or GPU required.

python -I -B tests/test_longshot_exit.py [--cc gcc]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

HANDOVER_TEST = r"""
#include "longshot_exit.h"
#include <assert.h>
#include <stdio.h>

static const char *files[8];
static int is_file(const char *p) {
    for (int i = 0; files[i]; i++)
        if (!strcmp(files[i], p)) return 1;
    return 0;
}
static int handover(const char *game, const char *by, int argc, char **argv, char *builder) {
    return longshot_handover(game, by, argc, argv, is_file, "Longshot.x86_64", builder, 4096);
}
int main(void) {
    static char builder[4096];
    char *none[] = {"longshot", NULL}, *args[] = {"longshot", "--fullscreen", "", NULL};
    files[0] = "/v/Longshot.x86_64";
    /* (a version folder's game folder, the builder two folders up, started by itself: handed over) */
    assert(handover("/v/builds/default/longshot", NULL, 1, none, builder) && !strcmp(builder, "/v/Longshot.x86_64"));
    assert(handover("/v/builds/ab12/longshot", "", 1, none, builder));
    /* (started by the builder, or the build's own run: never) */
    assert(!handover("/v/builds/default/longshot", "builder", 1, none, builder));
    char *prep[] = {"longshot", "--prepare-shaders", NULL};
    assert(!handover("/v/builds/default/longshot", NULL, 2, prep, builder));
    /* (a folder of no version folder: a developer's, dev.py's, the Test Farm's) */
    assert(!handover("/home/d/game/longshot", NULL, 1, none, builder));
    assert(!handover("/v/build/default/longshot", NULL, 1, none, builder));
    assert(!handover("/w/builds/default/longshot", NULL, 1, none, builder));   /* (no builder there) */
    assert(!handover("longshot", NULL, 1, none, builder) && !handover("/longshot", NULL, 1, none, builder));
    assert(!handover("/builds/default/longshot", NULL, 1, none, builder));
    /* (Windows' separators) */
    files[1] = "C:\\v\\Longshot.x86_64";
    assert(handover("C:\\v\\builds\\default\\longshot.exe", NULL, 1, none, builder) && !strcmp(builder, files[1]));
    /* (a path too long for the buffer: not handed over) */
    assert(!longshot_handover("/v/builds/default/longshot", NULL, 1, none, is_file, "Longshot.x86_64", builder, 8));
    /* (the builder's command line: play, then the game's arguments after --, an empty one kept) */
    char **v = longshot_handover_argv("/v/Longshot.x86_64", 3, args);
    assert(!strcmp(v[0], "/v/Longshot.x86_64") && !strcmp(v[1], "play") && !strcmp(v[2], "--") &&
           !strcmp(v[3], "--fullscreen") && !strcmp(v[4], "") && !v[5]);
    free(v);
    /* (Windows: the command line's arguments after the program's name, as Windows splits it) */
    assert(!wcscmp(longshot_cmdline_tail(L"\"C:\\a b\\longshot.exe\"  --x \"y z\""), L"--x \"y z\""));
    assert(!wcscmp(longshot_cmdline_tail(L"longshot.exe\t-w"), L"-w"));
    assert(!wcscmp(longshot_cmdline_tail(L"longshot.exe"), L""));
    assert(!wcscmp(longshot_cmdline_tail(L"\"C:\\unclosed"), L""));
    assert(LONGSHOT_EXIT_REBUILD == 122);
    /* (the profile's saves, the game's user folder: from LONGSHOT_PROFILE, a separator at its end left out) */
    static char saves[64];
    assert(longshot_profile_saves("/p/ann", '/', saves, sizeof saves) && !strcmp(saves, "/p/ann/saves"));
    assert(longshot_profile_saves("C:\\P\\", '\\', saves, sizeof saves) && !strcmp(saves, "C:\\P\\saves"));
    assert(!longshot_profile_saves(NULL, '/', saves, sizeof saves) && !longshot_profile_saves("", '/', saves, sizeof saves));
    assert(!longshot_profile_saves("/a/long/profile", '/', saves, 12));
    puts("handover: ok");
    return 0;
}
"""


def sources():
    """The code agrees with itself: the builder's exit code, the variable and the builders' names"""
    header = (ROOT / "host" / "longshot_exit.h").read_text(encoding="utf-8")
    play = (ROOT / "builder" / "crates" / "build-driver" / "src" / "play.rs").read_text(encoding="utf-8")
    code = re.search(r"#define LONGSHOT_EXIT_REBUILD (\d+)", header).group(1)
    if f"pub const REBUILD_EXIT: i32 = {code};" not in play:
        raise SystemExit("build_driver::play::REBUILD_EXIT is not host/longshot_exit.h's LONGSHOT_EXIT_REBUILD")
    var = re.search(r'#define LONGSHOT_STARTED_BY "([A-Z_]+)"', header).group(1)
    if f'pub const STARTED_BY: &str = "{var}";' not in play:
        raise SystemExit("build_driver::play::STARTED_BY is not host/longshot_exit.h's")
    if '#define LONGSHOT_BUILDS "builds"' not in header or 'pub const BUILDS: &str = "builds";' not in play:
        raise SystemExit("the version folder's builds/ is not the same on both sides")
    names = (ROOT / "builder" / "crates" / "longshot-builder" / "src" / "play.rs").read_text(encoding="utf-8")
    for name in ("Longshot.exe", "Longshot.x86_64"):
        if f'"{name}"' not in header or f'"{name}"' not in names:
            raise SystemExit(f"{name}: not a name both the game and the builder have")
    # (both starts hand over first, before anything of the game runs or is written: Windows after its paths' check,
    # Linux after the crash window's helper)
    main = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    calls = [m.start() for m in re.finditer(r"\n    hand_over\(argc, argv\);", main)]
    if len(calls) != 2:
        raise SystemExit(f"hos_main.c: hand_over is called {len(calls)} times, not once in each start")
    win = main.index("if (!narrow_paths_ok(argc, argv)) return 1;")
    if not win < calls[0] < main.index("hos_game_layout();", win):
        raise SystemExit("hos_main.c: Windows' start hands over after it lays the folder out")
    linux = main.rindex("const int helper = hos_crash_helper_main(argc, argv);")
    if not linux < calls[1] < main.index("hos_game_layout();", linux):
        raise SystemExit("hos_main.c: Linux's start hands over after it lays the folder out")
    if "execv(builder, v)" not in main or "CreateProcessW(wbuilder, cmd" not in main:
        raise SystemExit("hos_main.c: the hand-over starts no builder")
    # (the profile's saves: the user folder when --user names none, before the per-user place's move is chosen; the
    # settings file in it too)
    profile = main.index("longshot_profile_saves(getenv(LONGSHOT_PROFILE)")
    if not main.index("hos_user_dir = argv[++i]") < profile < main.index("hos_user_dir = saves_dir(beside_user)"):
        raise SystemExit("hos_main.c: the profile's saves are not taken after --user and before the saves' move")
    options = (ROOT / "host" / "options_path.c").read_text(encoding="utf-8")
    if "longshot_profile_saves(getenv(LONGSHOT_PROFILE)" not in options:
        raise SystemExit("options_path.c: the settings are not the profile's")
    play_rs = (ROOT / "builder" / "crates" / "build-driver" / "src" / "play.rs").read_text(encoding="utf-8")
    if 'pub const PROFILE_VAR: &str = "LONGSHOT_PROFILE";' not in play_rs or '#define LONGSHOT_PROFILE "LONGSHOT_PROFILE"' not in header:
        raise SystemExit("the profile's variable is not the same on both sides")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="gcc")
    args = parser.parse_args()
    sources()
    with tempfile.TemporaryDirectory(prefix="longshot-exit-") as tmp:
        src, exe = Path(tmp) / "handover_test.c", Path(tmp) / "handover-test"
        src.write_text(HANDOVER_TEST, encoding="utf-8")
        subprocess.run([args.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-write-strings", "-I", str(ROOT / "host"),
                        str(src), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: the rebuild exit code and the hand-over")


if __name__ == "__main__":
    main()
