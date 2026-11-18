// SPDX-License-Identifier: GPL-3.0-or-later
// The shader-module release's rule (gpu/vk/module_drop.h) and the commit shortfall that feeds it on Windows
// (gpu/vk/commit_room.h short_by): tests/test_module_drop.py compiles and runs this. No GPU, no game, no OS reader: the
// numbers a platform's reader would hand it are made up here.
#include "../gpu/vk/commit_room.h"
#include "../gpu/vk/module_drop.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); std::exit(1); } } while (0)

namespace {

constexpr uint64_t MB = 1ull << 20, GB = 1ull << 30;
using module_drop::Decision;
using module_drop::Inputs;
using module_drop::Why;

Inputs inputs(uint64_t ram, uint64_t shortfall, const char* keep = nullptr, const char* drop = nullptr, bool preparing = false,
              bool workers_left = false) {
    Inputs in;
    in.ram_bytes = ram, in.shortfall_bytes = shortfall, in.keep_env = keep, in.drop_env = drop;
    in.preparing = preparing, in.workers_left = workers_left;
    return in;
}
Decision decide(uint64_t ram, uint64_t shortfall, const char* keep = nullptr, const char* drop = nullptr, bool preparing = false,
                bool workers_left = false) {
    return module_drop::decide(inputs(ram, shortfall, keep, drop, preparing, workers_left));
}
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
std::string say(const Inputs& in, const char* short_of = "commit headroom") {
    char out[256];
    module_drop::say(out, sizeof out, in, module_drop::decide(in), short_of);
    return out;
}

void test_ram() {
    // (the rule, on every OS: 20 GB of RAM or less lets the modules go, more keeps them; no switch, no shortfall)
    CHECK(module_drop::kMaxRam == 20 * GB);
    CHECK(module_drop::small_ram(1) && module_drop::small_ram(20 * GB));
    CHECK(!module_drop::small_ram(0));                    // (RAM not known: not small by it)
    CHECK(!module_drop::small_ram(20 * GB + 1));
    for (const uint64_t ram : {8 * GB, 12 * GB, 15120 * MB /* the Deck */, 16106 * MB /* a 16 GB Windows PC */, 20480 * MB}) {
        const Decision d = decide(ram, 0);
        CHECK(d.drop && d.why == Why::kSmallRam);
    }
    for (const uint64_t ram : {20 * GB + 1, 24 * GB, 32 * GB, 64 * GB, 65117 * MB /* a 64 GB Windows laptop */, 128 * GB}) {
        const Decision d = decide(ram, 0);
        CHECK(!d.drop && d.why == Why::kRoomy);
    }
    {   // (RAM not known and nothing short: kept, as a PC whose reader failed always was)
        const Decision d = decide(0, 0);
        CHECK(!d.drop && d.why == Why::kRoomy);
    }
}

void test_shortfall() {
    // (a PC with plenty of RAM that is already short of memory at the start: dropped, on Linux by MemAvailable and swap, on
    // Windows by the commit headroom under the commit rule's reserve)
    {
        const Decision d = decide(64 * GB, 1);
        CHECK(d.drop && d.why == Why::kShortfall);
    }
    {
        const Decision d = decide(32 * GB, 128 * MB);     // (32 GB, short by 128 MB at the start: what Linux's fixture had)
        CHECK(d.drop && d.why == Why::kShortfall);
    }
    // (both: RAM is the reason said)
    {
        const Decision d = decide(16 * GB, 512 * MB);
        CHECK(d.drop && d.why == Why::kSmallRam);
    }
    // (Windows' number: how far the commit headroom is under the reserve, commit_room.h short_by)
    const uint64_t reserve = 2560 * MB;
    CHECK(commit_room::short_by(3000 * MB, reserve) == 0);
    CHECK(commit_room::short_by(2560 * MB, reserve) == 0);            // (exactly at the reserve: not short)
    CHECK(commit_room::short_by(2560 * MB - 1, reserve) == 1);
    CHECK(commit_room::short_by(279 * MB, reserve) == 2281 * MB);    // (issue 805's 16 GB PC at the title: 279 MB of commit left)
    CHECK(commit_room::short_by(0, reserve) == reserve);
    CHECK(commit_room::short_by(0, 0) == 0);                          // (RX_VK_COMMIT_RESERVE_MB=0: the rule is off, so is this)
    CHECK(commit_room::short_by(100 * GB, 0) == 0);
    CHECK(commit_room::short_by(UINT64_MAX, reserve) == 0);
    {   // (a 64 GB laptop with room: kept; the same PC with 279 MB of commit left: dropped, whatever its RAM)
        CHECK(!decide(65117 * MB, commit_room::short_by(40 * GB, reserve)).drop);
        const Decision d = decide(65117 * MB, commit_room::short_by(279 * MB, reserve));
        CHECK(d.drop && d.why == Why::kShortfall);
    }
}

void test_switches() {
    // RX_VK_DROP_MODULES: anything that is not an off word forces the drop, on any RAM, with or without a shortfall
    for (const char* v : {"1", "yes", "true", "on", "2"}) {
        const Decision d = decide(64 * GB, 0, nullptr, v);
        CHECK(d.drop && d.why == Why::kDropSwitch);
    }
    // ... the off words keep, even where the RAM and the shortfall would drop
    for (const char* v : {"0", "off", "false", "no"}) {
        const Decision d = decide(8 * GB, 4 * GB, nullptr, v);
        CHECK(!d.drop && d.why == Why::kDropOff);
    }
    // ... and an empty value is no value
    CHECK(decide(8 * GB, 0, nullptr, "").drop && decide(8 * GB, 0, nullptr, "").why == Why::kSmallRam);
    CHECK(!decide(64 * GB, 0, nullptr, "").drop);
    // RX_VK_KEEP_MODULES: anything that is not an off word keeps all, over the RAM, the shortfall and RX_VK_DROP_MODULES=1
    for (const char* v : {"1", "yes", "true", "on"}) {
        const Decision d = decide(8 * GB, 4 * GB, v, nullptr);
        CHECK(!d.drop && d.why == Why::kKeepSwitch);
        const Decision both = decide(8 * GB, 4 * GB, v, "1");
        CHECK(!both.drop && both.why == Why::kKeepSwitch);
    }
    // ... its off words and empty value do not keep: the rule goes on to the RAM, the shortfall and the other switch
    for (const char* v : {"0", "off", "false", "no", ""}) {
        CHECK(decide(8 * GB, 0, v, nullptr).drop);
        CHECK(!decide(64 * GB, 0, v, nullptr).drop);
        CHECK(decide(64 * GB, 0, v, "1").drop);
    }
    // the shader preparation's own process, and a start whose precompile left builds running in the driver, let nothing go,
    // whatever else says so
    for (const bool preparing : {true, false}) {
        const Decision d = decide(8 * GB, 4 * GB, nullptr, "1", preparing, !preparing);
        CHECK(!d.drop && d.why == (preparing ? Why::kPreparation : Why::kWorkersLeft));
    }
    CHECK(!decide(64 * GB, 1, nullptr, "1", true, true).drop);
    CHECK(decide(64 * GB, 1, nullptr, "1", false, false).drop);   // (and neither of them: as the switch says)
}

void test_windows_opt_in() {
    // (Windows: nothing is let go unless RX_VK_DROP_MODULES says so, until the release is measured there, issue 1474 and review 1736;
    // Linux's default is as it was)
    for (const uint64_t ram : {8 * GB, 16106 * MB, 20 * GB, 32 * GB, 65117 * MB}) {
        for (const uint64_t shortfall : {uint64_t{0}, 2281 * MB}) {
            Inputs in = inputs(ram, shortfall);
            in.windows = true;
            const Decision d = module_drop::decide(in);
            CHECK(!d.drop && d.why == Why::kWindowsOptIn);
            in.windows = false;   // (the same PC on Linux: the rule as it was)
            CHECK(module_drop::decide(in).drop == (module_drop::small_ram(ram) || shortfall > 0));
        }
    }
    for (const char* v : {"1", "yes", "true", "on"}) {   // (the opt-in: the existing force switch)
        Inputs in = inputs(16106 * MB, 0, nullptr, v);
        in.windows = true;
        const Decision d = module_drop::decide(in);
        CHECK(d.drop && d.why == Why::kDropSwitch);
    }
    for (const char* v : {"0", "off", "false", "no"}) {   // (its off words keep, said as the switch)
        Inputs in = inputs(16106 * MB, 2281 * MB, nullptr, v);
        in.windows = true;
        CHECK(!module_drop::decide(in).drop && module_drop::decide(in).why == Why::kDropOff);
    }
    {   // (an empty value is no value: opt-in still needed; KEEP and the preparation's guards still win over the opt-in)
        Inputs in = inputs(16106 * MB, 0, nullptr, "");
        in.windows = true;
        CHECK(!module_drop::decide(in).drop && module_drop::decide(in).why == Why::kWindowsOptIn);
        in = inputs(16106 * MB, 0, "1", "1");
        in.windows = true;
        CHECK(!module_drop::decide(in).drop && module_drop::decide(in).why == Why::kKeepSwitch);
        in = inputs(16106 * MB, 0, nullptr, "1", true, false);
        in.windows = true;
        CHECK(!module_drop::decide(in).drop && module_drop::decide(in).why == Why::kPreparation);
        in = inputs(16106 * MB, 0, nullptr, "1", false, true);
        in.windows = true;
        CHECK(!module_drop::decide(in).drop && module_drop::decide(in).why == Why::kWorkersLeft);
    }
    // (device_policy.h's field: on by default for Linux PCs with 20 GB or less, never by default on Windows)
    CHECK(module_drop::by_default(false, 16 * GB) && module_drop::by_default(false, 20 * GB));
    CHECK(!module_drop::by_default(false, 20 * GB + 1) && !module_drop::by_default(false, 0));
    CHECK(!module_drop::by_default(true, 16 * GB) && !module_drop::by_default(true, 8 * GB));
    {   // (the words)
        Inputs in = inputs(16106 * MB, 0);
        in.windows = true;
        const std::string text = say(in);
        CHECK(has(text, "opt-in") && has(text, "RX_VK_DROP_MODULES=1"));
    }
}

void test_words() {
    // the reason, in words, for each answer: the numbers that decided it and the switch that changes it
    const std::string small = say(inputs(16106 * MB, 0));
    CHECK(has(small, "16106 MB of RAM") && has(small, "20480 MB or less"));
    const std::string commit = say(inputs(65117 * MB, 2281 * MB));
    CHECK(has(commit, "commit headroom") && has(commit, "2281 MB"));
    const std::string linux_short = say(inputs(65117 * MB, 300 * MB), "available RAM and swap");
    CHECK(has(linux_short, "available RAM and swap") && has(linux_short, "300 MB"));
    const std::string forced = say(inputs(65117 * MB, 0, nullptr, "1"));
    CHECK(has(forced, "RX_VK_DROP_MODULES=1"));
    const std::string drop_off = say(inputs(8 * GB, 0, nullptr, "off"));
    CHECK(has(drop_off, "RX_VK_DROP_MODULES=off"));
    const std::string keep = say(inputs(8 * GB, 0, "1"));
    CHECK(has(keep, "RX_VK_KEEP_MODULES=1"));
    const std::string roomy = say(inputs(65117 * MB, 0));
    CHECK(has(roomy, "65117 MB of RAM") && has(roomy, "RX_VK_DROP_MODULES=1"));
    CHECK(has(say(inputs(8 * GB, 0, nullptr, nullptr, true)), "preparation"));
    CHECK(has(say(inputs(8 * GB, 0, nullptr, nullptr, false, true)), "driver"));
    // (a room too small for the words: cut, ended with a NUL, never written past)
    char tight[16];
    std::memset(tight, 'x', sizeof tight);
    volatile size_t room = 8;   // (not a constant: the compiler would warn, rightly, that the words do not fit it)
    module_drop::say(tight, room, inputs(16106 * MB, 0), decide(16106 * MB, 0), "commit headroom");
    CHECK(std::strlen(tight) <= 7 && tight[8] == 'x');
}

}   // namespace

int main() {
    test_ram();
    test_shortfall();
    test_switches();
    test_words();
    test_windows_opt_in();
    std::printf("PASS: the shader-module release's rule: RAM, shortfall, both switches and the preparation; Linux's default as before, Windows' opt-in\n");
    return 0;
}
