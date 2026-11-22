"""Event flow patches without a game (host/mod_evfl.c, host/mod_patch.c's "flow"; assets/modding/docs/files.md#event-flows).

A made-up event flow, written here (BFEVFL 0x400: two actors, a fork and its join, a switch, an entry point; nothing of
the game), gets patch files through tests/mod_evfl_test.c, Longshot's own reader and writer. The result is read back here
by a reader of this file's own:

- the ops: a new action (its params a bool, an int, a float and a text) and checks before an event, the first event of an
  entry point, a fork's branch and a switch's case redirected to the check, a fork's join left alone, two checks before one
  event chained (the second behind the first's clear side), a new event's own case redirected too; ops naming what the
  flow does not have, or an id twice, left out with their reasons, the others applied;
- a second mod's patch on what the first made: its new events named after it, its own ids found first; flow patches are
  never a conflict;
- the params: each found by its name as the game finds it (the DIC's tree walked by the name's bits, Nintendo's lookup),
  with its value;
- the file: every byte of the made-up flow before its relocation table the same, but for the header's table offset and
  size, the flowchart's event count and pointer, and the indices the ops redirected; every pointer of the old table kept,
  the moved events' and the new data's added, none outside the file;
- patch files that are not ones (another op, a bad id, a branch with an action's keys, a param that is an object), and a
  file that is not an event flow;
- the writer's growing output (room, cut from the source with a realloc that always moves the block): a growth past the
  largest flow is refused before the block moves, so what the output holds is still its own.

    python -I tests/test_mod_evfl.py [--cc gcc]
"""
import argparse
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import block   # noqa: E402

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
ES = 0x30   # (an event's size at 0x400)
NONE = 0xffff


def check(cond, what):
    if not cond:
        raise SystemExit("FAIL: " + what)


# ---- a made-up flow, written as the evfl library lays one out (its pointers listed in a relocation table)
class Writer:
    def __init__(self):
        self.b = bytearray()
        self.ptrs = set()

    def alloc(self, n, align=8):
        while len(self.b) % align:
            self.b.append(0)
        at = len(self.b)
        self.b += bytes(n)
        return at

    def ptr(self, slot, target):
        struct.pack_into("<Q", self.b, slot, target)
        self.ptrs.add(slot)

    def string(self, s):
        raw = s.encode()
        at = self.alloc(2 + len(raw) + 1, 2)
        struct.pack_into("<H", self.b, at, len(raw))
        self.b[at + 2:at + 2 + len(raw)] = raw
        return at


ACTORS = [("EventSystemActor", ["EventWait"], []),
          ("GameDataActor", ["EventTriggerSetGameDataBool"], ["EventQueryIsGameDataBool"])]
# (name, type, fields): 0 action (actor, action, next), 1 switch (actor, query, {value: event}), 2 fork (branches, join),
# 3 join (next)
EVENTS = [("Start", 0, (0, 0, 1)), ("Fork", 2, ([2, 3], 4)), ("A", 0, (0, 0, NONE)), ("B", 0, (0, 0, NONE)),
          ("Join", 3, (5,)), ("Choice", 1, (1, 0, {0: 6, 1: 7})), ("End0", 0, (0, 0, NONE)), ("End1", 0, (0, 0, NONE))]


