// gpu/vk/draw_tuple.cpp against tests/data/effect_golden.txt, byte for byte (tests/test_engine_abi.py builds it). Each
// case's binds go through the replay's own NOP_BIND_UBO/SSBO and NOP_BIND_TEX/SAMP/IMG case bodies, cut from
// gpu/vk/vk_replay.cpp into replay_binds.inc (and their helpers into replay_helpers.inc), so the golden's dropped slots
// are the replay's rule, not a copy of it. Each case starts from a state whose bytes outside its members are 0xa5 (the
// unused bits of its bit-field words, which the renderer's copies leave as they were). One case a process:
// - golden_state_lines: each case with no op and no store gives its wanted B lines;
// - golden_dispatch_line: each case with an op gives its wanted D line;
// - hash_is_xxh64_of_line: op_hash is XXH64 (seed 0) of op_line's bytes, and that XXH64 is the reference one;
// - golden_store_lines: each case with stores gives its wanted W lines and X.
// engine_tuple_test <case> <effect_golden.txt>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <string>
#include <vector>

#include "astc_reuse.h"
#include "draw_tuple.h"

namespace mkwvk {
// (what the cut case bodies call besides their helpers: a log that says nothing, every switch off, one generation array)
void logf(const char*, ...) {}
bool env_on(const char*) { return false; }
void log_stage_bind(uint32_t, int) {}
uint64_t test_ubo_gen[kNvnStages];
uint64_t* ubo_gen_for(const NvnState&) { return test_ubo_gen; }
#include "replay_helpers.inc"

/// One record replayed into s through the replay's bind cases
void replay_bind(NvnState& s, uint32_t op, const void* record, uint32_t n) {
    std::vector<uint8_t> rec(8 + n);
    std::memcpy(rec.data() + 8, record, n);
    const nvn_op_hdr h{op, 8 + n};
    const uint8_t* a = rec.data() + 8;
    const uint32_t avail = h.size - 8;
    switch (h.op) {
#include "replay_binds.inc"
    default: std::fprintf(stderr, "op %u is no bind\n", op), std::exit(2);
    }
}
} // namespace mkwvk

namespace {

using mkwvk::NvnState;
namespace tuple = mkwvk::tuple;

struct Case {
    std::string name;
    std::vector<std::string> inputs, want;
};

std::vector<Case> read_golden(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) std::fprintf(stderr, "FAIL: %s does not open\n", path), std::exit(1);
    std::vector<Case> cases;
    std::string line;
    Case* c = nullptr;
    bool wanting = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!c) {
            if (line.rfind("case ", 0) == 0) cases.push_back({line.substr(5), {}, {}}), c = &cases.back(), wanting = false;
            continue;
        }
        if (line == "end") c = nullptr;
        else if (line == "want") wanting = true;
        else if (wanting) c->want.push_back(line);
        else if (!line.empty() && line[0] != '#') c->inputs.push_back(line);
    }
    if (c || cases.empty()) std::fprintf(stderr, "FAIL: %s: no cases, or one with no end\n", path), std::exit(1);
    return cases;
}

std::vector<std::string> words(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t next = s.find(sep, at);
        out.push_back(s.substr(at, next - at));
        if (next == std::string::npos) return out;
        at = next + 1;
    }
}
uint64_t hex(const std::string& s) { return std::strtoull(s.c_str(), nullptr, 16); }

/// A starting state whose bytes outside its members are not 0, as the renderer's copies leave them (the unused bits of
/// its bit-field words): the encoding must not read them
struct Dirty {
    void* p = ::operator new(sizeof(NvnState));
    NvnState* s = new (static_cast<NvnState*>(std::memset(p, 0xa5, sizeof(NvnState)))) NvnState;
    Dirty() = default;
    Dirty(const Dirty&) = delete;
    Dirty& operator=(const Dirty&) = delete;
    ~Dirty() { s->~NvnState(), ::operator delete(p); }
};

/// A case's state, prog, op and stores, its inputs applied in order
struct Built {
    Dirty start;
    NvnState& s = *start.s;
    uint64_t prog = 0, x0 = 0;
    bool has_op = false;
    tuple::Args args;
    std::vector<tuple::Byte> initial, stores;
};

