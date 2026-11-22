"""The mods' world layer, <World billboard metres> and upscale recipes (Modding API M10: gfx.world of longshot/gfx,
assets/modding/docs/world.md; assets/modding/docs/ui.md World; assets/modding/docs/textures.md#upscale-recipes), game-free:

  - the host's half (host/modapi/gfx_world.c) in the real runtime (tests/modrt_test.c, as tests/test_modrt.py builds it):
    with no shape made nothing is published; lines, boxes, circles and billboards checked (points, colours, widths,
    sizes, distances, a text's bytes, an image's path, both an image and a text), each refusal an ArgumentError saying why;
    the caps (2,000 shapes, 16,384 primitives a mod) a LimitError; the frame's list as the renderer takes it (a box its 12
    edges, a circle its 48, the styles' defaults, a text and its background, an image waiting until it is decoded, then
    named with its size); a shape that follows an actor at the actor's place each frame and left out once it is gone;
    moveTo, setPoints, setStyle, setText, setVisible, release, StaleHandleError after it; the mod's stop emptying the list;
    a new list only when something changed;
  - the renderer's math (gpu/vk/world_layer.h, tests/world_layer_test.cpp): projection with the jitter taken out, near
    clipping, lines as wide on the screen near as far, billboards facing the camera and scaled by distance (or in pixels),
    the distance fade, the depth test and its modes, text layout, the list made into quads grouped by texture;
  - upscale recipes (host/modapi/recipes.c): a good one taken with its defaults and its key, every bad field refused with
    its reason, the patterns matching names and <file>/<name> paths in any case;
  - World billboard and metres (host/modapi/ui.c): the props taken, metres turned into the height on the screen at the
    point through the view, the snapshot's version moved on; the renderer scaling the root about its point
    (gpu/vk/modui_layout.cpp world_scale);
  - World roots with occlude "depth": the value taken, the point and metres in the snapshot; their labels drawn into an
    atlas by the overlays before the window's pass and by the world layer after its shapes, nothing with none (one relaxed
    load), the atlas let go past the timeline; not tested at their point while drawn in the scene (the math and the atlas's
    cells: tests/world_layer_test.cpp);
  - the wiring, in the source: the world layer drawn at upscale_written before the screen effects after the upscale, on
    every path that writes the picture (the gate of upscale_picture and the stub's); the scene camera kept for it; nothing
    of it with no list (one relaxed load: world_layer_any; the poll one host call); no wait on the GPU in it; the shaders'
    headers made from their sources; its switch's row; MkwVkHost's two functions last, in rx_backend.c's table too.

    python -I tests/test_gfx_world.py [--cc gcc] [--cxx c++] [--glslang glslangValidator]
"""
import argparse
import hashlib
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_modrt as modrt  # noqa: E402 (the runtime's build and driver)
from srccut import block  # noqa: E402

def png_2x1():
    """A 2 x 1 RGBA PNG (a billboard's image: the host decodes it, host/png_decode.c)"""
    rows = b"\0" + bytes([255, 0, 0, 255, 0, 0, 255, 255])

    def chunk(kind, body):
        return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


