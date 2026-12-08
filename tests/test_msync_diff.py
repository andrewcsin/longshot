"""A slow PCIe link's mirror syncs by 256-byte blocks (gpu/vk/msync_diff.h; no game, no GPU), compiled and run on made-up
pages, and the source that uses them in vk_memory.cpp.

The rules: a block's hash changes with any of its bytes and only its own; a page not known is sent whole, a known one only
its changed blocks, neighbouring ones as one region, nothing when none changed; a mirror given those regions over many
syncs holds the source's bytes; the state's key (the pool's range and mirror) and its forgetting (a page, a range, all).
The source: only pools the GPU never writes and with no shadow are diffed, the hashes are made in the capture's copy and
its late pages' taken out, a page without hashes or partly in the pool goes whole, and every other writer of a mirror
(a live sync, a page kept for the GPU, the readback refresh, a sparse fill, a mirror made or given back) forgets.

    python -I -B tests/test_msync_diff.py [--cxx g++]
"""
import argparse
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block   # noqa: E402

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

PROGRAM = r"""
#include "msync_diff.h"
#include <cstdio>
#include <utility>
#include <vector>
using namespace mkwvk::msync_diff;
static int failures = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { std::printf("FAIL: %s (line %d)\n", #__VA_ARGS__, __LINE__); failures++; } } while (0)
using Regions = std::vector<std::pair<uint32_t, uint32_t>>;
static uint32_t sync(State& s, uint64_t page, const uint8_t* bytes, Regions& out) {
    uint64_t h[kBlocks];
    page_hashes(bytes, h);
    out.clear();
    return sync_page(s, page, h, [&](uint32_t at, uint32_t len) { out.push_back({at, len}); });
}
static uint64_t rnd = 88172645463325252ull;
static uint64_t next() { rnd ^= rnd << 13, rnd ^= rnd >> 7, rnd ^= rnd << 17; return rnd; }
int main() {
    static uint8_t page[kPage], other[kPage];
    for (uint32_t i = 0; i < kPage; i++) page[i] = (uint8_t)next();
    uint64_t base[kBlocks], h[kBlocks];
    page_hashes(page, base);
    page_hashes(page, h);
    for (uint32_t b = 0; b < kBlocks; b++) CHECK(base[b] == h[b] && base[b] == block_hash(page + b * kBlock));
    for (uint32_t b = 0; b + 1 < kBlocks; b++) CHECK(base[b] != base[b + 1]);
    {   // (each bit of block 5 flipped: block 5's hash changes, no other block's)
        int bad = 0;
        for (uint32_t bit = 0; bit < kBlock * 8; bit++) {
            page[5 * kBlock + bit / 8] ^= (uint8_t)(1u << (bit % 8));
            page_hashes(page, h);
            for (uint32_t b = 0; b < kBlocks; b++) bad += b == 5 ? h[b] == base[b] : h[b] != base[b];
            page[5 * kBlock + bit / 8] ^= (uint8_t)(1u << (bit % 8));
        }
        CHECK(bad == 0);
        static uint8_t zero[kBlock], one[kBlock];
        one[kBlock - 1] = 1;
        CHECK(block_hash(zero) != block_hash(one));
    }
    const uint64_t lo = 0x10000000, hi = lo + 4 * kPage, first = lo / kPage, mirror = 0xabc;
    State s;
    CHECK(!s.made_for(lo, hi, mirror));
    s.reset(lo, hi, mirror);
    CHECK(s.made_for(lo, hi, mirror) && !s.made_for(lo, hi, 0xabd) && !s.made_for(lo, hi + kPage, mirror) && !s.made_for(lo, hi, 0));
    CHECK(s.pages() == 4 && !s.is_known(first));
    Regions r;
    CHECK(sync(s, first, page, r) == kPage && r == Regions{{0, kPage}});   // (the first sync: whole)
    CHECK(s.is_known(first) && !s.is_known(first + 1));
    CHECK(sync(s, first, page, r) == 0 && r.empty());                     // (nothing changed: nothing sent)
    std::memcpy(other, page, kPage);
    other[3 * kBlock + 17] ^= 0x40;
    CHECK(sync(s, first, other, r) == kBlock && r == Regions{{3 * kBlock, kBlock}});   // (one block)
    other[4 * kBlock] ^= 1, other[5 * kBlock + 255] ^= 1, other[9 * kBlock + 9] ^= 1;
    CHECK(sync(s, first, other, r) == 3 * kBlock && (r == Regions{{4 * kBlock, 2 * kBlock}, {9 * kBlock, kBlock}}));   // (merged, and apart)
    other[0] ^= 1, other[kPage - 1] ^= 1;
    CHECK(sync(s, first, other, r) == 2 * kBlock && (r == Regions{{0, kBlock}, {15 * kBlock, kBlock}}));   // (the page's ends)
    for (uint32_t b = 0; b < kBlocks; b++) other[b * kBlock + 1] ^= 0x80;
    CHECK(sync(s, first, other, r) == kPage && r == Regions{{0, kPage}});   // (all of them: one region)
    s.forget_page(first);
    CHECK(!s.is_known(first) && sync(s, first, other, r) == kPage && r == Regions{{0, kPage}});   // (forgotten: whole)
    for (uint64_t p = first; p < first + 4; p++) sync(s, p, page, r);
    s.forget(kPage - 1, 2);   // (the last byte of page 0 and the first of page 1)
    CHECK(!s.is_known(first) && !s.is_known(first + 1) && s.is_known(first + 2) && s.is_known(first + 3));
    s.forget(2 * kPage, 1);
    CHECK(!s.is_known(first + 2) && s.is_known(first + 3));
    s.forget(3 * kPage, 0);
    CHECK(s.is_known(first + 3));
    CHECK(sync(s, first + 4, page, r) == kPage && r == Regions{{0, kPage}} && !s.is_known(first + 4));   // (out of range: whole)
    CHECK(sync(s, first - 1, page, r) == kPage && !s.is_known(first - 1));
    s.reset(lo, hi, 0xdef);   // (another mirror: nothing known)
    CHECK(!s.is_known(first + 3) && sync(s, first + 3, page, r) == kPage);
    s.drop();
    CHECK(!s.made_for(lo, hi, 0xdef) && !s.is_known(first + 3) && s.pages() == 0);
    {   // (a pool that starts within a page: its first page counts)
        State t;
        t.reset(lo + 100, lo + kPage + 1, mirror);
        CHECK(t.pages() == 2 && t.first == first);
    }
    {   // (many syncs of random edits: the mirror given only the regions sent holds the page's bytes each time)
        State m;
        m.reset(lo, lo + kPage, mirror);
        static uint8_t src[kPage], dst[kPage];
        for (uint32_t i = 0; i < kPage; i++) src[i] = (uint8_t)next(), dst[i] = (uint8_t)~src[i];
        int wrong = 0;
        uint64_t sent = 0;
        for (int round = 0; round < 2000; round++) {
            const int edits = (int)(next() % 5);
            for (int k = 0; k < edits; k++) src[next() % kPage] = (uint8_t)next();
            if (next() % 97 == 0) m.forget_page(first);
            uint64_t hh[kBlocks];
            page_hashes(src, hh);
            sent += sync_page(m, first, hh, [&](uint32_t at, uint32_t len) { std::memcpy(dst + at, src + at, len); });
            wrong += std::memcmp(src, dst, kPage) != 0;
        }
        CHECK(wrong == 0);
        CHECK(sent < 2000ull * kPage / 4);   // (most of each page left alone)
    }
    {   // (the hashes are kept by chunks, made at a page's first sync: a pool is not its whole size in zeros at the first one)
        State big;
        big.reset(lo, lo + 4096ull * kPage, mirror);   // (16 MB: eight chunks)
        size_t made = 0;
        for (const auto& c : big.chunk) made += c.size();
        CHECK(big.chunk.size() == 8 && made == 0);
        Regions rr;
        CHECK(sync(big, first + 3 * kChunkPages + 5, page, rr) == kPage);
        made = 0;
        for (const auto& c : big.chunk) made += c.size();
        CHECK(made == (size_t)kChunkPages * kBlocks && big.is_known(first + 3 * kChunkPages + 5));   // (one chunk)
        CHECK(sync(big, first + 3 * kChunkPages + 5, page, rr) == 0);   // (known in its chunk)
        CHECK(sync(big, first + 7 * kChunkPages + 511, page, rr) == kPage);   // (the last page of the last chunk)
    }
    {   // (a capture's late slots lose their hashes; one past the end is no write past it)
        std::vector<uint8_t> ok = {1, 1, 1, 1, 1};
        drop_late(ok, {1, 4, 9});
        CHECK((ok == std::vector<uint8_t>{1, 0, 1, 1, 0}));
        std::vector<uint8_t> none;
        drop_late(none, {0, 2});
        CHECK(none.empty());
    }
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
"""


