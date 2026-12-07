// gpu/vk/census.cpp, game-free (tests/test_draw_census.py builds it with draw_tuple.cpp and vk_direct_ctx.cpp and runs one
// case a process, RX_VK_CENSUS set by the check):
// - paths_nest_and_pop: site ops at depth 0, 1, 2 (and past 4) with their returns: each note lands on the path of the
//   sites entered and not left, outermost first, at most 4 kept; a return at depth 0 leaves it at 0;
// - queues_keep_their_paths: two states' site ops and notes interleaved on one thread (the replay's queues: one stops at a
//   wait, another runs, the first goes on): each state's notes on its own path;
// - windows_every_300: 601 presents write 2 windows, each its own counts, a context that ended (its thread) in the window
//   it counted in, and the 601st present's note in none;
// - off_costs_no_note: RX_VK_CENSUS unset or "off": the draw path's guarded note, the site ops and 601 presents allocate
//   nothing, make no census context and write no file.
// draw_census_test <case> <census file>
#include <atomic>
#include <cinttypes>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "census.h"

namespace mkwvk {
void logf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
} // namespace mkwvk

// (every allocation counted: off_costs_no_note)
static std::atomic<long> allocations{0};
void* operator new(std::size_t n) {
    allocations++;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) { return ::operator new(n); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

using mkwvk::NvnState;
namespace tuple = mkwvk::tuple;

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) std::printf("FAIL: %s\n", what), failures++;
}

/// A draw of count n: one tuple per n
tuple::Args draw_of(uint32_t n) {
    tuple::Args a;
    a.op = 1;
    a.count = n, a.instances = 1, a.primitive = 4;
    return a;
}
constexpr uint64_t kProg = 0x1234abcd5678ef00ull;

std::string hash_hex(const NvnState& s, uint32_t n) {
    char b[24];
    std::snprintf(b, sizeof b, "%016" PRIx64, tuple::op_hash(s, draw_of(n), kProg));
    return b;
}
/// The draw path's call, as vk_draw.cpp makes it
void note(const NvnState& s, uint32_t n) {
    if (mkwvk::census_on()) [[unlikely]] mkwvk::census_note(s, draw_of(n), kProg);
}
void presents(int n) {
    for (int i = 0; i < n; i++) mkwvk::census_present();
}
std::multiset<std::string> lines_of(const char* path) {
    std::multiset<std::string> out;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) out.insert(line);
    return out;
}
std::string row(int window, const std::string& path, const std::string& hash, int count) {
    return std::to_string(window) + " " + path + " " + hash + " " + std::to_string(count);
}
bool same(const std::multiset<std::string>& got, const std::multiset<std::string>& want) {
    if (got == want) return true;
    for (const auto& l : want)
        if (!got.count(l)) std::printf("  wanted, not written: %s\n", l.c_str());
    for (const auto& l : got)
        if (!want.count(l)) std::printf("  written, not wanted: %s\n", l.c_str());
    return false;
}

void paths_nest_and_pop(const char* file) {
    check(mkwvk::census_on(), "RX_VK_CENSUS set: the census is on");
    NvnState s;
    auto census_site = [&](uint64_t site) { mkwvk::census_site(s, site); };
    note(s, 1);                       // (no site yet)
    census_site(0xa0);
    note(s, 2), note(s, 2);           // a0
    census_site(0xb1);
    note(s, 3);                       // a0<b1
    census_site(0xc2);
    note(s, 4);                       // a0<b1<c2
    note(s, 2);
    census_site(0);
    note(s, 5);                       // a0<b1
    census_site(0);
    note(s, 6);                       // a0
    census_site(0);
    note(s, 7);                       // none
    census_site(0);                   // (a return at depth 0)
    note(s, 8);                       // none
    for (uint64_t k = 1; k <= 6; k++) census_site(0x10 + k);
    note(s, 9);                       // 11<12<13<14 (15 and 16 not kept)
    census_site(0), census_site(0);
    note(s, 10);                      // 11<12<13<14
    census_site(0);
    note(s, 11);                      // 11<12<13
    check(mkwvk::ccx().depth == 3, "three sites entered and not left");
    presents(300);
    const std::multiset<std::string> want = {
        row(1, "-", hash_hex(s, 1), 1),           row(1, "a0", hash_hex(s, 2), 2),
        row(1, "a0<b1", hash_hex(s, 3), 1),       row(1, "a0<b1<c2", hash_hex(s, 4), 1),
        row(1, "a0<b1<c2", hash_hex(s, 2), 1),    row(1, "a0<b1", hash_hex(s, 5), 1),
        row(1, "a0", hash_hex(s, 6), 1),          row(1, "-", hash_hex(s, 7), 1),
        row(1, "-", hash_hex(s, 8), 1),           row(1, "11<12<13<14", hash_hex(s, 9), 1),
        row(1, "11<12<13<14", hash_hex(s, 10), 1), row(1, "11<12<13", hash_hex(s, 11), 1),
    };
    check(same(lines_of(file), want), "each note on the path of its sites, outermost first, 4 at most");
}