HOST_MAIN = r"""
import gfx from "longshot/gfx";
import { list } from "longshot/actors";
import { StaleHandleError } from "longshot";   // (LimitError: API_IMPORTS has it)
const say = (s) => log.info(s);
const tryit = (what, fn) => { try { fn(); say("taken " + what); } catch (err) { say("refused " + what + " " + err.name + ": " + err.message); } };
let line, box, ring, text, img, square, follower;
game.update.on((f) => {
  if (f.frame === 1) say("nothing yet");
  if (f.frame === 2) {
    line = gfx.world.line({ x: 0, y: 0, z: 0 }, { x: 1, y: 2, z: 3 });
    box = gfx.world.box({ x: -1, y: 0, z: -1 }, { x: 1, y: 2, z: 1 }, { color: "#ff000080", width: 3, occlude: "fade", maxDistance: 100, fade: 10 });
    ring = gfx.world.circle({ x: 5, y: 0, z: 5 }, 2, { occlude: "none" });
    text = gfx.world.billboard({ x: 0, y: 2, z: 0 }, { text: "Hi", size: 0.25, background: "#00000080", color: "#ffe680" });
    img = gfx.world.billboard({ x: 1, y: 2, z: 0 }, { image: "icons/pin.png", pixels: 48 });
    square = gfx.world.billboard({ x: 2, y: 2, z: 0 });
    say("made " + Object.isFrozen(line) + " " + (line[Symbol.dispose] === line.release));
    const p = { x: 0, y: 0, z: 0 };
    tryit("far", () => gfx.world.line(p, { x: 1e6, y: 0, z: 0 }));
    tryit("nan", () => gfx.world.line(p, { x: NaN, y: 0, z: 0 }));
    tryit("color", () => gfx.world.line(p, p, { color: "red" }));
    tryit("width", () => gfx.world.line(p, p, { width: 40 }));
    tryit("occlude", () => gfx.world.line(p, p, { occlude: "sometimes" }));
    tryit("distance", () => gfx.world.line(p, p, { maxDistance: 0.5 }));
    tryit("fade", () => gfx.world.line(p, p, { maxDistance: 10, fade: 20 }));
    tryit("field", () => gfx.world.line(p, p, { colour: "#ffffff" }));
    tryit("box", () => gfx.world.box({ x: 1, y: 0, z: 0 }, { x: 0, y: 1, z: 1 }));
    tryit("radius", () => gfx.world.circle(p, 0));
    tryit("both", () => gfx.world.billboard(p, { text: "a", image: "icons/pin.png" }));
    tryit("sizes", () => gfx.world.billboard(p, { size: 1, pixels: 10 }));
    tryit("size", () => gfx.world.billboard(p, { size: 100 }));
    tryit("long", () => gfx.world.billboard(p, { text: "x".repeat(129) }));
    tryit("path", () => gfx.world.billboard(p, { image: "../up.png" }));
    tryit("background", () => gfx.world.billboard(p, { background: "#000000" }));
    tryit("bbwidth", () => square.setStyle({ width: 2 }));
    tryit("settext", () => line.setText("x"));
    tryit("setpoints", () => ring.setPoints(p, p));
  }
  if (f.frame === 4) {
    line.moveTo({ x: 10, y: 0, z: 0 });
    box.setPoints({ x: 0, y: 0, z: 0 }, { x: 2, y: 2, z: 2 });
    text.setText("Hello");
    ring.setVisible(false);
    square.setStyle({ color: "#00ff00" });
    const a = list({ typePrefix: "Enemy_" })[0];
    follower = gfx.world.line({ x: 0, y: 0, z: 0 }, { x: 0, y: 1, z: 0 });
    follower.follow(a.actor);
    say("following " + a.type);
  }
  if (f.frame === 7) {
    follower.release();
    follower.release();
    try { follower.moveTo({ x: 0, y: 0, z: 0 }); } catch (err) { say("released " + (err instanceof StaleHandleError)); }
    let made = 0;
    try { for (;;) { gfx.world.circle({ x: 0, y: 0, z: 0 }, 1); made++; } } catch (err) { say("limit " + err.name + " at " + made); }
  }
});
"""

RECIPES = [
    ("u/good", {"upscale": {"model": {"url": "https://models.example.org/x/4x.onnx", "sha256": "ab" * 32, "format": "onnx"},
                            "scale": 4, "textures": ["*_Alb", "Tex/Grass*"]}}),
    ("u/set", {"renderTargets": {"sunShadow": 2},
               "upscale": {"model": {"url": "https://m.example.org/a.safetensors", "sha256": "cd" * 32, "format": "safetensors"},
                           "scale": 2, "textures": ["UI/*"], "settings": {"tile": 512, "overlap": 32, "alpha": "keep"}}}),
    ("u/http", {"upscale": {"model": {"url": "http://m.example.org/a.onnx", "sha256": "ab" * 32, "format": "onnx"},
                            "scale": 4, "textures": ["*"]}}),
    ("u/user", {"upscale": {"model": {"url": "https://me:pw@m.example.org/a.onnx", "sha256": "ab" * 32, "format": "onnx"},
                            "scale": 4, "textures": ["*"]}}),
    ("u/sha", {"upscale": {"model": {"url": "https://m.example.org/a.onnx", "sha256": "AB" * 32, "format": "onnx"},
                           "scale": 4, "textures": ["*"]}}),
    ("u/pickle", {"upscale": {"model": {"url": "https://m.example.org/a.pth", "sha256": "ab" * 32, "format": "pth"},
                              "scale": 4, "textures": ["*"]}}),
    ("u/scale", {"upscale": {"model": {"url": "https://m.example.org/a.onnx", "sha256": "ab" * 32, "format": "onnx"},
                             "scale": 8, "textures": ["*"]}}),
    ("u/pattern", {"upscale": {"model": {"url": "https://m.example.org/a.onnx", "sha256": "ab" * 32, "format": "onnx"},
                               "scale": 4, "textures": ["../secret"]}}),
    ("u/setting", {"upscale": {"model": {"url": "https://m.example.org/a.onnx", "sha256": "ab" * 32, "format": "onnx"},
                               "scale": 4, "textures": ["*"], "settings": {"denoise": 1}}}),
    ("u/empty", {}),
]


