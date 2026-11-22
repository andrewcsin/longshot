"""Script mods' screen effects and render-target recipes (Modding API M10: longshot/gfx, assets/modding/docs/gfx.md; recipes,
assets/modding/docs/textures.md#recipes), game-free:

  - the effect template's check (gpu/vk/fx_spirv.h), built as C with a small driver: the example's compiled shader taken
    with its params read by name; that module damaged word by word refused, each for its reason (a vertex stage, a storage
    buffer, an extension, an image store, a second output, no SPIR-V); and, where glslang is found (--glslang), GLSL
    compiled now: counted loops taken with their turns, every other loop refused, nested loops and calls in loops costed;
    discard, buffers, storage images and recursion refused. The source glslang's -g keeps is the .glsl's;
  - the host's half (host/modapi/gfx.c) in the real runtime (tests/modrt_test.c, as tests/test_modrt.py builds it): the
    example mod's shader taken and listed for the renderer with its params at their offsets, the options and params checked
    (an unknown field, a bad point, a path out of the mod, a missing .spv, a stale .spv, a param it does not have, one of
    the wrong size), set() and setEnabled() moving the list's revision, the renderer's note read back by info(), release
    and the mod's stop taking it off, and with no effect nothing listed (generation 0);
  - recipes (host/modapi/recipes.c): a scale taken as the largest size not above it, an unknown target and a bad scale
    left out, the later mod winning;
  - the renderer's wiring, from the source: nothing runs with no effect (fx_poll stops at generation 0; the dispatch asks
    fx_any first), the effects after the upscale run before frame generation's HUD-less copy, MkwVkHost version 37's
    functions in order in host/rx_backend.c, the shaders' headers made from their sources, menu_shadow_res taking a recipe
    only for Auto, and the switches' rows.

    python -I tests/test_gfx_effects.py [--cc gcc] [--glslang glslangValidator]
"""
import argparse
import json
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import hashlib
from pathlib import Path

