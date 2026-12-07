// The engine port's differential harness, its NVN side (tests/engine_diff/FORMAT.txt): each case's NVN calls through
// host/nvn_native.c's own NV(...) functions (cut out of it by tests/test_engine_diff.py, which builds this with that cut:
// the nvn_effects_* functions), the records they leave applied by the replay's own state ops (gpu/vk/vk_state_apply.cpp
// op_apply), and the effect written with gpu/vk/draw_tuple.cpp: the state's B lines, each dispatch's D line, the stores'
// W lines and x0. Game-free; the cases it runs may be game-derived (they then stay on the PC that made them).
//
// nvn_effects --cases <file> --out <file>   (a summary line on stdout; exit 0, but 1 when a call returned another value
// than the case's =<hex> says the game saw, 2 for a case file it cannot read)
#include <cctype>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "draw_tuple.h"
#include "vk_state_apply.h"

extern "C" {
int nvn_effects_open(void);
void nvn_effects_reset(void);
int nvn_effects_write(uint64_t addr, const uint8_t* bytes, size_t n);
int nvn_effects_call(const char* proc, const uint64_t* x, const uint32_t* s, uint64_t* ret, char* line, size_t cap);
const uint8_t* nvn_effects_records(size_t* n);
uint64_t nvn_effects_guest(const void* p);
}

namespace mkwvk {
// (the replay keeps a state's uniform buffers' generations beside it, vk_replay.cpp: here one state, one case at a time)
uint64_t ubo_gens[kNvnStages];
uint64_t* ubo_gen_for(const NvnState&) { return ubo_gens; }
} // namespace mkwvk

namespace {

using mkwvk::NvnState;
namespace tuple = mkwvk::tuple;

struct Call {
    std::string proc;
    uint64_t x[8] = {};
    uint32_t s[8] = {};
    bool has_ret = false;   // (a trailing =<hex>: x0 at the call's return, for a call that returns a value)
    uint64_t ret = 0;
};

/// One case as read: its function, optional FPCR, memory (M), calls (N), stores (S) and x0
struct Case {
    uint64_t fn = 0, fpcr = 0, x0 = 0;
    bool has_x0 = false;
    std::vector<tuple::Byte> mem, stores;
    std::vector<std::pair<uint64_t, std::vector<uint8_t>>> blocks;   // (the M lines, for the window)
    std::vector<Call> calls;
};

[[noreturn]] void bad(const char* path, int line, const std::string& what) {
    std::fprintf(stderr, "nvn_effects: %s:%d: %s\n", path, line, what.c_str());
    std::exit(2);
}

bool is_hex(const std::string& s, size_t most) {
    if (s.empty() || s.size() > most) return false;
    for (char ch : s)
        if (!std::isxdigit((unsigned char)ch)) return false;
    return true;
}

/// A hex number's bytes, little-endian, n of them (false: not hex, or more than n bytes)
bool hex_bytes_le(const std::string& s, size_t n, uint8_t* out) {
    if (!is_hex(s, 2 * n)) return false;
    std::memset(out, 0, n);
    for (size_t i = 0; i < s.size(); i++) {
        const size_t digit = s.size() - 1 - i;   // (from the lowest)
        const char ch = (char)std::tolower((unsigned char)s[i]);
        const uint8_t v = (uint8_t)(ch <= '9' ? ch - '0' : ch - 'a' + 10);
        out[digit / 2] |= (uint8_t)(v << (4 * (digit % 2)));
    }
    return true;
}

struct Reader {
    const char* path;
    int line = 0;
    uint64_t u64(const std::string& s) const {
        if (!is_hex(s, 16)) bad(path, line, "not a hex number of 64 bits: \"" + s + "\"");
        return std::strtoull(s.c_str(), nullptr, 16);
    }
    long dec(const std::string& s, long lo, long hi) const {
        char* end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 10);
        if (s.empty() || *end || v < lo || v > hi) bad(path, line, "not a number " + std::to_string(lo) + " to " +
                                                                       std::to_string(hi) + ": \"" + s + "\"");
        return v;
    }
};

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> w;
    std::istringstream in(s);
    for (std::string x; in >> x;) w.push_back(x);
    return w;
}

