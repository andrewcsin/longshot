"""A direct quad draw's vertices and BaseVertex (gpu/vk/vk_draw.cpp, draw()'s quad branch). No game or GPU required.

Quads have no Vulkan topology: draw() makes a direct quad draw's triangles in the stream, {v0, v1, v2, v0, v2, v3} a quad,
and draws them with vkCmdDrawIndexed. The quad branch is extracted intact and run on the CPU with stand-ins for the stream,
the guest's index buffer and the commands; its recorded draw is then read the way Vulkan reads an indexed draw (vertex
index = index + vertexOffset, BaseVertex = vertexOffset) and compared with what the draw asks for: the vertices
first + 4q + corner (not indexed) or index[4q + corner] + base vertex (indexed), and BaseVertex the draw's first vertex
(not indexed: as a non-indexed vkCmdDraw gives it; LS reads the driver bank's 0x640 as BaseVertex) or its base vertex
(indexed). Also its instances and first instance, and the draws it leaves out (fewer than 4 vertices, more than 2^24).

python -I -B tests/test_quad_base_vertex.py [--cxx c++] [--source TREE]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = r"""
#define _CRT_SECURE_NO_WARNINGS   // (the Windows target's CRT deprecates memcpy)
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
using VkCommandBuffer = int;
using VkBuffer = int;
using VkDeviceSize = uint64_t;
using VkQueryPool = void*;
#define VK_NULL_HANDLE nullptr
enum VkIndexType { VK_INDEX_TYPE_UINT16 = 0, VK_INDEX_TYPE_UINT32 = 1 };
enum { NVN_DRAW_PRIMITIVE_QUADS = 7 };
@DRAW_ARGS@
// (stand-ins: the guest's index buffer at kGuest, the recording's stream, the commands the branch records)
constexpr uint64_t kGuest = 0x100000000ull;
constexpr VkBuffer kStream = 77;
std::vector<uint8_t> guest, stream_bytes(1u << 26);
uint64_t stream_used;
bool skipped;
bool memory_read_as_submitted(uint64_t addr, void* dst, uint64_t n) {
    if (addr < kGuest || addr - kGuest > guest.size() || n > guest.size() - (addr - kGuest)) return false;
    std::memcpy(dst, guest.data() + (addr - kGuest), n);
    return true;
}
uint64_t stream_alloc(uint64_t n, uint64_t align, bool = false) {   // (a third argument, whether a draw needs the room: the same here)
    const uint64_t at = (stream_used + align - 1) / align * align;
    if (at + n > stream_bytes.size()) return UINT64_MAX;
    stream_used = at + n;
    return at;
}
struct Recording { uint8_t* mapped; VkBuffer stream; } recording{stream_bytes.data(), kStream}, *cur = &recording;
struct Bound { VkBuffer buffer = 0; VkDeviceSize offset = 0; VkIndexType type = VK_INDEX_TYPE_UINT16; int calls = 0; } bound;
void bind_index(VkCommandBuffer, VkBuffer buffer, VkDeviceSize offset, VkIndexType type) {
    bound.buffer = buffer, bound.offset = offset, bound.type = type, bound.calls++;
}
struct { int issued = 0; void issue() { issued++; } } occ;
struct Drawn { uint32_t index_count, instance_count, first_index; int32_t vertex_offset; uint32_t first_instance; int calls = 0; } drawn;
void vkCmdDrawIndexed(VkCommandBuffer, uint32_t index_count, uint32_t instance_count, uint32_t first_index, int32_t vertex_offset,
                      uint32_t first_instance) {
    drawn = {index_count, instance_count, first_index, vertex_offset, first_instance, drawn.calls + 1};
}
int64_t st_draws;
struct { int64_t draws = 0; } ps;
#define SKIP_HERE() do { skipped = true; return; } while (0)
void quad_branch(VkCommandBuffer cmd, const DrawArgs& d) {
@BLOCK@
}

