# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/trace_compare.py: the difference of two plays of a trace, round by round, with no game.

Writes pictures as the renderer's shots are (8-bit RGB PNGs), in two folders, and runs the script over them: the same
pictures pass with difference 0; one round that differs by a known amount reports exactly that measure (the mean absolute
difference of the RGB bytes over 255) and fails past --max; a round before --from-round is shown and not judged; a
difference image is written for each round; a folder outside the repository is accepted and one inside it (not under work/)
is refused; two sizes are an error.

python -I -B tests/test_trace_compare.py
"""
import subprocess
import sys
import tempfile
import zlib
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "scripts/trace_compare.py"


def png(path, w, h, fill):
    def chunk(k, b):
        return struct.pack(">I", len(b)) + k + b + struct.pack(">I", zlib.crc32(k + b))
    rows = b"".join(b"\0" + bytes(c for x in range(w) for c in fill(x, y)) for y in range(h))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def run(*args):
    return subprocess.run([sys.executable, "-I", str(SCRIPT)] + list(args), capture_output=True, text=True)


def main():
    with tempfile.TemporaryDirectory() as tmp:
        t = Path(tmp)
        (t / "a").mkdir(), (t / "b").mkdir()
        base = lambda x, y: (x * 10 % 256, y * 10 % 256, 40)
        for k in range(1, 5):
            png(t / "a" / ("vk_%06d.png" % k), 8, 6, base)
            if k == 3:   # round 3 of b: every green byte 5 higher: 5 / 3 bytes per pixel / 255
                png(t / "b" / ("vk_%06d.png" % k), 8, 6, lambda x, y: (x * 10 % 256, y * 10 % 256 + 5, 40))
            elif k == 1:   # round 1: very different, but before --from-round
                png(t / "b" / ("vk_%06d.png" % k), 8, 6, lambda x, y: (255, 0, 0))
            else:
                png(t / "b" / ("vk_%06d.png" % k), 8, 6, base)
        r = run("--a-shots", str(t / "a"), "--b-shots", str(t / "b"), "--out", str(t / "out"), "--from-round", "2", "--max", "0.01")
        want = 5 / 3 / 255
        if r.returncode != 0 or "worst judged round 3 at %.6f" % want not in r.stdout or "RESULT rounds=4" not in r.stdout:
            raise SystemExit("FAIL: the difference of round 3 is not reported as %.6f\n%s%s" % (want, r.stdout, r.stderr))
        if "(not judged" not in r.stdout:
            raise SystemExit("FAIL: round 1 is not shown as before --from-round\n" + r.stdout)
        if not all((t / "out" / ("diff_round_%d.png" % k)).is_file() for k in range(1, 5)):
            raise SystemExit("FAIL: a round has no difference image")
        r = run("--a-shots", str(t / "a"), "--b-shots", str(t / "b"), "--out", str(t / "out"), "--from-round", "2", "--max", "0.001")
        if r.returncode != 1 or "pass=0" not in r.stdout:
            raise SystemExit("FAIL: a round past --max does not fail\n" + r.stdout)
        r = run("--a-shots", str(t / "a"), "--b-shots", str(t / "a"), "--out", str(t / "out2"), "--max", "0")
        if r.returncode != 0 or "worst=0.000000" not in r.stdout:
            raise SystemExit("FAIL: the same pictures do not pass with 0\n" + r.stdout)
        png(t / "b" / "vk_000004.png", 9, 6, base)
        r = run("--a-shots", str(t / "a"), "--b-shots", str(t / "b"), "--out", str(t / "out3"))
        if r.returncode == 0 or "9x6" not in r.stderr + r.stdout:
            raise SystemExit("FAIL: two sizes are not an error")
    inside = ROOT / "tests" / "trace_compare_out_must_be_refused"
    r = run("--a-shots", str(ROOT), "--b-shots", str(ROOT), "--out", str(inside))
    if r.returncode == 0 or "inside the repository" not in r.stderr:
        raise SystemExit("FAIL: an --out inside the repository is not refused\n" + r.stderr)
    print("PASS: trace_compare reports each round's difference, judges from --from-round, writes difference images")


if __name__ == "__main__":
    main()
