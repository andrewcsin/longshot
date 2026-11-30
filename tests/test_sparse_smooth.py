"""The sparse mirrors' binds kept out of the frames (gpu/vk/sparse_smooth.h, no game/GPU required).

RX 6800 (Windows, AMD 26.10.1): an area's arrival spent ~65 ms of the replay in one vkQueueBindSparse per new mirror, and
2-8 s later the idle sweep gave back 171 mirrors (1475 MB) at once; their spares' unbinding went in one bind that every
submission of recordings then waited for on the GPU, 40-110 ms frames. So the header's rules: a sweep gives back
RX_VK_MIRROR_GIVE_BACK_MB of long-idle mirrors at most (never holding one given back for room), the new mirrors at a
submission's start are bound together up to RX_VK_SPARSE_BIND_BATCH_MB a bind, and the submissions wait only for binds
that work after them may reach (a freed mirror's unbinding is not one; a spare's next bind waits for it on the queue).

The header is compiled and run, and vk_memory.cpp is read for where it uses the rules and for what keeps them safe: the
need value is what memory_sparse_wait waits for, the spares' unbinding alone is not needed, a bind into a spare waits for
its unbinding, the batch is sent before anything of the submission is (at the end of mirror_make's loop, and before a mirror
in it is given back), and the sweep holds only long-idle mirrors.

python -I -B tests/test_sparse_smooth.py [--cxx clang++]
"""
import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from srccut import block

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

MAIN = r"""
#include "sparse_smooth.h"
#include <cstdio>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) failures++, std::printf("FAIL: %s\n", what);
}
constexpr uint64_t MB = 1ull << 20;
}  // namespace

int main() {
    using namespace sparse_smooth;
    // (the sweep: 171 long-idle mirrors of ~8.6 MB, 1475 MB, at a 256 MB cap)
    {
        uint64_t given = 0, went = 0;
        for (int i = 0; i < 171; i++)
            if (give_back_now(false, true, given, 256 * MB)) given += 1475 * MB / 171, went++;
        check(went == 30 && given >= 256 * MB && given < 256 * MB + 1475 * MB / 171, "a sweep stops at the cap, past it by one mirror at most");
        check(give_back_now(false, true, 0, 256 * MB), "the first long-idle mirror always goes");
        check(give_back_now(false, true, 0, 0) && give_back_now(false, true, 1ull << 40, 0), "0: no cap, all of them at once as before");
        check(give_back_now(true, false, 1ull << 40, 256 * MB) && give_back_now(true, true, 1ull << 40, 256 * MB),
              "one given back for room is never held");
        check(!give_back_now(false, false, 0, 256 * MB) && !give_back_now(false, false, 0, 0), "one neither long idle nor for room stays");
        uint64_t left = 1475 * MB, sweeps = 0;   // (the rest at the next sweeps)
        while (left) {
            uint64_t g = 0;
            while (left && give_back_now(false, true, g, 256 * MB)) g += 8 * MB, left -= std::min(left, 8 * MB);
            sweeps++;
        }
        check(sweeps == 6, "1475 MB goes over six sweeps of 256 MB");
    }
    // (the new mirrors' binds together)
    {
        check(!bind_batch_flush(0, 600 * MB, 64 * MB), "nothing pending: a mirror larger than the cap joins the empty batch, alone");
        check(!bind_batch_flush(32 * MB, 32 * MB, 64 * MB), "up to the cap they go together");
        check(bind_batch_flush(60 * MB, 8 * MB, 64 * MB), "past it the pending ones go first");
        uint64_t pending = 0, binds = 0;
        for (int i = 0; i < 100; i++) {   // (100 mirrors of 4 MB: 7 binds, not 100)
            if (bind_batch_flush(pending, 4 * MB, 64 * MB)) binds++, pending = 0;
            pending += 4 * MB;
        }
        binds += pending != 0;
        check(binds == 7, "100 mirrors of 4 MB in 7 binds of 64 MB at most");
    }
    // (what the work after a bind waits for)
    {
        check(needed_after(3, 4, true, false) == 4, "a bind work after it may reach is waited for");
        check(needed_after(3, 4, false, false) == 3, "a freed mirror's unbinding is not");
        check(needed_after(3, 4, false, true) == 4, "RX_VK_SPARSE_UNBIND_ASYNC=0: every bind is, as before");
        check(needed_after(5, 4, true, false) == 5, "never backwards");
        check(spare_wait(4, 3) == 4 && spare_wait(4, 4) == 0 && spare_wait(0, 0) == 0,
              "a spare's next bind waits for its unbinding while the GPU has not reached it");
    }
    if (failures) return 1;
    std::printf("sparse_smooth: ok\n");
    return 0;
}
"""


def need(text, needles, where):
    for n in needles:
        if n not in text:
            raise SystemExit(f"vk_memory.cpp: {where} no longer has: {n}")


def ordered(text, needles, where):
    at = -1
    for n in needles:
        nxt = text.find(n, at + 1)
        if nxt < 0:
            raise SystemExit(f"vk_memory.cpp: {where} no longer has, in this order: {n}")
        at = nxt