def check_host(cc, tmp, c):
    exe = modrt.build(cc, tmp)
    root = modrt.write_mod(tmp / "w", HOST_MAIN)
    (root / "icons").mkdir()
    (root / "icons" / "pin.png").write_bytes(png_2x1())
    lines = modrt.drive(exe, ["wl", "grant state.read gfx.world actors.read", "actor 0x1000 Enemy_Octorok 8 8 4 0 -2",
                              "run local/w %s main.js" % root, "frames 1", "wl", "frames 1", "wl", "imgsettle", "frames 1",
                              "wl", "frames 1", "wl", "frames 1", "wl", "actor 0x1000 Enemy_Octorok 8 8 6 0 -2", "frames 1", "wl",
                              "actorgone 0x1000", "frames 1", "wl", "frames 1", "wl", "stopall", "frames 1", "wl"])
    said = modrt.mod_lines(lines, "local/w")
    text = "\n".join(lines)
    c.eq("host: with no shape made, nothing is published", lines[0] if lines else None, "wl none")
    first_list = next((i for i, l in enumerate(lines) if l.startswith("wl serial ")), len(lines))
    c.true("host: still nothing after a frame with no shape (the mod running, no shape made)",
           lines[:first_list].count("wl none") == 2, text)
    c.true("host: a shape is a frozen handle, its dispose its release", "made true true" in said, "\n".join(said))
    for what, part in (("far", "within 100000 of the world's origin"), ("nan", "not a finite number"),
                       ("color", 'is a colour "#rrggbb" or "#rrggbbaa"'), ("width", "style.width is from 0.5 to 16"),
                       ("occlude", "occlude"), ("distance", "maxDistance is from 1 to 2000"),
                       ("fade", "fade is from 0 to maxDistance (10 metres)"), ("field", "does not have in API"),
                       ("box", "a box's min is not more than its max"), ("radius", "radius is more than 0"),
                       ("both", "an image or a text, not both"), ("sizes", "in metres (size) or on the screen (pixels)"),
                       ("size", "options.size is from 0.02 to 50"), ("long", "at most 128 bytes"),
                       ("path", "options.image:"), ("background", "this billboard has no text"),
                       ("bbwidth", "a billboard's size is its options' size or pixels"),
                       ("settext", "setText is a text billboard's"), ("setpoints", "a circle has one point: moveTo(at)")):
        got = next((l for l in said if l.startswith("refused " + what + " ")), "")
        c.true("host: %s refused with ArgumentError, saying why" % what, "ArgumentError" in got and part in got,
               got or "\n".join(said))
    c.eq("host: nothing else taken", [l for l in said if l.startswith("taken ")], [])
    # the lists, in order: each "wl serial ..." line ends a list
    lists, cur = [], []
    for l in lines:
        if l.startswith(("wi ", "wimg ")):
            cur.append(l)
        elif l.startswith("wl serial "):   # (a list taken anew: " new"; the same one held again is not counted twice)
            if l.endswith(" new"):
                lists.append((l, cur))
            cur = []
        elif l == "wl none":
            cur = []
    c.true("host: lists published once shapes are made", len(lists) >= 5, text)
    if len(lists) < 5:
        return
    head, items = lists[0]
    kinds = [int(l.split()[3]) for l in items if l.startswith("wi ")]
    # (line 1, box 12, circle 48, text 1, square 1; the image waits for its decoding)
    c.eq("host: the first list: a line, a box's 12 edges, a circle's 48, a text and a square; the image not yet",
         kinds, [1] + [1] * 12 + [1] * 48 + [3, 2])
    first = items[0]
    c.true("host: a line's ends and the style's defaults (#ffcc00, 2 px, hidden, 60 m, a fifth to fade)",
           "kind 1 occ 0 px 0 color ffcc00ff bg 00000000 a 0.000 0.000 0.000 b 1.000 2.000 3.000 size 2 far 60 fade 12" in first,
           first)
    c.true("host: a box's edges in its style", all("color ff000080" in l and "occ 1" in l and "size 3" in l and
                                                   "far 100 fade 10" in l for l in items[1:13]), "\n".join(items[1:13]))
    edges = set()
    for l in items[1:13]:
        nums = l.split()
        a, b = tuple(nums[nums.index("a") + 1:nums.index("a") + 4]), tuple(nums[nums.index("b") + 1:nums.index("b") + 4])
        edges.add(tuple(sorted((a, b))))
    c.eq("host: a box's 12 edges, each different", len(edges), 12)
    ring = [l for l in items[13:61]]
    c.true("host: a circle lies flat around its centre, at its radius", all(" occ 2 " in l for l in ring) and
           all(abs(((float(l.split()[l.split().index("a") + 1]) - 5) ** 2 + (float(l.split()[l.split().index("a") + 3]) - 5) ** 2)
                   ** 0.5 - 2) < 1e-3 and float(l.split()[l.split().index("a") + 2]) == 0 for l in ring), "\n".join(ring[:3]))
    c.true("host: a text, its colour, background and size", "kind 3 occ 0 px 0 color ffe680ff bg 00000080" in items[61] and
           "size 0.25" in items[61] and items[61].endswith("text Hi"), items[61])
    c.true("host: a square billboard, white, half a metre", "kind 2 occ 0 px 0 color ffffffff" in items[62] and
           "size 0.5" in items[62] and "image 0" in items[62], items[62])
    # the image ready (imgsettle, then a frame)
    with_img = next(((h, it) for h, it in lists if any(" kind 2 " in l and "image 1" in l for l in it)), None)
    c.true("host: an image billboard once its PNG is decoded, in pixels, the list naming the image and its size",
           with_img is not None and any("px 1" in l and "size 48" in l for l in with_img[1] if "image 1" in l) and
           any(l.startswith("wimg 0 state 1 2x1") for l in with_img[1]), text)
    changed = next((it for h, it in lists if any("text Hello" in l for l in it)), None)
    c.true("host: moveTo keeps a line's shape; setPoints, setText, setStyle; a hidden circle is left out",
           changed is not None and any("a 10.000 0.000 0.000 b 11.000 2.000 3.000" in l for l in changed) and
           sum(1 for l in changed if " occ 2 " in l) == 0 and any("color 00ff00ff" in l for l in changed), text)
    followed = [it for h, it in lists if any("a 4.000 0.000 -2.000 b 4.000 1.000 -2.000" in l for l in it)]
    moved = [it for h, it in lists if any("a 6.000 0.000 -2.000 b 6.000 1.000 -2.000" in l for l in it)]
    c.true("host: a shape that follows an actor at its place, and moved with it with no call", "following Enemy_Octorok" in said
           and followed and moved, text)
    c.true("host: StaleHandleError after release; a second release does nothing", "released true" in said, "\n".join(said))
    limit = next((l for l in said if l.startswith("limit ")), "")
    c.true("host: past 16,384 primitives a mod, a LimitError", limit.startswith("limit LimitError at "), limit)
    c.eq("host: the mod's stop empties the list", lines[-1] if lines else None, lists[-1][0])
    c.true("host: the last list is empty", lists[-1][0].split()[4] == "0", lists[-1][0])
    serials = [int(h.split()[2]) for h, _ in lists]
    c.true("host: each list a new serial", serials == sorted(serials) and len(set(serials)) == len(serials), repr(serials))
    c.true("host: its line says what is drawn", "mods: gfx world: " in text, text)


