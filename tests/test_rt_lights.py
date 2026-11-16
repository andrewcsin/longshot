"""The ray tracing parts' list of the game's local lights (gpu/vk/vk_rt_lights.cpp, gpu/vk/rt_lights_policy.h,
gpu/vk/shaders/rt_lights.glsl): its decoding built as C++ and run on invented blocks (tests/test_rt_lights.cpp), the shader's record
against the C++ struct (std430 sizes and offsets worked out here from the GLSL text and compared with the compiler's), that nothing of it
runs without RX_VK_RT_LIGHTS (the capture reads no memory; the draw hook is behind the switch's one load and calls the part in the place
the other parts are told of the draw), that the part follows the renderer's recording rules (vk_work.h last, the upload between the
buffer's creation and a barrier), and that the switches are documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_lights.py [--cxx g++]
"""
import argparse
import re
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

# (std430: scalar 4 bytes; vec2 8 aligned 8; vec3 12 aligned 16; vec4 16 aligned 16; a struct aligns to its widest member, rounded to 16)
TYPES = {"float": (4, 4), "uint": (4, 4), "int": (4, 4), "vec2": (8, 8), "vec3": (12, 16), "vec4": (16, 16), "uvec4": (16, 16)}


def glsl_layout(text):
    """{member: offset} and the size of struct RtLight in rt_lights.glsl, laid out by std430's rules"""
    m = re.search(r"struct RtLight \{(.*?)\n\};", text, re.S)
    if not m:
        raise SystemExit("rt_lights.glsl: struct RtLight is missing")
    offsets, at, widest = {}, 0, 4
    body = re.sub(r"//[^\n]*", "", m.group(1))
    for typ, name in re.findall(r"\b(\w+)\s+(\w+)\s*;", body):
        if typ not in TYPES:
            raise SystemExit("rt_lights.glsl: RtLight has a member of type %s this test does not know" % typ)
        size, align = TYPES[typ]
        at = (at + align - 1) // align * align
        offsets[name] = at
        at += size
        widest = max(widest, align)
    return offsets, (at + widest - 1) // widest * widest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    # 1. the decoding, built and run
    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_lights.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_lights.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        if r.returncode:
            raise SystemExit("test_rt_lights.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        if r.returncode or "ok" not in r.stdout.split():
            raise SystemExit("test_rt_lights.cpp failed:\n" + r.stderr + r.stdout)
    cpp = {}
    for line in r.stdout.splitlines():
        parts = line.split()
        if parts[:2] == ["size", "RtLight"]:
            cpp["size"] = int(parts[2])
        elif parts[0] == "offset":
            cpp[parts[1]] = int(parts[2])
    head_line = next(l for l in r.stdout.splitlines() if l.startswith("head "))
    head_bytes, most = int(head_line.split()[1]), int(head_line.split()[3])

    # 2. the shader's record against the struct's: sizes and offsets
    glsl = (VK / "shaders" / "rt_lights.glsl").read_text(encoding="utf-8")
    offsets, size = glsl_layout(glsl)
    if size != cpp["size"]:
        raise SystemExit("rt_lights.glsl: RtLight is %d bytes in std430, GpuLight %d" % (size, cpp["size"]))
    for name, at in offsets.items():
        if cpp.get(name) != at:
            raise SystemExit("rt_lights.glsl: RtLight.%s at %d, GpuLight's at %s" % (name, at, cpp.get(name)))
    if set(offsets) != {k for k in cpp if k != "size"}:
        raise SystemExit("rt_lights.glsl: RtLight's members %s are not GpuLight's %s" % (sorted(offsets), sorted(k for k in cpp if k != "size")))
    if size % 16:
        raise SystemExit("rt_lights.glsl: RtLight is %d bytes, not a multiple of 16" % size)
    for fn in ("float rt_light_attenuation(RtLight l, float d, float cone_cos)", "vec3 rt_light_incident(RtLight l, vec3 position, out vec3 to_light)",
               "vec3 rt_light_radiance(RtLight l, vec3 position, vec3 normal)"):
        if fn not in glsl:
            raise SystemExit("rt_lights.glsl: %s is missing" % fn)
    for const, value in (("RT_LIGHT_POINT", "0u"), ("RT_LIGHT_SPOT", "1u"), ("RT_LIGHT_SPHERE", "2u"), ("RT_LIGHT_VOLUME", "100u")):
        if "const uint %s = %s;" % (const, value) not in glsl:
            raise SystemExit("rt_lights.glsl: the type %s is not %s" % (const, value))
    block = re.search(r"layout\(std430, set = RT_LIGHTS_SET, binding = RT_LIGHTS_BINDING\) readonly buffer RtLights \{\s*uvec4 rt_lights_head;[^\n]*\n\s*RtLight rt_lights\[\];", glsl)
    if not block or head_bytes != 16:
        raise SystemExit("rt_lights.glsl: the buffer block is not a uvec4 header (%d bytes) then RtLight[]" % head_bytes)
    if "#define RT_LIGHTS_SET 0" not in glsl or "#define RT_LIGHTS_BINDING 0" not in glsl:
        raise SystemExit("rt_lights.glsl: the set and binding have no defaults")
    if most != 64:
        raise SystemExit("the GPU list's size changed (%d lamps): update the shader's comment and this test" % most)

    # 3. nothing runs without the switch: the part reads its switch once, the capture returns before it reads anything (run above with
    # a counting reader), and the one hook in vk_draw.cpp is behind lights_on(), before the other parts are told of the draw
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    hooks = [l for l in draw.splitlines() if "lights_note_draw" in l]
    if len(hooks) != 1 or not hooks[0].strip().startswith("if (rt::lights_on()) rt_cost::timed(rt_cost::kLights, [&] { rt::lights_note_draw("):
        raise SystemExit("vk_draw.cpp: the lamp list's hook is not one line behind rt::lights_on(): %r" % hooks)
    if draw.index(hooks[0]) > draw.index("    if (rt::on()) {\n        rt::DrawTargets& ra = rt_guard.at;"):
        raise SystemExit("vk_draw.cpp: the lamp list's hook is after the other parts' hooks")
    if len(re.findall(r"rt::lights\w*\(", draw)) != 2:
        raise SystemExit("vk_draw.cpp: more than the one hook of the lamp list (lights_on and lights_note_draw) is there")
    header = (VK / "vk_rt.h").read_text(encoding="utf-8")
    if "inline bool lights_on() { return lights_mode() != 0; }" not in header:
        raise SystemExit("vk_rt.h: lights_on() is not one load of lights_mode()")
    part = (VK / "vk_rt_lights.cpp").read_text(encoding="utf-8")
    if 'getenv("RX_VK_RT_LIGHTS")' not in part or 'getenv("RX_VK_RT_LIGHTS_LOG")' not in part or "static const rt_lights::Settings s" not in part:
        raise SystemExit("vk_rt_lights.cpp: the switches are not read once")
    lights = part[part.index("Lights lights(VkCommandBuffer cmd) {"):]
    if "if (!lights_on()) return out;" not in lights:
        raise SystemExit("vk_rt_lights.cpp: lights() does not return at once without the switch")
    note = part[part.index("void lights_note_draw("):part.index("Lights lights(")]
    if note.index("done.load") > note.index("memory_read_as_submitted") or "rt_lights::capture(\n        settings()" not in note:
        raise SystemExit("vk_rt_lights.cpp: lights_note_draw reads memory before it asks whether the frame's list is read, or not through capture()")
    if "texture_frame_no()" not in note or "S.done.load(std::memory_order_relaxed) == now) return;" not in note:
        raise SystemExit("vk_rt_lights.cpp: the list is not read once a frame")

    # 4. the recording's rules, as vk_rt_scene.cpp's materials follow them: commands through vk_work.h (included last, so its macros
    # reach every call), the update into a device buffer made with TRANSFER_DST, a full barrier after it, and an update within its limit
    includes = re.findall(r'#include "([^"]+)"', part)
    if includes[-1] != "vk_work.h":
        raise SystemExit("vk_rt_lights.cpp: vk_work.h is not the last include (%s)" % includes[-1])
    if not re.search(r"create_device_buffer\(rt_lights::kGpuBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT \| VK_BUFFER_USAGE_TRANSFER_DST_BIT", part):
        raise SystemExit("vk_rt_lights.cpp: the buffer is not made as a storage buffer that can be updated")
    if not re.search(r"vkCmdUpdateBuffer\(cmd, S\.buffer, 0, S\.bytes\.size\(\), S\.bytes\.data\(\)\);[^\n]*\n\s*full_barrier\(cmd,", part):
        raise SystemExit("vk_rt_lights.cpp: the upload is not followed by a full barrier")
    if head_bytes + most * size > 65536:
        raise SystemExit("the list is more than one vkCmdUpdateBuffer takes")
    if re.search(r"\bvk(?!Cmd(?:UpdateBuffer))\w*\(", re.sub(r"//[^\n]*", "", part).replace("create_device_buffer", "")):
        raise SystemExit("vk_rt_lights.cpp: a Vulkan call other than vkCmdUpdateBuffer")

    # 5. the switches are written down where the other ray tracing switches are
    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("RX_VK_RT_LIGHTS", "RX_VK_RT_LIGHTS_LOG"):
        if "`%s" % name not in docs:
            raise SystemExit("docs/ray-tracing.md does not list %s" % name)
    print("PASS rt lights: the decoding, the record's %d bytes (std430) against GpuLight, nothing without RX_VK_RT_LIGHTS, the recording's rules, "
          "the switches documented" % size)


if __name__ == "__main__":
    main()
