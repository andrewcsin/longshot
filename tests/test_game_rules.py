"""The mods' damage rules on the game's side, without a game (host/game/rules.c; docs/actors.md, docs/modding/rules.md).

Source checks: the two inline sites (rules.lifeHit, rules.lifeWrite in game/<build>/sites.toml) are where the Debug tab's
Damage taken is (f_804bd8c0, before its two compare-and-swaps), read the table host/game/sites.def's HOS_TABLE line names,
and their C as nx2/hooks.py emits it costs one relaxed load while no table is published (the reader count's adds only
inside the test of the pointer), and calls nothing but the host's C.

tests/game_rules_test.c then compiles host/game/rules.c with that emitted C and checks, over made-up life components (the
layout host/game/rules.h names, nothing of the game): the rules' arithmetic (scales in order, then adds, then the clamp,
never a heal, at most the maximum), each `where` (the target's type, the source's kind, the hit's size), Link told from
the other actors by his component's class and name, a write to another field left alone, and the table published, copied
and taken back.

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
'''


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    hit, write = table.get("rules.lifeHit"), table.get("rules.lifeWrite")
    check(hit and write, "game/<build>/sites.toml has no rules.lifeHit or rules.lifeWrite")
    check(hit.function == write.function == "f_804bd8c0" and hit.at == write.at == "before",
          "the rules' sites are before f_804bd8c0's two compare-and-swaps")
    check((hit.offset, write.offset) == (0x438, 0x610), "the rules' sites are at the compare-and-swaps (0x438, 0x610)")
    check(hit.rule == "life_rules_hit" and write.rule == "life_rules" and hit.value == write.value == "rules.life",
          "the rules' sites are the table templates over rules.life")
    check(hit.shape == write.shape == "data" and hit.thread == write.thread == "worker", "data rules, on any thread")
    values = hooks.host_values()
    check(values.get("rules.life") == ("rules_life", "table", "hos_rules_life_table"),
          "host/game/sites.def has no HOS_TABLE line for rules.life: %r" % (values.get("rules.life"),))
    lines = {n: hooks.line(table[n], values) for n in ("rules.lifeHit", "rules.lifeWrite")}
    for name, text in lines.items():
        check("hos_site_" not in text, "%s: an inline rule has no flag or callback" % name)
        # off: one relaxed load of the pointer, and the reader count's adds only once it is not NULL
        check(text.index("__atomic_load_n(&hos_rules_life_table, __ATOMIC_RELAXED)")
              < text.index("__atomic_add_fetch(&hos_table_readers_rules_life")
              < text.index("hos_rules_life(c, _t,") < text.index("__atomic_sub_fetch(&hos_table_readers_rules_life"),
              "%s: the rule's C is not load, enter, apply, leave" % name)
        check("c->x[12] = hos_rules_life(c, _t, c->x[19], c->x[13], (uint32_t)c->x[11], (uint32_t)c->x[12]," in text,
              "%s: the rule writes w12 from x19, x13, w11 and w12" % name)
    check(lines["rules.lifeHit"].rstrip().endswith("(uint32_t)c->x[9]); __atomic_sub_fetch(&hos_table_readers_rules_life, "
                                                   "1, __ATOMIC_RELEASE); } }   /* (nx2/hooks.py: rule rules.lifeHit) */"),
          "rules.lifeHit's hit is x9, the whole hit")
    check("(uint32_t)c->x[11] - (uint32_t)c->x[12])" in lines["rules.lifeWrite"], "rules.lifeWrite's hit is the difference")
    # the host's apply is the one the template names, and the table its symbol
    rules = (ROOT / "host/game/rules.c").read_text(encoding="utf-8")
    check("uint32_t hos_rules_life(Ctx *c, const void *table, uint64_t target, uint64_t life, uint32_t old, uint32_t next,"
          in rules and "const void *volatile hos_rules_life_table;" in rules, "host/game/rules.c: the sites' function and table")
    check('hos_table_publish("rules.life"' in block(rules, "int game_rules_life_set("), "the rules are published by name")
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
        (tmp / "hooks_lines.h").write_text(
            "static void hook_hit(Ctx *c) {\n%s\n}\nstatic void hook_write(Ctx *c) {\n%s\n}\n"
            % (lines["rules.lifeHit"], lines["rules.lifeWrite"]), encoding="utf-8")
        exe = tmp / ("game_rules_test.exe" if os.name == "nt" else "game_rules_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_rules_test.c"), str(tmp / "game" / "flags.c"),
                        str(tmp / "game" / "rules.c"), "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_rules_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the damage rules' sites, their table and their arithmetic")


if __name__ == "__main__":
    main()
