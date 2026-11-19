"""Co-op's down but not out, the room's side, game-free (host/coop_downed_room.c, compiled as it is, with the engine host/coop_downed.c and the rule
table host/coop_state.c).

tests/coop_downed_room_test.c runs the signed rules (what absent means, each number on its own, 56 the only switch), what a member's message may
do and may not (be another member, be us, be bytes a receiver would not take, revive someone else), what one frame of the game becomes (the life to
write, the messages and who gets them, the pad, the revive we hold, the camera and the moves of a spectator, who stands for the guard) and two
games run against each other through their own messages: a hit and a revive, a bleed-out into watching, a fight that ends, a move and a respawn.
--mutations compiles deliberately broken copies of the room's files, each breaking one rule, and every one must make the fixture fail.

    python -I -B tests/test_coop_downed_room.py [--cc gcc|clang] [--mutations | --mutation NAME | --anchors]
"""
import argparse
import concurrent.futures
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc", "--mutations"]

ROOT = Path(__file__).resolve().parents[1]

MUTATIONS = {}


def mutation(name, *edits):
    """Each edit: (file under host/, text, replacement). Each text occurs once in its file. A mutated production file must make the
    compiled fixture fail."""
    assert name not in MUTATIONS, name
    MUTATIONS[name] = list(edits)


R, RH, C = "coop_downed_room.c", "coop_downed_room.h", "coop_downed.c"

# ---- the signed rules
mutation("rule-mode-ignored", (R, "coop_downed_rules(rule_value(rules, COOP_DOWNED_RULE_MODE), ", "coop_downed_rules(COOP_DOWNED_ABSENT, "))
mutation("rule-mode-always-on", (R, "coop_downed_rules(rule_value(rules, COOP_DOWNED_RULE_MODE), ", "coop_downed_rules(1, "))
mutation("rule-bleed-ignored", (R, "rule_value(rules, COOP_DOWNED_RULE_BLEED)", "COOP_DOWNED_ABSENT"))
mutation("rule-hold-ignored", (R, "rule_value(rules, COOP_DOWNED_RULE_HOLD)", "COOP_DOWNED_ABSENT"))
mutation("rule-hearts-ignored", (R, "rule_value(rules, COOP_DOWNED_RULE_HEARTS)", "COOP_DOWNED_ABSENT"))
mutation("rule-spectate-ignored", (R, "rule_value(rules, COOP_DOWNED_RULE_SPECTATE)", "COOP_DOWNED_ABSENT"))
mutation("rule-bleed-reads-hold", (R, "rule_value(rules, COOP_DOWNED_RULE_BLEED)", "rule_value(rules, COOP_DOWNED_RULE_HOLD)"))
mutation("rule-hold-reads-hearts", (R, "rule_value(rules, COOP_DOWNED_RULE_HOLD)", "rule_value(rules, COOP_DOWNED_RULE_HEARTS)"))
mutation("rule-hearts-reads-bleed", (R, "rule_value(rules, COOP_DOWNED_RULE_HEARTS)", "rule_value(rules, COOP_DOWNED_RULE_BLEED)"))
mutation("rule-spectate-reads-mode", (R, "rule_value(rules, COOP_DOWNED_RULE_SPECTATE)", "rule_value(rules, COOP_DOWNED_RULE_MODE)"))
mutation("rule-presence-ignored", (R, "return coop_feature_present(rules, id, &v) ? v : COOP_DOWNED_ABSENT;",
                                   "return rules ? coop_feature_rule(rules, id) : COOP_DOWNED_ABSENT;"))