def check_recipes(cc, tmp, c):
    exe = modrt.build(cc, tmp)
    cmds = []
    for mod, recipe in RECIPES:
        f = tmp / ("%s.json" % mod.replace("/", "-"))
        f.write_text(json.dumps(recipe), encoding="utf-8")
        cmds.append("recipe %s %s" % (mod, f))
    cmds += ["upscale u/good Tex/Grass_A_Alb.bntx.zs Grass_A_Alb Tex/Rock.bntx.zs Rock_B_Nrm Tex/Rock.bntx.zs ROCK_alb "
             "UI/Grass.bntx.zs Grass", "upscale u/set UI/Other.bntx.zs Name Tex/Grass.bntx.zs Grass", "upscale u/http"]
    lines = modrt.drive(exe, cmds)
    text = "\n".join(lines)
    taken = [l for l in lines if l.startswith("recipe taken ")]
    c.eq("recipes: an upscale counts as taken; the bad ones are not", taken,
         ["recipe taken 1", "recipe taken 2"] + ["recipe taken 0"] * 8)
    up = [l for l in lines if l.startswith("upscale ")]
    c.true("recipes: a good one with its defaults (tile 256, overlap 16, alpha separate) and its key",
           re.match(r"upscale https://models\.example\.org/x/4x\.onnx (ab){32} onnx scale 4 tile 256 overlap 16 alpha separate "
                    r"patterns 2 key [0-9a-f]{16}$", up[0]) is not None if up else False, "\n".join(up))
    c.true("recipes: its settings taken", len(up) > 1 and "scale 2 tile 512 overlap 32 alpha keep patterns 1" in up[1],
           "\n".join(up))
    c.true("recipes: a refused one has none", len(up) > 2 and up[2] == "upscale none", "\n".join(up))
    keys = [l.split()[-1] for l in up[:2]]
    c.true("recipes: two recipes, two keys", len(set(keys)) == 2, repr(keys))
    m = {(l.split()[1], l.split()[2]): l.split()[3] for l in lines if l.startswith("upmatch ")}
    c.eq("recipes: a pattern names a texture by its name, or by <file>/<name> with a '/', in any case", m, {
        ("Tex/Grass_A_Alb.bntx.zs", "Grass_A_Alb"): "1", ("Tex/Rock.bntx.zs", "Rock_B_Nrm"): "0",
        ("Tex/Rock.bntx.zs", "ROCK_alb"): "1", ("UI/Grass.bntx.zs", "Grass"): "0", ("UI/Other.bntx.zs", "Name"): "1",
        ("Tex/Grass.bntx.zs", "Grass"): "0"})
    for why in ("upscale.model.url is a https address", "upscale.model.sha256 is the model file's SHA-256",
                "never a format that can carry code", "upscale.scale is 2, 3 or 4", '"../secret" is no pattern',
                'upscale.settings has no field "denoise"', "has neither renderTargets nor upscale"):
        c.true("recipes: the log says " + why, why in text, text)
    c.true("recipes: a credential in the address is refused",
           sum(1 for l in lines if "upscale.model.url is a https address" in l) == 2, text)


