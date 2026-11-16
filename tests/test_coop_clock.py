"""Co-op's shared day and night, the game-free engine (host/coop_clock.c, compiled as it is, with a stand-in for the game's clock).

tests/coop_clock_test.c runs the rules of host/coop_clock.h one by one (the message, the rule that is off unless the maker signed
it with 1, the total a game keeps of its own clock, what it sends, who counts, when it sets its clock, adoption of a total and
never addition, the set that must be seen to take and is not tried again when it did not, the quiet times, replays and forged
totals) and then runs two and three games against each other over a delayed link with pauses, loads, songs and changes of map,
and 24 random worlds. --mutations compiles deliberately broken copies of the production files, each breaking one rule, and every
one must make the fixture fail.

    python -I -B tests/test_coop_clock.py [--cc gcc|clang] [--mutations | --mutation NAME]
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

# name: [(file under host/, text, replacement), ...]. Each text occurs once in its file. A mutated production file must make the
# compiled fixture fail.
MUTATIONS = {
    # the rule
    "rule-absent-is-on": [("coop_clock.c", "return rules && coop_feature_present(rules, COOP_CLOCK_RULE, &on) && on == 1;",
                           "return rules && (!coop_feature_present(rules, COOP_CLOCK_RULE, &on) || on == 1);")],
    # ("rule-any-value-is-on" (on != 0) is not here: with the registry's row for rule 57 (0..1) every value that can be present is 0 or 1, and a charter outside the
    # range is not present at all (coop_state.c features_valid), so that copy behaves exactly like the original: an equivalent mutant, which no test can fail)
    "rule-ignores-presence": [("coop_clock.c", "return rules && coop_feature_present(rules, COOP_CLOCK_RULE, &on) && on == 1;",
                               "return rules && coop_feature_rule(rules, COOP_CLOCK_RULE) != 0;")],
    # the wire
    "wire-any-version": [("coop_clock.c", "p[0] != COOP_CLOCK_VERSION || (p[1] & ~COOP_CLOCK_FLAGS)", "(p[1] & ~COOP_CLOCK_FLAGS)")],
    "wire-unknown-flags": [("coop_clock.c", " || (p[1] & ~COOP_CLOCK_FLAGS)) return 0;", ") return 0;")],
    "wire-loose-length": [("coop_clock.c", "n != COOP_CLOCK_HEAD + len ||", "n < COOP_CLOCK_HEAD + len ||")],
    "wire-text-unchecked": [("coop_clock.c", "if (p[COOP_CLOCK_HEAD + i] < 0x20 || p[COOP_CLOCK_HEAD + i] > 0x7e) return 0;", "(void)i;")],
    "wire-time-unchecked": [("coop_clock.c", "get32(p + 14) >= COOP_CLOCK_DAY_S || p[18] >= COOP_CLOCK_DAYS) return 0;", "0) return 0;")],
    "wire-day-unchecked": [("coop_clock.c", " || p[18] >= COOP_CLOCK_DAYS) return 0;", ") return 0;")],
    "wire-pack-overflows": [("coop_clock.c", "m->day >= COOP_CLOCK_DAYS ||\n        cap < COOP_CLOCK_HEAD + len)", "m->day >= COOP_CLOCK_DAYS ||\n        0)")],
    # this game's own clock
    "day-word-not-counted": [("coop_clock.c", "(int64_t)((day1 + COOP_CLOCK_DAYS - day0) % COOP_CLOCK_DAYS) * COOP_CLOCK_DAY_S", "(int64_t)0 * COOP_CLOCK_DAY_S")],
    "forward-goes-negative": [("coop_clock.c", "if (v < 0) v += (int64_t)COOP_CLOCK_DAYS * COOP_CLOCK_DAY_S;", "(void)v;")],
    "huge-step-added": [("coop_clock.c", "if (step > COOP_CLOCK_JUMP_MAX_S) {", "if (0) {")],
    "huge-step-not-counted": [("coop_clock.c", "c->st.local_refused++;   // not a clock that moves: never added", "// not counted")],
    "break-is-a-step": [("coop_clock.c", "c->playing = 0, c->have = 0, c->running_since = 0, c->pending = 0, c->jumped = 0;",
                         "c->playing = 0, c->running_since = 0, c->pending = 0, c->jumped = 0;")],
    "jump-not-sent-at-once": [("coop_clock.c", "if (step > COOP_CLOCK_THRESHOLD_S) c->jumped = 1, c->st.jumps++;", "if (step > COOP_CLOCK_THRESHOLD_S) c->st.jumps++;")],
    "jump-not-counted": [("coop_clock.c", "c->jumped = 1, c->st.jumps++;", "c->jumped = 1;")],
    "running-at-once": [("coop_clock.c", "now_ms - c->running_since >= COOP_CLOCK_RUNNING_MS &&", "now_ms >= c->running_since &&")],
    "standing-clock-runs": [("coop_clock.c", "now_ms - c->last_step_ms <= COOP_CLOCK_STAND_MS;", "1;")],
    # sending
    "standing-clock-says-running": [("coop_clock.c", "(coop_clock_running(c, now) ? COOP_CLOCK_RUNNING : 0)", "COOP_CLOCK_RUNNING")],
    "event-not-sent": [("coop_clock.c", "(c->event ? COOP_CLOCK_EVENT : 0)", "0")],
    "send-every-look": [("coop_clock.c", "if (c->sent_any && !changed && since < COOP_CLOCK_SEND_MS) return 0;", "(void)changed;")],
    "send-gap-ignored": [("coop_clock.c", "if (c->sent_any && since < COOP_CLOCK_SEND_GAP_MS) return 0;", "(void)since;")],
    "send-in-the-quiet-after-a-load": [("coop_clock.c", "!c->area[0] || now < c->quiet_until || now < c->quiet_set_until) return 0;\n    const uint8_t",
                                       "!c->area[0] || now < c->quiet_set_until) return 0;\n    const uint8_t")],
    "send-in-the-quiet-after-a-set": [("coop_clock.c", "!c->area[0] || now < c->quiet_until || now < c->quiet_set_until) return 0;\n    const uint8_t",
                                      "!c->area[0] || now < c->quiet_until) return 0;\n    const uint8_t")],
    "send-while-a-set-is-under-way": [("coop_clock.c", "if (!c->on || !c->playing || !c->have || c->pending || !c->area[0] || now < c->quiet_until",
                                       "if (!c->on || !c->playing || !c->have || !c->area[0] || now < c->quiet_until")],
    "counter-restarts-when-off": [("coop_clock.c", "c->seq = seq, c->on = on, c->self_id = self_id, c->maker_id = maker_id;", "c->on = on, c->self_id = self_id, c->maker_id = maker_id;")],
    "total-kept-when-off": [("coop_clock.c", "const uint32_t seq = c->seq;\n    const int self_id = c->self_id, maker_id = c->maker_id;\n    memset(c, 0, sizeof *c);\n    c->seq = seq, c->on = on, c->self_id = self_id, c->maker_id = maker_id;",
                             "const uint32_t seq = c->seq;\n    const int self_id = c->self_id, maker_id = c->maker_id;\n    const uint64_t kept = c->total;\n    memset(c, 0, sizeof *c);\n    c->seq = seq, c->total = kept, c->on = on, c->self_id = self_id, c->maker_id = maker_id;")],
    # receiving
    "off-layer-takes": [("coop_clock.c", "if (!c->on) return COOP_CLOCK_OFF;", "(void)0;")],
    "replay-taken": [("coop_clock.c", "if (!fresh) return c->st.replayed++, COOP_CLOCK_REPLAY;", "if (0) return c->st.replayed++, COOP_CLOCK_REPLAY;")],
    "replay-not-counted": [("coop_clock.c", "return c->st.replayed++, COOP_CLOCK_REPLAY;", "return COOP_CLOCK_REPLAY;")],
    "baseline-kept-across-sessions": [("coop_clock.c", "if (fresh == 2) p->any = 0;", "(void)fresh;")],
    "implausible-total-not-counted": [("coop_clock.c", "if (!plausible) return c->st.refused++, COOP_CLOCK_REFUSED;", "if (!plausible) return COOP_CLOCK_REFUSED;")],
    "implausible-total-leads": [("coop_clock.c", "(p->flags & COOP_CLOCK_RUNNING) && !(p->flags & COOP_CLOCK_EVENT) && p->advanced && p->plausible &&",
                                 "(p->flags & COOP_CLOCK_RUNNING) && !(p->flags & COOP_CLOCK_EVENT) && p->advanced &&")],
    "growth-unbounded": [("coop_clock.c", "if (growth > add_sat(carried(elapsed + COOP_CLOCK_SLACK_MS), COOP_CLOCK_JUMP_MAX_S) &&", "if (0 && growth > add_sat(carried(elapsed + COOP_CLOCK_SLACK_MS), COOP_CLOCK_JUMP_MAX_S) &&")],
    "catching-up-refused": [("coop_clock.c", "m.total > add_sat(known_max(c, from, now), COOP_CLOCK_THRESHOLD_S))", "1)")],
    "growth-bound-tight": [("coop_clock.c", "COOP_CLOCK_JUMP_MAX_S) &&\n                m.total >", "0) &&\n                m.total >")],
    # who counts
    "unaccepted-leads": [("coop_clock.c", "return p->any && (accepted >> id & 1) &&", "return p->any &&"),
                         ("coop_clock.c", "if (!(accepted >> id & 1)) c->peer[id].any = 0;", "(void)accepted;")],
    "other-map-leads": [("coop_clock.c", "c->area[0] && !strcmp(p->area, c->area);", "1;")],
    "map-prefix-is-same-map": [("coop_clock.c", "c->area[0] && !strcmp(p->area, c->area);", "c->area[0] && !strncmp(p->area, c->area, 1);")],
    "stale-leads": [("coop_clock.c", "now >= p->recv_ms && now - p->recv_ms <= COOP_CLOCK_FRESH_MS &&\n           (p->flags", "now >= p->recv_ms &&\n           (p->flags")],
    "standing-member-leads": [("coop_clock.c", "(p->flags & COOP_CLOCK_RUNNING) && !(p->flags & COOP_CLOCK_EVENT)", "!(p->flags & COOP_CLOCK_EVENT)")],
    "member-that-does-not-advance-leads": [("coop_clock.c", "!(p->flags & COOP_CLOCK_EVENT) && p->advanced && p->plausible", "!(p->flags & COOP_CLOCK_EVENT) && p->plausible")],
    "member-in-an-event-leads": [("coop_clock.c", "(p->flags & COOP_CLOCK_RUNNING) && !(p->flags & COOP_CLOCK_EVENT) &&", "(p->flags & COOP_CLOCK_RUNNING) &&")],
    # deciding
    "lower-total-moves-a-game": [("coop_clock.c", "    } else if (!id || total <= c->total || total - c->total <= COOP_CLOCK_THRESHOLD_S) {", "    } else if (!id || total - c->total <= COOP_CLOCK_THRESHOLD_S) {")],
    "any-lead-moves-a-game": [("coop_clock.c", "    } else if (!id || total <= c->total || total - c->total <= COOP_CLOCK_THRESHOLD_S) {", "    } else if (!id || total <= c->total) {")],
    "lead-needs-an-hour": [("coop_clock.h", "COOP_CLOCK_THRESHOLD_S = 600,", "COOP_CLOCK_THRESHOLD_S = 6000,")],
    "lead-needs-nothing": [("coop_clock.h", "COOP_CLOCK_THRESHOLD_S = 600,", "COOP_CLOCK_THRESHOLD_S = 0,")],
    "lowest-total-wins": [("coop_clock.c", "if (!top || t > top_total) top = id, top_total = t;", "if (!top || t < top_total) top = id, top_total = t;")],
    "highest-id-wins-a-tie": [("coop_clock.c", "if (!top || t > top_total) top = id, top_total = t;", "if (!top || t >= top_total) top = id, top_total = t;")],
    "message-age-not-carried-in-time": [("coop_clock.c", "(uint32_t)((p->sec + carried(now - p->recv_ms)) % COOP_CLOCK_DAY_S);", "(uint32_t)(p->sec % COOP_CLOCK_DAY_S);")],
    "message-age-not-carried-in-total": [("coop_clock.c", "const uint64_t t = add_sat(c->peer[id].total, carried(now - c->peer[id].recv_ms));", "const uint64_t t = c->peer[id].total;")],
    "standing-clock-leads": [("coop_clock.c", "c->pending || !c->area[0] || !coop_clock_running(c, now) ||", "c->pending || !c->area[0] ||")],
    "set-in-an-event": [("coop_clock.c", "if (!c->playing || !c->have || c->event || c->stopped ||", "if (!c->playing || !c->have || c->stopped ||")],
    "set-in-the-quiet-after-a-load": [("coop_clock.c", "now < c->quiet_until || now < c->quiet_set_until || (c->issued_once", "now < c->quiet_set_until || (c->issued_once")],
    "set-rate-unlimited": [("coop_clock.c", " || (c->issued_once && now - c->last_issue_ms < COOP_CLOCK_SET_EVERY_MS))", ")")],
    "same-sky-set-anyway": [("coop_clock.c", "if (forward <= COOP_CLOCK_THRESHOLD_S || forward >= COOP_CLOCK_DAY_S - COOP_CLOCK_THRESHOLD_S) {", "if (0) {")],
    "slightly-behind-spends-a-day": [("coop_clock.c", "if (forward <= COOP_CLOCK_THRESHOLD_S || forward >= COOP_CLOCK_DAY_S - COOP_CLOCK_THRESHOLD_S) {", "if (forward <= COOP_CLOCK_THRESHOLD_S) {")],
    "same-sky-total-not-adopted": [("coop_clock.c", "        if (total > c->total) c->total = total;\n        c->st.aligned++;", "        c->st.aligned++;")],
    # a set
    "addition-not-adoption": [("coop_clock.c", "const uint64_t adopted = add_sat(c->pending_total, carried(now - c->pending_ms));", "const uint64_t adopted = add_sat(c->total, c->pending_fwd);")],
    "adopted-total-not-carried": [("coop_clock.c", "const uint64_t adopted = add_sat(c->pending_total, carried(now - c->pending_ms));", "const uint64_t adopted = c->pending_total;")],
    "set-taken-without-looking": [("coop_clock.c", "if (moved >= flow + c->pending_fwd / 2) {", "if (1) {")],
    "set-taken-by-flow": [("coop_clock.c", "if (moved >= flow + c->pending_fwd / 2) {", "if (moved >= c->pending_fwd / 2) {")],
    "set-never-fails": [("coop_clock.c", "} else if (now - c->pending_ms > COOP_CLOCK_VERIFY_MS) {", "} else if (0) {")],
    "failed-set-not-counted": [("coop_clock.c", "c->pending = 0, c->stopped = 1, c->st.failed++;", "c->pending = 0, c->stopped = 1;")],
    "failed-set-retried": [("coop_clock.c", "c->pending = 0, c->stopped = 1, c->st.failed++;", "c->pending = 0, c->st.failed++;")],
    "failed-set-retried-in-poll": [("coop_clock.c", "if (!c->playing || !c->have || c->event || c->stopped ||", "if (!c->playing || !c->have || c->event ||")],
    "stopped-kept-after-a-load": [("coop_clock.c", "        c->stopped = 0;   // a new save may run its clock", "        // kept")],
    "pause-is-a-failure": [("coop_clock.c", "c->playing = 0, c->have = 0, c->running_since = 0, c->pending = 0, c->jumped = 0;",
                            "if (c->pending) c->stopped = 1, c->st.failed++;\n        c->playing = 0, c->have = 0, c->running_since = 0, c->pending = 0, c->jumped = 0;")],
    "denied-not-counted": [("coop_clock.c", "c->st.denied++, c->issued_once = 1, c->last_issue_ms = now;", "c->issued_once = 1, c->last_issue_ms = now;")],
    "denied-retried-at_once": [("coop_clock.c", "c->st.denied++, c->issued_once = 1, c->last_issue_ms = now;", "c->st.denied++;")],
    "set-not-quiet": [("coop_clock.c", "c->quiet_set_until = now + COOP_CLOCK_QUIET_SET_MS;", "(void)now;")],
    # the join (the first meeting of the room: the joiner goes to the room's hour once, then the furthest-ahead rule)
    "join-never-decided": [("coop_clock.c", "    if (!c->joined) {\n        if (!id) return 0;", "    if (0) {\n        if (!id) return 0;")],
    "join-decided-at-every-poll": [("coop_clock.c", "        c->joined = 1;                                            // decided once, whatever it comes to\n", "")],
    "join-without-a-member": [("coop_clock.c", "        if (!id) return 0;                                        // nobody to meet yet: the join waits for the first member that counts\n", "")],
    "join-self-is-never-the-hour": [("coop_clock.c", "        if (!id) return 0;                                        // this game is the room's hour\n", "        if (!id) id = best(c, accepted, now, &total);\n")],
    "join-ignores-the-maker": [("coop_clock.c", "const int maker = c->maker_id && who == c->maker_id;", "const int maker = 0;")],
    "join-equal-totals-not-within-threshold": [("coop_clock.c", "if (!in[id] || t[id] + COOP_CLOCK_THRESHOLD_S < top) continue;", "if (!in[id] || t[id] < top) continue;")],
    "join-highest-total-ignored": [("coop_clock.c", "if (!in[id] || t[id] + COOP_CLOCK_THRESHOLD_S < top) continue;", "if (!in[id]) continue;")],
    "join-set-lowers-the-total": [("coop_clock.c", "            if (adopted > c->total) c->total = adopted;", "            c->total = adopted;")],
    "join-aligned-lowers-the-total": [("coop_clock.c", "        if (total > c->total) c->total = total;\n        c->st.aligned++;", "        c->total = total;\n        c->st.aligned++;")],
    "join-room-forgotten-at-switch": [("coop_clock.c", "c->seq = seq, c->on = on, c->self_id = self_id, c->maker_id = maker_id;", "c->seq = seq, c->on = on; (void)self_id, (void)maker_id;")],
}


def build(cc, root, temp, edits, sanitize, name):
    folder = temp / name
    folder.mkdir()
    host = root / "host"
    for f in ("coop_clock.c", "coop_clock.h"):
        shutil.copy(host / f, folder / f)
    for file, old, new in edits:
        text = (folder / file).read_text(encoding="utf-8")
        if text.count(old) != 1:
            raise SystemExit("mutation anchor missing or ambiguous: %s (%d): %s" % (name, text.count(old), old[:70]))
        (folder / file).write_text(text.replace(old, new, 1), encoding="utf-8")
    exe = folder / "coop_clock_test.exe"
    # (a broken copy may leave a variable or a parameter unused: only the code under test is held to -Werror)
    command = [cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if edits else ["-Werror"]) + sanitize + [
        "-I" + str(folder), "-I" + str(host), str(root / "tests" / "coop_clock_test.c"), str(folder / "coop_clock.c"),
        str(host / "coop_proto.c"), str(host / "coop_state.c"), str(root / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
    r = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if r.returncode:
        return None, r.stdout + r.stderr
    return exe, ""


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
            return 1
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    sys.stdout.write(r.stdout + r.stderr)
    if r.returncode:
        print("FAIL: tests/coop_clock_test.c exited %d" % r.returncode)
        return 1
    return 0


WIRING = r'''
#include <stdio.h>
#include <string.h>
#include "coop_clock.h"
_Static_assert((int)COOP_K_CLOCK == (int)COOP_CLOCK_KIND && (int)COOP_K_CLOCK == 13, "kind 13 is the clock's");
_Static_assert((int)COOP_RULE_CLOCK == (int)COOP_CLOCK_RULE && (int)COOP_RULE_CLOCK == 57, "rule 57 is the clock's");
int main(void) {
    const CoopFeatureRule *d = coop_feature_definition(57);
    if (!d || strcmp(d->key, "coop_clock") || d->lo != 0 || d->hi != 1 || d->def != 0) { puts("FAIL: rule 57 is not coop_clock 0..1, default 0"); return 1; }
    if (!d->name || !d->help || strlen(d->name) > 63 || strlen(d->help) > 255 || !strstr(d->help, "same map") || !strstr(d->help, "cutscene")) {
        puts("FAIL: rule 57 has no name and help, or they do not fit the menu's bounds, or the help does not say same map and cutscene hours"); return 1; }
    CoopRules r;
    coop_rules_default(&r);
    int on = -1;
    if (!coop_feature_present(&r, 57, &on) || on != 0 || coop_clock_rule_on(&r)) { puts("FAIL: the default charter does not carry rule 57 as 0"); return 1; }
    if (coop_feature_set(&r, 57, 2) || coop_feature_set(&r, 57, -1)) { puts("FAIL: the registry takes a value of rule 57 that is not 0 or 1"); return 1; }
    if (!coop_feature_set(&r, 57, 1) || !coop_clock_rule_on(&r)) { puts("FAIL: rule 57 cannot be signed 1"); return 1; }
    puts("PASS: kind 13 and rule 57 are the registry's, rule 57 is coop_clock 0..1 default 0 with a name and a help that says same map and cutscene hours");
    return 0;
}
'''


def run_wiring(cc, root, temp):
    folder = temp / "wiring"
    folder.mkdir()
    (folder / "wiring.c").write_text(WIRING, encoding="utf-8")
    host = root / "host"
    command = [cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I" + str(host), str(folder / "wiring.c"), str(host / "coop_clock.c"),
               str(host / "coop_proto.c"), str(host / "coop_state.c"), str(root / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(folder / "wiring.exe")]
    r = subprocess.run(command, capture_output=True, text=True, timeout=300)
    if r.returncode:
        print(r.stdout + r.stderr)
        print("FAIL: the wire-up check does not compile (kind 13 or rule 57 is not in the registry)")
        return 1
    r = subprocess.run([str(folder / "wiring.exe")], capture_output=True, text=True, timeout=60)
    sys.stdout.write(r.stdout + r.stderr)
    docs = (root / "docs" / "coop.md").read_text(encoding="utf-8")
    if "| 13 | CLOCK |" not in docs or "\n## Shared day and night\n" not in docs or "Credits and ports" not in docs:
        print("FAIL: docs/coop.md has no kind 13 CLOCK row, no 'Shared day and night' section or no credits ledger")
        return 1
    return r.returncode

def run_mutation(cc, root, temp, name):
    exe, why = build(cc, root, temp, MUTATIONS[name], [], "m-" + name)
    if not exe:
        return name, False, "the mutated copy does not compile: " + why[:400]
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=600)
    return name, r.returncode != 0, (r.stderr.strip().splitlines() or ["no output"])[0]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="one deliberately broken copy; the fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every deliberately broken copy; each must make the fixture fail")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-clock-") as temp:
        temp = Path(temp)
        if a.mutation:
            name, caught, line = run_mutation(a.cc, root, temp, a.mutation)
            print("%s: %s (%s)" % ("CAUGHT" if caught else "SURVIVED", name, line))
            return 0 if caught else 1
        if run_plain(a.cc, root, temp) or run_wiring(a.cc, root, temp):
            return 1
        if a.mutations:
            with concurrent.futures.ThreadPoolExecutor(max_workers=min(6, os.cpu_count() or 2)) as pool:
                results = list(pool.map(lambda n: run_mutation(a.cc, root, temp, n), sorted(MUTATIONS)))
            survived = [n for n, caught, _ in results if not caught]
            for n, caught, line in results:
                if caught:
                    print("CAUGHT: %s (%s)" % (n, line))
                else:
                    print("SURVIVED: %s (%s)" % (n, line))
            if survived:
                print("FAIL: %d of %d mutations survived: %s" % (len(survived), len(results), ", ".join(survived)))
                return 1
            print("PASS: all %d compiled mutations caught" % len(results))
    return 0


if __name__ == "__main__":
    sys.exit(main())
