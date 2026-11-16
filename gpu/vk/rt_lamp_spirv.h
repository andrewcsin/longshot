// SPDX-License-Identifier: GPL-3.0-or-later
// Ray-traced lamp shadows' way into the game's lighting: where, in a lit fragment module, ONE lamp's light is applied. This is the
// recogniser; the rewrite (a traced visibility linked in at that place) is designed below and comes after it. Nothing of Vulkan
// here, so that tests/rt_lamp_spirv_test.cpp can run it alone, and a census over a program cache can too (the third of the
// family: rt_gi_spirv.h finds the ambient, rt_refl_spirv.h the specular environment lookup, this the lamp loop's tail).
//
// What every lit fragment program of OoT does for its lights (read from the translated SPIR-V; the analysis is
// work/rt/research/lit-shader-lamps.md, here only what the recogniser leans on): one clustered loop,
//     for (i = 0; i < n; i++) {                       // the counter is a phi of the loop's header
//         [sun block, when i == 0: the light's slots are the sun's]
//         if (i != 0) {                               // S: a selection whose merge J is the join, its false edge going to J
//             P = the cluster list's entry;           // a u32 loaded from one storage block of the fragment stage
//             w = (list address + 96 * (P & 0xffff) + 16) >> 2        // the lamp list: the other storage block
//             if (list[w] != 5) { fetch the record's words 4..21; slots = the lamp's }
//         }
//     J: phi per slot (sun's value, lamp's value); the slots' accumulators follow (diffuse, specular, translucency)
//     }
// The lists' addresses are words 324 and 328 of the first constant block, the lamp list's the one the record's address is made
// from (328 in 17,102 of the 23,826 programs the census found, 324 in 6,724). A record's fields are read by a call on a 64-bit
// address (10,777 programs) or by v4u32 loads of a second declaration of the same block, at one set and binding (13,049), and a
// program that keeps two copies of a colour channel has both in the join (847): none of it changes the site.
// A slot is a loop-carried value, so J's phis are also the header's back edge's: the lamp loop's own state. Three of J's phis are
// the light's colour (r, g, b: the record's words 4..6 on the lamp path, the sun's colour on the sun path) and
// feed all of the accumulators, so a factor on those three is a factor on the whole light, and the sun's path is left alone.
//
// lamp_find returns, for a fragment module with that loop, a LampSite: the loop (header, merge, continue), the test that says
// "this iteration is a lamp" (S's condition) and S, the lamp path's first and last blocks, J, J's three colour phis (result, and
// which of the pair is the lamp's), the record's word index (the id that, with the storage block's variable and the access
// chain's types, loads any word of the lamp's record) and the surface position's three ids. Any module that is not of this
// shape, in a way the recogniser does not expect, is reported as not recognised, with a Reason and a text, and nothing is
// guessed: a program with no lamp loop (about half of them) is "no lamp loop", no fault.
//
// The rewrite (rt_lamp_patch(), later; it needs a compiled visibility function to link, as rt_refl_lookup.frag is for rt_refl_spirv.h).
// It adds instructions in ONE block, lamp_exit, the lamp path's last, before its terminator; no block, no phi and no edge is
// added, and the sun's path and the accumulators are not touched (work/rt/research/design-lamp-shadow-patch.md has why this and
// not a new phi at the join, and the rest):
//  1. the record's position, the words 8..10: `pos_k = bitcast f32 (load (access chain list_ptr_type list_var list_zero
//     (record_word + 8 + k)))`, k = 0..2: three u32 constants, three adds, three chains, three loads. record_word and type_word
//     are defined on the lamp path in blocks that dominate lamp_exit, so the instructions can use them there;
//  2. the call, in the reflection's way: `rt_lamp_in_pos = vec3(pos); rt_lamp_in_surface = vec3(bitcast f32 surface[0..2]);
//     rt_lamp_in_type = type_word; rt_lamp_main(); vis = rt_lamp_out` (the record's word 0, a u32: the function
//     returns 1 without a ray for a skipped record, type 5, and for the fairy and the volume-shaped lights, 100 and above, unless
//     the frame says the fairy too; its position is never used then);
//  3. for each distinct lamp operand v of the colour phis: `v' = bitcast u32 (bitcast f32 v * vis)`, and the phi's lamp operand
//     (word lamp_pair of its pairs) becomes v'. The sun's operands are left, so the sun is not shadowed. A colour phi is also the
//     header's back edge: what the loop carries to the next iteration is then the shadowed colour, and the next lamp's own
//     colour replaces it as before; nothing else reads it.
//  What the linked function needs, set beside what rt_refl_lookup.frag's binds (rt_refl_spirv.h): the top level acceleration
//  structure (its own placeholder set and binding, as there), the frame's block (the ray's far limit, the bias) and no kept
//  picture, no materials, no debug picture. Its globals are linked exactly as the reflection's (types shared when the module has
//  them, the rest new, decorations with the descriptor set replaced, main left out); it takes a free descriptor set of its own
//  (or the reflection's: the programs that have both bind one top level at one place). Reusable as they are from rt_refl_spirv.h:
//  detail::shape_of / ids_of, one_of_a_kind and the keyed type map, the Out writer and the Lookup reader, whose names differ
//  (rt_lamp_in_* / rt_lamp_out / rt_lamp_main). New in the linker: three stores, a u32 global and a float out, and the edit of a
//  phi's operand in place, which neither patcher has needed (they replace a result).
//
// Why SPIR-V and not the recompiler's IR: as rt_gi_spirv.h. This runs where a kept program's module is made (vk_progcache.cpp), after
// the other two, which do not touch the loop or its tail.
#pragma once