def check_math(cxx, tmp, c):
    exe = tmp / "world_layer_test"
    r = subprocess.run([cxx, "-std=c++17", "-O0", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "world_layer_test.cpp"),
                        "-o", str(exe)], capture_output=True, text=True, timeout=120)
    if r.returncode:
        c.true("math: tests/world_layer_test.cpp compiles", False, r.stdout + r.stderr)
        return
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    c.true("math: tests/world_layer_test.cpp passes", r.returncode == 0, r.stdout + r.stderr)


def check_headers(glslang, tmp, c):
    """With glslang: each world layer shader header is its source compiled now"""
    vk = ROOT / "gpu/vk/shaders"
    for src, header, vn in (("world.vert", "world_vert_spv.h", "WORLD_VERT_SPV"), ("world.frag", "world_frag_spv.h", "WORLD_FRAG_SPV")):
        digest = hashlib.sha256((vk / src).read_bytes()).hexdigest()
        first = (vk / header).read_text(encoding="utf-8").splitlines()[0]
        c.true("shaders: %s is made from %s as it is" % (header, src), digest in first, first)
        if not glslang:
            continue
        out = tmp / header
        subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", "--vn", vn, "-o", str(out), str(vk / src)], check=True,
                       capture_output=True)
        want = "".join((vk / header).read_text(encoding="utf-8").splitlines(True)[1:])
        c.true("shaders: %s is %s compiled now" % (header, src), out.read_text(encoding="utf-8") == want)


