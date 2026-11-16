"""Co-op's other players on a link with jitter and loss, without the game (host/coop_players.c, compiled as it is).

What the receiver does when a body's poses arrive late, out of order or not at all. The delay a member is shown behind is
COOP_PLAYERS_BEHIND_MS at the least and grows, bounded and never faster than a set speed, with what the arrivals ask for (the
oldest the newest pose got just before the next one came in, the third largest of the last 32, less a lead that the short
carrying-on covers); when the time shown is past the newest pose the body is carried on at the speed of the last two poses for
at most COOP_PLAYERS_EXTRAP_MS (same map, same age, poses not far apart) and held after that. A clean link keeps the first version's
place to the bit. tests/coop_players_link_test.c runs the checks (a home Wi-Fi of 80 ms +- 40 ms and 2 percent loss and a bad link
of 150 ms +- 80 ms and 5 percent: no frame stands still, the delay is raised by what the jitter asks, never jumps, comes back);
this file compiles it with the code under test, and replays random streams (jitter, loss, overtaking, sender hitches, silences, map
and age changes, stamps that make no sense) through the real code and through an independent model of the rule, written below from
the rule alone, and compares every placement (kind, delay, place).

    python -I -B tests/test_coop_players_link.py [--cc gcc] [--mutation NAME]
"""
import argparse
import math
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]

# the rule's numbers (host/coop_players.h)
BEHIND, BEHIND_MAX, NEED_N, NEED_RANK, LEAD, GROW, SHRINK, EXTRAP, EXTRAP_GAP = 100, 250, 32, 3, 30, 300.0, 20.0, 100, 200
HIST, QUIET, SLOW, ADULT, IN_WORLD = 8, 3000, 8, 1, 2
NEWEST, BETWEEN, OLDEST, EXTRAPOLATED = 1, 2, 3, 4
SHOWN, NOT_HEARD, SLOW_STATUS, NOT_IN_MAP, OTHER_MAP, HELD, TIMED_OUT = 0, 3, 4, 5, 6, 7, 8   # coop_players.h's enum