POOL_PROGRAM = r"""
#include <atomic>
#include <chrono>
#include <cstdio>
#include "msync_diff.h"
namespace msync_diff = mkwvk::msync_diff;
static int failures = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { std::printf("FAIL: %s (line %d)\n", #__VA_ARGS__, __LINE__); failures++; } } while (0)
static bool slow_link = true;
static bool msync_diff_on() { return slow_link; }
struct Pool {
    uint64_t lo = 0x10000000, hi = 0x10000000 + 8 * 4096, mirror = 0xabc;
    bool gpu_written = false, gpu_only = false, shadow = false;
    msync_diff::State msd;
};
@CUT@
static bool known_page(Pool& p) {   // (a page synced into the pool's state, then asked about)
    uint64_t h[msync_diff::kBlocks] = {1};
    msync_diff::sync_page(p.msd, p.lo / 4096, h, [](uint32_t, uint32_t) {});
    return p.msd.is_known(p.lo / 4096);
}
int main() {
    CHECK(!msd_hash_wanted(true));   // (no pool has synced by blocks yet: nothing to hash for)
    Pool w;
    w.gpu_written = true;
    CHECK(!msync_diff_pool(w) && !msd_hash_wanted(true));   // (a pool that does not sync by blocks starts no hashing)
    Pool p;
    CHECK(msync_diff_pool(p) && p.msd.made_for(p.lo, p.hi, p.mirror));
    CHECK(msd_hash_wanted(true) && !msd_hash_wanted(false));   // (a hash only where it costs nothing: the capture's cached or staged pages)
    slow_link = false;
    CHECK(!msd_hash_wanted(true));
    slow_link = true;
    CHECK(known_page(p) && msync_diff_pool(p) && p.msd.is_known(p.lo / 4096));   // (the same range and mirror keep what is known)
    p.hi += 4096;
    CHECK(msync_diff_pool(p) && !p.msd.is_known(p.lo / 4096));   // (another range: nothing known)
    CHECK(known_page(p));
    p.mirror = 0xabd;
    CHECK(msync_diff_pool(p) && !p.msd.is_known(p.lo / 4096));   // (another mirror)
    CHECK(known_page(p));
    p.lo += 4096;
    CHECK(msync_diff_pool(p) && !p.msd.is_known(p.lo / 4096) && p.msd.first == p.lo / 4096);   // (another start)
    for (int why = 0; why < 4; why++) {   // (a pool the GPU writes by a binding or a guessed range, with a shadow, or without a mirror: never)
        Pool q;
        CHECK(msync_diff_pool(q) && known_page(q));
        if (why == 0) q.gpu_written = true;
        if (why == 1) q.gpu_only = true;
        if (why == 2) q.shadow = true;
        if (why == 3) q.mirror = 0;
        CHECK(!msync_diff_pool(q) && q.msd.known.empty() && !q.msd.made_for(q.lo, q.hi, 0xabc));   // (and what it knew let go)
    }
    if (failures) return 1;
    std::printf("ok\n");
    return 0;
}
"""


