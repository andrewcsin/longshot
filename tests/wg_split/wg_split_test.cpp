// The workgroup split's rewrite (gpu/vk/wg_split.cpp) on its fixture: tests/test_wg_split.py builds and runs this.
// usage: wg_split_test <folder for the split modules>
#include <array>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "fixture_spv.h"
#include "wg_split.h"

using namespace mkwvk::wgsplit;
using Words = std::vector<uint32_t>;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    failures += !ok;
}

struct Ins {
    size_t at;
    uint32_t op, len;
};
std::vector<Ins> parse(const Words& w) {
    std::vector<Ins> v;
    for (size_t i = 5; i < w.size() && (w[i] >> 16);) v.push_back({i, w[i] & 0xFFFFu, w[i] >> 16}), i += w[i] >> 16;
    return v;
}
uint32_t named(const Words& w, const char* name) {   // (OpName's id)
    for (const Ins& i : parse(w))
        if (i.op == 5 && !std::strcmp((const char*)&w[i.at + 2], name)) return w[i.at + 1];
    std::printf("no OpName %s\n", name);
    return 0;
}
uint32_t builtin_var(const Words& w, uint32_t b) {
    for (const Ins& i : parse(w))
        if (i.op == 71 && w[i.at + 2] == 11 && w[i.at + 3] == b) return w[i.at + 1];
    return 0;
}

// ---- mutations of the fixture
Words with_constant(const char* name, uint32_t value) {
    Words w(std::begin(kFixture), std::end(kFixture));
    const uint32_t id = named(w, name);
    for (const Ins& i : parse(w))
        if (i.op == 43 && w[i.at + 2] == id) w[i.at + 3] = value;
    return w;
}
Words with_local_size(uint32_t x, uint32_t y, uint32_t z) {
    Words w(std::begin(kFixture), std::end(kFixture));
    for (const Ins& i : parse(w))
        if (i.op == 16 && w[i.at + 2] == 17) w[i.at + 3] = x, w[i.at + 4] = y, w[i.at + 5] = z;
    return w;
}
Words with_builtin(const char* var, uint32_t b) {
    Words w(std::begin(kFixture), std::end(kFixture));
    const uint32_t id = named(w, var);
    for (const Ins& i : parse(w))
        if (i.op == 71 && w[i.at + 1] == id && w[i.at + 2] == 11) w[i.at + 3] = b;
    return w;
}
Words phi_back_edge(const char* value) {   // (the loop phi's value from its back edge: another index)
    Words w(std::begin(kFixture), std::end(kFixture));
    const uint32_t pb = named(w, "pb"), to = named(w, value);
    for (const Ins& i : parse(w))
        if (i.op == 245 && w[i.at + 2] == pb && i.len == 7) w[i.at + 5] = to;
    return w;
}
Words escaping() {   // (a pointer into workgroup memory copied: OpCopyObject before the entry function's last OpReturn)
    Words w(std::begin(kFixture), std::end(kFixture));
    const uint32_t ptr = named(w, "ptr_wgu"), a0 = named(w, "a0"), id = w[3]++;
    size_t at = 0;
    for (const Ins& i : parse(w))
        if (i.op == 253) at = i.at;
    w.insert(w.begin() + (long)at, {4u << 16 | 83u, ptr, id, a0});
    return w;
}
Words calling(const char* fn) {
    Words w(std::begin(kFixture), std::end(kFixture));
    const uint32_t live = named(w, "live"), to = named(w, fn);
    for (const Ins& i : parse(w))
        if (i.op == 57 && w[i.at + 3] == live) w[i.at + 3] = to;
    return w;
}