# each: (file under host/, text, replacement). A mutated production file must make the compiled fixture fail.
MUTATIONS = {
    "no-carrying-on": ("coop_players.c", "if (r->n < 2 || past < 0) return;", "return;"),
    "carrying-on-for-ever": ("coop_players.c", "const double ahead = past < COOP_PLAYERS_EXTRAP_MS ? past : COOP_PLAYERS_EXTRAP_MS;", "const double ahead = past;"),
    "carrying-on-across-maps": ("coop_players.c", "strcmp(before->area, newest->area) ||", ""),
    "carrying-on-from-far-poses": ("coop_players.c", "span > COOP_PLAYERS_EXTRAP_GAP_MS ||", ""),
    "delay-never-raised": ("coop_players.c", "r->behind_to = rank < COOP_PLAYERS_BEHIND_MS ? COOP_PLAYERS_BEHIND_MS : rank > COOP_PLAYERS_BEHIND_MAX_MS ? COOP_PLAYERS_BEHIND_MAX_MS : rank;",
                           "r->behind_to = rank < 0 ? 0 : COOP_PLAYERS_BEHIND_MS;"),
    "delay-jumps-up": ("coop_players.c", "return fmin(r->behind_to, r->behind_from + COOP_PLAYERS_GROW_MS_S * dt);", "return r->behind_to;"),
    "delay-never-comes-back": ("coop_players.c", "return fmax(r->behind_to, r->behind_from - COOP_PLAYERS_SHRINK_MS_S * dt);", "return r->behind_from;"),
    "delay-unbounded": ("coop_players.c", "rank > COOP_PLAYERS_BEHIND_MAX_MS ? COOP_PLAYERS_BEHIND_MAX_MS : rank;", "rank;"),
    "delay-kept-for-a-new-session": ("coop_players.c", "r->behind_from = r->behind_to = COOP_PLAYERS_BEHIND_MS, r->behind_at = now_ms;",
                                     "if (!r->behind_at) { r->behind_from = r->behind_to = COOP_PLAYERS_BEHIND_MS; } r->behind_at = now_ms;"),
    "no-lead": ("coop_players.c", "const int rank = top[keep - 1] - COOP_PLAYERS_NEED_LEAD_MS;", "const int rank = top[keep - 1];"),
    "need-ignores-the-gap": ("coop_players.c", "late = late < 0 ? 0", "gap = 0, late = late < 0 ? 0"),
    "one-late-pose-raises-it": ("coop_players.h", "#define COOP_PLAYERS_NEED_RANK 3", "#define COOP_PLAYERS_NEED_RANK 1"),
    "longer-carrying-on": ("coop_players.h", "#define COOP_PLAYERS_EXTRAP_MS 100", "#define COOP_PLAYERS_EXTRAP_MS 400"),
    # the place's speed and the one call the body adapter makes (coop_follow.h)
    "velocity-over-the-cap": ("coop_players.c", "sq <= COOP_PLAYERS_VEL_MAX * COOP_PLAYERS_VEL_MAX", "1"),
    "velocity-cap-too-high": ("coop_players.h", "#define COOP_PLAYERS_VEL_MAX 60.0f", "#define COOP_PLAYERS_VEL_MAX 6000.0f"),
    "velocity-per-millisecond": ("coop_players.c", "* 1000.0f / (float)span", "/ (float)span"),
    "velocity-of-the-held-carry-on": ("coop_players.c", "if (past < COOP_PLAYERS_EXTRAP_MS) slope(before, newest, span, info->vel);", "slope(before, newest, span, info->vel);"),
    "velocity-not-carried-on": ("coop_players.c", "if (past < COOP_PLAYERS_EXTRAP_MS) slope(before, newest, span, info->vel);", "(void)0;"),
    "velocity-between-not-given": ("coop_players.c", "if (info && span > 0) slope(a, b, span, info->vel);", ""),
    "follow-without-the-velocity": ("coop_players.c", "info ? info->vel : still", "((void)info, still)"),
    "follow-on-the-raw-time": ("coop_players.c", "coop_cadence_at(cadence, now_ms), drawn);", "((void)cadence, (double)now_ms), drawn);"),
    "follow-heading-not-written": ("coop_players.c", "    at->yaw = drawn->yaw;\n}", "}"),
    "follow-place-not-written": ("coop_players.c", "    memcpy(at->pos, drawn->pos, sizeof at->pos);\n", ""),
    # the place says when it is a held pose's (an event): the follower is told by it (CoopPlaceInfo.held)
    "held-not-along-the-sweep": ("coop_players.c", "info->at = COOP_PLACE_BETWEEN, info->held = (uint8_t)held_from(r, k + 1);", "info->at = COOP_PLACE_BETWEEN;"),
    "held-on-the-way-in": ("coop_players.c", "info->at = COOP_PLACE_BETWEEN, info->held = (uint8_t)held_from(r, k + 1);", "info->at = COOP_PLACE_BETWEEN, info->held = (uint8_t)held_from(r, k);"),
    "held-not-at-the-oldest": ("coop_players.c", "info->at = COOP_PLACE_OLDEST, info->held = (uint8_t)held_from(r, k + 1);", "info->at = COOP_PLACE_OLDEST;"),
    "held-not-at-the-newest": ("coop_players.c", ".held = (uint8_t)held_from(r, 0)};", ".held = 0};"),
    "held-not-in-the-gap-after-the-event": ("coop_players.c", "(k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0);", "(k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0 && 0);"),
    "held-not-at-a-held-pose": ("coop_players.c", "return (at->flags & COOP_POS_EVENT) != 0 ||", "return ((at->flags & COOP_POS_EVENT) != 0 && 0) ||"),
    "held-always": ("coop_players.c", "return (at->flags & COOP_POS_EVENT) != 0 || (k + 1 < r->n && (before->flags & COOP_POS_EVENT) != 0);", "return 1 + 0 * (at->flags | before->flags);"),
}


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def i32(v):
    v &= 0xffffffff
    return v - (1 << 32) if v >= (1 << 31) else v