def check_wiring(c):
    vk = ROOT / "gpu/vk"
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    written = block(draw, "static void upscale_written(VkCommandBuffer cmd, Texture* picture, uint32_t level, bool mods = true) {")
    c.true("renderer: the world layer is drawn on the upscale's picture before the effects after it, then frame "
           "generation's copy", written.index("world_layer_run(cmd, picture)") < written.index("fx_run(cmd, MKWVK_FX_AFTER_UPSCALE")
           < written.index("framegen_hud_before"), written)
    c.true("renderer: world_layer_any() asked first there (one relaxed load)", "world_layer_any() && world_layer_run(" in written,
           written)
    picture = block(draw, "static Texture* upscale_picture(")
    c.true("renderer: the upscale's picture is looked for with a world layer to draw",
           "!fsr3fi::frames_wanted() && !fx_any() && !world_layer_any()" in picture, picture[:400])
    c.true("renderer: the stub's path too (the mods' parts where its format takes them)",
           "upscale_written(cmd, stub_picture, 0, temporal_colour_pair(stub_picture->format, stub_picture->format))" in draw)
    layer = (vk / "vk_world_layer.cpp").read_text(encoding="utf-8")
    run = block(layer, "bool world_layer_run(VkCommandBuffer cmd, Texture* picture) {")
    c.true("renderer: world_layer_run returns on one relaxed load with nothing to draw",
           run[run.index("{") + 1:].lstrip().startswith("if (!any_on.load(std::memory_order_relaxed)) return false;"), run[:200])
    for wait in ("vkWaitForFences", "vkWaitSemaphores", "vkQueueWaitIdle", "vkDeviceWaitIdle", "vk_timeline_wait"):
        c.true("renderer: the world layer never waits on the GPU (%s)" % wait, wait not in layer)
    poll = block(layer, "void world_layer_poll() {")
    c.true("renderer: the poll asks the host once and returns while no list was ever taken (nor a labels' atlas made)",
           "if (!l && !polled.load(std::memory_order_relaxed) && !labels_made.load(std::memory_order_relaxed)) return;" in poll,
           poll)
    c.true("renderer: a list held is given back when a newer one is taken", "if (s.held) host->world_give(s.held);" in poll, poll)
    c.true("renderer: stream_copy for the quads and the uploads (the recording's stream, flushed with it)",
           "stream_copy(s.quads.data()" in run and "stream_copy(pixels, bytes)" in layer)
    c.true("renderer: the scene's camera from the temporal chain", "temporal_world_scene(sc)" in run)
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    present = block(replay, "void do_present(const nvn_tex* t, const int crop[4]")
    c.true("renderer: polled once a present, beside the effects", present.index("fx_poll();") < present.index("world_layer_poll();"),
           present[:600])
    temporal = (vk / "vk_temporal.cpp").read_text(encoding="utf-8")
    note = block(temporal, "void temporal_note_scene_draw(")
    c.true("renderer: the scene's camera is kept for the world layer with no engine", "!world_layer_any()" in note)
    scene = block(temporal, "bool temporal_world_scene(TemporalScene& out) {")
    c.true("renderer: temporal_world_scene is one load without a layer, and refuses a destroyed depth",
           scene[scene.index("{") + 1:].lstrip().startswith("if (!world_layer_any()) return false;") and
           "c.depth_gen != texture_destroy_generation()" in scene, scene)
    # (the world layer draws on the picture after the upscale wrote it (upscale_written), so after an upscaler took the
    # frame's camera: DLSS, FSR, XeSS and Off's stretch each set s.cam.valid = false as they draw. A World root of occlude
    # "depth" was then never drawn while one of them drew the upscale, "no 3D scene this frame" in the log; only the game's
    # own network left the camera to it. So the camera it reads is one no upscaler takes, kept with the frame's)
    read = re.search(r"const Camera& c = s\.(\w+);", scene)
    taken = set(re.findall(r"\bs\.(\w+)\.valid = false", temporal))
    c.true("renderer: temporal_world_scene reads a camera no upscaler takes before the world layer draws (%s; taken: %s)"
           % (read.group(1) if read else "?", ", ".join(sorted(taken))), read is not None and read.group(1) not in taken, scene)
    c.true("renderer: that camera is the frame's scene camera, kept as temporal_note_scene_draw takes it",
           read is not None and re.search(r"\bs\.%s = k;" % read.group(1), note) is not None, note)
    vert =(vk / "shaders/world.vert").read_text(encoding="utf-8")
    frag = (vk / "shaders/world.frag").read_text(encoding="utf-8")
    c.true("shaders: the near plane, the bias and the fade's third as world_layer.h's",
           "const float kNear = 0.05;" in vert and "return 0.05 + 0.004 * dist;" in frag and "1.0 / 3.0" in frag)
    rows = (vk / "switches.def").read_text(encoding="utf-8")
    c.true("switches: RX_VK_WORLD has a row", "SW(RX_VK_WORLD, " in rows)
    api = (vk / "vk_api.h").read_text(encoding="utf-8")
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    # (version 46's five, the Mods tab's snapshot and its edits by id, come after them: last in MkwVkHost)
    c.eq("vk_api.h: the world layer's two functions in MkwVkHost, then version 46's five", re.findall(r"\(\*(\w+)\)", host)[-7:],
         ["world_take", "world_give"] + ["mods_snapshot", "mod_edit_id", "mod_setting_set_id", "mod_permission_set_id", "mod_restart_id"])
    av = re.search(r"#define MKWVK_API_VERSION (\d+)", api)
    c.true("vk_api.h: MKWVK_API_VERSION 37 or later (37 brought world_take and world_give)", av is not None and
           int(av.group(1)) >= 37)
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    c.eq("host/rx_backend.c: vk_host has them, then version 46's five, last", names[-7:],
         ["modrt_world_take", "modrt_world_give"] + ["hos_mods_snapshot", "hos_mod_edit_id", "hos_mod_setting_set_id", "hos_mod_permission_set_id", "hos_mod_restart_id"])
    gw = (ROOT / "host/modapi/gfx_world.c").read_text(encoding="utf-8")
    take = block(gw, "const MkwVkWorldList *modrt_world_take(uint64_t have) {")
    c.true("host: world_take is one relaxed load while nothing was published",
           take[take.index("{") + 1:].lstrip().startswith("if (!__atomic_load_n(&latest, __ATOMIC_ACQUIRE)) return NULL;"), take)
    end = block(gw, "void modrt_world_frame_end(void) {")
    c.true("host: the frame's end is a load with no shape ever made", "if (!ever || !needed()) return;" in end, end[:300])
    loader = (ROOT / "host/modapi/loader.c").read_text(encoding="utf-8")
    upd = block(loader, "static void on_update(void *user, uint64_t frame) {")
    c.true("host: the list is made after the UI's frame end (its images settled)", upd.count("modrt_world_frame_end();") == 2 and
           upd.rindex("modui_frame_end();") < upd.rindex("modrt_world_frame_end();"), upd[-600:])
    runtime = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    c.true("host: a mod's stop takes its shapes", "modrt_world_gone(m);" in block(runtime, "void modrt_destroy(ModRt *m) {"))
    services = (ROOT / "host/modapi/services.c").read_text(encoding="utf-8")
    c.true("host: has(\"gfx.world\") is true (the host's own list)", "case LSAPI_FEATURE_GFX_WORLD:" in services)
    # World billboard and metres
    ui = (ROOT / "host/modapi/ui.c").read_text(encoding="utf-8")
    c.true("ui: World takes billboard and metres", '[P_BILLBOARD] = {"billboard", K_BOOL' in ui and
           '[P_METRES] = {"metres", K_NUM' in ui)
    resolve = block(ui, "static int world_resolve(void) {")
    c.true("ui: metres become the height on the screen at the point, through the view",
           "metres_px = (float)(metres * pr.px_per_metre)" in resolve, resolve[:400])
    snapshot = (vk / "modui_snapshot.h").read_text(encoding="utf-8")
    sv = re.search(r"#define MKWVK_UI_SNAPSHOT_VERSION (\d+)", snapshot)
    c.true("ui: the snapshot's version moved on for billboard and metres_px", sv is not None and int(sv.group(1)) >= 5 and
           "float metres_px;" in snapshot)
    modui = (vk / "vk_modui.cpp").read_text(encoding="utf-8")
    c.true("ui: the renderer scales a World root with metres about its point", "modui::world_scale(sf.metres_px, h)" in modui)
    camera = (ROOT / "host/modapi/camera.c").read_text(encoding="utf-8")
    c.true("ui: px_per_metre from the view's field of view", "out->px_per_metre = vh / (2.0 * d * pv.tan_half);" in camera)
    check_scene_labels(c, layer, run, poll, ui, snapshot, modui)
    mods = (ROOT / "host/mods.c").read_text(encoding="utf-8")
    c.true("recipes: read before the texture packs (an upscale's job is theirs)",
           mods.index("modrt_recipes_start(ids, n);") < mods.index("hos_texture_packs_start(game_dir, cache_dir, ids, n);"))