def made_up_flow():
    w = Writer()
    h = w.alloc(0x48)
    w.b[0:8] = b"BFEVFL\0\0"
    struct.pack_into("<HBBHBB", w.b, 8, 0x400, 0, 0, 0xfeff, 3, 0)
    struct.pack_into("<HH", w.b, 0x20, 1, 0)
    arr = w.alloc(8)
    w.ptr(h + 0x28, arr)
    fc = w.alloc(0x48)
    w.ptr(arr, fc)
    w.b[fc:fc + 4] = b"EVFL"
    nact = sum(len(a[1]) for a in ACTORS)
    nq = sum(len(a[2]) for a in ACTORS)
    struct.pack_into("<HHHHH", w.b, fc + 0x10, len(ACTORS), nact, nq, len(EVENTS), 1)
    actors = w.alloc(0x38 * len(ACTORS))
    events = w.alloc(ES * len(EVENTS))
    entries = w.alloc(0x20)
    w.ptr(fc + 0x28, actors), w.ptr(fc + 0x30, events), w.ptr(fc + 0x40, entries)
    struct.pack_into("<H", w.b, entries + 0x1c, 0)   # (the entry point starts at Start)
    strings = []   # (slot, text)
    strings.append((fc + 0x20, "MadeUp"))
    for i, (name, actions, queries) in enumerate(ACTORS):
        a = actors + i * 0x38
        strings += [(a, name), (a + 8, ""), (a + 0x10, "")]
        for off, names in ((0x18, actions), (0x20, queries)):
            if names:
                lst = w.alloc(8 * len(names))
                w.ptr(a + off, lst)
                strings += [(lst + 8 * k, n) for k, n in enumerate(names)]
        struct.pack_into("<HHHH", w.b, a + 0x30, len(actions), len(queries), NONE, 1)
    for i, (name, t, f) in enumerate(EVENTS):
        e = events + i * ES
        strings.append((e, name))
        w.b[e + 8] = t
        if t == 0:
            struct.pack_into("<HHH", w.b, e + 0xa, f[2], f[0], f[1])
        elif t == 1:
            struct.pack_into("<HHH", w.b, e + 0xa, len(f[2]), f[0], f[1])
            cases = w.alloc(8 * len(f[2]))
            for k, (v, ev) in enumerate(sorted(f[2].items())):
                struct.pack_into("<IH", w.b, cases + 8 * k, v, ev)
            w.ptr(e + 0x18, cases)
        elif t == 2:
            struct.pack_into("<HH", w.b, e + 0xa, len(f[0]), f[1])
            forks = w.alloc(2 * len(f[0]))
            for k, ev in enumerate(f[0]):
                struct.pack_into("<H", w.b, forks + 2 * k, ev)
            w.ptr(e + 0x10, forks)
        else:
            struct.pack_into("<H", w.b, e + 0xa, f[0])
    pool = w.alloc(0)
    struct.pack_into("<I", w.b, fc + 4, pool - fc)
    for slot, text in strings:
        w.ptr(slot, w.string(text))
    data_end = len(w.b)
    relt = w.alloc(16 + 24)
    w.b[relt:relt + 4] = b"RELT"
    struct.pack_into("<III", w.b, relt + 4, relt, 1, 0)
    ptrs = sorted(w.ptrs)
    entries_n = 0
    left = set(ptrs)
    for p in ptrs:
        if p not in left:
            continue
        bits = 0
        for i in range(32):
            if p + 8 * i in left:
                bits |= 1 << i
                left.discard(p + 8 * i)
        x = w.alloc(8)
        struct.pack_into("<II", w.b, x, p, bits)
        entries_n += 1
    struct.pack_into("<QIIII", w.b, relt + 16, 0, 0, data_end, 0, entries_n)
    struct.pack_into("<II", w.b, 0x18, relt, len(w.b))
    return bytes(w.b)


# ---- the reader
def relt(b):
    at = struct.unpack_from("<I", b, 0x18)[0]
    check(b[at:at + 4] == b"RELT", "the relocation table is where the header says")
    ns = struct.unpack_from("<I", b, at + 8)[0]
    ents, out = at + 16 + 24 * ns, set()
    for k in range(ns):
        base, _size, first, count = struct.unpack_from("<IIII", b, at + 16 + 24 * k + 8)
        for e in range(count):
            off, bits = struct.unpack_from("<II", b, ents + 8 * (first + e))
            out |= {base + off + 8 * i for i in range(32) if bits >> i & 1}
    return at, out


def pstr(b, at):
    n = struct.unpack_from("<H", b, at)[0]
    check(b[at + 2 + n] == 0, "a text ends with a NUL")
    return b[at + 2:at + 2 + n].decode()


def dic_bit(key, b):
    k = key.encode()
    return 0 if (b >> 3) >= len(k) else (k[len(k) - 1 - (b >> 3)] >> (b & 7)) & 1


def dic_find(b, dic, key):
    """Nintendo's lookup: from the root, down the tree by the key's bits while the bit index grows"""
    def entry(i):
        bit, i0, i1 = struct.unpack_from("<iHH", b, dic + 8 + 16 * i)
        return bit, i0, i1, pstr(b, struct.unpack_from("<Q", b, dic + 8 + 16 * i + 8)[0])
    prev = entry(0)[0]
    idx = entry(0)[1]
    node = entry(idx)
    while prev < node[0]:
        prev = node[0]
        idx = node[2] if dic_bit(key, node[0]) else node[1]
        node = entry(idx)
    return idx if node[3] == key else -1


