// SPDX-License-Identifier: GPL-3.0-or-later
// What a vertex stage reads from the storage blocks of an INSTANCED draw, found from the stage's own SPIR-V and not from the blocks' sizes: the instance table (a word, or a
// record of 16 bytes, an instance) whose value picks the instance's RECORD in another block (a stride of 272, 288 or 256 bytes in the programs seen), the record's fields the stage
// reads (their offsets and widths), and the words every instance reads alike (a clock). Nothing of Vulkan here: the words of the constant blocks and of the storage blocks come
// through functions, so the run-time census (vk_rt_emit.cpp) and the tests (tests/test_rt_emit.cpp) give them in their own way.
//
// How. The stage computes every address with 32-bit integer arithmetic (an instance number, a descriptor word of the driver's constant block, the table's value, a record's stride
// and field offsets, shifts and masks). The reader runs those instructions, and only those, over the entry function in the module's order (every block, whichever way a branch
// goes: an address does not depend on a branch; a value that does is unknown), and writes down each load from a storage block with the address it computed. A load's value is tagged
// by what it depends on: the instance (the table's word), the table's value (a record's word), or neither (a clock). Run for instance 0 and 1 and for a table value of 0 and 1, the
// addresses differ by the table's stride and the record's stride, and by nothing else: the layout is the stage's own, whatever the program.
//
// The same run, with the real blocks, gives the words the stage reads for a given instance (Vertex::instance), so a record's place and fields are read as the stage reads them.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "rt_roles_lift.h"

namespace mkwvk::rt_emit_records {

namespace rl = rt_roles_spirv::detail;

enum Tag : uint8_t { kInstance = 1, kTable = 2, kRecord = 4 };   // (what a value depends on)

/// One load from a storage block, as the stage's addresses give it: `byte` from the buffer's start (as the descriptor's address plus the aligned part)
struct Access {
    uint32_t ssbo = 0, width = 4;   // (the storage block, bytes read: 4 or 16)
    uint64_t byte = 0;
    uint8_t tags = 0;               // (of the address)
    bool known = false;             // (the address was computed)
    uint32_t value[4]{};
};
/// What one run of the stage's address arithmetic read
struct Trace {
    std::vector<Access> accesses;
    std::set<std::pair<uint32_t, uint32_t>> words;   // (constant block, word) read
};

/// What the runs are given: a word of a constant block, and the storage block's bytes (`tags`: what the address depends on; false: not readable)
struct Env {
    std::function<bool(uint32_t block, uint32_t word, uint32_t* bits)> cbuf;
    std::function<bool(uint32_t ssbo, uint64_t byte, uint32_t width, uint8_t tags, uint32_t* out)> storage;
};

struct Field {
    uint32_t ssbo = 0, off = 0, width = 4;   // (from the record's start)
    bool operator<(const Field& o) const { return ssbo != o.ssbo ? ssbo < o.ssbo : off != o.off ? off < o.off : width < o.width; }
    bool operator==(const Field& o) const { return ssbo == o.ssbo && off == o.off && width == o.width; }
};
struct DrawWord {
    uint32_t ssbo = 0, byte = 0, width = 4;   // (a read no instance changes: a clock)
    bool operator<(const DrawWord& o) const { return ssbo != o.ssbo ? ssbo < o.ssbo : byte != o.byte ? byte < o.byte : width < o.width; }
    bool operator==(const DrawWord& o) const { return ssbo == o.ssbo && byte == o.byte && width == o.width; }
};

/// The stage's layout, found once for a program
struct Map {
    bool ok = false;                 // (an instance table and a record were found, and the strides agree)
    const char* why = "not read";
    uint32_t table_ssbo = 0, table_off = 0, table_stride = 0;   // (the table: byte of instance 0's word, bytes from one instance's to the next's)
    uint32_t record_ssbo = 0, record_stride = 0;                // (the record block; bytes from one record to the next: the table's value times it)
    std::vector<Field> fields;       // (what the stage reads of a record, by offset)
    std::vector<DrawWord> draw;      // (what it reads that no instance changes)
    std::set<std::pair<uint32_t, uint32_t>> words;   // (the constant words it reads)