def check_scene_labels(c, layer, run, poll, ui, snapshot, modui):
    """World roots with occlude "depth": drawn in the scene by the world layer from an atlas the overlays draw into"""
    vk = ROOT / "gpu/vk"
    c.true("ui: occlude takes \"depth\" (MKWVK_UI_OCCLUDE_DEPTH, the fourth)",
           'occlude_names[] = {"hide", "fade", "none", "depth", NULL}' in ui and
           "MKWVK_UI_OCCLUDE_HIDE, MKWVK_UI_OCCLUDE_FADE, MKWVK_UI_OCCLUDE_NONE, MKWVK_UI_OCCLUDE_DEPTH" in snapshot)
    sv = re.search(r"#define MKWVK_UI_SNAPSHOT_VERSION (\d+)", snapshot)
    c.true("ui: the snapshot's version moved on for a World root's point and metres", sv is not None and int(sv.group(1)) >= 7
           and "float point[3];" in snapshot and "float metres;" in snapshot)
    resolve = block(ui, "static int world_resolve(void) {")
    c.true("ui: the point is at plus offset as projected, 0 while hidden", "mt->point[k] = vis ? (float)w[k] : 0.0f;" in resolve)
    publish = block(layer, "void world_labels_publish(")
    c.true("renderer: publishing no label with none published is one relaxed load",
           publish[publish.index("{") + 1:].lstrip().startswith(
               "if (!n && !(any_on.load(std::memory_order_relaxed) & kAnyLabels)) return;"), publish[:300])
    c.true("renderer: world_layer_any() is one relaxed load of both bits (the shapes, the labels)",
           "bool world_layer_any() { return any_on.load(std::memory_order_relaxed) != 0; }" in layer)
    c.true("renderer: the labels are drawn after the shapes, from the atlas, in the same pass",
           run.index("draw(quads, *t, g.first, g.count);") < run.index("draw(label_quads, s.atlas, 0,") <
           run.index("vkCmdEndRendering(cmd);"))
    c.true("renderer: an atlas let go is destroyed past the timeline's value, on the replay's thread (the poll)",
           "for (Img& im : s.atlas_gone) drop_img(s, im);" in poll and "s.atlas_gone.push_back(s.atlas)" in
           block(layer, "void world_labels_release() {"))
    imgui = (vk / "vk_imgui.cpp").read_text(encoding="utf-8")
    rec = block(imgui, "void record_to(VkCommandBuffer cmd, VkImage image, VkImageView view, uint32_t w, uint32_t h, int mode) {")
    c.true("overlays: the labels' list is drawn after the frame's textures are up and before the window's pass",
           rec.index("update_texture(cmd, tex);") < rec.index("draw_offscreen(cmd, off);") <
           rec.index("ImGui_ImplVulkan_RenderDrawData(dd, cmd);"), rec[-1500:])
    c.true("overlays: twice the backend's vertex buffers (a frame may draw twice)",
           "ii.ImageCount = 2 * (kPresentSlotsMax + 1);" in imgui)
    occ = block(modui, "void occlusion_tick() {")
    c.true("ui: a root drawn in the scene is not tested at its point; one that is not, is tested as hide",
           "if (depth && in_scene(k)) continue;" in occ and "depth ? (uint8_t)MKWVK_UI_OCCLUDE_HIDE : sf.occlude" in occ)
    draw = block(modui, "void modui_draw(ui::Ctx& c, bool menu_open) {")
    c.true("ui: depth roots go to the atlas, the others (and one with no cell) over the picture",
           "scene_label(d, lay, sf, pic, std::min(whole.w, 960.0f), atlas)" in draw and
           "world_labels_publish(scene_out.data(), fresh ? 0 : scene_out.size(), atlas.generation);" in draw)
    frag = (vk / "shaders/world.frag").read_text(encoding="utf-8")
    c.true("shaders: a label's texel unmultiplied, made linear unless the atlas is sRGB (world_layer.h label_texel)",
           "min(s.rgb / s.a, vec3(1.0))" in frag and "(v_flags & 128u) == 0u" in frag)


