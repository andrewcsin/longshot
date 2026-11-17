// A vertex stage's SPIR-V read for a position that is moved by a sine or cosine of a value that comes from a uniform (the game's wind and time words), for the cloth probe
// (docs/ray-tracing.md, "The cloth probe"; RX_VK_RT_CLOTH_PROBE=1; no behaviour). A dataflow over the module's ids, not a decompiler: the ids each result is made from (a store into a variable
// makes the variable depend on the stored value), the access chains into uniform blocks (the binding and the last constant index: the word), and the closure from the position output. Control flow
// is not followed, a call into another function is not either (the translator's vertex stages are one function). Nothing of Vulkan here (tests/test_rt_cloth_scan.cpp builds it).
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mkwvk::rt::cloth {

struct Scan {
    bool ok = false;               // (a SPIR-V module, and its position output found)
    bool sine_to_position = false;   // (a sine or cosine in the position's dataflow whose argument is fed by a uniform word)
    bool frame_word = false;         // (one of those words is from the frame's block: its index is kFrameWordFrom or more: the wind and time words, not an object's matrix)
    uint32_t sine_terms = 0;         // (how many sines and cosines are in the position's dataflow, fed or not)
    std::vector<std::pair<uint32_t, uint32_t>> words;   // (the uniform words that feed those sines: binding, word index; at most 8)
};

/// The uniform words of the frame's wind and time block start here (the game's constant buffer 6, words 141 to 170 and Link's hair at 214 and 215: the dumped programs of docs/ray-tracing.md, "The cloth probe"). The other words that feed a sine are an object's own (its matrix, a packed rotation): 6,063 of the 10,443 programs of the Market's cache that a sine of any uniform flags
constexpr uint32_t kFrameWordFrom = 140;

namespace spv {
constexpr uint32_t kMagic = 0x07230203u;
enum : uint32_t {
    OpExtInstImport = 11, OpExtInst = 12, OpConstant = 43, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpPtrAccessChain = 67,
    OpDecorate = 71, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpCompositeInsert = 82, OpVectorShuffle = 79, OpCopyObject = 83, OpPhi = 245, OpFunctionCall = 57,
};
constexpr uint32_t kDecoBinding = 33, kDecoBuiltIn = 11, kBuiltInPosition = 0, kStorageUniform = 2, kStorageOutput = 3;
constexpr uint32_t kGlslSin = 13, kGlslCos = 14;

/// Whether every operand after the type and result of this opcode is an id (arithmetic, conversions, comparisons, selects, bit operations, composites made of ids, copies)
inline bool all_ids(uint32_t op) {
    return (op >= 109 && op <= 116) || op == 124 || (op >= 126 && op <= 148) || op == 154 || op == 155 || (op >= 164 && op <= 191) || (op >= 194 && op <= 205) || op == 169 || op == OpCopyObject ||
           op == OpCompositeConstruct || op == 84 || op == 77 || op == 78 || op == 142 || op == 143 || op == 144 || op == 145 || op == 146;
}
}  // namespace spv

inline Scan scan_vertex(const uint32_t* w, size_t n) {
    Scan out;
    if (n < 5 || w[0] != spv::kMagic) return out;
    struct Inst { uint32_t op, wc; size_t at; };
    std::vector<Inst> insts;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffffu;
        if (!wc || i + wc > n) return out;
        insts.push_back({op, wc, i});
        i += wc;
    }
    std::unordered_map<uint32_t, uint32_t> storage, binding, builtin, constant, base;
    std::unordered_map<uint32_t, std::vector<uint32_t>> deps;
    std::unordered_set<uint32_t> glsl_sets, sines;
    std::unordered_map<uint32_t, std::pair<uint32_t, uint32_t>> uniform_word;   // (an access chain into a uniform block: binding, last constant index)
    for (const Inst& in : insts) {
        const uint32_t* o = w + in.at + 1;
        switch (in.op) {
        case spv::OpExtInstImport:   // (result, name: "GLSL.std.450")
            if (in.wc >= 3 && o[1] == 0x4c534c47u) glsl_sets.insert(o[0]);   // ("GLSL")
            break;
        case spv::OpVariable: if (in.wc >= 4) storage[o[1]] = o[2]; break;
        case spv::OpDecorate:
            if (in.wc >= 4 && o[1] == spv::kDecoBinding) binding[o[0]] = o[2];
            if (in.wc >= 4 && o[1] == spv::kDecoBuiltIn) builtin[o[0]] = o[2];
            break;
        case spv::OpConstant: if (in.wc >= 4) constant[o[1]] = o[2]; break;
        default: break;
        }
    }
    for (const Inst& in : insts) {
        const uint32_t* o = w + in.at + 1;
        const uint32_t wc = in.wc;
        if (in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain || in.op == spv::OpPtrAccessChain) {   // (type, result, base, indices...)
            if (wc < 5) continue;
            const uint32_t res = o[1], ptr = o[2];
            const auto b = base.find(ptr);
            base[res] = b != base.end() ? b->second : ptr;
            deps[res].push_back(ptr);
            uint32_t last = ~0u;
            for (uint32_t k = 3; k < wc - 1; k++) {
                deps[res].push_back(o[k]);
                if (const auto c = constant.find(o[k]); c != constant.end()) last = c->second;
            }
            const auto root = storage.find(base[res]);
            if (root != storage.end() && root->second == spv::kStorageUniform) uniform_word[res] = {binding.count(base[res]) ? binding[base[res]] : ~0u, last};
        } else if (in.op == spv::OpLoad) {   // (type, result, pointer, ...)
            if (wc >= 4) deps[o[1]].push_back(o[2]);
        } else if (in.op == spv::OpStore) {   // (pointer, value, ...): the variable depends on what is stored
            if (wc >= 3) {
                const auto b = base.find(o[0]);
                deps[b != base.end() ? b->second : o[0]].push_back(o[1]);
            }
        } else if (in.op == spv::OpExtInst) {   // (type, result, set, instruction, operands...)
            if (wc < 6) continue;
            const uint32_t res = o[1];
            for (uint32_t k = 4; k < wc - 1; k++) deps[res].push_back(o[k]);
            if (glsl_sets.count(o[2]) && (o[3] == spv::kGlslSin || o[3] == spv::kGlslCos)) sines.insert(res);
        } else if (in.op == spv::OpCompositeExtract) {   // (type, result, composite, literals...)
            if (wc >= 5) deps[o[1]].push_back(o[2]);
        } else if (in.op == spv::OpCompositeInsert) {   // (type, result, object, composite, literals...)
            if (wc >= 6) deps[o[1]].push_back(o[2]), deps[o[1]].push_back(o[3]);
        } else if (in.op == spv::OpVectorShuffle) {   // (type, result, v1, v2, literals...)
            if (wc >= 6) deps[o[1]].push_back(o[2]), deps[o[1]].push_back(o[3]);
        } else if (in.op == spv::OpPhi) {   // (type, result, (value, block)...)
            for (uint32_t k = 2; k + 1 < wc - 1; k += 2) deps[o[1]].push_back(o[k]);
        } else if (spv::all_ids(in.op)) {
            if (wc < 4) continue;
            for (uint32_t k = 2; k < wc - 1; k++) deps[o[1]].push_back(o[k]);
        }
    }
    std::vector<uint32_t> position;
    for (const auto& [id, b] : builtin)
        if (b == spv::kBuiltInPosition && storage.count(id) && storage[id] == spv::kStorageOutput) position.push_back(id);
    if (position.empty()) return out;
    out.ok = true;
    const auto closure = [&](std::vector<uint32_t> start) {
        std::unordered_set<uint32_t> seen;
        while (!start.empty()) {
            const uint32_t x = start.back();
            start.pop_back();
            if (!seen.insert(x).second) continue;
            if (const auto d = deps.find(x); d != deps.end()) start.insert(start.end(), d->second.begin(), d->second.end());
        }
        return seen;
    };
    const std::unordered_set<uint32_t> reach = closure(position);
    for (const uint32_t s : sines) {
        if (!reach.count(s)) continue;
        out.sine_terms++;
        for (const uint32_t id : closure({s}))
            if (const auto u = uniform_word.find(id); u != uniform_word.end()) {
                out.sine_to_position = true;
                if (u->second.second != ~0u && u->second.second >= kFrameWordFrom) out.frame_word = true;
                if (out.words.size() < 8 && std::find(out.words.begin(), out.words.end(), u->second) == out.words.end()) out.words.push_back(u->second);
            }
    }
    return out;
}

}  // namespace mkwvk::rt::cloth
