// SPDX-License-Identifier: GPL-3.0-or-later
// The RAM hold of either OS (gpu/vk/ram_pressure.h), driven by samples: tests/test_ram_pressure.py builds and runs it.
// Linux's own numbers are linux_pressure_test.cpp's, through the same hold (PressureHold).
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "gpu/vk/linux_pressure.h"
#include "gpu/vk/ram_pressure.h"

#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x);               \
            std::exit(1);                                                     \
        }                                                                     \
    } while (0)

namespace {
using namespace ram_pressure;
constexpr uint64_t kMB = 1ull << 20, kGB = 1ull << 30;

// A Windows look: RAM available, commit left, the notification
constexpr Sample win(uint64_t avail_mb, uint64_t commit_mb, bool low = false) {
    return {avail_mb * kMB, commit_mb * kMB, 15676 * kMB, true, low};
}

// (constexpr: the hold is a pure function of its samples)
static_assert(shortfall(win(1200, 20000)) == 336 * kMB);
static_assert(enter_samples(true) == 2 && enter_samples(false) == 1);

void windows_enter_two() {   // (two short looks in a row enter; the first is counted only)
    Hold h;
    CHECK(h.step(2000 * kMB, win(1200, 20000), kDefaultAvailReserve, kDefaultCommitReserve, enter_samples(true)) == UINT64_MAX);
    CHECK(!h.active && h.short_in_a_row == 1);
    CHECK(h.step(2000 * kMB, win(1200, 20000), kDefaultAvailReserve, kDefaultCommitReserve, enter_samples(true)) == 1664 * kMB);
    CHECK(h.active && h.baseline_total == 2000 * kMB && h.last_over == 336 * kMB);
    // (Linux's count, 1: the first short look enters, as PressureHold always did)
    Hold l;
    CHECK(l.step(2000 * kMB, win(1200, 20000), kDefaultAvailReserve, kDefaultCommitReserve, enter_samples(false)) == 1664 * kMB);
    CHECK(l.active);
}

void windows_one_dip() {   // (a look short between two that are not never enters)
    Hold h;
    for (const uint64_t avail : {1200, 1800, 1200, 1800, 1200}) {
        h.step(2000 * kMB, win(avail, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
        CHECK(!h.active);
    }
    CHECK(h.short_in_a_row == 1);
}

void step_up() {   // (held 1536 at a 1024 MB shortfall from 2560, then 256 MB a look once both reserves clear by 256)
    Hold h;
    h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    CHECK(h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1536 * kMB && h.active);
    // (1791 MB available: past the reserve, not past it by 256: held where it is)
    CHECK(h.step(2560 * kMB, win(1791, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1536 * kMB && h.active);
    for (const uint64_t want : {1792, 2048, 2304})
        CHECK(h.step(2560 * kMB, win(1792, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == want * kMB && h.active);
    CHECK(h.step(2560 * kMB, win(1792, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == UINT64_MAX && !h.active);
    CHECK(h.short_in_a_row == 0 && h.baseline_total == 0);
    // (calm again: a new episode needs two short looks again)
    CHECK(h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == UINT64_MAX && !h.active);
}

void short_while_stepping() {   // (a short look while stepping up holds again: no new entry, the baseline kept)
    Hold h;
    h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    CHECK(h.step(2560 * kMB, win(1792, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1792 * kMB);
    CHECK(h.step(1000 * kMB, win(1400, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1792 * kMB && h.active);
    CHECK(h.baseline_total == 2560 * kMB);
    // (deeper than the episode's deepest: lower, from the baseline at entry, not the total now)
    CHECK(h.step(1000 * kMB, win(300, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1324 * kMB && h.active);
    CHECK(h.step(1000 * kMB, win(10, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2) == 1034 * kMB);   // (deeper again)
    Hold f;   // (a shortfall past the textures' total: the floor)
    f.step(600 * kMB, win(100, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 1);
    CHECK(f.held_budget == kBudgetFloor);
}

void big_pc() {   // (64 GB with 30 GB available and 60 GB of commit: never short)
    const Sample s{30 * kGB, 60 * kGB, 64 * kGB, true, false};
    CHECK(shortfall(s) == 0);
    Hold h;
    for (int i = 0; i < 10; i++) CHECK(h.step(4096 * kMB, s, kDefaultAvailReserve, kDefaultCommitReserve, 2) == UINT64_MAX);
}

void low_note() {   // (Windows says memory is low: at least kClearMargin short while the RAM reserve is on)
    CHECK(shortfall(win(2048, 20000, true)) == kClearMargin);
    CHECK(shortfall(win(1000, 20000, true)) == 536 * kMB);   // (already deeper: as it is)
    CHECK(shortfall(win(2048, 20000, true), 0, kDefaultCommitReserve) == 0);   // (the RAM's part off: not the notice either)
    CHECK(shortfall(win(2048, 20000, true), 100 * kMB, 0) == 100 * kMB);   // (a reserve under the margin: the whole of it)
    // (and it keeps the hold from stepping up while it is set)
    Hold h;
    h.step(2560 * kMB, win(512, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 1);
    CHECK(h.step(2560 * kMB, win(4096, 20000, true), kDefaultAvailReserve, kDefaultCommitReserve, 1) == 1536 * kMB);
    CHECK(h.step(2560 * kMB, win(4096, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 1) == 1792 * kMB);
}

void commit_below_ram() {   // (Windows: a small fixed page file can leave less commit than RAM available)
    CHECK(shortfall(win(8192, 1024)) == 1536 * kMB);
    CHECK(shortfall(win(8192, 1024), kDefaultAvailReserve, 0) == 0);   // (the commit reserve off)
    Sample no_commit = win(8192, 1024);
    no_commit.has_commit = false;   // (not read: the RAM alone)
    CHECK(shortfall(no_commit) == 0);
}

void linux_sample() {   // (a Linux look: MemAvailable + SwapFree is the commit, as linux_pressure counted it)
    const Sample s = from_meminfo(400 * kMB, 200 * kMB, 16 * kGB, true);
    CHECK(s.commit_free == 600 * kMB && s.has_commit && !s.low_note);
    CHECK(shortfall(s) == linux_pressure::shortfall(400 * kMB, 200 * kMB));
    CHECK(shortfall(from_meminfo(400 * kMB, 200 * kMB, 16 * kGB, false)) == 1136 * kMB);   // (no swap: the RAM's part)
    CHECK(from_meminfo(UINT64_MAX - 5, 10, 0, true).commit_free == UINT64_MAX);   // (no wrap)
    linux_pressure::PressureHold p;   // (Linux's view of the same hold: the first short look enters)
    CHECK(p.step(2600 * kMB, 850 * kMB, 6000 * kMB) == 1914 * kMB && p.active && p.short_in_a_row == 1);
}

void due_by_presents_or_time() {
    CHECK(due(false, 1, 0, 100, 0));       // (no look yet)
    CHECK(!due(true, 29, 0, 100, 0));      // (29 presents in 100 ms)
    CHECK(due(true, 30, 0, 100, 0));       // (30 presents)
    CHECK(due(true, 5, 0, 600, 50));       // (5 presents in 550 ms: an arrival's frame rate)
    CHECK(!due(true, 5, 0, 549, 50));      // (499 ms)
}
}  // namespace

// A look that could not be read: an entry under way starts again, and a hold ends after kFailedMax of them in a row
// (BeanBot, #3456 L4)
void failed_looks() {
    Hold h;
    h.step(4 * kGB, win(1000, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    CHECK(!h.active && h.short_in_a_row == 1);
    CHECK(!h.failed() && h.short_in_a_row == 0);   // (between two short looks: not two in a row)
    h.step(4 * kGB, win(1000, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    CHECK(!h.active);
    h.step(4 * kGB, win(1000, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);
    CHECK(h.active);
    for (int i = 1; i < kFailedMax; i++) CHECK(!h.failed() && h.active);
    h.step(4 * kGB, win(1000, 20000), kDefaultAvailReserve, kDefaultCommitReserve, 2);   // (one read: the count starts again)
    for (int i = 1; i < kFailedMax; i++) CHECK(!h.failed() && h.active);
    CHECK(h.failed() && !h.active && h.held_budget == UINT64_MAX && h.failed_in_a_row == 0);
    Hold calm;
    for (int i = 0; i < 2 * kFailedMax; i++) CHECK(!calm.failed() && !calm.active);
}

// RX_VK_TEST_RAM_AVAIL_MB: whole MB, else no cap ("off" was 0 MB, and a large number wrapped: BeanBot, #3456 L5)
static_assert(test_cap_bytes(nullptr) == UINT64_MAX && test_cap_bytes("") == UINT64_MAX);
static_assert(test_cap_bytes("off") == UINT64_MAX && test_cap_bytes("-1") == UINT64_MAX && test_cap_bytes("1.5") == UINT64_MAX);
static_assert(test_cap_bytes("1000 ") == UINT64_MAX && test_cap_bytes("+5") == UINT64_MAX);
static_assert(test_cap_bytes("0") == 0 && test_cap_bytes("1000") == 1000 * kMB);
static_assert(test_cap_bytes("17592186044415") == (UINT64_MAX >> 20) << 20);   // (the most MB bytes can hold)
static_assert(test_cap_bytes("17592186044416") == UINT64_MAX && test_cap_bytes("99999999999999999999999") == UINT64_MAX);

int main() {
    failed_looks();
    windows_enter_two();
    windows_one_dip();
    step_up();
    short_while_stepping();
    big_pc();
    low_note();
    commit_below_ram();
    linux_sample();
    due_by_presents_or_time();
    std::puts("PASS: the RAM hold enters after two short looks on Windows (one on Linux), steps back 256 MB a look, holds to the "
              "floor, never for a big PC, takes Windows' notice and a commit under the RAM available, and looks every 30 presents "
              "or half a second");
    return 0;
}
