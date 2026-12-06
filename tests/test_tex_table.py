"""The texture table (RX_VK_TEX_TABLE): a draw's sampled textures read from an update-after-bind descriptor table
instead of descriptors pushed for each draw. The table's bookkeeping, with no Vulkan (gpu/vk/tex_table.h,
tests/tex_table_test.cpp): which entry (a copy of the table, a texture pool slot, a view class) holds what a draw would
write into it (the slot's version and the textures' destroy and pack generations), which entries may not be written
again with another key (a part not completed, the one being recorded or one the GPU still runs, filled them), and the
newest part that filled each copy. Compiled and run on made-up slots, keys and parts; and
what the table asks of a card (tex_table_fits) on made-up cards: one without any one feature, or under any one
update-after-bind limit by one descriptor, is refused with that one named.

Then the source: the switch's row (an attempt, off unless set), the one decision (tex_table_on: the switch, then the
device policy's tex_table, made by tex_table_fits from the facts create_device fills, the device made as before), the set's
layout, pool and copies, and the set bound after the per-draw set on both of its paths for a program that reads the table.

And the translation (with --headers and --spirv-val: the SPIR-V headers and SPIRV-Tools, which run_all gives it on Linux):
Eden's real IR passes and SPIR-V back end built with tests/tex_table_ir.cpp, a fragment program that samples a 2D texture
by a handle it reads from a constant buffer and a bound one (its handle in a bank the program reads nothing else of),
compares depth with another bound one and samples an integer-format texture. With the table on, the two 2D colour textures
become table descriptors (their images from the view class's array at the handle's slot, their samplers from the plain
samplers, at the table's set), the depth comparison and the integer one keep their descriptors (the draw gives a comparison
the depth dummy, which the table's entries cannot hold beside a colour view), the bound handle's bank is declared, and the
module passes spirv-val; off, no descriptor is the table's and nothing is declared at its set. Then the source: the renderer
turns it on with the table and stamps it,
and what of a program's table descriptors it keeps (fit_tex_table, cut out and run): not a fragment stage's handle word
where a storage buffer keeps its address, and none once the program's own descriptors are more than the table leaves them.

python -I -B tests/test_tex_table.py [--cxx g++] [--headers <SPIR-V headers' include> --spirv-val spirv-val]
"""
import argparse
import concurrent.futures
import os
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import block   # noqa: E402

# (spirv-val: SPIRV-Tools comes with the Linux runner's packages, not on Windows, where the translation's check is left out)
RUN_ALL_ARGS = {"linux": ["--cxx", "{cxx}", "--headers", "{spirv_headers}", "--spirv-val", "{spirv_val}"],
                "windows": ["--cxx", "{cxx}"]}
ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
OP_TYPE_IMAGE, OP_TYPE_SAMPLER, OP_TYPE_SAMPLED_IMAGE, OP_TYPE_ARRAY, OP_TYPE_POINTER = 25, 26, 27, 28, 32
OP_CONSTANT, OP_VARIABLE, OP_DECORATE = 43, 59, 71
DECORATION_BINDING, DECORATION_SET, UNIFORM_CONSTANT = 33, 34, 0


def require(text, needle, why):
    if needle not in text:
        raise SystemExit("FAIL: %s: missing %r" % (why, needle))


