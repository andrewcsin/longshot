"""Valve's own pads under Steam, for their motion sensors (host/steam_pads.h, used by host/pad_sdl.c; #1897).

Started from Steam, the game gets an SDL_GAMECONTROLLER_IGNORE_DEVICES list with Valve's controllers in it, so SDL
opens only Steam Input's stand-in pad, which has no gyroscope. The header is compiled and checked:

- Valve's entries (0x28de, either case) come out of the list and the others stay, in order, as Steam wrote them;
- the Steam Deck's built-in controls (0x28de/0x1205, either case) come out too, so SDL's Steam Deck driver reads the
  Deck's gyroscope and accelerometer beside Steam Input's pad; with keep_deck (HOS_DECK_GYRO=0) they stay, as Steam
  set them;
- a list with no Valve entry, an empty one and none at all come back with nothing taken out;
- a list SDL reads from a file (@path), and one too long for the buffer, are left as they are (-1, nothing written);
- a real Valve pad, the Deck's built-in controls among them, gives its motion only while a Steam stand-in pad is
  open; a stand-in pad, another maker's pad, or a Valve pad with no stand-in open plays as before;
- host/pad_sdl.c's pads_start, cut from the source and compiled with stand-ins for SDL and the log, gets a list as long
  as Steam's real one (some 800 entries, 11 KB, Valve's among the first and again further on, the Deck's twice, a
  trailing comma) out of the environment and gives SDL the list without Valve's entries, and says so, with the list's
  size and the Deck's entries before and after as SDL reads it back; with
  HOS_DECK_GYRO=0 the Deck's two stay. Where it can't (a list from a file, an SDL that can't tell stand-in pads apart,
  SDL refusing the hint), the log warns that Valve's controllers stay in the list, and says why.

python -I -B tests/test_steam_pads.py [--cc clang]
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# (a list as Steam sets it, shortened: Valve's pads, then a Flydigi and a Sony pad Steam also reads itself)
STEAM_LIST = "0x28de/0x1002,0x28de/0x1205,0x28de/0x1304,0x28DE/0x11E0,0x2dc8/0x6000,0x054c/0x0ce6"

FIXTURE = r'''#include <stdio.h>
#include <string.h>
#include "steam_pads.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); return 1; } } while (0)
int main(void) {
    char out[256];
    /* Steam's list: all four Valve entries out, the Steam Deck's too, the rest kept in order */
    CHECK(steam_pads_without_valve("STEAM_LIST", out, sizeof out, 0) == 4);
    CHECK(!strcmp(out, "0x2dc8/0x6000,0x054c/0x0ce6"));
    /* the Steam Deck's on its own, either case: out, so its motion sensors are read */
    CHECK(steam_pads_without_valve("0x28DE/0x1205", out, sizeof out, 0) == 1 && !out[0]);
    CHECK(steam_pads_without_valve("0x28de/0x1205", out, sizeof out, 0) == 1 && !out[0]);
    /* keep_deck (HOS_DECK_GYRO=0): the Steam Deck's stays, as Steam set it; the other Valve pads still come out */
    CHECK(steam_pads_without_valve("STEAM_LIST", out, sizeof out, 1) == 3);
    CHECK(!strcmp(out, "0x28de/0x1205,0x2dc8/0x6000,0x054c/0x0ce6"));
    CHECK(steam_pads_without_valve("0x28DE/0x1205", out, sizeof out, 1) == 0 && !strcmp(out, "0x28DE/0x1205"));
    /* only Valve's: an empty list */
    CHECK(steam_pads_without_valve("0x28de/0x1304", out, sizeof out, 0) == 1 && !out[0]);
    /* none of Valve's: the same list back */
    CHECK(steam_pads_without_valve("0x2dc8/0x6000,0x054c/0x0ce6", out, sizeof out, 0) == 0);
    CHECK(!strcmp(out, "0x2dc8/0x6000,0x054c/0x0ce6"));
    /* empty and missing */
    CHECK(steam_pads_without_valve("", out, sizeof out, 0) == 0 && !out[0]);
    CHECK(steam_pads_without_valve(NULL, out, sizeof out, 0) == 0 && !out[0]);
    /* empty entries and a trailing comma drop out */
    CHECK(steam_pads_without_valve("0x054c/0x0ce6,,0x28de/0x1304,", out, sizeof out, 0) == 1);
    CHECK(!strcmp(out, "0x054c/0x0ce6"));
    /* a list from a file stays as it is */
    CHECK(steam_pads_without_valve(" @/tmp/list.txt", out, sizeof out, 0) == -1 && !out[0]);
    /* too long for the buffer: left as it is */
    char small[16];
    CHECK(steam_pads_without_valve("0x28de/0x1304,0x2dc8/0x6000,0x054c/0x0ce6", small, sizeof small, 0) == -1 && !small[0]);
    CHECK(steam_pads_without_valve("0x28de/0x1304", small, 0, 0) == -1);
    /* counting a list's entries and the Steam Deck's among them (the log's before and after) */
    int deck = -1;
    CHECK(steam_pads_count("0x28de/0x1205,0x2dc8/0x6000,0x28DE/0x1205,", &deck) == 3 && deck == 2);
    CHECK(steam_pads_count("", &deck) == 0 && deck == 0);
    CHECK(steam_pads_count(NULL, &deck) == 0 && deck == 0);
    /* motion only: a real Valve pad while a stand-in is open (the Steam Deck's built-in controls are one: vendor
       0x28de, no Steam Input handle; their buttons come through Steam Input's pad as the player's layout maps them) */
    CHECK(steam_pads_motion_only(0x28de, 0, 1) == 1);
    CHECK(steam_pads_motion_only(0x28de, 0, 0) == 0);                     /* no stand-in: plays as before */
    CHECK(steam_pads_motion_only(0x28de, 0xfa9962907718ULL, 1) == 0);    /* the stand-in itself */
    CHECK(steam_pads_motion_only(0x054c, 0, 1) == 0);                     /* another maker's pad */
    /* the Deck's built-in controls: Valve's, the Deck's product id, no Steam handle */
    CHECK(steam_pads_deck_builtin(0x28de, 0x1205, 0) == 1);
    CHECK(steam_pads_deck_builtin(0x28de, 0x1205, 0xfa9962907718ULL) == 0);   /* Steam's stand-in for them */
    CHECK(steam_pads_deck_builtin(0x28de, 0x1002, 0) == 0);                   /* a Steam Controller */
    CHECK(steam_pads_deck_builtin(0x054c, 0x1205, 0) == 0);                   /* another maker's product id */
    CHECK(steam_pads_deck_builtin(0, 0, 0) == 0);                             /* unknown identity */
    puts("ok: Steam's ignore list without Valve's pads (the Steam Deck's too), their motion-only rule, and the Deck's built-in controls");
    return 0;
}
'''.replace("STEAM_LIST", STEAM_LIST)




def steam_like_list():
    """A list shaped like the one Steam sets on a Steam Deck in Game Mode (Steam client of November 2026: 793 entries,
    11102 characters): Valve's pads first, the Deck's (0x28de/0x1205) among them, one in upper case, then hundreds of
    other makers' pads, Valve's again further on with the Deck's a second time, and a trailing comma. Made up from that
    pattern, not copied"""
    valve_first = ["0x28de/0x1002", "0x28de/0x1003", "0x28de/0x1071", "0x28de/0x1205", "0x28de/0x1206"]
    valve_first += ["0x28de/0x%04x" % p for p in range(0x12f0, 0x1300)] + ["0x28DE/0x11E0"]
    valve_later = ["0x28de/0x1101", "0x28de/0x1142", "0x28de/0x1205", "0x28de/0x1304"]
    others = ["0x%04x/0x%04x" % (0x0100 + 0x37 * (i % 97), 0x2000 + 3 * i) for i in range(764)]
    entries = ["0x2808/0x1015"] + valve_first + others[:500] + valve_later + others[500:] + ["0x28de/0x11fc", "0x2dc8/0x6007"]
    return ",".join(entries) + ",", entries


PADS_START = r'''#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "steam_pads.h"
#include "../gpu/vk/compat/longshot_env.h"
enum { HOS_SDL_GAMEPAD = 0x2000 };
static int knows = 1, override_ok = 1;
static char *given;          /* (the list given to SDL over the environment's, or NULL) */
static char logged[8192];
enum { HOS_LOG_ERROR, HOS_LOG_WARN, HOS_LOG_INFO };
static void log_line(int level, const char *fmt, va_list ap) {
    size_t n = strlen(logged);
    snprintf(logged + n, sizeof logged - n, "%s", level == HOS_LOG_WARN ? "[warn] " : level == HOS_LOG_ERROR ? "[error] " : "");
    n = strlen(logged);
    vsnprintf(logged + n, sizeof logged - n, fmt, ap);
    strncat(logged, "\n", sizeof logged - strlen(logged) - 1);
}
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_line(HOS_LOG_INFO, fmt, ap);
    va_end(ap);
}
static void hos_log_at(int level, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    log_line(level, fmt, ap);
    va_end(ap);
}
static void hos_sdl_hint(const char *name, const char *value) { (void)name, (void)value; }
static int hos_sdl_knows_steam_pads(void) { return knows; }
static int hos_sdl_hint_override(const char *name, const char *value) {
    if (strcmp(name, "SDL_GAMECONTROLLER_IGNORE_DEVICES") || !override_ok) return 0;
    free(given);
    given = strdup(value);   /* (SDL keeps its own copy) */
    return 1;
}
static const char *hos_sdl_hint_value(const char *name) {
    return strcmp(name, "SDL_GAMECONTROLLER_IGNORE_DEVICES") ? NULL : given ? given : getenv(name);
}
static int hos_sdl_init(uint32_t subsystems) { return subsystems == HOS_SDL_GAMEPAD; }
static const char *hos_sdl_error(void) { return ""; }
PADS_START_BODY
/* argv: knows override_ok; prints the list given to SDL (or "-"), then the log */
int main(int argc, char **argv) {
    if (argc > 2) knows = atoi(argv[1]), override_ok = atoi(argv[2]);
    if (!pads_start()) return 2;
    printf("%s\n%s", given ? given : "-", logged);
    return 0;
}
'''


def run_pads_start(exe, env_list, deck_gyro=None, knows=1, override_ok=1):
    """pads_start under this environment: (the list given to SDL or None, the log)"""
    env = {k: v for k, v in os.environ.items() if k not in ("SDL_GAMECONTROLLER_IGNORE_DEVICES", "HOS_DECK_GYRO",
                                                               "HOS_HEADLESS")}
    if env_list is not None:
        env["SDL_GAMECONTROLLER_IGNORE_DEVICES"] = env_list
    if deck_gyro is not None:
        env["HOS_DECK_GYRO"] = deck_gyro
    r = subprocess.run([str(exe), str(knows), str(override_ok)], capture_output=True, text=True, env=env)
    if r.returncode:
        raise SystemExit("pads_start's stand-in run failed (%d): %s" % (r.returncode, r.stderr))
    given, _, log = r.stdout.partition("\n")
    return (None if given == "-" else given), log


def check_pads_start(cc, d):
    """pads_start from host/pad_sdl.c with Steam's real-sized list, and the log when the list can't be changed"""
    text = (ROOT / "host" / "pad_sdl.c").read_text(encoding="utf-8")
    body = block(text, "static int pads_start(void) {")
    src, exe = Path(d) / "pads_start_test.c", Path(d) / "pads_start_test"
    src.write_text(PADS_START.replace("PADS_START_BODY", body), encoding="utf-8")
    subprocess.run([cc, "-std=c11", "-D_POSIX_C_SOURCE=200809L", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                    "-I", str(ROOT / "host"), str(src), "-o", str(exe)], check=True)
    steam, entries = steam_like_list()
    assert len(steam) > 11000 and len(entries) > 790, (len(steam), len(entries))
    others = [e for e in entries if not e.lower().startswith("0x28de/")]
    fails = []

    def expect(what, ok):
        if not ok:
            fails.append(what)

    # Steam's real-sized list: every Valve entry out, the Deck's two too, the others kept in order, and said
    given, log = run_pads_start(exe, steam)
    expect("Steam's real-sized list (%d characters) reaches SDL without Valve's entries" % len(steam),
           given is not None and given.split(",") == others)
    expect("the log says Valve's controllers, the Deck's too, came out of the list",
           "taken out of Steam's ignore list" in log and "the Steam Deck's too" in log)
    expect("the log gives the list's size before and after, and the Deck's entries in each, as SDL reads it",
           "hid: SDL's controller ignore list: Steam's %d characters, %d entries (the Steam Deck's 2); now %d characters,"
           " %d entries (the Steam Deck's 0)" % (len(steam), len(entries), len(",".join(others)), len(others)) in log)
    # HOS_DECK_GYRO=0: the Deck's two stay, the other Valve pads come out
    given, log = run_pads_start(exe, steam, deck_gyro="0")
    expect("HOS_DECK_GYRO=0: the Deck's entries stay, Valve's others come out",
           given is not None and given.split(",") == [e for e in entries if e.lower() == "0x28de/0x1205" or
                                                       not e.lower().startswith("0x28de/")])
    # nothing of Valve's in the list, or no list: nothing given, nothing said
    for env_list in ("0x2dc8/0x6000,0x054c/0x0ce6", None):
        given, log = run_pads_start(exe, env_list)
        expect("no Valve entry (%r): the list left as it is, quietly" % env_list, given is None and "hid: Valve" not in log)
    # wanted and couldn't: said, with the reason
    for what, env_list, knows, override_ok, reason in (
            ("a list SDL reads from a file", "@/home/deck/list.txt", 1, 1, "from a file"),
            ("an SDL that can't tell Steam's stand-in pads apart", steam, 0, 1, "stand-in"),
            ("SDL refusing the hint", steam, 1, 0, "refused")):
        given, log = run_pads_start(exe, env_list, knows=knows, override_ok=override_ok)
        expect("%s: the log gives the list SDL still reads" % what,
               env_list.startswith("@") or "now %d characters, %d entries (the Steam Deck's 2)" % (len(steam), len(entries))
               in log)
        expect("%s: the log says Valve's controllers stay in Steam's ignore list, and why" % what,
               "[warn] hid: Valve's controllers" in log and "stay in Steam's ignore list" in log and reason in log and
               "taken out" not in log)
    for f in fails:
        print("FAIL: pads_start: " + f)
    return not fails


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    with tempfile.TemporaryDirectory() as d:
        src, exe = Path(d) / "steam_pads_test.c", Path(d) / "steam_pads_test"
        src.write_text(FIXTURE, encoding="utf-8")
        subprocess.run([a.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"), str(src), "-o",
                        str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print(r.stdout.strip() or r.stderr.strip())
        started = check_pads_start(a.cc, d)
        if started:
            print("ok: pads_start gives SDL Steam's real-sized list without Valve's pads, and says when it can't")
        if r.returncode or not started:
            raise SystemExit(1)


if __name__ == "__main__":
    main()