#include <cstdint>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// (rt_refl_spirv.h's instruction walk, shape_of / ids_of, shared as it is, nothing of that header changed; its unused variable
// glsl_seen is no fault of this header's, so a build that makes warnings errors is not stopped by it here)
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-variable"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "rt_refl_spirv.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace rt_lamp_spirv {

constexpr uint32_t kRecordBytes = 96;        // (the lamp list's record; its 16-byte header comes first)
constexpr uint32_t kHeaderBytes = 16;
constexpr uint32_t kSkipType = 5;            // (the record's word 0: 5 = skip the record)
constexpr uint32_t kListBaseWord = 328, kClusterBaseWord = 324;   // (cbuf 0's words that hold the two lists' addresses, in either order
                                                                  //  by program: the lamp list's is the one the record's address is made from)
constexpr uint32_t kColourBytes = 16;        // (the record's bytes 16.. = words 4..6: the colour; 32.. = words 8..10: the position)
constexpr uint32_t kPositionBytes = 32;
constexpr uint32_t kVersion = 1;

enum class Reason : uint8_t {
    kFound = 0,
    kNotSpirv, kBroken, kNotFragment, kEntry,
    kNoLampLoop,           // (no record fetch at all: the program has no lamp loop)
    kNoTypeTest,           // (a fetch, but no `!= 5` of the record's word 0 through the fetch's address)
    kSeveralTypeTests,     // (two of them)
    kNoLoop,               // (the type test is not in a loop whose counter the lamp branch tests)
    kNoLampBranch,         // (no `counter != 0` selection around the test)
    kSeveralLampBranches,  // (two candidates for it)
    kJoin,                 // (the selection's merge is not entered by the sun path and one lamp block only)
    kJoinPhi,              // (a phi of the join has not two operands, or not from those two blocks)
    kNoColour,             // (no phi of the join whose lamp operand is each of the record's colour words)
    kNoSurface,            // (no `surface - position` of the lamp's position words)
    kSeveralSurfaces,      // (two different ids for one axis)
    kScope,                // (a value the patch needs is not defined before the join)
    // (what lamp_patch adds)
    kVisibility,           // (the visibility function's module is not usable)
    kOlderSpirv,           // (the module is an older SPIR-V than the function's)
    kPatched,              // (the module carries the patch already)
    kTypes,                // (a type the patch reads is not the one it needs: the list's index, the floats)
    kLinker,               // (an instruction of the function the linker does not know)
    kTypeWord,             // (the record's word 0 is not a u32 load defined in a block that dominates the patch)
    kCount
};
inline const char* reason_text(Reason r) {
    static const char* const text[] = {
        "found", "not SPIR-V", "a broken instruction", "not a fragment module", "not one entry point with a body",
        "no lamp loop", "no type test of the lamp record", "several type tests of the lamp record",
        "the type test is not in a loop with a lamp branch", "no lamp branch around the type test",
        "several lamp branches around the type test", "the lamp branch's merge is not entered by two paths",
        "a phi of the join is not of its two paths", "no colour phis in the join",
        "no surface position", "several ids for the surface position", "a value is not defined before the join",
        "the visibility function is not usable", "an older SPIR-V than the visibility function's", "already patched",
        "a type the patch needs is not the module's", "an instruction of the visibility function the linker does not know",
        "the lamp record's type word is not a u32 load defined before the patch"};
    return static_cast<size_t>(r) < sizeof text / sizeof *text ? text[static_cast<size_t>(r)] : "?";
}

/// One of the join's colour phis. channel 0, 1, 2: the record's colour word it carries (r, g, b); result: the phi's id (a u32 bit
/// pattern); lamp_pair 0 or 1: which of its two (value, block) pairs is the lamp path's; at: the phi's first word in the module;
/// uses: its uses that are not phi operands (what the patch replaces)
struct ColourPhi {
    uint32_t channel = 0, result = 0, lamp_value = 0, sun_value = 0, lamp_pair = 0, uses = 0;
    size_t at = 0;
};

struct LampSite {
    Reason reason = Reason::kNoLampLoop;
    // the loop
    uint32_t loop_header = 0, loop_merge = 0, loop_continue = 0;   // (labels)
    uint32_t counter = 0;                                          // (the header's phi: the iteration, 0 = the sun)
    // the branch that says "this iteration is a lamp", the lamp path and the join
    uint32_t branch_block = 0;                                     // (S's label; its selection merge is the join)
    uint32_t lamp_test = 0;                                        // (S's condition, a bool: counter != 0)
    uint32_t lamp_entry = 0, lamp_exit = 0;                        // (labels: S's true edge's block, the join's predecessor on that path)
    uint32_t join = 0;                                             // (J's label)
    size_t exit_at = 0;                                            // (the word of lamp_exit's terminator: where lamp_patch inserts)
    size_t join_at = 0, join_end = 0;                              // (the words of J's label, and of J's first instruction that is no phi)
    // the record
    uint32_t packed_index = 0;                                     // (the cluster list's entry: the record's index in its low 16 bits)
    uint32_t list_var = 0;                                         // (the lamp list's storage block variable)
    uint32_t list_ptr_type = 0, list_zero = 0;                     // (the access chain's result type, and its first index: 0, the block's array)
    uint32_t type_test = 0, type_word = 0;                         // (the `!= 5` and the load of the record's word 0)
    uint32_t record_word = 0;                                      // (the word index of the record's word 0 in the list, a u32; every word
                                                                   //  of the record is the chain (list_var, list_zero, record_word + n))
    uint32_t list_base_word = 0;                                   // (cbuf 0's word the list's address is read from: 324 or 328, by program)
    bool fields_by_call = false;                                   // (the record's fields are loaded through a function on a 64-bit address, not the block)
    uint32_t u32_type = 0, f32_type = 0, bool_type = 0;
    // the light's colour: the join's phis that carry the record's words 4, 5 and 6 and are read (one or two for each channel: a
    // program that keeps two copies of a channel has both here, and both are scaled)
    std::vector<ColourPhi> colour;
    // the surface position, world space, u32 bit patterns of the floats x, y, z (the loop's header's phis)
    uint32_t surface[3] = {0, 0, 0};
    // the shader's own loads of the lamp's position (the record's words 8..11, a v4u32 call): the surface is paired by them
    uint32_t position_call = 0;
};

namespace detail {
namespace rd = rt_refl_spirv::detail;
enum : uint32_t {
    OpBitcast = 124, OpIAdd = 128, OpFAdd = 129, OpISub = 130, OpIMul = 132, OpIAddCarry = 149, OpLogicalNot = 168, OpINotEqual = 171, OpShiftRightLogical = 194,
    OpBitwiseXor = 198, OpBitwiseAnd = 199, OpBitFieldUExtract = 203, OpSwitch = 251,
};
constexpr uint32_t kStorageBuffer = 12, kUniform = 2, kBinding = 33, kSignBit = 0x80000000u;

struct Module {
    const uint32_t* w = nullptr;
    size_t n = 0;
    std::vector<uint32_t> at;                          // (each instruction's first word)
    std::vector<int32_t> def;                          // (id -> the instruction that defines it, -1: none)
    std::unordered_map<uint32_t, uint32_t> value;      // (32-bit integer constants: id -> value)
    std::unordered_set<uint32_t> ints;                 // (the 32-bit integer types)
    uint32_t bound = 0;
    uint32_t op(uint32_t i) const { return w[at[i]] & 0xffff; }
    uint32_t len(uint32_t i) const { return w[at[i]] >> 16; }
    const uint32_t* a(uint32_t i) const { return w + at[i]; }
    int32_t def_of(uint32_t id) const { return id < def.size() ? def[id] : -1; }
    /// the defining instruction's words when it is opcode `code`, else null
    const uint32_t* is(uint32_t id, uint32_t code) const {
        const int32_t d = def_of(id);
        return d >= 0 && op(static_cast<uint32_t>(d)) == code ? a(static_cast<uint32_t>(d)) : nullptr;
    }
    bool constant(uint32_t id, uint32_t* v) const {
        const auto c = value.find(id);
        if (c == value.end()) return false;
        *v = c->second;
        return true;
    }
    bool constant_is(uint32_t id, uint32_t v) const {
        uint32_t c = 0;
        return constant(id, &c) && c == v;
    }
};

inline Reason read_module(const uint32_t* w, size_t n, Module& m) {
    if (n < 6 || w[0] != rd::kMagic) return Reason::kNotSpirv;
    m.w = w, m.n = n, m.bound = w[3];
    if (m.bound > (1u << 26)) return Reason::kBroken;
    m.def.assign(m.bound, -1);
    for (size_t at = 5; at < n;) {
        const uint32_t count = w[at] >> 16, code = w[at] & 0xffff;
        if (!count || at + count > n) return Reason::kBroken;
        const uint32_t index = static_cast<uint32_t>(m.at.size());
        m.at.push_back(static_cast<uint32_t>(at));
        const uint32_t* a = w + at;
        const rd::Shape s = rd::shape_of(code);
        if (s.result > 0 && count > static_cast<uint32_t>(s.result) && a[s.result] < m.bound) m.def[a[s.result]] = static_cast<int32_t>(index);
        if (code == rd::OpTypeInt && count == 4 && a[2] == 32) m.ints.insert(a[1]);
        if (code == rd::OpConstant && count == 4 && m.ints.count(a[1])) m.value[a[2]] = a[3];
        at += count;
    }
    return Reason::kFound;
}

/// f(id) for every id a value-computing instruction reads: the operands a cone of a value is walked through (memory, phis and
/// everything that is not a value are leaves)
template <class F>
inline void value_operands(const uint32_t* a, F&& f) {
    const uint32_t count = a[0] >> 16, code = a[0] & 0xffff;
    if ((code >= 109 && code <= 122) || code == OpBitcast || (code >= 126 && code <= 152) || (code >= 154 && code <= 191) ||
        (code >= 194 && code <= 205)) {
        for (uint32_t i = 3; i < count; i++) f(a[i]);
        return;
    }
    switch (code) {
    case rd::OpLoad: case rd::OpCompositeExtract: if (count > 3) f(a[3]); break;
    case rd::OpAccessChain: case rd::OpInBoundsAccessChain: case rd::OpCompositeConstruct:
        for (uint32_t i = 3; i < count; i++) f(a[i]);
        break;
    case rd::OpFunctionCall: for (uint32_t i = 4; i < count; i++) f(a[i]); break;
    case rd::OpExtInst: for (uint32_t i = 5; i < count; i++) f(a[i]); break;
    }
}

/// One function's blocks, in the module's order (a block comes after the blocks that dominate it), their edges and dominators
struct Block {
    uint32_t label = 0, first = 0, term = 0;   // (instruction indices: the label, and the terminator)
    uint32_t merge_op = 0, merge = 0, cont = 0;
    std::vector<uint32_t> succ;                // (block indices)
};
struct Function {
    const Module& m;
    std::vector<Block> b;
    std::vector<std::vector<uint32_t>> preds;
    std::vector<int32_t> idom;
    std::unordered_map<uint32_t, uint32_t> by_label;
    std::vector<uint32_t> block_of;            // (instruction index -> block index, ~0u outside the function)
    uint32_t first = 0, end = 0;               // (the function's instructions: [first, end))

    explicit Function(const Module& mod) : m(mod) {}
    bool read(uint32_t entry_id) {
        const uint32_t count = static_cast<uint32_t>(m.at.size());
        for (uint32_t i = 0; i < count; i++)
            if (m.op(i) == rd::OpFunction && m.a(i)[2] == entry_id) first = i;
        if (!first) return false;
        end = first;
        while (end < count && m.op(end) != rd::OpFunctionEnd) end++;
        if (end >= count) return false;
        block_of.assign(count, ~0u);
        for (uint32_t i = first; i < end; i++) {
            const uint32_t code = m.op(i);
            if (code == rd::OpLabel) {
                Block nb;
                nb.label = m.a(i)[1], nb.first = i;
                by_label[nb.label] = static_cast<uint32_t>(b.size());
                b.push_back(std::move(nb));
            }
            if (b.empty()) continue;
            block_of[i] = static_cast<uint32_t>(b.size() - 1);
            Block& cur = b.back();
            const uint32_t* a = m.a(i);
            switch (code) {
            case rd::OpSelectionMerge: cur.merge_op = code, cur.merge = a[1]; break;
            case rd::OpLoopMerge: cur.merge_op = code, cur.merge = a[1], cur.cont = a[2]; break;
            case rd::OpBranch: cur.term = i, cur.succ = {a[1]}; break;
            case rd::OpBranchConditional: cur.term = i, cur.succ = {a[2], a[3]}; break;
            case OpSwitch:
                cur.term = i, cur.succ = {a[2]};
                for (uint32_t k = 4; k < m.len(i); k += 2) cur.succ.push_back(a[k]);
                break;
            case rd::OpReturn: case rd::OpReturnValue: case rd::OpKill: case rd::OpUnreachable: cur.term = i; break;
            }
        }
        // (labels to block indices; an edge to a label that is not here is a broken function)
        preds.assign(b.size(), {});
        for (uint32_t k = 0; k < b.size(); k++) {
            if (!b[k].term) return false;
            for (uint32_t& s : b[k].succ) {
                const auto t = by_label.find(s);
                if (t == by_label.end()) return false;
                preds[t->second].push_back(k);
            }
        }
        return !b.empty() && dominators();
    }
    bool dominators() {
        idom.assign(b.size(), -1);
        idom[0] = 0;
        const size_t cap = b.size() * 64 + 1024;
        size_t steps = 0;
        for (bool changed = true; changed;) {
            changed = false;
            for (uint32_t k = 1; k < b.size(); k++) {
                int32_t pick = -1;
                for (const uint32_t p : preds[k]) {
                    if (idom[p] < 0) continue;
                    if (pick < 0) { pick = static_cast<int32_t>(p); continue; }
                    int32_t x = static_cast<int32_t>(p), y = pick;
                    while (x != y) {   // (the module's order is a valid one for the walk: a dominator comes before what it dominates)
                        while (x > y) x = idom[static_cast<size_t>(x)];
                        while (y > x) y = idom[static_cast<size_t>(y)];
                        if (++steps > cap) return false;
                    }
                    pick = x;
                }
                if (pick != idom[k]) idom[k] = pick, changed = true;
            }
            if (++steps > cap) return false;
        }
        return true;
    }
    uint32_t block_index(uint32_t label) const {
        const auto t = by_label.find(label);
        return t == by_label.end() ? ~0u : t->second;
    }
    bool dominates(uint32_t a, uint32_t c) const {   // (blocks, by index: a dominates c, a block dominating itself)
        for (size_t guard = 0; guard <= b.size(); guard++) {
            if (c == a) return true;
            if (!c || idom[c] < 0) return false;
            c = static_cast<uint32_t>(idom[c]);
        }
        return false;
    }
    /// the block that defines an id, ~0u when it is not defined in this function (a global, a constant)
    uint32_t block_of_id(uint32_t id) const {
        const int32_t d = m.def_of(id);
        return d < 0 ? ~0u : block_of[static_cast<size_t>(d)];
    }
    /// the blocks reached from `from` without entering `stop`
    std::vector<uint8_t> reach(uint32_t from, uint32_t stop) const {
        std::vector<uint8_t> seen(b.size(), 0);
        std::vector<uint32_t> todo{from};
        seen[from] = 1;
        while (!todo.empty()) {
            const uint32_t k = todo.back();
            todo.pop_back();
            for (const uint32_t s : b[k].succ) {
                const uint32_t t = block_index(s);
                if (t == ~0u || t == stop || seen[t]) continue;
                seen[t] = 1, todo.push_back(t);
            }
        }
        return seen;
    }
};

/// a bounded walk of the values an id is computed from; visit(instruction index) for each, false from it stops the walk
template <class F>
inline void cone(const Module& m, uint32_t root, size_t budget, F&& visit) {
    std::unordered_set<uint32_t> seen;
    std::vector<uint32_t> todo{root};
    while (!todo.empty() && budget--) {
        const uint32_t id = todo.back();
        todo.pop_back();
        const int32_t d = m.def_of(id);
        if (d < 0 || !seen.insert(id).second) continue;
        if (!visit(static_cast<uint32_t>(d))) continue;
        value_operands(m.a(static_cast<uint32_t>(d)), [&](uint32_t o) { todo.push_back(o); });
    }
}

/// id = the sum of the ids in `leaves` and the constant `k` (additions only, through the module's constants)
inline void linear(const Module& m, uint32_t id, uint32_t* k, std::vector<uint32_t>& leaves, int depth = 0) {
    uint32_t c = 0;
    if (m.constant(id, &c)) { *k += c; return; }
    const uint32_t* d = m.is(id, OpIAdd);
    if (d && depth < 16) { linear(m, d[3], k, leaves, depth + 1), linear(m, d[4], k, leaves, depth + 1); return; }
    leaves.push_back(id);
}

/// Where in the list the instruction `i` (a field load of the lamp's record) reads, in bytes from the list's start (a record's 16-byte
/// header included), or false when it is no such load. Two spellings, one program family each: a call on a 64-bit global
/// address, `bitcast u64 (construct (extract 0 (iaddcarry base offset)) hi)`, and a load of the list's block at an index
/// `(base + offset - masked) >> 4` (a v4u32) or `>> 2`; `offset` is linear in the module's constants either way
inline bool field_offset(const Module& m, uint32_t i, const std::unordered_set<uint32_t>& list_vars, uint32_t* k) {
    const uint32_t* c = m.a(i);
    uint32_t sum_id = 0;
    if (m.op(i) == rd::OpFunctionCall && m.len(i) == 5) {
        const uint32_t* cast = m.is(c[4], OpBitcast);
        const uint32_t* build = cast ? m.is(cast[3], rd::OpCompositeConstruct) : nullptr;
        const uint32_t* low = build && (build[0] >> 16) >= 5 ? m.is(build[3], rd::OpCompositeExtract) : nullptr;
        const uint32_t* sum = low && low[0] >> 16 == 5 && low[4] == 0 ? m.is(low[3], OpIAddCarry) : nullptr;
        if (!sum) return false;
        // (the base is the operand that is a piece of a load; the other is the offset)
        const auto is_base = [&](uint32_t id) {
            const uint32_t* e = m.is(id, rd::OpCompositeExtract);
            return e && m.is(e[3], rd::OpLoad);
        };
        sum_id = is_base(sum[3]) ? sum[4] : sum[3];
    } else if (m.op(i) == rd::OpLoad) {
        const uint32_t* chain = m.is(c[3], rd::OpAccessChain);
        const uint32_t* shift = chain && chain[0] >> 16 == 6 && list_vars.count(chain[3]) ? m.is(chain[5], OpShiftRightLogical) : nullptr;
        const uint32_t* diff = shift && (m.constant_is(shift[4], 4) || m.constant_is(shift[4], 2)) ? m.is(shift[3], OpISub) : nullptr;
        if (!diff) return false;
        // (base + offset: the operand of the sum that is a piece of a load is the base)
        const uint32_t* add = m.is(diff[3], OpIAdd);
        if (!add) return false;
        const auto is_base = [&](uint32_t id) {
            const uint32_t* e = m.is(id, rd::OpCompositeExtract);
            return e && m.is(e[3], rd::OpLoad);
        };
        sum_id = is_base(add[3]) ? add[4] : add[3];
    } else {
        return false;
    }
    std::vector<uint32_t> leaves;
    *k = 0;
    linear(m, sum_id, k, leaves);
    return !leaves.empty();
}

/// Expand a value through the phis of the lamp path (blocks marked in `region`; a phi outside it, the loop's own state, is no
/// leaf and not walked); true when `any(leaf's instruction index)` for a leaf
template <class F>
inline bool phi_leaves(const Function& f, const std::vector<uint8_t>& region, uint32_t id, F&& any) {
    const Module& m = f.m;
    std::unordered_set<uint32_t> seen;
    std::vector<uint32_t> todo{id};
    size_t budget = 4096;
    while (!todo.empty() && budget--) {
        const uint32_t v = todo.back();
        todo.pop_back();
        if (!seen.insert(v).second) continue;
        const uint32_t* p = m.is(v, rd::OpPhi);
        if (p) {
            const uint32_t home = f.block_of_id(v), count = p[0] >> 16;
            if (home == ~0u || !region[home]) continue;
            for (uint32_t i = 3; i + 1 < count; i += 2) todo.push_back(p[i]);
        } else if (m.def_of(v) >= 0 && any(static_cast<uint32_t>(m.def_of(v)))) {
            return true;
        }
    }
    return false;
}

inline Reason find(const uint32_t* w, size_t n, LampSite& site) {
    using namespace rd;
    Module m;
    if (const Reason r = read_module(w, n, m); r != Reason::kFound) return r;
    uint32_t entry_id = 0, entries = 0, u32 = 0, f32 = 0, boolean = 0, model = 0;
    std::unordered_map<uint32_t, uint32_t> var_class;   // (variable -> storage class)
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> slot;   // (variable -> descriptor set, binding)
    for (uint32_t i = 0; i < m.at.size(); i++) {
        const uint32_t* a = m.a(i);
        switch (m.op(i)) {
        case OpEntryPoint: entries++, model = a[1], entry_id = a[2]; break;
        case OpTypeFloat: if (a[2] == 32 && !f32) f32 = a[1]; break;
        case OpTypeBool: boolean = a[1]; break;
        case OpTypeInt: if (a[2] == 32 && a[3] == 0 && !u32) u32 = a[1]; break;
        case OpVariable: var_class[a[2]] = a[3]; break;
        case OpDecorate:
            if (m.len(i) == 4 && a[2] == kDescriptorSet) slot[a[1]].first = a[3];
            if (m.len(i) == 4 && a[2] == kBinding) slot[a[1]].second = a[3];
            break;
        }
    }
    if (entries != 1 || !entry_id) return Reason::kEntry;
    if (model != kFragment) return Reason::kNotFragment;

    // ---- the record fetch: IMul(BitFieldUExtract(packed, 0, 16), 96) anywhere, or this is no lamp loop ----
    bool fetch = false;
    for (uint32_t i = 0; i < m.at.size() && !fetch; i++) {
        if (m.op(i) != OpIMul || m.len(i) != 5) continue;
        const uint32_t* a = m.a(i);
        for (int s = 0; s < 2; s++) {
            const uint32_t* x = m.is(a[3 + s], OpBitFieldUExtract);
            if (x && m.constant_is(a[4 - s], kRecordBytes) && m.constant_is(x[4], 0) && m.constant_is(x[5], 16)) fetch = true;
        }
    }
    if (!fetch) return Reason::kNoLampLoop;

    Function f(m);
    if (!f.read(entry_id)) return Reason::kEntry;

    // ---- the type test: `list[word] != 5`, the word's address made as the fetch makes it ----
    struct Test { uint32_t at, type_word, chain, index, packed, var, base_word; };
    std::vector<Test> tests;
    for (uint32_t i = f.first; i < f.end; i++) {
        if (m.op(i) != OpINotEqual || m.len(i) != 5) continue;
        const uint32_t* t = m.a(i);
        for (int s = 0; s < 2; s++) {
            if (!m.constant_is(t[4 - s], kSkipType)) continue;
            const uint32_t* load = m.is(t[3 + s], OpLoad);
            const uint32_t* chain = load ? m.is(load[3], OpAccessChain) : nullptr;
            if (!chain || chain[0] >> 16 != 6) continue;   // (the block's array, then the word: two indices)
            const auto cls = var_class.find(chain[3]);
            if (cls == var_class.end() || (cls->second != kStorageBuffer && cls->second != kUniform)) continue;
            // (the word's index: shifted right by 2 from a sum made of the fetch's pieces)
            bool times_96 = false;
            uint32_t packed = 0, base_word = 0;
            cone(m, chain[5], 512, [&](uint32_t d) {
                const uint32_t* a = m.a(d);
                if (m.op(d) == OpIMul) {
                    for (int q = 0; q < 2; q++) {
                        const uint32_t* x = m.is(a[3 + q], OpBitFieldUExtract);
                        if (x && m.constant_is(a[4 - q], kRecordBytes) && m.constant_is(x[4], 0) && m.constant_is(x[5], 16))
                            times_96 = true, packed = x[3];
                    }
                } else if (m.op(d) == OpLoad) {
                    const uint32_t* c = m.is(a[3], OpAccessChain);
                    const auto k = c ? var_class.find(c[3]) : var_class.end();
                    if (c && c[0] >> 16 == 6 && k != var_class.end() && k->second == kUniform &&
                        (m.constant_is(c[5], kListBaseWord) || m.constant_is(c[5], kClusterBaseWord)))
                        m.constant(c[5], &base_word);
                    return false;   // (memory: not walked through)
                }
                return true;
            });
            // (the packed index is an entry of the other list: the cluster's)
            const uint32_t* entry = packed ? m.is(packed, OpLoad) : nullptr;
            const uint32_t* entry_chain = entry ? m.is(entry[3], OpAccessChain) : nullptr;
            if (times_96 && base_word && entry_chain && entry_chain[3] != chain[3])
                tests.push_back({i, t[3 + s], load[3], chain[5], packed, chain[3], base_word});
        }
    }
    if (tests.empty()) return Reason::kNoTypeTest;
    if (tests.size() > 1) return Reason::kSeveralTypeTests;
    const Test& test = tests[0];
    const uint32_t test_block = f.block_of[test.at];
    const uint32_t* chain = m.is(test.chain, OpAccessChain);
    // (the list's block can be declared more than once, as u32s and as v4u32s, at one set and binding: the translator's two views of it)
    std::unordered_set<uint32_t> list_vars;
    list_vars.insert(test.var);
    if (const auto mine = slot.find(test.var); mine != slot.end())
        for (const auto& v : slot)
            if (v.second == mine->second && var_class.count(v.first)) list_vars.insert(v.first);

    // ---- the lamp branch: a selection S whose merge J is its false edge, on `counter != 0` of a loop header's phi, the test inside ----
    struct Branch { uint32_t block, join, entry, counter, cond; };
    std::vector<Branch> branches;
    for (uint32_t k = 0; k < f.b.size(); k++) {
        const Block& blk = f.b[k];
        if (blk.merge_op != OpSelectionMerge || m.op(blk.term) != OpBranchConditional) continue;
        const uint32_t* t = m.a(blk.term);
        if (t[3] != blk.merge || t[2] == blk.merge) continue;
        const uint32_t* c = m.is(t[1], OpINotEqual);
        if (!c) continue;
        uint32_t counter = 0;
        if (m.constant_is(c[4], 0)) counter = c[3];
        else if (m.constant_is(c[3], 0)) counter = c[4];
        const uint32_t* phi = counter ? m.is(counter, OpPhi) : nullptr;
        if (!phi) continue;
        const uint32_t home = f.block_of_id(counter);
        if (home == ~0u || f.b[home].merge_op != OpLoopMerge) continue;
        const uint32_t entry = f.block_index(t[2]), join = f.block_index(blk.merge);
        if (entry == ~0u || join == ~0u || !f.dominates(entry, test_block) || test_block == join) continue;
        branches.push_back({k, join, entry, counter, t[1]});
    }
    if (branches.empty()) return Reason::kNoLampBranch;
    if (branches.size() > 1) return Reason::kSeveralLampBranches;
    const Branch& br = branches[0];
    const uint32_t header = f.block_of_id(br.counter);
    {   // (the test is in the loop: reached from the header without passing its merge)
        const uint32_t merge = f.block_index(f.b[header].merge);
        if (merge == ~0u) return Reason::kNoLoop;
        if (!f.reach(header, merge)[test_block] || !f.dominates(header, test_block)) return Reason::kNoLoop;
    }

    // ---- the join: entered by S (the sun path) and by one block of the lamp path ----
    const std::vector<uint8_t> region = f.reach(br.entry, br.join);
    const uint32_t join = br.join;
    if (f.preds[join].size() != 2) return Reason::kJoin;
    uint32_t lamp_exit = ~0u;
    for (const uint32_t p : f.preds[join]) {
        if (p == br.block) continue;
        lamp_exit = p;
    }
    if (lamp_exit == ~0u || !region[lamp_exit] || f.preds[join][0] == f.preds[join][1]) return Reason::kJoin;
    if (m.op(f.b[lamp_exit].term) != rd::OpBranch) return Reason::kJoin;   // (the patch goes before a plain branch to the join)
    uint32_t phi_end = f.b[join].first + 1;
    while (phi_end < f.end && m.op(phi_end) == OpPhi) phi_end++;
    const uint32_t sun_label = f.b[br.block].label, lamp_label = f.b[lamp_exit].label;
    for (uint32_t i = f.b[join].first + 1; i < phi_end; i++) {
        const uint32_t* p = m.a(i);
        const bool pair = m.len(i) == 7 && ((p[4] == sun_label && p[6] == lamp_label) || (p[4] == lamp_label && p[6] == sun_label));
        if (!pair) return Reason::kJoinPhi;
    }

    // ---- the record's word index: made on the lamp path, before its last block ----
    const uint32_t word_block = f.block_of_id(chain[5]), test_home = f.block_of_id(m.a(test.at)[2]);
    if (word_block == ~0u || !f.dominates(word_block, lamp_exit) || !region[word_block]) return Reason::kScope;
    if (test_home == ~0u || !f.dominates(test_home, lamp_exit)) return Reason::kScope;   // (the type test is read again where the patch goes)
    {   // (the record's word 0 is stored where the patch goes: a load, in a block that dominates it)
        const uint32_t type_home = f.block_of_id(test.type_word);
        if (!m.is(test.type_word, OpLoad) || type_home == ~0u || !f.dominates(type_home, lamp_exit)) return Reason::kTypeWord;
    }

    // ---- the shader's own loads of the lamp's colour and position: calls on the list's address, 32 and 48 bytes past a record's start ----
    std::unordered_set<uint32_t> colour_calls, position_calls;
    bool by_call = false;
    for (uint32_t k = 0; k < f.b.size(); k++) {
        if (!region[k]) continue;
        for (uint32_t i = f.b[k].first; i < f.b[k].term; i++) {
            uint32_t off = 0;
            if (!field_offset(m, i, list_vars, &off)) continue;
            const uint32_t id = m.a(i)[2];
            if (off == kHeaderBytes + kColourBytes) colour_calls.insert(id), by_call = m.op(i) == OpFunctionCall;
            else if (off == kHeaderBytes + kPositionBytes) position_calls.insert(id);
        }
    }
    if (colour_calls.empty()) return Reason::kNoColour;
    if (position_calls.empty()) return Reason::kNoSurface;

    // ---- the colour phis: the lamp's operand is, through phis of the lamp path, the record's word 4 + c; and something reads it ----
    bool have[3] = {false, false, false};
    for (uint32_t i = f.b[join].first + 1; i < phi_end; i++) {
        const uint32_t* p = m.a(i);
        const uint32_t lamp_pair = p[4] == lamp_label ? 0 : 1;
        const uint32_t value = p[3 + 2 * lamp_pair];
        for (uint32_t c = 0; c < 3; c++) {
            const bool is = phi_leaves(f, region, value, [&](uint32_t d) {
                const uint32_t* e = m.a(d);
                return m.op(d) == OpCompositeExtract && m.len(d) == 5 && e[4] == c && colour_calls.count(e[3]);
            });
            if (!is) continue;
            // (a phi that is only the loop's state, never read by an instruction: not the light's colour)
            uint32_t uses = 0;
            for (uint32_t j = f.first; j < f.end; j++) {
                if (m.op(j) == OpPhi) continue;
                rd::ids_of(m.a(j), [&](uint32_t word) {
                    if (word >= 3 && m.a(j)[word] == p[2]) uses++;
                });
            }
            if (!uses) continue;
            have[c] = true;
            site.colour.push_back({c, p[2], value, p[3 + 2 * (1 - lamp_pair)], lamp_pair, uses, m.at[i]});
        }
    }
    if (!have[0] || !have[1] || !have[2]) return Reason::kNoColour;

    // ---- the surface position: `surface - position word k`, an fadd of a bitcast and the negated word, on the lamp path ----
    uint32_t surface[3] = {0, 0, 0};
    bool many = false;
    for (uint32_t k = 0; k < f.b.size(); k++) {
        if (!region[k]) continue;
        for (uint32_t i = f.b[k].first; i < f.b[k].term; i++) {
            if (m.op(i) != OpFAdd) continue;
            const uint32_t* a = m.a(i);
            for (int s = 0; s < 2; s++) {
                const uint32_t* surf = m.is(a[3 + s], OpBitcast);
                const uint32_t* neg = m.is(a[4 - s], OpBitcast);
                const uint32_t* flip = neg ? m.is(neg[3], OpBitwiseXor) : nullptr;
                if (!surf || !flip) continue;
                for (int q = 0; q < 2; q++) {
                    const uint32_t* word = m.is(flip[3 + q], OpCompositeExtract);
                    if (!word || word[0] >> 16 != 5 || !m.constant_is(flip[4 - q], kSignBit) || !position_calls.count(word[3]) || word[4] > 2)
                        continue;
                    if (surface[word[4]] && surface[word[4]] != surf[3]) many = true;
                    surface[word[4]] = surf[3];
                    site.position_call = word[3];
                }
            }
        }
    }
    if (!surface[0] || !surface[1] || !surface[2]) return Reason::kNoSurface;
    if (many) return Reason::kSeveralSurfaces;
    for (const uint32_t s : surface) {   // (what the call is given must be there where the lamp path ends)
        const uint32_t home = f.block_of_id(s);
        if (home != ~0u && !f.dominates(home, lamp_exit)) return Reason::kScope;
    }

    const Block& hb = f.b[header];
    site.loop_header = hb.label, site.loop_merge = hb.merge, site.loop_continue = hb.cont;
    site.counter = br.counter;
    site.branch_block = f.b[br.block].label, site.lamp_test = br.cond;
    site.lamp_entry = f.b[br.entry].label, site.lamp_exit = lamp_label;
    site.exit_at = m.at[f.b[lamp_exit].term];
    site.join = f.b[join].label, site.join_at = m.at[f.b[join].first], site.join_end = m.at[phi_end];
    site.list_base_word = test.base_word, site.fields_by_call = by_call;
    site.packed_index = test.packed, site.list_var = test.var, site.list_ptr_type = chain[1], site.list_zero = chain[4];
    site.type_test = m.a(test.at)[2], site.type_word = test.type_word, site.record_word = chain[5];
    site.u32_type = u32, site.f32_type = f32, site.bool_type = boolean;
    for (int k = 0; k < 3; k++) site.surface[k] = surface[k];
    return Reason::kFound;
}
}   // namespace detail

/// in: a fragment module. out: the lamp loop's patch site when the module has one (true); else out.reason says what was
/// missing (kNoLampLoop is a program with no lamp light, and no fault) and *why is its text
inline bool lamp_find(const uint32_t* words, size_t count, LampSite& out, const char** why = nullptr) {
    out = LampSite{};
    const Reason r = detail::find(words, count, out);
    if (r != Reason::kFound) out = LampSite{};
    out.reason = r;
    if (why) *why = reason_text(out.reason);
    return out.reason == Reason::kFound;
}

// ---- the rewrite ------------------------------------------------------------------------------------------------------
// COPIED from rt_refl_spirv.h (which is not changed): the shape of Lookup (here Visibility: the compiled function read once,
// its capabilities, extensions, decorations, globals and functions by their place, main left out, its entry and globals found by
// name), the id remapping (a type the module has keeps the module's id, everything else gets a new one), the keyed type map, the
// entry point's interface growth and the walk that copies the module with insertions. Differences: the names (rt_lamp_*), the
// binding is moved too, not the set alone, the new extensions and import go after the module's own extensions (the order
// SPIR-V wants), the interface grows only from SPIR-V 1.4, a marker (OpModuleProcessed) says a module is patched, and the
// insertion is a block of instructions before the lamp path's last terminator plus the edit of three phi operands, which the
// reflection's replace-a-result walk does not have. Shared, by include: shape_of / ids_of / one_of_a_kind / Out.

constexpr uint32_t kBindings = 2;        // (rt_lamp_visibility.frag's: the frame's block, the top level)
constexpr uint32_t kAlphaBindings = 4;   // (the ALPHA build's: and the instances' table and the cut-outs' bits, two storage buffers, as
                                         //  rt_refl_spirv.h's last two. Nothing here is specific to them: every global of the function and
                                         //  every decoration is linked, the set is rewritten and the binding moved, so a build without them
                                         //  links as it did)
constexpr uint32_t kPlaceholderSet = 7;

/// shaders/rt_lamp_visibility.frag's module, read once
struct Visibility {
    const uint32_t* w = nullptr;
    size_t n = 0;
    bool ok = false;
    const char* why = "not read";
    uint32_t version = 0, bound = 0, glsl = 0, main = 0, entry = 0;
    uint32_t in_pos = 0, in_surface = 0, in_type = 0, out = 0;   // (the four globals the call goes through)
    uint32_t t_vec3 = 0, t_u32 = 0, t_f32 = 0, t_void = 0;
    std::vector<uint32_t> capabilities;
    std::vector<size_t> extensions, decorations, globals, functions;   // (instructions, by their place in w)

    Visibility() = default;
    Visibility(const uint32_t* words, size_t count) { read(words, count); }
    bool read(const uint32_t* words, size_t count) {
        namespace rd = rt_refl_spirv::detail;
        w = words, n = count, ok = false;
        if (n < 6 || w[0] != rd::kMagic) return why = "the function is not SPIR-V", false;
        version = w[1], bound = w[3];
        std::unordered_map<uint32_t, uint32_t> pointee, var_type;
        bool in_function = false, in_main = false;
        for (size_t at = 5; at < n;) {
            const uint32_t count_ = w[at] >> 16, code = w[at] & 0xffff;
            if (!count_ || at + count_ > n) return why = "the function: a broken instruction", false;
            const uint32_t* a = &w[at];
            switch (code) {
            case rd::OpCapability: capabilities.push_back(a[1]); break;
            case rd::OpExtension: extensions.push_back(at); break;
            case rd::OpExtInstImport: glsl = a[1]; break;
            case rd::OpEntryPoint: main = a[2]; break;
            case rd::OpMemoryModel: case rd::OpExecutionMode: case rd::OpSource: case rd::OpSourceContinued: case rd::OpSourceExtension:
            case rd::OpMemberName: case rd::OpString: case rd::OpLine: case rd::OpNoLine: case rd::OpModuleProcessed:
                break;
            case rd::OpName:
                if (rd::name_is(a, count_, "rt_lamp_in_pos")) in_pos = a[1];
                else if (rd::name_is(a, count_, "rt_lamp_in_surface")) in_surface = a[1];
                else if (rd::name_is(a, count_, "rt_lamp_in_type")) in_type = a[1];
                else if (rd::name_is(a, count_, "rt_lamp_out")) out = a[1];
                else if (rd::name_is(a, count_, "rt_lamp_main(", true)) entry = a[1];
                break;
            case rd::OpDecorate: case rd::OpMemberDecorate: decorations.push_back(at); break;
            case rd::OpFunction:
                in_function = true, in_main = a[2] == main;
                if (!in_main) functions.push_back(at);
                break;
            case rd::OpFunctionEnd:
                if (!in_main) functions.push_back(at);
                in_function = in_main = false;
                break;
            default:
                if (!rd::shape_of(code).known()) return why = "the function: an instruction the linker does not know", false;
                if (in_function) {
                    if (!in_main) functions.push_back(at);
                } else {
                    if (code == rd::OpTypePointer) pointee[a[1]] = a[3];
                    if (code == rd::OpVariable) var_type[a[2]] = a[1];
                    if (code == rd::OpTypeVoid) t_void = a[1];
                    globals.push_back(at);
                }
            }
            at += count_;
        }
        if (!main || !entry || !in_pos || !in_surface || !in_type || !out || !t_void) return why = "the function: a name is missing", false;
        t_vec3 = pointee[var_type[in_pos]], t_u32 = pointee[var_type[in_type]], t_f32 = pointee[var_type[out]];
        if (!t_vec3 || !t_u32 || !t_f32 || pointee[var_type[in_surface]] != t_vec3) return why = "the function: its globals' types", false;
        return why = "", ok = true;
    }
};

/// in: a fragment module. out: the same with vis's function called at the end of the lamp path and the three colour phis' lamp
/// operands scaled by what it returns, its descriptor variables at (set, binding .. binding + 1) (true); else out is left alone
/// and *why says what was missing. found: the site, when there was one
inline bool lamp_patch(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, const Visibility& vis, uint32_t set, uint32_t binding,
                       Reason* why = nullptr, LampSite* found = nullptr) {
    namespace rd = rt_refl_spirv::detail;
    using namespace detail;
    Reason dummy;
    Reason& reason = why ? *why : dummy;
    if (!vis.ok) return reason = Reason::kVisibility, false;
    const size_t n = in.size();
    if (n < 6 || in[0] != rd::kMagic) return reason = Reason::kNotSpirv, false;
    if (in[1] < vis.version) return reason = Reason::kOlderSpirv, false;

    // ---- what the module has: its places for insertions, its types, its u32 constants, and the patch's marker ----
    std::unordered_set<uint32_t> capabilities;
    std::vector<std::vector<uint32_t>> extensions;
    std::map<std::vector<uint32_t>, uint32_t> types;   // (a type's opcode and operands -> its id)
    size_t last_capability_end = 0, last_extension_end = 0, first_annotation = 0, first_type = 0, last_decorate_end = 0, first_function = 0;
    size_t entry_at = 0;
    uint32_t glsl = 0;
    for (size_t at = 5; at < n;) {
        const uint32_t count = in[at] >> 16, code = in[at] & 0xffff;
        if (!count || at + count > n) return reason = Reason::kBroken, false;
        const uint32_t* a = &in[at];
        switch (code) {
        case rd::OpCapability: capabilities.insert(a[1]), last_capability_end = at + count; break;
        case rd::OpExtension: extensions.emplace_back(a + 1, a + count), last_extension_end = at + count; break;
        case rd::OpExtInstImport:
            if (count >= 5 && !std::memcmp(&a[2], "GLSL.std.450", 12)) glsl = a[1];
            break;
        case rd::OpEntryPoint: entry_at = at; break;
        case rd::OpModuleProcessed:
            if ((count - 1) * 4 >= 13 && !std::memcmp(&a[1], "rt_lamp_patch", 13)) return reason = Reason::kPatched, false;   // (the string is the first operand)
            break;
        case rd::OpDecorate: case rd::OpMemberDecorate:
            if (!first_annotation) first_annotation = at;
            last_decorate_end = at + count;
            break;
        case rd::OpFunction:
            if (!first_function) first_function = at;
            break;
        }
        if (!first_function) {
            if (code >= 19 && code <= 33 && !first_type) first_type = at;
            if (rd::one_of_a_kind(code)) {
                std::vector<uint32_t> key{code};
                key.insert(key.end(), a + 2, a + count);
                types.emplace(std::move(key), a[1]);
            }
        }
        at += count;
    }
    if (!first_function || !last_capability_end || !entry_at || !first_type) return reason = Reason::kBroken, false;

    LampSite site;
    if (!lamp_find(in.data(), n, site)) return reason = site.reason, false;
    if (found) *found = site;
    if (!site.u32_type || !site.f32_type || !site.bool_type) return reason = Reason::kTypes, false;

    // ---- the function's ids in this module: a type the module has keeps the module's id, everything else gets a new one ----
    uint32_t bound = in[3];
    std::vector<uint32_t> id(vis.bound, 0);
    std::vector<uint8_t> shared(vis.bound, 0);
    const auto id_of = [&](uint32_t h) -> uint32_t {
        if (h >= vis.bound) return 0;
        if (!id[h]) id[h] = bound++;
        return id[h];
    };
    bool bad = false;
    const auto copy = [&](std::vector<uint32_t>& to, size_t at) {
        const uint32_t* a = &vis.w[at];
        const size_t base = to.size();
        to.insert(to.end(), a, a + (a[0] >> 16));
        if (!rd::ids_of(a, [&](uint32_t i) { to[base + i] = id_of(a[i]); })) bad = true;
    };
    std::vector<uint32_t> caps, exts, decorations, globals, functions, added;
    rd::Out oc{caps};
    for (const uint32_t c : vis.capabilities)
        if (!capabilities.count(c)) oc.op(rd::OpCapability, {c});
    for (const size_t at : vis.extensions) {
        const std::vector<uint32_t> name(&vis.w[at] + 1, &vis.w[at] + (vis.w[at] >> 16));
        bool have = false;
        for (const auto& e : extensions) have |= e == name;
        if (!have) exts.insert(exts.end(), &vis.w[at], &vis.w[at] + (vis.w[at] >> 16));
    }
    if (vis.glsl) {
        if (glsl) id[vis.glsl] = glsl, shared[vis.glsl] = 1;
        else {
            const uint32_t words[] = {static_cast<uint32_t>(6) << 16 | rd::OpExtInstImport, id_of(vis.glsl), 0x4c534c47, 0x6474732e, 0x3035342e, 0};
            exts.insert(exts.end(), words, words + 6);
        }
    }
    for (const size_t at : vis.globals) {
        const uint32_t* a = &vis.w[at];
        const uint32_t count = a[0] >> 16, code = a[0] & 0xffff;
        if (rd::one_of_a_kind(code)) {
            std::vector<uint32_t> key{code};
            const size_t base = key.size();
            key.insert(key.end(), a + 2, a + count);
            if (!rd::ids_of(a, [&](uint32_t i) {
                    if (i >= 2) key[base + i - 2] = id_of(a[i]);
                }))
                bad = true;
            const auto have = types.find(key);
            if (have != types.end()) {
                id[a[1]] = have->second, shared[a[1]] = 1;
                continue;
            }
            types.emplace(std::move(key), id_of(a[1]));
        } else if (code == rd::OpVariable) {
            added.push_back(id_of(a[2]));
        }
        copy(globals, at);
    }
    for (const size_t at : vis.decorations) {
        const uint32_t* a = &vis.w[at];
        if (a[1] < vis.bound && shared[a[1]]) continue;
        const size_t base = decorations.size();
        copy(decorations, at);
        if ((a[0] & 0xffff) == rd::OpDecorate && (a[0] >> 16) == 4) {
            if (a[2] == rd::kDescriptorSet) decorations[base + 3] = set;
            else if (a[2] == kBinding) decorations[base + 3] = binding + a[3];
        }
    }
    for (const size_t at : vis.functions) copy(functions, at);
    if (bad) return reason = Reason::kLinker, false;
    // (what the call stores and loads must be of the module's own types: floats, and the u32 of the type word)
    if (id[vis.t_f32] != site.f32_type || id[vis.t_u32] != site.u32_type) return reason = Reason::kTypes, false;
    {   // (the record's word index is a u32, as the chain's index and the sum made of it are)
        Module m;
        if (read_module(in.data(), n, m) != Reason::kFound) return reason = Reason::kBroken, false;
        const int32_t d = m.def_of(site.record_word);
        if (d < 0 || m.a(static_cast<uint32_t>(d))[1] != site.u32_type) return reason = Reason::kTypes, false;
        const int32_t tw = m.def_of(site.type_word);   // (the record's word 0: a load of the module's own u32, stored into the u32 global)
        if (tw < 0 || m.op(static_cast<uint32_t>(tw)) != rd::OpLoad || m.a(static_cast<uint32_t>(tw))[1] != site.u32_type) return reason = Reason::kTypeWord, false;
        for (const ColourPhi& c : site.colour) {
            const int32_t v = m.def_of(c.lamp_value);
            if (v >= 0 && m.a(static_cast<uint32_t>(v))[1] != site.u32_type) return reason = Reason::kTypes, false;
        }
        for (const uint32_t s : site.surface) {
            const int32_t v = m.def_of(s);
            if (v >= 0 && m.a(static_cast<uint32_t>(v))[1] != site.u32_type) return reason = Reason::kTypes, false;
        }
        // (the u32 constants 8, 9, 10: the module's, or made here)
        std::unordered_map<uint32_t, uint32_t> have;
        for (const auto& c : m.value) {
            const int32_t k = m.def_of(c.first);
            if (k >= 0 && m.a(static_cast<uint32_t>(k))[1] == site.u32_type) have.emplace(c.second, c.first);
        }
        uint32_t word[3];
        for (uint32_t k = 0; k < 3; k++) {
            const auto h = have.find(8 + k);
            if (h != have.end()) word[k] = h->second;
            else rd::Out{globals}.op(rd::OpConstant, {site.u32_type, word[k] = bound++, 8 + k});
        }

        // ---- the call, before the lamp path's last terminator ----
        std::vector<uint32_t> call;
        rd::Out o{call};
        uint32_t p[3], s[3];
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t idx = bound++, ch = bound++, u = bound++;
            p[k] = bound++, s[k] = bound++;
            o.op(OpIAdd, {site.u32_type, idx, site.record_word, word[k]});
            o.op(rd::OpAccessChain, {site.list_ptr_type, ch, site.list_var, site.list_zero, idx});
            o.op(rd::OpLoad, {site.u32_type, u, ch});
            o.op(OpBitcast, {site.f32_type, p[k], u});
            o.op(OpBitcast, {site.f32_type, s[k], site.surface[k]});
        }
        const uint32_t pos = bound++, surf = bound++, call_id = bound++, visible = bound++;
        o.op(rd::OpCompositeConstruct, {id[vis.t_vec3], pos, p[0], p[1], p[2]});
        o.op(rd::OpCompositeConstruct, {id[vis.t_vec3], surf, s[0], s[1], s[2]});
        o.op(rd::OpStore, {id[vis.in_pos], pos});
        o.op(rd::OpStore, {id[vis.in_surface], surf});
        o.op(rd::OpStore, {id[vis.in_type], site.type_word});
        o.op(rd::OpFunctionCall, {id[vis.t_void], call_id, id[vis.entry]});
        o.op(rd::OpLoad, {site.f32_type, visible, id[vis.out]});
        std::unordered_map<uint32_t, uint32_t> scaled;   // (a lamp operand -> its scaled value: a value two phis share is made once)
        std::unordered_map<size_t, std::pair<uint32_t, uint32_t>> edits;   // (a phi's place -> its operand's word and the new value)
        for (const ColourPhi& c : site.colour) {
            auto it = scaled.find(c.lamp_value);
            if (it == scaled.end()) {
                const uint32_t f = bound++, g = bound++, v = bound++;
                o.op(OpBitcast, {site.f32_type, f, c.lamp_value});
                o.op(rd::OpFMul, {site.f32_type, g, f, visible});
                o.op(OpBitcast, {site.u32_type, v, g});
                it = scaled.emplace(c.lamp_value, v).first;
            }
            edits[c.at] = {3 + 2 * c.lamp_pair, it->second};
        }

        // ---- the module, copied with the insertions ----
        const size_t marker_at = first_annotation ? first_annotation : first_type;
        const size_t ext_at = last_extension_end ? last_extension_end : last_capability_end;
        const bool interface_grows = in[1] >= 0x00010400;
        out.clear();
        out.reserve(n + caps.size() + exts.size() + decorations.size() + globals.size() + functions.size() + call.size() + 64);
        out.insert(out.end(), in.begin(), in.begin() + 5);
        for (size_t at = 5; at < n;) {
            const uint32_t count = in[at] >> 16;
            if (at == marker_at) {
                const char tag[] = "rt_lamp_patch 1";
                const size_t words = (sizeof tag + 3) / 4;
                out.push_back(static_cast<uint32_t>(words + 1) << 16 | rd::OpModuleProcessed);
                for (size_t k = 0; k < words; k++) {
                    uint32_t x = 0;
                    for (size_t b = 0; b < 4 && k * 4 + b < sizeof tag; b++) x |= static_cast<uint32_t>(static_cast<unsigned char>(tag[k * 4 + b])) << (8 * b);
                    out.push_back(x);
                }
                if (!last_decorate_end) out.insert(out.end(), decorations.begin(), decorations.end());
            }
            if (at == first_function) out.insert(out.end(), globals.begin(), globals.end());
            if (at == site.exit_at) out.insert(out.end(), call.begin(), call.end());
            const auto edit = edits.find(at);
            if (at == entry_at) {
                const size_t extra = interface_grows ? added.size() : 0;
                out.push_back(static_cast<uint32_t>(count + extra) << 16 | rd::OpEntryPoint);
                out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(at) + 1, in.begin() + static_cast<std::ptrdiff_t>(at + count));
                if (interface_grows) out.insert(out.end(), added.begin(), added.end());
            } else if (edit != edits.end()) {
                out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + count));
                out[out.size() - count + edit->second.first] = edit->second.second;
            } else {
                out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(at), in.begin() + static_cast<std::ptrdiff_t>(at + count));
            }
            at += count;
            if (at == last_capability_end) out.insert(out.end(), caps.begin(), caps.end());
            if (at == ext_at) out.insert(out.end(), exts.begin(), exts.end());
            if (at == last_decorate_end) out.insert(out.end(), decorations.begin(), decorations.end());
        }
        out.insert(out.end(), functions.begin(), functions.end());
        out[3] = bound;
    }
    return reason = Reason::kFound, true;
}


}   // namespace rt_lamp_spirv
