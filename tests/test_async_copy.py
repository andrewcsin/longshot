"""RX_VK_ASYNC_IMPORT's copy is what the import would have shown (the map-change proposal 04's B1; gpu/vk/vk_memory.cpp).

With the switch on, a read binding of at most 4 MB in a chunk not imported yet sends the chunk's import to a background thread
and is served from a copy in the recording's stream meanwhile. That copy was made from live guest memory at record time: with
the render thread on, a frame after the submission the draw belongs to, and before the GPU had written back pages it had yet to
(the import reads them in queue order, after those write-backs). A range bound by many draws was copied again for each, and the
stream had no indirect usage, though a draw's or a dispatch's arguments go through the same binding.

Now the copy is read as submitted (the captures' pages over guest memory, as memory_read_as_submitted reads), at the physical
range the import will hold; a range with a page the GPU has yet to write back, or a late capture copy, takes the synchronous
path, which waits for the import; and a range copied before in the same recording, as of the same capture, takes that copy.
tests/async_copy_test.cpp runs gpu/vk/async_copy.h's rules (late, Memo); the rest checks the wiring in the source.

python -I -B tests/test_async_copy.py [--cxx clang++] [--source <tree>]
"""
import argparse
from pathlib import Path
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))   # (python -I leaves the check's own folder off the path)
from srccut import block  # noqa: E402


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s does not have: %s" % (where, needle))


def in_order(where, text, needles):
    at = -1
    for needle in needles:
        i = text.find(needle, at + 1)
        if i < 0:
            raise SystemExit("FAIL: %s does not have, after the one before: %s" % (where, needle))
        at = i


def source_checks(src):
    draw = (src / "gpu/vk/vk_draw.cpp").read_text(encoding="utf-8")
    start = draw.index("constexpr VkBufferUsageFlags kStreamUse =")
    use = draw[start:draw.index(";", start)]
    if "VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT" not in use:
        raise SystemExit("FAIL: the recording's stream has no indirect usage (kStreamUse), and gpu_buffer_bind serves a draw's "
                         "arguments from a copy in it under RX_VK_ASYNC_IMPORT")
    memory = (src / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    bind = block(memory, "BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {")
    a = bind.index("static const bool async_import =")
    async_block = bind[a:bind.index("Pool* p = pool_of(guest, size);", a)]
    if "host->gpu_ptr" in async_block or "stream_copy(" in async_block:
        raise SystemExit("FAIL: gpu_buffer_bind's RX_VK_ASYNC_IMPORT copy reads live guest memory at record time, not as submitted")
    need("vk_memory.cpp: gpu_buffer_bind()", async_block, [
        "import_in_background(guest, size))\n            if (const BufferRef r = async_copy_binding(guest, size)) return r;"])
    if "BufferRef async_copy_binding(" not in memory:
        raise SystemExit("FAIL: vk_memory.cpp has no async_copy_binding")
    copy = block(memory, "BufferRef async_copy_binding(uint64_t guest, uint64_t size) {")
    if "host->gpu_ptr" in copy:
        raise SystemExit("FAIL: async_copy_binding reads live guest memory")
    # (the refusal before anything is sent, and before "under way" says yes: a binding refused imports its own chunk alone, as
    # with the switch off, rather than wait behind the background queue's 16)
    late = block(memory, "bool async_copy_late(uint64_t guest, uint64_t size) {")
    in_order("vk_memory.cpp: async_copy_late()", late, [
        "return async_copy::late(",
        "guest, size, vk_timeline_completed(),",
        "std::lock_guard wk(wb_pages_mu);",
        "wb_pages.max_in(first, last, nullptr)",
        "late_pages.count((uint32_t)page)",
        "late_defer.count((uint32_t)page)",
    ])
    if late.count("wb_pages_mu") != 1 or late.index("std::lock_guard wk(wb_pages_mu);") > late.index("wb_pages.max_in("):
        raise SystemExit("FAIL: async_copy_late holds the write-backs' lock beyond their own lookup")
    send = block(memory, "bool import_in_background(uint64_t guest, uint64_t size) {")
    in_order("vk_memory.cpp: import_in_background()", send, [
        "for (auto o = imported.lower_bound(b); o != imported.begin();) {",
        "if (g.why != import_grow::Why::kGrown && !held_now) {",
        "if (async_copy_late(guest, size)) {",
        "st_async_late++;",
        "return false;",
        "if (held_now) {",   # (a held range's copy: promised only once the copy said yes)
        "std::lock_guard lk(bg_mu);",
        "if ((x >= lo && x < hi) || (x <= guest && end >= guest + size)) return true;",
        "bg_queue.push_back({g.lo, g.hi});",
    ])
    if memory.index("bool async_copy_late(") > memory.index("bool import_in_background("):
        raise SystemExit("FAIL: vk_memory.cpp defines async_copy_late after import_in_background, which asks it")
    if "async_copy::late(" in copy or "async_copy_late(" in copy:
        raise SystemExit("FAIL: async_copy_binding asks the refusal again: import_in_background asks it before it sends")
    # (the memo first; the read as submitted at the physical range; the copy; the memo)
    in_order("vk_memory.cpp: async_copy_binding()", copy, [
        "const uint64_t rec = recording_number(), view = cap_view_gen.load(std::memory_order_acquire);",
        "if (!rec || !size) return {};",
        "memo.find(guest, size, rec, view)",
        "const int read = submitted_read_unlocked(guest, bytes.data(), size, at, live);",
        "const int64_t from = mapped_submitted_read_locked(guest, at, bytes.data(), size);",
        "if (!from && live) std::memcpy(bytes.data(), live, size);",
        "const BufferRef r = stream_copy(bytes.data(), size);",
        "memo.put(guest, size, rec, view, r);",
    ])
    need("vk_draw.cpp", draw, ["uint64_t recording_number() { return cur ? cur->ub_snap_epoch : 0; }"])


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--source", type=Path, default=ROOT)
    a = p.parse_args()
    source_checks(a.source)
    with tempfile.TemporaryDirectory(prefix="async-copy-") as temp:
        exe = Path(temp) / "async-copy"
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(a.source / "gpu/vk"),
                        str(ROOT / "tests/async_copy_test.cpp"), "-o", str(exe)], check=True)
        if subprocess.run([str(exe)], timeout=60).returncode:
            raise SystemExit("FAIL: tests/async_copy_test.cpp")
    print("RX_VK_ASYNC_IMPORT's copy: read as submitted, refused for late pages, taken again within its recording, indirect "
          "usage on the stream: ok")


if __name__ == "__main__":
    main()