mutation("rule-id-mode", (RH, "COOP_DOWNED_RULE_MODE = COOP_RULE_DOWNED,", "COOP_DOWNED_RULE_MODE = COOP_RULE_DOWNED_BLEED,"))
mutation("rule-id-bleed", (RH, "COOP_DOWNED_RULE_BLEED = COOP_RULE_DOWNED_BLEED,", "COOP_DOWNED_RULE_BLEED = COOP_RULE_DOWNED_HOLD,"))
mutation("rule-id-hold", (RH, "COOP_DOWNED_RULE_HOLD = COOP_RULE_DOWNED_HOLD,", "COOP_DOWNED_RULE_HOLD = COOP_RULE_DOWNED_HEARTS,"))
mutation("rule-id-spectate", (RH, "COOP_DOWNED_RULE_SPECTATE = COOP_RULE_DOWNED_SPECTATE,", "COOP_DOWNED_RULE_SPECTATE = COOP_RULE_DOWNED,"))
mutation("rule-id-hearts", (RH, "COOP_DOWNED_RULE_HEARTS = COOP_RULE_DOWNED_HEARTS", "COOP_DOWNED_RULE_HEARTS = COOP_RULE_DOWNED_SPECTATE"))

# ---- what a member's message may do
mutation("receive-status-sender-unset", (R, "m.status.player_number = from;", ""))
mutation("receive-status-time-zero", (R, "coop_downed_roster_set(&r->roster, &m.status, now_us);", "coop_downed_roster_set(&r->roster, &m.status, 0);"))
mutation("receive-threat-sender-unset", (R, "m.threat.player_number = from;", ""))
mutation("receive-threat-time-zero", (R, "coop_downed_roster_threat_set(&r->roster, &m.threat, now_us);", "coop_downed_roster_threat_set(&r->roster, &m.threat, 0);"))
mutation("receive-revive-sender-unset", (R, "m.revive.player_number = from;", ""))
mutation("receive-revive-for-another-taken", (R, " && m.revive.target == r->self", ""))
mutation("receive-revive-holding-ignored", (R, "coop_downed_hold(&r->machine, from, m.revive.holding, now_us)", "coop_downed_hold(&r->machine, from, 1, now_us)"))
mutation("receive-revive-wrong-member", (R, "coop_downed_hold(&r->machine, from, m.revive.holding, now_us)", "coop_downed_hold(&r->machine, m.revive.target, m.revive.holding, now_us)"))
mutation("receive-revive-time-zero", (R, "coop_downed_hold(&r->machine, from, m.revive.holding, now_us)", "coop_downed_hold(&r->machine, from, m.revive.holding, 0)"))
mutation("left-forgets-nothing", (R, "{ coop_downed_roster_left(&r->roster, member); }", "{ (void)r, (void)member; }"))
mutation("left-forgets-the-next", (R, "coop_downed_roster_left(&r->roster, member);", "coop_downed_roster_left(&r->roster, (uint8_t)(member + 1));"))
mutation("joined-says-nothing", (R, "{ coop_downed_tell_again(&r->machine); }", "{ (void)r; }"))
mutation("reset-keeps-everything", (R, "void coop_downed_room_reset(CoopDownedRoom *r) { memset(r, 0, sizeof *r); }", "void coop_downed_room_reset(CoopDownedRoom *r) { (void)r; }"))
# the view of a member
mutation("view-state-lost", (R, "out->state = (uint8_t)coop_downed_roster_state_of(&r->roster, number);", "out->state = 0;"))
mutation("view-threat-lost", (R, "out->enemy_near = coop_downed_roster_enemy_near(&r->roster, number, now_us);", "out->enemy_near = 0;"))
mutation("view-threat-time-lost", (R, "out->enemy_near = coop_downed_roster_enemy_near(&r->roster, number, now_us);", "out->enemy_near = coop_downed_roster_enemy_near(&r->roster, number, 0);"))
mutation("view-left-lost", (R, "out->left_us = coop_downed_roster_left_us(&e, now_us);", "out->left_us = 0;"))
mutation("view-left-time-lost", (R, "out->left_us = coop_downed_roster_left_us(&e, now_us);", "out->left_us = coop_downed_roster_left_us(&e, 0);"))
mutation("view-reviver-lost", (R, "out->reviver = e.status.reviver,", "out->reviver = 0,"))
mutation("view-progress-lost", (R, "out->progress = e.status.progress;", "out->progress = 0;"))
mutation("view-always-says-so", (R, "return out->state != COOP_DOWNED_STATE_UP;", "return 1;"))
mutation("view-never-says-so", (R, "return out->state != COOP_DOWNED_STATE_UP;", "return 0;"))

