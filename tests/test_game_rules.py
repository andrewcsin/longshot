"""The mods' damage rules on the game's side, without a game (host/game/rules.c; docs/dev/reference/actors.md, assets/modding/docs/rules.md).

Source checks: the inline site rules.lifeHit (host/game/sites/<build>/sites.toml) is where the Debug tab's Damage taken is
(f_804bd8c0, before its first compare-and-swap; the other two only add to a life), reads the table host/game/sites.def's
HOS_TABLE line names, and its C as nx2/hooks.py emits it tests that the write lowers the life first (every actor's life
is written every frame, a hit of 0 most frames), then loads the pointer (relaxed), and only then counts itself a reader
and calls the host's C, never script.

tests/game_rules_test.c then compiles host/game/rules.c with that emitted C and checks, over made-up life components
(built from the offsets written out, not rules.h's names, nothing of the game): the rules' arithmetic (scales in order,
then adds, then the clamp, never a heal, at most the maximum), each `where` (the target's type, the source's kind from
this frame's flag at +0x1370 and not the last frame's copy, the hit's size), Link told from the other actors by his
component's class and name, an unreadable type left as the game had it, a write to another field, a hit of 0 (every
frame's write, and the game's clamp of a life above its maximum) and a heal left alone, a failed compare-and-swap giving
the same life, the ruled hit handed to the Debug tab once (hos_rules_hit), and the table published, copied and taken
back. tests/test_rules_debug_damage.py has the rule and the Debug tab's guard together.

    python -I tests/test_game_rules.py [--cc gcc]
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

HOS_H = r'''#pragma once
#include <stdint.h>
#include <string.h>
typedef struct GuestContext { uint64_t x[32]; } Ctx;
#define A64_NOESC
#define SLOTS 0x84c00000ull
#define HEAP 0x10000000ull
extern unsigned char slots[0x400000], heap[0x100000];
extern int self_is_guest;
extern Ctx self_ctx;
static inline void *hos_guest_range(uint64_t a, uint64_t n) {
    if (a >= SLOTS && n <= sizeof slots && a - SLOTS <= sizeof slots - n) return slots + (a - SLOTS);
    if (a >= HEAP && n <= sizeof heap && a - HEAP <= sizeof heap - n) return heap + (a - HEAP);
    return (void *)0;
}
#define HOS_WRITTEN(p, n) ((void)(p), (void)(n))
static inline int hos_game_is_mkw(void) { return 0; }
void hos_log(const char *fmt, ...);
'''

SITES_H = r'''#pragma once
#include "../hos.h"
typedef int (*HosSiteFn)(Ctx *A64_NOESC c);
int hos_site_set(const char *name, HosSiteFn fn);
int hos_table_publish(const char *name, const void *table);
extern const void *volatile hos_rules_life_table;
extern const void *volatile hos_rules_spawn_table;
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    hit = table.get("rules.lifeHit")
    check(hit is not None and "rules.lifeWrite" not in table, "host/game/sites/<build>/sites.toml: rules.lifeHit, and no rule at the "
          "heals' compare-and-swaps")
    check(hit.function == "f_804bd8c0" and hit.at == "before" and hit.offset == 0x438,
          "rules.lifeHit is before f_804bd8c0's first compare-and-swap (0x438)")
    check(hit.rule == "life_rules_hit" and hit.value == "rules.life", "rules.lifeHit is the table template over rules.life")
    check(hit.shape == "data" and hit.thread == "worker", "a data rule, on any thread")
    values = hooks.host_values()
    check(values.get("rules.life") == ("rules_life", "table", "hos_rules_life_table"),
          "host/game/sites.def has no HOS_TABLE line for rules.life: %r" % (values.get("rules.life"),))
    text = hooks.line(hit, values)
    lines = {"rules.lifeHit": text}
    check("hos_site_" not in text, "an inline rule has no flag or callback")
    # a write that does not lower the life: one compare; then the pointer (relaxed); the reader count only once it is set
    check(text.index("if ((uint32_t)c->x[12] < (uint32_t)c->x[11] && __atomic_load_n(&hos_rules_life_table, "
                     "__ATOMIC_RELAXED))")
          < text.index("__atomic_add_fetch(&hos_table_readers_rules_life")
          < text.index("hos_rules_life(c, _t,") < text.index("__atomic_sub_fetch(&hos_table_readers_rules_life"),
          "the rule's C is not compare, load, enter, apply, leave")
    check("c->x[12] = hos_rules_life(c, _t, c->x[19], c->x[13], (uint32_t)c->x[11], (uint32_t)c->x[12], "
          "(uint32_t)c->x[9]);" in text, "the rule writes w12 from x19, x13, w11, w12 and the hit x9, and never x9")
    # the host's apply is the one the template names, and the table its symbol
    rules = (ROOT / "host/game/rules.c").read_text(encoding="utf-8")
    check("uint32_t hos_rules_life(Ctx *c, const void *table, uint64_t target, uint64_t life, uint32_t old, uint32_t next,"
          in rules and "const void *volatile hos_rules_life_table;" in rules, "host/game/rules.c: the sites' function and table")
    check('hos_table_publish("rules.life"' in block(rules, "static int publish(") and
          'hos_table_publish("rules.spawn"' in block(rules, "static int publish_spawn("), "the rules are published by name")
    # the actor-life rules: before the set-up's two stores, inline rules over their own table
    for name, off, rule_, fn in (("rules.lifeInitMax", 0x19c, "spawn_rules_max", "hos_rules_spawn_max"),
                                 ("rules.lifeInit", 0x35c, "spawn_rules_life", "hos_rules_spawn_life")):
        t = table.get(name)
        check(t is not None and t.function == "f_808f8c50" and t.at == "before" and t.offset == off and
              list(t.args) == ["x19:ptr:target", "x9:ptr:cell", "w8:u32:value"],
              "%s: before f_808f8c50's store at +%#x, x19 the component, x9 the cell, w8 the value" % (name, off))
        check(t.rule == rule_ and t.value == "rules.spawn" and t.shape == "data" and t.thread == "worker",
              "%s: the inline rule %s over rules.spawn, on the game's threads" % (name, rule_))
        text = hooks.line(t, values)
        check("hos_site_" not in text and text.index("__atomic_load_n(&hos_rules_spawn_table, __ATOMIC_RELAXED)")
              < text.index("c->x[8] = (uint64_t)%s(c, _t, c->x[19], c->x[9], (uint32_t)c->x[8]);" % fn),
              "%s: load, then the value from the host's C" % name)
        lines[name] = text
    check(values.get("rules.spawn") == ("rules_spawn", "table", "hos_rules_spawn_table"),
          "host/game/sites.def has no HOS_TABLE line for rules.spawn")
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    lines = source_checks()
    with tempfile.TemporaryDirectory(prefix="game-rules-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(SITES_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "rules.c", "rules.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        (tmp / "hooks_lines.h").write_text("static void hook_hit(Ctx *c) {\n%s\n}\nstatic void hook_init_max(Ctx *c) {\n%s\n}\n"
                                           "static void hook_init_life(Ctx *c) {\n%s\n}\n"
                                           % (lines["rules.lifeHit"], lines["rules.lifeInitMax"], lines["rules.lifeInit"]),
                                           encoding="utf-8")
        exe = tmp / ("game_rules_test.exe" if os.name == "nt" else "game_rules_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_rules_test.c"), str(tmp / "game" / "flags.c"),
                        str(tmp / "game" / "rules.c"), "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_rules_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the damage rules' sites, their table and their arithmetic")


if __name__ == "__main__":
    main()