def params(b, at):
    check(b[at] == 1, "params are a container")
    n = struct.unpack_from("<H", b, at + 2)[0]
    dic = struct.unpack_from("<Q", b, at + 8)[0]
    names = [pstr(b, struct.unpack_from("<Q", b, dic + 8 + 16 * i + 8)[0]) for i in range(1, n + 1)]
    out = {}
    for name in names:
        i = dic_find(b, dic, name)
        check(i >= 1, "the param %s is found by its name" % name)
        item = struct.unpack_from("<Q", b, at + 16 + 8 * (i - 1))[0]
        t = b[item]
        out[name] = (struct.unpack_from("<i", b, item + 16)[0] if t == 2 else bool(struct.unpack_from("<I", b, item + 16)[0])
                     if t == 3 else round(struct.unpack_from("<f", b, item + 16)[0], 4) if t == 4
                     else pstr(b, struct.unpack_from("<Q", b, item + 16)[0]))
    return out


def events(b):
    fc = struct.unpack_from("<Q", b, struct.unpack_from("<Q", b, 0x28)[0])[0]
    n = struct.unpack_from("<H", b, fc + 0x16)[0]
    base = struct.unpack_from("<Q", b, fc + 0x30)[0]
    entries = struct.unpack_from("<Q", b, fc + 0x40)[0]
    out = []
    for i in range(n):
        e = base + i * ES
        t = b[e + 8]
        a, x, y = struct.unpack_from("<HHH", b, e + 0xa)
        p = struct.unpack_from("<Q", b, e + 0x10)[0]
        d = {"name": pstr(b, struct.unpack_from("<Q", b, e)[0]), "type": t}
        if t == 0:
            d.update(actor=x, verb=y, next=a, params=params(b, p) if p else None)
        elif t == 1:
            c = struct.unpack_from("<Q", b, e + 0x18)[0]
            d.update(actor=x, verb=y, params=params(b, p) if p else None,
                     cases={struct.unpack_from("<I", b, c + 8 * k)[0]: struct.unpack_from("<H", b, c + 8 * k + 4)[0] for k in range(a)})
        elif t == 2:
            d.update(forks=[struct.unpack_from("<H", b, p + 2 * k)[0] for k in range(a)], join=x)
        else:
            d.update(next=a)
        out.append(d)
    return out, struct.unpack_from("<H", b, entries + 0x1c)[0]


def run(exe, tmp, flow, patches, name):
    src, out = tmp / (name + ".in"), tmp / (name + ".out")
    src.write_bytes(flow)
    args = [str(exe), str(src), str(out)]
    for mod, patch in patches:
        f = tmp / ("%s-%s.json" % (name, mod))
        f.write_text(patch if isinstance(patch, str) else json.dumps(patch), encoding="utf-8")
        args.append("%s=%s" % (mod, f))
    r = subprocess.run(args, capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, "%s: mod_evfl_test: %s%s" % (name, r.stdout, r.stderr))
    return r.stdout.splitlines(), out.read_bytes()


TARGET = "Event/EventFlow/MadeUp.bfevfl.zs"
PATCH_A = {"target": TARGET, "flow": [
    {"op": "action", "id": "Extra", "actor": "EventSystemActor", "action": "EventWait",
     "params": {"Frames": 30, "IsWaitEnd": True, "Rate": 1.5, "Note": "hi"}, "next": "End1"},
    {"op": "branch", "id": "CheckStart", "before": "Start", "flag": "Test.Flag", "then": "Extra"},
    {"op": "branch", "id": "CheckStart2", "before": "Start", "flag": "Test.Other", "then": "End0"},
    {"op": "branch", "id": "CheckA", "before": "A", "flag": "Test.Flag", "then": "B"},
    {"op": "branch", "id": "CheckJoin", "before": "Join", "flag": "Test.Flag", "then": "End1"},
    {"op": "branch", "id": "CheckEnd0", "before": "End0", "flag": "Test.Flag", "then": "Extra"},
    {"op": "action", "id": "Bad", "actor": "NoSuchActor", "action": "EventWait"},
    {"op": "action", "id": "Bad2", "actor": "EventSystemActor", "action": "NoSuchAction"},
    {"op": "branch", "id": "Bad3", "before": "Nope", "flag": "Test.Flag", "then": "End1"},
    {"op": "action", "id": "Extra", "actor": "EventSystemActor", "action": "EventWait"},
]}
PATCH_B = {"target": TARGET, "flow": [
    {"op": "action", "id": "Extra", "actor": "GameDataActor", "action": "EventTriggerSetGameDataBool",
     "params": {"GameDataName": "B.Flag", "Index": -1, "Value": True}},
    {"op": "branch", "id": "Check", "before": "Start", "flag": "B.Flag", "then": "Extra"},
]}