void queues_keep_their_paths(const char* file) {
    // (the replay runs several queues' submissions on one thread, each with its own state, and a queue's stops at a wait
    // not met: another queue's run before the rest of it. Each state's path is its own)
    NvnState a, b;
    mkwvk::census_site(a, 0xa0);
    note(a, 1);                       // a0
    mkwvk::census_site(b, 0xb0);      // (queue b, while a's recording waits)
    note(b, 2);                       // b0, not a0<b0
    mkwvk::census_site(b, 0xb1);
    note(b, 3);                       // b0<b1
    note(a, 4);                       // (a goes on with a draw, no site op first) a0
    mkwvk::census_site(a, 0xa1);
    note(a, 5);                       // a0<a1
    mkwvk::census_site(b, 0);
    note(b, 6);                       // b0
    mkwvk::census_site(a, 0), mkwvk::census_site(a, 0);
    note(a, 7);                       // none
    mkwvk::census_site(b, 0);
    note(b, 8);                       // none
    presents(300);
    const std::multiset<std::string> want = {
        row(1, "a0", hash_hex(a, 1), 1),     row(1, "b0", hash_hex(b, 2), 1), row(1, "b0<b1", hash_hex(b, 3), 1),
        row(1, "a0", hash_hex(a, 4), 1),     row(1, "a0<a1", hash_hex(a, 5), 1), row(1, "b0", hash_hex(b, 6), 1),
        row(1, "-", hash_hex(a, 7), 1),      row(1, "-", hash_hex(b, 8), 1),
    };
    check(same(lines_of(file), want), "each state's notes on its own path");
}

void windows_every_300(const char* file) {
    NvnState s;
    for (int i = 0; i < 3; i++) note(s, 1);
    presents(299);
    check(lines_of(file).empty(), "nothing written before the 300th present");
    presents(1);
    for (int i = 0; i < 5; i++) note(s, 1);
    std::thread([] {   // (another context: its count stays in the window after its thread ended)
        NvnState t;
        mkwvk::census_site(t, 0x77);
        note(t, 2);
    }).join();
    presents(300);
    note(s, 1);
    presents(1);
    NvnState t;
    const std::multiset<std::string> want = {row(1, "-", hash_hex(s, 1), 3), row(2, "-", hash_hex(s, 1), 5),
                                             row(2, "77", hash_hex(t, 2), 1)};
    check(same(lines_of(file), want), "601 presents: 2 windows, each its own counts");
}

void off_costs_no_note(const char* file) {
    check(!mkwvk::census_on(), "RX_VK_CENSUS unset or off: the census is off");
    NvnState s;
    const long before = allocations.load();
    for (uint32_t n = 1; n <= 10; n++) note(s, n);
    mkwvk::census_site(s, 0xa0);
    mkwvk::census_site(s, 0);
    presents(601);
    check(allocations.load() == before, "nothing allocated");
    check(mkwvk::ccx_made() == nullptr, "no census context made");
    check(!std::ifstream(file).good(), "no census file written");
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string c = argv[1];
    if (c == "paths_nest_and_pop") paths_nest_and_pop(argv[2]);
    else if (c == "queues_keep_their_paths") queues_keep_their_paths(argv[2]);
    else if (c == "windows_every_300") windows_every_300(argv[2]);
    else if (c == "off_costs_no_note") off_costs_no_note(argv[2]);
    else return std::fprintf(stderr, "unknown case %s\n", argv[1]), 2;
    if (failures) return 1;
    std::printf("PASS: %s\n", argv[1]);
    return 0;
}
