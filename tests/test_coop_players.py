"""Co-op's other players, without the game (host/coop_players.c, host/oot_coop_players.c).

Part 1, host/coop_players.c compiled as it is: a position message (POS) is taken only from a member the room's roster
lists (not this player's own id), when it parses (version, printable names, finite numbers), names a place a map can
have and is newer than the last one taken from that member in that session; a member is shown only while the player
accepted it, it was recently heard or an existing body is still within its ten-second grace, its Link stands in a map and that map is this game's; between two positions the
place shown lies between them, never between a place and a message without one; a member that left, or another
session under its id, starts from nothing; this game's own position goes out at most 15 times a second and only with
others in the room. The low rate: a game that shows nobody (COOP_POS_SLOW), or whose Link stands in no map, sends one
message in 2 s and at once at a change of map or flags; a member whose game shows nobody is never shown, and starts its
places anew when it switches showing on; each member's last message is kept for the Co-op tab (coop_players_last).

Part 2, host/oot_coop_players.c from its first constant to its end, on a fake guest memory (tests/
oot_coop_players_test.c): switched off, it registers all the same, says this game's map and that a save is played
(no place) every 2 s and at once at a map change, keeps a member's message for the tab's reader and makes nothing;
until co-op is on and a save is played Link's update reads nothing; the present's tick says the title screen (no map)
and a real load (the last map) at once. Missing own poses send nothing: the peer's shared last-pose grace expires them.
The adapter is off on another build or without a game routine; tests cover the create request's manager and name,
the placement and the stack words; the actor taken once made, placed every frame, deleted when the member changes map,
falls silent past the grace or leaves, and when this game stops being played for a real reason; held updates
never create or move bodies, but still retire revoked ones. A request never made is cancelled; an actor the game
removed itself is not deleted again; counts, preserved guest registers after every call, and the test's made-up
member fed from a file.

The production body adapter and codec are executed below, not judged by source-text assertions. Hook placement
and generated resources still need the current-head production build and the separate two-game proof.

Part 3, the dense pose trace (HOS_COOP_POSE_TRACE; host/coop_pose_trace.c, tests/test_coop_pose_trace.py for the file itself): with
the switch unset the adapter arms nothing, makes no file, queues nothing and calls nothing of the trace however much it
plays; set, with co-op off or no save played it still makes no file and reads no guest memory; at a path it cannot write it says so
once and the bodies go on; in play every update of Link is a LOCAL record, every pose sent a SENT, every message received
(refused ones too, with their counter) an RX, and every body placed a DRAWN record that is exactly the place the game
was given, with where the actor stood before (the previous placement) and the poses the place was worked out from; a held
body (silence past the fresh time) is written as held, and a member in another map is not written at all.

Part 4, a game that plays an event (a cutscene, a conversation: COOP_POS_EVENT): its POS carries the place and the animation of the last
sample before the event, held, at COOP_PLAYERS_EVENT_MS and at once when the flag changes (the ordinary message at the event's end goes at once, EVENT
clear); the place is held only when it was sampled at most COOP_PLAYERS_EVENT_START_MS before the event's first update, in the same map, in play (no load
between), and when there is an event manager to say so; the flag goes out only where the place does (consent: place_hidden strips it with SLOW, in every
permission). A receiver holds such a member's body where it was told, the animation frame set again every update and the same, not carried on and not
moved between identical poses, its held poses not raising the delay, and a pose that is not held resumes the follow without overshoot. The overlay
snapshot marks a shown body with HOS_COOP_MARK_EVENT after COOP_PLAYERS_EVENT_LABEL_MS of held poses on this clock, never for a body that is not shown.

    python -I -B tests/test_coop_players.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
MUTATIONS = {
    "relay-lost-reason": ('!permitted && __atomic_load_n(&P.relay_lost, __ATOMIC_ACQUIRE) ?', '0 ?'),
    "relay-lost-view": ('__atomic_store_n(&P.relay_lost, v->state == COOP_RECONNECTING, __ATOMIC_RELEASE);', '(void)0;'),
    "die-writes": ('recomp_store32(c, value + 8, 0);', '(void)value;'),
    "die-once": ('P.die_at = 0, test_die(c, actor);', 'test_die(c, actor);'),
    "die-at": ('++P.die_updates >= P.die_at', '++P.die_updates > P.die_at'),
    "die-unreadable": ('if (!value || !rd_ok(value + 8, 4)) {', 'if (0) {'),
    "age-permission": ("return (hos_oot_coop_presence() & bit) != 0;", "return bit != 0;"),
    "adult-model": ('const char *name = P.actor_name[(at->flags & COOP_POS_ADULT) != 0];', 'const char *name = P.actor_name[0];'),
    "animation-default": ('const int animate = !animation || !env_value_off(animation);', 'const int animate = animation && !env_value_off(animation);'),
    "lasting-draw-state": ('if (hand == 1)', 'if (hand == 2)'),
    "unknown-hand-state": ('if (hand != 1 && hand != 2) break;', 'if (0) break;'),
    "unknown-equipment": ('if (!id) {', 'if (!id && 0) {'),
    "stale-body": ('if (!actor_alive(c, p)) {', 'if (0) {'),
    "trace-forgets-was": ('memcpy(d.was, was, sizeof d.was);', 'memcpy(d.was, at->pos, sizeof d.was); (void)was;'),
    "trace-refused-unseen": ('if (__atomic_load_n(&P.pose.armed, __ATOMIC_RELAXED)) rx_note(from, taken, bytes, n, now);',
                             'if (taken && __atomic_load_n(&P.pose.armed, __ATOMIC_RELAXED)) rx_note(from, taken, bytes, n, now);'),
    "trace-file-at-start": ('    if (P.pose.armed)\n        hos_log("coop: players: pose trace is on',
                            '    if (P.pose.armed && coop_pose_trace_begin(&P.pose, 0))\n        hos_log("coop: players: pose trace is on'),
    "equipment-permission": ('const int permitted = (hos_oot_coop_presence() & COOP_PRESENCE_EQUIPMENT) != 0;', 'const int permitted = 1;'),
    "outfit-kinds": ("static const unsigned outfit_kind[3] = {8, 9, 7};", "static const unsigned outfit_kind[3] = {7, 9, 8};"),
    "outfit-age": ("    const int adult = (at->flags & COOP_POS_ADULT) != 0;\n    const uint8_t wire[3]", "    const int adult = 1;\n    const uint8_t wire[3]"),
    "outfit-permission": ("outfit_play(c, p, eu, at, permitted, now);", "outfit_play(c, p, eu, at, 1, now);"),
    "outfit-own-pieces-only": ("static int outfit_ours(unsigned part, const char *name) {",
                               "static int outfit_ours(unsigned part, const char *name) { (void)part; return name[0] != 0; }\nstatic int outfit_ours_unused(unsigned part, const char *name) {"),
    "outfit-removal-link": ("const Call remove = {.x = {eu, link, 0}};", "const Call remove = {.x = {eu, link + 1, 0}};"),
    "outfit-backoff": ("now - p->outfit_at[part] < AGAIN_MS", "0"),
    "outfit-bound": ("if (again && p->outfit_asks[part] >= OUTFIT_ASKS) {", "if (0) {"),
    "outfit-new-body": ("memset(p->outfit, 0, sizeof p->outfit), memset(p->outfit_set, 0, sizeof p->outfit_set), memset(p->outfit_asks, 0, sizeof p->outfit_asks);", ""),
    "shown-why-grant": ('if (!same) return *why = "the body writer holds an older grant than the current one", 0;', 'if (!same) return 0;'),
    "shown-why-lock": ('if (!TryAcquireSRWLockExclusive(&P.lock)) return *why = "the players lock was busy", 0;', 'if (!TryAcquireSRWLockExclusive(&P.lock)) return 0;'),
    "shown-why-stale": ('        if (why) *why = coop_players_why(shown);', '        if (0) *why = coop_players_why(shown);'),
    "follow-draws-the-raw-place": ('    actor_place(c, p, drawn.pos, drawn.yaw);', '    actor_place(c, p, at->pos, at->yaw);'),
    "follow-switch-ignored": ('P.follow = !follow || !env_value_off(follow);', 'P.follow = 1; (void)follow;'),
    "follow-switch-inverted": ('P.follow = !follow || !env_value_off(follow);', 'P.follow = follow && !env_value_off(follow);'),
    # the event (a third item names a host file other than oot_coop_players.c)
    "event-bound": ("if (!P.event_hold) P.event_hold = P.sample_live && now - P.me_ms <= COOP_PLAYERS_EVENT_START_MS ? 1 : 2;", "if (!P.event_hold) P.event_hold = 1 + 0 * (int)now;"),
    "event-sample-live": ("P.sample_live = P.event_hold = 0;   /* (nothing is held across a stop", "P.event_hold = 0;   /* (nothing is held across a stop"),
    "event-map": ("if (P.event_hold == 1 && (!map_now(c, map, sizeof map)[0] || strcmp(map, P.last_me.area))) P.event_hold = 2;", "(void)map, (void)c;"),
    "event-unknown": ("return !events ? -1 : rd64(c, events + 104) != 0;", "return !events ? 1 : rd64(c, events + 104) != 0;"),
    "event-strip": ("    if (me->flags & COOP_POS_SLOW) me->flags &= (uint8_t)~COOP_POS_EVENT;\n", ""),
    "label-body": ("const int event = body && coop_players_event(", "const int event = coop_players_event("),
    "label-debounce": ("&& held >= COOP_PLAYERS_EVENT_LABEL_MS;", "&& 1;"),
    "label-names-only": ("if (!name && !arrows && !(body && (pose.flags & COOP_POS_EVENT))) continue;", "if (!name && !arrows) continue;"),
    "event-rate": ("(me->flags & COOP_POS_EVENT) ? COOP_PLAYERS_EVENT_MS :", "0 ? COOP_PLAYERS_EVENT_MS :", "coop_players.c"),
    "event-carried-on": ("|| ((before->flags | newest->flags) & COOP_POS_EVENT))", ")", "coop_players.c"),
    "event-delay": ("} else if (!((pos.flags | r->pose[r->head].flags) & COOP_POS_EVENT)) {", "} else {", "coop_players.c"),
    "event-run": ("if ((pos.flags & COOP_POS_EVENT) && !was_held) r->event_ms = now_ms;", "if (pos.flags & COOP_POS_EVENT) r->event_ms = now_ms + 0 * (uint64_t)was_held;", "coop_players.c"),
    # the follower told that the event runs (CoopPlaceInfo.held, from coop_players.c; the adapter passes it)
    "follow-told-no-event": ("coop_players_follow(&p->follow, &P.cadence, &drawn, &P.place[id], was, P.place[id].held, now, &followed);", "coop_players_follow(&p->follow, &P.cadence, &drawn, &P.place[id], was, 0, now, &followed);"),
    "held-not-along-the-sweep": ("info->at = COOP_PLACE_BETWEEN, info->held = (uint8_t)held_from(r, k + 1);", "info->at = COOP_PLACE_BETWEEN;", "coop_players.c"),
    "held-not-in-the-gap-after-the-event": ("(k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0);", "(k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0 && 0);", "coop_players.c"),
    "held-always": ("return (at->flags & COOP_POS_EVENT) != 0 || (k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0);", "return 1 + 0 * (at->flags | before->flags);", "coop_players.c"),
}

STEPS = """# seconds what
0 actor Test_Actor
0 at = 1 0 2 0
2 at = 1 0 2 0
4 at = 3 0 4 90
5 at Elsewhere 0 0 0 0
6 gone
12 abs Forest 30 6 40 90
13 abs Forest 30 6 40 90
14 abs Forest 30 6 44 90
15 gone
a line that is not a step
"""




def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production guard; the compiled fixture must fail")
    a = p.parse_args()
    host = a.source_root.resolve() / "host"
    players = (host / "oot_coop_players.c").read_text(encoding="utf-8")
    other = None   # (a mutation of another host file: its name and mutated text)
    if a.mutation:
        old, new, *file = MUTATIONS[a.mutation]
        text = (host / file[0]).read_text(encoding="utf-8") if file else players
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: " + a.mutation)
        if file:
            other = (file[0], text.replace(old, new, 1))
        else:
            players = text.replace(old, new, 1)
    marker = '#define PLAYERS_BUILD "'
    if players.count(marker) != 1:
        print("FAIL: %r is not once in host/oot_coop_players.c" % marker)
        return 1
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-players-") as temp:
        temp = Path(temp)
        body = temp / "oot_coop_players_body.c"
        body.write_text(players[players.index(marker):], encoding="utf-8")
        steps = temp / "steps.txt"
        steps.write_text(STEPS, encoding="utf-8")
        exe = temp / "oot_coop_players_test.exe"
        sources = {name: str(host / name) for name in ("coop_players.c", "coop_follow.c", "coop_pose_trace.c", "coop_proto.c", "coop_state.c")}
        if other:   # (a copy with the one mutation; the headers still come from host/)
            (temp / other[0]).write_text(other[1], encoding="utf-8")
            sources[other[0]] = str(temp / other[0])
        base = [a.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I" + str(host),
                '-DOOT_COOP_PLAYERS_BODY="%s"' % body.as_posix(), str(ROOT / "tests" / "oot_coop_players_test.c"),
                sources["coop_players.c"], sources["coop_follow.c"], sources["coop_pose_trace.c"], sources["coop_proto.c"], sources["coop_state.c"],
                str(ROOT / "third_party" / "monocypher" / "monocypher.c"),
                "-lm", "-o", str(exe)]
        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
        for i, extra in enumerate(tries):
            r = subprocess.run(base + extra, capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
                break
            if i + 1 == len(tries):
                print(r.stdout + r.stderr)
                print("FAIL: the fixture does not compile")
                return 1
        traces = temp / "traces"
        traces.mkdir()
        r = subprocess.run([str(exe), str(steps), str(traces)], capture_output=True, text=True, timeout=300)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/oot_coop_players_test.c exited %d" % r.returncode)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
