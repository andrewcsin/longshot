"""The node:* subset `longshot mod` runs mod-tools' JavaScript with (host/modtool/shim.js over host/modtool/natives.c, in
QuickJS-ng) behaves as Node's: tests/modtool_shim_fixture.js runs in both, Node and the game's (tests/modtool_build.py
builds it without the game), and their results must be the same. The fixtures: path (posix and win32: normalize,
dirname, basename, extname, join, relative, resolve, parse), Buffer (UTF-8 text, broken UTF-8, hex, base64, base64url,
the integer reads and writes, concat, compare, indexOf), fs (read, write, append, stat, readdir, mkdir, rename, copy, rm
and their errors' codes), zlib (Python's raw deflate, zlib and gzip data inflated, a round trip each, crc32) and
crypto's sha256; zstd (the zstd command's frames, with and without a dictionary, when it is there), the 64-bit, float and
readUIntLE/BE reads, a file opened and read in parts, and node:module's createRequire. The game's own deflate output must
inflate in Python's zlib to the same text. host.js's readLine (natives.c's, under the game) and isTTY, which `longshot
mod allow` asks with, give the same lines from a pipe in both.

Needs Node (skipped without it).

    python -I -B tests/test_modtool_shim.py [--cc gcc]
"""
import argparse
import gzip
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from modtool_build import build   # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / "tests" / "modtool_shim_fixture.js"
RUN_ALL_ARGS = ["--cc", "gcc"]
TEXT = ("Longshot's mod tools: " + "the quick brown fox jumps over the lazy dog. " * 40 + "日本語 😀\n")


READ_LINES = """import host from "./host.js";
export async function main() {
  const got = [host.readLine(), host.readLine(), host.readLine(), host.isTTY(0)];
  process.stdout.write(JSON.stringify(got) + "\\n");
  return 0;
}
"""


def node_exe():
    found = shutil.which("node")
    if found:
        return found
    mise = Path.home() / ".local/share/mise/installs/node"
    found = sorted(mise.glob("*/bin/node"), reverse=True) if mise.is_dir() else []
    return str(found[0]) if found else None


def fixtures(folder):
    folder.mkdir(parents=True)
    data = TEXT.encode("utf-8")
    (folder / "text.txt").write_bytes(data)
    c = zlib.compressobj(6, zlib.DEFLATED, -15)
    (folder / "raw.bin").write_bytes(c.compress(data) + c.flush())
    (folder / "zlib.bin").write_bytes(zlib.compress(data, 9))
    (folder / "gzip.bin").write_bytes(gzip.compress(data))
    zstd = shutil.which("zstd")
    if zstd:   # (zstd frames: one, two after each other, one with a raw dictionary)
        (folder / "dict.bin").write_bytes(b"the quick brown fox jumps over the lazy dog. " * 8)
        run = lambda *a: subprocess.run([zstd, "-q", "-c", *a], input=data, capture_output=True, check=True).stdout   # noqa: E731
        one = run()
        (folder / "zstd.bin").write_bytes(one)
        (folder / "zstd2.bin").write_bytes(one + run("-19"))
        (folder / "zstd-dict.bin").write_bytes(run("-D", str(folder / "dict.bin")))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    a = p.parse_args()
    node = node_exe()
    if not node:
        print("skip: no node: the shim is checked against Node itself")
        return 0
    with tempfile.TemporaryDirectory(prefix="shim-") as t:
        tmp = Path(t)
        exe, _ = build(a.cc, tmp / "build")
        # (an SDK of the test's own: its tools/lib/game-cli.js is the fixture, which `longshot mod` runs as it runs the tools)
        lib = tmp / "sdk" / "tools" / "lib"
        lib.mkdir(parents=True)
        shutil.copy(FIXTURE, lib / "game-cli.js")
        (tmp / "sdk" / "sdk.json").write_text("{}")
        fixtures(tmp / "game-run")
        fixtures(tmp / "node-run")
        env = {**os.environ, "LONGSHOT_SDK": str(tmp / "sdk")}
        g = subprocess.run([str(exe), "mod", str(tmp / "game-run")], capture_output=True, text=True, env=env, timeout=120)
        n = subprocess.run([node, "--input-type=module", "-e",
                            "const m = await import(process.argv[1]); process.exitCode = await m.main([process.argv[2]]);",
                            FIXTURE.as_uri(), str(tmp / "node-run")], capture_output=True, text=True, timeout=120)
        if g.returncode or n.returncode:
            print("FAIL: the fixture did not run: game %d %s / node %d %s" % (g.returncode, g.stderr[-2000:], n.returncode,
                                                                               n.stderr[-2000:]))
            return 1
        got, want = json.loads(g.stdout), json.loads(n.stdout)
        failures = []
        for key in sorted(set(got) | set(want)):
            if got.get(key) != want.get(key):
                failures.append(key)
                gv, wv = got.get(key), want.get(key)
                if isinstance(gv, list) and isinstance(wv, list) and len(gv) == len(wv):
                    for i, (x, y) in enumerate(zip(gv, wv)):
                        if x != y:
                            print("FAIL: %s[%d]: game %r, node %r" % (key, i, x, y))
                else:
                    print("FAIL: %s: game %r\n      node %r" % (key, gv, wv))
        made = (tmp / "game-run" / "made.raw").read_bytes()
        if zlib.decompress(made, -15).decode("utf-8") != TEXT:
            failures.append("the game's deflateRawSync output does not inflate to the text in Python's zlib")
            print("FAIL:", failures[-1])
        # (host.js's readLine and isTTY, `longshot mod allow`'s question: the game's natives.c readLine and Node's, the
        #  same lines from a pipe, its end said as null, no terminal)
        lib2 = tmp / "sdk2" / "tools" / "lib"
        lib2.mkdir(parents=True)
        for name in ("host.js", "host-game.js", "host-node.js"):
            shutil.copy(ROOT / "assets" / "modding" / "packages" / "mod-tools" / "lib" / name, lib2 / name)
        (lib2 / "game-cli.js").write_text(READ_LINES, encoding="utf-8")
        (tmp / "sdk2" / "sdk.json").write_text("{}")
        typed = "first line\r\nsecond 日本\n"
        g = subprocess.run([str(exe), "mod"], input=typed, capture_output=True, text=True, encoding="utf-8", timeout=60,
                           env={**os.environ, "LONGSHOT_SDK": str(tmp / "sdk2")})
        n = subprocess.run([node, "--input-type=module", "-e",
                            "const m = await import(process.argv[1]); process.exitCode = await m.main([]);",
                            (lib2 / "game-cli.js").as_uri()], input=typed, capture_output=True, text=True, encoding="utf-8",
                           timeout=60)
        want_lines = ["first line", "second 日本", None, False]
        for who, r in (("game", g), ("node", n)):
            got_lines = json.loads(r.stdout) if r.returncode == 0 and r.stdout.strip() else None
            if got_lines != want_lines:
                failures.append("host.readLine (%s): %r, want %r (%s)" % (who, got_lines, want_lines, r.stderr[-1000:]))
                print("FAIL:", failures[-1])
        if failures:
            return 1
    if "zstd" not in got:
        print("note: no zstd command: zlib.zstdDecompressSync was not compared")
    print("PASS: the game's node:* subset (path posix and win32, Buffer, fs, zlib, zstd, crypto, module) answers as Node "
          "does on the fixtures, and host.js's readLine and isTTY the same in both")
    return 0


if __name__ == "__main__":
    sys.exit(main())
