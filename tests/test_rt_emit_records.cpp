// rt_emit_records.h on a vertex module made here (nothing of the game's): a stage that takes an instance's record out of storage blocks the way the particle programs' do
// (an instance table of 16 bytes an instance whose first word picks a 272-byte record in another block, addresses made from the driver bank's descriptor words with the stage's own
// `base + offset - (base & ~15)` arithmetic, a word the same for every instance, a draw matrix in a constant block) must give back its layout from its reads alone, and the same
// run with real blocks must give the words and the place of a given instance. A stage with no table, one whose records have two strides and a module that is not a vertex stage
// are refused with their reason.
//   clang++ -std=c++20 -Wall -Wextra -Werror -I../gpu/vk test_rt_emit_records.cpp -o test_rt_emit_records && test_rt_emit_records
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "rt_emit_near.h"
#include "rt_emit_records.h"

namespace rr = mkwvk::rt_emit_records;
namespace ne = mkwvk::rt_emit;

namespace {
int failures = 0;
#define CHECK(what, cond)                                                       \
    do {                                                                        \
        if (!(cond)) {                                                          \
            std::printf("FAIL: %s\n", what);                                    \
            failures++;                                                         \
        }                                                                       \
    } while (0)

enum : uint32_t {
    OpName = 5, OpMemoryModel = 14, OpEntryPoint = 15, OpCapability = 17, OpTypeVoid = 19, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeRuntimeArray = 29,
    OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpAccessChain = 65,
    OpDecorate = 71, OpIAdd = 128, OpISub = 130, OpIMul = 132, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseAnd = 199, OpLabel = 248, OpReturn = 253,
};
constexpr uint32_t kInput = 1, kUniform = 2, kStorage = 12;

/// A vertex module being written: the instance's number from two builtins, the stage's address arithmetic, loads from the blocks
struct Module {
    std::vector<uint32_t> names, decor, decl, body;
    uint32_t next = 1;
    std::map<uint32_t, uint32_t> consts;
    uint32_t t_void, t_fn, t_u32, t_f32, t_v4, p_in, p_u_u32, p_u_f32, p_s_u32, p_s_v4, main;
    uint32_t c0, c14, in_instance, in_base;
    uint32_t ssbo_u[3], ssbo_v[3];

    uint32_t id() { return next++; }
    static void put(std::vector<uint32_t>& w, uint32_t code, const std::vector<uint32_t>& o) {
        w.push_back(static_cast<uint32_t>(o.size() + 1) << 16 | code);
        w.insert(w.end(), o.begin(), o.end());
    }
    static std::vector<uint32_t> text(const std::string& s) {
        std::vector<uint32_t> o;
        for (size_t i = 0; i <= s.size(); i += 4) {
            uint32_t w = 0;
            for (size_t k = 0; k < 4 && i + k < s.size(); k++) w |= static_cast<uint32_t>(static_cast<unsigned char>(s[i + k])) << (8 * k);
            o.push_back(w);
        }
        return o;
    }
    void name(uint32_t target, const std::string& s) {
        std::vector<uint32_t> o{target};
        for (const uint32_t w : text(s)) o.push_back(w);
        put(names, OpName, o);
    }
    uint32_t u(uint32_t v) {
        const auto k = consts.find(v);
        if (k != consts.end()) return k->second;
        const uint32_t r = id();
        put(decl, OpConstant, {t_u32, r, v});
        return consts[v] = r;
    }
    uint32_t ptr(uint32_t sc, uint32_t to) {
        const uint32_t r = id();
        put(decl, OpTypePointer, {r, sc, to});
        return r;
    }
    /// a block variable: a struct of one (runtime) array of `elem`, in storage class `sc`, named
    uint32_t block(uint32_t sc, uint32_t elem, const std::string& n) {
        const uint32_t arr = id(), st = id(), p = ptr(sc, st), v = id();
        put(decl, OpTypeRuntimeArray, {arr, elem});
        put(decl, OpTypeStruct, {st, arr});
        put(decl, OpVariable, {p, v, sc});
        name(v, n);
        return v;
    }
    uint32_t op(uint32_t code, uint32_t a, uint32_t b) {
        const uint32_t r = id();
        put(body, code, {t_u32, r, a, b});
        return r;
    }
    uint32_t chain(uint32_t ptr_type, uint32_t var, uint32_t index) {
        const uint32_t r = id();
        put(body, OpAccessChain, {ptr_type, r, var, u(0), index});
        return r;
    }
    uint32_t load(uint32_t type, uint32_t from) {
        const uint32_t r = id();
        put(body, OpLoad, {type, r, from});
        return r;
    }
    /// ssbo[`k`].u32[ (`base_word` + `offset`) - (`base_word` & ~15) >> `shift` ]: the stage's way to a word of a storage block (the base: word `base` of c0)
    uint32_t word(uint32_t k, uint32_t base, uint32_t offset, bool vec) {
        const uint32_t b = load(t_u32, chain(p_u_u32, c0, u(base)));
        const uint32_t aligned = op(OpBitwiseAnd, b, u(0xfffffff0u));
        const uint32_t at = op(OpISub, op(OpIAdd, b, offset), aligned);
        const uint32_t idx = op(OpShiftRightLogical, at, u(vec ? 4 : 2));
        return load(vec ? t_v4 : t_u32, chain(vec ? p_s_v4 : p_s_u32, vec ? ssbo_v[k] : ssbo_u[k], idx));
    }

