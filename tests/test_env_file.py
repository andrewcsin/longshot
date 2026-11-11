"""HOS_ENV_FILE names the switches file a run reads instead of longshot_env.txt beside the game.

A scripted or A/B test run brings its own switches this way, and the player's longshot_env.txt is neither read nor
changed. Unset or empty, the game reads longshot_env.txt as before. A named file that does not exist sets nothing: the
run does not fall back to the player's switches. A switch already in the environment the game was started with goes over
the file's line for it. HOS_CONTROL_PEER_SID, which lets another account into the control bridge's pipe, is refused from
the player's file and still read from the environment.

python -I -B tests/test_env_file.py [--cc gcc]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path
import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


# (a switch whose value is a path to write or read, as the sources read it: stored in a ..dir / ..path / ..file / ..folder
# / ..prefix variable, or handed straight to fopen, open, CreateFile, LoadLibrary or dlopen. Each must be one
# longshot_env.txt cannot set; REVIEWED are the ones it may, on purpose)
GETENV = r'(?:std::)?getenv\("((?:RX|HOS|LONGSHOT|EDEN|NVN|TOTK|SDL)_[A-Z0-9_]+)"\)'
PATH_VALUED = [re.compile(r"\b\w*(?:dir|path|file|folder|prefix)\w*\s*(?:\{|=)\s*" + GETENV, re.I),
               re.compile(r"\b(?:_w?fopen|fopen|open|CreateFile[AW]?|LoadLibrary[AW]?|dlopen)\s*\(\s*" + GETENV)]
REVIEWED = set()   # (none; RX_VK_DLSS_DIR, read by vk_dlss.cpp's env_path, has its own check: check_dlss_dir)


def path_valued_switches():
    found = {}
    for folder, globs in (("host", ("*.c", "*.h")), ("gpu", ("*.c", "*.cpp", "*.h"))):
        for g in globs:
            for f in sorted((ROOT / folder).rglob(g)):
                if "third_party" in f.parts or "tests" in f.parts:
                    continue
                text = f.read_text(encoding="utf-8", errors="replace")
                for pattern in PATH_VALUED:
                    for m in pattern.finditer(text):
                        found.setdefault(m.group(1), f.relative_to(ROOT).as_posix())
    return found


def check_path_valued(cc, main_c, tmp):
    found = path_valued_switches()
    if len(found) < 15:   # (the patterns stopped matching the sources: the check would pass on nothing)
        raise SystemExit("only %d path-valued switches found: update PATH_VALUED" % len(found))
    src = tmp / "allowed.c"
    src.write_text("#include <stdio.h>\n#include <string.h>\n" + block(main_c, "static int env_line_allowed(") +
                   '\nint main(int c, char **v) { for (int i = 1; i < c; i++) if (env_line_allowed(v[i], "x")) '
                   'puts(v[i]); return 0; }\n', encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-Wall", "-Werror", str(src), "-o", str(tmp / "allowed")], check=True)
    names = sorted(set(found) - REVIEWED)
    taken = subprocess.run([str(tmp / "allowed"), *names], capture_output=True, text=True, check=True).stdout.split()
    if taken:
        raise SystemExit("longshot_env.txt can set switches whose value is a path: %s (block them in env_line_allowed, "
                         "host/hos_main.c, or add them to REVIEWED)" % ", ".join("%s (%s)" % (n, found[n]) for n in taken))
    print("PASS: none of the %d switches whose value is a path can be set from longshot_env.txt" % len(names))


# (RX_VK_DLSS_DIR: where NGX loads DLSS's runtime from, the newest it finds. A shared file sets none of it, not even a
# folder named in full on this PC (/tmp, /dev/shm and C:\Users\Public are such folders, which anyone can fill); the
# environment and a file HOS_ENV_FILE names still do)
DLSS_DIRS = {
    "linux": ["/opt/ngx", "/home/x/.local/share/longshot/ngx", "/tmp/x", "/dev/shm/x", "/proc/self/cwd", "ngx", ".", "..",
              "../../Downloads", "~/ngx", "//server/share", "/opt/../home/x", "", "C:\\ngx"],
    "windows": ["C:\\ngx", "d:/games/ngx", "C:\\Users\\Public\\ngx", "Z:\\ngx", "ngx", "C:ngx", "\\ngx",
                "\\\\server\\share", "\\\\?\\C:\\ngx", "//server/share", "..\\ngx", "/opt/ngx", ""],
}


DLSS_OK = "C:\\ngx" if os.name == "nt" else "/opt/ngx"   # (the fixture's own value, taken on this system)


# (the LONGSHOT_ names a shared file may set: the game's own, as host/ and gpu/ read them, but LONGSHOT_PREPARE_ONLY, which
# --prepare-shaders sets; every other LONGSHOT_ name is the builder's, and an update the game starts passes its environment on)
GAME_LONGSHOT = {"LONGSHOT_NO_AV1_NOTICE"}


def check_longshot_names(cc, main_c, tmp):
    game = set()
    for folder in ("host", "gpu"):
        for f in (ROOT / folder).rglob("*"):
            if f.suffix in (".c", ".cpp", ".h") and "third_party" not in f.parts:
                game.update(re.findall(r'\b(?:getenv|env_on)\("(LONGSHOT_[A-Z0-9_]+)"\)', f.read_text(encoding="utf-8", errors="replace")))
    builder = set()
    for folder in ("builder", "nx2", "scripts"):
        for f in (ROOT / folder).rglob("*"):
            if f.suffix in (".py", ".cs", ".c", ".sh") and "third_party" not in f.parts:
                builder.update(re.findall(r"\b(LONGSHOT_[A-Z0-9_]+)\b", f.read_text(encoding="utf-8", errors="replace")))
    builder -= game
    if not GAME_LONGSHOT <= game or len(builder) < 20:
        raise SystemExit("the LONGSHOT_ names found do not look right: update GAME_LONGSHOT (game %s)" % sorted(game))
    src = tmp / "longshot_names.c"
    src.write_text("#include <stdio.h>\n#include <string.h>\n" + block(main_c, "static int env_line_allowed(") +
                   '\nint main(int c, char **v) { for (int i = 1; i < c; i++) if (env_line_allowed(v[i], "1")) '
                   'puts(v[i]); return 0; }\n', encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-Wall", "-Werror", str(src), "-o", str(tmp / "longshot_names")], check=True)
    names = sorted(game | builder)
    taken = set(subprocess.run([str(tmp / "longshot_names"), *names], capture_output=True, text=True,
                               check=True).stdout.split())
    if taken != GAME_LONGSHOT:
        raise SystemExit("longshot_env.txt: LONGSHOT_ names taken %s, expected only the game's %s"
                         % (sorted(taken), sorted(GAME_LONGSHOT)))
    print("PASS: of %d LONGSHOT_ names, a shared longshot_env.txt takes only the game's own %d" % (len(names), len(taken)))


def check_dlss_dir(cc, main_c, tmp):
    src = tmp / "dlss_dir.c"
    src.write_text("#include <stdio.h>\n#include <string.h>\n" + block(main_c, "static int env_line_allowed(") +
                   '\nint main(int c, char **v) { for (int i = 1; i < c; i++) '
                   'printf("%d\\n", env_line_allowed("RX_VK_DLSS_DIR", v[i])); return 0; }\n', encoding="utf-8")
    taken = []
    # (Windows runs its own cases; Linux runs both, the Windows ones built with _WIN32 set)
    for system, cases in DLSS_DIRS.items():
        if os.name == "nt" and system != "windows":
            continue
        exe = tmp / ("dlss_dir_" + system)
        subprocess.run([cc, "-std=c11", "-Wall", "-Werror", *(["-D_WIN32"] if system == "windows" and os.name != "nt" else []), str(src),
                        "-o", str(exe)], check=True)
        got = subprocess.run([str(exe), *cases], capture_output=True, text=True, check=True).stdout.split()
        if len(got) != len(cases):
            raise SystemExit("RX_VK_DLSS_DIR: %d answers for %d values" % (len(got), len(cases)))
        taken += ["%s %r" % (system, v) for v, g in zip(cases, got) if g != "0"]
    if taken:
        raise SystemExit("RX_VK_DLSS_DIR from longshot_env.txt, taken: " + "; ".join(taken))
    print("PASS: a shared longshot_env.txt does not set RX_VK_DLSS_DIR, to any folder")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    main_c = (ROOT / "host" / "hos_main.c").read_text(encoding="utf-8")
    fn = block(main_c, "static int env_line_allowed(") + "\n" + block(main_c, "static void load_longshot_env(void) {")

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        check_path_valued(a.cc, main_c, tmp)
        check_dlss_dir(a.cc, main_c, tmp)
        check_longshot_names(a.cc, main_c, tmp)
        game = tmp / "game"
        game.mkdir()
        # (the player's file sets the game's switches only: not the system's variables, HOS_ENV_FILE or paths)
        (game / "longshot_env.txt").write_text(
            "HOS_T_BESIDE=1\nHOS_T_SHARED=beside\nVK_ADD_LAYER_PATH=/x\nLD_PRELOAD=/x.so\nPATH=C:\\x\nSDL_DYNAMIC_API=/x.so\n"
            "HOS_ENV_FILE=other.txt\nHOS_SAMPLE_FILE=/home/x/.bashrc\nRX_VK_DUMP_DIR=C:\\Users\\x\nRX_VK_SKIP_CODE=2c56,ab\n"
            "RX_VK_DLSS_DIR=" + DLSS_OK + "\nHOS_T_HOME=~\nSDL_VULKAN_LIBRARY=x.dll\nSDL_VIDEO_EGL_DRIVER=x.so\n"
            "SDL_AUDIODRIVER=pulseaudio\nHOS_T_UP=..\nHOS_SAMPLE_FILE=longshot_vk.dll\nRX_VK_FRAME_LOG=x.txt\n"
            "RX_VK_DUMP_DIR=dumps\nHOS_PRESENT_TRACE=t.txt\nRX_VK_DLSS_DIR=\\\\server\\share\n"
            "HOS_AUDIO_DUMP=image.bin\nRX_VK_HANG_DUMP=longshot_options.ini\nRX_VK_SHOTS=user\n"
            "HOS_INPUT_SCRIPT=1:A,2:A\nRX_VK_MENU_SCRIPT=1:INS\nHOS_CONTROL_PEER_SID=S-1-5-21-1-2-3-1001\n"
            "RX_VK_DUMP_NATIVE=0\nRX_DUMP_IR=ir\nRX_SCREENSHOT=romfs\nRX_FLASH_LOG=user\nHOS_SCAN_DT=x\n"
            "RX_VK_FLASH_DUMPS=6\nRX_FRAMEGEN_DUMP=1\nSDL_VIDEO_DUMMY_SAVE_FRAMES=1\n"
            "SDL_VIDEO_OFFSCREEN_SAVE_FRAMES=1\nSDL_AUDIO_DRIVER=disk\nSDL_AUDIODRIVER=pulseaudio,disk\n"
            "SDL_VIDEODRIVER=x11\nRX_VK_FRAME_TRACE=1\n"
            "HOS_T_NOTE=0  # mute\nHOS_T_TAB=off\t# a tab before it\nHOS_T_HASH=a#b\nHOS_T_ONLY= # nothing but a note\n", encoding="utf-8")
        (tmp / "test_env.txt").write_text("# a test run's own switches\nHOS_T_OTHER=1\nHOS_T_SHARED=other\n"
                                          "VK_T_LAYER=/y\nRX_VK_DLSS_DIR=" + DLSS_OK + "\n", encoding="utf-8")
        (tmp / "precedence.txt").write_text("HOS_T_LAUNCH=file\nHOS_T_TWICE=first\nHOS_T_FRESH=1\nHOS_T_TWICE=second\n",
                                            encoding="utf-8")
        exe = str(game / "longshot").replace("\\", "\\\\")
        fixture = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hos_fopen_read.h"   /* (longshot_env.txt read as a regular file only) */
#ifdef _WIN32   /* (the test's own setenv/unsetenv: Windows has _putenv, which the game itself uses there) */
static int setenv(const char *name, const char *value, int overwrite) {
    char s[1024];
    (void)overwrite;
    snprintf(s, sizeof s, "%s=%s", name, value);
    return _putenv(s);
}
static int unsetenv(const char *name) { return setenv(name, "", 1); }
#endif
#define MAX_PATH 260
typedef unsigned long DWORD;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)
static DWORD hos_game_path_a(char *out, DWORD size) {   /* (host/hos_paths.h: the game folder's path) */
    snprintf(out, size, "%s", "''' + exe + r'''");
    return (DWORD)strlen(out);
}
''' + fn + r'''
static int is(const char *name, const char *want) {
    const char *v = getenv(name);
    return want ? v && !strcmp(v, want) : !v;
}
static void clear(void) { unsetenv("HOS_T_NOTE"); unsetenv("HOS_T_TAB"); unsetenv("HOS_T_HASH"); unsetenv("HOS_T_ONLY"); unsetenv("HOS_T_BESIDE"); unsetenv("HOS_T_OTHER"); unsetenv("HOS_T_SHARED"); unsetenv("VK_T_LAYER"); }
int main(int argc, char **argv) {
    (void)argc;
    unsetenv("HOS_ENV_FILE");                      /* out of the box: the file beside the game */
    unsetenv("SDL_AUDIO_DRIVER"), unsetenv("SDL_VIDEO_DUMMY_SAVE_FRAMES"), unsetenv("SDL_VIDEO_OFFSCREEN_SAVE_FRAMES");
    unsetenv("RX_VK_FRAME_TRACE");
    load_longshot_env();
    CHECK(is("HOS_T_BESIDE", "1") && is("HOS_T_SHARED", "beside") && is("HOS_T_OTHER", NULL));
    CHECK(is("VK_ADD_LAYER_PATH", NULL) && is("SDL_DYNAMIC_API", NULL) && is("HOS_ENV_FILE", NULL));
    CHECK(is("HOS_SAMPLE_FILE", NULL) && is("RX_VK_DUMP_DIR", NULL) && is("HOS_T_HOME", NULL));
    CHECK(is("HOS_AUDIO_DUMP", NULL) && is("RX_VK_HANG_DUMP", NULL) && is("RX_VK_SHOTS", NULL));
    CHECK(is("HOS_INPUT_SCRIPT", NULL) && is("RX_VK_MENU_SCRIPT", NULL));
    CHECK(is("HOS_CONTROL_PEER_SID", NULL));       /* (another account into the control pipe: never from a shared file) */
    CHECK(is("RX_VK_DUMP_NATIVE", NULL) && is("RX_DUMP_IR", NULL) && is("RX_SCREENSHOT", NULL) && is("RX_FLASH_LOG", NULL));
    CHECK(is("HOS_SCAN_DT", NULL) && is("RX_VK_FLASH_DUMPS", NULL) && is("RX_FRAMEGEN_DUMP", NULL));
    CHECK(is("RX_VK_SKIP_CODE", "2c56,ab") && is("RX_VK_DLSS_DIR", NULL));
    CHECK(is("SDL_VULKAN_LIBRARY", NULL) && is("SDL_VIDEO_EGL_DRIVER", NULL) && is("HOS_T_UP", NULL));
    CHECK(is("SDL_AUDIODRIVER", "pulseaudio") && is("HOS_SAMPLE_FILE", NULL) && is("RX_VK_FRAME_LOG", NULL));
    CHECK(is("SDL_VIDEO_DUMMY_SAVE_FRAMES", NULL) && is("SDL_VIDEO_OFFSCREEN_SAVE_FRAMES", NULL) && is("SDL_AUDIO_DRIVER", NULL));
    CHECK(is("SDL_VIDEODRIVER", "x11") && is("RX_VK_FRAME_TRACE", NULL));
    CHECK(is("RX_VK_DUMP_DIR", NULL) && is("HOS_PRESENT_TRACE", NULL));
    CHECK(getenv("LD_PRELOAD") == NULL || strcmp(getenv("LD_PRELOAD"), "/x.so"));
    CHECK(getenv("PATH") == NULL || strcmp(getenv("PATH"), "C:\\x"));
    /* a note after a value is not part of it; a '#' inside a value is */
    CHECK(is("HOS_T_NOTE", "0") && is("HOS_T_TAB", "off") && is("HOS_T_HASH", "a#b"));
#ifndef _WIN32   /* (an empty value: Windows' _putenv removes the variable instead) */
    CHECK(is("HOS_T_ONLY", ""));
#endif

    clear();
    setenv("HOS_ENV_FILE", "", 1);                 /* empty: as if unset */
    load_longshot_env();
    CHECK(is("HOS_T_BESIDE", "1") && is("HOS_T_OTHER", NULL));

    clear();
    setenv("HOS_ENV_FILE", argv[1], 1);            /* a test run's own file, and only that one */
    load_longshot_env();
    CHECK(is("HOS_T_OTHER", "1") && is("HOS_T_SHARED", "other") && is("HOS_T_BESIDE", NULL) && is("VK_T_LAYER", "/y"));
    CHECK(is("RX_VK_DLSS_DIR", "''' + DLSS_OK.replace("\\", "\\\\") + r'''"));   /* (the test run's file sets it) */

    clear();
    setenv("HOS_ENV_FILE", argv[2], 1);            /* a file that is not there: nothing, not the player's switches */
    load_longshot_env();
    CHECK(is("HOS_T_BESIDE", NULL) && is("HOS_T_OTHER", NULL) && is("HOS_T_SHARED", NULL));

    /* the environment the game was started with goes first: a switch set for one launch beats the file's line; the file's
       own later lines still replace its earlier ones */
    clear();
    setenv("HOS_T_LAUNCH", "launch", 1);
    setenv("HOS_ENV_FILE", argv[3], 1);
    load_longshot_env();
    CHECK(is("HOS_T_LAUNCH", "launch") && is("HOS_T_TWICE", "second") && is("HOS_T_FRESH", "1"));
    load_longshot_env();                           /* (read again in the same run: the same) */
    CHECK(is("HOS_T_LAUNCH", "launch") && is("HOS_T_TWICE", "second") && is("HOS_T_FRESH", "1"));
    /* HOS_CONTROL_PEER_SID from the environment the game was started with (the Test Farm's agent sets it there): kept,
       whatever the player's file says */
    clear();
    unsetenv("HOS_ENV_FILE");
    setenv("HOS_CONTROL_PEER_SID", "S-1-5-21-7-8-9-1002", 1);
    load_longshot_env();
    CHECK(is("HOS_CONTROL_PEER_SID", "S-1-5-21-7-8-9-1002") && is("HOS_T_BESIDE", "1"));
    clear();                                       /* (RX_VK_DLSS_DIR set in the environment: the player's file keeps it) */
    setenv("RX_VK_DLSS_DIR", "launch_ngx", 1);
    unsetenv("HOS_ENV_FILE");
    load_longshot_env();
    CHECK(is("RX_VK_DLSS_DIR", "launch_ngx") && is("HOS_T_BESIDE", "1"));
    printf("PASS: HOS_ENV_FILE replaces longshot_env.txt; unset or empty reads it as before; the player's file sets only the game's switches, never HOS_CONTROL_PEER_SID or RX_VK_DLSS_DIR, and a note after a value is not part of it; the environment goes over the file\n");
    return 0;
}
'''
        src = tmp / "fixture.c"
        src.write_text(fixture, encoding="utf-8")
        out = tmp / "fixture"
        subprocess.run([a.cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Werror", "-Wno-unused-function", "-I",
                        str(ROOT / "host"), str(src), "-o", str(out)], check=True)
        before = (game / "longshot_env.txt").read_text(encoding="utf-8")
        subprocess.run([str(out), str(tmp / "test_env.txt"), str(tmp / "missing.txt"), str(tmp / "precedence.txt")], check=True)
        if (game / "longshot_env.txt").read_text(encoding="utf-8") != before:
            raise SystemExit("the player's longshot_env.txt was changed")


if __name__ == "__main__":
    main()