def check_world_scale(cxx, tmp, c):
    src = tmp / "scale.cpp"
    src.write_text('#include "modui_layout.h"\n#include <cstdio>\nint main() {\n'
                   '  using namespace mkwvk::modui;\n'
                   '  const bool ok = world_scale(0, 100) == 1 && world_scale(50, 100) == 0.5f && world_scale(1, 100) == 0 &&\n'
                   '                  world_scale(5000, 10) == kWorldScaleMax && world_scale(3, 1000) == kWorldScaleMin;\n'
                   '  std::printf(ok ? "ok\\n" : "bad\\n");\n  return ok ? 0 : 1;\n}\n', encoding="utf-8")
    exe = tmp / "scale"
    r = subprocess.run([cxx, "-std=c++20", "-O0", "-I", str(ROOT / "gpu/vk"), str(src), str(ROOT / "gpu/vk/modui_layout.cpp"),
                        str(ROOT / "gpu/vk/modui_icons.cpp"), "-o", str(exe)], capture_output=True, text=True, timeout=120)
    if r.returncode:
        c.true("ui: modui_layout.cpp builds for world_scale", False, r.stdout[-2000:] + r.stderr[-2000:])
        return
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
    c.true("ui: world_scale: 1 with no metres, metres_px over h, nothing under 2 px, clamped", r.returncode == 0, r.stdout)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--cxx", default="c++")
    p.add_argument("--glslang", default=None, help="glslangValidator (default: on the PATH, else the headers' compile is skipped)")
    a = p.parse_args()
    glslang = a.glslang or shutil.which("glslangValidator") or shutil.which("glslang")
    cxx = shutil.which(a.cxx)
    if not cxx:
        raise SystemExit("C++ compiler not found: " + a.cxx)
    c = modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="gfx-world-") as tmp:
        tmp = Path(tmp)
        for name, fn in (("host", lambda d: check_host(a.cc, d, c)), ("recipes", lambda d: check_recipes(a.cc, d, c)),
                         ("math", lambda d: check_math(cxx, d, c)), ("scale", lambda d: check_world_scale(cxx, d, c)),
                         ("headers", lambda d: check_headers(glslang, d, c))):
            d = tmp / name
            d.mkdir()
            fn(d)
    check_wiring(c)
    if c.failures:
        print("FAIL: " + "\n".join(c.failures))
        sys.exit(1)
    print("PASS: the world layer (the host's list, its checks and caps, the renderer's math and wiring), World billboard "
          "and metres, and upscale recipes")


if __name__ == "__main__":
    main()