def check_source():
    mem = (ROOT / "gpu/vk/vk_memory.cpp").read_text(encoding="utf-8")
    need(mem, ['#include "sparse_smooth.h"'], "the file")
    # (what the submissions wait for: the need value, raised only by a bind that succeeded)
    wait = block(mem, "bool memory_sparse_wait(VkSemaphoreSubmitInfo* w) {")
    need(wait, ["sparse_tl_need.load("], "memory_sparse_wait()")
    if "sparse_tl_value" in wait:
        raise SystemExit("vk_memory.cpp: memory_sparse_wait() waits for the latest bind again, a freed mirror's unbinding too")
    binds = block(mem, "bool sparse_bind_infos(")
    ordered(binds, ["std::lock_guard qk(dev.present_mu);", "if (wait_for) {", "si.pWaitSemaphores = &sparse_tl;",
                    "vkQueueBindSparse(dev.queue, 1, &si, VK_NULL_HANDLE)", "if (res == VK_SUCCESS) {",
                    "sparse_tl_need.store(sparse_smooth::needed_after(", "!sparse_unbind_async()"], "sparse_bind_infos()")
    need(block(mem, "bool sparse_unbind_async() {"), ['getenv("RX_VK_SPARSE_UNBIND_ASYNC")', "!v || !env_value_off(v)"], "sparse_unbind_async()")
    # (only the spares' unbinding is left unwaited; a released block's unbinding and every bind giving memory stay needed)
    reap = block(mem, "void sparse_reap() {")
    need(reap, ["sparse_bind_infos(std::move(infos), &unbound);", "if (!sparse_bind_infos(std::move(infos), &after, false)) {"], "sparse_reap()")
    unwaited = re.findall(r"sparse_bind_infos\([^;]*,\s*false", mem)
    if unwaited != ["sparse_bind_infos(std::move(infos), &after, false"]:
        raise SystemExit("vk_memory.cpp: a bind other than the spares' unbinding is not waited for by the work after it")
    need(block(mem, "void sparse_grow_all(const std::vector<Pool*>& pools) {"), ["sparse_bind_infos(std::move(infos))"], "sparse_grow_all()")
    # (a bind into a spare waits for its unbinding, only while the work after does not: RX_VK_SPARSE_UNBIND_ASYNC=0 is the old
    # bind with no wait of its own, the whole change off; the batch is bound with the largest of those)
    fill = block(mem, "bool sparse_fill(")
    ordered(fill, ["spare_after && sparse_unbind_async() ? sparse_smooth::spare_wait(spare_after, sparse_tl_done()) : 0", "if (ok && sparse_together && !binds.empty()) {",
                   "sparse_smooth::bind_batch_flush(sparse_together->bytes, bytes, sparse_together_cap())", "sparse_together_flush();",
                   "sparse_together->items.push_back({&p, buffer, std::move(binds), wait_for});", "ok = sparse_bind(buffer, binds, wait_for);"],
            "sparse_fill()")
    flush = block(mem, "void sparse_together_flush() {")
    ordered(flush, ["wait_for = std::max(wait_for, o.wait_for);", "sparse_bind_infos(std::move(infos), nullptr, true, wait_for)",
                    "if (!sparse_bind(o.buffer, o.binds, o.wait_for))", "sparse_unfill(*o.p, o.buffer, o.binds)", "t->items.clear();"],
            "sparse_together_flush()")
    unfill = block(mem, "void sparse_unfill(")
    ordered(unfill, ["if (p.mirror != buffer || !p.sparse || p.mstate != Pool::MIRROR_ON) {", "block_has_set(p, i, false);",
                     "free_sparse_block(p.blocks[i]);", "p.wanted[i] = 1;", "mirror_bytes -= std::min(mirror_bytes, b);",
                     "sparse_table(p, buffer_address(p.mirror), 0, p.has.size());", "sparse_wanted.push_back(&p);"], "sparse_unfill()")
    need(block(mem, "uint64_t sparse_together_cap() {"), ['env_int("RX_VK_SPARSE_BIND_BATCH_MB", (int)sparse_smooth::kBindBatchMb)'],
         "sparse_together_cap()")
    # (sent before anything of the submission is: right after mirror_make's loop, and before a mirror in it is given back,
    # so that its dead entry's binds value counts its bind)
    begin = block(mem, "void memory_begin_submission() {")
    ordered(begin, ["SparseTogether together;", "if (mirror_sparse_on() && sparse_together_cap()) sparse_together = &together;",
                    "for (Pool* p : mirror_wanted) mirror_make(*p);", "sparse_together_flush();", "sparse_together = nullptr;",
                    "trims_settle();"], "memory_begin_submission()")
    free = block(mem, "void mirror_free(Pool& p) {")
    ordered(free, ["if (sparse_together)", "if (o.buffer == p.mirror) {", "sparse_together_flush();",
                   "dead_sparse.push_back({p.mirror, std::max(mem_rec_value, p.last_value), {}, sparse_tl_value.load(std::memory_order_relaxed)});"],
            "mirror_free()")
    # (the sweep: the cap holds only long-idle mirrors, the oldest first; for room they always go)
    give = block(mem, "void mirrors_give_back(uint64_t want_bytes) {")
    ordered(give, ['env_int("RX_VK_MIRROR_GIVE_BACK_MB", (int)sparse_smooth::kGiveBackMb)', "for (Pool* p : idle) {",
                   "for_room = mirror_bytes + want_bytes > mirror_budget();", "if (!long_idle && !for_room) continue;",
                   "if (!sparse_smooth::give_back_now(for_room, long_idle, given, cap)) {", "if (!for_room) given += mirror_size(*p);",
                   "mirror_free(*p);", "held for a later sweep %lld times"], "mirrors_give_back()")
    if give.index("std::sort(idle.begin()") > give.index("for (Pool* p : idle) {"):
        raise SystemExit("vk_memory.cpp: mirrors_give_back() holds mirrors before it sorts them oldest first")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    with tempfile.TemporaryDirectory(prefix="sparse-smooth-") as tmp:
        cpp = Path(tmp) / "sparse_smooth.cpp"
        exe = Path(tmp) / "sparse-smooth.exe"
        cpp.write_text(MAIN, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I" + str(ROOT / "gpu/vk"), str(cpp), "-o", str(exe)],
                       check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
