"""A texture is uploaded again for a GPU buffer write only where that write's data reached guest memory
(RX_VK_UPLOAD_ARRIVED; gpu/vk/vk_memory.cpp gpu_buffer_bind, gpu/vk/vk_texture.cpp texture_touch, gpu/vk/gpu_write_history.h).

A buffer the GPU writes over a texture's storage has the texture uploaded again from guest memory. gpu_buffer_bind told the
textures of the whole binding in its first line, before it decided whether the binding is written back: a binding over
1024 KB the CPU does not read is not (RX_VK_WB_MAX_KB), so the upload brought back the bytes the memory had, over what the
GPU had drawn into the texture since. The write's own page stamps then read as a CPU write at the texture's next check.

The source is checked for the order the rule needs:
- gpu_buffer_bind tells the textures of the whole binding at once only with the switch off; with it, when it returns (after
  pools_mu is let go), and of the kept ranges alone where the write-back is left out;
- memory_stamp_gpu notes its stamp as a GPU write's own;
- texture_touch leaves a drawn picture before it takes the write, drops the echo after the dirty scan, hands the written
  ranges to the upload, and keeps a drawn picture the GPU's after a refresh of a part of it.
Then the rule's own functions are cut out of the source and run against stand-ins (tests/test_upload_arrived.cpp):
- an unrelated overlap: a write over a part of a drawn picture is told from one over all of it, in one piece or several;
  left as it is, the same write is not found again and a later one is;
- a real buffer refill: a write covering the whole picture is not "over a part";
- a texture that is not a drawn picture gets the ranges of the finished writes newer than the one it took, clipped to it;
- the echo: pages whose newest stamp is the GPU's own go out of the dirty ranges, a page the CPU wrote stays, a range is
  split around them; with the switch off no page reads as the GPU's.
No game or GPU required.

python -I -B tests/test_upload_arrived.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"


def fail(why):
    raise SystemExit("FAIL: " + why)


def check_source(mem, tex):
    bind = block(mem, "BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {")
    if "if (written) texture_gpu_wrote(gpu, size);" in bind:
        fail("gpu_buffer_bind tells the textures of a written binding, all of it, before its write-back is decided: a texture "
             "over a binding that is not written back (RX_VK_WB_MAX_KB) is uploaded again from memory the write never reached")
    for need in ("const bool arrived = written && upload_arrived_on();", "if (written && !arrived) texture_gpu_wrote(gpu, size);",
                 "Notice notice{gpu, size, arrived, nullptr};", "notice.whole = false;",
                 "notice_parts.push_back({gpu + (klo - wlo), khi - klo});", "notice.parts = &notice_parts;"):
        if need not in bind:
            fail("gpu_buffer_bind has no: " + need)
    if bind.count("texture_gpu_wrote(") != 3:   # (the switch off, the whole binding and a kept range in the notice)
        fail("gpu_buffer_bind tells the textures somewhere else than at the switch-off line and in its notice")
    if not bind.index("Notice notice{") < bind.index("std::lock_guard lk(pools_mu);"):
        fail("gpu_buffer_bind's notice is made after pools_mu's guard: it would tell the textures with pools_mu held")
    left_out = bind.index("if (!wb_leave_out(wlo, whi, keep))")
    if not left_out < bind.index("notice.whole = false;") < bind.index("return remember({p->mirror, off, size, 0});", left_out):
        fail("the kept ranges are not told where the write-back is left out")
    stamp = block(mem, "void memory_stamp_gpu(uint64_t guest, uint64_t size) {")
    if "gpu_gens[tl_last_stamp % kGpuGens].store(tl_last_stamp" not in stamp or \
            not stamp.index("tl_last_stamp = 0;") < stamp.index("memory_stamp(guest, size);") < stamp.index("gpu_gens[tl_last_stamp"):
        fail("memory_stamp_gpu does not note its stamp as a GPU write's own")
    if "tl_last_stamp = g;" not in block(mem, "void memory_stamp(uint64_t guest, uint64_t size) {"):
        fail("memory_stamp does not hand its stamp's number to memory_stamp_gpu")

    touch = block(tex, "Texture* texture_touch(Texture* tex, bool for_sampling) {")
    order = ["const uint64_t seen_before = tex->gpu_wrote_seen;",
             "uint64_t gpu_dirty_found = tex->uploaded ? gpu_wrote_into(*tex) : 0;",
             "if (upload_arrived_on() && gpu_dirty_found && tex->gpu_written && arrived_over_part(*tex, seen_before)) {",
             "const uint64_t gpu_dirty = gpu_dirty_found;",
             "if (tex->uploaded && !gpu_dirty && !texture_dirty(*tex, since, dirty)) return tex;",
             "if (upload_arrived_on() && tex->uploaded && !gpu_dirty) {",
             "if (upload_arrived_on() && gpu_dirty && tex->uploaded &&",
             "const bool up_ok = upload(*tex, partial || sparse_written || gpu_part ? &dirty : nullptr);",
             "const bool stays_drawn = gpu_part && tex->gpu_written;"]
    at = -1
    for need in order:
        if touch.count(need) != 1:
            fail("texture_touch has not, or not once: " + need)
        if touch.index(need) < at:
            fail("texture_touch has this out of its order: " + need)
        at = touch.index(need)
    left = block(touch, order[2])
    for need in ("tex->gpu_wrote_seen = gpu_dirty_found;", "arrived_taken(*tex, gpu_dirty_found);", "gpu_dirty_found = 0;"):
        if need not in left:
            fail("a drawn picture left for a write over a part of it: no " + need)
    echo = block(touch, order[5])
    if "arrived_drop_echo(*tex, dirty)" not in echo or "if (dirty.empty()) {" not in echo or \
            "tex->upload_gen = memory_generation();" not in block(echo, "if (dirty.empty()) {"):
        fail("the echo: nothing but the GPU's own stamps must upload nothing and be taken as seen")
    kept = touch[touch.index(order[8]):]
    kept = kept[:kept.index("tex->retry_frame = 0;")]
    if "arrived_taken(*tex, gpu_dirty);" not in block(kept, "if (stays_drawn) {") or \
            "if (!stays_drawn) tex->gpu_written = false, tex->released = false;" not in kept:
        fail("a refresh of a part of a drawn picture must leave it the GPU's, a whole one give it back to memory")


FIXTURE = r"""
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <set>
#include <utility>
#include <vector>
#include "@ROOT@/gpu/vk/gpu_write_history.h"
using mkwvk::GpuWriteHistory;
using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;
struct Texture {
    uint64_t gpu = 0, guest_size = 0;
    uint32_t id = 0;
    bool gpu_written = false;
};
struct Host {
    uint64_t (*gpu_guest)(uint64_t);
};
uint64_t same_address(uint64_t gpu) { return gpu; }
Host host_value{same_address};
Host* host = &host_value;
GpuWriteHistory gpu_wrote;
std::mutex gpu_wrote_mu;
// (vk_memory.cpp's page stamps: one number a page)
constexpr unsigned kPageShift = 12;
std::vector<uint64_t> page_stamps(1 << 16);
uint64_t page_gen(uint64_t p) { return page_stamps[p]; }
bool arrived_on = true;
bool upload_arrived_on() { return arrived_on; }
@RING@
@PAGE_GPU_LAST@
@DROP_ECHO@
@PARTS@
@OVER_PART@
@TAKEN@
#include "@ROOT@/tests/test_upload_arrived.cpp"
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    mem = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    tex = (VK / "vk_texture.cpp").read_text(encoding="utf-8")
    check_source(mem, tex)
    cuts = {
        "@RING@": between(mem, "constexpr uint64_t kGpuGens = 1ull << 20;", "// (longshot) memory_collect_written takes"),
        "@PAGE_GPU_LAST@": block(mem, "bool memory_page_gpu_last(uint64_t guest) {"),
        "@DROP_ECHO@": block(tex, "uint64_t arrived_drop_echo(const Texture& tex, Ranges& dirty) {"),
        "@PARTS@": block(tex, "bool arrived_parts(const Texture& tex, uint64_t seen, Ranges& out) {"),
        "@OVER_PART@": block(tex, "bool arrived_over_part(const Texture& tex, uint64_t seen) {"),
        "@TAKEN@": block(tex, "void arrived_taken(const Texture& tex, uint64_t found) {"),
    }
    source = FIXTURE.replace("@ROOT@", ROOT.as_posix())
    for mark, text in cuts.items():
        source = source.replace(mark, text)
    with tempfile.TemporaryDirectory(prefix="upload-arrived-") as tmp:
        cpp, exe = Path(tmp) / "fixture.cpp", Path(tmp) / "upload-arrived"
        cpp.write_text(source, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
        for switch in ("1", "0"):   # (the switch on, and off: no page reads as the GPU's)
            subprocess.run([str(exe), switch], check=True)
    print("PASS: a texture is told of a GPU write where its data is written back, a drawn picture is left for a write over a "
          "part of it and taken for one over all of it, and the GPU's own page stamps are not a CPU write")


if __name__ == "__main__":
    main()
