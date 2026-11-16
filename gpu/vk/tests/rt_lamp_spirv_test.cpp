// rt_lamp_spirv.h and rt_lamps_policy.h alone, on modules made here (nothing of the game's): a fragment module with a loop of the shape
// the recogniser leans on must be found with the ids it was made with, and every near miss must be refused, with its reason; the rewrite
// of the first must add what it says and nothing else.
//   clang++ -std=c++20 -I.. rt_lamp_spirv_test.cpp -o rt_lamp_spirv_test && rt_lamp_spirv_test
//   rt_lamp_spirv_test <module.spv> ...      (also: what lamp_find says of modules from a program cache, for a census; game data stays local)
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <vector>

#include "rt_lamp_spirv.h"
#include "rt_lamps_policy.h"
#include "shaders/rt_lamp_visibility_alpha_frag_spv.h"
#include "shaders/rt_lamp_visibility_basic_frag_spv.h"
#include "shaders/rt_lamp_visibility_frag_spv.h"

namespace {

enum Op : uint32_t {
    OpExtension = 10, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20,
    OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32,
    OpTypeArray = 28, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpAccessChain = 65,
    OpDecorate = 71, OpMemberDecorate = 72, OpCompositeExtract = 81, OpBitcast = 124, OpIAdd = 128, OpFAdd = 129, OpISub = 130,
    OpIMul = 132, OpFMul = 133, OpINotEqual = 171, OpULessThan = 176, OpShiftRightLogical = 194, OpBitwiseXor = 198, OpBitwiseAnd = 199,
    OpBitFieldUExtract = 203, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249,
    OpBranchConditional = 250, OpReturn = 253,
};

/// A module being written: ids come from id(), instructions go out as they are given
struct Asm {
    std::vector<uint32_t> w{0x07230203, 0x00010600, 0, 1, 0};
    uint32_t next = 1;
    uint32_t id() { return next++; }
    void op(uint32_t code, std::initializer_list<uint32_t> operands) {
        w.push_back(static_cast<uint32_t>(operands.size() + 1) << 16 | code);
        w.insert(w.end(), operands);
    }
    void text(uint32_t code, const char* s, std::initializer_list<uint32_t> before = {}) {   // (a literal string after some operands)
        std::vector<uint32_t> o(before);
        for (size_t i = 0; i <= std::string(s).size(); i += 4) {
            uint32_t word = 0;
            for (size_t k = 0; k < 4 && i + k < std::string(s).size(); k++) word |= static_cast<uint32_t>(static_cast<unsigned char>(s[i + k])) << (8 * k);
            o.push_back(word);
        }
        w.push_back(static_cast<uint32_t>(o.size() + 1) << 16 | code);
        w.insert(w.end(), o.begin(), o.end());
    }
    std::vector<uint32_t> done() {
        w[3] = next;
        return w;
    }
};

/// What the test module is made with wrong, when it is
enum class Fault {
    kNone, kNotFragment, kNoFetch, kTypeTestOther, kTwoTypeTests, kNoLoop, kCounterVsOne, kTwoBranches, kJoinPhiOneOperand,
    kNoColourWords, kNoSurfaceZ, kTypeWordSigned,
};

/// The ids the module is made with, to compare with what lamp_find says
struct Made {
    uint32_t header = 0, merge = 0, cont = 0, counter = 0, branch = 0, test = 0, lamp = 0, lamp_end = 0, join = 0;
    uint32_t packed = 0, ssbo1 = 0, ptr = 0, zero = 0, type_test = 0, type_word = 0, word_index = 0;
    uint32_t colour[3] = {0, 0, 0}, surface[3] = {0, 0, 0};
    uint32_t u32 = 0, f32 = 0, boolean = 0;
};

/// A fragment module with the lamp loop's shape, as small as it can be made: the loop (its counter, three colour slots, a direction
/// slot and a surface position, all carried), the sun/lamp branch, the record's type test and fields (read through a second view
/// of the list's block, as the translator declares it), the join with its phis and a tail that reads the colour
std::vector<uint32_t> make(Fault fault, Made& m) {
    Asm a;
    const bool frag = fault != Fault::kNotFragment;
    a.op(OpCapability, {1});
    a.text(OpExtension, "SPV_KHR_storage_buffer_storage_class");
    a.op(OpMemoryModel, {0, 1});
    const uint32_t main = a.id(), t_void = a.id(), t_bool = a.id(), t_u32 = a.id(), t_f32 = a.id(), t_v2 = a.id(), t_v4 = a.id();
    a.text(OpEntryPoint, "main", {frag ? 4u : 5u, main});
    if (frag) a.op(OpExecutionMode, {main, 7});
    else a.op(OpExecutionMode, {main, 17, 1, 1, 1});
    // (storage: the cluster list, the lamp list as u32s and as v4u32s at one set and binding, two uniform views of the constants)
    const uint32_t rt_u32 = a.id(), rt_v4 = a.id(), arr_u32 = a.id(), arr_v2 = a.id(), s_u32 = a.id(), s_v4 = a.id(), s_c = a.id(), s_c2 = a.id();
    const uint32_t p_sb_u32 = a.id(), p_sb_v4 = a.id(), p_u_u32 = a.id(), p_u_v2 = a.id(), p_sb_s_u32 = a.id(), p_sb_s_v4 = a.id(), p_u_s_c = a.id(),
                   p_u_s_c2 = a.id();
    const uint32_t ssbo0 = a.id(), ssbo1 = a.id(), ssbo1v4 = a.id(), cb = a.id(), cb2 = a.id();
    for (const uint32_t st : {s_u32, s_v4, s_c, s_c2}) a.op(OpDecorate, {st, 2}), a.op(OpMemberDecorate, {st, 0, 35, 0});
    const struct { uint32_t var, set, binding; } slots[] = {{ssbo0, 0, 0}, {ssbo1, 0, 1}, {ssbo1v4, 0, 1}, {cb, 0, 2}, {cb2, 0, 2}};
    for (const auto& sl : slots) a.op(OpDecorate, {sl.var, 34, sl.set}), a.op(OpDecorate, {sl.var, 33, sl.binding});
    a.op(OpTypeVoid, {t_void}), a.op(OpTypeBool, {t_bool}), a.op(OpTypeInt, {t_u32, 32, 0}), a.op(OpTypeFloat, {t_f32, 32});
    a.op(OpTypeVector, {t_v2, t_u32, 2}), a.op(OpTypeVector, {t_v4, t_u32, 4});
    const auto k = [&](uint32_t v) {
        const uint32_t i = a.id();
        a.op(OpConstant, {t_u32, i, v});
        return i;
    };
    const uint32_t c0 = k(0), c1 = k(1), c2 = k(2), c3 = k(3), c4 = k(4), c5 = k(5), c6 = k(6), c16 = k(16), c32 = k(32), c48 = k(48),
                   c96 = k(fault == Fault::kNoFetch ? 97 : 96), c164 = k(164), c328 = k(328), cmask = k(0xfffffff0u), csign = k(0x80000000u),
                   len = k(400);
    a.op(OpTypeRuntimeArray, {rt_u32, t_u32}), a.op(OpTypeRuntimeArray, {rt_v4, t_v4});
    a.op(OpTypeArray, {arr_u32, t_u32, len}), a.op(OpTypeArray, {arr_v2, t_v2, len});
    a.op(OpTypeStruct, {s_u32, rt_u32}), a.op(OpTypeStruct, {s_v4, rt_v4}), a.op(OpTypeStruct, {s_c, arr_u32}), a.op(OpTypeStruct, {s_c2, arr_v2});
    a.op(OpTypePointer, {p_sb_u32, 12, t_u32}), a.op(OpTypePointer, {p_sb_v4, 12, t_v4}), a.op(OpTypePointer, {p_u_u32, 2, t_u32}),
        a.op(OpTypePointer, {p_u_v2, 2, t_v2});
    a.op(OpTypePointer, {p_sb_s_u32, 12, s_u32}), a.op(OpTypePointer, {p_sb_s_v4, 12, s_v4}), a.op(OpTypePointer, {p_u_s_c, 2, s_c}),
        a.op(OpTypePointer, {p_u_s_c2, 2, s_c2});
    a.op(OpVariable, {p_sb_s_u32, ssbo0, 12}), a.op(OpVariable, {p_sb_s_u32, ssbo1, 12}), a.op(OpVariable, {p_sb_s_v4, ssbo1v4, 12}),
        a.op(OpVariable, {p_u_s_c, cb, 2}), a.op(OpVariable, {p_u_s_c2, cb2, 2});
    const uint32_t t_fn = a.id(), t_s32 = a.id();
    a.op(OpTypeFunction, {t_fn, t_void});
    if (fault == Fault::kTypeWordSigned) a.op(OpTypeInt, {t_s32, 32, 1});   // (the type word's load is typed as a signed integer: not the u32 the call stores)

    const uint32_t b_entry = a.id(), b_head = a.id(), b_body = a.id(), b_lamp = a.id(), b_rec = a.id(), b_end = a.id(), b_join = a.id(),
                   b_cont = a.id(), b_exit = a.id(), b_mid = a.id(), b_join0 = a.id();
    const uint32_t counter = a.id(), next_counter = a.id(), slot[3] = {a.id(), a.id(), a.id()}, dir_slot = a.id(), surf[3] = {a.id(), a.id(), a.id()};
    const uint32_t join_slot[3] = {a.id(), a.id(), a.id()}, join_dir = a.id();
    const bool nested = fault == Fault::kTwoBranches;   // (a second selection of the same test around the first: its join takes the back edge)
    const uint32_t back_slot[3] = {nested ? a.id() : join_slot[0], nested ? a.id() : join_slot[1], nested ? a.id() : join_slot[2]},
                   back_dir = nested ? a.id() : join_dir, sun_pred = nested ? b_mid : b_body;
    a.op(OpFunction, {t_void, main, 0, t_fn});
    a.op(OpLabel, {b_entry});
    a.op(OpBranch, {b_head});

    // ---- the loop's header ----
    a.op(OpLabel, {b_head});
    a.op(OpPhi, {t_u32, counter, c0, b_entry, next_counter, b_cont});
    for (int i = 0; i < 3; i++) a.op(OpPhi, {t_u32, slot[i], c0, b_entry, back_slot[i], b_cont});
    a.op(OpPhi, {t_u32, dir_slot, c0, b_entry, back_dir, b_cont});
    for (int i = 0; i < 3; i++) a.op(OpPhi, {t_u32, surf[i], c0, b_entry, surf[i], b_cont});
    if (fault != Fault::kNoLoop) a.op(OpLoopMerge, {b_exit, b_cont, 0});
    a.op(OpBranch, {b_body});

    // ---- the branch: a lamp iteration (counter != 0) goes to the lamp path, the sun's (0) straight to the join ----
    a.op(OpLabel, {b_body});
    const uint32_t is_lamp = a.id();
    a.op(OpINotEqual, {t_bool, is_lamp, counter, fault == Fault::kCounterVsOne ? c1 : c0});
    if (nested) {
        a.op(OpSelectionMerge, {b_join0, 0});
        a.op(OpBranchConditional, {is_lamp, b_mid, b_join0});
        a.op(OpLabel, {b_mid});
    }
    a.op(OpSelectionMerge, {b_join, 0});
    a.op(OpBranchConditional, {is_lamp, b_lamp, b_join});

    // ---- the lamp path: the cluster's entry, the record's index, its type word and the `!= 5` ----
    a.op(OpLabel, {b_lamp});
    const uint32_t ch_p = a.id(), packed = a.id(), lo = a.id(), rec = a.id(), rec16 = a.id(), ch_lo = a.id(), v2 = a.id(), addr_lo = a.id(),
                   ch_base = a.id(), base = a.id(), masked = a.id(), sum = a.id(), diff = a.id(), word = a.id(), ch_type = a.id(), type_word = a.id(),
                   is_live = a.id();
    a.op(OpAccessChain, {p_sb_u32, ch_p, ssbo0, c0, counter});
    a.op(OpLoad, {t_u32, packed, ch_p});
    a.op(OpBitFieldUExtract, {t_u32, lo, packed, c0, c16});
    a.op(OpIMul, {t_u32, rec, lo, c96});
    a.op(OpIAdd, {t_u32, rec16, rec, c16});
    a.op(OpAccessChain, {p_u_v2, ch_lo, cb2, c0, c164});
    a.op(OpLoad, {t_v2, v2, ch_lo});
    a.op(OpCompositeExtract, {t_u32, addr_lo, v2, 0});
    a.op(OpAccessChain, {p_u_u32, ch_base, cb, c0, c328});
    a.op(OpLoad, {t_u32, base, ch_base});
    a.op(OpBitwiseAnd, {t_u32, masked, base, cmask});
    a.op(OpIAdd, {t_u32, sum, addr_lo, rec16});
    a.op(OpISub, {t_u32, diff, sum, masked});
    a.op(OpShiftRightLogical, {t_u32, word, diff, c2});
    a.op(OpAccessChain, {p_sb_u32, ch_type, ssbo1, c0, word});
    a.op(OpLoad, {fault == Fault::kTypeWordSigned ? t_s32 : t_u32, type_word, ch_type});
    a.op(OpINotEqual, {t_bool, is_live, type_word, fault == Fault::kTypeTestOther ? c6 : c5});
    if (fault == Fault::kTwoTypeTests) a.op(OpINotEqual, {t_bool, a.id(), c5, type_word});
    a.op(OpSelectionMerge, {b_end, 0});
    a.op(OpBranchConditional, {is_live, b_rec, b_end});

    // ---- the record's fields: v4u32 loads at bytes 16 (the colour) and 32 (the position) past the 16-byte header ----
    a.op(OpLabel, {b_rec});
    uint32_t colour_v4 = 0, position_v4 = 0;
    for (const uint32_t field : {c32, c48}) {
        const uint32_t off = a.id(), s2 = a.id(), d2 = a.id(), idx = a.id(), ch = a.id(), val = a.id(), mk = a.id(), bs = a.id(), bch = a.id();
        a.op(OpIAdd, {t_u32, off, rec, field});
        a.op(OpAccessChain, {p_u_u32, bch, cb, c0, c328});
        a.op(OpLoad, {t_u32, bs, bch});
        a.op(OpBitwiseAnd, {t_u32, mk, bs, cmask});
        a.op(OpIAdd, {t_u32, s2, addr_lo, off});
        a.op(OpISub, {t_u32, d2, s2, mk});
        a.op(OpShiftRightLogical, {t_u32, idx, d2, c4});
        a.op(OpAccessChain, {p_sb_v4, ch, ssbo1v4, c0, idx});
        a.op(OpLoad, {t_v4, val, ch});
        (field == c32 ? colour_v4 : position_v4) = val;
    }
    uint32_t col[4], pos[4];
    for (uint32_t i = 0; i < 4; i++) {
        col[i] = a.id(), pos[i] = a.id();
        a.op(OpCompositeExtract, {t_u32, col[i], colour_v4, i});
        a.op(OpCompositeExtract, {t_u32, pos[i], position_v4, i});
    }
    for (int i = 0; i < (fault == Fault::kNoSurfaceZ ? 2 : 3); i++) {   // (surface - position, per axis)
        const uint32_t flip = a.id(), fs = a.id(), fp = a.id(), d = a.id();
        a.op(OpBitwiseXor, {t_u32, flip, pos[i], csign});
        a.op(OpBitcast, {t_f32, fs, surf[i]});
        a.op(OpBitcast, {t_f32, fp, flip});
        a.op(OpFAdd, {t_f32, d, fs, fp});
    }
    a.op(OpBranch, {b_end});

    // ---- the lamp path's end: the colour (the record's words 4..6 when it was read, the slot's own when skipped) ----
    a.op(OpLabel, {b_end});
    const uint32_t end_slot[3] = {a.id(), a.id(), a.id()}, end_dir = a.id();
    for (int i = 0; i < 3; i++) a.op(OpPhi, {t_u32, end_slot[i], fault == Fault::kNoColourWords ? col[3] : col[i], b_rec, slot[i], b_lamp});
    a.op(OpPhi, {t_u32, end_dir, col[3], b_rec, dir_slot, b_lamp});   // (word 7: carried like a colour, and none)
    a.op(OpBranch, {b_join});

    // ---- the join: the sun's slots from the header's, the lamp's from the path's end; the tail reads the colour twice ----
    a.op(OpLabel, {b_join});
    for (int i = 0; i < 3; i++) {
        if (fault == Fault::kJoinPhiOneOperand && i == 1) a.op(OpPhi, {t_u32, join_slot[i], end_slot[i], b_end});
        else a.op(OpPhi, {t_u32, join_slot[i], slot[i], sun_pred, end_slot[i], b_end});
    }
    a.op(OpPhi, {t_u32, join_dir, dir_slot, sun_pred, end_dir, b_end});
    for (int i = 0; i < 3; i++) {
        const uint32_t f = a.id(), f2 = a.id();
        a.op(OpBitcast, {t_f32, f, join_slot[i]});
        a.op(OpBitcast, {t_f32, f2, join_slot[i]});
        a.op(OpFMul, {t_f32, a.id(), f, f2});
    }
    if (nested) {
        a.op(OpBranch, {b_join0});
        a.op(OpLabel, {b_join0});
        for (int i = 0; i < 3; i++) a.op(OpPhi, {t_u32, back_slot[i], slot[i], b_body, join_slot[i], b_join});
        a.op(OpPhi, {t_u32, back_dir, dir_slot, b_body, join_dir, b_join});
    }
    a.op(OpBranch, {b_cont});

    a.op(OpLabel, {b_cont});
    const uint32_t again = a.id();
    a.op(OpIAdd, {t_u32, next_counter, counter, c1});
    a.op(OpULessThan, {t_bool, again, next_counter, c3});
    a.op(OpBranchConditional, {again, b_head, b_exit});
    a.op(OpLabel, {b_exit});
    a.op(OpReturn, {});
    a.op(OpFunctionEnd, {});

    m = Made{};
    m.header = b_head, m.merge = b_exit, m.cont = b_cont, m.counter = counter, m.branch = nested ? b_mid : b_body, m.test = is_lamp, m.lamp = b_lamp,
    m.lamp_end = b_end, m.join = b_join, m.packed = packed, m.ssbo1 = ssbo1, m.ptr = p_sb_u32, m.zero = c0, m.type_test = is_live,
    m.type_word = type_word, m.word_index = word, m.u32 = t_u32, m.f32 = t_f32, m.boolean = t_bool;
    for (int i = 0; i < 3; i++) m.colour[i] = join_slot[i], m.surface[i] = surf[i];
    return a.done();
}

// ---- the rewrite ----
/// The instructions of a module as (offset, opcode, words)
struct Ins { size_t at; uint32_t op; std::vector<uint32_t> w; };
std::vector<Ins> read(const std::vector<uint32_t>& w) {
    std::vector<Ins> out;
    for (size_t at = 5; at < w.size();) {
        const uint32_t n = w[at] >> 16;
        out.push_back({at, w[at] & 0xffff, std::vector<uint32_t>(w.begin() + static_cast<std::ptrdiff_t>(at), w.begin() + static_cast<std::ptrdiff_t>(at + n))});
        at += n;
    }
    return out;
}
size_t count(const std::vector<Ins>& m, uint32_t op) {
    size_t n = 0;
    for (const Ins& i : m) n += i.op == op;
    return n;
}
void rewrite_tests(int& bad) {
    using rt_lamp_spirv::Reason;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) bad++, printf("FAIL: %s\n", what);
    };
    const rt_lamp_spirv::Visibility vis(RT_LAMP_VISIBILITY_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_FRAG_SPV / 4);
    expect(vis.ok, "the visibility function's module is read");
    if (!vis.ok) return printf("  said: %s\n", vis.why), void();
    Made m;
    const std::vector<uint32_t> in = make(Fault::kNone, m);
    std::vector<uint32_t> out{0xdeadbeef};
    Reason why = Reason::kNoLampLoop;
    rt_lamp_spirv::LampSite site;
    const bool ok = rt_lamp_spirv::lamp_patch(in, out, vis, 3, 5, &why, &site);
    expect(ok && why == Reason::kFound, "the fixture is patched");
    if (!ok) return;
    const std::vector<Ins> a = read(in), b = read(out);
    expect(out.size() > in.size() && out[3] > in[3], "the module grew and so did its bound");
    expect(count(b, 330) == 1, "one marker (OpModuleProcessed)");
    expect(count(b, 17) == count(a, 17) + 2, "the ray query and opacity micromap capabilities are added once (the fixture has neither)");
    expect(count(b, 10) == count(a, 10) + 2, "and their two extensions");
    expect(count(b, 54) == count(a, 54) + 1, "the function is in the module once");
    size_t calls = 0;
    for (const Ins& i : b) calls += i.op == 57;
    expect(calls == 1, "and called once");
    // (the types the function shares with the module are not declared again: one bool, one u32, one f32 type)
    size_t bools = 0, f32s = 0, u32s = 0;
    for (const Ins& i : b) {
        bools += i.op == 20;
        f32s += i.op == 22 && i.w[2] == 32;
        u32s += i.op == 21 && i.w[2] == 32 && i.w[3] == 0;
    }
    expect(bools == 1 && f32s == 1 && u32s == 1, "no type of the module is declared twice");
    // (the descriptor variables: the function's block and its top level, at set 3, bindings 5 and 6)
    std::vector<std::pair<uint32_t, uint32_t>> placed;
    std::vector<uint32_t> sets;
    for (const Ins& i : b) {
        if (i.op == 71 && i.w.size() == 4 && i.w[2] == 34 && i.w[3] == 3) sets.push_back(i.w[1]);
    }
    for (const uint32_t v : sets)
        for (const Ins& i : b)
            if (i.op == 71 && i.w.size() == 4 && i.w[1] == v && i.w[2] == 33) placed.push_back({3, i.w[3]});
    std::sort(placed.begin(), placed.end());
    expect(placed.size() == 2 && placed[0].second == 5 && placed[1].second == 6, "its variables are at set 3, bindings 5 and 6");
    // (the three colour phis: the lamp operand is replaced by a bitcast made in the lamp path's last block, the sun operand is not)
    size_t changed = 0;
    for (size_t k = 0, j = 0; k < a.size() && j < b.size(); k++, j++) {
        while (j < b.size() && b[j].op != a[k].op) j++;   // (the walk skips what was added)
        if (j >= b.size()) break;
        if (a[k].op != 245 || a[k].w == b[j].w) continue;
        changed++;
        expect(a[k].w.size() == b[j].w.size() && a[k].w[2] == b[j].w[2], "a changed phi keeps its result and its arity");
        const size_t pair = a[k].w[4] == m.lamp_end ? 0 : 1;   // (which pair is the lamp path's)
        expect(a[k].w[3 + 2 * (1 - pair)] == b[j].w[3 + 2 * (1 - pair)] && a[k].w[4 + 2 * (1 - pair)] == b[j].w[4 + 2 * (1 - pair)],
               "the sun operand and both labels of a changed phi are as they were");
        expect(a[k].w[3 + 2 * pair] != b[j].w[3 + 2 * pair], "the lamp operand is replaced");
    }
    expect(changed == site.colour.size() && changed >= 3, "every colour phi is changed, and no other");
    // (the call and what goes into it come before the lamp path's branch, in its last block, and the interface grows)
    size_t last_block = 0;
    for (size_t k = 0; k < b.size(); k++)
        if (b[k].op == 248 && b[k].w[1] == m.lamp_end) last_block = k;
    size_t term = last_block;
    while (b[term].op != 249) term++;
    size_t call_at = 0;
    for (size_t k = last_block; k < term; k++)
        if (b[k].op == 57) call_at = k;
    expect(call_at > last_block && call_at < term, "the call is in the lamp path's last block, before its branch");
    size_t adds = 0, loads = 0, stores = 0, chains = 0;
    for (size_t k = last_block; k < term; k++) adds += b[k].op == 128, loads += b[k].op == 61, stores += b[k].op == 62, chains += b[k].op == 65;
    // (the type word's load itself is what the type global is given: not the comparison's result, which is what the bool was)
    size_t type_stores = 0, bool_stores = 0;
    for (size_t k = last_block; k < term; k++)
        if (b[k].op == 62) type_stores += b[k].w[2] == m.type_word, bool_stores += b[k].w[2] == m.type_test;
    expect(type_stores == 1 && bool_stores == 0, "the type word's load is stored into the call's type global, and the type test's result is not");
    expect(adds == 3 && loads == 4 && stores == 3 && chains == 3, "three position words are read, three stores feed the call, and the result is loaded");
    // (the entry point lists the new variables from SPIR-V 1.4 on: 1.6 here)
    size_t ep_a = 0, ep_b = 0;
    for (const Ins& i : a) if (i.op == 15) ep_a = i.w.size();
    for (const Ins& i : b) if (i.op == 15) ep_b = i.w.size();
    expect(ep_b > ep_a, "the entry point's interface lists the new variables");
    // (the ALPHA build: the same patch, and the function's two storage buffers too, at the program's set and the next two bindings)
    {
        const rt_lamp_spirv::Visibility alpha(RT_LAMP_VISIBILITY_ALPHA_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_ALPHA_FRAG_SPV / 4);
        const rt_lamp_spirv::Visibility basic(RT_LAMP_VISIBILITY_BASIC_FRAG_SPV, sizeof RT_LAMP_VISIBILITY_BASIC_FRAG_SPV / 4);
        expect(alpha.ok && basic.ok, "the ALPHA and basic builds are read");
        std::vector<uint32_t> out_alpha, out_basic;
        Reason why_alpha = Reason::kNoLampLoop;
        const bool linked = alpha.ok && rt_lamp_spirv::lamp_patch(in, out_alpha, alpha, 3, 5, &why_alpha);
        expect(linked && why_alpha == Reason::kFound, "the fixture is patched with the ALPHA build");
        expect(basic.ok && rt_lamp_spirv::lamp_patch(in, out_basic, basic, 3, 5), "and with the basic build (a function without the buffers links as it did)");
        if (linked && !out_basic.empty()) {
            const std::vector<Ins> c = read(out_alpha), d = read(out_basic);
            // (every variable at set 3, by binding, with its storage class)
            const auto placed_at = [](const std::vector<Ins>& mod) {
                std::vector<std::pair<uint32_t, uint32_t>> v;   // (binding, storage class)
                for (const Ins& i : mod) {
                    if (!(i.op == 71 && i.w.size() == 4 && i.w[2] == 34 && i.w[3] == 3)) continue;
                    uint32_t binding = ~0u, storage = 0;
                    for (const Ins& j : mod) {
                        if (j.op == 71 && j.w.size() == 4 && j.w[1] == i.w[1] && j.w[2] == 33) binding = j.w[3];
                        if (j.op == 59 && j.w[2] == i.w[1]) storage = j.w[3];
                    }
                    v.push_back({binding, storage});
                }
                std::sort(v.begin(), v.end());
                return v;
            };
            const auto with = placed_at(c), without = placed_at(d);
            expect(with.size() == 4 && with[0].first == 5 && with[1].first == 6 && with[2].first == 7 && with[3].first == 8,
                   "the ALPHA build's variables are at set 3, bindings 5 to 8");
            expect(with.size() == 4 && with[2].second == 12 && with[3].second == 12, "its bindings 7 and 8 (2 and 3 in the function) are storage buffers");
            expect(without.size() == 2 && without[0].first == 5 && without[1].first == 6, "the basic build's are the two as before");
            size_t storage_c = 0, storage_d = 0;
            for (const Ins& i : c) storage_c += i.op == 59 && i.w[3] == 12;
            for (const Ins& i : d) storage_d += i.op == 59 && i.w[3] == 12;
            expect(storage_c == storage_d + 2, "two storage buffers more than the basic build's (and than the fixture's own)");
            expect(count(c, 29) == count(d, 29) + 2, "two runtime arrays more (the table's and the bits', not shared with the module's)");
        }
    }
    // (a second patch is refused and leaves its output as it is; so does a module that is not the shape, and an older SPIR-V)
    std::vector<uint32_t> again{7};
    expect(!rt_lamp_spirv::lamp_patch(out, again, vis, 3, 5, &why) && why == Reason::kPatched && again == std::vector<uint32_t>{7}, "a second patch is refused");
    std::vector<uint32_t> kept{9};
    const std::vector<uint32_t> miss = make(Fault::kTypeTestOther, m);
    expect(!rt_lamp_spirv::lamp_patch(miss, kept, vis, 3, 5, &why) && why == Reason::kNoTypeTest && kept == std::vector<uint32_t>{9}, "a near miss is refused with the recogniser's reason");
    const std::vector<uint32_t> signed_word = make(Fault::kTypeWordSigned, m);
    expect(!rt_lamp_spirv::lamp_patch(signed_word, kept, vis, 3, 5, &why) && why == Reason::kTypeWord && kept == std::vector<uint32_t>{9},
           "a type word that is not a load of the module's u32 is refused with its own reason");
    expect(std::string(rt_lamp_spirv::reason_text(Reason::kTypeWord)) == "the lamp record's type word is not a u32 load defined before the patch",
           "and its text");
    std::vector<uint32_t> old = in;
    old[1] = 0x00010300;
    expect(!rt_lamp_spirv::lamp_patch(old, kept, vis, 3, 5, &why) && why == Reason::kOlderSpirv, "an older SPIR-V than the function's is refused");
    const rt_lamp_spirv::Visibility none;
    expect(!rt_lamp_spirv::lamp_patch(in, kept, none, 3, 5, &why) && why == Reason::kVisibility, "an unread function is refused");
    // (what the part decides without Vulkan)
    expect(rt_lamps::set_index(false, 0) == 1 && rt_lamps::set_index(true, 0) == 2 && rt_lamps::set_index(false, 1) == 2 && rt_lamps::set_index(true, 2) == 3,
           "the set after gi's and the reflections'");
    expect(rt_lamps::sets_fit(3, 4) && !rt_lamps::sets_fit(4, 4) && rt_lamps::sets_fit(1, 4), "a program's sets fit the device's limit");
    expect(rt_lamps::ray_mask(0x97, true, false, 0x1a, 0x05) == 0x97 && rt_lamps::ray_mask(0x97, false, false, 0x1a, 0x05) == 0x85 &&
               rt_lamps::ray_mask(0x1a, false, false, 0x1a, 0x05) == 0x05,
           "the rays' mask loses the cut classes without micromaps, and falls back to the solids");
    expect(rt_lamps::ray_mask(0x97, false, true, 0x1a, 0x05) == 0x97 && rt_lamps::ray_mask(0x1a, false, true, 0x1a, 0x05) == 0x1a &&
               rt_lamps::ray_mask(0x97, true, true, 0x1a, 0x05) == 0x97,
           "the rays' mask keeps the cut classes where the rays test the baked bits themselves");
    // (the scene's target: Kakariko's frame, three lit draws into another full-size target before the scene's hundreds)
    int first = 0, scene = 0, others[4]{};
    rt_lamps::SceneVotes votes;
    expect(!votes.best(), "no lit draw, no scene");
    for (int i = 0; i < 3; i++) votes.count(&first, 11);
    for (int i = 0; i < 700; i++) votes.count(&scene, 12);
    expect(votes.best() && votes.best()->target == &scene && votes.best()->id == 12 && votes.best()->draws == 700,
           "the scene's target is the one most lit draws went into, not the first");
    for (int& other : others) votes.count(&other, 13);
    expect(votes.best()->target == &scene, "a frame's fifth target is not counted");
    votes = {};
    expect(!votes.best(), "a new frame's votes start empty");
}
}   // namespace