void build(const Case& c, Built& b) {
    for (const std::string& line : c.inputs) {
        const std::vector<std::string> w = words(line, ' ');
        if (w[0] == "bind" && (w.size() == 5 || w.size() == 6)) {
            const int32_t stage = std::atoi(w[2].c_str()), slot = std::atoi(w[3].c_str());
            const char k = w[1][0];
            if (k == 'u' || k == 's') {
                const nvn_p_bind_buf p{stage, slot, hex(w[4]), w.size() == 6 ? hex(w[5]) : 0};
                mkwvk::replay_bind(b.s, k == 'u' ? NOP_BIND_UBO : NOP_BIND_SSBO, &p, sizeof p);
            } else {
                nvn_p_bind_handles p{};
                p.stage = stage, p.first = slot, p.n = 1, p.h[0] = hex(w[4]);
                mkwvk::replay_bind(b.s, k == 't' ? NOP_BIND_TEX : k == 'i' ? NOP_BIND_IMG : NOP_BIND_SAMP, &p, sizeof p);
            }
        } else if (w[0] == "prog" && w.size() == 2) {
            b.prog = hex(w[1]);
        } else if (w[0] == "op" && w.size() == 3) {
            const std::vector<std::string> f = words(w[2], ',');
            auto at = [&](size_t i) { return i < f.size() ? hex(f[i]) : 0; };
            b.has_op = true;
            if (w[1] == "dispatch" && f.size() == 4) {
                b.args.op = 0;
                b.args.x = (uint32_t)at(0), b.args.y = (uint32_t)at(1), b.args.z = (uint32_t)at(2), b.args.indirect = at(3);
            } else if (w[1] == "draw" && f.size() == 9) {
                b.args.op = 1;
                b.args.count = (uint32_t)at(0), b.args.instances = (uint32_t)at(1), b.args.first = (uint32_t)at(2);
                b.args.base_vertex = (uint32_t)at(3), b.args.base_instance = (uint32_t)at(4);
                b.args.primitive = (uint32_t)at(5), b.args.index_type = (uint32_t)at(6);
                b.args.index_address = at(7), b.args.indirect = at(8);
            } else {
                std::fprintf(stderr, "FAIL: %s: bad op line: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
            }
        } else if (w[0] == "mem" && w.size() == 3 && w[2].size() % 2 == 0) {
            for (size_t i = 0; i < w[2].size(); i += 2)
                b.initial.push_back({hex(w[1]) + i / 2, (uint8_t)hex(w[2].substr(i, 2))});
        } else if (w[0] == "store" && w.size() == 3) {
            b.stores.push_back({hex(w[1]), (uint8_t)hex(w[2])});
        } else if (w[0] == "x0" && w.size() == 2) {
            b.x0 = hex(w[1]);
        } else {
            std::fprintf(stderr, "FAIL: %s: bad input line: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
        }
    }
}

std::string joined(const std::vector<std::string>& lines) {
    std::string s;
    for (const std::string& l : lines) s += l + "\n";
    return s;
}

/// Each case `pick` takes, its output against its want; the number checked
int check(const std::vector<Case>& cases, bool (*pick)(const Built&), void (*write)(const Built&, std::string&),
          int& failed) {
    int n = 0;
    for (const Case& c : cases) {
        Built b;
        build(c, b);
        if (!pick(b)) continue;
        n++;
        std::string got;
        write(b, got);
        if (got != joined(c.want)) {
            std::fprintf(stderr, "case %s:\n--- got\n%s--- want\n%s", c.name.c_str(), got.c_str(), joined(c.want).c_str());
            failed++;
        }
    }
    return n;
}

int run(const std::string& which, const std::vector<Case>& cases) {
    int failed = 0;
    if (which == "golden_state_lines") {
        const int n = check(cases, [](const Built& b) { return !b.has_op && b.stores.empty(); },
                            [](const Built& b, std::string& out) { tuple::state_lines(b.s, out); }, failed);
        if (n < 4) std::fprintf(stderr, "only %d state cases\n", n), failed++;
    } else if (which == "golden_dispatch_line") {
        const int n = check(cases, [](const Built& b) { return b.has_op; },
                            [](const Built& b, std::string& out) { tuple::op_line(b.s, b.args, b.prog, out); }, failed);
        int dispatches = 0;
        for (const Case& c : cases) {
            Built b;
            build(c, b);
            dispatches += b.has_op && b.args.op == 0;
        }
        if (n < 2 || dispatches < 1) std::fprintf(stderr, "%d op cases, %d dispatches\n", n, dispatches), failed++;
    } else if (which == "hash_is_xxh64_of_line") {
        // (the reference XXH64's own vectors: the empty input and "abc", seed 0)
        if (astc_reuse::xxh64(nullptr, 0, 0) != 0xef46db3751d8e999ull) std::fprintf(stderr, "XXH64(\"\")\n"), failed++;
        if (astc_reuse::xxh64((const uint8_t*)"abc", 3, 0) != 0x44bc2cf5ad770999ull)
            std::fprintf(stderr, "XXH64(\"abc\")\n"), failed++;
        int n = 0;
        for (const Case& c : cases) {
            Built b;
            build(c, b);
            if (!b.has_op) continue;
            n++;
            std::string line;
            tuple::op_line(b.s, b.args, b.prog, line);
            const uint64_t want = astc_reuse::xxh64((const uint8_t*)line.data(), line.size(), 0);
            if (tuple::op_hash(b.s, b.args, b.prog) != want) std::fprintf(stderr, "case %s's hash\n", c.name.c_str()), failed++;
        }
        if (n < 2) std::fprintf(stderr, "only %d op cases\n", n), failed++;
    } else if (which == "golden_store_lines") {
        const int n = check(cases, [](const Built& b) { return !b.stores.empty(); },
                            [](const Built& b, std::string& out) { tuple::store_lines(b.initial, b.stores, b.x0, out); },
                            failed);
        if (n < 1) std::fprintf(stderr, "no store case\n"), failed++;
    } else {
        std::fprintf(stderr, "no case %s\n", which.c_str());
        return 2;
    }
    return failed;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) return std::fprintf(stderr, "engine_tuple_test <case> <effect_golden.txt>\n"), 2;
    const int failed = run(argv[1], read_golden(argv[2]));
    if (failed) return std::printf("FAIL: %s\n", argv[1]), 1;
    std::printf("PASS: %s\n", argv[1]);
    return 0;
}