# ---- one frame
mutation("frame-self-unset", (R, "    r->self = in->self;\n", ""))
mutation("frame-roster-self-unset", (R, "    r->roster.self = in->self;\n", ""))
mutation("guard-always-live", (R, "coop_downed_life_guard_set_live(&r->guard, in->guard_live);", "coop_downed_life_guard_set_live(&r->guard, 1);"))
mutation("guard-never-live", (R, "coop_downed_life_guard_set_live(&r->guard, in->guard_live);", "coop_downed_life_guard_set_live(&r->guard, 0);"))
mutation("machine-guard-off", (R, "fin.guard_live = coop_downed_life_guard_live(&r->guard);", "fin.guard_live = 0;"))
mutation("lethal-not-taken", (R, "fin.lethal = coop_downed_life_guard_take_lethal(&r->guard);", "fin.lethal = 0;"))
mutation("guard-not-set", (R, "    coop_downed_life_guard_set(&r->guard, out->frame.guard);\n", ""))
mutation("write-life-dropped", (R, "    if (out->frame.has_write_life) out->has_write_life = 1, out->write_life = out->frame.write_life;\n", ""))
mutation("write-life-wrong", (R, "out->write_life = out->frame.write_life;", "out->write_life = in->life;"))
mutation("input-time-lost", (R, "fin.now_us = in->now_us,", "fin.now_us = 1,"))
mutation("input-rules-lost", (R, " fin.rules = in->rules,", ""))
mutation("input-self-lost", (R, "fin.self = in->self,", "fin.self = 0,"))
mutation("input-connected-always", (R, "fin.connected = in->connected;", "fin.connected = 1;"))
mutation("input-has-life-always", (R, "fin.has_life = in->has_life,", "fin.has_life = 1,"))
mutation("input-life-lost", (R, "fin.life = in->life,", "fin.life = 12,"))
mutation("input-max-life-unknown", (R, "fin.has_max_life = in->has_max_life,", "fin.has_max_life = 0,"))
mutation("input-max-life-lost", (R, "fin.max_life = in->max_life;", "fin.max_life = 0;"))
mutation("input-scene-lost", (R, "    memcpy(fin.scene, in->scene, sizeof fin.scene);\n", ""))
mutation("input-position-lost", (R, "    memcpy(fin.position, in->position, sizeof fin.position);\n", ""))
mutation("input-team-lost", (R, "fin.team_n = team_n,", "fin.team_n = 0,"))
mutation("input-button-lost", (R, "fin.button = in->button;", "fin.button = 0;"))
# the others
mutation("team-number-lost", (R, "        t->number = m->number;\n", ""))
mutation("team-state-lost", (R, "t->state = (uint8_t)coop_downed_roster_state_of(&r->roster, m->number);", "t->state = COOP_DOWNED_STATE_UP;"))
mutation("team-in-game-always", (R, "t->in_game = m->in_game,", "t->in_game = 1,"))
mutation("team-loading-lost", (R, "t->loading = m->loading,", "t->loading = 0,"))
mutation("team-loading-time-lost", (R, "t->loading_us = m->loading_us;", "t->loading_us = 0;"))
mutation("team-scene-lost", (R, "        memcpy(t->scene, m->scene, sizeof t->scene);\n", ""))
mutation("team-position-flag-always", (R, "t->has_position = m->has_position;", "t->has_position = 1;"))
mutation("team-position-lost", (R, "        memcpy(t->position, m->position, sizeof t->position);\n", ""))
mutation("team-threat-lost", (R, "t->enemy_near = coop_downed_roster_enemy_near(&r->roster, m->number, in->now_us);", "t->enemy_near = 0;"))
mutation("team-unbounded", (R, " && team_n < COOP_DOWNED_MAX_PLAYERS; i++) {\n        const CoopDownedMember *m = &in->members[i];\n        CoopDownedTeammate", " ; i++) {\n        const CoopDownedMember *m = &in->members[i];\n        CoopDownedTeammate"))
mutation("team-null-members", (R, "for (size_t i = 0; in->members && i < in->members_n && team_n", "for (size_t i = 0; i < in->members_n && team_n"))
mutation("fallen-unbounded", (R, " && fallen_n < COOP_DOWNED_MAX_PLAYERS; i++) {", "; i++) {"))
mutation("fallen-null-members", (R, "for (size_t i = 0; in->members && i < in->members_n && fallen_n", "for (size_t i = 0; i < in->members_n && fallen_n"))
# what is said
mutation("status-not-sent", (R, "    if (out->frame.has_send) push(out, 0, bytes, coop_downed_pack_status(bytes, sizeof bytes, &out->frame.send));\n", ""))
mutation("status-to-one", (R, "push(out, 0, bytes, coop_downed_pack_status", "push(out, 2, bytes, coop_downed_pack_status"))
mutation("revive-not-sent", (R, "    if (ro.has_send) push(out, ro.send.target, bytes, coop_downed_pack_revive(bytes, sizeof bytes, &ro.send));\n", ""))
mutation("revive-to-all", (R, "push(out, ro.send.target, bytes,", "push(out, 0, bytes,"))
mutation("revive-target-lost", (R, "out->revive_target = ro.target, out->revive_holding = ro.holding;", "out->revive_target = 0, out->revive_holding = ro.holding;"))
mutation("revive-holding-lost", (R, "out->revive_target = ro.target, out->revive_holding = ro.holding;", "out->revive_target = ro.target, out->revive_holding = 0;"))
mutation("threat-not-sent", (R, "    if (to.has_send) push(out, 0, bytes, coop_downed_pack_threat(bytes, sizeof bytes, &to.send));\n", ""))
mutation("threat-to-one", (R, "push(out, 0, bytes, coop_downed_pack_threat", "push(out, 2, bytes, coop_downed_pack_threat"))
mutation("threat-unseen", (R, "in->has_life, in->enemy_near, &to);", "in->has_life, 0, &to);"))
mutation("threat-without-a-room", (R, "in->connected && in->rules.on && up && in->has_life, in->enemy_near", "in->rules.on && up && in->has_life, in->enemy_near"))
mutation("threat-without-the-rule", (R, "in->connected && in->rules.on && up && in->has_life, in->enemy_near", "in->connected && up && in->has_life, in->enemy_near"))
mutation("threat-while-down", (R, "in->connected && in->rules.on && up && in->has_life, in->enemy_near", "in->connected && in->rules.on && in->has_life, in->enemy_near"))
mutation("threat-without-a-link", (R, "in->connected && in->rules.on && up && in->has_life, in->enemy_near", "in->connected && in->rules.on && up, in->enemy_near"))
# who may be helped, and when we help
mutation("fallen-without-a-place-counted", (R, "if (!m->has_position || !coop_downed_roster_downed(", "if (!coop_downed_roster_downed("))
mutation("fallen-the-standing", (R, "if (!m->has_position || !coop_downed_roster_downed(", "if (!m->has_position || coop_downed_roster_downed("))
mutation("fallen-number-lost", (R, "        f->number = m->number;\n", ""))
mutation("fallen-scene-lost", (R, "        memcpy(f->scene, m->scene, sizeof f->scene);\n", ""))
mutation("fallen-position-lost", (R, "        memcpy(f->position, m->position, sizeof f->position);\n", ""))
mutation("reviver-without-a-room", (R, "in->connected && in->rules.on && up && in->has_life && in->able,", "in->rules.on && up && in->has_life && in->able,"))
mutation("reviver-without-the-rule", (R, "in->connected && in->rules.on && up && in->has_life && in->able,", "in->connected && up && in->has_life && in->able,"))
mutation("reviver-while-down", (R, "in->connected && in->rules.on && up && in->has_life && in->able,", "in->connected && in->rules.on && in->has_life && in->able,"))
mutation("reviver-without-a-link", (R, "in->connected && in->rules.on && up && in->has_life && in->able,", "in->connected && in->rules.on && up && in->able,"))
mutation("reviver-in-an-event", (R, "in->connected && in->rules.on && up && in->has_life && in->able,", "in->connected && in->rules.on && up && in->has_life,"))
mutation("reviver-button-lost", (R, "in->button, in->position,", "0, in->position,"))
mutation("reviver-place-lost", (R, "in->button, in->position,", "in->button, (const float[3]){0},"))
mutation("reviver-scene-lost", (R, "in->scene, in->self, fallen, fallen_n, &ro);", "\"\", in->self, fallen, fallen_n, &ro);"))
mutation("reviver-count-lost", (R, "in->scene, in->self, fallen, fallen_n, &ro);", "in->scene, in->self, fallen, 0, &ro);"))
# the pad
mutation("pad-down-is-game", (R, "? COOP_DOWNED_PADMODE_DOWNED", "? COOP_DOWNED_PADMODE_GAME"))
mutation("pad-watching-is-game", (R, "? COOP_DOWNED_PADMODE_SPECTATOR", "? COOP_DOWNED_PADMODE_GAME"))
mutation("pad-reviving-is-game", (R, "? COOP_DOWNED_PADMODE_REVIVER", "? COOP_DOWNED_PADMODE_GAME"))
mutation("pad-always-reviving", (R, ": COOP_DOWNED_PADMODE_GAME;", ": COOP_DOWNED_PADMODE_REVIVER;"))
mutation("pad-reviving-always", (R, "coop_downed_reviver_takes_button(&r->reviver)", "1"))
mutation("pad-never-reviving", (R, "coop_downed_reviver_takes_button(&r->reviver)", "0"))
mutation("pad-game-filtered", (R, "case COOP_DOWNED_PADMODE_GAME:\n    default: return *in;", "case COOP_DOWNED_PADMODE_GAME: return coop_downed_downed_pad(in);\n    default: return *in;"))
mutation("pad-down-filter-lost", (R, "case COOP_DOWNED_PADMODE_DOWNED: return coop_downed_downed_pad(in);", "case COOP_DOWNED_PADMODE_DOWNED: return *in;"))
mutation("pad-reviver-filter-lost", (R, "case COOP_DOWNED_PADMODE_REVIVER: return coop_downed_reviver_pad(in);", "case COOP_DOWNED_PADMODE_REVIVER: return *in;"))
mutation("pad-watch-filter-lost", (R, "case COOP_DOWNED_PADMODE_SPECTATOR: return coop_downed_spectator_pad(in);", "case COOP_DOWNED_PADMODE_SPECTATOR: return *in;"))
mutation("pad-reviver-is-downed", (R, "case COOP_DOWNED_PADMODE_REVIVER: return coop_downed_reviver_pad(in);", "case COOP_DOWNED_PADMODE_REVIVER: return coop_downed_downed_pad(in);"))
mutation("pad-watch-is-downed", (R, "case COOP_DOWNED_PADMODE_SPECTATOR: return coop_downed_spectator_pad(in);", "case COOP_DOWNED_PADMODE_SPECTATOR: return coop_downed_downed_pad(in);"))
# the game's hooks of the engine
mutation("hook-beside-number-lost", (R, "    h->out->move_beside = number;\n", ""))
mutation("hook-beside-always-takes", (R, "return h->in->move_beside_takes;", "return 1;"))
mutation("hook-entrance-lost", (R, "    h->out->move_entrance = 1;\n", ""))
mutation("hook-entrance-always-takes", (R, "return h->in->move_entrance_takes;", "return 1;"))
mutation("hook-moved-unanswered", (R, "return ((Hooks *)u)->in->moved; }", "return COOP_DOWNED_MOVED_NONE; }"))
mutation("hook-enemy-unseen", (R, "return ((Hooks *)u)->in->enemy_near; }", "return 0; }"))
mutation("hook-camera-who-lost", (R, "o->camera_watching = watching,", "o->camera_watching = 0,"))
mutation("hook-camera-here-lost", (R, "o->camera_here = here;", "o->camera_here = 0;"))
mutation("hook-camera-offset-lost", (R, "    if (offset) memcpy(o->camera_offset, offset, sizeof o->camera_offset);\n", ""))
mutation("hook-camera-uncounted", (R, "o->camera_calls++,", "o->camera_calls = 0,"))