def check_ops(exe, tmp, flow):
    lines, out = run(exe, tmp, flow, [("modA", PATCH_A), ("modB", PATCH_B)], "ops")
    check("modA: applied 6 of 10" in lines, "the six ops that apply are applied: %s" % lines)
    for op, why in ((7, "no actor \"NoSuchActor\""), (8, "has no action \"NoSuchAction\""), (9, "no event \"Nope\""),
                    (10, "the id \"Extra\" is this patch's already")):
        check(any(l.startswith("modA: op %d: " % op) and why in l for l in lines), "op %d left out: %s (%s)" % (op, why, lines))
    check("modB: applied 2 of 2" in lines, "the second mod's patch on the first's result: %s" % lines)
    check("conflicts 0" in lines, "flow patches are no conflict: %s" % lines)

    ev, main = events(out)
    by = {e["name"]: i for i, e in enumerate(ev)}
    check(len(ev) == len(EVENTS) + 6 + 2, "8 events, 6 of the first mod's, 2 of the second's: %d" % len(ev))
    x = ev[by["modA.Extra"]]
    check(x["type"] == 0 and (x["actor"], x["verb"], x["next"]) == (0, 0, by["End1"]), "the new action: %r" % x)
    check(x["params"] == {"Frames": 30, "IsWaitEnd": True, "Rate": 1.5, "Note": "hi"}, "its params by name: %r" % x["params"])
    c1, c2 = ev[by["modA.CheckStart"]], ev[by["modA.CheckStart2"]]
    check(main == by["modA.CheckStart"], "the entry point starts at the first check before Start")
    check(c1["type"] == 1 and (c1["actor"], c1["verb"]) == (1, 0) and c1["params"] == {"GameDataName": "Test.Flag", "Index": -1},
          "a check is GameDataActor's EventQueryIsGameDataBool on the flag: %r" % c1)
    # (EventQueryIsGameDataBool answers 0 for a flag that is set, 1 for one that is clear: a check's case 0 is "then")
    check(c1["cases"] == {0: by["modA.Extra"], 1: by["modA.CheckStart2"]}, "the first check's clear side (1) goes to the second: %r" % c1)
    check(c2["cases"][1] == by["modB.Check"] and ev[by["modB.Check"]]["cases"] == {0: by["modB.Extra"], 1: by["Start"]},
          "the second mod's check before Start is behind the first mod's, Start behind it")
    check(c2["cases"][0] == by["modA.CheckEnd0"], "a check added before End0 later takes the case of a new check too")
    check(ev[by["Choice"]]["cases"] == {0: by["modA.CheckEnd0"], 1: by["End1"]}, "a switch's case to End0 goes to its check")
    check(ev[by["Fork"]]["forks"] == [by["modA.CheckA"], by["B"]], "a fork's branch to A goes to its check")
    check(ev[by["Fork"]]["join"] == by["Join"], "a fork's join is never redirected")
    check(ev[by["Start"]]["next"] == by["Fork"], "the game's own events keep their own next")
    check(ev[by["modB.Extra"]]["params"] == {"GameDataName": "B.Flag", "Index": -1, "Value": True}
          and ev[by["modB.Extra"]]["next"] == NONE, "the second mod's action, its own id found first: %r" % ev[by["modB.Extra"]])

    # the file: the made-up flow's bytes kept but where the ops write, its pointers kept and the new ones added
    old_at, old_ptrs = relt(flow)
    new_at, new_ptrs = relt(out)
    check(struct.unpack_from("<I", out, 0x1c)[0] == len(out), "the header's size is the file's")
    check(old_ptrs <= new_ptrs and all(p + 8 <= new_at for p in new_ptrs), "every old pointer kept, none outside the data")
    fc = struct.unpack_from("<Q", flow, struct.unpack_from("<Q", flow, 0x28)[0])[0]
    allowed = set(range(0x18, 0x20)) | set(range(fc + 0x16, fc + 0x18)) | set(range(fc + 0x30, fc + 0x38))
    entries = struct.unpack_from("<Q", flow, fc + 0x40)[0]
    allowed |= {entries + 0x1c, entries + 0x1d}
    cases = struct.unpack_from("<Q", flow, struct.unpack_from("<Q", flow, fc + 0x30)[0] + 5 * ES + 0x18)[0]
    forks = struct.unpack_from("<Q", flow, struct.unpack_from("<Q", flow, fc + 0x30)[0] + 1 * ES + 0x10)[0]
    allowed |= {cases + 4, cases + 5, forks, forks + 1}
    changed = [i for i in range(old_at) if flow[i] != out[i]]
    check(set(changed) <= allowed, "only the header, the count, the events' pointer and the redirected indices change: %r"
          % [hex(i) for i in changed if i not in allowed][:8])
    base = struct.unpack_from("<Q", out, fc + 0x30)[0]
    for i in range(len(ev)):
        e = base + i * ES
        check(e in new_ptrs, "the event %s's name is relocated" % ev[i]["name"])
        if ev[i]["type"] == 1:
            check(e + 0x18 in new_ptrs, "a switch's cases are relocated")
        if ev[i]["type"] in (0, 1) and ev[i]["params"] is not None:
            check(e + 0x10 in new_ptrs, "the event %s's params are relocated" % ev[i]["name"])