std::vector<Case> read_cases(const char* path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) std::fprintf(stderr, "nvn_effects: %s does not open\n", path), std::exit(2);
    std::vector<Case> cases;
    Reader r{path};
    Case* c = nullptr;
    for (std::string text; std::getline(in, text);) {
        r.line++;
        if (!text.empty() && text.back() == '\r') text.pop_back();
        const std::vector<std::string> w = words(text);
        if (!c) {
            if (w.empty() || w[0][0] == '#') continue;
            if (w[0] != "C" || w.size() != 2) bad(path, r.line, "a case starts with C <fn>");
            cases.emplace_back();
            c = &cases.back();
            c->fn = r.u64(w[1]);
            continue;
        }
        if (w.empty()) bad(path, r.line, "an empty line inside a case");
        const std::string& k = w[0];
        if (k == "E" && w.size() == 1) {
            if (!c->has_x0) bad(path, r.line, "a case with no X line");
            c = nullptr;
        } else if (k == "R" && w.size() == 3) {
            r.dec(w[1], 0, 31), r.u64(w[2]);   // (the port side's: read for their form)
        } else if (k == "V" && w.size() == 3) {
            r.dec(w[1], 0, 31);
            if (w[2].size() != 32 || !is_hex(w[2], 32)) bad(path, r.line, "a q register is 32 hex digits");
        } else if (k == "F" && w.size() == 2) {
            c->fpcr = r.u64(w[1]);             // (the port side's: read for their form)
        } else if (k == "M" && w.size() == 3) {
            const uint64_t at = r.u64(w[1]);
            const std::string& b = w[2];
            if (b.size() % 2 || !is_hex(b, b.size())) bad(path, r.line, "M's bytes are hex pairs");
            std::vector<uint8_t> bytes(b.size() / 2);
            for (size_t i = 0; i < bytes.size(); i++) {
                bytes[i] = (uint8_t)std::strtoul(b.substr(2 * i, 2).c_str(), nullptr, 16);
                c->mem.push_back({at + i, bytes[i]});
            }
            c->blocks.emplace_back(at, std::move(bytes));
        } else if (k == "N" && w.size() >= 10) {
            Call call;
            call.proc = w[1];
            for (int i = 0; i < 8; i++) call.x[i] = r.u64(w[2 + i]);
            size_t end = w.size();
            if (w[end - 1][0] == '=') {
                if (!is_hex(w[end - 1].substr(1), 16)) bad(path, r.line, "a return value is =<hex>, 64 bits");
                call.has_ret = true, call.ret = std::strtoull(w[end - 1].c_str() + 1, nullptr, 16);
                end--;
            }
            for (size_t i = 10; i < end; i++) {
                const std::string& s = w[i];
                if (s.size() < 4 || s[0] != 'S' || s[1] < '0' || s[1] > '7' || s[2] != '=' || !is_hex(s.substr(3), 8))
                    bad(path, r.line, "a float argument is S<k>=<hex>, k 0-7, 32 bits: \"" + s + "\"");
                call.s[s[1] - '0'] = (uint32_t)std::strtoul(s.c_str() + 3, nullptr, 16);
            }
            c->calls.push_back(call);
        } else if (k == "S" && w.size() == 4) {
            const uint64_t at = r.u64(w[1]);
            const long n = r.dec(w[2], 1, 16);
            uint8_t v[16];
            if (!hex_bytes_le(w[3], (size_t)n, v)) bad(path, r.line, "a store's value wider than its size");
            for (long i = 0; i < n; i++) c->stores.push_back({at + (uint64_t)i, v[i]});
        } else if (k == "X" && w.size() == 2) {
            c->x0 = r.u64(w[1]), c->has_x0 = true;
        } else {
            bad(path, r.line, "not a line of a case: \"" + text + "\"");
        }
    }
    if (c) bad(path, r.line, "the last case has no E");
    return cases;
}

struct Counts {
    int cases = 0, skipped = 0, stopped = 0, failed = 0, dispatches = 0;
};

/// Newly recorded ops since `at` applied to s: D and Q lines appended to draws in call order
void reduce_new(NvnState& s, std::string& draws, uint64_t& prog, size_t& at, const Call& call, Counts& n) {
    size_t len = 0;
    const uint8_t* p = nvn_effects_records(&len);
    while (at < len) {
        nvn_op_hdr h;
        if (len - at < sizeof h) std::fprintf(stderr, "nvn_effects: a record cut short\n"), std::exit(1);
        std::memcpy(&h, p + at, sizeof h);
        if (h.size < sizeof h || h.size > len - at)
            std::fprintf(stderr, "nvn_effects: a record of size %u\n", h.size), std::exit(1);
        const uint8_t* a = p + at + sizeof h;
        const uint32_t avail = h.size - (uint32_t)sizeof h;
        if (h.op == NOP_BIND_PROGRAM) prog = nvn_effects_guest(mkwvk::payload<nvn_p_bind_program>(a, avail).prog);
        if (mkwvk::op_apply(s, h.op, a, avail)) {
        } else if (h.op == NOP_BEGIN) {
        } else if (h.op == NOP_END) {
            tuple::q_end_line(draws);
        } else if (h.op == NOP_DISPATCH) {
            const auto d = mkwvk::payload<nvn_p_dispatch>(a, avail);
            tuple::Args args;
            args.op = 0, args.x = (uint32_t)d.x, args.y = (uint32_t)d.y, args.z = (uint32_t)d.z;
            tuple::op_line(s, args, prog, draws);
            n.dispatches++;
        } else if (h.op == NOP_DISPATCH_INDIRECT) {
            const auto d = mkwvk::payload<nvn_p_dispatch_indirect>(a, avail);
            tuple::Args args;
            args.op = 0, args.indirect = d.addr;
            tuple::op_line(s, args, prog, draws);
            n.dispatches++;
        } else if (h.op == NOP_BARRIER) {
            const auto flags = mkwvk::payload<uint32_t>(a, avail);
            tuple::q_barrier_line(flags, draws);
        } else if (h.op == NOP_SIGNAL_EVENT) {
            const auto sig = mkwvk::payload<nvn_p_signal>(a, avail);
            tuple::q_signal_line(call.x[1], sig.value, sig.mode, draws);
        } else if (h.op == NOP_WAIT_EVENT) {
            const auto w = mkwvk::payload<nvn_p_wait_event>(a, avail);
            tuple::q_wait_line(call.x[1], w.value, w.mode, draws);
        } else if (h.op == NOP_REPORT_COUNTER) {
            const auto rc = mkwvk::payload<nvn_p_counter>(a, avail);
            tuple::q_counter_line((uint32_t)rc.type, rc.addr, draws);
        } else if (h.op == NOP_COPY_T2T) {
            const auto cp = mkwvk::payload<nvn_p_copy_tt>(a, avail);
            tuple::q_copy_line(call.x[1], call.x[4],
                               reinterpret_cast<const uint8_t*>(&cp) + offsetof(nvn_p_copy_tt, sv),
                               (uint32_t)(sizeof cp - offsetof(nvn_p_copy_tt, sv)), draws);
        } else {
            std::fprintf(stderr, "nvn_effects: a record (op %u) the harness does not reduce\n", h.op);
            std::exit(1);
        }
        at += h.size;
    }
}

