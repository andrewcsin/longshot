"""The mods' damage rules and the Debug tab's Damage taken at the same write of Link's life, together, without a game.

The site rules.lifeHit (game/<build>/sites.toml, nx2/hooks.py's life_rules_hit) and nx2/oot_patches.py patch_life's
guard both sit before f_804bd8c0's first compare-and-swap, the rule first. The guard scales the hit the rules made
(host/game/rules.c hos_rules_hit), so the two compose as docs/modding/rules.md says: the rules, then the Debug tab's
Half, Double or Quadruple, then heart protection. tests/rules_debug_damage_test.c compiles the rule's line as the lift
emits it and the guard as the patch writes it, over host/game/rules.c and host/oot_damage.c, and checks every old life
and hit for rules with a scale, an add, a min and a max, each setting, protection on and off, a failed compare-and-swap
again (w12 recomputed from w9, which neither changes), and a hit of 0 left alone.

    python -I tests/test_rules_debug_damage.py [--cc gcc]
"""
import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
sys.path.insert(0, str(ROOT / "nx2"))
import hooks   # noqa: E402
import oot_patches as patches   # noqa: E402
import test_game_rules   # noqa: E402  (the same stand-ins for hos.h and sites.h)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    table = {s.name: s for s in hooks.load(test_game_rules.BUILD)}
    rule = hooks.line(table["rules.lifeHit"], hooks.host_values())
    source = '#include "a64.h"\n' + patches.LIFE_HEAD + patches.LIFE_CAS + '\n' + patches.LIFE_CAS + '\n}\n'
    made = patches.patch_life(source)
    if not made or "hos_rules_hit(c->x[19], (uint32_t)c->x[11], (uint32_t)c->x[9])" not in made:
        raise SystemExit("FAIL: patch_life's first guard does not scale the hit the rules made")
    guard = made.split(patches.LIFE_HEAD)[1].split(patches.LIFE_CAS)[0]
    damage = "\n".join(l for l in (ROOT / "host/oot_damage.c").read_text(encoding="utf-8").splitlines()
                       if not l.startswith("#include"))
    with tempfile.TemporaryDirectory(prefix="rules-debug-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_rules.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(test_game_rules.SITES_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "rules.c", "rules.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        (tmp / "site.h").write_text("static void site(Ctx *c) {\n%s\n%s\n}\n" % (rule, guard), encoding="utf-8")
        (tmp / "damage.c").write_text("#include <stdint.h>\nenum { HOS_OPT_DAMAGE_TAKEN = 55 };\nint rx_option(int id, int "
                                      "otherwise);\nint hos_oot_hearts_enabled(void);\n" + damage, encoding="utf-8")
        exe = tmp / ("rules_debug_damage_test.exe" if os.name == "nt" else "rules_debug_damage_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "rules_debug_damage_test.c"), str(tmp / "damage.c")] +
                       [str(tmp / "game" / n) for n in ("flags.c", "rules.c")] + ["-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        if r.returncode:
            raise SystemExit("FAIL: rules_debug_damage_test: %s%s" % (r.stdout, r.stderr[-3000:]))
    print("PASS: the mods' damage rules and the Debug tab's Damage taken compose at Link's life write")


if __name__ == "__main__":
    main()