def check_source():
    # (the switch: an attempt, off for every PC until set, its value read by the one rule)
    rows = [line for line in (VK / "switches.def").read_text(encoding="utf-8").splitlines()
            if line.startswith("SW(RX_VK_TEX_TABLE,")]
    m = re.match(r'^SW\(RX_VK_TEX_TABLE, (\w+), (\w+), "((?:[^"\\]|\\.)*)", "((?:[^"\\]|\\.)*)"\)$', rows[0]) if len(rows) == 1 else None
    if not m or m.group(1) != "attempt" or m.group(2) != "bool" or not m.group(3).startswith("off"):
        raise SystemExit("FAIL: switches.def has no one row SW(RX_VK_TEX_TABLE, attempt, bool, \"off...\", ...): %r" % rows)
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    on = block(draw, "bool tex_table_on() {")
    require(on, 'env_on("RX_VK_TEX_TABLE")', "the switch is read by the one rule (=1 tries the table)")
    require(on, 'logf("vk: texture table: off (switch)");', "the log says the switch kept it off")
    require(on, "if (!dev.policy.tex_table) {", "the device policy decides whether the card can hold it")
    require(on, "tex_table_fits(dev.facts.tex_caps, why, sizeof why);", "the log names the need the card lacks")
    require(on, 'logf("vk: texture table: off (%s)", why);', "the log names the need the card lacks")
    if on.index('env_on("RX_VK_TEX_TABLE")') > on.index("dev.policy.tex_table") or on.index("dev.policy.tex_table") > on.index("tex_table_make()"):
        raise SystemExit("FAIL: tex_table_on: the switch, then the card, then the set are asked, in that order")

    # (the policy: the card's caps are facts filled before the policy, from the chain the device is made with)
    policy = (VK / "device_policy.h").read_text(encoding="utf-8")
    require(block(policy, "struct DeviceFacts {"), "TexTableCaps tex_caps{};", "the facts hold the card's caps")
    require(block(policy, "inline DevicePolicy device_policy(const DeviceFacts& f) {"), "p.tex_table = tex_table_fits(f.tex_caps);",
            "the policy's tex_table is tex_table_fits on the facts")
    main = (VK / "vk_main.cpp").read_text(encoding="utf-8")
    create = block(main, "bool create_device() {")
    for fill in ("t.dynamic_indexing = f.features.shaderSampledImageArrayDynamicIndexing;",
                 "t.runtime_array = f12.runtimeDescriptorArray;", "t.partially_bound = f12.descriptorBindingPartiallyBound;",
                 "t.sampled_image_update_after_bind = f12.descriptorBindingSampledImageUpdateAfterBind;",
                 "t.update_unused_while_pending = f12.descriptorBindingUpdateUnusedWhilePending;",
                 "t.stage_images = di.maxPerStageDescriptorUpdateAfterBindSampledImages;",
                 "t.set_images = di.maxDescriptorSetUpdateAfterBindSampledImages;",
                 "t.stage_samplers = di.maxPerStageDescriptorUpdateAfterBindSamplers;",
                 "t.set_samplers = di.maxDescriptorSetUpdateAfterBindSamplers;",
                 "t.stage_resources = di.maxPerStageUpdateAfterBindResources;",
                 "t.all_pools = di.maxUpdateAfterBindDescriptorsInAllPools;"):
        at = create.find(fill)
        if not 0 <= at < create.index("dev.policy = device_policy(pf);"):
            raise SystemExit("FAIL: create_device does not fill the texture table's caps before the policy: %s" % fill)
    # (the device is made as before: the queried features are its chain, none turned on or off for the table)
    for name in ("shaderSampledImageArrayDynamicIndexing", "runtimeDescriptorArray", "descriptorBindingPartiallyBound",
                 "descriptorBindingSampledImageUpdateAfterBind", "descriptorBindingUpdateUnusedWhilePending"):
        if re.search(r"\.%s\s*=[^=]" % name, create):
            raise SystemExit("FAIL: create_device sets %s: the device is made with the features as queried" % name)

    # (the set: one array of images per view class, then the samplers, each sampler id's two (an image of several levels', then
    # its one-level one: the shader picks by the view's level count), every binding partially bound and updated after bind, in
    # a pool of its own with a set per copy)
    make = block(draw, "const char* tex_table_make() {")
    for need in ("VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |\n"
                 "                   VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT",
                 "VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT", "VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT",
                 "constexpr uint32_t n = kTexClasses + 1;", "image ? kTexTableSlots : kTexTableSamplerDescs",
                 "pi.maxSets = kTexTableCopies;", "std::make_unique<TexTable>(kTexTableSlots, kTexTableCopies)",
                 "std::make_unique<TexTable>(kTexTableSamplers, kTexTableCopies)"):
        require(make, need, "tex_table_make makes the set the table needs")
    write_sampler = block(draw, "void tex_table_write_sampler(uint32_t copy, uint32_t id, bool one_level, VkSampler s) {")
    require(write_sampler, "w.dstBinding = kTexTableSamplerBinding, w.dstArrayElement = tex_table_sampler_index(id, one_level);",
            "a sampler id's two samplers are written where the shader picks them")
    dummies = block(draw, "void tex_table_dummies() {")
    require(dummies, "kTexTableSlots - 1", "each class's last entry holds the dummy view of its type")
    # (a program's layout has the table's set only when the program reads the table)
    layout = block(draw, "void ensure_layout(Program& p) {")
    require(layout, "if (table) pi.setLayoutCount = 2, pi.pSetLayouts = table_sets;",
            "the table's set joins the layout of a program that reads it only")
    # (the ray tracing patches take set 1 for their own: no lit variant of a program that reads the table)
    lit = (VK / "vk_rt_lit.cpp").read_text(encoding="utf-8")
    require(block(lit, "std::unique_ptr<Program> make(const Program& plain, int bits) {"), "if (d.from_table) return nullptr;",
            "a program that reads the table gets no lit variant (its set 1 is the table's)")
    require(layout, "const bool table = tex_table_on() && program_reads_table(p);",
            "the table's set joins the layout of a program that reads it only, and only while the table is on")
    require(block(draw, "bool program_reads_table(const Program& p) {"), "d.from_table",
            "a program reads the table when one of its texture descriptors is the table's")
    # (bound after the per-draw set on every path that binds one: the draw's (bind_descriptors, _lean, _ubo_delta), the
    # dispatch's and the mesh fallback's compute stages)
    bind = block(draw, "void tex_table_bind(VkCommandBuffer cmd, VkPipelineBindPoint bp, const Program& p) {")
    require(bind, "vkCmdBindDescriptorSets(cmd, bp, p.layout, kTexTableSet, 1, &set, 0, nullptr);", "the set is bound at its index")
    require(bind, "if (!tex_table_on()) return;", "off, the draw path is as before")
    body = block(draw, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    pushed = body.index("if (!same_desc || pre_recorded) {")
    if not pushed < body.index("tex_table_bind(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);") < body.index("push_constants(cmd, p, &at);"):
        raise SystemExit("FAIL: draw binds the table's set after its per-draw set (or its reuse), before the draw")
    for after in ("if (!bind_descriptors(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p)) return false;",
                  "if (!(draw_overhead_lean_mode ? bind_descriptors_lean : bind_descriptors)(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p)) SKIP_HERE();"):
        require(draw, after + "\n    tex_table_bind(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, p);", "a compute bind binds the table's set after it")
    require(block(draw, "void descriptors_disturbed() {"), "table_bound()", "a disturbed bind point binds the table's set again")
    # (the draw side, Task 5: a table descriptor has no descriptor of its own (its binding kept, count 0), the build writes
    # none for it on any path (bind_descriptors, _lean, _ubo_delta and reuse all push what it built), and the scan writes it
    # into the table after the build, ending the part on a conflict and building again in the next)
    require(layout, "n = d.from_table ? 0u : n;", "a table descriptor's binding has no descriptor of its own")
    require(layout, "p.reads_table = table;", "whether a program reads the table is kept with it")
    require(bind, "if (!p.reads_table) {", "the bind asks the program's kept answer, not its descriptors")
    build = block(draw, "void build_descriptors(const NvnState& s, const Program& p) {")
    require(build, "if (d.from_table) { binding++; continue; }", "the build writes nothing for a table descriptor")
    for where, marker, scan, plain in (("draw", "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {",
                                        "tex_table_scan(s, p, fb_depth, ", "tex_table_part_end(cmd, !d.mesh)"),
                                       ("dispatch", "void dispatch(VkCommandBuffer cmd, NvnState& s,",
                                        "tex_table_scan(s, p, nullptr, ", "tex_table_part_end(cmd, false)")):
        fn = block(draw, marker)
        at = fn.index("build_descriptors(s, p);")
        steps = [fn.index(scan + "false)", at), fn.index(plain, at), fn.index("build_descriptors(s, p);", at + 1),
                 fn.index(scan + "true)", at)]
        if steps != sorted(steps) or "if (scan == TableScan::Refused) {" not in fn:
            raise SystemExit("FAIL: %s scans its table descriptors after its build; a conflict ends the part, builds again and "
                             "scans again (forced); a refused scan leaves it out" % where)
    require(block(draw, "void draw_flush_recording(int slot) {"), "tex_table_release(&r);", "a part's end lets its copy go")
    require(make, "vkGetDescriptorSetLayoutSupport(dev.device, &li, &support);", "the driver is asked whether the set can be made")
    require(make, 'return "the driver does not support its set\'s layout";', "a set the driver cannot make turns the table off")
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    end = block(replay, "bool table_part_end(VkCommandBuffer& cmd, bool plain_draw) {")
    for need in ("split_part(cmd);", "if (rec_cur == was) return false;", "st_table_ends++;", "table_cmd_moved = true;",
                 "part_ends_before_draw() && !plain_draw"):
        require(end, need, "the table's part end: split_part's, counted only when it ended the part, the replay told, and "
                "only before a plain draw where parts begin only there")
    require(replay, "if (table_cmd_moved) table_cmd_moved = false, cmd = rec_cur->cmd;", "the replay goes on in the new part")
    require(replay, 'for the texture table (%.2f an image entry', "the parts the table ended are counted a frame")

    # (the renderer's side of the translation: the table where it is on, and the programs made with it stamped apart)
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    require(block(shader, "Shader::HostTranslateInfo host_info() {"), "h.support_texture_table = tex_table_on();",
            "the translation is given the table where it is on")
    require(block(shader, "uint64_t translator_stamp() {"), "if (tex_table_on()) {",
            "programs translated with the table must not share the cache of those translated without it")


def build_fixture(cxx, flags, sources, exe):
    """What one compiler call with every source builds, made one object a source, as many at once as there are CPUs,
    then linked: the same program, faster, and each object one a compiler cache can keep"""
    (exe.parent / "obj").mkdir()
    objs = [exe.parent / "obj" / ("%03d.o" % i) for i in range(len(sources))]
    with concurrent.futures.ThreadPoolExecutor(os.cpu_count() or 2) as pool:
        list(pool.map(lambda job: subprocess.run([cxx, *flags, "-c", str(job[0]), "-o", str(job[1])], check=True),
                      zip(sources, objs)))
    subprocess.run([cxx, *map(str, objs), "-o", str(exe)], check=True)


def table_geometry():
    """tex_table.h's set, its arrays' lengths (images, samplers: each id's two), where an id's one-level sampler is, the binding
    of a 2D view's images and of the samplers"""
    header = (VK / "tex_table.h").read_text(encoding="utf-8")
    def number(name):
        return int(re.search(r"constexpr uint32_t %s = (\d+);" % name, header).group(1))
    classes = [c.strip() for c in re.search(r"enum class TexClass : uint8_t \{([^}]*)\}", header).group(1).split(",")]
    if "constexpr uint32_t kTexTableSamplerBinding = kTexClasses;" not in header:
        raise SystemExit("FAIL: tex_table.h: the samplers are no longer the binding after the view classes'")
    ids = number("kTexTableSamplers")
    return number("kTexTableSet"), number("kTexTableSlots"), 2 * ids, ids, classes.index("Tex2D"), classes.index("Count")


def query_levels(path):
    """How many OpImageQueryLevels (106) a module has"""
    data = path.read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    n, i = 0, 5
    while i < len(words):
        n += (words[i] & 0xFFFF) == 106
        i += words[i] >> 16
    return n


def resources(path):
    """A module's descriptors of images and samplers (its UniformConstant variables), sorted: (set, binding, kind, count),
    kind ("sampler",), ("combined",) (an image and its sampler) or ("image", dim, depth); and its 32-bit constants' values"""
    data = path.read_bytes()
    words = struct.unpack("<%dI" % (len(data) // 4), data)
    kinds, arrays, constants, pointers, variables, decorations = {}, {}, {}, {}, {}, {}
    i = 5
    while i < len(words):
        count, op = words[i] >> 16, words[i] & 0xFFFF
        operands = words[i + 1:i + count]
        if op == OP_TYPE_IMAGE:
            kinds[operands[0]] = ("image", operands[2], operands[3])
        elif op == OP_TYPE_SAMPLER:
            kinds[operands[0]] = ("sampler",)
        elif op == OP_TYPE_SAMPLED_IMAGE:
            kinds[operands[0]] = ("combined",)
        elif op == OP_TYPE_ARRAY:
            arrays[operands[0]] = (operands[1], operands[2])
        elif op == OP_CONSTANT and count == 4:
            constants[operands[1]] = operands[2]
        elif op == OP_TYPE_POINTER:
            pointers[operands[0]] = operands[2]
        elif op == OP_VARIABLE and operands[2] == UNIFORM_CONSTANT:
            variables[operands[1]] = operands[0]
        elif op == OP_DECORATE and operands[1] in (DECORATION_SET, DECORATION_BINDING):
            decorations.setdefault(operands[0], {})[operands[1]] = operands[2]
        i += count
    found = []
    for variable, pointer in variables.items():
        element, length = pointers[pointer], 1
        if element in arrays:
            element, length = arrays[element][0], constants[arrays[element][1]]
        found.append((decorations[variable][DECORATION_SET], decorations[variable][DECORATION_BINDING], kinds[element], length))
    return sorted(found), set(constants.values())


def check_translation(cxx, headers, spirv_val):
    """tests/tex_table_ir.cpp built with Eden's real passes and back end and run: its descriptors and modules, as the module
    docstring says"""
    sources = sorted({p for directory in ("eden/shader_recompiler/backend/spirv", "eden/shader_recompiler/frontend/ir",
                                          "eden/shader_recompiler/ir_opt", "sirit/src")
                      for p in (VK / directory).rglob("*.cpp")})
    flags = ["-std=c++20", "-include", str(VK / "compat" / "longshot_env.h"), "-O1", "-D_CRT_SECURE_NO_WARNINGS",
             "-DVK_NO_PROTOTYPES", "-DMKWVK_INCLUDES=2"]
    for header in ("algorithm", "cstdio", "cstdlib", "cstring", "functional", "string", "vector"):
        flags += ["-include", header]
    flags += ["-I" + str(p) for p in (VK / "compat", ROOT / "gpu/compat", VK / "eden", ROOT / "gpu/third_party/suyu",
                                      VK / "sirit/include", VK / "sirit/src", headers, VK)]
    work = ROOT / "work"
    work.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="tex-table-ir-", dir=work) as temp:
        folder = Path(temp).resolve()
        exe = folder / "fixture.exe"
        build_fixture(cxx, flags, [ROOT / "tests" / "tex_table_ir.cpp", *sources], exe)
        run = subprocess.run([str(exe), str(folder)], check=True, capture_output=True, text=True)
        # (--uniform-buffer-standard-layout: the renderer's device has it, so the constant buffers are u32 arrays of stride 4,
        # as run_all's SPIR-V fixtures validate them)
        for module in ("table-on", "table-off"):
            subprocess.run([spirv_val, "--target-env", "vulkan1.3", "--uniform-buffer-standard-layout",
                            str(folder / (module + ".spv"))], check=True)
        on, on_constants = resources(folder / "table-on.spv")
        off, off_constants = resources(folder / "table-off.spv")
        levels_on, levels_off = query_levels(folder / "table-on.spv"), query_levels(folder / "table-off.spv")
    # (the 2D textures' handles in c3 and, bound, in c2, which the program reads nothing else of; the depth comparison and the
    # integer texture keep their descriptors: the draw gives a comparison the depth dummy, and the table's views are float)
    expected = {"table-on texture c2+0x48 depth=1 integer=0 table=0", "table-on texture c2+0x58 depth=0 integer=0 table=1",
                "table-on texture c3+0x10 depth=0 integer=0 table=1", "table-on texture c3+0x20 depth=0 integer=1 table=0",
                "table-on cbuf c2", "table-on cbuf c3",
                "table-off texture c2+0x48 depth=1 integer=0 table=0", "table-off texture c2+0x58 depth=0 integer=0 table=0",
                "table-off texture c3+0x10 depth=0 integer=0 table=0", "table-off texture c3+0x20 depth=0 integer=1 table=0",
                "table-off cbuf c3"}
    if set(run.stdout.splitlines()) != expected:
        raise SystemExit("FAIL: the fixture's descriptors are not the ones expected:\n%s" % run.stdout)
    table_set, slots, samplers, one_level, tex2d, plain = table_geometry()
    dim_2d = 1
    want = sorted([(table_set, tex2d, ("image", dim_2d, 0), slots), (table_set, plain, ("sampler",), samplers)])
    if [r for r in on if r[0] == table_set] != want:
        raise SystemExit("FAIL: with the table, its 2D images and its plain samplers, and no other array, at set %d: %r, not %r"
                         % (table_set, on, want))
    if [r[2:] for r in on if r[0] != table_set] != [(("combined",), 1)] * 2:
        raise SystemExit("FAIL: with the table, the depth comparison and the integer texture keep descriptors of their own: %r"
                         % on)
    if not {slots - 1, 0xFFFFF, one_level} <= on_constants:
        raise SystemExit("FAIL: with the table, the image is the class's array at the handle's slot (its low 20 bits), "
                         "clamped to the last entry, and an image of one level's sampler is the id's one-level one")
    if levels_on != levels_off + 2:
        raise SystemExit("FAIL: with the table, each of its two textures asks its view's level count to pick its sampler "
                         "(%d level queries, %d without)" % (levels_on, levels_off))
    if [r[2:] for r in off] != [(("combined",), 1)] * 4 or {slots - 1, 0xFFFFF} & off_constants:
        raise SystemExit("FAIL: without the table, each texture is a descriptor of its own, as before: %r" % off)


# (fit_tex_table cut out of vk_shader.cpp, with vk_draw.cpp's handle_is_storage_pointer it asks, over descriptors of their
# fields alone)
FIT_PRELUDE = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>
#include "tex_table.h"
using u32 = uint32_t;
namespace Shader {
struct Descriptor { u32 count = 1; };
struct StorageBufferDescriptor { u32 cbuf_index, cbuf_offset, count; };
struct TextureDescriptor {
    u32 cbuf_index = 0, cbuf_offset = 0, count = 1, size_shift = 3, handle_program = ~0U;
    bool handle_is_pointer_word = false, from_table = false;
};
struct Info {
    std::vector<Descriptor> constant_buffer_descriptors, texture_buffer_descriptors, image_buffer_descriptors, image_descriptors;
    std::vector<StorageBufferDescriptor> storage_buffers_descriptors;
    std::vector<TextureDescriptor> texture_descriptors;
};
}
namespace mkwvk {
int logged = 0;
void logf(const char*, ...) { ++logged; }
"""
FIT_CHECKS = r"""
}
int main() {
    int failures = 0;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) std::fprintf(stderr, "FAIL: %s\n", what), ++failures;
    };
    const auto table = [](u32 index, u32 offset) {
        Shader::TextureDescriptor d;
        d.cbuf_index = index, d.cbuf_offset = offset, d.from_table = true;
        return d;
    };
    // (a storage buffer's address at c0[0x520..0x528): a fragment stage's handle word there binds no texture, the draw's rule;
    // the word after it is a handle, and so is that word in another stage)
    Shader::Info vs, fs;
    fs.storage_buffers_descriptors = vs.storage_buffers_descriptors = {{0, 0x520, 1}};
    fs.texture_descriptors = {table(0, 0x524), table(0, 0x528)};
    vs.texture_descriptors = {table(0, 0x524)};
    mkwvk::fit_tex_table(1, {&vs, &fs}, &fs);
    expect(!fs.texture_descriptors[0].from_table, "a fragment stage's handle word where a storage buffer keeps its address is no table's");
    expect(fs.texture_descriptors[1].from_table, "the word past the address is the table's");
    expect(vs.texture_descriptors[0].from_table, "another stage's word there is the table's, a handle as the draw reads it");
    // (the program's own descriptors, every stage's of every kind, the table's too, at most the room the table leaves them)
    Shader::Info a, b;
    a.texture_descriptors = {table(2, 0x40)};
    b.image_descriptors = {{mkwvk::kTexTablePerDrawRoom - 1}};
    mkwvk::fit_tex_table(2, {&a, &b, nullptr}, nullptr);
    expect(a.texture_descriptors[0].from_table, "a program whose own descriptors fill the room reads the table");
    b.constant_buffer_descriptors.push_back({});
    mkwvk::fit_tex_table(3, {&a, &b, nullptr}, nullptr);
    expect(!a.texture_descriptors[0].from_table, "a program with one more of its own reads none of its textures from the table");
    expect(mkwvk::logged == 1, "the first such program is logged");
    a.texture_descriptors[0].from_table = true;
    mkwvk::fit_tex_table(4, {&a, &b}, nullptr);
    expect(!a.texture_descriptors[0].from_table && mkwvk::logged == 1, "the others are not");
    if (!failures) std::puts("fit checks passed");
    return failures ? 1 : 0;
}
"""


def check_fit(cxx):
    """fit_tex_table: what of a program's table descriptors it keeps"""
    shader = (VK / "vk_shader.cpp").read_text(encoding="utf-8")
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    source = FIT_PRELUDE + block(draw, "bool handle_is_storage_pointer(") + "\n" + block(shader, "void fit_tex_table(") + FIT_CHECKS
    with tempfile.TemporaryDirectory(prefix="tex-table-fit-") as tmp:
        src, exe = Path(tmp) / "fit.cpp", Path(tmp) / "fit"
        src.write_text(source, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], check=True, capture_output=True, text=True, timeout=60)
    if run.stdout.strip() != "fit checks passed":
        raise SystemExit("FAIL: the fit check did not report its checks: %r" % run.stdout)


