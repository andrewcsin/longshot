"""The peer owner election of the shared world (host/coop_owner.c, compiled as it is), without a game, a socket or a clock.

tests/coop_owner_test.c runs a fake roster, a fake clock and a fake network between up to four engines, each fed by a fake actor
walk: every message codec and its refusals; the first lister, the lowest session, the stagger and every way an owner stops being one;
the highest (epoch, lowest member) kept against reordered, repeated, replayed, stale, jumping, made-up and other-area claims;
epoch+1 after exactly COOP_OWNER_SILENT_MS (5 s) of silence, counted from the owner's last word; an owner whose game freezes, holds or waits for 2.65 s, 3.5 s or just under that keeps the object
at its epoch (with no claim by the peer), and what really ends an ownership (a leave, a release, an area change, lost consent, loading, pause) is not delayed by it; the hand-over rule (distance, hold, cooldown, fight locks, chase), the ask / state / ack flow,
the timeout, refusals and forged answers; made objects; list counters (an engine made again goes on above its last one: the peer takes its first list at once); bounds; and 100 random three-game worlds that lose, repeat and
reorder datagrams, cut links, pause games, change areas and take consent back, which must agree on every object once they heal.
tests/coop_world_loopback_test.c (tests/test_coop_world_loopback.py) runs the same engine over real sealed sessions.

    python -I -B tests/test_coop_owner.py [--cc gcc] [--mutation NAME | --mutations]

--mutation breaks one production rule on purpose: the compiled fixture must fail. --mutations does that for every rule below, one
after the other, and fails when the fixture passes any of them (a test that cannot fail proves nothing).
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

# name: (file under host/, text, replacement). The text must occur exactly once.
MUTATIONS = {
    "no-settle": ("coop_owner.h", "COOP_OWNER_SETTLE_MS = 600,", "COOP_OWNER_SETTLE_MS = 0,"),
    "silence-too-short": ("coop_owner.h", "COOP_OWNER_SILENT_MS = 5000,", "COOP_OWNER_SILENT_MS = 1500,"),
    "silence-back-to-2500": ("coop_owner.h", "COOP_OWNER_SILENT_MS = 5000,", "COOP_OWNER_SILENT_MS = 2500,"),
    "silence-only-3000": ("coop_owner.h", "COOP_OWNER_SILENT_MS = 5000,", "COOP_OWNER_SILENT_MS = 3000,"),
    "silence-from-the-first-missed-batch": ("coop_owner.c", "if (live) b->heard_ms = now;", "if (live && now - b->heard_ms < 250) b->heard_ms = now;"),
    "silence-starts-a-batch-late": ("coop_owner.c", "now - b->heard_ms >= COOP_OWNER_SILENT_MS) vacate", "now - b->heard_ms >= COOP_OWNER_SILENT_MS + 250) vacate"),
    "leave-waits-for-the-grace": ("coop_owner.c", "if (!fit(o, b, b->owner, now)) vacate(o, b, now, now, 0);",
                                  "if (!fit(o, b, b->owner, now) && now - b->heard_ms >= COOP_OWNER_SILENT_MS) vacate(o, b, now, now, 0);"),
    "own-listing-lapses-in-3-s": ("coop_owner.h", "COOP_OWNER_SELF_TTL_MS = 6000,", "COOP_OWNER_SELF_TTL_MS = 3000,"),
    "no-stagger": ("coop_owner.h", "COOP_OWNER_STAGGER_MS = 400,", "COOP_OWNER_STAGGER_MS = 0,"),
    "election-by-member-number": ("coop_owner.c", "return x < y || (x == y && a < b);", "return a < b;"),
    "lower-epoch-wins": ("coop_owner.c", "if (epoch > b->epoch) return 1;", "if (epoch != b->epoch) return 1;"),
    "highest-member-wins": ("coop_owner.c", "return member < b->owner;", "return member > b->owner;"),
    "no-epoch-jump-limit": ("coop_owner.c", "if (b && b->epoch && epoch > b->epoch + COOP_OWNER_EPOCH_JUMP) return CL_FORGED;", ""),
    "claim-for-any-area": ("coop_owner.c", "|| !epoch_ok(epoch) || (m->area && m->area != area)) return CL_FORGED;", "|| !epoch_ok(epoch)) return CL_FORGED;"),
    "made-by-anyone": ("coop_owner.c", "(c.epoch != 1 || !c.id.session || c.id.session != o->m[from].session))", "0)"),
    "maker-does-not-hold": ("coop_owner.c", "if (maker_is(o, b, b->owner)) return 0;", ""),
    "list-replay-taken": ("coop_owner.c", "if (m->seq && p.seq <= m->seq && now - m->seq_at < COOP_OWNER_QUIET_MS) return o->stats.replays++, COOP_OWNER_IGNORED;", ""),
    "no-quiet-recovery": ("coop_owner.c", "now - m->seq_at < COOP_OWNER_QUIET_MS)", "1)"),
    "state-from-anyone": ("coop_owner.c", "if (!b || b->ask_to != from || b->owner != from || b->epoch != s.epoch || b->ask_epoch != s.epoch) return COOP_OWNER_IGNORED;",
                          "if (!b) return COOP_OWNER_IGNORED;"),
    "ask-without-hold": ("coop_owner.h", "COOP_OWNER_HOLD_MS = 3000,", "COOP_OWNER_HOLD_MS = 0,"),
    "no-cooldown": ("coop_owner.h", "COOP_OWNER_COOLDOWN_MS = 5000,", "COOP_OWNER_COOLDOWN_MS = 0,"),
    "no-fight-lock": ("coop_owner.c", "COOP_OWNER_COOLDOWN_MS) || b->fight_until_ms > now)", "COOP_OWNER_COOLDOWN_MS))"),
    "short-fight-lock": ("coop_owner.h", "COOP_OWNER_FIGHT_MS = 12000,", "COOP_OWNER_FIGHT_MS = 1000,"),
    "short-boss-lock": ("coop_owner.h", "COOP_OWNER_BOSS_FIGHT_MS = 60000", "COOP_OWNER_BOSS_FIGHT_MS = 12000"),
    "chase-at-once": ("coop_owner.h", "COOP_OWNER_CHASE_MS = 500,", "COOP_OWNER_CHASE_MS = 0,"),
    "ask-never-times-out": ("coop_owner.c", "if (now - b->ask_ms < COOP_OWNER_ASK_MS) return;", "return;"),
    "ask-times-out-early": ("coop_owner.h", "COOP_OWNER_ASK_MS = 500,", "COOP_OWNER_ASK_MS = 100,"),
    "ask-from-a-non-lister": ("coop_owner.c", "if (b->epoch != c.epoch || !eligible(o, b, from, now) || (b->give_to && b->give_to != from)) {",
                              "if (b->epoch != c.epoch || (b->give_to && b->give_to != from)) {"),
    "reassert-flood": ("coop_owner.c", "if (b->reassert_ms && now - b->reassert_ms < COOP_OWNER_REASSERT_MS) return;", ""),
    "release-ignored": ("coop_owner.c", "if (!b || b->owner != from || b->epoch != c.epoch) return COOP_OWNER_IGNORED;", "return COOP_OWNER_IGNORED;"),
    "no-answer-to-a-newcomer": ("coop_owner.c", "if (told.n && (!m->owners_ms || now - m->owners_ms >= COOP_OWNER_OWNERS_MS)) {", "if (0) {"),
    "owners-answer-proves-life": ("coop_owner.c", "if (live) b->heard_ms = now;", "b->heard_ms = now;"),
    "unfit-member-may-own": ("coop_owner.c", "return accepted(o, m) && x->area == b->area && !x->status && listed(o, b, m, now);",
                             "return accepted(o, m) && x->area == b->area && listed(o, b, m, now);"),
    "unready-may-own": ("coop_owner.c", "return m != b->excluded && fit(o, b, m, now) && !(b->flags[m] & COOP_OBJ_UNREADY);", "return m != b->excluded && fit(o, b, m, now);"),
    "listers-ignore-the-status": ("coop_owner.c", "if (fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;",
                                  "if (accepted(o, m) && o->m[m].area == b->area && listed(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;"),
    "listers-ignore-the-lifetime": ("coop_owner.c", "if (fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;",
                                    "if (accepted(o, m) && o->m[m].area == b->area && !o->m[m].status && b->listed_ms[m] && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;"),
    "listers-without-this-game": ("coop_owner.c", "if (fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;", "if (m != o->self && fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;"),
    "listers-by-key-only": ("coop_owner.c", "if (!b->used || b->area != area || b->id.key != id.key || b->id.session != id.session) continue;",
                            "if (!b->used || b->area != area || b->id.key != id.key) continue;"),
    "ready-listers-with-the-unready": ("coop_owner.c", "uint32_t coop_owner_ready_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 0); }",
                                       "uint32_t coop_owner_ready_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 1); }"),
    "listers-without-the-unready": ("coop_owner.c", "uint32_t coop_owner_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 1); }",
                                    "uint32_t coop_owner_listers(const CoopOwner *o, CoopObjectId id) { return listers_mask(o, id, 0); }"),
    "listers-of-an-unready-copy-not-counted": ("coop_owner.c", "if (fit(o, b, m, o->now) && (with_unready || !(b->flags[m] & COOP_OBJ_UNREADY))) mask |= 1u << m;",
                                               "if (fit(o, b, m, o->now) && !(b->flags[m] & COOP_OBJ_UNREADY)) mask |= 1u << m;"),
    "no-listing-cap": ("coop_owner.c", "if (listed_by(o, by, now) >= COOP_OWNER_LIST_CAP) return o->stats.full++, NULL;", ""),
    "epoch-wraps": ("coop_owner.c", "if (b->epoch >= COOP_OWNER_EPOCH_MAX) return;   /* an exhausted epoch never wraps */", ""),
    "area-lead-ignores-status": ("coop_owner.c", "|| o->m[m].area != area || o->m[m].status || !area) continue;", "|| o->m[m].area != area || !area) continue;"),
    "new-session-keeps-listings": ("coop_owner.c", "if (x->session != session || (x->accepted && !acc)) {", "if (0) {"),
    "floor-never-told": ("coop_owner.c", "if (!winner && (b->owner || !fit(o, b, to, now))) return;", "if (!winner) return;"),
    "floor-told-by-a-copy": ("coop_owner.c", "(b->owner || !fit(o, b, to, now))", "!fit(o, b, to, now)"),
    "floor-told-to-an-unfit-claimer": ("coop_owner.c", "(b->owner || !fit(o, b, to, now))", "b->owner"),
    "floor-ignored-by-the-owner": ("coop_owner.c", "if (!b || b->owner != o->self || c->epoch < b->epoch) return COOP_OWNER_IGNORED;", "return COOP_OWNER_IGNORED;"),
    "floor-taken-by-a-copy": ("coop_owner.c", "if (!b || b->owner != o->self || c->epoch < b->epoch) return COOP_OWNER_IGNORED;", "if (!b || c->epoch < b->epoch) return COOP_OWNER_IGNORED;"),
    "floor-late-notice-taken": ("coop_owner.c", "if (!b || b->owner != o->self || c->epoch < b->epoch) return COOP_OWNER_IGNORED;", "if (!b || b->owner != o->self) return COOP_OWNER_IGNORED;"),
    "floor-jump-unbounded": ("coop_owner.c", "if (c->epoch > b->epoch + COOP_OWNER_EPOCH_JUMP) return o->stats.refused++, COOP_OWNER_REFUSED;", ""),
    "floor-flood": ("coop_owner.c", "if (b->floor_ms && now - b->floor_ms < COOP_OWNER_REASSERT_MS) return COOP_OWNER_IGNORED;", ""),
    "floor-epoch-wraps": ("coop_owner.c", "if (c->epoch >= COOP_OWNER_EPOCH_MAX) return COOP_OWNER_IGNORED;", ""),
    "floor-not-above": ("coop_owner.c", "b->floor_ms = now, b->epoch = c->epoch + 1;", "b->floor_ms = now, b->epoch = c->epoch;"),
    "floor-taken-as-a-claim": ("coop_owner.c", "if (c.arg == COOP_CLAIM_FLOOR) return recv_floor(o, &c, now);", ""),
    "resume-does-nothing": ("coop_owner.c", "    if (seq > o->seq) o->seq = seq;", "    (void)seq;"),
    "resume-goes-back": ("coop_owner.c", "    if (seq > o->seq) o->seq = seq;", "    o->seq = seq;"),
    "resume-one-short": ("coop_owner.c", "    if (seq > o->seq) o->seq = seq;", "    if (seq > o->seq) o->seq = seq - 1;"),
    "recall-does-nothing": ("coop_owner.c", "    x->area = area, x->seq_at = seq_at;", "    (void)area, (void)seq_at;"),
    "recall-gives-the-counter": ("coop_owner.c", "    x->area = area, x->seq_at = seq_at;", "    x->area = area, x->seq_at = seq_at, x->seq = 1;"),
    "recall-without-acceptance": ("coop_owner.c", "if (!x->accepted || !session || x->session != session ||", "if (!session || x->session != session ||"),
    "recall-of-another-session": ("coop_owner.c", "if (!x->accepted || !session || x->session != session ||", "if (!x->accepted || !session ||"),
    "recall-over-what-was-heard": ("coop_owner.c", "x->area || x->seq || !area || !seq_at) return;", "!area || !seq_at) return;"),
    "recall-of-an-old-record": ("coop_owner.c", "    if (now - seq_at >= COOP_OWNER_LIST_TTL_MS) return;", ""),
    # the members that count in a fight (coop_owner_counted): the listers, and a member that went silent until the grace is over
    "counted-without-the-silence": ("coop_owner.c", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS && o->now - at < grace_ms) mask", "at && o->now - at < grace_ms) mask"),
    "counted-grace-ignored": ("coop_owner.c", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS && o->now - at < grace_ms) mask", "at && o->now - x->seq_at >= COOP_OWNER_LIST_TTL_MS) mask"),
    "counted-grace-is-the-list-lifetime": ("coop_owner.c", "o->now - at < grace_ms) mask", "o->now - at < COOP_OWNER_LIST_TTL_MS) mask"),
    "counted-ignores-the-status": ("coop_owner.c", "x->area == b->area && !x->status && at &&", "x->area == b->area && at &&"),
    "counted-keeps-this-game-after-its-listing-lapsed": ("coop_owner.c", "if (m != o->self && accepted(o, m) && x->area == b->area && !x->status && at &&", "if (accepted(o, m) && x->area == b->area && !x->status && at &&"),
    "counted-forgets-the-fit-members": ("coop_owner.c", "uint32_t mask = listers_mask(o, id, 1);", "uint32_t mask = 0;"),
}


def compile_fixture(cc, root, folder, mutation=None):
    host = root / "host"
    sources = [host / "coop_owner.c"]
    includes = ["-I" + str(host)]
    if mutation:
        name, old, new = MUTATIONS[mutation]
        text = (host / name).read_text(encoding="utf-8")
        shutil.copy(host / "coop_owner.h", folder / "coop_owner.h")
        shutil.copy(host / "coop_owner.c", folder / "coop_owner.c")
        (folder / name).write_text(text.replace(old, new, 1), encoding="utf-8")
        includes = ["-I" + str(folder), "-I" + str(host)]   # (a mutated header comes first; the engine beside it takes that one)
        sources = [folder / "coop_owner.c"]
    exe = folder / "coop_owner_test.exe"
    base = [cc, "-std=c11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra"] + ([] if mutation else ["-Werror"]) + includes + [
        str(root / "tests" / "coop_owner_test.c")] + [str(s) for s in sources] + ["-lm", "-o", str(exe)]
    tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" and not mutation else [[]]
    for i, extra in enumerate(tries):
        r = subprocess.run(base[:1] + extra + base[1:], capture_output=True, text=True, timeout=300)
        if r.returncode == 0:
            return exe, " ".join(extra)
        if i + 1 == len(tries):
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture does not compile" + (" (mutation %s)" % mutation if mutation else ""))
    raise AssertionError


def run_fixture(exe, timeout=600):
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=timeout)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production rule; the compiled fixture must fail")
    p.add_argument("--mutations", action="store_true", help="every mutation in turn; every one must fail the fixture")
    a = p.parse_args()
    root = a.source_root.resolve()
    with tempfile.TemporaryDirectory(prefix="longshot-coop-owner-") as temp:
        temp = Path(temp)
        if a.mutations:
            alive = []
            for name in sorted(MUTATIONS):
                folder = temp / name
                folder.mkdir()
                exe, _ = compile_fixture(a.cc, root, folder, name)
                r = run_fixture(exe)
                print("mutation %-28s %s" % (name, "killed" if r.returncode else "SURVIVED"))
                if not r.returncode:
                    alive.append(name)
            if alive:
                print("FAIL: the fixture passed with these rules broken: " + ", ".join(alive))
                return 1
            print("PASS: the fixture fails with each of %d rules broken" % len(MUTATIONS))
            return 0
        exe, flags = compile_fixture(a.cc, root, temp, a.mutation)
        print("compiled" + (" with " + flags if flags else ""))
        r = run_fixture(exe)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_owner_test.c exited %d%s" % (r.returncode, " (mutation %s: expected)" % a.mutation if a.mutation else ""))
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
