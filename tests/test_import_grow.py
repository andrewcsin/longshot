"""RX_VK_ASYNC_IMPORT's read binding next to an import grows it in the background too (gpu/vk/import_grow.h; the map-change
proposal 04, after B1/B2).

With the switch on, a read binding in a chunk not imported yet is served from a copy while a background thread imports the
chunk. One next to an import (its chunks overlap one that does not hold it) still grew that import on the replay thread: a tour
Hyrule Field <-> Market twice left 51 such imports there, 588 ms, the most of what the switch left. Now its range is grown over
the imports it overlaps, as pool_lookup's plan grows a synchronous one, and sent too; when it is in, bg_drain takes in the imports
it holds whole (retired, their mirrors' flags carried, as pool_lookup's merge does) and drops it when one reaches past it.
Not grown, nor taken in when drained: over an import the GPU wrote past what is copied back (gpu_only) or through its mirror
(gpu_written: a write-back can be left out): the copy served meanwhile reads guest memory, where the synchronous path's pool
inherits that mirror. Not grown past 1 GB, or with RX_VK_ASYNC_GROW=0. The pool drained carries when the ones it took in were
last bound (else it is idle at once and given back under pressure). A lookup waits for a grown import under way that holds its
range rather than import again (in chunks only).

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


def source_checks(src):
    memory = (src / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    send = block(memory, "bool import_in_background(uint64_t guest, uint64_t size) {")
    # (grown before the copy's refusal and before anything is sent; the imports it overlaps with their gpu_only flag; the
    # grown range is what goes to the thread and what the queue keeps as under way)
    in_order("vk_memory.cpp: import_in_background()", send, [
        'static const bool grow_on = env_on_or("RX_VK_ASYNC_GROW", 1);',
        "const import_grow::Range g = import_grow::grow(lo, hi, grow_on,",
        "over.push_back({o->second.lo, o->second.hi, o->second.gpu_only, o->second.gpu_written});",
        "if (g.why != import_grow::Why::kGrown) {",
        "st_bg_grow_refused[(int)g.why]++;",
        "if (async_copy_late(guest, size)) {",
        "std::lock_guard lk(bg_mu);",
        "bg_inflight.emplace(g.lo, g.hi);",
        "bg_queue.push_back({g.lo, g.hi});",
    ])
    if "bg_queue.push_back({lo, hi});" in send:
        raise SystemExit("FAIL: import_in_background sends the binding's chunks, not the range grown over its neighbours")
    drain = block(memory, "void bg_drain() {")
    in_order("vk_memory.cpp: bg_drain()", drain, [
        "if (imp != imported.end() && imp->second.hi >= p.hi) {",
        "over.push_back(o), spans.push_back({o->second.lo, o->second.hi, o->second.gpu_only, o->second.gpu_written});",
        "if (!import_grow::takes_in(p.lo, p.hi, spans)) {",
        "const bool at_start = imp != imported.end();",
        "for (auto o : over)",
        "p.gpu_only |= o->second.gpu_only, p.gpu_written |= o->second.gpu_written, p.trims = std::max(p.trims, o->second.trims),",
        "p.trim_epoch = std::max(p.trim_epoch, o->second.trim_epoch), p.last_value = std::max(p.last_value, o->second.last_value),",
        "retire_pool(o);",
        "if (over.size() > (at_start ? 1u : 0u)) st_bg_grown++;",
        "imported_add(p);",
        "guest_pages_set(p.lo, p.hi, p.address);",
    ])
    if "retire_pool(imp)" in drain:
        raise SystemExit("FAIL: bg_drain retires the import at the same start apart from the others it takes in")
    # (pool_lookup's merge carries the same flags: the two must stay alike)
    lookup = block(memory, "Pool* pool_lookup(uint64_t guest, uint64_t size) {")
    for flag in ("p.gpu_only |= o->second.gpu_only", "p.gpu_written |= o->second.gpu_written",
                 "p.trims = std::max(p.trims, o->second.trims)", "p.trim_epoch = std::max(p.trim_epoch, o->second.trim_epoch)"):
        if flag not in lookup or flag not in drain:
            raise SystemExit("FAIL: pool_lookup's merge and bg_drain's take-in do not carry the same flag: " + flag)
    if "import_grow::waited_for(x, end, range.lo, range.hi, want_lo, want_hi, chunk != 0)" not in lookup:
        raise SystemExit("FAIL: pool_lookup does not wait for a grown import under way that holds its range")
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