def check_bad(exe, tmp, flow):
    bad = [
        ({"target": TARGET, "flow": [{"op": "insert", "id": "X"}]}, "\"action\""),
        ({"target": TARGET, "flow": [{"op": "action", "id": "1x", "actor": "A", "action": "B"}]}, "\"id\""),
        ({"target": TARGET, "flow": [{"op": "branch", "id": "X", "before": "A", "flag": "F", "then": "B", "actor": "A"}]},
         "has no \"actor\""),
        ({"target": TARGET, "flow": [{"op": "action", "id": "X", "actor": "A", "action": "B", "params": {"P": {}}}]}, "\"P\""),
        ({"target": TARGET, "flow": [], "ops": []}, "one kind of ops"),
    ]
    for i, (patch, why) in enumerate(bad):
        lines, _ = run(exe, tmp, flow, [("m%d" % i, patch)], "bad%d" % i)
        check(any("not a patch file" in l and why in l for l in lines), "a patch file that is not one: %s (%s)" % (why, lines))
    lines, out = run(exe, tmp, b"not an event flow at all" + bytes(80), [("m", PATCH_B)], "notflow")
    check(any("not an event flow" in l for l in lines), "a file that is not an event flow: %s" % lines)


ROOM_HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { MOD_EVFL_MAX = 1 << 16 };
/* a realloc that always moves the block, and remembers the last block it freed */
static void *freed;
static void *moving_realloc(void *p, size_t n) {
    void *g = malloc(n);
    if (g && p) memcpy(g, p, n < 4096 ? n : 4096), free(p), freed = p;
    return g;
}
#define realloc moving_realloc
typedef struct { uint8_t *p; size_t n, cap; int bad; } Buf;
@CUT@
int main(void) {
    Buf b = {0};
    room(&b, 100);
    if (b.bad || !b.p) { printf("FAIL: a small growth\n"); return 1; }
    uint8_t *held = b.p;
    freed = NULL;
    room(&b, MOD_EVFL_MAX);   /* (past the largest flow: refused) */
    if (!b.bad) { printf("FAIL: a growth past the largest flow is taken\n"); return 1; }
    if (b.p != held || freed == held) { printf("FAIL: the refused growth moved the block: the output holds a freed one\n"); return 1; }
    free(b.p);
    printf("ok\n");
    return 0;
}
"""


def check_room(cc, tmp):
    src = (ROOT / "host" / "mod_evfl.c").read_text(encoding="utf-8")
    c = tmp / "room.c"
    c.write_text(ROOM_HARNESS.replace("@CUT@", block(src, "static size_t room(Buf *b, size_t n) {")), encoding="utf-8")
    exe = tmp / ("room.exe" if os.name == "nt" else "room")
    subprocess.run([cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(c), "-o", str(exe)],
                   check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    check(r.returncode == 0, "the writer's output past the largest flow: %s%s" % (r.stdout, r.stderr))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    flow = made_up_flow()
    with tempfile.TemporaryDirectory(prefix="mod-evfl-") as tmp:
        tmp = Path(tmp)
        exe = tmp / ("mod_evfl_test.exe" if os.name == "nt" else "mod_evfl_test")
        subprocess.run([a.cc, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "host"),
                        str(ROOT / "tests" / "mod_evfl_test.c"), str(ROOT / "host" / "mod_evfl.c"), str(ROOT / "host" / "mod_patch.c"),
                        str(ROOT / "host" / "byml.c"), "-o", str(exe), "-lm"], check=True)
        check_ops(exe, tmp, flow)
        check_bad(exe, tmp, flow)
        check_room(a.cc, tmp)
    print("PASS: event flow patches: actions, checks, two mods in order, their params by name, the file's bytes and pointers")


if __name__ == "__main__":
    sys.exit(main())
