"""RX_VK_ASYNC_IMPORT's read binding next to an import grows it in the background too (gpu/vk/import_grow.h; the map-change
proposal 04, after B1/B2).

With the switch on, a read binding in a chunk not imported yet is served from a copy while a background thread imports the
chunk. One next to an import (its chunks overlap one that does not hold it) still grew that import on the replay thread: a tour
Hyrule Field <-> Market twice left 51 such imports there, 588 ms, the most of what the switch left. Now its range is grown over
the imports it overlaps, as pool_lookup's plan grows a synchronous one, and sent too; when it is in, bg_drain takes in the imports
it holds whole (retired, what is known of them carried, as pool_lookup's merge does) and drops it when one reaches past it.
Not grown, nor taken in when drained: over an import the GPU wrote past what is copied back (gpu_only) or through its mirror
(gpu_written: a write-back can be left out). Over one with a mirror made, grown; drained only at gpu_buffer_bind's lookups in a
recording (drain_may_mirror, mirror_upload), where the new pool's mirror is made at once as a binding makes one, inheriting the
old (else kept for a later drain: the table would point shaders at guest memory meanwhile); wanted when it cannot be made now,
and wanted in place of one whose mirror was wanted. Not grown over one the GPU writes in place in a submission not done yet (Pool::direct_write_value past mem_completed, noted by
note_direct_write and by a storage texel buffer's gpu_buffer, carried by both merges and the mirrors' trim): the copy served
meanwhile reads guest memory before that write. Not grown past 64 MB (the thread holds the import gate for the whole import),
or with RX_VK_ASYNC_GROW=0, which also has the drain take in only the import at its own start, as before (and so does
RX_VK_FOLLOW_STORES=1: a shader's store through the page table into a neighbour is noted nowhere). To a range
ImportHolds holds: the copy is served and nothing sent (the synchronous path's plan is the same range and binds nothing while
it is held). Both merges carry the pools' direct_write_epoch too (mirror_make's guard). The pool drained carries when the ones
it took in were last bound (else it is idle at once and given back under pressure). A lookup waits for a grown import that
holds its range only while it is being made (bg_current; one queued may wait behind 15 others, with pools_mu held), in chunks
only.

tests/import_grow_test.cpp runs import_grow.h's rules; the rest checks the wiring in vk_memory.cpp (bg_drain, pool_lookup and
import_in_background also run in tests/test_import_reach.py's fixture).

python -I -B tests/test_import_grow.py [--cxx clang++] [--source <tree>]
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


def in_order(where, text, needles):
    at = -1
    for needle in needles:
        i = text.find(needle, at + 1)
        if i < 0:
            raise SystemExit("FAIL: %s does not have, after the one before: %s" % (where, needle))
        at = i


MIRRORED = "q.mstate == Pool::MIRROR_ON"


def source_checks(src):
    memory = (src / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    # (the switch read once, for the three places that follow it)
    grow_on = block(memory, "bool async_grow_on() {")
    if 'env_on_or("RX_VK_ASYNC_GROW", 1)' not in grow_on:
        raise SystemExit("FAIL: async_grow_on does not read RX_VK_ASYNC_GROW, on by default")
    # (a shader's store through the page table, RX_VK_FOLLOW_STORES=1, into a neighbour is noted nowhere)
    if '&& !env_on_or("RX_VK_FOLLOW_STORES", 0)' not in grow_on:
        raise SystemExit("FAIL: async_grow_on grows beside imports under RX_VK_FOLLOW_STORES=1, whose stores are not noted")
    send = block(memory, "bool import_in_background(uint64_t guest, uint64_t size) {")
    # (grown before the copy's refusal and before anything is sent; the imports it overlaps with what refuses them; the grown
    # range is what goes to the thread and what the queue keeps as under way)
    # (held: the copy served, nothing sent, after the copy's own refusal)
    in_order("vk_memory.cpp: import_in_background()", send, [
        "over.push_back({q.lo, q.hi, q.gpu_only, q.gpu_written, " + MIRRORED + ",",
        "q.direct_write_value > mem_completed, q.direct_write_epoch == mirror_epoch,",
        "std::lock_guard lk(import_holds_mu);",
        "return !import_holds.allow(a, b, import_now_ms());",
        "const import_grow::Range g = import_grow::grow(lo, hi, async_grow_on(), import_grow::kMost, overlapping, held, fits);",
        "const bool held_now = g.why == import_grow::Why::kHeld;",
        "if (g.why != import_grow::Why::kGrown && !held_now) {",
        "st_bg_grow_refused[(int)g.why]++;",
        "if (async_copy_late(guest, size)) {",
        "if (held_now) {",
        "st_bg_grow_refused[(int)g.why]++;",
        "return true;",
        "std::lock_guard lk(bg_mu);",
        "bg_inflight.emplace(g.lo, g.hi);",
        "bg_queue.push_back({g.lo, g.hi});",
    ])
    if "import_span()" in send.split("const import_grow::Range g =")[0]:
        raise SystemExit("FAIL: import_in_background caps the growth by import_span: RX_VK_IMPORT_SPAN_MB=0 would refuse it all")
    if "bg_queue.push_back({lo, hi});" in send:
        raise SystemExit("FAIL: import_in_background sends the binding's chunks, not the range grown over its neighbours")
    if "import_on_hold(" in send:
        raise SystemExit("FAIL: import_in_background asks import_on_hold, which notes a hold on the replay thread's import")
    # (the in-place write's submission: noted with the write, before the readbacks')
    note = block(memory, "void note_direct_write(Pool& p, uint64_t off, uint64_t size) {")
    in_order("vk_memory.cpp: note_direct_write()", note, [
        "p.direct_write_value = std::max(p.direct_write_value, mem_rec_value);",
        "if (size <= (1u << 20))",
    ])
    # (a store through a storage texel buffer writes the pool in place too: tests/texel_buffer_ownership_test.cpp runs it)
    texel = block((src / "gpu/vk/vk_texture.cpp").read_text(encoding="utf-8"), "VkBufferView texel_buffer_view(")
    if "gpu_buffer(t->gpu, size, storage)" not in texel:
        raise SystemExit("FAIL: texel_buffer_view does not tell gpu_buffer a storage texel buffer is written")
    if "st_bg_grow_refused[import_grow::kWhys]" not in memory:
        raise SystemExit("FAIL: st_bg_grow_refused does not count every Why of import_grow.h")
    main_ = block(memory, "void bg_main() {")
    in_order("vk_memory.cpp: bg_main()", main_, [
        "bg_queue.pop_front();",
        "bg_current = r.first;",
        "import_pool(r.first, r.second, p)",
        "bg_inflight.erase(r.first);",
        "bg_current = UINT64_MAX;",
        "bg_done_cv.notify_all();",
    ])
    drain = block(memory, "void bg_drain() {")
    in_order("vk_memory.cpp: bg_drain()", drain, [
        "if (imp != imported.end() && imp->second.hi >= p.hi) {",
        "over.push_back(o), spans.push_back({q.lo, q.hi, q.gpu_only, q.gpu_written,",
        MIRRORED + ",",
        "q.direct_write_value > mem_completed, q.direct_write_epoch == mirror_epoch, q_heat});",
        "heat += q_heat;",
        # (BeanBot's L1 on #3412: whether the new mirror fits is asked before anything is retired, where it would be taken in,
        # with the heat of what it takes in, and takes_in decides by it)
        "import_grow::Take take = import_grow::takes_in(p.lo, p.hi, spans, async_grow_on(), may_mirror);",
        "p.heat = heat;",
        "if (take == import_grow::Take::kIn && mirrored) {",
        "fits = mirror_fits(p.hi - p.lo, heat, p.hi - p.lo);",
        "if (!fits) take = import_grow::takes_in(p.lo, p.hi, spans, async_grow_on(), may_mirror, false);",
        "if (take == import_grow::Take::kLater) {",
        "later.emplace_back(lo, std::move(p));",
        "if (take == import_grow::Take::kDrop) {",
        "if (mirrored && !fits) st_bg_mirror_refused++;",
        "const bool at_start = imp != imported.end();",
        "for (auto o : over)",
        "p.gpu_only |= o->second.gpu_only, p.gpu_written |= o->second.gpu_written, p.trims = std::max(p.trims, o->second.trims),",
        "p.trim_epoch = std::max(p.trim_epoch, o->second.trim_epoch), p.last_value = std::max(p.last_value, o->second.last_value),",
        "p.direct_write_value = std::max(p.direct_write_value, o->second.direct_write_value),",
        "p.direct_write_epoch = std::max(p.direct_write_epoch, o->second.direct_write_epoch), retire_pool(o);",
        "if (over.size() > (at_start ? 1u : 0u)) st_bg_grown++;",
        "Pool& n = imported_add(p)->second;",
        "guest_pages_set(n.lo, n.hi, n.address);",
        "if (mirrored && n.direct_write_epoch != mirror_epoch && mirror_make(n)) made = true, st_bg_mirrored++;",
        "else if (mirrored) st_bg_mirror_failed++;",
        "if ((mirrored || wanted) && n.mstate == Pool::MIRROR_NONE) {",
        "mirror_wanted.push_back(&n);",
        "if (made) publish_cap_ranges();",
        "for (auto& r : later) bg_ready.push_back(std::move(r));",
    ])
    # (mirror_make refuses by mirror_fits alone before it allocates: what the drain asked is what it is refused by)
    make = block(memory, "bool mirror_make(Pool& pool) {")
    asked = "if (!mirror_fits(n, __atomic_load_n(&p->heat, __ATOMIC_RELAXED), take)) {"
    if asked not in make or "mirror_budget()" in make.split(asked)[0]:
        raise SystemExit("FAIL: mirror_make does not refuse by mirror_fits before it allocates")
    fits = block(memory, "bool mirror_fits(uint64_t size, uint64_t heat, uint64_t take) {")
    for rule in ("mirror_bytes + take > mirror_budget()", "size > (1ull << 30)", "tight", "heat < mirror_hot_bytes()",
                 "small_full"):
        if rule not in fits:
            raise SystemExit("FAIL: mirror_fits does not ask " + rule)
    # (the cold review of the L1 fix: a range grown over a mirror is sent only where its mirror would fit, as the drain asks;
    # else the drain dropped it and the next binding sent it again)
    background = block(memory, "bool import_in_background(uint64_t guest, uint64_t size) {")
    in_order("vk_memory.cpp: import_in_background()", background, [
        "q.direct_write_value > mem_completed, q.direct_write_epoch == mirror_epoch,",
        "__atomic_load_n(&q.heat, __ATOMIC_RELAXED)});",
        "const auto fits = [](uint64_t a, uint64_t b, uint64_t heat) { return mirror_fits(b - a, heat, b - a); };",
        "import_grow::grow(lo, hi, async_grow_on(), import_grow::kMost, overlapping, held, fits);",
    ])
    # (BeanBot's L2 on #3412: a store through a storage texel buffer notes its part, mirror_make's guard, as note_direct_write)
    texel_pool = block(memory, "BufferRef gpu_buffer(uint64_t gpu, uint64_t size, bool written) {")
    if ("if (written) p->direct_write_value = std::max(p->direct_write_value, mem_rec_value), p->direct_write_epoch = mirror_epoch;"
            not in texel_pool):
        raise SystemExit("FAIL: gpu_buffer does not note a storage texel buffer's write in place in this part")
    # (the drain may make a mirror only at a binding's lookups, in a recording: elsewhere the upload command buffer is not this
    # thread's open one, or there is none)
    if "const bool may_mirror = drain_may_mirror && mirror_on() && mirror_upload;" not in drain:
        raise SystemExit("FAIL: bg_drain makes a mirror outside a binding's lookups in a recording")
    bind = block(memory, "BufferRef gpu_buffer_bind(uint64_t gpu, uint64_t size, bool written) {")
    in_order("vk_memory.cpp: gpu_buffer_bind()", bind, [
        "std::lock_guard lk(pools_mu);",
        "MayMirror() { drain_may_mirror = true; }",
        "~MayMirror() { drain_may_mirror = false; }",
        "} may_mirror;",
        "import_in_background(guest, size)",
        "Pool* p = pool_of(guest, size);",
    ])
    if memory.count("drain_may_mirror = true") != 1:
        raise SystemExit("FAIL: drain_may_mirror is set outside gpu_buffer_bind's lookups")
    if "retire_pool(imp)" in drain:
        raise SystemExit("FAIL: bg_drain retires the import at the same start apart from the others it takes in")
    # (pool_lookup's merge carries the same flags: the two must stay alike)
    lookup = block(memory, "Pool* pool_lookup(uint64_t guest, uint64_t size) {")
    for flag in ("p.gpu_only |= o->second.gpu_only", "p.gpu_written |= o->second.gpu_written",
                 "p.trims = std::max(p.trims, o->second.trims)", "p.trim_epoch = std::max(p.trim_epoch, o->second.trim_epoch)",
                 "p.direct_write_value = std::max(p.direct_write_value, o->second.direct_write_value)",
                 "p.direct_write_epoch = std::max(p.direct_write_epoch, o->second.direct_write_epoch)"):
        if flag not in lookup or flag not in drain:
            raise SystemExit("FAIL: pool_lookup's merge and bg_drain's take-in do not carry the same flag: " + flag)
    wait = "import_grow::waited_for(x, end, range.lo, range.hi, want_lo, want_hi, chunk != 0,"
    in_order("vk_memory.cpp: pool_lookup()", lookup, [wait, "x == bg_current && async_grow_on()))"])
    # (the mirrors' trim: the pools made from a pool's live parts keep its in-place writes)
    if "m.direct_write_value = direct_write_value;" not in memory:
        raise SystemExit("FAIL: the mirrors' trim does not carry the in-place writes to the pools it makes")
    if '#include "import_grow.h"' not in memory:
        raise SystemExit("FAIL: vk_memory.cpp does not include import_grow.h")
    switches = (src / "gpu/vk/switches.def").read_text(encoding="utf-8")
    if "SW(RX_VK_ASYNC_GROW, kill, bool," not in switches:
        raise SystemExit("FAIL: switches.def has no RX_VK_ASYNC_GROW row")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="clang++")
    p.add_argument("--source", type=Path, default=ROOT)
    a = p.parse_args()
    source_checks(a.source)
    with tempfile.TemporaryDirectory(prefix="import-grow-") as temp:
        exe = Path(temp) / "import-grow"
        subprocess.run([a.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(a.source / "gpu/vk"),
                        str(ROOT / "tests/import_grow_test.cpp"), "-o", str(exe)], check=True)
        if subprocess.run([str(exe)], timeout=60).returncode:
            raise SystemExit("FAIL: tests/import_grow_test.cpp")
    print("RX_VK_ASYNC_IMPORT next to an import: grown over it in the background, taken in when drained, waited for: ok")


if __name__ == "__main__":
    main()