// ---- the arithmetic of the entry function, run for one invocation: IDs, constants, integer ops, phis by their first
// incoming value; the word index of each access into workgroup memory, by its access chain's id
struct Val {
    bool known = false;
    std::array<uint32_t, 4> v{};
};
struct Run {
    std::map<uint32_t, Val> val;
    std::map<uint32_t, uint32_t> shared_index;   // (access chain id -> word index)
};
Run run(const Words& w, std::array<uint32_t, 3> wg, std::array<uint32_t, 3> local) {
    const uint32_t wg_var = builtin_var(w, 26), lid_var = builtin_var(w, 27);
    std::set<uint32_t> shared;
    uint32_t entry = 0;
    for (const Ins& i : parse(w)) {
        if (i.op == 59 && w[i.at + 3] == 4) shared.insert(w[i.at + 2]);
        if (i.op == 15) entry = w[i.at + 2];
    }
    Run r;
    const auto get = [&](uint32_t id) -> Val { auto it = r.val.find(id); return it == r.val.end() ? Val{} : it->second; };
    bool in_entry = false;
    for (const Ins& i : parse(w)) {
        const uint32_t* o = &w[i.at];
        if (i.op == 43) r.val[o[2]] = {true, {o[3]}};   // (constants, wherever they are)
        if (i.op == 54) in_entry = o[2] == entry;
        if (!in_entry) continue;
        const auto bin = [&](auto f) {
            const Val a = get(o[3]), b = get(o[4]);
            if (a.known && b.known) r.val[o[2]] = {true, {f(a.v[0], b.v[0])}};
        };
        switch (i.op) {
        case 61:   // OpLoad
            if (o[3] == wg_var) r.val[o[2]] = {true, {wg[0], wg[1], wg[2]}};
            if (o[3] == lid_var) r.val[o[2]] = {true, {local[0], local[1], local[2]}};
            break;
        case 81: {   // OpCompositeExtract
            const Val a = get(o[3]);
            if (a.known && i.len == 5 && o[4] < 4) r.val[o[2]] = {true, {a.v[o[4]]}};
            break;
        }
        case 82: {   // OpCompositeInsert
            Val a = get(o[4]);
            const Val c = get(o[3]);
            if (a.known && c.known && i.len == 6) a.v[o[5]] = c.v[0], r.val[o[2]] = a;
            break;
        }
        case 128: bin([](uint32_t a, uint32_t b) { return a + b; }); break;
        case 130: bin([](uint32_t a, uint32_t b) { return a - b; }); break;
        case 132: bin([](uint32_t a, uint32_t b) { return a * b; }); break;
        case 134: bin([](uint32_t a, uint32_t b) { return b ? a / b : 0u; }); break;
        case 137: bin([](uint32_t a, uint32_t b) { return b ? a % b : 0u; }); break;
        case 194: bin([](uint32_t a, uint32_t b) { return a >> b; }); break;
        case 195: bin([](uint32_t a, uint32_t b) { return (uint32_t)((int32_t)a >> b); }); break;
        case 196: bin([](uint32_t a, uint32_t b) { return a << b; }); break;
        case 245:   // OpPhi: the value it has on entry to its loop
            if (get(o[3]).known) r.val[o[2]] = get(o[3]);
            break;
        case 65:   // OpAccessChain
            if (shared.count(o[3]) && get(o[4]).known) r.shared_index[o[2]] = get(o[4]).v[0];
            break;
        default:
            break;
        }
    }
    return r;
}