def build(cc, root, temp, edits, sanitize, name):
    folder = temp / name
    folder.mkdir()
    host = root / "host"
    for f in (R, RH, C, "coop_downed.h"):
        shutil.copy(host / f, folder / f)
    for file, old, new in edits:
        text = (folder / file).read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: %s (%d): %s" % (name, text.count(old), old[:70]))
        (folder / file).write_text(text.replace(old, new, 1), encoding="utf-8")
    exe = folder / "coop_downed_room_test.exe"
    # (a broken copy may leave a variable or a parameter unused: only the code under test is held to -Werror)
    command = [cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-D_GNU_SOURCE", "-O1", "-g", "-Wall", "-Wextra"] + ([] if edits else ["-Werror"]) + sanitize + [
        "-I" + str(folder), "-I" + str(host), "-I" + str(root), str(root / "tests" / "coop_downed_room_test.c"), str(folder / R), str(folder / C),
        str(host / "coop_state.c"), str(host / "coop_proto.c"), str(root / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
    r = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if r.returncode:
        return None, r.stdout + r.stderr
    return exe, ""


def no_cores():
    # a broken copy may end in a signal: no core dump (one desktop notification each); the soft limit only
    import resource
    resource.setrlimit(resource.RLIMIT_CORE, (0, resource.getrlimit(resource.RLIMIT_CORE)[1]))


NO_CORES = no_cores if os.name != "nt" else None


def run_plain(cc, root, temp):
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
    for i, extra in enumerate(tries):
        exe, why = build(cc, root, temp, [], extra, "plain%d" % i)
        if exe:
            print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
            break
        if i + 1 == len(tries):
            print(why)
            print("FAIL: the fixture does not compile")
            return 1, []
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=900, preexec_fn=NO_CORES)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: tests/coop_downed_room_test.c exited %d" % r.returncode)
        return 1, extra
    return 0, extra


def run_mutation(cc, root, temp, name, sanitize):
    exe, why = build(cc, root, temp, MUTATIONS[name], sanitize, "m-" + name)
    if not exe:
        return name, False, "the mutated copy does not compile: " + why[:400]
    try:
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600, preexec_fn=NO_CORES)
    except subprocess.TimeoutExpired:
        return name, True, "the broken copy does not finish"
    return name, r.returncode != 0, (r.stderr.strip().splitlines() or ["no output"])[0]