    /// A particle system's draw: every instance is a record of per-instance state, and the stage reads a word that is the same for all (a clock: it ages the record). Told by what the
    /// stage reads, no program's name
    bool particle() const { return ok && !draw.empty(); }
    /// The constant block whose words 0..2, 4..6, 8..10 and 12..14 the stage reads (a matrix of the draw, columns at 0, 4, 8 and the translation at 12), or -1
    int matrix_block() const {
        for (uint32_t b = 0; b < 32; b++) {
            bool all = true;
            for (const uint32_t w : {0u, 1u, 2u, 4u, 5u, 6u, 8u, 9u, 10u, 12u, 13u, 14u}) all = all && words.count({b, w}) != 0;
            if (all) return static_cast<int>(b);
        }
        return -1;
    }
};

/// A value the reader holds: up to four words (a vector load, or a pair from OpIAddCarry), known or not, and what it depends on
struct Val {
    uint32_t w[4]{};
    bool known = false;
    uint8_t tags = 0;
};

/// A vertex stage, read: the module and the layout of its instance records
class Vertex {
public:
    explicit Vertex(std::vector<uint32_t> code) : code_(std::move(code)) {
        if (rt_roles_spirv::detail::read_module(code_.data(), code_.size(), mod_) != rt_roles_spirv::Reason::kFound || mod_.model != 0) {
            map_.why = "not a vertex stage";
            return;
        }
        for (uint32_t i = 0; i < mod_.at.size(); i++)
            if (mod_.op(i) == rl::rd::OpFunction && mod_.a(i)[2] == mod_.entry) first_ = i, found_ = true;
        if (!found_) {
            map_.why = "no entry function";
            return;
        }
        analyse();
    }
    const Map& map() const { return map_; }
    bool read() const { return found_; }

    /// The loads the stage makes for instance `instance` (the in-draw number) of a draw whose first instance is `base`, with `env`'s words. false: the module was not read
    bool run(const Env& env, uint32_t instance, uint32_t base, Trace& out) const {
        out = {};
        if (!found_) return false;
        std::unordered_map<uint32_t, Val> v;
        std::unordered_map<uint32_t, Chain> chains;
        for (uint32_t i = first_; i < mod_.at.size() && mod_.op(i) != rl::rd::OpFunctionEnd; i++) step(i, env, instance, base, v, chains, out);
        return true;
    }

private:
    struct Chain {
        bool uniform = false, storage = false, known = false;
        uint32_t block = 0, element = 0, comp = ~0u, lanes = 1;
        uint8_t tags = 0;
    };

    std::vector<uint32_t> code_;
    rl::Mod mod_;
    uint32_t first_ = 0;
    bool found_ = false;
    Map map_;

    static bool number_after(const std::string& s, const char* prefix, uint32_t* n) {
        const size_t len = std::strlen(prefix);
        if (s.compare(0, len, prefix) != 0 || s.size() == len) return false;
        uint32_t x = 0;
        for (size_t i = len; i < s.size(); i++) {
            if (s[i] < '0' || s[i] > '9') return false;
            x = x * 10 + static_cast<uint32_t>(s[i] - '0');
        }
        *n = x;
        return true;
    }
    /// The lanes of the array element a block's variable is made of (u32 / f32: 1, v2: 2, v4: 4), 0 when the variable is not a struct of one array
    uint32_t lanes_of_var(uint32_t var) const {
        const uint32_t* v = mod_.is(var, rl::rd::OpVariable);
        if (!v) return 0;
        const uint32_t* ptr = mod_.is(v[1], rl::rd::OpTypePointer);
        const uint32_t* st = ptr ? mod_.is(ptr[3], rl::rd::OpTypeStruct) : nullptr;
        if (!st || mod_.len(static_cast<uint32_t>(mod_.def_of(ptr[3]))) < 3) return 0;
        const uint32_t* arr = mod_.is(st[2], rl::rd::OpTypeArray);
        if (!arr) arr = mod_.is(st[2], rl::rd::OpTypeRuntimeArray);
        if (!arr) return 0;
        return std::max<uint32_t>(1, mod_.lanes(arr[2]));
    }
    Val constant(uint32_t id) const {
        Val r;
        const auto k = mod_.value.find(id);
        if (k != mod_.value.end()) r.w[0] = k->second, r.known = true;
        return r;
    }
    Val get(const std::unordered_map<uint32_t, Val>& v, uint32_t id) const {
        const auto k = v.find(id);
        return k != v.end() ? k->second : constant(id);
    }

