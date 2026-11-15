"""Under RX_VK_STREAM_GROW_OFF=1 a direct quad draw is not left out when the recording's stream is full: the triangles it is drawn
from are needed, and the stream grows for them; every other use of the stream keeps the switch's refusal. No game or GPU required.

A direct quad draw (NVN's quads, drawn as two triangles each) is drawn from triangles draw() writes into the recording's stream.
RX_VK_STREAM_GROW_OFF=1 keeps the stream from growing: with the stream full, stream_alloc refused the triangles and the draw was left
out (SKIP_HERE), on every driver. Runs tests/stream_needed_test.cpp, cut out of gpu/vk/vk_draw.cpp (RecordingRes, stream_insert ..
stream_alloc, draw()'s direct quad draw) and gpu/vk/vk_draw.h (DrawArgs), on a model of a recording and of the GPU:

- grow-off-full: the switch on and the stream full: two direct quad draws (one from its first vertex, one indexed by the game's
  16-bit indices) drawn, each from a stream made for its triangles, each quad as {v0, v1, v2, v0, v2, v3};
- others-refused: the switch on and the stream full: an upload refused as before, no stream made, the full stream logged;
- grow-on: the stream growing (the default): the quad draw drawn, uploads grow the stream as before;
- room: the switch on and room in the stream: drawn from it, no stream made;
- no-memory: the switch on, the stream full and no buffer to be made: the quad draw left out, nothing bound, the stream as it was.

And a source check of vk_draw.cpp: the direct quad draw asks stream_alloc for its triangles as needed; no other caller of
stream_alloc or stream_reserve does, and stream_next is reached from stream_reserve alone.

--source <tree> runs the same on another tree's gpu/vk (main before the fix: grow-off-full and the source check fail).

python -I -B tests/test_stream_needed.py --headers <Vulkan-Headers/include> [--cxx c++] [--source <tree>] [case ...]
"""
import argparse
import os
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]

ROOT = Path(__file__).resolve().parents[1]
CASES = ["grow-off-full", "others-refused", "grow-on", "room", "no-memory"]
DRAW = "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {"
QUADS = "if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {"
STREAM = ["bool stream_insert(", "bool stream_next(", "bool stream_reserve(", "uint64_t stream_alloc("]


def block(text, marker, start_at=0):
    """From marker to the brace closing the first one after it"""
    start = text.index(marker, start_at)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    return text[start:end]


def fixture(tree):
    vk = tree / "gpu" / "vk"
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    draw_h = (vk / "vk_draw.h").read_text(encoding="utf-8")
    body = block(draw, DRAW)
    if body.count(QUADS) != 1:
        raise SystemExit("draw(): the direct quad draw (%s) is not there once" % QUADS)
    parts = {
        "/* DRAWARGS */": block(draw_h, "struct DrawArgs {") + ";",
        "/* RES */": block(draw, "struct RecordingRes {") + ";",
        "/* STREAM */": "\n".join(block(draw, m) for m in STREAM),
        "/* QUADS */": block(body, QUADS),
    }
    text = (ROOT / "tests" / "stream_needed_test.cpp").read_text(encoding="utf-8")
    for key, value in parts.items():
        if text.count(key) != 1:
            raise SystemExit("stream_needed_test.cpp: %s is not there once" % key)
        text = text.replace(key, value)
    return text


def calls(text, name):
    """Each call of name in text (comments left out) but its definition: [(offset, [argument, ...])]"""
    found = []
    for m in re.finditer(r"(?<![\w.>])%s\(" % name, text):
        line = text[text.rfind("\n", 0, m.start()) + 1:m.start()]
        if re.fullmatch(r"\s*(bool|uint64_t)\s+", line):
            continue   # (its definition)
        at, depth, args, arg = m.end(), 1, [], m.end()
        while depth:
            ch = text[at]
            depth += (ch in "([{") - (ch in ")]}")
            if ch == "," and depth == 1:
                args.append(text[arg:at].strip())
                arg = at + 1
            at += 1
        args.append(text[arg:at - 1].strip())
        found.append((m.start(), args))
    return found