int main(int argc, char** argv) {
    int bad = 0;
    const auto expect = [&](bool ok, const char* what) {
        if (!ok) bad++, printf("FAIL: %s\n", what);
    };
    for (int i = 1; i < argc; i++) {   // (modules from a program cache: what lamp_find says of each)
        std::vector<uint32_t> in;
        FILE* f = fopen(argv[i], "rb");
        if (!f) { printf("%s: not read\n", argv[i]); bad++; continue; }
        fseek(f, 0, SEEK_END);
        in.resize(static_cast<size_t>(ftell(f)) / 4);
        fseek(f, 0, SEEK_SET);
        const size_t got = fread(in.data(), 4, in.size(), f);
        fclose(f);
        rt_lamp_spirv::LampSite site;
        const char* why = "";
        if (got != in.size() || !rt_lamp_spirv::lamp_find(in.data(), in.size(), site, &why)) { printf("%s: left alone: %s\n", argv[i], why); continue; }
        printf("%s: lamp loop at join %%%u, %zu colour phis\n", argv[i], site.join, site.colour.size());
    }
    if (argc > 1) return bad;

    using rt_lamp_spirv::Reason;
    Made m;
    {   // the recognised shape: every id as made
        const std::vector<uint32_t> w = make(Fault::kNone, m);
        rt_lamp_spirv::LampSite s;
        const char* why = "";
        const bool ok = rt_lamp_spirv::lamp_find(w.data(), w.size(), s, &why);
        expect(ok, "the module with the lamp loop is recognised");
        if (!ok) printf("  said: %s\n", why);
        expect(s.reason == Reason::kFound, "reason is found");
        expect(s.loop_header == m.header && s.loop_merge == m.merge && s.loop_continue == m.cont, "the loop's header, merge and continue");
        expect(s.counter == m.counter, "the counter");
        expect(s.branch_block == m.branch && s.lamp_test == m.test, "the lamp branch and its test");
        expect(s.lamp_entry == m.lamp && s.lamp_exit == m.lamp_end && s.join == m.join, "the lamp path and the join");
        expect(s.packed_index == m.packed && s.list_var == m.ssbo1, "the cluster entry and the list's variable");
        expect(s.list_ptr_type == m.ptr && s.list_zero == m.zero, "the access chain's type and its first index");
        expect(s.type_test == m.type_test && s.type_word == m.type_word && s.record_word == m.word_index, "the type test, the type word, the record's word index");
        expect(s.list_base_word == 328 && !s.fields_by_call, "the list's base word and how the fields are read");
        expect(s.u32_type == m.u32 && s.f32_type == m.f32 && s.bool_type == m.boolean, "the scalar types");
        expect(s.colour.size() == 3, "three colour phis (the direction phi, carrying word 7, is none)");
        for (const auto& c : s.colour) {
            expect(c.channel < 3 && c.result == m.colour[c.channel], "a colour phi, by channel");
            expect(c.lamp_pair == 1 && c.uses == 2 && c.lamp_value != 0 && c.sun_value != 0, "its lamp operand is the second, read twice");
        }
        for (int k = 0; k < 3; k++) expect(s.surface[k] == m.surface[k], "the surface position's ids");
        expect(s.join_end > s.join_at, "the join's first instruction that is no phi follows its label");
    }
    const struct { Fault fault; Reason reason; const char* what; } misses[] = {
        {Fault::kNotFragment, Reason::kNotFragment, "a compute module"},
        {Fault::kNoFetch, Reason::kNoLampLoop, "no record fetch (96 is 97)"},
        {Fault::kTypeTestOther, Reason::kNoTypeTest, "no type test (`!= 6`)"},
        {Fault::kTwoTypeTests, Reason::kSeveralTypeTests, "two type tests"},
        {Fault::kCounterVsOne, Reason::kNoLampBranch, "the branch tests `counter != 1`"},
        {Fault::kNoLoop, Reason::kNoLampBranch, "no loop merge: the counter is not a loop's"},
        {Fault::kTwoBranches, Reason::kSeveralLampBranches, "two nested lamp branches (two merge candidates)"},
        {Fault::kJoinPhiOneOperand, Reason::kJoinPhi, "a phi of the join with one operand (the wrong arity)"},
        {Fault::kNoColourWords, Reason::kNoColour, "the join's phis carry the record's words 7, not 4..6"},
        {Fault::kNoSurfaceZ, Reason::kNoSurface, "no surface position on the z axis"},
    };
    for (const auto& miss : misses) {
        const std::vector<uint32_t> w = make(miss.fault, m);
        rt_lamp_spirv::LampSite s;
        const char* why = "";
        const bool ok = rt_lamp_spirv::lamp_find(w.data(), w.size(), s, &why);
        char what[160];
        snprintf(what, sizeof what, "refused: %s (said %s)", miss.what, why);
        expect(!ok && s.reason == miss.reason, what);
        expect(s.colour.empty() && s.join == 0, "a refusal leaves nothing of a site");
    }
    {   // not SPIR-V, a broken instruction, and nothing
        rt_lamp_spirv::LampSite s;
        std::vector<uint32_t> w = make(Fault::kNone, m);
        w[0] = 0;
        expect(!rt_lamp_spirv::lamp_find(w.data(), w.size(), s) && s.reason == Reason::kNotSpirv, "refused: not SPIR-V");
        w = make(Fault::kNone, m);
        w.resize(w.size() - 3);
        expect(!rt_lamp_spirv::lamp_find(w.data(), w.size(), s) && s.reason == Reason::kBroken, "refused: a cut module");
        expect(!rt_lamp_spirv::lamp_find(nullptr, 0, s) && s.reason == Reason::kNotSpirv, "refused: nothing");
    }
    rewrite_tests(bad);
    if (!bad) printf("rt_lamp_spirv_test: ok\n");
    return bad ? 1 : 0;
}
