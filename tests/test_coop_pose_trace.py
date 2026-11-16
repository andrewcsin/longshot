"""Co-op's dense pose trace (HOS_COOP_POSE_TRACE), without the game.

Part 1, host/coop_pose_trace.c as it is (tests/coop_pose_trace_test.c): what each switch value arms, that no file is made
before the first record (a game with co-op off, or in no play, never makes one), every record kind written and read back by
the independent reader below, the size bound (the cap is never passed, a closing record says so, nothing is written after
it) and the failure paths (an unwritable path switches the trace off, more distinct names than the table holds, a file cut
short at any byte).

Part 2, the adapter (host/oot_coop_players.c) is checked by tests/test_coop_players.py on its fake guest memory: with the
switch unset it makes no file and calls nothing of the trace; with it set and co-op off no file; with it set in play each frame
of Link and of a shown member is written as the game's own copies have it.

The file format (little endian; docs/coop.md, "The pose trace"): a 32-byte header (CPTR, u16 version, u16 header length, u64
the clock's reading at open in ms, u64 unix seconds, u64 the size bound) then records, each a type byte and a fixed body:
  1 STR   u8 kind (0 map, 1 node) u16 id u8 length, text          (ids count from 1, 0 is none, 65535 is "another name")
  2 SELF  u64 t, u8 own member id, u8 members in the room
  3 LOCAL u64 t, u32 frame, u8 flags, u16 map, f32 x y z yaw, u16 node0, f32 frame0     (this game's Link, each update)
  4 SENT  u64 t, u32 pseq, u32 stamp, u8 flags, u16 map, f32 x y z yaw, u16 node0, f32 frame0   (a POS this game sent)
  5 RX    u64 t, u8 member, u8 taken, u32 pseq, u32 stamp, u8 flags, u16 map, f32 x y z yaw, 4 x (u16 node, f32 frame)
  6 DRAWN u64 t, u32 frame, u8 member, u8 held, u8 flags, u8 plays, u16 map, f32 x y z yaw, f32 was x y z, 4 x (u16 node,
          f32 frame), u32 newest pseq, u32 newest stamp, u32 a pseq, u32 b pseq, u32 target stamp, i32 offset, f32 weight,
          u8 poses kept, u8 how (1 held at the newest pose, 2 between two, 3 held at the oldest)
  7 STAT  u64 t, u64 records, u64 dropped, u64 bytes             (at every flush and at the close)
  8 TRUNC u64 t                                                   (the bound was reached: nothing follows)
t is this game's own clock in ms (co-op's coop_now_ms), the one the interpolation reads.

    python -I -B tests/test_coop_pose_trace.py [--cc gcc]
"""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
HEADER = struct.Struct("<4sHHQQQ")
SIZES = {1: None, 2: struct.Struct("<QBB"), 3: struct.Struct("<QIBH4fHf"), 4: struct.Struct("<QIIBH4fHf"),
         5: struct.Struct("<QBBIIBH4f" + "Hf" * 4), 6: struct.Struct("<QIBBBBH4f3f" + "Hf" * 4 + "5IifBB"),
         7: struct.Struct("<4Q"), 8: struct.Struct("<Q")}

failed = []


def check(ok, what):
    if not ok:
        failed.append(what)
        print("FAIL: " + what)