class Oracle:
    """One member's track and placement as the rule says (no code of the game is read here)."""

    def __init__(self):
        self.kept = []          # newest last: dict(stamp, pos, yaw, flags, map, pseq)
        self.offset = 0
        self.ring = []
        self.b0 = self.target = float(BEHIND)
        self.at0 = None
        self.seen = None        # (last pseq, at ms)
        self.recv = 0

    def receive(self, now, stamp, pseq, pos, yaw, flags, area):
        again = self.seen is None or now - self.seen[1] >= QUIET
        if not again and pseq <= self.seen[0]:
            return 0
        self.seen = (pseq, now)
        if again or (self.kept and (self.kept[-1]["flags"] ^ flags) & (SLOW | ADULT)):
            self.kept, self.ring = [], []
        off = i32(now - stamp)
        first = not self.kept
        if first:
            self.offset = off
        elif off < self.offset:
            self.offset = off
        elif self.offset != 0x7fffffff:
            self.offset += 1
        if first:
            self.b0 = self.target = float(BEHIND)
            self.at0 = now
        else:
            self.b0 = self.behind(now)
            self.at0 = now
            dev = min(0xffff, max(0, off - self.offset))
            gap = min(0xffff, max(0, i32(stamp - self.kept[-1]["stamp"])))
            self.ring.append(min(0xffff, dev + gap))
            self.ring = self.ring[-NEED_N:]
            need = sorted(self.ring, reverse=True)[min(NEED_RANK, len(self.ring)) - 1]
            self.target = float(min(BEHIND_MAX, max(BEHIND, need - LEAD)))
        self.kept.append(dict(stamp=stamp, pos=pos, yaw=yaw, flags=flags, map=area, pseq=pseq))
        self.kept = self.kept[-HIST:]
        self.recv = now
        return 1

    def behind(self, now):
        dt = max(0, now - self.at0) / 1000.0
        if self.target > self.b0:
            return min(self.target, self.b0 + GROW * dt)
        return max(self.target, self.b0 - SHRINK * dt)

    def show(self, now, game_map):
        if not self.kept:
            return NOT_HEARD, None, 0, 0
        last = self.kept[-1]
        if last["flags"] & SLOW:
            return SLOW_STATUS, None, 0, 0
        if not last["flags"] & IN_WORLD or not last["map"]:
            return NOT_IN_MAP, None, 0, 0
        if last["map"] != game_map:
            return OTHER_MAP, None, 0, 0
        age = now - self.recv
        if age >= 10000:
            return TIMED_OUT, None, 0, 0
        if age >= 3000:
            return HELD, None, 0, 0
        behind = int(self.behind(now))
        t = i32(now - self.offset - behind)
        newest, k = self.kept[-1], self.kept
        pos, at, src = newest["pos"], NEWEST, newest
        if i32(t - newest["stamp"]) >= 0:
            if len(k) >= 2:
                prev = k[-2]
                span = i32(newest["stamp"] - prev["stamp"])
                same = prev["map"] == newest["map"] and not (prev["flags"] ^ newest["flags"]) & ADULT and prev["flags"] & newest["flags"] & IN_WORLD
                if 0 < span <= EXTRAP_GAP and same:
                    ahead = min(float(i32(t - newest["stamp"])), float(EXTRAP))
                    pos = tuple(newest["pos"][i] + (newest["pos"][i] - prev["pos"][i]) / span * ahead for i in range(3))
                    at = EXTRAPOLATED
        else:
            for j in range(len(k) - 1):
                b, a = k[len(k) - 1 - j], k[len(k) - 2 - j]
                if i32(t - a["stamp"]) < 0:
                    pos, at, src = a["pos"], OLDEST, a
                    continue
                span = i32(b["stamp"] - a["stamp"])
                f = min(1.0, max(0.0, i32(t - a["stamp"]) / float(span))) if span > 0 else 1.0
                src = b if f >= 0.5 else a
                pos, at = src["pos"], BETWEEN
                if a["map"] == b["map"] and not (a["flags"] ^ b["flags"]) & ADULT and a["flags"] & b["flags"] & IN_WORLD:
                    pos = tuple(a["pos"][i] + (b["pos"][i] - a["pos"][i]) * f for i in range(3))
                break
        # the placed pose's own flags and map decide whether it is shown (a pose between two maps is one of them)
        if not src["flags"] & IN_WORLD or not src["map"]:
            return NOT_IN_MAP, None, 0, 0
        if src["map"] != game_map:
            return OTHER_MAP, None, 0, 0
        return SHOWN, pos, at, behind


