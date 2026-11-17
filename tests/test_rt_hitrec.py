"""The textured ray hits (gpu/vk/rt_hitrec_math.h, rt_bindless_math.h, vk_rt_hitrec.cpp, vk_rt_bindless.cpp, shaders/rt_hit_debug.comp; RX_VK_RT_HIT=1): the
arithmetic built as C++ and run on invented data (tests/test_rt_hitrec.cpp: the record, the five coordinate formats, every read bounded, a hit's coordinate end to
end, the reasons, the bindless slots by the prototype's cases and a fuzz), the formats decoded again here by Python's own means, the record's C++ layout against
the GLSL struct's std430 offsets, the shader's bounds and bindings against the C++ side's, the math headers free of Vulkan, nothing running without RX_VK_RT_HIT,
the scene's hooks (each behind the switch) and the switch documented. No game, GPU or Vulkan.

python -I -B tests/test_rt_hitrec.py [--cxx g++]
"""
import argparse
import re
import struct
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def need(ok, text):
    if not ok:
        raise SystemExit(text)


def f32(bits):
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def decode(fmt, lo, hi):
    """The game's coordinate formats by Python's own means (NVN ids: 0xd RG8, 0x11 RG16F, 0x12 RG16, 0x13 RG16SN, 0x16 RG32F)"""
    if fmt == 0x16:
        return f32(lo), f32(hi)
    if fmt == 0x11:
        return struct.unpack("<ee", struct.pack("<I", lo))
    if fmt == 0x12:
        a, b = struct.unpack("<HH", struct.pack("<I", lo))
        return a / 65535.0, b / 65535.0
    if fmt == 0x13:
        a, b = struct.unpack("<hh", struct.pack("<I", lo))
        return max(a / 32767.0, -1.0), max(b / 32767.0, -1.0)
    if fmt == 0xd:
        return (lo & 255) / 255.0, ((lo >> 8) & 255) / 255.0
    raise SystemExit("format %d" % fmt)


def same(a, b):
    if a != a and b != b:
        return True
    return struct.pack("<f", a) == struct.pack("<f", b)