def read(path):
    """(header, strings, records, complete): records [(type, fields)]; a record cut short ends the list (complete False)."""
    data = Path(path).read_bytes()
    magic, version, hlen, mono, wall, cap = HEADER.unpack_from(data, 0)
    check(magic == b"CPTR" and version == 1 and hlen == HEADER.size, "header %r %d %d" % (magic, version, hlen))
    at, strings, recs = hlen, {}, []
    while at < len(data):
        t = data[at]
        if t == 1:
            if at + 5 > len(data) or at + 5 + data[at + 4] > len(data):
                return (mono, wall, cap), strings, recs, False
            kind, ident, n = struct.unpack_from("<BHB", data, at + 1)
            strings[(kind, ident)] = data[at + 5:at + 5 + n].decode()
            at += 5 + n
            recs.append((1, (kind, ident, strings[(kind, ident)])))
            continue
        s = SIZES.get(t)
        if s is None or at + 1 + s.size > len(data):
            return (mono, wall, cap), strings, recs, False if s is not None else None
        recs.append((t, s.unpack_from(data, at + 1)))
        at += 1 + s.size
    return (mono, wall, cap), strings, recs, True


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default=os.environ.get("CC") or shutil.which("gcc") or shutil.which("clang") or "gcc")
    p.add_argument("--source-root", type=Path, default=ROOT)
    a = p.parse_args()
    host = a.source_root.resolve() / "host"
    with tempfile.TemporaryDirectory(prefix="hookshot-pose-trace-") as temp:
        temp = Path(temp)
        exe = temp / "coop_pose_trace_test"
        cmd = [a.cc, "-std=gnu11", "-D_CRT_SECURE_NO_WARNINGS", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-I" + str(host),
               str(ROOT / "tests" / "coop_pose_trace_test.c"), str(host / "coop_pose_trace.c"), str(host / "coop_players.c"), str(host / "coop_follow.c"),
               str(host / "coop_proto.c"), str(ROOT / "third_party" / "monocypher" / "monocypher.c"), "-lm", "-o", str(exe)]
        tries = [["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"], []] if os.name != "nt" else [[]]
        for i, extra in enumerate(tries):
            r = subprocess.run(cmd[:6] + extra + cmd[6:], capture_output=True, text=True, timeout=300)
            if r.returncode == 0:
                print("compiled%s" % (" with " + " ".join(extra) if extra else ""))
                break
            if i + 1 == len(tries):
                print(r.stdout + r.stderr)
                print("FAIL: the fixture does not compile")
                return 1
        work = temp / "out"
        work.mkdir()
        r = subprocess.run([str(exe), str(work)], capture_output=True, text=True, timeout=300)
        sys.stdout.write(r.stdout + r.stderr)
        if r.returncode:
            print("FAIL: tests/coop_pose_trace_test.c exited %d" % r.returncode)
            return 1
        made = sorted(x.name for x in work.iterdir())
        check(made == ["cap.bin", "full.bin", "names.bin"], "only the three traces that were begun exist: %s" % made)
        # ---- every record kind, field by field
        (mono, wall, cap), strings, recs, complete = read(work / "full.bin")
        check(complete and mono == 5000 and wall > 1.7e9 and cap == 48 << 20, "header: complete %s mono %s wall %s cap %s" % (complete, mono, wall, cap))
        kinds = [t for t, _ in recs]
        check(kinds.count(2) == 1 and kinds.count(3) == 2 and kinds.count(4) == 1 and kinds.count(5) == 2 and kinds.count(6) == 2, "record kinds %s" % kinds)
        by = {}
        for t, f in recs:
            by.setdefault(t, []).append(f)
        check(sorted(strings.values()) == ["Forest", "Move", "Run"], "interned names (a LOCAL names slot 0 only) %s" % strings)
        ident = {v: k[1] for k, v in strings.items()}
        check(by[2][0] == (5000, 2, 3), "SELF %s" % (by[2][0],))
        l1, l2 = by[3]
        check(l1 == (5016, 1, 0b111 & (1 | 2 | 4), ident["Forest"], 1.5, 2.25, -3.5, 0.5, ident["Move"], 12.5), "LOCAL 1 %s" % (l1,))
        check(l2[0] == 5033 and l2[1] == 2 and l2[4] == 2.5 and l2[7] == 0.5, "LOCAL 2 %s" % (l2,))
        check(by[4][0] == (5033, 7, 5033, 7, ident["Forest"], 2.5, 2.25, -3.5, 0.5, ident["Move"], 12.5), "SENT %s" % (by[4][0],))
        rx1, rx2 = by[5]
        check(rx1[:6] == (5040, 2, 1, 41, 4980, 2) and rx1[7:11] == (10.5, 0.5, 20.5, -1.5), "RX %s" % (rx1,))
        check(list(rx1[11:]) == [ident["Move"], 0.5, ident["Move"], 1.5, ident["Move"], 2.5, ident["Run"], 3.5], "RX slots %s" % (rx1[11:],))
        check(rx2[1:4] == (2, 0, 40), "RX refused %s" % (rx2,))
        d1, d2 = by[6]
        check(d1[:2] == (5050, 2) and d1[2:6] == (2, 0, 18, 5) and d1[6] == ident["Forest"], "DRAWN head %s" % (d1,))
        check(d1[7:11] == (10.25, 0.5, 20.0, -1.25) and d1[11:14] == (10.0, 0.5, 19.5), "DRAWN place and was %s" % (d1[7:14],))
        check(d1[14:16] == (ident["Move"], 3.75) and d1[16:18] == (0, 0.0), "DRAWN slots %s" % (d1[14:18],))
        check(d1[22:] == (41, 4980, 40, 41, 4960, 12, 0.25, 5, 2), "DRAWN info %s" % (d1[22:],))
        check(d2[2:6] == (2, 1, 2, 5) and d2[-1] == 1, "DRAWN held %s" % (d2,))
        stats = by[7]
        check(stats and stats[-1][1] == len(by[3]) + len(by[4]) + len(by[5]) + len(by[6]) + len(by[2]) and stats[-1][2] == 0 and stats[-1][3] == (work / "full.bin").stat().st_size,
              "STAT %s" % (stats,))
        # ---- the bound
        size = (work / "cap.bin").stat().st_size
        _, _, recs, complete = read(work / "cap.bin")
        check(complete and size <= 700 and recs[-1][0] == 8 and recs[-2][0] == 7, "cap: size %d, last records %s" % (size, [t for t, _ in recs[-3:]]))
        check(sum(1 for t, _ in recs if t == 3) >= 5, "cap: some locals were kept")
        # ---- a file cut at any byte: every whole record before it is read, nothing is invented
        full = (work / "full.bin").read_bytes()
        whole = len(read(work / "full.bin")[2])
        for cut in range(HEADER.size, len(full)):
            (temp / "cut.bin").write_bytes(full[:cut])
            _, _, got, ok = read(temp / "cut.bin")
            if len(got) > whole or (cut == len(full) and not ok):
                check(False, "cut at %d read %d records of %d" % (cut, len(got), whole))
                break
        # ---- more names than the table holds
        _, strings, recs, complete = read(work / "names.bin")
        check(complete and len(strings) <= 255 and sum(1 for t, _ in recs if t == 3) == 400, "names: %d strings, %d locals" % (len(strings), sum(1 for t, _ in recs if t == 3)))
        other = [f for t, f in recs if t == 3 and f[3] == 65535]
        check(other, "names: the maps past the table are 'another name'")
    if failed:
        print("%d checks failed" % len(failed))
        return 1
    print("coop pose trace: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