RUN_ALL_ARGS = ["--cc", "gcc"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_modrt as modrt  # noqa: E402 (the runtime's build and driver)
from srccut import block  # noqa: E402

EXAMPLE = ROOT / "assets/modding/examples/sepia-photo"

DRIVER = r"""
#include <stdio.h>
#include "fx_spirv.h"
static uint32_t words[1 << 17];
int main(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) { printf("%s: missing\n", argv[i]); continue; }
        const size_t n = fread(words, 4, 1 << 17, f);
        fclose(f);
        FxShaderInfo info;
        char why[300];
        if (!fx_spirv_check(words, n, &info, why, sizeof why)) { printf("%s: no %s\n", argv[i], why); continue; }
        printf("%s: ok params %d push %u loops %d cost %u uv %d scene %d", argv[i], info.nparams, info.push_bytes, info.loops,
               info.loop_cost, info.has_uv, info.samples_scene);
        for (int k = 0; k < info.nparams; k++)
            printf(" %s@%u/%u", info.params[k].name, info.params[k].offset, info.params[k].components);
        static char src[1 << 20];
        const long len = fx_spirv_source(words, n, src, sizeof src);
        printf(" source %ld\n", len);
    }
    return 0;
}
"""

FRAG = """#version 450
layout(set = 0, binding = 0) uniform sampler2D scene;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
%s
void main() {
    color = texture(scene, uv);
%s
}
"""

GLSL_CASES = {   # name: (declarations, body, what the check says: "ok cost N" or a part of the refusal)
    "plain": ("", "", "ok cost 1"),
    "counted": ("", "for (int i = 0; i < 8; i++) color += textureLod(scene, uv + float(i) * 0.001, 0.0);", "ok cost 8"),
    "down": ("", "for (int i = 10; i > 0; i -= 3) color *= 0.9;", "ok cost 4"),
    "unsigned": ("", "for (uint i = 0u; i <= 6u; i += 2u) color *= 0.9;", "ok cost 4"),
    "nested": ("", "for (int i = 0; i < 16; i++) for (int j = 0; j < 16; j++) color *= 0.999;", "ok cost 256"),
    "called": ("float f(float x) { for (int i = 0; i < 64; i++) x *= 0.99; return x; }",
               "for (int i = 0; i < 8; i++) color.r = f(color.r);", "ok cost 512"),
    "too many turns": ("", "for (int i = 0; i < 2000; i++) color *= 0.999;", "turns 2000 times"),
    "too deep": ("", "for (int i = 0; i < 64; i++) for (int j = 0; j < 64; j++) color *= 0.999;", "1024 in all"),
    "while": ("", "while (color.r > 0.5) color.r *= 0.5;", "a loop is to be a for loop"),
    "counter changed": ("", "for (int i = 0; i < 8; i++) { color *= 0.9; i += 1; }", "its counter is changed inside it"),
    "wrong way": ("", "for (int i = 0; i < 8; i--) color *= 0.9;", "steps away from its bound"),
    "float counter": ("", "for (float x = 0.0; x < 1.0; x += 0.1) color *= 0.9;", "not a comparison of whole numbers"),
    "discard": ("", "if (uv.x < 0.5) discard;", "discard"),
    "buffer": ("layout(set = 0, binding = 1) buffer B { vec4 v[]; } b;", "b.v[0] = color;", "buffer"),
    "storage image": ("layout(set = 0, binding = 1, rgba8) uniform writeonly image2D im;", "imageStore(im, ivec2(0), color);",
                      "an image that is not the picture"),
    "second sampler": ("layout(set = 0, binding = 1) uniform sampler2D other;", "color += texture(other, uv);",
                       "more than the picture"),
    "uniform block": ("layout(set = 0, binding = 2) uniform U { vec4 k; } u;", "color += u.k;", "storage class 2"),
    "matrix param": ("layout(push_constant) uniform P { mat4 m; } p;", "color = p.m * color;", "member 0 is not"),
    "recursion": ("float g(float x);\nfloat g(float x) { return x > 1.0 ? g(x * 0.5) : x; }", "color.r = g(color.r);", None),
}


def words_of(path):
    data = Path(path).read_bytes()
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def write_words(path, w):
    Path(path).write_bytes(struct.pack("<%dI" % len(w), *w))


def instructions(w):
    """(offset, opcode, length) of each instruction"""
    out, i = [], 5
    while i < len(w):
        n = w[i] >> 16
        out.append((i, w[i] & 0xFFFF, n))
        i += n
    return out


def damaged(w):
    """The example's module made to break one rule at a time: name -> (words, a part of the refusal)"""
    out = {"not spir-v": ([0x12345678] + w[1:], "not SPIR-V")}
    ins = instructions(w)
    for at, op, n in ins:
        if op == 15:   # OpEntryPoint: a vertex shader
            v = list(w)
            v[at + 1] = 0
            out["vertex"] = (v, "fragment shader's main")
        if op == 32 and w[at + 2] == 9:   # the push block's pointer type: StorageBuffer
            v = list(w)
            v[at + 2] = 12
            out["storage buffer"] = (v, "storage class 12")
        if op == 17:   # OpCapability: one the template lacks (Int64)
            v = list(w)
            v[at + 1] = 11
            out["capability"] = (v, "a capability the template does not have")
            v = w[:at] + [(2 << 16) | 10, 0x00000000] + w[at:]   # an OpExtension before it ("")
            out["extension"] = (v, "an extension")
        if op == 62:   # an OpStore: made OpImageWrite's opcode (99)
            v = list(w)
            v[at] = (n << 16) | 99
            out["image store"] = (v, "an image store")
    return out


def check_template(cc, glslang, tmp, c):
    (tmp / "driver.c").write_text(DRIVER, encoding="utf-8")
    exe = tmp / "fx_check"
    subprocess.run([cc, "-std=c99", "-O1", "-Wall", "-Werror", "-I", str(ROOT / "gpu/vk"), str(tmp / "driver.c"), "-o", str(exe)],
                   check=True)

    def run(*files):
        r = subprocess.run([str(exe), *map(str, files)], capture_output=True, text=True, timeout=60)
        return dict(l.split(": ", 1) for l in r.stdout.splitlines() if ": " in l)

    spv = EXAMPLE / "effects/sepia.glsl.spv"
    got = run(spv)[str(spv)]
    c.true("template: the example's shader is taken, its params by name and offset",
           got.startswith("ok params 3 push 28 loops 0 cost 1 uv 1 scene 1 amount@0/1 vignette@4/1 tint@16/3"), got)
    glsl = (EXAMPLE / "effects/sepia.glsl").read_text(encoding="utf-8")
    c.true("template: the source -g keeps is the .glsl's, whole", got.endswith(" source %d" % len(glsl.encode())), got)
    w = words_of(spv)
    files = {}
    for name, (v, why) in damaged(w).items():
        f = tmp / ("bad-%s.spv" % name.replace(" ", "-"))
        write_words(f, v)
        files[str(f)] = (name, why)
    said = run(*files)
    for f, (name, why) in files.items():
        c.true("template: the example's shader damaged (%s) is refused, saying why" % name,
               said.get(f, "").startswith("no ") and why in said.get(f, ""), said.get(f, ""))
    c.eq("template: every damage was made", sorted(n for n, _ in files.values()),
         sorted(["not spir-v", "vertex", "storage buffer", "capability", "extension", "image store"]))
    if not glslang:
        print("SKIP: no glslang (--glslang): the GLSL cases of the template did not run")
        return
    made = {}
    for name, (decl, body, want) in GLSL_CASES.items():
        src = tmp / ("%s.frag" % name.replace(" ", "-"))
        src.write_text(FRAG % (decl, body), encoding="utf-8")
        out = tmp / ("%s.spv" % name.replace(" ", "-"))
        r = subprocess.run([glslang, "-V", "-g", "-S", "frag", "--target-env", "vulkan1.0", "-o", str(out), str(src)],
                           capture_output=True, text=True)
        if r.returncode:
            if want is None:   # (glslang refuses recursion itself: the template need not see it)
                continue
            c.true("template: %s compiles" % name, False, r.stdout + r.stderr)
            continue
        made[str(out)] = (name, want)
    said = run(*made)
    for f, (name, want) in made.items():
        got = said.get(f, "")
        if want is None:
            c.true("template: %s is refused" % name, got.startswith("no "), got)
        elif want.startswith("ok cost "):
            c.true("template: %s is taken, its loops costed" % name,
                   got.startswith("ok ") and (" cost %s " % want.split()[-1]) in got, got)
        else:
            c.true("template: %s is refused, saying why" % name, got.startswith("no ") and want in got, got)


def build_shader(glslang, folder, rel, text):
    f = folder / rel
    f.parent.mkdir(parents=True, exist_ok=True)
    f.write_text(text, encoding="utf-8")
    subprocess.run([glslang, "-V", "-g", "-S", "frag", "--target-env", "vulkan1.0", "-o", f.name + ".spv", f.name],
                   cwd=str(f.parent), check=True, capture_output=True)


HOST_MAIN = r"""
import gfx from "longshot/gfx";
import { StaleHandleError } from "longshot";   // (LimitError: API_IMPORTS has it)
let e = null;
game.update.on((f) => {
  if (f.frame === 1) {
    e = gfx.effect({ shader: "effects/sepia.glsl", params: { amount: 0.5, vignette: 0.25, tint: [1, 0.75, 0.5] } });
    log.info("made " + Object.isFrozen(e) + " " + (e[Symbol.dispose] === e.release));
    const tries = [
      ["field", { shader: "effects/sepia.glsl", where: 1 }],
      ["point", { shader: "effects/sepia.glsl", at: "sometime" }],
      ["outside", { shader: "../x.glsl" }],
      ["not glsl", { shader: "effects/sepia.glsl.spv" }],
      ["missing", { shader: "effects/none.glsl" }],
      ["uncompiled", { shader: "effects/raw.glsl" }],
      ["stale", { shader: "effects/stale.glsl" }],
      ["broken", { shader: "effects/loop.glsl" }],
      ["no param", { shader: "effects/sepia.glsl", params: { amout: 1 } }],
      ["size", { shader: "effects/sepia.glsl", params: { tint: [1, 2] } }],
      ["number", { shader: "effects/sepia.glsl", params: { amount: [1] } }],
    ];
    for (const [what, o] of tries)
      try { gfx.effect(o); log.info("taken " + what); } catch (err) { log.info("refused " + what + " " + err.name + ": " + err.message); }
    const info = e.info();
    log.info("info " + info.at + " " + info.enabled + " " + info.state + " " + info.reason + " " + info.gpuMs);
  }
  if (f.frame === 2) {
    e.set({ amount: 1 });
    try { e.set({ tint: 3 }); } catch (err) { log.info("set refused " + err.name); }
    e.setEnabled(false);
    const before = gfx.effect({ shader: "effects/sepia.glsl", at: "beforeUpscale" });
    log.info("second " + before.info().at);
  }
  if (f.frame === 3) {
    const info = e.info();
    log.info("noted " + info.enabled + " " + info.state + " " + info.reason + " " + info.gpuMs);
  }
  if (f.frame === 4) {
    e.release();
    e.release();
    try { e.set({ amount: 0 }); } catch (err) { log.info("released " + (err instanceof StaleHandleError)); }
    const many = [];
    try { for (let i = 0; i < 9; i++) many.push(gfx.effect({ shader: "effects/sepia.glsl" })); }
    catch (err) { log.info("limit " + (err instanceof LimitError) + " at " + many.length); }
  }
});
"""


def check_host(cc, glslang, tmp, c):
    exe = modrt.build(cc, tmp)
    sepia = (EXAMPLE / "effects/sepia.glsl").read_text(encoding="utf-8")
    files = {"effects/sepia.glsl": sepia, "effects/raw.glsl": sepia}
    root = modrt.write_mod(tmp / "fx", HOST_MAIN, files=files)
    shutil.copy(EXAMPLE / "effects/sepia.glsl.spv", root / "effects/sepia.glsl.spv")
    # (a .spv of another version of its .glsl: the example's, beside a changed copy)
    (root / "effects/stale.glsl").write_text(sepia + "// changed\n", encoding="utf-8")
    shutil.copy(EXAMPLE / "effects/sepia.glsl.spv", root / "effects/stale.glsl.spv")
    if glslang:   # (a shader the template refuses: an endless loop)
        build_shader(glslang, root, "effects/loop.glsl", FRAG % ("", "while (color.r > 0.0) color.r -= 1.0;"))
    lines = modrt.drive(exe, ["fx", "grant state.read gfx.shader", "run local/fx %s main.js" % root, "frames 1", "fx",
                              "fxnote 1 2 3100 over its GPU time budget", "frames 2", "fx", "frames 1", "fx", "stopall",
                              "fx"])
    said = modrt.mod_lines(lines, "local/fx")
    text = "\n".join(lines)
    c.eq("host: with no effect made, the renderer is told nothing", lines[0] if lines else None, "fx gen 0 n 0")
    c.true("host: an effect is a frozen handle, its dispose its release", "made true true" in said, text)
    refused = {l.split()[1] if l.split()[1] != "not" else "not glsl": l for l in said if l.startswith("refused ")}
    for what, part in (("field", 'options has no field "where"'), ("point", "options.at is one of"),
                       ("outside", "not a path inside the mod's folder"), ("not", "a shader is a .glsl file"),
                       ("missing", "effects/none.glsl:"), ("uncompiled", "not compiled"),
                       ("stale", "compiled from another version of it"), ("no", 'the shader has no param "amout"'),
                       ("size", 'param "tint" is a list of 3 numbers'), ("number", 'param "amount" is a number')):
        got = next((l for l in said if l.startswith("refused " + what + " ")), "")   # (with its space: "not" starts "no" too)
        c.true("host: gfx.effect refuses %s with ArgumentError, saying why" % what,
               "ArgumentError" in got and part in got, "\n".join(said))
    if glslang:
        got = next((l for l in said if l.startswith("refused broken")), "")
        c.true("host: a shader that breaks the template is refused with its reason", "a loop is to be a for loop" in got, got)
    c.eq("host: nothing else taken", [l for l in said if l.startswith("taken ")], [])
    c.true("host: info() before the renderer said anything", "info afterUpscale true waiting null null" in said,
           "\n".join(said))
    fx = [l for l in lines if l.startswith("fx ")]
    first = next((l for l in fx if l.startswith("fx 1 ")), "")
    c.true("host: the renderer's list: the effect after the upscale, on, its params at their offsets, its SPIR-V",
           re.match(r"fx 1 local/fx point 1 on 1 rev 0 bytes 28 params 0\.5 0\.25 0 0 1 words (\d+)", first) is not None and
           int(first.split()[-1]) * 4 == (EXAMPLE / "effects/sepia.glsl.spv").stat().st_size, "\n".join(fx))
    c.true("host: set() takes the params given and keeps the others; a wrong size is refused",
           "set refused ArgumentError" in said and any(l.startswith("fx 1 local/fx point 1 on 0 rev 2 bytes 28 params 1 0.25")
                                                     for l in fx), "\n".join(fx))
    c.true("host: the list runs by point: beforeUpscale's first", any(re.match(r"fx \d+ local/fx point 0 ", l) for l in fx) and
           "second beforeUpscale" in said, "\n".join(fx))
    c.true("host: the renderer's note is info()'s; stopped stays stopped when the effect is switched off",
           "noted false stopped over its GPU time budget 3.1" in said, "\n".join(said))
    c.true("host: release takes it off; a second does nothing; anything else is StaleHandleError",
           "released true" in said, "\n".join(said))
    c.true("host: at most 8 effects a mod (LimitError)", "limit true at 7" in said, "\n".join(said))
    gens = [int(l.split()[2]) for l in lines if l.startswith("fx gen ")]
    c.true("host: each change moves the generation", len(gens) >= 4 and gens == sorted(gens) and len(set(gens[1:])) == len(gens[1:]),
           repr(gens))
    c.eq("host: the mod's stop takes its effects off the list", lines[-1] if lines else None,
         "fx gen %d n 0" % gens[-1] if gens else None)


def check_recipes(cc, tmp, c):
    exe = modrt.build(cc, tmp)
    cases = [("a/one", {"renderTargets": {"sunShadow": 2}}), ("b/two", {"renderTargets": {"sunShadow": 1.4, "bloom": 2}}),
             ("c/bad", {"renderTargets": {"sunShadow": 0.5}, "textures": 1}), ("d/text", "not json")]
    cmds = []
    for mod, recipe in cases:
        f = tmp / ("%s.json" % mod.replace("/", "-"))
        f.write_text(recipe if isinstance(recipe, str) else json.dumps(recipe), encoding="utf-8")
        cmds.append("recipe %s %s" % (mod, f))
    lines = modrt.drive(exe, cmds)
    got = [l for l in lines if l.startswith("recipe ")]
    c.eq("recipes: 2 asks for 3072 (the game's 1.92, within 5%), 1.4 for 2200; a later mod wins; a bad one changes nothing",
         got, ["recipe taken 1", "recipe sunShadow 2 a/one", "recipe taken 1", "recipe sunShadow 1 b/two",
               "recipe taken 0", "recipe sunShadow 1 b/two", "recipe taken 0", "recipe sunShadow 1 b/two"])
    text = "\n".join(lines)
    for why in ('"bloom" is no render target the renderer can size (it can: sunShadow)', "sunShadow's scale is a number from 1 to 4",
                'has no field "textures"', "the later in the list, b/two, wins over a/one", "is not a JSON object"):
        c.true("recipes: the log says " + why, why in text, text)


def check_wiring(c):
    vk = ROOT / "gpu/vk"
    fx = (vk / "vk_effects.cpp").read_text(encoding="utf-8")
    poll = block(fx, "void fx_poll() {")
    c.true("renderer: fx_poll stops at generation 0, before its lock or anything else",
           poll.index("if (!gen) return;") < poll.index("std::lock_guard"), poll)
    run = block(fx, "bool fx_run(VkCommandBuffer cmd, int point, Texture* target, VkFormat view_format) {")
    c.true("renderer: fx_run returns at once with no effect on", run.split("\n")[1].strip() ==
           "if (!any_on.load(std::memory_order_relaxed)) return false;", run[:300])
    c.true("renderer: the effects' shaders are checked again before a driver sees them",
           block(fx, "bool make_effect(").index("fx_spirv_check") < block(fx, "bool make_effect(").index("extern_guarded_shader_module"))
    draw = (vk / "vk_draw.cpp").read_text(encoding="utf-8")
    pic = block(draw, "static Texture* upscale_picture(")
    # (and with the mods' world layer to draw, vk_world_layer.h: tests/test_gfx_world.py; still nothing with none of the three)
    c.true("renderer: the upscale's picture is looked for only with frame interpolation, an effect on or a world layer",
           pic[pic.index("{") + 1:].lstrip().startswith(
               "if (p.stages.empty() || (!fsr3fi::frames_wanted() && !fx_any() && !world_layer_any())) return nullptr;"),
           pic[:400])
    written = block(draw, "static void upscale_written(VkCommandBuffer cmd, Texture* picture, uint32_t level) {")
    c.true("renderer: the effects after the upscale run before frame generation's HUD-less copy",
           written.index("fx_run(cmd, MKWVK_FX_AFTER_UPSCALE") < written.index("framegen_hud_before"), written)
    c.true("renderer: the effects before the upscale run before every stand-in",
           draw.index("fx_run(cmd, MKWVK_FX_BEFORE_UPSCALE") < draw.index("if (fsr3_stand_in(cmd, s, p)) return upscale_written"))
    c.eq("renderer: every way the gameplay upscale is written reaches upscale_written",
         len(re.findall(r"return upscale_written\(cmd, picture, picture_level\)", draw)), 3)
    replay = (vk / "vk_replay.cpp").read_text(encoding="utf-8")
    c.true("renderer: fx_poll once a present, beside temporal_idle", re.search(r"temporal_idle\(\);[^\n]*\n\s*fx_poll\(\);", replay))
    api = (vk / "vk_api.h").read_text(encoding="utf-8")
    c.true("vk_api.h: MKWVK_API_VERSION is 37 or later", int(re.search(r"#define MKWVK_API_VERSION (\d+)", api).group(1)) >= 37)
    host = api[api.index("typedef struct MkwVkHost {"):api.index("} MkwVkHost;")]
    fns = re.findall(r"\(\*(\w+)\)", host)
    at = fns.index("mod_restart") if "mod_restart" in fns else -1
    c.eq("vk_api.h: the screen effects' functions after the live switch's", fns[at + 1:at + 6],
         ["fx_generation", "fx_list", "fx_code", "fx_note", "gfx_recipe"])
    backend = (ROOT / "host/rx_backend.c").read_text(encoding="utf-8")
    table = re.sub(r"/\*.*?\*/", "", block(backend, "static const MkwVkHost vk_host = {"), flags=re.S)
    names = [v.strip() for v in table.split(",") if re.fullmatch(r"\w+", v.strip())]
    at = names.index("hos_mod_restart") if "hos_mod_restart" in names else -1
    c.eq("host/rx_backend.c: vk_host holds them in the same places", names[at + 1:at + 6],
         ["modrt_fx_generation", "modrt_fx_list", "modrt_fx_code", "modrt_fx_note", "modrt_gfx_recipe"])
    menu = (vk / "vk_menu.cpp").read_text(encoding="utf-8")
    shadow = block(menu, "int menu_shadow_res() {")
    c.true("renderer: a recipe sizes the sun's shadows only where the row is Auto",
           shadow.index("if (opts.shadow_res > 0)") < shadow.index("gfx_recipe(MKWVK_TARGET_SUN_SHADOW"), shadow)
    for src, header in (("fx.vert", "fx_vert_spv.h"), ("fx_load.comp", "fx_load_comp_spv.h"),
                        ("fx_store.comp", "fx_store_comp_spv.h"), ("fx_store.comp", "fx_store_rgba_comp_spv.h")):
        digest = hashlib.sha256((vk / "shaders" / src).read_bytes()).hexdigest()
        first = (vk / "shaders" / header).read_text(encoding="utf-8").splitlines()[0]
        c.true("shaders: %s is made from %s as it is" % (header, src), digest in first, first)
    rows = (vk / "switches.def").read_text(encoding="utf-8")
    c.true("switches: RX_VK_FX and RX_VK_FX_BUDGET_US have rows", "SW(RX_VK_FX, " in rows and "SW(RX_VK_FX_BUDGET_US, " in rows)
    services = (ROOT / "host/modapi/services.c").read_text(encoding="utf-8")
    c.true("host: has(\"gfx.effect\") is true (the host's own list)", "case LSAPI_FEATURE_GFX_EFFECT:" in services)
    runtime = (ROOT / "host/modapi/runtime.c").read_text(encoding="utf-8")
    c.true("host: a mod's stop takes its effects", "modrt_gfx_gone(m);" in block(runtime, "void modrt_destroy(ModRt *m) {"))


def check_headers(glslang, tmp, c):
    """With glslang: each effects shader header is its source compiled now"""
    if not glslang:
        return
    vk = ROOT / "gpu/vk/shaders"
    for src, header, vn, extra in (("fx.vert", "fx_vert_spv.h", "FX_VERT_SPV", []),
                                   ("fx_load.comp", "fx_load_comp_spv.h", "FX_LOAD_COMP_SPV", []),
                                   ("fx_store.comp", "fx_store_comp_spv.h", "FX_STORE_COMP_SPV", []),
                                   ("fx_store.comp", "fx_store_rgba_comp_spv.h", "FX_STORE_RGBA_COMP_SPV", ["-DFX_RGBA16F"])):
        out = tmp / header
        subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", *extra, "--vn", vn, "-o", str(out), str(vk / src)],
                       check=True, capture_output=True)
        want = "".join((vk / header).read_text(encoding="utf-8").splitlines(True)[1:])
        c.eq("shaders: %s is %s compiled now (glslang -V --target-env vulkan1.2 %s--vn %s)" % (header, src,
             " ".join(extra) + " " if extra else "", vn), out.read_text(encoding="utf-8") == want, True)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cc", default="gcc")
    p.add_argument("--glslang", default=None, help="glslangValidator (default: on the PATH, else the GLSL cases are skipped)")
    a = p.parse_args()
    glslang = a.glslang or shutil.which("glslangValidator") or shutil.which("glslang")
    c = modrt.Checks()
    with tempfile.TemporaryDirectory(prefix="gfx-effects-") as tmp:
        tmp = Path(tmp)
        for name, fn in (("template", lambda d: check_template(a.cc, glslang, d, c)),
                         ("host", lambda d: check_host(a.cc, glslang, d, c)),
                         ("recipes", lambda d: check_recipes(a.cc, d, c)),
                         ("headers", lambda d: check_headers(glslang, d, c))):
            d = tmp / name
            d.mkdir()
            fn(d)
    check_wiring(c)
    if c.failures:
        print("FAIL: " + "\n".join(c.failures))
        sys.exit(1)
    print("PASS: screen effects (the template, the host's list, recipes, the renderer's wiring)")


if __name__ == "__main__":
    main()