int failures, checks, draws_checked;
void check(bool ok, const char* what, const DrawArgs& d, long long got, long long want) {
    checks++;
    if (ok) return;
    if (++failures <= 24)
        std::printf("FAIL %s: %s count %d first %d base vertex %d itype %d instances %d first instance %d: got %lld, want %lld\n", what,
                    d.indexed ? "indexed" : "not indexed", d.count, d.first, d.base_vertex, d.itype, d.instances, d.base_instance,
                    got, want);
}
// One direct quad draw through the branch, read as Vulkan reads the indexed draw it records
void run(const DrawArgs& d, const std::vector<uint32_t>& indices = {}) {
    const int unit = d.itype == 0 ? 1 : d.itype == 1 ? 2 : 4;
    guest.assign(indices.size() * unit, 0);
    for (size_t i = 0; i < indices.size(); i++) std::memcpy(guest.data() + i * unit, &indices[i], unit);   // (little-endian)
    stream_used = 0, skipped = false, bound = {}, occ.issued = 0, drawn = {}, st_draws = 0, ps.draws = 0;
    quad_branch(0, d);
    const bool leave_out = d.count < 4 || d.count > (1 << 24);
    check(skipped == leave_out, "left out", d, skipped, leave_out);
    if (leave_out) {
        check(drawn.calls == 0 && st_draws == 0, "a left-out draw records nothing", d, drawn.calls, 0);
        return;
    }
    const uint32_t quads = (uint32_t)d.count / 4;
    check(drawn.calls == 1 && occ.issued == 1 && st_draws == 1 && ps.draws == 1, "one draw recorded and counted", d, drawn.calls, 1);
    check(bound.calls == 1 && bound.buffer == kStream && bound.type == VK_INDEX_TYPE_UINT32, "its triangles bound, 32-bit", d,
          bound.buffer, kStream);
    check(drawn.index_count == quads * 6 && drawn.first_index == 0, "two triangles a quad, from the first index", d,
          drawn.index_count, quads * 6);
    check(drawn.instance_count == (uint32_t)std::max(1, d.instances), "its instances", d, drawn.instance_count, std::max(1, d.instances));
    check(drawn.first_instance == (uint32_t)d.base_instance, "its first instance", d, drawn.first_instance, d.base_instance);
    // (Vulkan: BaseVertex is an indexed draw's vertexOffset; the vertex index is the index plus vertexOffset)
    const int32_t base_vertex = d.indexed ? d.base_vertex : d.first;
    check(drawn.vertex_offset == base_vertex, "BaseVertex", d, drawn.vertex_offset, base_vertex);
    static const uint32_t corner[6] = {0, 1, 2, 0, 2, 3};   // (the direct path's split)
    int wrong = 0;
    long long got = 0, want = 0;
    for (uint32_t q = 0; q < quads && drawn.calls; q++)
        for (uint32_t k = 0; k < 6; k++) {
            uint32_t index = 0;
            std::memcpy(&index, stream_bytes.data() + bound.offset + 4ull * (drawn.first_index + q * 6 + k), 4);
            const uint32_t vertex = index + (uint32_t)drawn.vertex_offset, at = q * 4 + corner[k];
            const uint32_t asked = d.indexed ? indices[at] + (uint32_t)d.base_vertex : (uint32_t)d.first + at;
            if (vertex != asked && !wrong++) got = vertex, want = asked;
        }
    check(!wrong, "every vertex the one the draw asks for", d, got, want);
    draws_checked++;
}
int main() {
    DrawArgs d;
    d.prim = NVN_DRAW_PRIMITIVE_QUADS;
    for (int first : {0, 1, 2, 3, 4, 5, 255, 256, 1000, 65535, 65536, 1 << 20, (1 << 30) + 3})
        for (int count : {0, 3, 4, 5, 6, 7, 8, 12, 64, 4099})
            for (int instances : {0, 1, 3})
                for (int base_instance : {0, 5}) {
                    d.indexed = false, d.itype = 0, d.ibuf = 0, d.base_vertex = 0;
                    d.first = first, d.count = count, d.instances = instances, d.base_instance = base_instance;
                    run(d);
                }
    const uint32_t top[3] = {0xFFu, 0xFFFFu, 0xFFFFFFFFu};
    for (int itype = 0; itype < 3; itype++)
        for (int base_vertex : {0, 7, -3, 100000, -100000})
            for (int count : {2, 4, 7, 8, 16, 1000}) {
                std::vector<uint32_t> indices(count);
                for (int i = 0; i < count; i++) indices[i] = (uint32_t)(i * 2654435761u >> 7) & top[itype];
                if (count > 4) indices[1] = top[itype], indices[2] = 0;
                d.indexed = true, d.itype = itype, d.ibuf = kGuest, d.first = 0, d.base_vertex = base_vertex;
                d.count = count, d.instances = 2, d.base_instance = 1;
                run(d, indices);
            }
    d.indexed = false, d.first = 9, d.count = (1 << 24) + 4, d.instances = 1, d.base_instance = 0;
    run(d);   // (more than 2^24 vertices: left out, as before)
    std::printf("%d draws, %d checks, %d failures\n", draws_checked, checks, failures);
    return failures ? 1 : 0;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    parser.add_argument("--source", type=Path, default=ROOT)
    args = parser.parse_args()
    draw_src = (args.source / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    header = (args.source / "gpu/vk/vk_draw.h").read_text(encoding="utf-8")
    try:
        draw = draw_src[draw_src.index("void draw(VkCommandBuffer cmd, NvnState& s, const DrawArgs& d) {"):]
        start = draw.index("    if (d.prim == NVN_DRAW_PRIMITIVE_QUADS) {   // (quads as two triangles each")
        block = draw[start:draw.index("\n    }\n", start) + len("\n    }\n")]
        at = header.index("struct DrawArgs {")
        draw_args = header[at:header.index("\n};\n", at) + len("\n};\n")]
    except ValueError:
        raise SystemExit("draw()'s quad branch or DrawArgs changed; update this test's extraction anchors") from None
    fixture = FIXTURE.replace("@DRAW_ARGS@", draw_args).replace("@BLOCK@", block)
    with tempfile.TemporaryDirectory(prefix="quad-base-vertex-") as tmp:
        cpp, exe = Path(tmp) / "t.cpp", Path(tmp) / "t.exe"
        cpp.write_text(fixture, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", str(cpp), "-o", str(exe)], check=True, timeout=120)
        result = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(result.stdout, end="")
    if result.returncode != 0 or not result.stdout.rstrip().endswith(" 0 failures"):
        raise SystemExit("a direct quad draw's vertices or BaseVertex are not what the draw asks for" + ("\n" + result.stderr if result.stderr else ""))
    print("PASS: a direct quad draw fetches the vertices it asks for, and BaseVertex reads its first vertex (not indexed) or its "
          "base vertex (indexed); its instances and first instance are the game's; fewer than 4 or more than 2^24 vertices "
          "draw nothing")


if __name__ == "__main__":
    main()