def need(where, text, needles):
    for needle in needles:
        if needle not in text:
            raise SystemExit("FAIL: %s no longer has: %s" % (where, needle))


def check_source():
    mem = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    need("vk_memory.cpp", mem, ['#include "msync_diff.h"'])
    need("msync_diff_on", block(mem, "bool msync_diff_on() {"), ['env_on("RX_VK_SLOW_LINK")'])
    need("msync_diff_pool", block(mem, "bool msync_diff_pool(Pool& p) {"), [
        "!p.gpu_written", "!p.gpu_only", "!p.shadow", "p.msd.made_for(p.lo, p.hi, (uint64_t)p.mirror)",
        "p.msd.reset(p.lo, p.hi, (uint64_t)p.mirror)", "p.msd.drop()"])
    need("copy_part", block(mem, "void copy_part(const CopyPart& w) {"), [
        "msync_diff::page_hashes(src, w.bh + (uint64_t)q * msync_diff::kBlocks);", "w.bh_ok[q] = 1;"])
    make = block(mem, "std::unique_ptr<Capture> capture_make() {")
    need("capture_make", make, ["c->bh_ok.clear();", "bh_put(std::exchange(c->bh, {}));",
                                "Capture* const hashed = msd_hash_wanted(c->buf_cached || !c->sidx.empty()) ? c.get() : nullptr;",
                                "if (hashed) bh_get(c->bh);"])
    if make.count("bh_get(") != 1:
        raise SystemExit("FAIL: capture_make: a capture that hashes nothing takes a recycled hash vector")
    take = block(mem, "bool take_capture(std::unique_ptr<Capture> c, uint64_t value, uint64_t completed) {")
    need("take_capture", take, ["bh_keep(b.bh, c->bh, c->bh_ok.size()), b.bh_ok = std::move(c->bh_ok);",
                                "msync_diff::drop_late(b.bh_ok, c->late);", "cap_bufs.emplace(g, std::move(b));"])
    if not take.index("cap_bytes += b.size;") < take.index("cap_bufs.emplace(g, std::move(b));"):
        raise SystemExit("FAIL: take_capture: the kept buffer's size is read after it is moved into cap_bufs")
    sync = block(mem, "void mirror_sync(Pool& p) {")
    need("mirror_sync", sync, [
        "const bool by_blocks = msync_diff_pool(p);",
        "by_blocks && gb - ga == 4096 ? b->second.hashes(e.slot) : nullptr",
        "msync_diff::sync_page(p.msd, page, now,",
        "append_capture_copy(to, {(uint64_t)e.slot * 4096 + at, ga - p.lo + at, len});",
        "msd_check_after(p, checks);"])
    if sync.count("if (by_blocks) p.msd.forget_page(page)") != 3:
        raise SystemExit("FAIL: mirror_sync: a page kept for the GPU, one without hashes and a live one must each be forgotten")
    if not sync.index("msync_pass_flush();") < sync.index("msd_check_after(p, checks);"):
        raise SystemExit("FAIL: mirror_sync: the check reads the mirror back before the sync's own pass is recorded")
    # (the readback refresh's forgets, one a copy into a mirror, are run by test_rb_refresh_plan.py)
    need("memory_rb_refresh", block(mem, "bool memory_rb_refresh(VkCommandBuffer up) {"), ["pp->msd.forget(r.dstOffset, r.size);"])
    need("sparse_grow_all", block(mem, "void sparse_grow_all(const std::vector<Pool*>& pools) {"),
         ["for (const VkBufferCopy& c : fill) shadow_forget(p, c.dstOffset, c.size), p.msd.forget(c.dstOffset, c.size);"])
    give = block(mem, "void mirror_free(Pool& p) {")
    if not give.index("p.msd.drop();") < give.index("p.mirror = VK_NULL_HANDLE"):
        raise SystemExit("FAIL: mirror_free: the state is not let go with the mirror")
    if mem.count("p->msd.drop();   // (a new mirror") != 1:
        raise SystemExit("FAIL: mirror_make: a new mirror does not start with nothing known")
    resolve = block(mem, "void mem_check_probes_resolve() {")
    need("mem_check_probes_resolve", resolve, ["if (pr.after)", "st_msd.stale++", "st_msd.same++"])
    replay = (VK / "vk_replay.cpp").read_text(encoding="utf-8")
    need("vk_replay.cpp", replay, ["msync_diff_report(120.0);"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()
    check_source()
    mem = (VK / "vk_memory.cpp").read_text(encoding="utf-8")
    cut = "\n".join([between(mem, "std::atomic<int64_t> msd_diffable_ms", ";") + ";", block(mem, "int64_t msd_now_ms() {"),
                     block(mem, "bool msd_hash_wanted(bool hash_source) {"), block(mem, "bool msync_diff_pool(Pool& p) {")])
    with tempfile.TemporaryDirectory() as tmp:
        pool = Path(tmp) / "msync_diff_pool_test.cpp"
        pool_exe = Path(tmp) / "msync_diff_pool_test.exe"
        pool.write_text(POOL_PROGRAM.replace("@CUT@", cut), encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(pool), "-o", str(pool_exe)], check=True)
        out = subprocess.run([str(pool_exe)], capture_output=True, text=True)
        print(out.stdout, end="")
        if out.returncode:
            raise SystemExit("FAIL: msync_diff_pool's rules")
        src = Path(tmp) / "msync_diff_test.cpp"
        exe = Path(tmp) / "msync_diff_test.exe"
        src.write_text(PROGRAM, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror", "-I", str(VK), str(src), "-o", str(exe)], check=True)
        out = subprocess.run([str(exe)], capture_output=True, text=True)
        print(out.stdout, end="")
        if out.returncode:
            raise SystemExit("FAIL: msync_diff.h's rules")
    print("ok: msync_diff.h's blocks, merges and fall-backs, and the syncs that use them only where nothing else writes the mirror")


if __name__ == "__main__":
    main()