    void step(uint32_t i, const Env& env, uint32_t instance, uint32_t base, std::unordered_map<uint32_t, Val>& v, std::unordered_map<uint32_t, Chain>& chains, Trace& out) const {
        const uint32_t code = mod_.op(i), n = mod_.len(i);
        const uint32_t* a = mod_.a(i);
        if (code == rl::rd::OpAccessChain || code == rl::rd::OpInBoundsAccessChain) {
            if (n < 6) return;
            const uint32_t* var = mod_.is(a[3], rl::rd::OpVariable);
            Chain c;
            if (var) {
                const std::string name = mod_.name_of(a[3]);
                c.uniform = var[3] == rl::kUniform && number_after(name, "c", &c.block);
                c.storage = var[3] == rl::kStorage && number_after(name, "ssbo", &c.block);
                c.lanes = lanes_of_var(a[3]);
            }
            if (!(c.uniform || c.storage) || !c.lanes) return void(chains[a[2]] = c);
            const Val member = get(v, a[4]), element = get(v, a[5]);
            c.known = member.known && member.w[0] == 0 && element.known;
            c.element = element.w[0], c.tags = element.tags;
            if (n > 6) {
                const Val comp = get(v, a[6]);
                c.known = c.known && comp.known;
                c.comp = comp.w[0];
            }
            return void(chains[a[2]] = c);
        }
        Val r;
        const auto arg = [&](uint32_t k) { return get(v, a[k]); };
        const auto both = [&](uint32_t x, uint32_t y) {
            const Val p = arg(x), q = arg(y);
            r.known = p.known && q.known, r.tags = p.tags | q.tags;
            return std::make_pair(p, q);
        };
        switch (code) {
        case rl::rd::OpLoad: {
            const auto c = chains.find(a[3]);
            if (c != chains.end()) {
                const Chain& ch = c->second;
                const uint32_t want = ch.comp != ~0u ? 1u : ch.lanes;
                if (ch.uniform) {
                    r.tags = 0;
                    r.known = ch.known;
                    for (uint32_t k = 0; k < want && r.known; k++) {
                        const uint32_t word = ch.element * ch.lanes + (ch.comp != ~0u ? ch.comp : k);
                        out.words.insert({ch.block, word});
                        r.known = env.cbuf && env.cbuf(ch.block, word, &r.w[k]);
                    }
                } else if (ch.storage) {
                    Access ac;
                    ac.ssbo = ch.block, ac.width = want * 4, ac.tags = ch.tags, ac.known = ch.known;
                    ac.byte = static_cast<uint64_t>(ch.element) * ch.lanes * 4 + (ch.comp != ~0u ? ch.comp * 4ull : 0ull);
                    r.tags = (ch.tags & kTable) ? kRecord : (ch.tags & kInstance) ? kTable : 0;   // (the table's word is an index; a record's word is data)
                    r.known = ch.known && env.storage && env.storage(ac.ssbo, ac.byte, ac.width, ac.tags, ac.value);
                    if (r.known) std::memcpy(r.w, ac.value, 4 * want);
                    out.accesses.push_back(ac);
                }
                break;
            }
            // (a builtin: the instance's number, in the draw and as the API counts it)
            const uint32_t* var = mod_.is(a[3], rl::rd::OpVariable);
            const auto b = mod_.builtin.find(a[3]);
            if (var && var[3] == rl::kInput && b != mod_.builtin.end() && (b->second == 43 || b->second == 4425)) {
                r.known = true, r.w[0] = b->second == 43 ? base + instance : base;
                if (b->second == 43) r.tags = kInstance;
            }
            break;
        }
        case rl::OpIAdd: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] + q.w[0]; break; }
        case rl::OpISub: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] - q.w[0]; break; }
        case rl::OpIMul: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] * q.w[0]; break; }
        case rl::OpShiftLeftLogical: { auto [p, q] = both(3, 4); r.w[0] = q.w[0] >= 32 ? 0u : p.w[0] << q.w[0]; break; }
        case rl::OpShiftRightLogical: { auto [p, q] = both(3, 4); r.w[0] = q.w[0] >= 32 ? 0u : p.w[0] >> q.w[0]; break; }
        case rl::OpBitwiseAnd: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] & q.w[0]; break; }
        case rl::OpBitwiseOr: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] | q.w[0]; break; }
        case rl::OpBitwiseXor: { auto [p, q] = both(3, 4); r.w[0] = p.w[0] ^ q.w[0]; break; }
        case rl::OpBitFieldUExtract: {
            const Val p = arg(3), o = arg(4), c = arg(5);
            r.known = p.known && o.known && c.known && o.w[0] < 32 && c.w[0] <= 32, r.tags = p.tags;
            if (r.known) r.w[0] = c.w[0] == 0 ? 0u : (p.w[0] >> o.w[0]) & (c.w[0] >= 32 ? 0xffffffffu : (1u << c.w[0]) - 1u);
            break;
        }
        case 149: {   // (OpIAddCarry: the sum, and 1 where it wrapped)
            auto [p, q] = both(3, 4);
            r.w[0] = p.w[0] + q.w[0], r.w[1] = r.w[0] < p.w[0] ? 1u : 0u;
            break;
        }
        case rl::rd::OpCompositeExtract: {
            const Val p = arg(3);
            r.known = p.known && n == 5 && a[4] < 4, r.tags = p.tags;
            if (r.known) r.w[0] = p.w[a[4]];
            break;
        }
        case rl::OpBitcast: case rl::rd::OpCopyObject: case 113: case 114: r = arg(3); break;   // (UConvert, SConvert between 32-bit words: the value as it is)
        default: return;
        }
        v[a[2]] = r;
    }

    /// Runs for instance 0 and 1 and for a table value of 0 and 1 and reads the layout off the addresses
    void analyse() {
        const auto make = [&](uint32_t instance, uint32_t table_value, Trace& t) {
            Env env;
            env.cbuf = [](uint32_t, uint32_t, uint32_t* bits) { return *bits = 0x40000000u, true; };   // (every descriptor word aligned: the stage's own subtraction takes it off again)
            env.storage = [&](uint32_t, uint64_t, uint32_t, uint8_t tags, uint32_t* out) {
                for (int k = 0; k < 4; k++) out[k] = (tags & kInstance) && k == 0 ? table_value : 0u;
                return true;
            };
            return run(env, instance, 0, t);
        };
        Trace a, b, c;
        if (!make(0, 0, a) || !make(1, 0, b) || !make(0, 1, c)) return void(map_.why = "not run");
        if (a.accesses.size() != b.accesses.size() || a.accesses.size() != c.accesses.size()) return void(map_.why = "the runs disagree");
        map_.words = a.words;
        bool table = false, record = false;
        for (size_t k = 0; k < a.accesses.size(); k++) {
            const Access &x = a.accesses[k], &y = b.accesses[k], &z = c.accesses[k];
            if (!x.known) continue;
            if (x.ssbo != y.ssbo || x.ssbo != z.ssbo || x.width != y.width || x.width != z.width) return void(map_.why = "the runs disagree");
            if (x.tags == kInstance) {
                const uint32_t stride = static_cast<uint32_t>(y.byte - x.byte);
                if (table && (map_.table_ssbo != x.ssbo || map_.table_stride != stride || map_.table_off != x.byte)) return void(map_.why = "two instance tables");
                table = true, map_.table_ssbo = x.ssbo, map_.table_off = static_cast<uint32_t>(x.byte), map_.table_stride = stride;
            } else if (x.tags & (kInstance | kTable | kRecord)) {
                const uint32_t stride = static_cast<uint32_t>(z.byte - x.byte);
                if (!stride) continue;   // (an address that does not follow the table's value: not a record's)
                if (record && (map_.record_ssbo != x.ssbo || map_.record_stride != stride)) return void(map_.why = "records of two strides");
                record = true, map_.record_ssbo = x.ssbo, map_.record_stride = stride;
                map_.fields.push_back({x.ssbo, static_cast<uint32_t>(x.byte), x.width});
            } else {
                map_.draw.push_back({x.ssbo, static_cast<uint32_t>(x.byte), x.width});
            }
        }
        std::sort(map_.fields.begin(), map_.fields.end());
        map_.fields.erase(std::unique(map_.fields.begin(), map_.fields.end()), map_.fields.end());
        std::sort(map_.draw.begin(), map_.draw.end());
        map_.draw.erase(std::unique(map_.draw.begin(), map_.draw.end()), map_.draw.end());
        if (!table) return void(map_.why = "no instance table");
        if (!record) return void(map_.why = "no record");
        map_.ok = true, map_.why = "";
    }
};

