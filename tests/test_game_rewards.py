"""What a placement gives, on the game's side, without a game (host/game/rewards.c; docs/dev/reference/items.md, "What a
placement gives"; assets/modding/docs/rules.md#rewards).

Source checks: the inline sites rewards.drop and rewards.dropOther (host/game/sites/<build>/sites.toml) are just after the two
calls of the drop reader f_80bf1c00 (in f_82f145e0 and f_82f162f0), each with the drop's record and the reader's record
of the actor in the registers that hold them there; both are the table template reward_rules_drop over the table
host/game/sites.def's HOS_TABLE line names, whose C as nx2/hooks.py emits it is one relaxed load of the pointer, then
the reader count around the host's C, never script. The script side (host/modapi/rules.c) takes the claim
items.rewards with a mod's first reward and gives it back with its last, and publishes the table at the frame's serial
point with the damage rules.

tests/game_rewards_test.c then compiles host/game/rewards.c with the emitted C and checks, over made-up drops (built from
the offsets written out, not rewards.h's names, nothing of the game): no table changing nothing, a reward by placement id
written in place of the drop's name (from either site), a later reward for the same place winning, an id 0 left out, a
placement the save does not keep by id never matched, a reward too long for the drop's buffer leaving the game's own,
an unreadable actor or record left alone, and the table taken back.

    python -I tests/test_game_rewards.py [--cc gcc]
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
import test_game_rules   # noqa: E402  (the same stand-ins for hos.h and sites.h)


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


def source_checks():
    table = {s.name: s for s in hooks.load(BUILD)}
    values = hooks.host_values()
    check(values.get("rewards.drop") == ("rewards_drop", "table", "hos_rewards_drop_table"),
          "host/game/sites.def has no HOS_TABLE line for rewards.drop: %r" % (values.get("rewards.drop"),))
    lines = {}
    for name, function, offset, drop, info in (("rewards.drop", "f_82f145e0", 0x2ac, "x24", "x22"),
                                               ("rewards.dropOther", "f_82f162f0", 0x274, "x22", "x23")):
        s = table.get(name)
        check(s is not None, "host/game/sites/<build>/sites.toml has no %s" % name)
        check(s.function == function and s.at == "before" and s.offset == offset,
              "%s: just after its function's call of the drop reader (%s +0x%x)" % (name, function, offset))
        # (the call is the word before the site, and the signature covers it: the site follows the reader's call)
        check(s.signature_offset + 4 * 4 == offset - 4 and s.signature[4] == (0x94000000, 0xfc000000),
              "%s: its signature's fifth word is the call (bl *) just before the site" % name)
        check(s.shape == "data" and s.thread == "worker" and s.rule == "reward_rules_drop" and s.value == "rewards.drop",
              "%s: the table template over rewards.drop, on any thread" % name)
        check(list(s.args) == ["%s:ptr:drop" % drop, "%s:ptr:info" % info],
              "%s: the drop's record in %s and the reader's record in %s" % (name, drop, info))
        text = hooks.line(s, values)
        check("hos_site_" not in text, "an inline rule has no flag or callback")
        check(text.index("if (__atomic_load_n(&hos_rewards_drop_table, __ATOMIC_RELAXED))")
              < text.index("__atomic_add_fetch(&hos_table_readers_rewards_drop")
              < text.index("hos_rewards_drop(c, _t, c->x[%s], c->x[%s]);" % (drop[1:], info[1:]))
              < text.index("__atomic_sub_fetch(&hos_table_readers_rewards_drop"),
              "%s: the rule's C is not load, enter, apply, leave" % name)
        lines[name] = text
    # the gifts' site: in OneShotAddOrRemovePouchContent's execute, where its four paths join with the name in its buffer
    s = table.get("rewards.gift")
    check(s is not None and s.function == "f_828d4a70" and s.at == "before" and s.offset == 0x254,
          "rewards.gift: at f_828d4a70 +0x254 (the join, the name copied into the action's buffer)")
    check(s.shape == "data" and s.thread == "worker" and s.rule == "reward_rules_gift" and s.value == "rewards.gift"
          and list(s.args) == ["x29:ptr:frame", "x19:ptr:node"], "rewards.gift: the table template over its frame and node")
    check(values.get("rewards.gift") == ("rewards_gift", "table", "hos_rewards_gift_table"),
          "host/game/sites.def has no HOS_TABLE line for rewards.gift")
    text = hooks.line(s, values)
    check(text.index("if (__atomic_load_n(&hos_rewards_gift_table, __ATOMIC_RELAXED))")
          < text.index("hos_rewards_gift(c, _t, c->x[29], c->x[19]);"), "rewards.gift: the rule's C is not load, then apply")
    lines["rewards.gift"] = text
    rewards = (ROOT / "host/game/rewards.c").read_text(encoding="utf-8")
    check("void hos_rewards_drop(Ctx *c, const void *table, uint64_t drop, uint64_t info) {" in rewards and
          "const void *volatile hos_rewards_drop_table;" in rewards, "host/game/rewards.c: the sites' function and table")
    check('hos_table_publish("rewards.drop"' in block(rewards, "int game_rewards_set("), "the rewards are published by name")
    mod = (ROOT / "host/modapi/rules.c").read_text(encoding="utf-8")
    add = block(mod, "lsapi_status lsapi_impl_rules_rewards_add(")
    check("modrt_claim_take(ctx->mod, REWARD_CLAIM" in add and "return LSAPI_E_CLAIM;" in add,
          "a mod's first reward takes the claim items.rewards, or is refused with ClaimError")
    check('#define REWARD_CLAIM "items.rewards"' in mod, "the claim is items.rewards")
    check("modrt_claim_release(m, REWARD_CLAIM)" in block(mod, "static int reward_remove(ModRt *m, lsapi_handle rule) {"),
          "the last reward removed gives the claim back")
    check("rewards_frame();" in block(mod, "void modrt_rules_frame(void) {"),
          "the rewards go to the game at the rules' point, after the frame's writes")
    check("rewards_mod_gone(m);" in block(mod, "void modrt_rules_mod_gone(ModRt *m) {"),
          "a mod's rewards go with it")
    return lines


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    lines = source_checks()
    with tempfile.TemporaryDirectory(prefix="game-rewards-") as tmp:
        tmp = Path(tmp)
        (tmp / "game").mkdir()
        (tmp / "hos.h").write_text(test_game_rules.HOS_H, encoding="utf-8")
        (tmp / "game" / "sites.h").write_text(test_game_rules.SITES_H, encoding="utf-8")
        for name in ("flags.c", "flags.h", "game.h", "rewards.c", "rewards.h", "state.h"):
            (tmp / "game" / name).write_text((ROOT / "host" / "game" / name).read_text(encoding="utf-8"), encoding="utf-8")
        (tmp / "hooks_lines.h").write_text("static void hook_drop(Ctx *c) {\n%s\n}\nstatic void hook_drop_other(Ctx *c) {\n"
                                           "%s\n}\nstatic void hook_gift(Ctx *c) {\n%s\n}\n"
                                           % (lines["rewards.drop"], lines["rewards.dropOther"], lines["rewards.gift"]),
                                           encoding="utf-8")
        exe = tmp / ("game_rewards_test.exe" if os.name == "nt" else "game_rewards_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(tmp),
                        str(ROOT / "tests" / "game_rewards_test.c"), str(tmp / "game" / "flags.c"),
                        str(tmp / "game" / "rewards.c"), "-o", str(exe), "-lm"], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        check(r.returncode == 0, "game_rewards_test: %s%s" % (r.stdout, r.stderr))
    print("PASS: the rewards' sites, their table and what they write")


if __name__ == "__main__":
    main()