def stream(seed):
    """A random stream: the events (messages in arrival order, frames every 16.7 ms) for the C replay and the model. Jitter, loss, overtaking,
    sender hitches, silences, map and age changes, a sender whose clock jumps."""
    rnd = random.Random(seed)
    delay, jitter, loss = rnd.choice([(0, 0, 0), (40, 0, 0), (80, 40, 2), (150, 80, 5), (60, 20, 1), (200, 100, 10)])
    n = 700
    msgs, rt, clock, area, flags = [], 5000 + rnd.randrange(1000), rnd.randrange(1 << 32), "Field", IN_WORLD
    pos, vel = [rnd.uniform(-50, 50), 0.0, rnd.uniform(-50, 50)], [rnd.uniform(-8, 8), 0.0, rnd.uniform(-8, 8)]
    pseq = 0
    for i in range(n):
        pseq += 1
        if rnd.random() < 0.05:
            vel = [rnd.uniform(-8, 8) * rnd.choice([0, 1, 1]), 0.0, rnd.uniform(-8, 8) * rnd.choice([0, 1, 1])]
        if rnd.random() < 0.004:
            area = rnd.choice(["Field", "Forest"])
        if rnd.random() < 0.003:
            flags ^= ADULT
        if rnd.random() < 0.003:
            flags ^= IN_WORLD
        pos = [pos[k] + vel[k] * 0.0667 for k in range(3)]
        if rnd.random() < 0.01:
            pseq += rnd.randrange(1, 4)          # counters skipped at the sender
        yaw = rnd.uniform(-3.1, 3.1)
        rt += 66 + (i % 3 == 0) + (rnd.randrange(80, 900) if rnd.random() < 0.01 else 0)
        if rnd.random() < 0.004:
            rt += rnd.randrange(3000, 5000)      # a sender that went quiet for seconds
        if rnd.random() < 0.002:
            clock = (clock + rnd.choice([0x40000000, 0x7ffffff0, 0xc0000000])) & 0xffffffff     # its clock jumps
        if rnd.random() * 100 < loss:
            continue
        d = max(0.0, delay + rnd.uniform(-jitter, jitter))
        if rnd.random() < 0.01:
            d += rnd.randrange(300, 3500)        # a message that comes very late
        msgs.append((int(rt + 1 + d), (rt + clock) & 0xffffffff, pseq, tuple(f32(v) for v in pos), f32(yaw), flags, area))
    msgs.sort(key=lambda m: m[0])
    last = msgs[-1][0] + 2000
    events = []
    j, t = 0, msgs[0][0] - 50
    while t < last:
        while j < len(msgs) and msgs[j][0] <= t:
            events.append(("R", msgs[j]))
            j += 1
        events.append(("F", t))
        t += 17 if rnd.random() < 0.67 else 16
    return events


def run_c(exe, events, temp):
    path = temp / "stream.txt"
    with path.open("w") as f:
        for kind, v in events:
            if kind == "R":
                arrival, stamp, pseq, pos, yaw, flags, area = v
                f.write("R %d %d %d %.9g %.9g %.9g %.9g %d %s\n" % (arrival, stamp, pseq, pos[0], pos[1], pos[2], yaw, flags, area))
            else:
                f.write("F %d\n" % v)
    r = subprocess.run([str(exe), "replay", str(path)], capture_output=True, text=True, timeout=300)
    if r.returncode:
        raise SystemExit("FAIL: the replay exited %d: %s" % (r.returncode, r.stderr))
    return r.stdout.splitlines()