def check_anchors(root):
    """Every text of every mutation occurs once in its file, with no compiler: a typo is found in a second."""
    bad = 0
    for name, edits in sorted(MUTATIONS.items()):
        for file, old, _ in edits:
            n = (root / "host" / file).read_text(encoding="utf-8").count(old)
            if n != 1:
                print("ANCHOR %s: %s occurs %d times: %s" % (name, file, n, old[:80]))
                bad += 1
    print("%d mutations, %d anchor problems" % (len(MUTATIONS), bad))
    return 1 if bad else 0


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="one deliberately broken copy; the fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every deliberately broken copy; each must make the fixture fail")
    p.add_argument("--anchors", action="store_true", help="only check that each mutation's text occurs once")
    a = p.parse_args()
    root = a.source_root.resolve()
    if a.anchors:
        return check_anchors(root)
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-downed-room-") as temp:
        temp = Path(temp)
        if a.mutation:
            name, caught, line = run_mutation(a.cc, root, temp, a.mutation, [])
            print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
            return 0 if caught else 1
        failed, sanitize = run_plain(a.cc, root, temp)
        if failed:
            return 1
        if a.mutations:
            if check_anchors(root):
                return 1
            with concurrent.futures.ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 2)) as pool:
                results = list(pool.map(lambda n: run_mutation(a.cc, root, temp, n, sanitize), sorted(MUTATIONS)))
            survived = [n for n, caught, _ in results if not caught]
            for n, caught, line in results:
                print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", n, line))
            if survived:
                print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
                return 1
            print("PASS: all %d compiled mutations caught (%d of %d)" % (len(results), len(results), len(results)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
