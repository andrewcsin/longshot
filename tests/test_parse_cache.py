"""The lowered stages kept by their bytes (gpu/vk/parse_cache.h): what a find answers, what an insert keeps, what goes first.

The header is compiled as it is and asked directly: a find answers only exactly the bytes and the variant an entry was
kept for (the same key with other bytes, a longer or shorter area, another control section or another variant is a miss,
so a key collision never hands over another stage's code); an insert of bytes already kept returns the value kept first;
the budget counts what an entry holds and lets the least recently used go first, a find making an entry the most recent;
an entry over an eighth of the budget is not kept; a value let go lives on while someone else holds it; and threads that
find and insert at once each get a value made from their own bytes. tests/test_live_shader_stage.py runs read_live_code
over it. No game or GPU is needed.

    python -I -B tests/test_parse_cache.py --cxx clang++
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>
#include "parse_cache.h"

using mkwvk::ParseCache;
static int fails;
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #c); fails++; } } while (0)

struct Stage {
    std::vector<uint8_t> control, area;
};
static Stage stage(uint8_t c, size_t n, uint8_t fill) {
    return {std::vector<uint8_t>(16, c), std::vector<uint8_t>(n, fill)};
}
static ParseCache::Value find(ParseCache& pc, uint64_t key, uint32_t variant, const Stage& s) {
    return pc.find(key, variant, s.control.data(), s.control.size(), s.area.data(), s.area.size());
}
static ParseCache::Value insert(ParseCache& pc, uint64_t key, uint32_t variant, const Stage& s, ParseCache::Value v, size_t held) {
    return pc.insert(key, variant, s.control.data(), s.control.size(), s.area, std::move(v), held);
}
static ParseCache::Value value(int n) { return std::make_shared<const int>(n); }
static int of(const ParseCache::Value& v) { return v ? *std::static_pointer_cast<const int>(v) : -1; }
// (an entry's weight: what it holds, its bytes and the entry itself)
static size_t weight(const Stage& s, size_t held) { return held + s.control.size() + s.area.size() + ParseCache::kEntryOverhead; }

int main() {
    {   // exact bytes and variant, and collisions
        ParseCache pc(1 << 20);
        const Stage a = stage(1, 64, 0xaa), b = stage(1, 64, 0xbb), c = stage(2, 64, 0xaa), longer = stage(1, 65, 0xaa);
        Stage last = a;
        last.area.back() = 0;
        CHECK(!find(pc, 7, 0, a));
        CHECK(of(insert(pc, 7, 0, a, value(1), 100)) == 1);
        CHECK(of(find(pc, 7, 0, a)) == 1);
        CHECK(!find(pc, 7, 0, b));        // (the same key, other code: a collision)
        CHECK(!find(pc, 7, 0, c));        // (another control section)
        CHECK(!find(pc, 7, 0, longer));   // (a longer area beginning with the same bytes)
        CHECK(!find(pc, 7, 0, last));     // (one byte at the end)
        CHECK(!find(pc, 7, 1, a));        // (another variant: dev.native_mma)
        CHECK(!find(pc, 8, 0, a));        // (another key: not looked for under it)
        CHECK(of(insert(pc, 7, 0, b, value(2), 100)) == 2);
        CHECK(of(insert(pc, 7, 1, a, value(3), 100)) == 3);
        CHECK(of(find(pc, 7, 0, a)) == 1 && of(find(pc, 7, 0, b)) == 2 && of(find(pc, 7, 1, a)) == 3);
        // (the same bytes inserted again, as by a second thread that parsed them meanwhile: the first value stays)
        CHECK(of(insert(pc, 7, 0, a, value(9), 100)) == 1);
        const auto s = pc.stats();
        CHECK(s.entries == 3 && s.kept == 3 && s.hits == 4 && s.misses == 7 && s.evicted == 0);
        CHECK(s.bytes == weight(a, 100) + weight(b, 100) + weight(a, 100));
        const Stage empty{{}, {}};   // (no bytes at all: kept and found like any other)
        CHECK(of(insert(pc, 0, 0, empty, value(4), 0)) == 4 && of(find(pc, 0, 0, empty)) == 4);
    }
    {   // the budget: least recently used first out, a find makes an entry the most recent
        Stage s[9];
        for (int i = 0; i < 9; i++) s[i] = stage(1, 100, uint8_t(i + 1));
        const size_t w = weight(s[0], 1000);
        ParseCache pc(8 * w);   // (eight entries; an eighth of it is one)
        for (int i = 0; i < 8; i++) insert(pc, 1, 0, s[i], value(i), 1000);
        CHECK(pc.stats().entries == 8 && pc.stats().bytes == 8 * w && pc.stats().evicted == 0);
        CHECK(of(find(pc, 1, 0, s[0])) == 0);   // (0 the most recent: 1 the least)
        ParseCache::Value held = find(pc, 1, 0, s[1]);
        CHECK(of(held) == 1);                   // (now 2 the least)
        insert(pc, 1, 0, s[8], value(8), 1000);
        CHECK(pc.stats().entries == 8 && pc.stats().evicted == 1 && pc.stats().bytes == 8 * w);
        CHECK(!find(pc, 1, 0, s[2]));
        for (int i = 0; i < 9; i++)
            if (i != 2) CHECK(of(find(pc, 1, 0, s[i])) == i);
        // (a larger entry lets as many go as it needs)
        const size_t big_area = 2 * w - 1000 - 16 - ParseCache::kEntryOverhead;
        CHECK(weight(stage(1, big_area, 0), 1000) == 2 * w);
        ParseCache pc2(16 * w);   // (an eighth: 2 w)
        for (int i = 0; i < 5; i++) insert(pc2, 2, 0, s[i], value(i), 1000);            // (5 w)
        find(pc2, 2, 0, s[0]);                                                           // (1, 2, 3, 4, 0 from the least recent)
        for (int i = 0; i < 5; i++) insert(pc2, 3, 0, stage(2, big_area, uint8_t(i)), value(10 + i), 1000);   // (15 w)
        CHECK(pc2.stats().entries == 10 && pc2.stats().evicted == 0 && pc2.stats().bytes == 15 * w);
        insert(pc2, 3, 0, stage(2, big_area, 5), value(15), 1000);                     // (17 w: 1 goes)
        CHECK(pc2.stats().evicted == 1 && pc2.stats().bytes == 16 * w && !find(pc2, 2, 0, s[1]));
        insert(pc2, 3, 0, stage(2, big_area, 6), value(16), 1000);                     // (18 w: 2 and 3 go)
        CHECK(pc2.stats().evicted == 3 && pc2.stats().bytes == 16 * w && pc2.stats().entries == 9);
        CHECK(!find(pc2, 2, 0, s[2]) && !find(pc2, 2, 0, s[3]) && of(find(pc2, 2, 0, s[4])) == 4 && of(find(pc2, 2, 0, s[0])) == 0);
        CHECK(of(find(pc2, 3, 0, stage(2, big_area, 0))) == 10 && of(find(pc2, 3, 0, stage(2, big_area, 6))) == 16);
        // (the value let go lives on in whoever holds it)
        ParseCache pc3(8 * w);
        ParseCache::Value mine = value(5);
        insert(pc3, 4, 0, s[0], mine, 1000);
        for (int i = 1; i < 9; i++) insert(pc3, 4, 0, s[i], value(i), 1000);
        CHECK(!find(pc3, 4, 0, s[0]) && of(mine) == 5 && mine.use_count() == 1);
    }
    {   // an entry over an eighth of the budget is not kept, and its value is returned as it was
        ParseCache pc(8000);
        const Stage small = stage(1, 10, 1), large = stage(1, 1000, 2);
        CHECK(of(insert(pc, 5, 0, large, value(6), 0)) == 6);
        CHECK(!find(pc, 5, 0, large) && pc.stats().too_large == 1 && pc.stats().entries == 0 && pc.stats().bytes == 0);
        CHECK(of(insert(pc, 5, 0, small, value(7), 0)) == 7 && of(find(pc, 5, 0, small)) == 7);
    }
    {   // threads: each value it gets is the one made from its own bytes, and the counts add up
        ParseCache pc(64 << 10);   // (small: entries go while the threads run)
        constexpr int kThreads = 8, kRounds = 4000, kStages = 96;
        std::vector<std::thread> ts;
        std::vector<int> bad(kThreads);
        for (int t = 0; t < kThreads; t++)
            ts.emplace_back([&, t] {
                for (int r = 0; r < kRounds; r++) {
                    const int n = (r * 7 + t * 13) % kStages;
                    const Stage s = stage(uint8_t(n % 3), 64 + n * 8, uint8_t(n));
                    const uint64_t key = n % 5;   // (most share a key with others)
                    ParseCache::Value v = find(pc, key, n & 1, s);
                    if (!v) v = insert(pc, key, n & 1, s, value(n), 256);
                    bad[t] += of(v) != n;
                }
            });
        for (auto& t : ts) t.join();
        int wrong = 0;
        for (int b : bad) wrong += b;
        CHECK(wrong == 0);
        const auto s = pc.stats();
        CHECK(s.hits + s.misses == int64_t(kThreads) * kRounds && s.bytes <= s.budget && s.kept - s.evicted == int64_t(s.entries));
    }
    if (fails) return 1;
    std::printf("PASS: the stages kept by their bytes\n");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="c++")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        cpp, exe = Path(tmp) / "parse_cache.cpp", Path(tmp) / ("parse_cache" + (".exe" if os.name == "nt" else ""))
        cpp.write_text(PROGRAM, encoding="utf-8")
        subprocess.run([args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-pthread", "-I", str(ROOT / "gpu" / "vk"),
                        str(cpp), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout + r.stderr, end="")
        if r.returncode:
            raise SystemExit("FAIL: the stages kept by their bytes")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
