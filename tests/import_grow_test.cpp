// SPDX-License-Identifier: GPL-3.0-or-later
// gpu/vk/import_grow.h alone (tests/test_import_grow.py)
#include "import_grow.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "CHECK failed line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

using import_grow::Import;
using import_grow::Why;

static constexpr uint64_t MB = 1ull << 20, C = 4 * MB, A = 0x1000000000ull;
static std::map<uint64_t, Import> imported;   // (by start, disjoint, as vk_memory.cpp's table)
static int asked;
static std::vector<Import> overlapping(uint64_t lo, uint64_t hi) {
    asked++;
    std::vector<Import> out;
    for (const auto& [at, o] : imported)
        if (o.lo < hi && o.hi > lo) out.push_back(o);
    return out;
}
static void add(uint64_t lo, uint64_t hi, bool gpu_only = false, bool gpu_written = false) {
    imported[lo] = {lo, hi, gpu_only, gpu_written};
}
static import_grow::Range grow(uint64_t lo, uint64_t hi, bool on = true) {
    return import_grow::grow(lo, hi, on, overlapping);
}

int main() {
    // no import there: the binding's chunks as they are (a fresh chunk's import, as B1 sent it)
    imported.clear();
    auto r = grow(A, A + C);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + C);
    // a binding across an import's end into the next chunk: the range grown down over it (the synchronous path's merge)
    add(A, A + C);
    r = grow(A, A + 2 * C);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + 2 * C);
    // its chunks starting below an import that reaches past them: grown up over it
    imported.clear(), add(A + C, A + 3 * C);
    r = grow(A, A + 2 * C);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + 3 * C);
    // grown over one, it reaches the next: grown again, until none reaches past it (asked again after each growth)
    imported.clear(), add(A, A + 2 * C), add(A + 2 * C, A + 4 * C), add(A + 5 * C, A + 6 * C);
    asked = 0;
    r = grow(A + C, A + 3 * C);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + 4 * C && asked >= 2);
    // an import next to the range, not overlapping it, is not taken: the imports stay apart where they only meet
    imported.clear(), add(A, A + C);
    r = grow(A + C, A + 2 * C);
    CHECK(r.why == Why::kGrown && r.lo == A + C && r.hi == A + 2 * C);
    // refused, the synchronous path's: over an import the GPU wrote past what is copied back (its bytes in its mirror alone,
    // and the copy served meanwhile reads guest memory); the switch off; past 1 GB
    imported.clear(), add(A, A + C, true);
    CHECK(grow(A, A + 2 * C).why == Why::kGpuOnly);
    imported.clear(), add(A, A + C), add(A + C, A + 2 * C, true);
    CHECK(grow(A + C / 2, A + C + C / 2).why == Why::kGpuOnly);   // (the second one, reached by the binding itself)
    // (written through its mirror: a write-back left out keeps those bytes there alone too)
    imported.clear(), add(A, A + C, false, true);
    CHECK(grow(A, A + 2 * C).why == Why::kGpuWritten);
    imported.clear(), add(A, A + C), add(A + C, A + 2 * C, false, true);
    CHECK(grow(A + C / 2, A + C + C / 2).why == Why::kGpuWritten);
    CHECK(grow(A + 3 * C, A + 4 * C).why == Why::kGrown);   // (one apart from it: as it is)
    imported.clear(), add(A, A + C);
    CHECK(grow(A, A + 2 * C, false).why == Why::kOff);
    CHECK(grow(A + 4 * C, A + 5 * C, false).why == Why::kGrown);   // (the switch only matters next to an import)
    imported.clear(), add(A, A + import_grow::kMost);
    CHECK(grow(A + import_grow::kMost - C, A + import_grow::kMost + C).why == Why::kTooLarge);
    CHECK(grow(A + import_grow::kMost - C, A + import_grow::kMost).why == Why::kGrown);   // (1 GB exactly: as the merge takes)

    // drained: the imports it holds whole are taken in; one reaching past it, or one the GPU wrote past its copy since the range
    // was sent (its bytes in its mirror alone: the synchronous path takes it in, at a binding), drops it
    using import_grow::takes_in;
    CHECK(takes_in(A, A + 2 * C, {}));
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false}}));
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, false}}));
    CHECK(!takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, true, false}}));   // (GPU-only since)
    CHECK(!takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, true}}));   // (written since)
    CHECK(!takes_in(A, A + 2 * C, {{A, A + C, true, false}}));   // (the import at its own start too)
    CHECK(!takes_in(A, A + 2 * C, {{A + C, A + 3 * C, false, false}}));   // (grown further by a synchronous import meanwhile)
    CHECK(!takes_in(A + C, A + 2 * C, {{A, A + 2 * C, false, false}}));   // (a chunk imported ahead that an import since covers in part)

    // a lookup waits for an import under way that will hold its range: its own, a chunk of it imported ahead, or one grown
    using import_grow::waited_for;
    const uint64_t lo = A + C + 16, hi = A + C + 64;   // (a binding in the second chunk)
    CHECK(waited_for(lo, lo + C, lo, hi, A + C, A + 2 * C, false));            // (the range's own, by pool)
    CHECK(waited_for(A + C, A + 2 * C, lo, hi, A + C, A + 2 * C, true));       // (its chunk)
    CHECK(waited_for(A, A + 2 * C, lo, hi, A + C, A + 2 * C, true));           // (grown from the chunk below over it)
    CHECK(!waited_for(A, A + C, lo, hi, A + C, A + 2 * C, true));              // (the chunk below alone: not for it)
    CHECK(!waited_for(A, A + C + 32, lo, hi, A + C, A + 2 * C, true));         // (one that reaches into it but not past it)
    // (by pool: the lookup finds its import by its own start after the wait, so only that one is waited for)
    CHECK(waited_for(lo, hi, lo, hi, lo, hi, false));
    CHECK(!waited_for(A, A + 2 * C, lo, hi, lo, hi, false));
    std::printf("import_grow: ok\n");
    return 0;
}