/// Splitting k ways keeps the program: every logical (workgroup, local) once, the same workgroup-memory word for each, each
/// invocation's own within its new workgroup. false, with what differs, when not
bool same_program(const Words& original, const Words& split, uint32_t k, std::string& what) {
    const std::array<uint32_t, 3> G{3, 2, 5}, L{8, 8, 8};
    const uint32_t wg_var = builtin_var(original, 26), lid_var = builtin_var(original, 27);
    std::vector<uint32_t> wg_loads, lid_loads;   // (the entry function's loads' ids: the split module gives them the logical IDs)
    uint32_t entry = 0;
    bool in_entry = false;
    for (const Ins& i : parse(original)) {
        if (i.op == 15) entry = original[i.at + 2];
        if (i.op == 54) in_entry = original[i.at + 2] == entry;
        if (in_entry && i.op == 61 && original[i.at + 3] == wg_var) wg_loads.push_back(original[i.at + 2]);
        if (in_entry && i.op == 61 && original[i.at + 3] == lid_var) lid_loads.push_back(original[i.at + 2]);
    }
    std::map<std::array<uint32_t, 6>, int> seen;
    char b[200];
    for (uint32_t gz = 0; gz < G[2] * k; gz++)
        for (uint32_t gy = 0; gy < G[1]; gy++)
            for (uint32_t gx = 0; gx < G[0]; gx++) {
                std::map<uint32_t, std::array<uint32_t, 3>> owner;   // (word index -> the invocation that used it, this group)
                for (uint32_t lz = 0; lz < L[2] / k; lz++)
                    for (uint32_t ly = 0; ly < L[1]; ly++)
                        for (uint32_t lx = 0; lx < L[0]; lx++) {
                            const Run s = run(split, {gx, gy, gz}, {lx, ly, lz});
                            std::array<uint32_t, 3> wg{}, lid{};
                            for (size_t n = 0; n < wg_loads.size(); n++) {
                                const auto it = s.val.find(wg_loads[n]);
                                if (it == s.val.end() || !it->second.known) return what = "a WorkgroupId load has no value", false;
                                const std::array<uint32_t, 3> v{it->second.v[0], it->second.v[1], it->second.v[2]};
                                if (n && v != wg) return what = "two WorkgroupId loads disagree", false;
                                wg = v;
                            }
                            for (size_t n = 0; n < lid_loads.size(); n++) {
                                const auto it = s.val.find(lid_loads[n]);
                                if (it == s.val.end() || !it->second.known) return what = "a LocalInvocationId load has no value", false;
                                const std::array<uint32_t, 3> v{it->second.v[0], it->second.v[1], it->second.v[2]};
                                if (n && v != lid) return what = "two LocalInvocationId loads disagree", false;
                                lid = v;
                            }
                            if (wg[0] >= G[0] || wg[1] >= G[1] || wg[2] >= G[2] || lid[0] >= L[0] || lid[1] >= L[1] || lid[2] >= L[2]) {
                                std::snprintf(b, sizeof b, "physical (%u %u %u)(%u %u %u) maps outside the grid", gx, gy, gz, lx, ly, lz);
                                return what = b, false;
                            }
                            if (seen[{wg[0], wg[1], wg[2], lid[0], lid[1], lid[2]}]++) {
                                std::snprintf(b, sizeof b, "logical (%u %u %u)(%u %u %u) is run twice", wg[0], wg[1], wg[2], lid[0], lid[1], lid[2]);
                                return what = b, false;
                            }
                            const Run o = run(original, wg, lid);
                            if (o.shared_index.size() != s.shared_index.size()) return what = "a different set of shared accesses", false;
                            for (const auto& [id, word] : o.shared_index) {
                                const auto it = s.shared_index.find(id);
                                if (it == s.shared_index.end() || it->second != word) {
                                    std::snprintf(b, sizeof b, "shared access %%%u: word %u, the 8x8x8 module's %u", id,
                                                  it == s.shared_index.end() ? 0u : it->second, word);
                                    return what = b, false;
                                }
                                if (word >= 4608) return what = "a shared word past the array", false;
                                const std::array<uint32_t, 3> me{lx, ly, lz};
                                auto [ow, fresh] = owner.emplace(word, me);
                                if (!fresh && ow->second != me) {
                                    std::snprintf(b, sizeof b, "shared word %u used by two invocations of one workgroup", word);
                                    return what = b, false;
                                }
                            }
                        }
            }
    if (seen.size() != (size_t)G[0] * G[1] * G[2] * L[0] * L[1] * L[2]) return what = "logical invocations missing", false;
    return true;
}

bool refused(const Words& w, uint32_t k, const char* what) {
    Words out;
    std::string why;
    const bool ok = rewrite(w.data(), w.size(), k, out, why);
    std::printf("%s: refused %s (%s)\n", ok ? "FAIL" : "ok", what, ok ? "it was split" : why.c_str());
    failures += ok;
    return !ok;
}
}   // namespace