# (vk_draw.cpp's scan cut out with the records it keeps, the ring's hold and release, over a made-up texture pool, sampler
# book and recording parts: what it writes into which copy, and what it does for each texture as the per-draw path does)
SCAN_PRELUDE = r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>
#include "tex_table.h"
typedef struct VkImageView_T* VkImageView;
typedef struct VkSampler_T* VkSampler;
typedef struct VkDescriptorSetLayout_T* VkDescriptorSetLayout;
typedef struct VkDescriptorPool_T* VkDescriptorPool;
typedef struct VkDescriptorSet_T* VkDescriptorSet;
#define VK_NULL_HANDLE nullptr
enum VkImageLayout { VK_IMAGE_LAYOUT_GENERAL = 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4 };
enum VkImageViewType { VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE,
                       VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_CUBE_ARRAY };
enum VkFormat { VK_FORMAT_UNDEFINED };
constexpr uint32_t VK_SHADER_STAGE_FRAGMENT_BIT = 0x10, VK_SHADER_STAGE_COMPUTE_BIT = 0x20;
namespace Shader {
enum class TextureType { Color1D, ColorArray1D, Color2D, ColorArray2D, Color3D, ColorCube, ColorArrayCube };
struct TextureDescriptor { TextureType type = TextureType::Color2D; bool from_table = true; uint32_t handle = 0; };
struct Info { std::vector<TextureDescriptor> texture_descriptors; };
}
namespace mkwvk {
struct Stage { Shader::Info info; uint32_t vk_stage = VK_SHADER_STAGE_FRAGMENT_BIT; int nvn_stage = 0; };
struct Program { uint64_t key = 0x1234; std::vector<Stage> stages; };
struct NvnState {};
#define FINE_SCOPE(ph) (void)0
#define FINE_N(c, n) (void)0
namespace tex_desc_memo {   // (the c2 reader: the harness's handles are handle_of's)
bool c2_can_read(int, const Shader::TextureDescriptor&) { return false; }
uint32_t c2_handle_of(const NvnState&, int, const Shader::TextureDescriptor&, uint32_t) { return 0; }
}
struct Texture { uint32_t id = 0, levels = 1; bool gpu_written = false, depth = false; };
bool is_depth_texture(const Texture* t) { return t && t->depth; }
template <class D> uint32_t handle_of(const NvnState&, const Stage&, const D& d, uint32_t) { return d.handle; }
TexClass tex_class_of(Shader::TextureType t) { return t == Shader::TextureType::ColorArray2D ? TexClass::Tex2DArray : TexClass::Tex2D; }
constexpr VkImageViewType kTexClassView[kTexClasses] = {VK_IMAGE_VIEW_TYPE_1D, VK_IMAGE_VIEW_TYPE_1D_ARRAY, VK_IMAGE_VIEW_TYPE_2D,
                                                        VK_IMAGE_VIEW_TYPE_2D_ARRAY, VK_IMAGE_VIEW_TYPE_3D, VK_IMAGE_VIEW_TYPE_CUBE,
                                                        VK_IMAGE_VIEW_TYPE_CUBE_ARRAY};
// (the texture pool: slot -> texture and version; the generations; the textures gone, by generation)
std::map<uint32_t, Texture*> pool;
std::map<uint32_t, uint32_t> versions;
uint64_t dgen = 1, pgen = 1;
uint32_t epoch = 1;
std::vector<std::pair<uint64_t, uint32_t>> gone;
int touches, resolves;
bool upload_defer_ok;
uint32_t texture_slot_version(int slot) { return versions[(uint32_t)slot]; }
uint64_t texture_destroy_generation() { return dgen; }
uint64_t texture_pack_generation() { return pgen; }
uint32_t texture_epoch() { return epoch; }
bool texture_still_resolved(uint32_t id, uint64_t since, uint64_t now) {
    if (!id) return false;
    for (const auto& [g, i] : gone)
        if (g > since && g <= now && i == id) return false;
    return true;
}
bool texture_touch_quick(Texture*, bool) { return ++touches, true; }
Texture* texture_touch(Texture* t, bool) { return t; }
enum class ViewUse { Sample, Storage };
VkImageView view_for(const Texture* t) { return reinterpret_cast<VkImageView>((uintptr_t)0x10000 + t->id * 16); }
VkImageView texture_view_of(uint32_t handle, VkImageViewType, ViewUse, VkFormat, Texture** out) {
    ++resolves;
    const auto it = pool.find(handle & 0xFFFFF);
    Texture* t = it == pool.end() ? nullptr : it->second;
    *out = t;
    return t ? view_for(t) : VK_NULL_HANDLE;
}
struct { VkImageView view[7]{}; } dummies;
struct { bool null_descriptor = false; } dev;
std::vector<const Texture*> sampled;
std::vector<const Texture*>& draw_sampled() { return sampled; }
struct DescWriter {
    struct DepthSample { Texture* tex; size_t img_index; static constexpr size_t kTable = ~size_t(0); };
    std::vector<DepthSample> depth_samples;
} writer;
DescWriter& dw() { return writer; }
std::vector<uint32_t> fp;
void desc_fp_note(uint32_t h) { fp.push_back(h); }
int64_t st_dummy_textures;
bool aniso_row = true;   // (the menu's anisotropy: one_level's sampler is another sampler only with it)
uintptr_t sampler_reg = 0;   // (a registration that changes what an id's samplers are)
VkSampler sampler_for(int id, bool, bool one_level) {
    return reinterpret_cast<VkSampler>((uintptr_t)0x100000 + sampler_reg * 0x10000 + id * 4 + (aniso_row && one_level ? 1 : 0));
}
struct { std::atomic<uint64_t> retired_gen{0}; std::atomic<bool> watching{false}; } sampler_book;
uint64_t sampler_registrations_generation() { return 1 + sampler_reg; }   // (sampler_for's cache, and the memo's, by it)
uint64_t texture_frame_no() { return 0; }
uint64_t part_now = 1, parts_done = 0;
std::vector<uint64_t> waited;
uint64_t recording_part_now() { return part_now; }
uint64_t recording_parts_done() { return parts_done; }
void recording_part_wait(uint64_t part) { waited.push_back(part), parts_done = std::max(parts_done, part); }
int recording, other_recording;
const void* cur = &recording;
struct Write { uint32_t copy, slot; TexClass c; VkImageView view; VkImageLayout layout; };
std::vector<Write> writes;
struct SamplerWrite { uint32_t copy, id; bool one_level; VkSampler s; };
std::vector<SamplerWrite> sampler_writes;
void tex_table_write(uint32_t copy, uint32_t slot, TexClass c, VkImageView v, VkImageLayout l) { writes.push_back({copy, slot, c, v, l}); }
void tex_table_write_sampler(uint32_t copy, uint32_t id, bool one_level, VkSampler s) {
    sampler_writes.push_back({copy, id, one_level, s});
}
int logged;
void logf(const char*, ...) { ++logged; }
"""
SCAN_CHECKS = r"""
void ring_fresh() {
    tex_ring = TexTableRing{};
    tex_ring.images = std::make_unique<TexTable>(kTexTableSlots, kTexTableCopies);
    tex_ring.samplers = std::make_unique<TexTable>(kTexTableSamplers, kTexTableCopies);
    tex_ring.records.resize((size_t)kTexTableSlots * kTexClasses);
    tex_ring.memo.resize(kTexTableMemo);
}
}  // namespace mkwvk
using namespace mkwvk;
int failures;
void expect(bool ok, const char* what) {
    if (!ok) std::fprintf(stderr, "FAIL: %s\n", what), ++failures;
}
Program one(uint32_t handle, Shader::TextureType type = Shader::TextureType::Color2D) {
    Program p;
    p.stages.resize(1);
    p.stages[0].info.texture_descriptors.push_back({type, true, handle});
    return p;
}
TableScan scan(const Program& p, const Texture* fb_depth = nullptr, bool forced = false) {
    sampled.clear(), writer.depth_samples.clear(), fp.clear(), writes.clear(), sampler_writes.clear();
    return tex_table_scan(NvnState{}, p, fb_depth, forced);
}
int main() {
    for (int i = 0; i < 7; i++) dummies.view[i] = reinterpret_cast<VkImageView>((uintptr_t)0x900 + i);
    Texture a{1, 8}, b{2, 8}, lone{3, 1}, shadow{4, 1, false, true}, drawn{5, 8, true};
    pool[5] = &a, versions[5] = 1;
    const uint32_t h5 = 5 | 7u << 20;
    const Program p5 = one(h5);

    // (the ring: each part goes on in the copy the part before filled, though the GPU still runs that part, waiting for none;
    // the copy keeps what it holds)
    ring_fresh();
    for (uint64_t part = 1; part <= 4; part++) {
        part_now = part;
        expect(scan(p5) == TableScan::Written, "a part's first draw is written");
        expect(tex_ring.held && tex_ring.copy == 0 && waited.empty(), "every part fills the copy the part before filled, waiting for none");
        expect(part == 1 ? writes.size() == 1 && sampler_writes.size() == 2 : writes.empty() && sampler_writes.empty(),
               "its entries written once, then current in the parts after");
        tex_table_release(&other_recording);
        expect(tex_ring.held, "only the recording that holds the copy lets it go");
        tex_table_release(cur);
        expect(!tex_ring.held, "a part's end lets its copy go");
    }
    // (another texture at a slot a part the GPU still runs filled: the part ends; forced (the part could not end), it is
    // written over once that part completed, waited for)
    part_now = 5;
    versions[5] = 2, pool[5] = &b;
    expect(scan(p5) == TableScan::Conflict && !tex_ring.conflict_sampler, "a slot a running part filled, registered anew, ends the part");
    expect(scan(p5, nullptr, true) == TableScan::Written && waited.size() == 1 && waited[0] == 4 && writes.size() == 1 &&
               writes[0].view == view_for(&b), "forced, it is written over once the part that filled it completed");
    // (the part after a conflict moves to another copy: the one whose newest part is the oldest, never filled here)
    tex_table_release(cur);
    part_now = 6, waited.clear();
    expect(scan(p5) == TableScan::Written && tex_ring.copy == 1 && waited.empty() && writes.size() == 1 && writes[0].copy == 1,
           "after a conflict the next part moves to a copy no running part filled, waiting for none");
    tex_table_release(cur);
    part_now = 7;
    versions[5] = 3, pool[5] = &a;
    expect(scan(p5) == TableScan::Conflict, "again");
    tex_table_release(cur);
    part_now = 8;
    expect(scan(p5) == TableScan::Written && tex_ring.copy == 2 && waited.empty(), "it moves to the copy never filled");
    tex_table_release(cur);
    part_now = 9;
    versions[5] = 4, pool[5] = &b;
    expect(scan(p5) == TableScan::Conflict, "and again");
    tex_table_release(cur);
    part_now = 10;
    expect(scan(p5) == TableScan::Written && tex_ring.copy == 0 && waited.size() == 1 && waited[0] == 5,
           "to the copy whose newest part is the oldest, that part waited for while the GPU still runs it");
    // (a slot registered anew where only parts that completed filled it: written, no conflict)
    tex_table_release(cur);
    part_now = 11, parts_done = 10;
    versions[5] = 5, pool[5] = &a;
    expect(scan(p5) == TableScan::Written && writes.size() == 1 && tex_ring.copy == 0, "an entry only completed parts read is written over");
    tex_table_release(cur);
    pool[5] = &a, versions[5] = 1;

    // (a part's entries: written once, then current)
    ring_fresh();
    part_now = 10, parts_done = 9, waited.clear();
    expect(scan(p5) == TableScan::Written, "a draw is written");
    expect(writes.size() == 1 && writes[0].slot == 5 && writes[0].c == TexClass::Tex2D && writes[0].view == view_for(&a) &&
               writes[0].layout == VK_IMAGE_LAYOUT_GENERAL, "its view at its handle's slot of its class, GENERAL");
    expect(sampler_writes.size() == 2 && sampler_writes[0].id == 7 && sampler_writes[1].id == 7 && sampler_writes[0].copy == writes[0].copy &&
               !sampler_writes[0].one_level && sampler_writes[0].s == sampler_for(7, false, false) && sampler_writes[1].one_level &&
               sampler_writes[1].s == sampler_for(7, false, true),
           "its sampler at the handle's sampler id, in the same copy");
    expect(fp.size() == 1 && fp[0] == h5, "its handle noted for descriptor reuse");
    int was = resolves;
    expect(scan(p5) == TableScan::Written && writes.empty() && sampler_writes.empty() && resolves == was,
           "the same draw again writes and resolves nothing");
    gone.push_back({++dgen, 99});
    expect(scan(p5) == TableScan::Written && writes.empty() && resolves == was, "another texture's going leaves the entry standing");
    epoch++;
    int touched = touches;
    scan(p5), scan(p5);
    expect(touches == touched + 1, "a texture is touched once a submission");

    // (the GPU wrote it: in draw_sampled, written and current alike)
    pool[6] = &drawn, versions[6] = 1;
    const Program p6 = one(6 | 7u << 20);
    scan(p6);
    expect(sampled.size() == 1 && sampled[0] == &drawn, "a texture the GPU wrote is in draw_sampled when written");
    scan(p6);
    expect(sampled.size() == 1 && sampled[0] == &drawn, "and when its entry holds it already");
    scan(p5);
    expect(sampled.empty(), "one the GPU did not write is not");

    // (a slot registered anew within the part: the entry its draws read is another's: the part ends; forced, written over)
    versions[5] = 2, pool[5] = &b;
    expect(scan(p5) == TableScan::Conflict && writes.empty(), "an entry the part filled with another texture ends the part");
    expect(!tex_ring.conflict_sampler, "counted as an image entry's");
    expect(scan(p5, nullptr, true) == TableScan::Written && writes.size() == 1 && writes[0].view == view_for(&b),
           "forced, it is written over");
    // (the next part: another copy, written without a conflict)
    const uint32_t first = tex_ring.copy;
    tex_table_release(cur);
    part_now = 11;
    expect(scan(p5) == TableScan::Written && tex_ring.copy != first && writes.size() == 1 && writes[0].copy == tex_ring.copy,
           "the next part fills another copy");
    // (its texture's going: resolved again, a new key)
    gone.push_back({++dgen, b.id});
    was = resolves;
    expect(scan(p5) == TableScan::Conflict && resolves == was + 1, "its own texture's going resolves the slot again");
    tex_table_release(cur);
    part_now = 12, parts_done = 11;
    expect(scan(p5) == TableScan::Written && writes.size() == 1, "in a new part it is written");

    // (nothing at the handle: the class's dummy; handle 0 is no texture missing)
    const int64_t dummies_before = st_dummy_textures;
    const Program p0 = one(0);
    expect(scan(p0) == TableScan::Written && writes.size() == 1 && writes[0].slot == 0 &&
               writes[0].view == dummies.view[VK_IMAGE_VIEW_TYPE_2D] && writes[0].layout == VK_IMAGE_LAYOUT_GENERAL,
           "handle 0: the dummy of its class at slot 0");
    expect(st_dummy_textures == dummies_before, "handle 0 is not counted as a texture missing");
    const Program p9 = one(9 | 7u << 20, Shader::TextureType::ColorArray2D);
    expect(scan(p9) == TableScan::Written && writes.size() == 1 && writes[0].slot == 9 && writes[0].c == TexClass::Tex2DArray &&
               writes[0].view == dummies.view[VK_IMAGE_VIEW_TYPE_2D_ARRAY], "an unregistered slot: the dummy of its class");
    expect(st_dummy_textures == dummies_before + 1, "and counted as a texture missing");
    expect(scan(p9) == TableScan::Written && writes.empty(), "the dummy's entry is current for the next draw");
    gone.push_back({++dgen, 98});
    expect(scan(p9) == TableScan::Written && writes.empty(), "a dummy resolved again is the same entry: no conflict");
    pool[9] = &a, versions[9] = 1;
    expect(scan(p9) == TableScan::Conflict, "a texture registered where the part wrote the dummy ends the part");

    // (a depth image: read-only, in depth_samples; the draw's depth target it writes: GENERAL, another key)
    pool[11] = &shadow, versions[11] = 1;
    const Program p11 = one(11 | 8u << 20);
    expect(scan(p11) == TableScan::Written && writes.size() == 1 && writes[0].layout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
           "a depth image is written read-only");
    expect(writer.depth_samples.size() == 1 && writer.depth_samples[0].tex == &shadow &&
               writer.depth_samples[0].img_index == DescWriter::DepthSample::kTable, "and noted as a depth sample of the table");
    expect(scan(p11, &shadow) == TableScan::Conflict, "the same image while the draw writes it as its depth target: another layout");
    expect(scan(p11, &shadow, true) == TableScan::Written && writes.size() == 1 && writes[0].layout == VK_IMAGE_LAYOUT_GENERAL,
           "written GENERAL");

    // (past the table: the shader clamps to the dummy; nothing written there, said once; its sampler still is)
    logged = 0;
    const Program past = one((kTexTableSlots - 1) | 9u << 20), far = one(0xFFFFF | 10u << 20);
    expect(scan(past) == TableScan::Written && writes.empty() && sampler_writes.size() == 2 && sampler_writes[0].id == 9,
           "the table's last slot is never written, its sampler is");
    expect(scan(far) == TableScan::Written && writes.empty() && logged == 1, "nor any past it, said once");

    // (one draw sampling a mipmapped image and an image of one level through one sampler id, the row on: the id's entry holds
    // both samplers and the shader picks, so the draw agrees with itself and with the part. Sampler 7's entry the part filled
    // and its draws read: a registration that changes the id's samplers within the part ends it)
    pool[12] = &lone, versions[12] = 1;
    Program both = one(5 | 7u << 20);
    both.stages[0].info.texture_descriptors.push_back({Shader::TextureType::Color2D, true, 12 | 7u << 20});
    expect(scan(both) == TableScan::Written && sampler_writes.empty(),
           "a draw sampling a mipmapped and a one-level image through one sampler id ends no part");
    expect(scan(both) == TableScan::Written, "nor does the next one");
    sampler_reg = 1;
    expect(scan(both) == TableScan::Conflict && tex_ring.conflict_sampler,
           "a sampler id registered anew within the part that filled its entry ends it");
    sampler_reg = 0;

    // (the memo carried into the next part: its texture touched once in the new submission, its entries, current in the
    // copy, filled for the part with nothing resolved or written; carried into a copy that lacks them, written there as the
    // slow path writes them)
    Texture carried{6, 8, true};
    pool[14] = &carried, versions[14] = 1;
    const Program p14 = one(14 | 7u << 20);
    tex_table_release(cur);
    ring_fresh();
    part_now = 20, parts_done = 19, waited.clear();
    expect(scan(p14) == TableScan::Written && writes.size() == 1, "a part's draw is written");
    const uint32_t copy20 = tex_ring.copy;
    tex_table_release(cur);
    part_now = 21, epoch++;
    was = resolves, touched = touches;
    expect(scan(p14) == TableScan::Written && tex_ring.copy == copy20 && writes.empty() && sampler_writes.empty() && resolves == was,
           "the next part's draw: the memo's, its entries current in the copy, nothing resolved or written");
    expect(touches == touched + 1 && sampled.size() == 1 && sampled[0] == &carried && fp.size() == 1 && fp[0] == (14 | 7u << 20),
           "a carried texture is touched in the new submission, in draw_sampled and noted, as the slow path does");
    expect(scan(p14) == TableScan::Written && writes.empty() && sampler_writes.empty() && touches == touched + 1 &&
               sampled.size() == 1, "then the memo's within the part");
    // (a conflict elsewhere moves the next part to another copy)
    pool[16] = &lone, versions[16] = 1;
    const Program p16 = one(16 | 7u << 20);
    expect(scan(p16) == TableScan::Written, "another slot is written");
    versions[16] = 2;
    expect(scan(p16) == TableScan::Conflict, "and registered anew within the part");
    tex_table_release(cur);
    part_now = 22, parts_done = 21;
    was = resolves;
    expect(scan(p14) == TableScan::Written && tex_ring.copy != copy20 && writes.size() == 1 && writes[0].copy == tex_ring.copy &&
               writes[0].slot == 14 && writes[0].view == view_for(&carried) && writes[0].layout == VK_IMAGE_LAYOUT_GENERAL &&
               sampler_writes.size() == 2 && sampler_writes[0].s == sampler_for(7, false, false) &&
               sampler_writes[1].s == sampler_for(7, false, true) && resolves == was,
           "carried into a copy without them, the memo's entries are written there, nothing resolved");
    pool[14] = &b, versions[14] = 2;
    expect(scan(p14) == TableScan::Conflict && resolves == was + 1, "a slot registered anew within the part is no memo's");
    tex_table_release(cur);
    part_now = 23, parts_done = 22;
    expect(scan(p14) == TableScan::Written && writes.size() == 1 && writes[0].view == view_for(&b), "in the next part it is written");
    tex_table_release(cur);
    part_now = 24, parts_done = 23;
    sampler_book.retired_gen++;
    was = resolves;
    expect(scan(p14) == TableScan::Written && writes.empty() && sampler_writes.size() == 2 && resolves == was,
           "a sampler retired between parts: the samplers looked up again and written with the new hold's key");

    // (nothing to write where the device has no null descriptor and no dummy: refused, as bind_descriptors refuses it)
    dummies.view[VK_IMAGE_VIEW_TYPE_2D] = VK_NULL_HANDLE;
    expect(scan(one(13 | 7u << 20)) == TableScan::Refused, "no dummy and no null descriptor: refused");
    dev.null_descriptor = true;
    expect(scan(one(13 | 7u << 20)) == TableScan::Written && writes.size() == 1 && !writes[0].view,
           "with the null descriptor, a null view");
    if (!failures) std::puts("scan checks passed");
    return failures ? 1 : 0;
}
"""


def check_scan(cxx):
    """tex_table_scan with what it keeps, cut out of vk_draw.cpp and run"""
    draw = (VK / "vk_draw.cpp").read_text(encoding="utf-8")
    memo_bits = re.search(r"^constexpr uint32_t kTexTableMemoBits\b.*$", draw, re.M).group(0)
    pieces = [block(draw, "struct TexSlotRecord {") + ";", block(draw, "struct TableMemo {") + ";", memo_bits,
              block(draw, "struct TexTableRing {") + ";",
              "TexTableRing tex_ring;\nstd::atomic<int64_t> tex_table_n[kTexStats];",
              block(draw, "enum class TableScan {") + ";", block(draw, "void tex_table_wait(uint64_t part) {"),
              block(draw, "void tex_table_hold() {"),
              block(draw, "void tex_table_release(const void* res) {"),
              block(draw, "TexSlotRecord& tex_table_resolve(uint32_t handle, TexClass c, bool defer_ok) {"),
              block(draw, "TableScan tex_table_scan(const NvnState& s, const Program& p, const Texture* fb_depth, bool forced) {")]
    source = SCAN_PRELUDE + "\n".join(pieces) + SCAN_CHECKS
    with tempfile.TemporaryDirectory(prefix="tex-table-scan-") as tmp:
        src, exe = Path(tmp) / "scan.cpp", Path(tmp) / "scan"
        src.write_text(source, encoding="utf-8")
        subprocess.run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src), "-o", str(exe)], check=True)
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    if run.returncode or run.stdout.strip() != "scan checks passed":
        raise SystemExit("FAIL: the scan's checks:\n%s%s" % (run.stdout, run.stderr))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--headers", type=Path, help="the SPIR-V headers' include folder (the translation's check)")
    parser.add_argument("--spirv-val", help="SPIRV-Tools' spirv-val (the translation's check)")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="tex-table-") as tmp:
        exe = Path(tmp) / "tex-table"
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", str(ROOT / "tests" / "tex_table_test.cpp"),
                        "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=120)
    check_source()
    check_fit(args.cxx)
    check_scan(args.cxx)
    print("PASS: the switch is an attempt, off unless set; the card's needs decide through the device policy; the set is "
          "partially bound, updated after bind and unused while pending, and bound after the per-draw set on both of its "
          "paths; the translation is given the table where it is on, and stamped with it; a program keeps its table "
          "descriptors but a fragment stage's storage address word, and only while its own descriptors fit the room the "
          "table leaves them; a draw's table descriptors are written into the copy the parts go on filling, an entry a part "
          "not completed reads is never written over under it (a conflict ends the part, the next moves to the copy filled "
          "longest ago), and the per-draw path's dummies, draw_sampled and depth samples are kept")
    if not (args.headers and args.spirv_val):
        print("the translation's check left out: it needs --headers and --spirv-val")
        return
    check_translation(args.cxx, args.headers, args.spirv_val)
    print("PASS: with the table, 2D textures by constant-buffer handles read the table's arrays at its set, the depth "
          "comparison and the integer texture keep their descriptors, and the module validates; without it, as before")


if __name__ == "__main__":
    main()