def std430_offsets(body):
    """The offsets of a GLSL struct's members under std430 (scalars, uvec2, arrays of floats): name -> offset, and the struct's size"""
    sizes = {"uint": (4, 4), "float": (4, 4), "uvec2": (8, 8), "vec2": (8, 8)}
    off, offsets, align_max = 0, {}, 4
    for ty, names in re.findall(r"^\s*(uint|float|uvec2|vec2)\s+([^;]+);", body, re.M):
        size, align = sizes[ty]
        align_max = max(align_max, align)
        for name in [n.strip() for n in names.split(",")]:
            count = 1
            m = re.match(r"(\w+)\[(\d+)\]", name)
            if m:
                name, count = m.group(1), int(m.group(2))
            off = (off + align - 1) // align * align
            offsets[name] = off
            off += size * count
    return offsets, (off + align_max - 1) // align_max * align_max


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        exe = Path(tmp) / "test_rt_hitrec.exe"
        r = subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-O1", str(ROOT / "tests" / "test_rt_hitrec.cpp"), "-o", str(exe)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        need(not r.returncode, "test_rt_hitrec.cpp did not build:\n" + r.stdout)
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        need(not r.returncode and "ok" in r.stdout.split(), "test_rt_hitrec.cpp failed:\n" + r.stderr + r.stdout)
    out = r.stdout

    # 1. the formats: the C++ decoder against Python's, bit for bit (the same expression for each format in the shader: the built-in unpack functions)
    decoded = re.findall(r"^decode (\d+) (\d+) (\d+) ([0-9a-f]{8}) ([0-9a-f]{8})$", out, re.M)
    need(len(decoded) >= 12, "the decoder's cases are missing")
    seen = set()
    for fmt, lo, hi, ubits, vbits in decoded:
        fmt, lo, hi = int(fmt), int(lo), int(hi)
        expect = decode(fmt, lo, hi)
        got = (f32(int(ubits, 16)), f32(int(vbits, 16)))
        need(all(same(float(e), g) or abs(float(e) - g) <= 1e-6 * max(1.0, abs(float(e))) for e, g in zip(expect, got)),
             "format %#x of %#x %#x: C++ %r, Python %r" % (fmt, lo, hi, got, expect))
        seen.add(fmt)
    need(seen == {0xd, 0x11, 0x12, 0x13, 0x16}, "not every format was decoded")
    formats = dict(zip(("RG8", "RG16F", "RG16", "RG16SN", "RG32F"), map(int, re.search(r"format RG8 (\d+) RG16F (\d+) RG16 (\d+) RG16SN (\d+) RG32F (\d+)", out).groups())))

    # 2. the record's layout: C++ against the GLSL struct
    shader = (VK / "shaders" / "rt_hit_debug.comp").read_text(encoding="utf-8")
    struct_body = re.search(r"struct HitRec \{(.*?)\};", shader, re.S).group(1)
    glsl, glsl_size = std430_offsets(struct_body)
    need(int(re.search(r"size Rec (\d+)", out).group(1)) == glsl_size == 208 and glsl_size % 16 == 0, "the record is not 208 bytes (a multiple of 16) in both")
    for name in ("index", "vertex", "stride", "vertices", "prims", "base_vertex", "flags", "slot", "program", "xflags", "vcol", "vcol_stride", "vcol_vertices"):
        need(int(re.search(r"offset %s (\d+)" % name, out).group(1)) == glsl[name], "the record's %s is at another offset in the shader (C++ %s, GLSL %s)" %
             (name, re.search(r"offset %s (\d+)" % name, out).group(1), glsl[name]))
    need(int(re.search(r"offset m (\d+)", out).group(1)) == glsl["m"], "the record's matrix is at another offset in the shader")
    kinds = list(map(int, re.search(r"kinds (\d+) (\d+) (\d+) noslot (\d+)", out).groups()))
    need(kinds[:3] == [0, 1, 2], "the kinds")
    need("r.flags & 15u;" in shader and "(r.flags >> 20) & 15u" in shader and "(r.flags >> 16) & 15u" in shader and "(r.flags >> 8) & 255u" in shader and "(r.flags & 16u)" in shader,
         "the shader reads the record's flags otherwise than rt_hitrec_math.h's flags_of packs them")
    need("kind != 1u && kind != 2u" in shader, "the shader's kinds")
    # the shader's decode: the case ids are the C++ ones, each with the built-in the C++ decoder is written after
    for fmt, call in ((formats["RG32F"], "uintBitsToFloat(lo), uintBitsToFloat(hi)"), (formats["RG16F"], "unpackHalf2x16(lo)"), (formats["RG16"], "unpackUnorm2x16(lo)"),
                      (formats["RG16SN"], "unpackSnorm2x16(lo)"), (formats["RG8"], "unpackUnorm4x8(lo & 0xffffu).xy")):
        need(re.search(r"case 0x%02xu: return [^;]*%s" % (fmt, re.escape(call)), shader), "the shader does not decode format %#x as %s" % (fmt, call))
    why = list(map(int, re.search(r"why (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+) (\d+)", out).groups()))
    need(why == list(range(8)), "the reasons are not 0..7")
    need("return 7u;" in shader and "const uint kTextured = 15u;" in shader and "r.slot >= kSlots) return 5u;" in shader, "the shader's reasons")
    for number, name in ((1, "terrain"), (2, "mesh"), (3, "coordinate"), (4, "colour"), (5, "borrowed"), (6, "readable"), (7, "range")):
        need(re.search(r"case %du: .*%s" % (number, name), shader), "the marker of reason %d (%s)" % (number, name))

    # 3. the shader's reads are bounded: by the record's counts, the table's size, the slot's, and words only
    for text in ("instance >= uint(hits.rec.length())", "prim >= r.prims", "v >= uint64_t(r.vertices)", "r.slot >= kSlots", "r.stride == 0u",
                 "const uint64_t base = address & ~3ul;", "Words(base).w[0]", "Words(base + 4ul).w[0]", "shift / 8u + bytes > 4u", "isnan", "isinf",
                 "layout(constant_id = 0) const uint kSlots"):
        need(text in shader, "rt_hit_debug.comp: " + text)
    need(len(re.findall(r"Words\(", shader)) == 3, "rt_hit_debug.comp reads memory by an address somewhere other than value_at and the card soup")
    need(len(re.findall(r"value_at\(", shader)) == 8, "rt_hit_debug.comp: the reads by value_at are the index, the coordinate, its second half and the vertex colour, and the recipe's: "
         "the indices, a stream's value and its second half")
    need("v >= uint64_t(r.vcol_vertices)" in shader and "(r.xflags & kXVcol) != 0u" in shader, "the shader bounds the vertex colour by the record's count and reads it only when the record says so")
    xf = list(map(int, re.search(r"xflags (\d+) (\d+)", out).groups()))
    need(xf == [1, 2] and "const uint kXVcol = 1u;" in shader, "the record's extra flags")
    # the shader's bindings: the push set's 0..4 (5 and 6 under ALPHA) and the table's set 1; the C++ side writes the same
    need(re.search(r"binding = 0\) uniform accelerationStructureEXT", shader) and "binding = 1) uniform sampler2D depth" in shader and "binding = 2, r11f_g11f_b10f) uniform writeonly image2D" in shader
         and "binding = 3, std430) buffer Counters { uint n[80]; }" in shader and "binding = 4, std430) readonly buffer HitRecs" in shader, "the shader's first five bindings")
    need("binding = 5, std430) readonly buffer AlphaTable { uvec4 rec[]; } rt_alpha_table;" in shader and "binding = 6, std430) readonly buffer AlphaBits { uint w[]; } rt_alpha_bits;" in shader,
         "the alpha bindings are the other debug picture's")
    need("layout(set = 1, binding = 0) uniform texture2DArray rt_tex[];" in shader and "layout(set = 1, binding = 1) uniform sampler rt_smp;" in shader, "the table's bindings in the shader")
    need("textureLod(sampler2DArray(rt_tex[nonuniformEXT(slot)], rt_smp), vec3(pc.mode == 14 ? raw : uv, layer), 0.0)" in shader, "the shader samples level 0 of the hit's layer, non-uniformly indexed")
    hrec = (VK / "vk_rt_hitrec.cpp").read_text(encoding="utf-8")
    bind = (VK / "vk_rt_bindless.cpp").read_text(encoding="utf-8")
    for i, ty in enumerate(("ACCELERATION_STRUCTURE_KHR", "COMBINED_IMAGE_SAMPLER", "STORAGE_IMAGE", "STORAGE_BUFFER", "STORAGE_BUFFER", "STORAGE_BUFFER", "STORAGE_BUFFER", "STORAGE_BUFFER")):
        need(re.search(r"\{%d, VK_DESCRIPTOR_TYPE_%s, 1, VK_SHADER_STAGE_COMPUTE_BIT" % (i, ty), hrec), "vk_rt_hitrec.cpp: binding %d is not %s" % (i, ty))
    need("{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}" in bind and "{1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, &s.sampler}" in bind,
         "vk_rt_bindless.cpp: the table's bindings")
    need("li.bindingCount = alpha ? 8 : 6" in hrec and "uint32_t constants[2 + kProbesMax] = {bindless::capacity()," in hrec and "entries[i] = {i, i * 4, 4};" in hrec and "bindless::capacity()" in hrec,
         "the push set's binding count and the specialisation constant (the shader's kSlots is the layout's count)")
    need("PARTIALLY_BOUND_BIT" in bind and "UPDATE_AFTER_BIND_BIT" in bind and "UPDATE_UNUSED_WHILE_PENDING_BIT" in bind and "UPDATE_AFTER_BIND_POOL_BIT" in bind, "the table's flags")
    for feature in ("descriptorBindingPartiallyBound", "descriptorBindingSampledImageUpdateAfterBind", "descriptorBindingUpdateUnusedWhilePending", "runtimeDescriptorArray",
                    "shaderSampledImageArrayNonUniformIndexing", "bufferDeviceAddress", "shaderInt64"):
        need(feature in bind, "vk_rt_bindless.cpp does not check " + feature)
    need("texture_get(t, false)" in bind and "texture_get(t, true)" not in bind and "!tex->uploaded ? \"not uploaded\" : tex->gpu_written ?" in bind and "tex->cube" not in bind.split("const char* why")[1].split("if (!why)")[0] and "tex->sparse ?" not in bind.split("const char* why")[1].split("if (!why)")[0],
         "the table borrows: texture_get(false), only what is resident")
    need("(base & 3)" in hrec, "a buffer whose address is not a multiple of 4 is refused")
    # the build script and its headers
    build = (VK / "shaders" / "rt_hit_build.sh").read_text(encoding="utf-8")
    need(build.count("\nbuild ") == 4, "rt_hit_build.sh builds 4 shaders: the debug picture's two variants, the cards' coordinates and the patches' holes")
    for f in re.findall(r"^build \S+ (\S+) ", build, re.M):
        need((VK / "shaders" / (f + "_spv.h")).is_file(), "the header %s_spv.h is missing" % f)
        need(b"\r" not in (VK / "shaders" / (f + "_spv.h")).read_bytes(), "%s_spv.h has CRLF" % f)

    # 3b. the mesh cards' soup and the ground's table: the shader reads what rt_hit_cardsuv.comp writes and what rt_hitrec_math.h packs
    need(re.search(r"card words (\d+) ground ids (\d+) words (\d+) scales (\d+) resid words (\d+) kinds (\d+) (\d+)", out).groups() == ("8", "124", "300", "31", "300", "3", "4"),
         "the soup's and the table's sizes")
    kinds_shader = "kind == 3u || kind == 4u" in shader and "kind == 3u ? hit_card(" in shader
    need(kinds_shader, "the shader's kinds 3 (a card) and 4 (the ground)")
    need("uint64_t(prim) * 32ul" in shader and "soup.w[7] == 0u" in shader and "soup.w[6]" in shader and "prim >= r.prims" in shader, "the shader reads the soup eight words (32 bytes) a triangle, bounded by the record's count")
    cards = (VK / "shaders" / "rt_hit_cardsuv.comp").read_text(encoding="utf-8")
    need("o.w[t * 8u + 2u * c]" in cards and "o.w[t * 8u + 6u] = floatBitsToUint(layer)" in cards and "o.w[t * 8u + 7u] = ok ? 1u : 0u" in cards and "t >= pc.count" in cards,
         "rt_hit_cardsuv.comp writes the soup's eight words a triangle as the shader reads them, bounded by its count")
    need("floor(uintBitsToFloat(r.w[pc.header + t * 3u * pc.words + pc.uv + 2u]))" in cards, "the soup's layer is the omm bake's (rt_scene_omm.comp, the third word of the first corner, floored)")
    omm = (VK / "shaders" / "rt_scene_omm.comp").read_text(encoding="utf-8")
    need("layer = floor(uintBitsToFloat(r.w[header + t * 3u * pc.words + pc.uv + 2u]));" in omm and "uv[c] = vec2(uintBitsToFloat(r.w[at + pc.uv]), uintBitsToFloat(r.w[at + pc.uv + 1u]));" in omm,
         "rt_scene_omm.comp reads a card's coordinates and layer otherwise than rt_hit_cardsuv.comp does")
    off = {k: int(v) for k, v in re.findall(r"(op|meta|smeta|m|layer) (\d+)", re.search(r"resid offsets (.*)", out).group(1))}
    need(off["op"] == 0 and off["meta"] == 1024 and off["smeta"] == 1028 and off["m"] == 1032 and off["layer"] == 1176, "the residual entry's layout")
    need("if (k < 256u) return resids.res[entry].op[k];" in shader and "if (k == 256u) return resids.res[entry].meta;" in shader and "if (k == 257u) return resids.res[entry].smeta;" in shader and
         "resids.res[entry].m[k - 258u]" in shader and "resids.res[entry].layer[k - 294u]" in shader and "k < 294u" in shader, "resid_word reads the entry's 300 words in the layout of the C++ Resid")
    need("resid_word(r.resid, id >> 2u) >> ((id & 3u) * 8u)) & 0xffu" in shader and "resid_word(r.resid, 31u + 2u * id)" in shader and "resid_word(r.resid, 32u + 2u * id)" in shader and "if (id >= 124u) return 7u;" in shader,
         "the shader reads the ground's table as ground_pack packs it")
    need("r.resid >= uint(resids.res.length())" in shader and "const ivec2 texel = clamp(ivec2(floor(at * vec2(size))), ivec2(0), size - 1);" in shader, "the ground's reads are bounded")

    # 4. the pure part has no Vulkan in it
    for name in ("rt_hitrec_math.h", "rt_bindless_math.h"):
        text = (VK / name).read_text(encoding="utf-8")
        for inc in re.findall(r'#include [<"]([^>"]+)[>"]', text):
            need(not inc.startswith("vk") and "vulkan" not in inc, "%s includes %s" % (name, inc))

    # 5. nothing without the switch
    need('env_int("RX_VK_RT_HIT", 0, 0, 1)' in hrec, "RX_VK_RT_HIT is not off by default")
    need("for (int i = 0; wanted() && i < 7; i++)" in hrec and '{"hitc", "hitu", "hitp", "hitc0", "hitv", "hitb", "hita"}' in hrec, "the views are not behind the switch")
    scene = (VK / "vk_rt_scene.cpp").read_text(encoding="utf-8")
    lines = scene.splitlines()
    calls = [i for i, line in enumerate(lines) if "hrec::" in line]
    expected = ["hrec::Uv tex_uv;", "hrec::wanted()) hrec::lit_draw(gh, s, p);", "hrec::cards_wanted()) hrec::card_capture(cmd, key", "hrec::cards_wanted())   // (ours, not #727's: the cards", "hrec::card_capture(", "hrec::mode_of(v)", "hrec::wanted()) n.tex_uv = hrec::uv_of(s);", "hrec::wanted()) hrec::begin(frame);", "if (hrec::wanted())   //", "hrec::place(",
                "n.skinned ? hrec::kSkinned", "hrec::wanted()) hrec::mesh(", "hrec::wanted()) hrec::mesh(", "if (persist && hrec::wanted()) {", "!hrec::keep_row(s, frame)) T.make_urgent(s);", "hrec::wanted()) hrec::flush(cmd, count);", "(hrec::wanted() ? 208 : 0)",
                "hrec::is_mode(dm) && !getenv(\"RX_VK_RT_DEBUG_MASK\")",
                "return hrec::debug("]
    need(len(calls) == len(expected), "the scene's hooks changed: %d lines name hrec::, %d expected" % (len(calls), len(expected)))
    for i, e in zip(calls, expected):
        need(e in lines[i], "the scene's hook at line %d is not %r: %r" % (i + 1, e, lines[i]))
    # (the place hook is a statement behind the switch: the line before its call is the if)
    at = next(i for i, e in enumerate(expected) if e == "hrec::place(")
    need(lines[calls[at] - 1].lstrip().startswith("if (hrec::wanted())") and calls[at - 1] == calls[at] - 1, "hrec::place is not behind the switch")
    at = next(i for i, e in enumerate(expected) if e == "hrec::card_capture(")
    need(lines[calls[at - 1]].lstrip().startswith("if (hrec::cards_wanted())") and calls[at] == calls[at - 1] + 1, "hrec::card_capture is not behind the switch")
    need("if (hrec::is_mode(dm)) return hrec::debug(" in scene, "the debug dispatch")
    need(sum(1 for line in lines if "include \"vk_rt_hitrec.h\"" in line) == 1, "the scene includes the record's header once")
    # the other users of the table and the records are hrec's own: bindless is touched from vk_rt_hitrec.cpp and vk_rt_alphax.cpp only, and each of its entry points is behind a hook that is behind the switch
    users = [p.name for p in VK.glob("*.cpp") if "bindless::" in p.read_text(encoding="utf-8") and p.name not in ("vk_rt_bindless.cpp",)]
    need(users == ["vk_rt_alphax.cpp", "vk_rt_gi_hit.cpp", "vk_rt_hitrec.cpp", "vk_rt_path.cpp", "vk_rt_refl_buf.cpp", "vk_texture.cpp"],
         "the bindless table is used by %r (vk_texture.cpp only says a texture moved or went, rt::bindless::texture_gone; hrec's, the exact alpha test's: vk_rt_alphax.cpp, which runs only with RX_VK_RT_ALPHA=1, the path-traced mode's bounce: vk_rt_path.cpp (RX_VK_RT bit 64 with RX_VK_RT_HIT=1), the reflection buffer's trace pass: vk_rt_refl_buf.cpp, and the bounce light's hit pass: vk_rt_gi_hit.cpp, behind RX_VK_RT_GI_HIT)" % users)
    # the table's makes happen only from hrec's functions, which the scene calls only behind wanted(): begin, place, flush, debug
    need(hrec.count("bindless::ready()") >= 4, "hrec's use of the table")
    includes = re.findall(r'#include "([^"]+)"', hrec)
    need(includes[-1] == "vk_work.h", "vk_rt_hitrec.cpp: vk_work.h is not the last include")
    includes = re.findall(r'#include "([^"]+)"', bind)
    need(includes[-1] == "vk_work.h", "vk_rt_bindless.cpp: vk_work.h is not the last include")

    docs = (ROOT / "docs" / "ray-tracing.md").read_text(encoding="utf-8")
    for name in ("RX_VK_RT_HIT", "RX_VK_RT_DEBUG=hitc", "hitu"):
        need(name in docs, "docs/ray-tracing.md does not mention " + name)
    need("## Textured hits" in docs, "docs/ray-tracing.md has no Textured hits section")
    print("PASS rt hitrec: the record, five coordinate formats against Python's, every read bounded, a hit end to end, the reasons, the slots (prototype cases and a fuzz), "
          "the layout against the GLSL, the shader's bounds and bindings, nothing without RX_VK_RT_HIT")


if __name__ == "__main__":
    main()
