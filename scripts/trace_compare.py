#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Play one trace on two builds and say, round by round, how far apart their pictures are.

    python -I scripts/trace_compare.py TRACE --a RUNTIME_A --b RUNTIME_B [--frames 12] [--from-round 2] [--max 0.001] [--out DIR]
    python -I scripts/trace_compare.py --a-shots DIR --b-shots DIR [--from-round 2] [--max 0.001] [--out DIR]

A trace (HOS_RX_TRACE, docs/dev/reference/trace-replay.md) is one frame of the game's work in a file; `longshot
--play-trace` draws it again with no game. This plays it on two runtimes (a base and a pack over it: `dev.py rt`), each
through the job queue, with a picture of every round (RX_VK_SHOTS at 1920x1080), and compares round k of one with round k
of the other: the mean absolute difference of the RGB bytes, 0 (the same) to 1 (black against white), the measure the
pull request that brought the trace used. Every round's difference image (the absolute difference, times 8) is written
to DIR/diff_round_K.png. A round before --from-round is shown and not judged: round 1 of a play differs from the rest
(docs/dev/reference/trace-replay.md says why). The last round's picture is written by a thread that may not finish before
the process ends, so it is not compared.

Exit status: 0 every judged round is within --max (default 0.001; two plays of one build differ by 0), 1 one is not,
2 a run or a folder failed. The last line is machine-readable: RESULT rounds=N worst=X at=K max=M pass=0|1.

Everything made from the game (the pictures hold the game's graphics) stays in DIR, which must be outside the
repository or under its work/ folder: nothing here leaves the PC.
"""
import argparse
import os
import struct
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHOT_SIZE = ("1920", "1080")


def read_png(path):
    """(width, height, bytes of the RGB rows) of an 8-bit RGB or RGBA PNG, not interlaced"""
    data = Path(path).read_bytes()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("%s is not a PNG" % path)
    at, idat, head = 8, [], None
    while at < len(data):
        n, kind = struct.unpack(">I4s", data[at:at + 8])
        body = data[at + 8:at + 8 + n]
        if kind == b"IHDR":
            head = struct.unpack(">IIBBBBB", body)
        elif kind == b"IDAT":
            idat.append(body)
        at += 12 + n
    w, h, depth, ctype, _, _, interlace = head
    if depth != 8 or interlace or ctype not in (2, 6):
        raise ValueError("%s: only 8-bit RGB or RGBA, not interlaced" % path)
    ch = 3 if ctype == 2 else 4
    raw = zlib.decompress(b"".join(idat))
    stride = w * ch
    rows, prev = [], bytes(stride)
    for y in range(h):
        f, line = raw[y * (stride + 1)], bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        if f == 1:
            for x in range(ch, stride):
                line[x] = (line[x] + line[x - ch]) & 255
        elif f == 2:
            line = bytearray((a + b) & 255 for a, b in zip(line, prev))
        elif f == 3:
            for x in range(stride):
                line[x] = (line[x] + (((line[x - ch] if x >= ch else 0) + prev[x]) >> 1)) & 255
        elif f == 4:
            for x in range(stride):
                a, b, c = (line[x - ch] if x >= ch else 0), prev[x], (prev[x - ch] if x >= ch else 0)
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        elif f != 0:
            raise ValueError("%s: filter %d" % (path, f))
        prev = bytes(line)
        rows.append(prev if ch == 3 else b"".join(prev[i:i + 3] for i in range(0, stride, 4)))
    return w, h, b"".join(rows)


def write_png(path, w, h, rgb):
    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    rows = b"".join(b"\0" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    Path(path).write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                           chunk(b"IDAT", zlib.compress(rows, 3)) + chunk(b"IEND", b""))


def compare(a_png, b_png):
    """(mean absolute difference 0..1, the difference image's bytes, width, height)"""
    wa, ha, a = read_png(a_png)
    wb, hb, b = read_png(b_png)
    if (wa, ha) != (wb, hb):
        raise ValueError("%s is %dx%d, %s is %dx%d" % (a_png, wa, ha, b_png, wb, hb))
    diff = bytes(abs(x - y) for x, y in zip(a, b))
    return sum(diff) / (255.0 * len(diff)), bytes(min(255, d * 8) for d in diff), wa, ha


def rounds_in(folder):
    """{round: path}: vk_<present>.png, the player's present k being round k"""
    out = {}
    for p in Path(folder).glob("vk_*.png"):
        try:
            out[int(p.stem[3:])] = p
        except ValueError:
            pass
    return out


def check_out(out):
    out = Path(out).resolve()
    inside = ROOT in out.parents or out == ROOT
    if inside and (ROOT / "work") not in out.parents and out != ROOT / "work":
        sys.exit("trace_compare: --out %s is inside the repository: pictures made from the game stay outside it, or under work/" % out)
    return out


def play(runtime, trace, frames, shots, label):
    """Plays the trace on a runtime through the job queue; the pictures go to shots"""
    shots.mkdir(parents=True, exist_ok=True)
    exe = Path(runtime) / ("longshot.exe" if os.name == "nt" else "longshot")
    if not exe.is_file():
        sys.exit("trace_compare: %s has no %s: a runtime is made by `python -I scripts/dev.py rt`" % (runtime, exe.name))
    env = dict(os.environ, RX_VK_SHOTS=str(shots), RX_VK_SHOT_EVERY="1", RX_VK_SHOT_W=SHOT_SIZE[0], RX_VK_SHOT_H=SHOT_SIZE[1])
    cmd = [sys.executable, "-I", str(ROOT / "scripts/dev.py"), "queue", "run", "trace-compare-" + label, "--mode", "shared",
           "--desc", "trace compare " + label, "--", str(exe), "--play-trace", str(trace), "--frames", str(frames)]
    log = shots.parent / ("play_%s.log" % label)
    with open(log, "w", encoding="utf-8") as f:
        r = subprocess.run(cmd, cwd=str(runtime), env=env, stdout=f, stderr=subprocess.STDOUT)
    if r.returncode:
        sys.exit("trace_compare: the play on %s failed (exit %d); its log is %s" % (runtime, r.returncode, log))
    print("played on %s: log %s" % (runtime, log), flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("trace", nargs="?")
    p.add_argument("--a")
    p.add_argument("--b")
    p.add_argument("--a-shots")
    p.add_argument("--b-shots")
    p.add_argument("--frames", type=int, default=12)
    p.add_argument("--from-round", type=int, default=2)
    p.add_argument("--max", type=float, default=0.001)
    p.add_argument("--out")
    a = p.parse_args()
    if a.a_shots and a.b_shots:
        sa, sb = Path(a.a_shots), Path(a.b_shots)
        out = check_out(a.out or sa.parent)
    elif a.trace and a.a and a.b:
        if a.frames < 3:
            sys.exit("trace_compare: --frames needs at least 3")
        out = check_out(a.out or "work/trace/compare")
        sa, sb = out / "a", out / "b"
        for folder, runtime, label in ((sa, a.a, "a"), (sb, a.b, "b")):
            play(runtime, Path(a.trace).resolve(), a.frames, folder, label)
    else:
        p.error("give TRACE with --a and --b, or --a-shots and --b-shots")
    out.mkdir(parents=True, exist_ok=True)
    ra, rb = rounds_in(sa), rounds_in(sb)
    common = sorted(set(ra) & set(rb))
    if len(common) < 2:
        sys.exit("trace_compare: fewer than two rounds have a picture on both sides (%s, %s)" % (sa, sb))
    worst, at = 0.0, 0
    print("round   difference")
    for k in common:
        d, img, w, h = compare(ra[k], rb[k])
        write_png(out / ("diff_round_%d.png" % k), w, h, img)
        judged = k >= a.from_round
        print("%5d   %.6f%s" % (k, d, "" if judged else "   (not judged: before --from-round)"))
        if judged and d > worst:
            worst, at = d, k
    ok = worst <= a.max
    print("%s: worst judged round %d at %.6f against the limit %.6f" % ("PASS" if ok else "FAIL", at, worst, a.max))
    print("RESULT rounds=%d worst=%.6f at=%d max=%g pass=%d" % (len(common), worst, at, a.max, int(ok)))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
