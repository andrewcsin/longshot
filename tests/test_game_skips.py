"""The mods' skipped events, on the game's side, without a game (host/game/skips.c; assets/modding/docs/rules.md#skips).

Source checks: the three opening sites (host/game/sites/<build>/sites.toml: opening.request, opening.timeline, opening.skipQuery)
call the mods' skips before Skip opening (host/oot_sites.c), Link's update outside an event resets them with Skip
opening's (host/hos_main.c), the table is a HOS_TABLE line of host/game/sites.def, and host/modapi/rules.c publishes it
at the rules' point and drops a stopped mod's.

tests/game_skips_test.c then compiles host/game/skips.c and checks over made-up guest memory (the offsets written out,
nothing of the game): no table answering -1 everywhere, a request of another name not arming, a skipped event's request
arming (logged once), its timelines left unstarted with the player's hold bit cleared, the query answered "skipped" in x0,
the arm dropped once no event plays and at another request, an unreadable request left alone, and the table taken back.

    python -I tests/test_game_skips.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
BUILD = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348"
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "nx2"))
import hooks   # noqa: E402
from srccut import block   # noqa: E402
import test_game_rules   # noqa: E402  (the same stand-in for hos.h)

SITES_H = r'''#pragma once
#include "../hos.h"
int hos_table_publish(const char *name, const void *table);
extern volatile uint32_t hos_table_readers_events_skips;
static inline const void *hos_table_enter(volatile uint32_t *readers, const void *const volatile *symbol) {
    __atomic_add_fetch(readers, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(symbol, __ATOMIC_SEQ_CST);
}
static inline void hos_table_leave(volatile uint32_t *readers) { __atomic_sub_fetch(readers, 1, __ATOMIC_RELEASE); }
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    for name in ("opening.request", "opening.timeline", "opening.skipQuery"):
        check(name in table, "host/game/sites/<build>/sites.toml has no %s" % name)
    values = hooks.host_values()
    check(values.get("events.skips") == ("events_skips", "table", "hos_event_skips_table"),
          "host/game/sites.def has no HOS_TABLE line for events.skips: %r" % (values.get("events.skips"),))
    sites = (ROOT / "host/oot_sites.c").read_text(encoding="utf-8")
    req = block(sites, "int hos_site_opening_request(Ctx *A64_NOESC c) {")
    check(req.index("game_skips_site(c, 0);") < req.index("hos_oot_opening(c, 0);"), "opening.request: the skips first")
    check("int hos_site_opening_timeline(Ctx *A64_NOESC c) { return game_skips_site(c, 1) > 0 ? 1 : hos_oot_opening(c, 1); }" in sites,
          "opening.timeline: a mod's skip first, then Skip opening")
    check("int hos_site_opening_skip_query(Ctx *A64_NOESC c) { return game_skips_site(c, 2) > 0 ? 1 : hos_oot_opening(c, 2); }" in sites,
          "opening.skipQuery: a mod's skip first, then Skip opening")
    main = (ROOT / "host/hos_main.c").read_text(encoding="utf-8")
    cut = main[main.index("if (!oot_event_playing(c)) {   /* the opening has let Link go"):][:400]
    check("hos_oot_opening(c, 3);" in cut and "game_skips_site(c, 3);" in cut, "hos_main.c: the skips' arm reset with Skip opening's")
    mod = (ROOT / "host/modapi/rules.c").read_text(encoding="utf-8")
    check("skips_frame();" in block(mod, "void modrt_rules_frame(void) {"), "rules.c: the skips go to the game at the rules' point")
    check("skips_mod_gone(m);" in block(mod, "void modrt_rules_mod_gone(ModRt *m) {"), "rules.c: a mod's skips go with it")
    check("skip_remove(ctx->mod, rule)" in block(mod, "lsapi_status lsapi_impl_rules_remove("), "rules.c: remove takes a skip")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    source_checks()
    with tempfile.TemporaryDirectory(prefix="game-skips-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_rules.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(SITES_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "skips.c", "skips.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        exe = tmp / ("game_skips_test.exe" if os.name == "nt" else "game_skips_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_skips_test.c"), str(tmp / "game" / "flags.c"),
                        str(tmp / "game" / "skips.c"), "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_skips_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the mods' skipped events at the opening sites")


if __name__ == "__main__":
    main()
