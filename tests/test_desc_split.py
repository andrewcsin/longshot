"""RX_VK_DESC_SPLIT keeps a draw's textures and storage buffers only while what they were made from stands.

A draw of the program the draw before built for, in the same command buffer, builds and pushes only its uniform buffers when
desc_split_keeps (gpu/vk/vk_draw.cpp) says its textures and storage buffers are what a whole build would make now. The rule
is cut out of vk_draw.cpp with DescBound and desc_slots_kept, and run against made-up generations: each thing it stands on
moved alone must make the draw build whole (a stage's tex_gen or ssbo_gen, a graphics stage only, the eviction and sampler
generations, the texture epoch, the samplers' book's frame, the slots it resolved or the registrations, the bind stamp and
the pools' table for a program with storage buffers), and nothing else may. handle_banks (where a handle word is read from)
and desc_sampled_refilter (the sampled list made again from gpu_written at its use) are run too. Then the source: draw()
asks the same program, command buffer and build, and none of the cases that turn it off; bind_descriptors leaves out only
the writes not built anew, and keeps pushing every uniform buffer write on Intel Arc; every write the build makes has a kind.
python -I -B tests/test_desc_split.py [--cxx g++] [--headers <Vulkan headers>]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))   # (tests/srccut.py: python -I leaves this folder off the path)
from srccut import block, find   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]   # (DescBound holds a VkCommandBuffer)

ROOT = Path(__file__).resolve().parents[1]

FIXTURE = r'''#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
constexpr int kNvnStages = 8;
struct Texture { bool gpu_written = false; };
struct Stage { int nvn_stage = 0; };
struct Program { std::vector<Stage> stages; };
struct NvnState { uint64_t tex_gen[kNvnStages]{}, ssbo_gen[kNvnStages]{}; };
// (what the rule reads, as values the cases move one at a time)
uint64_t g_samp = 3, g_destroy = 5, g_stamp = 7, g_pools = 9, g_watch = 0;
uint32_t g_epoch = 11, g_versions[16]{};
uint64_t sampler_registrations_generation() { return g_samp; }
uint64_t texture_destroy_generation() { return g_destroy; }
uint32_t texture_slot_version(int id) { return g_versions[id & 15]; }
uint32_t texture_epoch() { return g_epoch; }
uint64_t sampler_watch_frame() { return g_watch; }
uint64_t gpu_bind_stamp() { return g_stamp; }
uint64_t guest_pools_stamp() { return g_pools; }
/* DESC_BOUND */
/* SLOTS_KEPT */
/* SPLIT_KEEPS */
template <class D>
/* HANDLE_BANKS */
std::vector<std::pair<const Texture*, bool>> all_list;
std::vector<const Texture*> sampled_list;
std::vector<std::pair<const Texture*, bool>>& draw_sampled_all() { return all_list; }
std::vector<const Texture*>& draw_sampled() { return sampled_list; }
/* REFILTER */
struct Tex { uint32_t cbuf_index = 2; bool has_secondary = false; uint32_t secondary_cbuf_index = 0; uint32_t handle_program = ~0U; };
struct Img { uint32_t cbuf_index = 2; uint32_t handle_program = ~0U; };
int main() {
    // (a program of a vertex stage (0) and a fragment stage (4), as its last whole build left DescBound)
    Program p;
    p.stages = {Stage{0}, Stage{4}};
    NvnState s;
    for (int i = 0; i < kNvnStages; i++) s.tex_gen[i] = 100 + i, s.ssbo_gen[i] = 200 + i;
    const uint64_t dgen = 5, reg = 50;
    g_versions[3] = 1, g_versions[4] = 2;
    DescBound k;
    k.valid = true, k.reg = reg, k.dgen = dgen;
    k.fp = {uint64_t{1} << 20 | 3, uint64_t{2} << 20 | 4}, k.fp_on = true, k.samp = g_samp, k.destroy = g_destroy;
    std::copy(s.tex_gen, s.tex_gen + kNvnStages, k.tex_gen), std::copy(s.ssbo_gen, s.ssbo_gen + kNvnStages, k.ssbo_gen);
    k.tex_keep = k.ssbo_keep = k.ssbo_any = true;
    k.epoch = g_epoch, k.tex_samp = g_samp, k.watch = g_watch, k.stamp = g_stamp, k.pools = g_pools;
    auto keeps = [&](uint64_t d = 5, uint64_t r = 50, bool slotgen = true) { return desc_split_keeps(k, p, s, d, r, slotgen); };
    CHECK(keeps() && keeps(5, 50, false));
    // (what the build found it could keep)
    k.tex_keep = false; CHECK(!keeps()); k.tex_keep = true;
    k.ssbo_keep = false; CHECK(!keeps()); k.ssbo_keep = true;
    // (a stage's bindings: the program's stages only)
    s.tex_gen[4]++; CHECK(!keeps()); s.tex_gen[4]--;
    s.ssbo_gen[0]++; CHECK(!keeps()); s.ssbo_gen[0]--;
    s.tex_gen[1]++, s.ssbo_gen[3]++, s.tex_gen[6]++; CHECK(keeps()); s.tex_gen[1]--, s.ssbo_gen[3]--, s.tex_gen[6]--;
    // (graphics stages only: a compute, task or mesh stage's c0 is made from more than its bindings)
    for (int ns : {5, 6, 7, -1, 8}) { p.stages.push_back(Stage{ns}); CHECK(!keeps()); p.stages.pop_back(); }
    // (a texture gone, a sampler registered, another texture epoch, another frame of the samplers' book)
    CHECK(!keeps(6));
    g_samp++; CHECK(!keeps()); g_samp--;
    g_epoch++; CHECK(!keeps()); g_epoch--;
    g_watch = 42; CHECK(!keeps()); g_watch = 0;
    g_destroy++; CHECK(!keeps()); g_destroy--;   // (desc_slots_kept's own: an eviction behind the slots' backs)
    // (Descriptor reuse on: the slots it resolved, and a registration only when it read an unregistered slot)
    g_versions[4]++; CHECK(!keeps()); g_versions[4]--;
    g_versions[9]++; CHECK(keeps()); g_versions[9]--;
    CHECK(keeps(5, 51));
    k.fp_dummy = true; CHECK(!keeps(5, 51)); CHECK(keeps(5, 50)); k.fp_dummy = false;
    k.fp_on = false; CHECK(!keeps()); CHECK(keeps(5, 50, false)); k.fp_on = true;
    // (Descriptor reuse off: no registration at all since)
    CHECK(!keeps(5, 51, false));
    // (storage buffers: the read bindings' stamp and the pools' table; a program with none does not ask)
    g_stamp++; CHECK(!keeps()); k.ssbo_any = false; CHECK(keeps()); k.ssbo_any = true; g_stamp--;
    g_pools++; CHECK(!keeps()); k.ssbo_any = false; CHECK(keeps()); k.ssbo_any = true; g_pools--;
    CHECK(keeps());
    // (where a handle word is read from: c2 and c1 are kept by the rule, c0, c3+ and a handle program's are not)
    Tex t;
    CHECK(handle_banks(t) == 4u);
    t.has_secondary = true, t.secondary_cbuf_index = 1; CHECK(handle_banks(t) == 6u);
    t.secondary_cbuf_index = 3; CHECK(handle_banks(t) == (4u | 8u));
    t.has_secondary = false, t.cbuf_index = 0; CHECK(handle_banks(t) == 1u);
    t.handle_program = 0; CHECK(handle_banks(t) == 0u);
    Img im;
    CHECK(handle_banks(im) == 4u);
    im.cbuf_index = 5; CHECK(handle_banks(im) == 32u);
    im.handle_program = 2; CHECK(handle_banks(im) == 0u);
    // (the sampled list made again at its use: a sampled texture while the GPU has written it, a storage image always, in order)
    Texture a, b, c;
    a.gpu_written = true;
    all_list = {{&a, false}, {&b, true}, {&c, false}};
    sampled_list = {&c};
    desc_sampled_refilter();
    CHECK((sampled_list == std::vector<const Texture*>{&a, &b}));
    c.gpu_written = true, a.gpu_written = false;
    desc_sampled_refilter();
    CHECK((sampled_list == std::vector<const Texture*>{&b, &c}));
    std::printf("PASS: a draw keeps its textures and storage buffers only while what they were made from stands\n");
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cxx", default="g++")
    ap.add_argument("--headers", type=Path, help="the Vulkan headers, where the compiler does not find them itself")
    a = ap.parse_args()
    src = (ROOT / "gpu" / "vk" / "vk_draw.cpp").read_text(encoding="utf-8")
    fixture = FIXTURE
    for name, marker in (("DESC_BOUND", "struct DescBound {"), ("SLOTS_KEPT", "bool desc_slots_kept("),
                         ("SPLIT_KEEPS", "bool desc_split_keeps("), ("HANDLE_BANKS", "uint32_t handle_banks(const D& d) {"),
                         ("REFILTER", "void desc_sampled_refilter() {")):
        fixture = fixture.replace("/* %s */" % name, block(src, marker) + (";" if marker.startswith("struct ") else ""))
    if "template <class D>\nuint32_t handle_banks(const D& d) {" not in src:
        raise SystemExit("handle_banks is no longer the template the fixture cuts")

    # (draw(): the split asks the same program, command buffer and build, and is off where it must be)
    draw = block(src, "void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {")
    at = find(draw, "bool split_kept = ")
    ask = draw[at:draw.index(";", at)]
    for need, why in (("split &&", "the switch"), ("!same_desc", "only a draw that would build"), ("!no_reuse", "RX_VK_DESC_REUSE=never"),
                      ("!early_rebind", "an early readback's writers"), ("!p.fallback", "a mesh fallback"),
                      ("cb.desc.valid", "a command buffer's own"), ("cb.desc.prog == &p", "the same program"),
                      ("cb.desc.cmd == cmd", "the same command buffer"), ("dw().prog == &p", "the thread's writes the program's"),
                      ("dw().serial == cb.desc.serial", "the build bound"), ("!dump_on()", "a dump"),
                      ("desc_split_keeps(cb.desc, p, s, dgen, reg_gen, slotgen)", "the rule")):
        if need not in ask:
            raise SystemExit("draw(): the split does not check %s (%s)" % (why, need))
    if "build_uniform_buffers(s, p)" not in draw or "desc_sampled_refilter();" not in draw:
        raise SystemExit("draw(): a kept draw builds its uniform buffers and lists its sampled textures again")
    if "split_kept && !pre_recorded ? DK_UB : DK_ALL" not in draw:
        raise SystemExit("draw(): only the uniform buffers are pushed after a split build, all of them after DLAA's commands")
    mode = block(src, "int desc_split_mode() {")
    for name in ("RX_VK_DESC_SPLIT", "RX_VK_TRACE_TEX", "RX_VK_LOG_IMG", "RX_VK_WATCH_PROG", "RX_VK_DRAW_STATS",
                 "RX_VK_PEEK_PROG", "RX_VK_LOG_TABLE", "RX_VK_SLOW_DESC", "RX_VK_ASYNC_IMPORT"):
        if '"%s"' % name not in mode:
            raise SystemExit("desc_split_mode does not read " + name)

    # (bind_descriptors: the writes not built anew are left out of the comparison, and Intel Arc's rule stands)
    bind = block(src, "bool bind_descriptors(")
    if "if (!all && !(wr.kinds[i] & only)) continue;" not in bind or "again(wr.writes[i])" not in bind:
        raise SystemExit("bind_descriptors: the kept writes are not left out, or every uniform buffer write is no longer pushed")
    # (every write the build makes has its kind)
    build = block(src, "void build_descriptors(const NvnState& s, const Program& p) {")
    if build.count("out.writes.push_back(") != build.count("out.kinds.push_back(") or "out.writes.push_back(w);" in build:
        raise SystemExit("build_descriptors: a write without its kind (DescWriter::kinds)")

    with tempfile.TemporaryDirectory(prefix="desc-split-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "fixture"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([a.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", *(["-I", str(a.headers)] if a.headers else []),
                        str(cpp), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