def compare(exe, temp, seeds):
    bad = 0
    stats = {"frames": 0, "extrapolated": 0, "grown": 0, "messages": 0, "streams": 0}
    for seed in seeds:
        events = stream(seed)
        out = run_c(exe, events, temp)
        assert len(out) == len(events), (len(out), len(events))
        oracle = Oracle()
        for (kind, v), line in zip(events, out):
            parts = line.split()
            if kind == "R":
                arrival, stamp, pseq, pos, yaw, flags, area = v
                want = oracle.receive(arrival, stamp, pseq, pos, yaw, flags, area)
                stats["messages"] += 1
                if int(parts[1]) != want:
                    print("FAIL: seed %d: message pseq %d taken %s, the model says %s" % (seed, pseq, parts[1], want))
                    bad += 1
                continue
            status, pos, at, behind = oracle.show(v, "Field")
            got_status, gx, gy, gz, at_got, behind_got = int(parts[2]), float(parts[3]), float(parts[4]), float(parts[5]), int(parts[7]), int(parts[8])
            stats["frames"] += 1
            ok = got_status == status
            if ok and status == SHOWN:
                ok = at_got == at and behind_got == behind and max(abs(gx - pos[0]), abs(gy - pos[1]), abs(gz - pos[2])) < 2e-4
                stats["extrapolated"] += at == EXTRAPOLATED
                stats["grown"] += behind > BEHIND
            if not ok:
                print("FAIL: seed %d, frame at %d: the game says status %d at %d behind %d (%.4f %.4f %.4f), the model says status %d at %s behind %s %s" % (
                    seed, v, got_status, at_got, behind_got, gx, gy, gz, status, at, behind, pos))
                bad += 1
                if bad > 10:
                    return bad, stats
        stats["streams"] += 1
    return bad, stats


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    p.add_argument("--mutation", choices=sorted(MUTATIONS), help="deliberately break one production rule; the compiled fixture must fail")
    p.add_argument("--seeds", type=int, default=40)
    a = p.parse_args()
    root = a.source_root.resolve()
    host = root / "host"
    with tempfile.TemporaryDirectory(prefix="hookshot-coop-link-") as temp:
        temp = Path(temp)
        sources, includes = [host / "coop_players.c"], ["-I" + str(host)]
        if a.mutation:
            name, old, new = MUTATIONS[a.mutation]
            text = (host / name).read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise SystemExit("mutation anchor missing or ambiguous: " + a.mutation)
            (temp / name).write_text(text.replace(old, new, 1), encoding="utf-8")
            includes = ["-I" + str(temp), "-I" + str(host)]       # (a mutated header comes first)
            if name.endswith(".c"):
                sources = [temp / name]
            else:                                                      # (the code under test sits beside the mutated header, so it takes that one)
                shutil.copy(host / "coop_players.c", temp / "coop_players.c")
                sources = [temp / "coop_players.c"]
        exe = temp / "coop_players_link_test.exe"
        base = [a.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Werror"] + includes + [str(root / "tests" / "coop_players_link_test.c")] + [str(s) for s in sources] + [
            str(host / "coop_follow.c"), str(host / "coop_proto.c"), str(root / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
        for i, extra in enumerate(tries):
            r = subprocess.run(base[:1] + extra + base[1:], capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
                break
            if i + 1 == len(tries):
                print(r.stdout + r.stderr)
                print("FAIL: the fixture does not compile")
                return 1
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_players_link_test.c exited %d" % r.returncode)
            return 1
        bad, stats = compare(exe, temp, range(1, a.seeds + 1))
        print("model comparison: %d streams, %d messages, %d frames (%d carried on, %d with the delay raised): %s" % (
            stats["streams"], stats["messages"], stats["frames"], stats["extrapolated"], stats["grown"], "every one matches" if not bad else "%d differ" % bad))
        if bad:
            print("FAIL: the game and the model of the rule disagree")
            return 1
        if stats["extrapolated"] < 100 or stats["grown"] < 1000:
            print("FAIL: the random streams did not exercise the rule (carried on %d, raised %d)" % (stats["extrapolated"], stats["grown"]))
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
