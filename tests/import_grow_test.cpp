// SPDX-License-Identifier: GPL-3.0-or-later
// gpu/vk/import_grow.h alone (tests/test_import_grow.py)
#include "import_grow.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <utility>
#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "CHECK failed line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

using import_grow::Import;
using import_grow::Take;
using import_grow::Why;

static constexpr uint64_t MB = 1ull << 20, C = 4 * MB, A = 0x1000000000ull;
static std::map<uint64_t, Import> imported;   // (by start, disjoint, as vk_memory.cpp's table)
static std::vector<std::pair<uint64_t, uint64_t>> holds;   // (ranges the driver refused not long ago: ImportHolds)
static int asked;
static std::vector<Import> overlapping(uint64_t lo, uint64_t hi) {
    asked++;
    std::vector<Import> out;
    for (const auto& [at, o] : imported)
        if (o.lo < hi && o.hi > lo) out.push_back(o);
    return out;
}
static bool held(uint64_t lo, uint64_t hi) {
    for (const auto& [a, b] : holds)
        if (a == lo && b == hi) return true;
    return false;
}
static void add(uint64_t lo, uint64_t hi, bool gpu_only = false, bool gpu_written = false, bool mirrored = false,
                bool writing = false, uint64_t heat = 0) {
    imported[lo] = {lo, hi, gpu_only, gpu_written, mirrored, writing, false, heat};
}
// (mirror_fits: room for a mirror of so many bytes, or for a hot one; what it was asked)
static uint64_t room = UINT64_MAX, hot_from = 0, fits_lo, fits_hi, fits_heat;
static int fits_asked;
static bool fits(uint64_t lo, uint64_t hi, uint64_t heat) {
    fits_asked++, fits_lo = lo, fits_hi = hi, fits_heat = heat;
    return hi - lo <= room || (hot_from && heat >= hot_from);
}
static import_grow::Range grow(uint64_t lo, uint64_t hi, bool on = true, uint64_t most = import_grow::kMost) {
    return import_grow::grow(lo, hi, on, most, overlapping, held, fits);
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
    // and the copy served meanwhile reads guest memory)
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
    // (with a mirror: grown over it, as over one with none. The drain decides when it is taken in: takes_in, below)
    imported.clear(), add(A, A + C, false, false, true);
    r = grow(A, A + 2 * C);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + 2 * C && r.over);
    imported.clear(), add(A, A + C), add(A + C, A + 3 * C, false, false, true);
    r = grow(A + C / 2, A + C + C / 2);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + 3 * C);
    // (written in place by a submission not done yet: the copy served meanwhile would read guest memory before that write)
    imported.clear(), add(A, A + C, false, false, false, true);
    CHECK(grow(A, A + 2 * C).why == Why::kWriting);
    imported.clear(), add(A, A + 2 * C), add(A + 2 * C, A + 3 * C, false, false, false, true);
    CHECK(grow(A + C, A + 2 * C + C / 2).why == Why::kWriting);   // (the binding reaches both)
    // (reached only once grown: the merge escape leaves a smaller import inside a larger one, pool_lookup's "left
    // overlapping"; the range grows over the larger, then overlaps the smaller. Each pass asks each refusal)
    for (int k = 0; k < 2; k++) {
        imported.clear(), add(A, A + 4 * C), add(A + C, A + 2 * C, false, false, k == 0, k == 1);
        asked = 0;
        r = grow(A + 3 * C + C / 2, A + 4 * C + C / 2);
        CHECK(r.why == (k == 0 ? Why::kGrown : Why::kWriting) && asked == 2);   // (a mirror: grown, k == 0)
    }
    // (over a mirror whose new one would not fit: not sent, left to the synchronous path. Sent, the drain would drop it and the
    // next binding there send it again (the cold review of the L1 fix on #3412). Asked for the range grown, with the heat of
    // every import it holds; not asked where none has a mirror)
    imported.clear(), add(A, A + C, false, false, true, false, 5), add(A + C, A + 2 * C, false, false, false, false, 7);
    room = C, fits_asked = 0;
    r = grow(A + C / 2, A + C + C / 2);
    CHECK(r.why == Why::kNoRoom && r.over && fits_asked == 1 && fits_lo == A && fits_hi == A + 2 * C && fits_heat == 12);
    hot_from = 12;   // (hot enough for the last of the budget: sent)
    CHECK(grow(A + C / 2, A + C + C / 2).why == Why::kGrown);
    hot_from = 0, room = 2 * C;
    CHECK(grow(A + C / 2, A + C + C / 2).why == Why::kGrown);
    imported.clear(), add(A, A + C), room = 0, fits_asked = 0;
    CHECK(grow(A, A + 2 * C).why == Why::kGrown && fits_asked == 0);   // (no mirror there: no mirror to make)
    imported.clear(), room = 0;
    CHECK(grow(A, A + C).why == Why::kGrown && fits_asked == 0);   // (no import there: as before growth)
    // (held as well: kHeld, the copy served and nothing sent. Left to the synchronous path, the same range is held there and
    // the binding would get nothing; the drain never sees a held range, so there is no drop to loop on)
    holds = {{A, A + 2 * C}};
    imported.clear(), add(A, A + C, false, false, true), fits_asked = 0;
    CHECK(grow(A, A + 2 * C).why == Why::kHeld && fits_asked == 0);
    holds.clear(), room = UINT64_MAX;
    // the switch off
    imported.clear(), add(A, A + C);
    CHECK(grow(A, A + 2 * C, false).why == Why::kOff);
    CHECK(grow(A + 4 * C, A + 5 * C, false).why == Why::kGrown);   // (the switch only matters next to an import)

    // past most (64 MB): refused once grown past it, and the binding's own chunks as before
    imported.clear(), add(A, A + import_grow::kMost - C);
    CHECK(grow(A + import_grow::kMost - 2 * C, A + import_grow::kMost + C).why == Why::kTooLarge);
    r = grow(A + import_grow::kMost - 2 * C, A + import_grow::kMost);
    CHECK(r.why == Why::kGrown && r.lo == A && r.hi == A + import_grow::kMost);   // (64 MB exactly)
    CHECK(grow(A + import_grow::kMost - 2 * C, A + import_grow::kMost, true, 32 * MB).why == Why::kTooLarge);   // (a lesser most)
    imported.clear();   // (a binding whose chunks alone are larger, next to no import: sent as before growth)
    CHECK(grow(A, A + 2 * import_grow::kMost).why == Why::kGrown);
    CHECK(grow(A, A + 2 * C, true, 0).why == Why::kGrown);   // (most 0: nothing to grow, sent as it is)
    imported.clear(), add(A, A + C);
    CHECK(grow(A, A + 2 * C, true, 0).why == Why::kTooLarge);   // (and over an import, refused)

    // grown to a range the driver refused not long ago: held (the caller serves the copy and sends nothing). The binding's
    // own chunks next to no import are sent as before growth, held or not (import_pool returns at once for those, as it did)
    imported.clear(), add(A, A + C), holds = {{A, A + 2 * C}};
    CHECK(grow(A + C / 2, A + 2 * C).why == Why::kHeld);
    holds = {{A + C, A + 2 * C}};
    CHECK(grow(A + C / 2, A + 2 * C).why == Why::kGrown);   // (another range held: grown)
    imported.clear(), add(A + C, A + 2 * C), holds = {{A, A + 2 * C}};
    r = grow(A, A + 2 * C);   // (holding an import whole, its ends where they were: held too)
    CHECK(r.why == Why::kHeld && r.over);
    imported.clear(), holds = {{A, A + C}};
    CHECK(grow(A, A + C).why == Why::kGrown);
    holds.clear();

    // drained: the imports it holds whole are taken in; one reaching past it, or one the GPU wrote past its copy since the range
    // was sent (the synchronous path takes it in, at a binding, and its mirror with it), drops it. One with a mirror made: taken
    // in where the drain can make the new pool's mirror at once (may_mirror: at a binding), else kept for a later drain
    // (on and may_mirror as a binding's drain in a recording has them, where a case does not say)
    const auto takes_in = [](uint64_t lo, uint64_t hi, const std::vector<Import>& o, bool on = true, bool may_mirror = true,
                             bool fits = true) {
        return import_grow::takes_in(lo, hi, o, on, may_mirror, fits);
    };
    CHECK(takes_in(A, A + 2 * C, {}) == Take::kIn);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false}}) == Take::kIn);
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, false}}) == Take::kIn);
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, true, false}}) == Take::kDrop);   // (GPU-only since)
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, true}}) == Take::kDrop);   // (written since)
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, true, false}}) == Take::kDrop);   // (the import at its own start too)
    CHECK(takes_in(A, A + 2 * C, {{A + C, A + 3 * C, false, false}}) == Take::kDrop);   // (grown further by a synchronous import meanwhile)
    CHECK(takes_in(A + C, A + 2 * C, {{A, A + 2 * C, false, false}}) == Take::kDrop);   // (a chunk imported ahead that an import since covers in part)
    // (a mirror made since: in where the drain makes the new one; later where it cannot, the imports left as they are)
    const std::vector<Import> mirrored{{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, false, true}};
    CHECK(takes_in(A, A + 4 * C, mirrored) == Take::kIn);
    CHECK(takes_in(A, A + 4 * C, mirrored, true, true) == Take::kIn);
    CHECK(takes_in(A, A + 4 * C, mirrored, true, false) == Take::kLater);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, true}}, true, false) == Take::kLater);   // (at its own start too)
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}}, true, false) == Take::kIn);   // (none mirrored: in, anywhere)
    // (BeanBot's L1 on #3412: over a mirror, taken in only where the new mirror is made. Its mirror would not fit: dropped, the
    // old mirrors and the page table's entries for them left as they are, not retired for a pool with none)
    CHECK(takes_in(A, A + 4 * C, mirrored, true, true, false) == Take::kDrop);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, true}}, true, true, false) == Take::kDrop);   // (at its own start too)
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}}, true, true, false) == Take::kIn);   // (none mirrored: no mirror to make)
    CHECK(takes_in(A, A + 4 * C, mirrored, true, false, false) == Take::kLater);   // (not at a binding: later, as before)
    // (and BeanBot's L2: one written in place in this part, by a store or a storage texel buffer, keeps the new mirror from being
    // made in this part (mirror_make's guard): later, whichever of them was written)
    const std::vector<Import> written_now{{A, A + C, false, false, false, false, true}, {A + 2 * C, A + 4 * C, false, false, true}};
    CHECK(takes_in(A, A + 4 * C, written_now) == Take::kLater);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, true, true, true}}) == Take::kLater);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, false, false, true}}) == Take::kIn);   // (no mirror there: in)
    // (one it would drop all the same, with a mirrored one beside it: dropped, not kept)
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false, true}, {A + 2 * C, A + 4 * C, false, true}}, true, false) == Take::kDrop);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, true}, {A + C, A + 3 * C, false, false}}, true, false) == Take::kDrop);
    // (in place now is no reason to drop it: guest memory is the import's, and the write lands in both)
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, false, true}}) == Take::kIn);
    // the switch off: only the import at its own start, as before growth
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false}}, false) == Take::kIn);
    CHECK(takes_in(A, A + 2 * C, {{A + C, A + 2 * C, false, false}}, false) == Take::kDrop);
    CHECK(takes_in(A, A + 4 * C, {{A, A + C, false, false}, {A + 2 * C, A + 4 * C, false, false}}, false) == Take::kDrop);
    CHECK(takes_in(A, A + 2 * C, {}, false) == Take::kIn);
    CHECK(takes_in(A, A + 2 * C, {{A, A + C, false, false, true}}, false, false) == Take::kLater);   // (a mirror at its start)

    // a lookup waits for an import under way that will hold its range: its own, a chunk of it imported ahead, or one grown
    // while it is being made (one queued behind others: the lookup imports its own range)
    using import_grow::waited_for;
    const uint64_t lo = A + C + 16, hi = A + C + 64;   // (a binding in the second chunk)
    CHECK(waited_for(lo, lo + C, lo, hi, A + C, A + 2 * C, false, false));            // (the range's own, by pool)
    CHECK(waited_for(A + C, A + 2 * C, lo, hi, A + C, A + 2 * C, true, false));       // (its chunk, queued or not)
    CHECK(waited_for(A, A + 2 * C, lo, hi, A + C, A + 2 * C, true, true));            // (grown from the chunk below over it, started)
    CHECK(!waited_for(A, A + 2 * C, lo, hi, A + C, A + 2 * C, true, false));          // (the same, still queued)
    CHECK(!waited_for(A, A + C, lo, hi, A + C, A + 2 * C, true, true));               // (the chunk below alone: not for it)
    CHECK(!waited_for(A, A + C + 32, lo, hi, A + C, A + 2 * C, true, true));          // (one that reaches into it but not past it)
    // (by pool: the lookup finds its import by its own start after the wait, so only that one is waited for)
    CHECK(waited_for(lo, hi, lo, hi, lo, hi, false, false));
    CHECK(!waited_for(A, A + 2 * C, lo, hi, lo, hi, false, true));
    std::printf("import_grow: ok\n");
    return 0;
}