int main(int argc, char** argv) {
    const Words fixture(std::begin(kFixture), std::end(kFixture));
    // ---- the split, 2, 4 and 8 ways
    for (uint32_t k : {2u, 4u, 8u}) {
        Words out;
        std::string why;
        Shape sh;
        const bool ok = rewrite(fixture.data(), fixture.size(), k, out, why, &sh);
        char b[200];
        std::snprintf(b, sizeof b, "split %u ways (8x8x8 as 8x8x%u: %u loads, %u shared accesses of %u-word slots)%s%s", k,
                      8 / k, sh.loads_remapped, sh.shared_accesses, sh.slot_words, ok ? "" : ": ", why.c_str());
        check(ok && sh.slot_words == 9 && sh.shared_accesses == 3 && sh.loads_remapped == 3, b);   // (the uncalled function's load too: harmless)
        if (!ok) continue;
        std::string what;
        const bool same = same_program(fixture, out, k, what);
        std::snprintf(b, sizeof b, "the %u-way module runs the 8x8x8 module's invocations, each once, with its shared words%s%s", k,
                      same ? "" : ": ", what.c_str());
        check(same, b);
        if (argc > 1) {
            const std::string path = std::string(argv[1]) + "/split" + std::to_string(k) + ".spv";
            if (FILE* f = std::fopen(path.c_str(), "wb")) std::fwrite(out.data(), 4, out.size(), f), std::fclose(f);
        }
    }
    {
        Words out;
        std::string why;
        check(!rewrite(fixture.data(), fixture.size(), 1, out, why) && out.empty(), "k = 1: nothing is split");
    }
    // ---- the remap made wrong on purpose: each is caught
    for (auto [m, name] : {std::pair{Mutation::no_local_remap, "LocalInvocationId not remapped"},
                           std::pair{Mutation::no_group_divide, "WorkgroupId.z not divided"},
                           std::pair{Mutation::no_local_offset, "the local offset from z / k, not z % k"}}) {
        Words out;
        std::string why, what;
        const bool made = rewrite(fixture.data(), fixture.size(), 2, out, why, nullptr, m);
        const bool caught = made && !same_program(fixture, out, 2, what);
        char b[200];
        std::snprintf(b, sizeof b, "mutation caught: %s (%s)", name, what.c_str());
        check(caught, b);
    }
    // ---- refusals
    refused(with_constant("c_barrier_scope", 2), 2, "a workgroup barrier");
    refused(with_constant("c_memory_scope", 2), 2, "a workgroup memory barrier");
    refused(with_constant("c_memory_scope", 1), 2, "a device memory barrier");
    refused(with_constant("c_group_scope", 2), 2, "a workgroup-scope group operation");
    refused(calling("dead"), 2, "a workgroup atomic in a called function");
    refused(with_constant("c_yshift", 2), 2, "slots that overlap in y");
    refused(with_constant("c_zshift", 5), 2, "slots that overlap in z");
    refused(with_constant("c_stride", 32), 2, "a word past its slot (offset 32 of a 32-byte slot)");
    refused(with_constant("c_two", 3), 2, "an index that is not a word index");
    refused(with_local_size(8, 8, 7), 2, "a z size 2 does not divide");
    refused(with_local_size(8, 2, 8), 2, "z planes that are not whole waves of 32");
    refused(with_builtin("sglid", 29), 2, "LocalInvocationIndex read");
    refused(with_builtin("sglid", 28), 2, "GlobalInvocationId read");
    refused(with_builtin("sglid", 24), 2, "NumWorkgroups read");
    refused(phi_back_edge("pbo"), 2, "a loop phi whose incoming indices differ");
    refused(phi_back_edge("pbn"), 2, "a loop phi whose index changes around the loop");
    refused(escaping(), 2, "a pointer into workgroup memory copied");
    refused(with_constant("c_bigshift", 30), 2, "a coefficient past 2^31, though a later step cancels it");
    refused(with_constant("c_bigshift", 31), 2, "a shift by 31");
    refused(with_constant("c_stride", 0x40000000u), 2, "a stride whose index would wrap 32 bits");
    // ---- the renderer's slot, choice and bind (vk_draw.cpp wg_split_for, dispatch), with pointers for pipelines
    {
        int own = 0, optimized = 0, made = 0;
        Slot<int*> pending(2), ready(2), declined(2);
        check(pending.claim() && !pending.claim(), "a slot is claimed once");
        check(!choose(&pending, false, 16, 9, 12, 65535).pipe && !choose<int*>(nullptr, false, 16, 9, 12, 65535).pipe,
              "being made, or no slot: today's pipeline and grid");
        check(ready.claim(), "claimed to be made");
        ready.publish(&made);
        check(!ready.claim() && ready.ready() == &made, "made: not claimed again, not overwritten");
        const auto c1 = choose(&ready, false, 16, 9, 12, 65535), c2 = choose(&ready, true, 16, 9, 12, 65535),
                   c3 = choose(&ready, false, 16, 9, 12, 65535);
        check(c1.pipe == &made && c1.z == 24 && !c2.pipe && c3.pipe == &made && c3.z == 24,
              "made: direct split (z 24), indirect today's, direct split again");
        check(bound(c1.pipe, (int*)nullptr, &own) == &made && bound(c2.pipe, (int*)nullptr, &own) == &own &&
                  bound(c2.pipe, &optimized, &own) == &optimized && bound(c1.pipe, &optimized, &own) == &made,
              "bound: the split one, else the optimized one once made, else the program's own");
        check(declined.claim(), "claimed to be made");
        declined.decline();
        check(!declined.claim() && !choose(&declined, false, 16, 9, 12, 65535).pipe, "declined: today's, and not asked again");
        const Place light = code_place(1000, 50, 0, 0), whole = code_place(0, 0, 2000, 60), none = code_place(0, 0, 0, 0);
        check(light.at == 1000 && light.words == 50 && whole.at == 2000 && whole.words == 60 && !none.words,
              "its code: a program read without it (module-ID load), a record read whole, or none (translated this run)");
    }
    // ---- the dispatch's choice
    const uint32_t max = 65535;
    const Grid d1 = pick(true, false, 16, 9, 12, 2, max), i1 = pick(true, true, 16, 9, 12, 2, max), d2 = pick(true, false, 16, 9, 12, 2, max);
    check(d1.split && d1.x == 16 && d1.y == 9 && d1.z == 24 && !i1.split && i1.z == 12 && d2.split && d2.z == 24,
          "direct, indirect, direct: split (16 9 24), today's (16 9 12), split again");
    check(pick(true, false, 1, 1, max / 2, 2, max).split && !pick(true, false, 1, 1, max / 2 + 1, 2, max).split,
          "z * k at the limit split, one past it not");
    check(!pick(true, false, 4, 4, 0, 2, max).split, "z = 0: not split");
    check(pick(true, false, 1, 1, 32768, 2, 65536).split && !pick(true, false, 1, 1, 32769, 2, 65536).split,
          "an even limit: z * k equal to it split, past it not");
    check(!pick(true, false, 1, 1, 0x80000000u, 2, 0xFFFFFFFFu).split && !pick(true, false, 1, 1, 0x40000000u, 4, 0xFFFFFFFFu).split,
          "z * k past 32 bits (which wraps to 0 unwidened): not split");
    check(!pick(false, false, 4, 4, 4, 2, max).split, "not made yet: not split");
    check(!pick(true, false, 4, 4, 4, 1, max).split, "k = 1: not split");
    check(split_for(8, 8, 8) == 2 && split_for(8, 8, 4) == 1 && split_for(16, 16, 4) == 4 && split_for(8, 8, 6) == 2 &&
              split_for(32, 32, 1) == 1 && split_for(8, 8, 1) == 1,
          "split_for: 8x8x8 2, 8x8x4 1, 16x16x4 4, 8x8x6 2, 32x32x1 and 8x8x1 1");
    check(!listed(kDefaultKey, nullptr) && !listed(kDefaultKey, "") && !listed(kDefaultKey, "0") && listed(kDefaultKey, "1") &&
              !listed(0x0a55781f46174010ull, "1") && listed(kDefaultKey, "27ee9883") && listed(kDefaultKey, "abc,27EE") &&
              !listed(kDefaultKey, "27ee9883e2a20323f") && listed(0x0a55781f46174010ull, "27ee,0a55781f"),
          "listed: unset/empty/0 none, 1 the fog's pass alone, hex prefixes in any case");
    std::printf("%s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