def source_check(tree):
    """What is wrong with the callers of stream_alloc, stream_reserve and stream_next in tree's vk_draw.cpp ([] when nothing)"""
    draw = re.sub(r"//[^\n]*", "", (tree / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8"))
    fn = draw.index(DRAW)
    quads_at = draw.index(QUADS, fn)
    quads = (quads_at, quads_at + len(block(draw, QUADS, fn)))
    plumbing = []   # (the stream functions themselves, which pass needed along)
    for m in STREAM:
        at = draw.index(m)
        plumbing.append((at, at + len(block(draw, m))))

    def inside(at, spans):
        return any(a <= at < b for a, b in spans)
    wrong = []
    asked = [args for at, args in calls(draw, "stream_alloc") if inside(at, [quads])]
    if asked != [["(uint64_t)quads * 6 * 4", "16", "true"]]:
        wrong.append("the direct quad draw does not ask stream_alloc for its triangles as needed: %s" % asked)
    for name in ("stream_alloc", "stream_reserve"):
        for at, args in calls(draw, name):
            if inside(at, [quads] + plumbing):
                continue
            if len(args) > 2 and args[2] != "false":
                line = draw.count("\n", 0, at) + 1
                wrong.append("%s(%s) at line %d (comments left out) asks as needed: only the direct quad draw does" %
                             (name, ", ".join(args), line))
    reached = [at for at, _ in calls(draw, "stream_next") if not inside(at, plumbing[2:3])]
    if reached or len(calls(draw, "stream_next")) != 1:
        wrong.append("stream_next is reached from somewhere other than stream_reserve, or not once from it")
    return wrong


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--cxx", default="c++")
    ap.add_argument("--headers", type=Path, required=True)
    ap.add_argument("--source", type=Path, default=ROOT, help="the tree whose gpu/vk is cut (default: this one)")
    ap.add_argument("cases", nargs="*", default=CASES)
    a = ap.parse_args()
    for c in a.cases:
        if c not in CASES:
            raise SystemExit("unknown case %s (%s)" % (c, ", ".join(CASES)))
    tree = a.source.resolve()
    failed = []
    with tempfile.TemporaryDirectory(prefix="stream-needed-") as tmp:
        cpp, exe = Path(tmp) / "stream_needed_test.cpp", Path(tmp) / "stream_needed_test.exe"
        cpp.write_text(fixture(tree), encoding="utf-8")
        # (RecordingRes keeps its c1 uploads in a FlatMap since main's #231: the cut tree's own gpu/vk/flat_map.h, as main's
        # test_draw_stream_visibility includes it)
        flat = tree / "gpu" / "vk" / "flat_map.h"
        cmd = [a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-missing-field-initializers", "-I", str(a.headers),
               *(["-include", str(flat)] if flat.exists() else []), str(cpp), "-o", str(exe)]
        if subprocess.run(cmd).returncode != 0:
            raise SystemExit("stream_needed_test.cpp did not build against %s" % tree)
        env = {k: v for k, v in os.environ.items() if not k.startswith("RX_VK_")}
        for c in a.cases:
            r = subprocess.run([str(exe), c], capture_output=True, text=True, env=env, timeout=60)
            print(r.stdout, end="")
            if r.returncode != 0 or not r.stdout.startswith("PASS"):
                failed.append(c)
    for why in source_check(tree):
        print("FAIL source:", why)
        failed.append("source")
    if failed:
        raise SystemExit("FAIL: %s (%s)" % (", ".join(failed), tree))
    print("ALL PASS: a direct quad draw's triangles grow a full stream under RX_VK_STREAM_GROW_OFF, nothing else does (%d cases and "
          "the source check)" % len(a.cases))


if __name__ == "__main__":
    main()