/// What a program's instances are told as: the map in words, for the log's head line
inline std::string describe(const Map& m) {
    char b[192];
    std::string s;
    std::snprintf(b, sizeof b, "table ssbo%u (%u B an instance, from +%u) -> records ssbo%u (%u B)", m.table_ssbo, m.table_stride, m.table_off, m.record_ssbo, m.record_stride);
    s = b;
    s += ", reads";
    for (const Field& f : m.fields) std::snprintf(b, sizeof b, " +%u/%u", f.off, f.width), s += b;
    if (!m.draw.empty()) {
        s += "; the same for all:";
        for (const DrawWord& d : m.draw) std::snprintf(b, sizeof b, " ssbo%u+%u/%u", d.ssbo, d.byte, d.width), s += b;
    }
    if (m.matrix_block() >= 0) std::snprintf(b, sizeof b, "; matrix c%d", m.matrix_block()), s += b;
    return s;
}


inline float as_float(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, 4);
    return f;
}

/// Where an instance of a particle system is, as the vertex stage composes it for the programs read (the stage's own arithmetic on its own reads; not a general decoding): the record's
/// position (the first 16-byte field of it, or for the layout with a rotation in the record the first from +64 on) through the draw's matrix `M` (a constant block whose columns the stage
/// reads at words 0, 4, 8 and 12: `M p + t`), or through the three 16-byte rows the record has at +16, +32 and +48 plus the translation the stage reads at words 12 to 14 of a block.
/// `how` says which. false: the layout is neither
inline bool place_of(const Map& m, const Env& env, const uint8_t* rec, size_t bytes, float out[3], std::string* how, float* origin = nullptr) {   // (origin: where the record's own matrix puts a particle at its local origin: the emitter's place)
    const auto field = [&](uint32_t off, uint32_t lane) {
        uint32_t u = 0;
        if (off + lane * 4 + 4 <= bytes) std::memcpy(&u, rec + off + lane * 4, 4);
        return as_float(u);
    };
    const auto word = [&](int block, uint32_t w) {
        uint32_t u = 0;
        return env.cbuf && env.cbuf(static_cast<uint32_t>(block), w, &u) ? as_float(u) : 0.0f;
    };
    const auto has16 = [&](uint32_t off) {
        for (const Field& f : m.fields)
            if (f.ssbo == m.record_ssbo && f.off == off && f.width == 16) return true;
        return false;
    };
    const bool rows = has16(16) && has16(32) && has16(48);
    int pos = -1;
    for (const Field& f : m.fields)
        if (f.ssbo == m.record_ssbo && f.width == 16 && (!rows || f.off >= 64)) {
            pos = static_cast<int>(f.off);
            break;
        }
    if (pos < 0) return false;
    const float p[3] = {field(static_cast<uint32_t>(pos), 0), field(static_cast<uint32_t>(pos), 1), field(static_cast<uint32_t>(pos), 2)};
    const int block = m.matrix_block();
    if (block >= 0 && !rows) {
        for (uint32_t r = 0; r < 3; r++) out[r] = word(block, r) * p[0] + word(block, 4 + r) * p[1] + word(block, 8 + r) * p[2] + word(block, 12 + r);
        if (origin)
            for (uint32_t r = 0; r < 3; r++) origin[r] = word(block, 12 + r);
        if (how) *how = "c" + std::to_string(block) + " matrix times the position at +" + std::to_string(pos);
        return true;
    }
    int t = -1;
    for (uint32_t b = 0; b < 32 && rows; b++)
        if (m.words.count({b, 12}) && m.words.count({b, 13}) && m.words.count({b, 14})) t = static_cast<int>(b);
    if (!rows) return false;
    // (the three rows are a 4x3 matrix: their fourth words are the translation, as the torch's and the stick's records have them (play-1117-154616); a block that has words 12 to 14 read adds its own)
    for (uint32_t r = 0; r < 3; r++)
        out[r] = field(16 * (r + 1), 0) * p[0] + field(16 * (r + 1), 1) * p[1] + field(16 * (r + 1), 2) * p[2] + (t >= 0 ? word(t, 12 + r) : field(16 * (r + 1), 3));
    if (origin)
        for (uint32_t r = 0; r < 3; r++) origin[r] = t >= 0 ? word(t, 12 + r) : field(16 * (r + 1), 3);
    if (how)
        *how = t >= 0 ? "the rows at +16 +32 +48 times the position at +" + std::to_string(pos) + ", plus c" + std::to_string(t) + " words 12-14"
                      : "the rows at +16 +32 +48 (a 4x3 matrix, translation in their fourth words) times the position at +" + std::to_string(pos);
    return true;
}

}   // namespace mkwvk::rt_emit_records