void hex_line(std::string& out, const char* k, uint64_t v) {
    char b[40];
    out.append(b, (size_t)std::snprintf(b, sizeof b, "%s %" PRIx64 "\n", k, v));
}

/// One case's block
void run_case(const char* path, const Case& c, std::string& out, Counts& n) {
    n.cases++;
    hex_line(out, "C", c.fn);
    nvn_effects_reset();
    for (const auto& [at, bytes] : c.blocks)
        if (!nvn_effects_write(at, bytes.data(), bytes.size()))
            std::fprintf(stderr, "nvn_effects: %s: case %" PRIx64 ": memory at %" PRIx64 " outside the guest window\n",
                         path, c.fn, at), std::exit(2);
    NvnState s{};
    std::memset(mkwvk::ubo_gens, 0, sizeof mkwvk::ubo_gens);
    std::string draws;
    uint64_t prog = 0;   // (the program object the last BindProgram named: its guest address)
    size_t rec_at = 0;
    for (const Call& call : c.calls) {
        char line[512] = "";
        uint64_t ret = 0;
        const int r = nvn_effects_call(call.proc.c_str(), call.x, call.s, &ret, line, sizeof line);
        if (r == 1) {
            out += "unsupported " + call.proc + "\nE\n";
            n.skipped++;
            return;
        }
        if (r == 2) {
            out += "stop " + call.proc + "\n# " + line + "\nE\n";
            n.stopped++;
            return;
        }
        if (call.has_ret && ret != call.ret) {   // (the game saw another value than the real call returns)
            char b[160];
            out.append(b, (size_t)std::snprintf(b, sizeof b, "ret %s want=%" PRIx64 " got=%" PRIx64 "\nE\n",
                                                call.proc.c_str(), call.ret, ret));
            n.failed++;
            return;
        }
        if (call.proc == "BeginRecording") {
            s = NvnState{};
            std::memset(mkwvk::ubo_gens, 0, sizeof mkwvk::ubo_gens);
            draws.clear();
            prog = 0;
            rec_at = 0;
        }
        if (call.proc == "QueueSubmitCommands") tuple::q_submit_line(call.x[0], draws);
        reduce_new(s, draws, prog, rec_at, call, n);
    }
    tuple::state_lines(s, out);
    out += draws;
    tuple::store_lines(c.mem, c.stores, c.x0, out);
    out += "E\n";
}

} // namespace

int main(int argc, char** argv) {
    const char *cases_path = nullptr, *out_path = nullptr;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--cases")) cases_path = argv[i + 1];
        else if (!std::strcmp(argv[i], "--out")) out_path = argv[i + 1];
    }
    if (!cases_path || !out_path || argc != 5) {
        std::fprintf(stderr, "usage: nvn_effects --cases <file> --out <file>\n");
        return 2;
    }
    const std::vector<Case> cases = read_cases(cases_path);
    if (!nvn_effects_open()) std::fprintf(stderr, "nvn_effects: no guest window\n"), std::exit(1);
    std::FILE* f = std::fopen(out_path, "wb");
    if (!f) std::fprintf(stderr, "nvn_effects: %s does not open\n", out_path), std::exit(2);
    Counts n;
    std::string out;
    for (const Case& c : cases) {
        run_case(cases_path, c, out, n);
        if (out.size() >= (1u << 20)) std::fwrite(out.data(), 1, out.size(), f), out.clear();
    }
    std::fwrite(out.data(), 1, out.size(), f);
    if (std::fclose(f)) std::fprintf(stderr, "nvn_effects: %s not written\n", out_path), std::exit(1);
    std::printf("nvn_effects: %d cases, %d skipped (unsupported), %d stopped, %d failed, %d dispatches\n", n.cases,
                n.skipped, n.stopped, n.failed, n.dispatches);
    return n.failed ? 1 : 0;
}
