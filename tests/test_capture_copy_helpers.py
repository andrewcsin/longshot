"""The capture's copy helpers: copy_pages and copy_pairs share them, and each call waits for its own parts only.

take_capture's texture shadow copies its pages on the helpers (copy_pairs), and a capture copies guest pages on them
(copy_pages), possibly from another thread at the same time. Each call must return with every one of its own copies
made, whatever the other caller has queued, and none may wait forever. A caller runs its own parts no helper has taken:
with every helper busy on another caller's copies, copy_pairs (pools_mu and shadow_mu held) still returns. The shadow pass itself is checked by its shape:
the pages copied now keep their slots and are copied through copy_pairs, the others written are erased.
A slow link's block hashes (copy_pages(..., &cap)) are those of the bytes each slot got, and a capture's kept buffer holds
only the part of a recycled hash vector it uses (bh_keep): a load's long vector goes back for the next captures.

python -I -B tests/test_capture_copy_helpers.py [--cxx g++]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def block(text, marker, tail=""):
    start = text.index(marker)
    end = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[end] == "{") - (text[end] == "}")
        end += 1
    if tail:
        end = text.index(tail, end) + len(tail)
    return text[start:end]


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--cxx", default="g++")
    a = p.parse_args()
    source = (ROOT / "gpu" / "vk" / "vk_memory.cpp").read_text(encoding="utf-8")
    take = block(source, "bool take_capture(")
    for needle, why in (("copy_pairs(pairs.data()", "the shadow's copies do not go through the copy helpers"),
                        ("c->slots[j] == i", "the pages copied now are erased before they are copied again"),
                        ("shadow_erase(c->copied[i])", "a full shadow keeps the old copy of a page it could not replace")):
        if needle not in take:
            raise SystemExit("take_capture: " + why)
    if take.index("copy_pairs(pairs.data()") > take.index("const auto tk1"):
        raise SystemExit("take_capture: the shadow's copies are made after shadow_mu is let go")
    if "void bh_keep(" not in source or "bh_keep(b.bh, c->bh, c->bh_ok.size())" not in take:
        raise SystemExit("FAIL: take_capture keeps a capture's recycled hash vector whole in its kept buffer, however long "
                         "(a load's 8 MB one with a small capture): no bh_keep")
    parts = [source[source.index("struct CopyPair {"):source.index("\n", source.index("struct CopyPair {"))],
             block(source, "struct CopyPart {", ";"),
             block(source, "void copy_part(const CopyPart& w)"),
             block(source, "struct CopyHelpers {", ";"),
             block(source, "void copy_helper_main()"),
             block(source, "int capture_copy_helpers()"),
             block(source, "void copy_split(CopyPart whole"),
             block(source, "void copy_pages(const uint32_t* pages"),
             block(source, "void copy_pairs(const CopyPair* pairs"),
             source[source.index("std::mutex bh_mu;"):source.index("void bh_get(")],
             block(source, "void bh_get(std::vector<uint64_t>& v)"),
             block(source, "void bh_put(std::vector<uint64_t>&& v)"),
             block(source, "void bh_keep(")]
    fixture = r'''#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::fflush(stderr); std::_Exit(1); } } while (0)
typedef size_t SIZE_T;
constexpr uint64_t kPageShift = 12;
static std::vector<uint8_t> guest(4096 * 4096);   // (16 MB of "guest memory")
struct Host { void* guest_base() { return guest.data(); } uint64_t guest_size() { return guest.size(); } } host_obj, *host = &host_obj;
static std::atomic<bool> hold_guest{false};   // (copy_pages' guest copies wait while it is set: the helpers kept busy)
// (capture_threads as the game sets it from RX_VK_CAPTURE_THREADS: the count plus one; unset Auto)
static struct { int capture_threads = 0; } fixture_settings;
static const auto& settings_start() {
    const char* e = std::getenv("RX_VK_CAPTURE_THREADS");
    fixture_settings.capture_threads = e ? std::atoi(e) + 1 : 0;
    return fixture_settings;
}
static std::atomic<int> held{0};
static const uint8_t* unreadable = nullptr;   // (a guest address the stub's copies fail on, as a page the OS refuses)
static bool guarded_copy(void* dst, const void* src, size_t n) {
    if (hold_guest.load()) {
        held++;
        while (hold_guest.load()) std::this_thread::yield();
    }
    if (unreadable && (const uint8_t*)src <= unreadable && unreadable < (const uint8_t*)src + n) return false;
    std::memcpy(dst, src, n);
    return true;
}
static void copy_fence() {}   // (#1619's fence after a page-by-page retry: the stub's copies are plain memcpy)
static int GetCurrentThread() { return 0; }
static void SetThreadDescription(int, const wchar_t*) {}
#include "''' + (ROOT / "gpu" / "vk" / "msync_diff.h").as_posix() + r'''"
namespace msync_diff = mkwvk::msync_diff;
struct Capture { std::vector<uint64_t> bh; std::vector<uint8_t> bh_ok; bool buf_cached = false; };   // (copy_pages' hashes: a slow link's)
''' + "\n".join(parts) + r'''
static void fill(uint8_t* p, uint32_t seed) { for (int i = 0; i < 4096; i += 4) { uint32_t v = seed * 2654435761u + i; std::memcpy(p + i, &v, 4); } }
int main() {
    for (uint32_t pg = 0; pg < 4096; pg++) fill(guest.data() + (uint64_t)pg * 4096, pg + 1);
    std::atomic<bool> stop{false};
    // (another thread keeps the helpers busy with captures of guest pages, as the replay thread's would)
    std::thread other([&] {
        std::vector<uint32_t> pages(3000);
        std::vector<uint8_t> out(pages.size() * 4096), ok(pages.size());
        for (int round = 0; !stop.load(); round++) {
            for (size_t i = 0; i < pages.size(); i++) pages[i] = (uint32_t)((i * 7 + round) % 4096);
            copy_pages(pages.data(), (int64_t)pages.size(), out.data(), ok.data());
            for (size_t i = 0; i < pages.size(); i++) {
                CHECK(ok[i]);
                CHECK(std::memcmp(out.data() + i * 4096, guest.data() + (uint64_t)pages[i] * 4096, 4096) == 0);
            }
        }
    });
    // (this thread: the shadow's pairs, of every size around the helpers' threshold, each checked as soon as its call returns)
    std::vector<uint8_t> src(2500 * 4096), dst(2500 * 4096);
    for (int round = 0; round < 200; round++) {
        static const int sizes[] = {1, 127, 128, 129, 500, 2500};
        const int n = sizes[round % 6];
        for (int i = 0; i < n; i++) fill(src.data() + (uint64_t)i * 4096, (uint32_t)(round * 10007 + i));
        std::memset(dst.data(), 0, (size_t)n * 4096);
        std::vector<CopyPair> pairs;
        for (int i = 0; i < n; i++) pairs.push_back({dst.data() + (uint64_t)(n - 1 - i) * 4096, src.data() + (uint64_t)i * 4096});
        copy_pairs(pairs.data(), (int64_t)pairs.size());
        for (int i = 0; i < n; i++) CHECK(std::memcmp(dst.data() + (uint64_t)(n - 1 - i) * 4096, src.data() + (uint64_t)i * 4096, 4096) == 0);
    }
    stop = true;
    other.join();
    {   // (every helper (RX_VK_CAPTURE_THREADS=2) and the other caller held in copy_pages' guest copies: copy_pairs runs its
        // own parts and returns)
        hold_guest = true;
        std::vector<uint32_t> pages(3000);
        for (size_t i = 0; i < pages.size(); i++) pages[i] = (uint32_t)i;
        std::vector<uint8_t> out(pages.size() * 4096), ok(pages.size());
        std::thread held_caller([&] { copy_pages(pages.data(), (int64_t)pages.size(), out.data(), ok.data()); });
        while (held.load() < 3) std::this_thread::yield();
        const int n = 2500;
        for (int i = 0; i < n; i++) fill(src.data() + (uint64_t)i * 4096, (uint32_t)(77 + i));
        std::vector<CopyPair> pairs;
        for (int i = 0; i < n; i++) pairs.push_back({dst.data() + (uint64_t)i * 4096, src.data() + (uint64_t)i * 4096});
        copy_pairs(pairs.data(), n);
        CHECK(std::memcmp(dst.data(), src.data(), (size_t)n * 4096) == 0);
        hold_guest = false;
        held_caller.join();
        for (size_t i = 0; i < pages.size(); i++) CHECK(ok[i] && std::memcmp(out.data() + i * 4096, guest.data() + i * 4096, 4096) == 0);
    }
    {   // (a slow link's hashes, copy_pages(..., &cap): what is hashed is what the slot got; none for a copy that failed, for a
        // page with no staging in a write-combined buffer, or past the slots; a kept vector longer than needed is not resized)
        const int64_t n = 40;
        std::vector<uint32_t> pages(n);
        for (int64_t i = 0; i < n; i++) pages[i] = (uint32_t)(100 + i);
        pages[7] = 4096 + 3;   // (outside the guest memory: not copied, ok 0)
        unreadable = guest.data() + (uint64_t)pages[11] * 4096 + 5;   // (a page whose copy fails: ok 0 and no hash, in a run of good ones)
        auto hashes_of = [&](const uint8_t* page) { uint64_t h[msync_diff::kBlocks]; msync_diff::page_hashes(page, h);
                                                    return std::vector<uint64_t>(h, h + msync_diff::kBlocks); };
        auto hashed_at = [&](Capture& cap, int64_t i) { const uint64_t* b = cap.bh.data() + (uint64_t)i * msync_diff::kBlocks;
                                                        return std::vector<uint64_t>(b, b + msync_diff::kBlocks); };
        for (int mode = 0; mode < 3; mode++) {   // (0: cached buffer, 1: write-combined with staging for the odd pages, 2: write-combined, no staging)
            Capture cap;
            cap.buf_cached = mode == 0;
            cap.bh.assign((size_t)(n + 10) * msync_diff::kBlocks, 0xdeadbeef);   // (a kept vector, longer: its content is not read)
            std::vector<uint8_t> out(n * 4096), ok(n), stage(n * 4096);
            std::vector<int32_t> sidx(n, -1);
            int32_t tn = 0;
            for (int64_t i = 0; i < n; i++) if (i % 2) sidx[i] = tn++;
            if (mode == 1) copy_pages(pages.data(), n, out.data(), ok.data(), stage.data(), sidx.data(), &cap);
            else copy_pages(pages.data(), n, out.data(), ok.data(), nullptr, nullptr, &cap);
            CHECK(cap.bh_ok.size() == (size_t)n && cap.bh.size() == (size_t)(n + 10) * msync_diff::kBlocks);
            CHECK(!ok[7] && !cap.bh_ok[7] && !ok[11] && !cap.bh_ok[11]);
            for (int64_t i = 0; i < n; i++) {
                if (i == 7 || i == 11) continue;
                CHECK(ok[i]);
                const bool want = mode == 0 || (mode == 1 && sidx[i] >= 0);
                CHECK((cap.bh_ok[i] != 0) == want);
                if (want) CHECK(hashed_at(cap, i) == hashes_of(out.data() + i * 4096) && hashed_at(cap, i) == hashes_of(guest.data() + (uint64_t)pages[i] * 4096));
            }
        }
        unreadable = nullptr;
        Capture plain;   // (no capture to hash into: nothing made)
        std::vector<uint8_t> out(n * 4096), ok(n);
        copy_pages(pages.data(), n, out.data(), ok.data());
        CHECK(plain.bh.empty() && plain.bh_ok.empty());
        Capture empty;   // (a vector too short grows)
        copy_pages(pages.data(), n, out.data(), ok.data(), nullptr, nullptr, &empty);
        CHECK(empty.bh.size() == (size_t)n * msync_diff::kBlocks);
    }
    {   // (a capture's hashes into its kept buffer, bh_keep: a recycled vector far longer than the capture needs (a load's) is not
        // kept with it, the kept buffer gets the part used and the long one is free for the next captures; one about the right
        // size is moved, not copied)
        const size_t n = 40, need = n * msync_diff::kBlocks;
        std::vector<uint64_t> big(need * 50), kept;
        for (size_t i = 0; i < big.size(); i++) big[i] = i * 3 + 1;
        const uint64_t* big_data = big.data();
        bh_keep(kept, big, n);
        CHECK(kept.size() == need && big.empty());
        for (size_t i = 0; i < need; i++) CHECK(kept[i] == i * 3 + 1);
        std::vector<uint64_t> back;
        bh_get(back);
        CHECK(back.data() == big_data && back.size() == need * 50);
        std::vector<uint64_t> fit(need + need / 2), kept2;
        const uint64_t* fit_data = fit.data();
        bh_keep(kept2, fit, n);
        CHECK(kept2.data() == fit_data && kept2.size() == need + need / 2 && fit.empty());
        std::vector<uint64_t> none;
        bh_get(none);
        CHECK(none.empty());   // (nothing was given back)
    }
    std::printf("PASS: copy_pairs and copy_pages share the helpers; each call returns with its own copies made, "
                "its own parts run by itself when the helpers are busy\n");
    std::fflush(stdout);
    // (the helpers are detached and wait on copy_helpers' condition variable for good: running its destructor at exit would
    // wait for them, as the game never does)
    std::_Exit(0);
}
'''
    with tempfile.TemporaryDirectory(prefix="capture-copy-helpers-") as tmp:
        cpp = Path(tmp) / "fixture.cpp"
        exe = Path(tmp) / ("fixture.exe" if os.name == "nt" else "fixture")
        cpp.write_text(fixture, encoding="utf-8")
        # (_CRT_SECURE_NO_WARNINGS: the MSVC CRT's getenv deprecation, as the game's own Windows build passes)
        subprocess.run([a.cxx, "-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-D_CRT_SECURE_NO_WARNINGS",
                        "-include", str(ROOT / "gpu" / "vk" / "compat" / "longshot_env.h"), str(cpp), "-o", str(exe)], check=True)   # (env_on: RX_VK_LOW_SPEC)
        subprocess.run([str(exe)], check=True, timeout=120, env={**os.environ, "RX_VK_CAPTURE_THREADS": "2", "RX_VK_LOW_SPEC": ""})


if __name__ == "__main__":
    main()
