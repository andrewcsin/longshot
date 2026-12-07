// gpu/vk/draw_tuple.cpp against tests/data/effect_golden.txt, byte for byte (tests/test_engine_abi.py builds it). Each
// case's inputs (binds, targets, state objects, push constants) go into its state through op_apply
// (gpu/vk/vk_state_apply.cpp), the replay's own state ops, so the golden's dropped slots are the replay's rule, not a copy
// of it. Each case starts from a state whose bytes outside its members are 0xa5, and each state object's bytes from 0xa5
// too (the unused bits of its bit-field words, which the renderer's copies leave as they were). One case a process:
// - golden_state_lines: each case with no op and no store gives its wanted B lines;
// - golden_dispatch_line: each case with an op gives its wanted D line;
// - hash_is_xxh64_of_line: op_hash is XXH64 (seed 0) of op_line's bytes, and that XXH64 is the reference one;
// - golden_store_lines: each case with stores gives its wanted W lines and X.
// engine_tuple_test <case> <effect_golden.txt>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <new>
#include <string>
#include <vector>

#include "astc_reuse.h"
#include "draw_tuple.h"
#include "vk_state_apply.h"

namespace mkwvk {
// (the replay keeps a state's uniform buffers' generations beside it: vk_replay.cpp)
uint64_t* ubo_gen_for(const NvnState& s) {
    static std::map<const NvnState*, std::array<uint64_t, kNvnStages>> gens;
    return gens[&s].data();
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
    bool has_q = false;
    bool has_binds = false;
    tuple::Args args;
    std::string q_ops;
    std::vector<tuple::Byte> initial, stores;
    std::deque<nvn_tex> textures;   // (the targets' texture objects, as the recorder's copies: their addresses stay)
    nvn_p_set_rt rt{};              // (the next set_rt's targets)
};

void apply(Built& b, uint32_t op, const void* record, size_t n) {
    if (!mkwvk::op_apply(b.s, op, static_cast<const uint8_t*>(record), (uint32_t)n))
        std::fprintf(stderr, "op %u is no state op\n", op), std::exit(2);
}

/// A state object's named fields (name=hex), every one not named 0 and its unused bits 0xa5: NOP_BIND_STATE's record
bool state_record(const std::vector<std::string>& w, nvn_p_bind_state& p) {
    std::map<std::string, uint64_t> f;
    for (size_t i = 2; i < w.size(); i++) {
        const size_t eq = w[i].find('=');
        if (eq == std::string::npos) return false;
        f[w[i].substr(0, eq)] = hex(w[i].substr(eq + 1));
    }
    auto take = [&](const char* name) {
        const auto it = f.find(name);
        if (it == f.end()) return (uint64_t)0;
        const uint64_t v = it->second;
        f.erase(it);
        return v;
    };
    std::memset(&p, 0xa5, sizeof p);
    // (each object built over 0xa5 in its own storage, then its bytes into the record: p.bytes is not aligned for it)
    auto object = [&]<class T>(int32_t kind, T st, auto fill) {
        std::memset(&st, 0xa5, sizeof st);
        fill(st);
        p.kind = kind;
        std::memcpy(p.bytes, &st, sizeof st);
    };
    const std::string& k = w[1];
    if (k == "blend") {
        object(0, nvn_blend_st{}, [&](nvn_blend_st& st) {
            st.target = take("target"), st.src_rgb = take("src_rgb"), st.dst_rgb = take("dst_rgb");
            st.src_a = take("src_a"), st.dst_a = take("dst_a"), st.eq_rgb = take("eq_rgb"), st.eq_a = take("eq_a");
        });
    } else if (k == "color") {
        object(1, nvn_color_st{}, [&](nvn_color_st& st) {
            st.blend_en = (uint32_t)take("blend_en"), st.logic_op = (uint32_t)take("logic_op");
            st.alpha_func = (uint32_t)take("alpha_func");
        });
    } else if (k == "chmask") {
        object(2, nvn_chmask_st{}, [&](nvn_chmask_st& st) { st.mask = (uint32_t)take("mask"); });
    } else if (k == "ms") {
        object(3, nvn_ms_st{}, [&](nvn_ms_st& st) {
            st.enable = (uint8_t)take("enable"), st.samples = (uint8_t)take("samples"), st.a2c = (uint8_t)take("a2c");
            st.a2c_dither = (uint8_t)take("a2c_dither"), st.raster_samples = (uint8_t)take("raster_samples");
            st.cov_mod = (uint8_t)take("cov_mod"), st.cov2color_en = (uint8_t)take("cov2color_en");
            st.cov2color_out = (uint8_t)take("cov2color_out"), st.sl_en = (uint8_t)take("sl_en");
            st.sl_grid = (uint8_t)take("sl_grid");
        });
    } else if (k == "poly") {
        object(4, nvn_poly_st{}, [&](nvn_poly_st& st) {
            st.cull = (uint32_t)take("cull"), st.front = (uint32_t)take("front"), st.mode = (uint32_t)take("mode");
            st.offset_en = (uint32_t)take("offset_en");
        });
    } else if (k == "ds") {
        object(5, nvn_ds_st{}, [&](nvn_ds_st& st) {
            st.dt = take("dt"), st.dw = take("dw"), st.df = take("df"), st.st = take("st"), st.sf_f = take("sf_f");
            st.sf_b = take("sf_b"), st.fail_f = take("fail_f"), st.zfail_f = take("zfail_f"), st.zpass_f = take("zpass_f");
            st.fail_b = take("fail_b"), st.zfail_b = take("zfail_b"), st.zpass_b = take("zpass_b");
        });
    } else {
        return false;
    }
    return f.empty();
}

void build(const Case& c, Built& b) {
    for (const std::string& line : c.inputs) {
        const std::vector<std::string> w = words(line, ' ');
        if (w[0] == "bind" && (w.size() == 5 || w.size() == 6)) {
            const int32_t stage = std::atoi(w[2].c_str()), slot = std::atoi(w[3].c_str());
            b.has_binds = true;
            const char k = w[1][0];
            if (k == 'u' || k == 's') {
                const nvn_p_bind_buf p{stage, slot, hex(w[4]), w.size() == 6 ? hex(w[5]) : 0};
                apply(b, k == 'u' ? NOP_BIND_UBO : NOP_BIND_SSBO, &p, sizeof p);
            } else {
                nvn_p_bind_handles p{};
                p.stage = stage, p.first = slot, p.n = 1, p.h[0] = hex(w[4]);
                apply(b, k == 't' ? NOP_BIND_TEX : k == 'i' ? NOP_BIND_IMG : NOP_BIND_SAMP, &p, sizeof p);
            }
        } else if (w[0] == "target" && w.size() == 6 && (w[1] == "d" || (w[1].size() == 2 && w[1][0] == 'c'))) {
            nvn_tex& t = b.textures.emplace_back();
            std::memset(&t, 0xa5, sizeof t);
            t.gpu = hex(w[2]), t.d.format = (int)hex(w[3]), t.d.width = (uint32_t)hex(w[4]), t.d.height = (uint32_t)hex(w[5]);
            const int i = w[1][1] - '0';
            if (w[1] == "d") b.rt.depth = &t;
            else if (i >= 0 && i < 8) b.rt.color[i] = &t;
            else std::fprintf(stderr, "FAIL: %s: bad target: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
        } else if (w[0] == "set_rt" && w.size() == 2) {
            b.rt.n = std::atoi(w[1].c_str());
            apply(b, NOP_SET_RT, &b.rt, sizeof b.rt);
            b.rt = {};
        } else if (w[0] == "state" && w.size() >= 2) {
            nvn_p_bind_state p;
            if (!state_record(w, p)) std::fprintf(stderr, "FAIL: %s: bad state: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
            apply(b, NOP_BIND_STATE, &p, sizeof p);
        } else if (w[0] == "push" && w.size() == 3 && w[2].size() % 2 == 0) {
            std::vector<uint8_t> rec(sizeof(nvn_p_push_const) + w[2].size() / 2);
            const nvn_p_push_const h{(uint32_t)hex(w[1]), (uint32_t)(w[2].size() / 2)};
            std::memcpy(rec.data(), &h, sizeof h);
            for (size_t i = 0; i < w[2].size(); i += 2) rec[sizeof h + i / 2] = (uint8_t)hex(w[2].substr(i, 2));
            apply(b, NOP_PUSH_CONST, rec.data(), rec.size());
        } else if (w[0] == "prog" && w.size() == 2) {
            b.prog = hex(w[1]);
        } else if (w[0] == "op" && w.size() == 3) {
            const std::vector<std::string> f = words(w[2], ',');
            auto at = [&](size_t i) { return i < f.size() ? hex(f[i]) : 0; };
            b.has_op = true;
            if (w[1] == "dispatch" && f.size() == 4) {
                b.args.op = 0;
                b.args.x = (uint32_t)at(0), b.args.y = (uint32_t)at(1), b.args.z = (uint32_t)at(2), b.args.indirect = at(3);
                tuple::op_line(b.s, b.args, b.prog, b.q_ops);
            } else if (w[1] == "draw" && f.size() == 9) {
                b.args.op = 1;
                b.args.count = (uint32_t)at(0), b.args.instances = (uint32_t)at(1), b.args.first = (uint32_t)at(2);
                b.args.base_vertex = (uint32_t)at(3), b.args.base_instance = (uint32_t)at(4);
                b.args.primitive = (uint32_t)at(5), b.args.index_type = (uint32_t)at(6);
                b.args.index_address = at(7), b.args.indirect = at(8);
                tuple::op_line(b.s, b.args, b.prog, b.q_ops);
            } else {
                std::fprintf(stderr, "FAIL: %s: bad op line: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
            }
        } else if (w[0] == "q" && w.size() >= 2) {
            b.has_q = true;
            if (w[1] == "barrier" && w.size() == 3) {
                tuple::q_barrier_line((uint32_t)hex(w[2]), b.q_ops);
            } else if (w[1] == "signal" && w.size() == 5) {
                tuple::q_signal_line(hex(w[2]), (uint32_t)hex(w[3]), (uint32_t)hex(w[4]), b.q_ops);
            } else if (w[1] == "wait" && w.size() == 5) {
                tuple::q_wait_line(hex(w[2]), (uint32_t)hex(w[3]), (uint32_t)hex(w[4]), b.q_ops);
            } else if (w[1] == "counter" && w.size() == 4) {
                tuple::q_counter_line((uint32_t)hex(w[2]), hex(w[3]), b.q_ops);
            } else if (w[1] == "copy" && (w.size() == 4 || w.size() == 5) && (w.size() == 4 || w[4].size() % 2 == 0)) {
                std::vector<uint8_t> bytes;
                if (w.size() == 5) {
                    bytes.reserve(w[4].size() / 2);
                    for (size_t i = 0; i < w[4].size(); i += 2) bytes.push_back((uint8_t)hex(w[4].substr(i, 2)));
                }
                tuple::q_copy_line(hex(w[2]), hex(w[3]), bytes.data(), (uint32_t)bytes.size(), b.q_ops);
            } else if (w[1] == "submit" && w.size() == 3) {
                tuple::q_submit_line(hex(w[2]), b.q_ops);
            } else if (w[1] == "end" && w.size() == 2) {
                tuple::q_end_line(b.q_ops);
            } else {
                std::fprintf(stderr, "FAIL: %s: bad q line: %s\n", c.name.c_str(), line.c_str()), std::exit(1);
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
        const int n = check(cases, [](const Built& b) { return !b.has_op && !b.has_q && b.stores.empty(); },
                            [](const Built& b, std::string& out) { tuple::state_lines(b.s, out); }, failed);
        if (n < 4) std::fprintf(stderr, "only %d state cases\n", n), failed++;
    } else if (which == "golden_dispatch_line") {
        const int n = check(cases, [](const Built& b) { return b.has_op && !b.has_q; },
                            [](const Built& b, std::string& out) { tuple::op_line(b.s, b.args, b.prog, out); }, failed);
        int dispatches = 0;
        for (const Case& c : cases) {
            Built b;
            build(c, b);
            dispatches += b.has_op && !b.has_q && b.args.op == 0;
        }
        if (n < 2 || dispatches < 1) std::fprintf(stderr, "%d op cases, %d dispatches\n", n, dispatches), failed++;
    } else if (which == "golden_dispatch_after_binds") {
        const int n = check(cases, [](const Built& b) { return b.has_op && !b.has_q && b.args.op == 0 && b.has_binds; },
                            [](const Built& b, std::string& out) { tuple::op_line(b.s, b.args, b.prog, out); }, failed);
        if (n < 2) std::fprintf(stderr, "only %d dispatch-after-binds cases\n", n), failed++;
    } else if (which == "golden_q_lines") {
        const int n = check(cases, [](const Built& b) { return b.has_q; },
                            [](const Built& b, std::string& out) { out += b.q_ops; }, failed);
        if (n < 2) std::fprintf(stderr, "only %d q_lines cases\n", n), failed++;
    } else if (which == "hash_is_xxh64_of_line") {
        // (the reference XXH64's own vectors: the empty input and "abc", seed 0)
        if (astc_reuse::xxh64(nullptr, 0, 0) != 0xef46db3751d8e999ull) std::fprintf(stderr, "XXH64(\"\")\n"), failed++;
        if (astc_reuse::xxh64((const uint8_t*)"abc", 3, 0) != 0x44bc2cf5ad770999ull)
            std::fprintf(stderr, "XXH64(\"abc\")\n"), failed++;
        int n = 0;
        for (const Case& c : cases) {
            Built b;
            build(c, b);
            if (!b.has_op || b.has_q) continue;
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