    /// stride: the record's stride in the stage; with_table false: no instance table (the record index is a constant); with_clock: a word no instance changes; matrix: reads of c14's columns
    std::vector<uint32_t> make(uint32_t stride, bool with_table, bool with_clock, bool matrix, bool second_stride = false) {
        t_void = id(), t_fn = id(), t_u32 = id(), t_f32 = id(), t_v4 = id(), main = id();
        put(decl, OpTypeVoid, {t_void});
        put(decl, OpTypeFunction, {t_fn, t_void});
        put(decl, OpTypeInt, {t_u32, 32, 0});
        put(decl, OpTypeFloat, {t_f32, 32});
        put(decl, OpTypeVector, {t_v4, t_u32, 4});
        p_in = ptr(kInput, t_u32), p_u_u32 = ptr(kUniform, t_u32), p_u_f32 = ptr(kUniform, t_f32), p_s_u32 = ptr(kStorage, t_u32), p_s_v4 = ptr(kStorage, t_v4);
        in_instance = id(), in_base = id();
        put(decl, OpVariable, {p_in, in_instance, kInput});
        put(decl, OpVariable, {p_in, in_base, kInput});
        put(decor, OpDecorate, {in_instance, 11, 43});
        put(decor, OpDecorate, {in_base, 11, 4425});
        c0 = block(kUniform, t_u32, "c0");
        c14 = block(kUniform, t_f32, "c14");
        for (int k = 0; k < 3; k++) ssbo_u[k] = block(kStorage, t_u32, "ssbo" + std::to_string(k));
        for (int k = 0; k < 3; k++) ssbo_v[k] = block(kStorage, t_v4, "ssbo" + std::to_string(k));
        const uint32_t label = id();
        put(body, OpFunction, {t_void, main, 0, t_fn});
        put(body, OpLabel, {label});
        uint32_t index;
        if (with_table) {
            const uint32_t inst = op(OpISub, load(t_u32, in_instance), load(t_u32, in_base));
            const uint32_t at = op(OpIAdd, op(OpShiftLeftLogical, inst, u(4)), load(t_u32, chain(p_u_u32, c0, u(128))));
            const uint32_t base = load(t_u32, chain(p_u_u32, c0, u(128)));
            index = load(t_u32, chain(p_s_u32, ssbo_u[2], op(OpShiftRightLogical, op(OpISub, at, op(OpBitwiseAnd, base, u(0xfffffff0u))), u(2))));
        } else {
            index = u(5);
        }
        const uint32_t off = op(OpIMul, index, u(stride));
        word(1, 124, op(OpIAdd, off, u(252)), false);
        word(1, 124, op(OpIAdd, off, u(128)), true);
        if (second_stride) word(1, 124, op(OpIAdd, op(OpIMul, index, u(stride + 16)), u(8)), false);
        if (with_clock) word(0, 120, u(112), false);
        if (matrix)
            for (const uint32_t w : {0u, 1u, 2u, 4u, 5u, 6u, 8u, 9u, 10u, 12u, 13u, 14u}) load(t_f32, chain(p_u_f32, c14, u(w)));
        put(body, OpReturn, {});
        put(body, OpFunctionEnd, {});
        std::vector<uint32_t> m = {0x07230203u, 0x00010000u, 0, next, 0};
        put(m, OpCapability, {1});
        put(m, OpMemoryModel, {0, 1});
        std::vector<uint32_t> ep{0, main};
        for (const uint32_t w : text("main")) ep.push_back(w);
        put(m, OpEntryPoint, ep);
        m.insert(m.end(), names.begin(), names.end());
        m.insert(m.end(), decor.begin(), decor.end());
        m.insert(m.end(), decl.begin(), decl.end());
        m.insert(m.end(), body.begin(), body.end());
        return m;
    }
};

float bits_f(uint32_t b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
uint32_t f_bits(float f) {
    uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}
}  // namespace

int main() {
    // the layout from the stage's own reads
    {
        Module m;
        rr::Vertex v(m.make(272, true, true, true));
        const rr::Map& map = v.map();
        CHECK("the stage is read", v.read() && map.ok && std::string(map.why).empty());
        CHECK("the instance table: ssbo2, 16 bytes an instance, from 0", map.table_ssbo == 2 && map.table_stride == 16 && map.table_off == 0);
        CHECK("the records: ssbo1, 272 bytes", map.record_ssbo == 1 && map.record_stride == 272);
        CHECK("the record's reads: a vector at +128 and a word at +252", map.fields.size() == 2 && map.fields[0].off == 128 && map.fields[0].width == 16 && map.fields[1].off == 252 && map.fields[1].width == 4);
        CHECK("a word no instance changes: ssbo0 +112", map.draw.size() == 1 && map.draw[0].ssbo == 0 && map.draw[0].byte == 112 && map.draw[0].width == 4);
        CHECK("records and a clock make a particle system's draw", map.particle());
        CHECK("the draw's matrix is the constant block 14", map.matrix_block() == 14);
        const std::string text = rr::describe(map);
        CHECK("the layout in words", text.find("table ssbo2 (16 B an instance, from +0) -> records ssbo1 (272 B)") == 0 && text.find("+128/16 +252/4") != std::string::npos &&
                                         text.find("ssbo0+112/4") != std::string::npos && text.find("matrix c14") != std::string::npos);
    }
    // another stride, no clock, no matrix: records, not a particle system
    {
        Module m;
        rr::Vertex v(m.make(288, true, false, false));
        CHECK("a stride of 288 is read as it is", v.map().ok && v.map().record_stride == 288 && !v.map().particle() && v.map().matrix_block() < 0);
    }
    // the refusals
    {
        Module a;
        rr::Vertex none(a.make(272, false, true, false));
        CHECK("no instance table: refused, with its reason", !none.map().ok && std::string(none.map().why) == "no instance table" && !none.map().particle());
        Module b;
        rr::Vertex two(b.make(272, true, false, false, true));
        CHECK("records of two strides: refused", !two.map().ok && std::string(two.map().why) == "records of two strides");
        rr::Vertex junk(std::vector<uint32_t>{1, 2, 3, 4, 5, 6, 7});
        CHECK("not SPIR-V: not read", !junk.read() && !junk.map().ok);
    }
    // the same run with real blocks: the instance's table word, its record's place and fields, as the stage reads them
    {
        Module m;
        rr::Vertex v(m.make(272, true, true, true));
        std::map<uint64_t, uint32_t> memory;   // (byte address -> word)
        const uint64_t base0 = 0x1008, base1 = 0x20000, base2 = 0x30000;   // (the clock block at an address that is not 16-aligned: the stage's subtraction takes the 8 off)
        const auto put = [&](uint64_t at, uint32_t w) { memory[at] = w; };
        put(base2 + 0, 3), put(base2 + 16, 7), put(base2 + 32, 2);   // (instances 0, 1, 2 pick records 3, 7, 2)
        put(base0 + 112, f_bits(42.5f));
        const float pos[3] = {1.0f, 2.0f, 3.0f};
        for (int k = 0; k < 3; k++) put(base1 + 7 * 272 + 128 + 4 * static_cast<uint64_t>(k), f_bits(pos[k]));
        put(base1 + 7 * 272 + 252, f_bits(9.5f));
        rr::Env env;
        env.cbuf = [&](uint32_t block, uint32_t word, uint32_t* bits) {
            if (block == 0) {
                const uint64_t a = word == 120 ? base0 : word == 124 ? base1 : word == 128 ? base2 : 0;
                *bits = static_cast<uint32_t>(a);
                return true;
            }
            if (block == 14) {   // (a matrix: x axis scaled by 2, translation 10, 20, 30)
                const float m14[16] = {2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 10, 20, 30, 1};
                *bits = f_bits(m14[word]);
                return word < 16;
            }
            return false;
        };
        env.storage = [&](uint32_t ssbo, uint64_t byte, uint32_t width, uint8_t, uint32_t* out) {
            const uint64_t a = ssbo == 0 ? base0 : ssbo == 1 ? base1 : base2, real = (a & ~15ull) + byte;
            for (uint32_t k = 0; k < width / 4; k++) {
                const auto it = memory.find(real + 4ull * k);
                out[k] = it == memory.end() ? 0u : it->second;
            }
            return true;
        };
        rr::Trace t;
        CHECK("it runs", v.run(env, 1, 0, t));
        const rr::Access* table = nullptr;
        const rr::Access* clock = nullptr;
        for (const auto& a : t.accesses) {
            if (a.tags == rr::kInstance && !table) table = &a;
            if (a.tags == 0 && !clock) clock = &a;
        }
        CHECK("instance 1's table word is record 7", table && table->known && table->value[0] == 7 && table->ssbo == 2);
        CHECK("the clock is read", clock && clock->known && bits_f(clock->value[0]) == 42.5f && clock->ssbo == 0);
        uint32_t record_reads = 0;
        for (const auto& a : t.accesses)
            if (a.tags & rr::kTable) record_reads++;
        CHECK("the record's two reads follow the table's value", record_reads == 2);
        // base instance: the stage subtracts it from the builtin, so the in-draw number picks the same entry
        rr::Trace shifted;
        v.run(env, 1, 100, shifted);
        const rr::Access* t2 = nullptr;
        for (const auto& a : shifted.accesses)
            if (a.tags == rr::kInstance && !t2) t2 = &a;
        CHECK("a draw that starts at instance 100: the in-draw instance 1 reads the same word", t2 && t2->byte == table->byte && t2->value[0] == 7);
        // the record's bytes and the place
        uint8_t rec[272];
        for (uint32_t k = 0; k < 272 / 4; k++) {
            const auto it = memory.find(base1 + 7 * 272 + 4ull * k);
            const uint32_t w = it == memory.end() ? 0u : it->second;
            std::memcpy(rec + 4 * k, &w, 4);
        }
        float place[3];
        std::string how;
        CHECK("the place is the matrix times the position", rr::place_of(v.map(), env, rec, sizeof rec, place, &how) && std::fabs(place[0] - 12.0f) < 1e-5f && std::fabs(place[1] - 22.0f) < 1e-5f &&
                                                                  std::fabs(place[2] - 33.0f) < 1e-5f && how.find("c14 matrix") == 0);
        // a record with its own 4x3 matrix (the torch's and the stick's: rows at +16 +32 +48, the translation in their fourth words) and a local position at +128
        {
            rr::Map rows;
            rows.ok = true, rows.record_ssbo = 1, rows.record_stride = 288;
            for (const uint32_t off : {16u, 32u, 48u, 128u}) rows.fields.push_back({1, off, 16});
            float r2[72]{};
            const float m[12] = {1, 0, 0, -12.0f, 0, 1, 0, 80.0f, 0, 0, 1, -10.0f};
            for (uint32_t k = 0; k < 3; k++) std::memcpy(r2 + 4 + 4 * k, m + 4 * k, 16);
            r2[32] = 0.5f, r2[33] = 0.25f, r2[34] = -1.0f;
            float at[3];
            std::string how2;
            CHECK("the rows' fourth words are the translation", rr::place_of(rows, env, reinterpret_cast<const uint8_t*>(r2), sizeof r2, at, &how2) && std::fabs(at[0] + 11.5f) < 1e-5f && std::fabs(at[1] - 80.25f) < 1e-5f &&
                                                                 std::fabs(at[2] + 11.0f) < 1e-5f && how2.find("translation in their fourth words") != std::string::npos);
        }
        Module other;
        rr::Vertex no_matrix(other.make(272, true, true, false));
        CHECK("with no matrix read, no place", !rr::place_of(no_matrix.map(), env, rec, sizeof rec, place, &how));
    }
    // the lines
    {
        const uint32_t words[4] = {0x3f800000u, 0, 0xdeadbeefu, 7};
        CHECK("a record line with its fields", ne::format_record(6000, 0xedd50455bcaa915dull, 2, 31, words, 4, "+128=(1,2,3,0)") ==
                                                  "vk: rt emit: record frame=6000 prog=edd50455bcaa915d instance=2 index=31 +128=(1,2,3,0) words=3f800000,0,deadbeef,7");
        CHECK("and without", ne::format_record(6000, 0xedd50455bcaa915dull, 2, 31, words, 4) == "vk: rt emit: record frame=6000 prog=edd50455bcaa915d instance=2 index=31 words=3f800000,0,deadbeef,7");
        CHECK("the head line", ne::format_records_head(6000, 0xedd50455bcaa915dull, 640, 12, true, "table ssbo2") ==
                                   "vk: rt emit: records frame=6000 prog=edd50455bcaa915d instances=640 first=12 particle=1 map: table ssbo2");
        CHECK("the instances told are spread from the first to the last", ne::record_instance(0, 8, 640) == 0 && ne::record_instance(7, 8, 640) == 639 && ne::record_instance(3, 8, 640) == 273);
        CHECK("a draw of few instances tells each", ne::record_instance(0, 3, 3) == 0 && ne::record_instance(1, 3, 3) == 1 && ne::record_instance(2, 3, 3) == 2 && ne::record_instance(0, 1, 1) == 0);
    }
    if (failures) return 1;
    std::puts("ok");
    return 0;
}
