// SPDX-License-Identifier: GPL-3.0-or-later
// A small interpreter for a game VERTEX stage's SPIR-V, to run it on the CPU for one vertex of one instance with the draw's own words: the vertex attributes, the constant blocks, the storage blocks. It gives the
// stage's outputs (its locations and the position) exactly as the GPU makes them, for any program, so a particle's quad can be put in the world, and the varyings its fragment stage reads (a flip-book
// layer, colours, an opacity, texture coordinates) known, with no hand decoding of each program (docs/ray-tracing.md, The flame as drawn this frame). It reads the module with rt_roles_lift.h's reader.
//
// What it does. It runs the entry function's instructions in order, following branches (OpBranch, OpBranchConditional, with OpPhi resolved by the block it came from; no loop is in the stages read, a step budget
// stops one that is). Values are up to four 32-bit words (floats, integers and booleans as bits), the arithmetic is lane-wise. Memory: the inputs (by location, from `Env::attr`), the outputs and private
// variables (a vec4 each), the constant blocks (`c<N>`, words from `Env::cbuf`) and the storage blocks (`ssbo<N>`, bytes from `Env::storage`), reached by OpAccessChain as the stages do (the member 0, the element,
// the lane). What it does not do: images, derivatives, loops, 64-bit values; an instruction it does not know stops the run with the reason. Nothing of Vulkan here.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_roles_lift.h"

namespace mkwvk::rt_spv_vm {

namespace rl = rt_roles_spirv::detail;
namespace rd = rt_refl_spirv::detail;

using Words = std::array<uint32_t, 4>;

struct Env {
    std::function<bool(uint32_t location, uint32_t out[4])> attr;                                  // (the vertex attribute at a location, four words)
    std::function<bool(uint32_t block, uint32_t word, uint32_t* bits)> cbuf;                       // (a constant block's word: c<block>)
    std::function<bool(uint32_t ssbo, uint64_t byte, uint32_t width, uint32_t* out)> storage;      // (a storage block's bytes: width 4, 8 or 16)
    uint32_t vertex = 0, instance = 0, base_instance = 0, base_vertex = 0;
};
struct Out {
    std::unordered_map<uint32_t, Words> location;   // (the output at each location, as the stage left it)
    Words position{};
    bool has_position = false, culled = false;
    std::string why;
    uint32_t steps = 0;
};

class Vm {
public:
    explicit Vm(std::vector<uint32_t> code) : code_(std::move(code)) {
        if (rl::read_module(code_.data(), code_.size(), mod_) != rt_roles_spirv::Reason::kFound || mod_.model != 0) return;
        for (uint32_t i = 0; i < mod_.at.size(); i++) {
            if (mod_.op(i) == rd::OpFunction && mod_.a(i)[2] == mod_.entry) first_ = i + 1, found_ = true;
            if (mod_.op(i) == rd::OpLabel) label_at_[mod_.a(i)[1]] = i;
        }
    }
    bool ok() const { return found_; }
    const rl::Mod& module() const { return mod_; }

    bool run(const Env& env, Out& out) const {
        out = {};
        if (!found_) return out.why = "no vertex stage", false;
        std::unordered_map<uint32_t, Words> val;            // (ids -> up to four words)
        std::unordered_map<uint32_t, Ptr> ptr;              // (ids of pointers)
        std::unordered_map<uint32_t, Words> memory;         // (outputs and private variables, by variable id)
        uint32_t block = 0, prev = 0;
        uint32_t i = first_;
        while (i < mod_.at.size()) {
            if (++out.steps > kStepBudget) return out.why = "step budget", false;
            const uint32_t code = mod_.op(i);
            const uint32_t* a = mod_.a(i);
            const uint32_t n = mod_.len(i);
            if (code == rd::OpFunctionEnd) break;
            if (code == rd::OpLabel) {
                prev = block, block = a[1];
                i++;
                continue;
            }
            if (code == rd::OpBranch) {
                i = jump(a[1]);
                if (i == ~0u) return out.why = "a branch to no block", false;
                continue;
            }
            if (code == rd::OpBranchConditional) {
                const bool c = get(val, a[1])[0] != 0;
                i = jump(c ? a[2] : a[3]);
                if (i == ~0u) return out.why = "a branch to no block", false;
                continue;
            }
            if (code == rd::OpReturn) break;
            if (code == rd::OpSelectionMerge || code == rd::OpLoopMerge) {
                i++;
                continue;
            }
            if (code == rd::OpPhi) {
                for (uint32_t k = 3; k + 1 < n; k += 2)
                    if (a[k + 1] == prev) {
                        val[a[2]] = get(val, a[k]);
                        break;
                    }
                i++;
                continue;
            }
            if (!step(code, a, n, env, val, ptr, memory, out)) return false;
            i++;
        }
        // (the outputs: the locations' variables, the position)
        for (const auto& kv : memory) {
            const uint32_t* var = mod_.is(kv.first, rd::OpVariable);
            if (!var || var[3] != rl::kOutput) continue;
            const auto loc = mod_.location.find(kv.first);
            const auto bi = mod_.builtin.find(kv.first);
            if (loc != mod_.location.end()) out.location[loc->second] = kv.second;
            else if (bi != mod_.builtin.end() && bi->second == 0) out.position = kv.second, out.has_position = true;
        }
        return true;
    }

private:
    static constexpr uint32_t kStepBudget = 400000;
    struct Ptr {
        uint32_t var = 0, kind = 0;   // (kind: 0 memory (input, output, private), 1 constant block, 2 storage block)
        uint32_t block = 0, lanes = 1, element = 0, comp = ~0u;
        bool whole = true;            // (no lane picked)
    };

    static float f(uint32_t b) {
        float x;
        std::memcpy(&x, &b, 4);
        return x;
    }
    static uint32_t u(float x) {
        uint32_t b;
        std::memcpy(&b, &x, 4);
        return b;
    }
    uint32_t jump(uint32_t label) const {
        const auto k = label_at_.find(label);
        return k == label_at_.end() ? ~0u : k->second;
    }
    Words get(const std::unordered_map<uint32_t, Words>& val, uint32_t id) const {
        const auto k = val.find(id);
        if (k != val.end()) return k->second;
        Words w{};
        const auto c = mod_.value.find(id);
        if (c != mod_.value.end()) w[0] = c->second;
        const auto p = mod_.parts.find(id);
        if (p != mod_.parts.end())
            for (size_t l = 0; l < p->second.size() && l < 4; l++) {
                const auto e = mod_.value.find(p->second[l]);
                w[l] = e != mod_.value.end() ? e->second : 0u;
            }
        return w;
    }
    static bool number_after(const std::string& s, const char* prefix, uint32_t* out) {
        const size_t n = std::strlen(prefix);
        if (s.compare(0, n, prefix) != 0 || s.size() == n) return false;
        uint32_t v = 0;
        for (size_t k = n; k < s.size(); k++) {
            if (s[k] < '0' || s[k] > '9') return false;
            v = v * 10 + static_cast<uint32_t>(s[k] - '0');
        }
        return *out = v, true;
    }
    uint32_t lanes_of_block(uint32_t var) const {
        const uint32_t* v = mod_.is(var, rd::OpVariable);
        const uint32_t* p = v ? mod_.is(v[1], rd::OpTypePointer) : nullptr;
        const uint32_t* st = p ? mod_.is(p[3], rd::OpTypeStruct) : nullptr;
        if (!st || mod_.len(static_cast<uint32_t>(mod_.def_of(p[3]))) < 3) return 0;
        const uint32_t* arr = mod_.is(st[2], rd::OpTypeArray);
        if (!arr) arr = mod_.is(st[2], rd::OpTypeRuntimeArray);
        return arr ? std::max<uint32_t>(1, mod_.lanes(arr[2])) : 0;
    }

    bool fail(Out& out, const std::string& why) const { return out.why = why, false; }

    bool step(uint32_t code, const uint32_t* a, uint32_t n, const Env& env, std::unordered_map<uint32_t, Words>& val, std::unordered_map<uint32_t, Ptr>& ptr, std::unordered_map<uint32_t, Words>& memory,
              Out& out) const {
        const auto lanes = [&] { return std::max<uint32_t>(1, mod_.lanes(a[1])); };
        Words r{};
        switch (code) {
        case rd::OpVariable: {   // (outputs and private variables start at 0; a name tells nothing)
            memory[a[2]] = Words{};
            return true;
        }
        case rd::OpAccessChain: case rd::OpInBoundsAccessChain: {
            Ptr p;
            const uint32_t* var = mod_.is(a[3], rd::OpVariable);
            if (!var) {
                const auto base = ptr.find(a[3]);
                if (base == ptr.end()) return true;   // (not a pointer we follow)
                p = base->second;
            } else {
                p.var = a[3];
                const std::string name = mod_.name_of(a[3]);
                if (var[3] == rl::kUniform && number_after(name, "c", &p.block)) p.kind = 1, p.lanes = lanes_of_block(a[3]);
                else if (var[3] == rl::kStorage && number_after(name, "ssbo", &p.block)) p.kind = 2, p.lanes = lanes_of_block(a[3]);
                else p.kind = 0;
                if (p.kind != 0 && !p.lanes) return true;
            }
            if (p.kind == 0) {   // (a lane of a vector in memory: the index)
                p.comp = get(val, a[4])[0], p.whole = false;
            } else {             // (member 0, the element, an optional lane)
                p.element = get(val, a[5])[0];
                if (n > 6) p.comp = get(val, a[6])[0], p.whole = false;
            }
            ptr[a[2]] = p;
            return true;
        }
        case rd::OpLoad: {
            const uint32_t want = lanes();
            const auto pk = ptr.find(a[3]);
            const uint32_t* var = mod_.is(a[3], rd::OpVariable);
            if (pk == ptr.end() && var) {
                Ptr p;
                p.var = a[3];
                if (var[3] == rl::kInput) {   // (an input: by location, or a builtin)
                    const auto bi = mod_.builtin.find(a[3]);
                    if (bi != mod_.builtin.end()) {
                        const uint32_t b = bi->second;
                        r[0] = b == 42 || b == 5 ? env.vertex + (b == 42 ? env.base_vertex : 0u) : b == 43 ? env.base_instance + env.instance : b == 6 ? env.instance : b == 4425 ? env.base_instance : 0u;
                    } else if (!env.attr || !env.attr(mod_.loc_of(a[3]), r.data())) {
                        return fail(out, "no vertex attribute at location " + std::to_string(mod_.loc_of(a[3])));
                    }
                    val[a[2]] = r;
                    return true;
                }
                r = memory[a[3]];
                val[a[2]] = r;
                return true;
            }
            if (pk == ptr.end()) return fail(out, "a load through an unknown pointer");
            const Ptr& p = pk->second;
            if (p.kind == 0) {
                if (mod_.is(p.var, rd::OpVariable) && mod_.is(p.var, rd::OpVariable)[3] == rl::kInput) {
                    uint32_t full[4]{};
                    if (!env.attr || !env.attr(mod_.loc_of(p.var), full)) return fail(out, "no vertex attribute at location " + std::to_string(mod_.loc_of(p.var)));
                    r[0] = full[p.comp & 3];
                } else {
                    r[0] = memory[p.var][p.comp & 3];
                }
            } else if (p.kind == 1) {
                const uint32_t lanes_want = p.comp != ~0u ? 1u : p.lanes;
                for (uint32_t k = 0; k < lanes_want; k++) {
                    uint32_t bits = 0;
                    const uint32_t word = p.element * p.lanes + (p.comp != ~0u ? p.comp : k);
                    if (!env.cbuf || !env.cbuf(p.block, word, &bits)) return fail(out, "constant block c" + std::to_string(p.block) + " word " + std::to_string(word) + " not readable");
                    r[k] = bits;
                }
            } else {
                const uint32_t lanes_want = p.comp != ~0u ? 1u : p.lanes;
                uint32_t bits[4]{};
                const uint64_t byte = static_cast<uint64_t>(p.element) * p.lanes * 4 + (p.comp != ~0u ? p.comp * 4ull : 0ull);
                if (!env.storage || !env.storage(p.block, byte, lanes_want * 4, bits)) return fail(out, "storage block ssbo" + std::to_string(p.block) + " byte " + std::to_string(byte) + " not readable");
                for (uint32_t k = 0; k < lanes_want; k++) r[k] = bits[k];
            }
            val[a[2]] = r;
            (void)want;
            return true;
        }
        case rd::OpStore: {
            const auto pk = ptr.find(a[1]);
            const Words v = get(val, a[2]);
            if (pk == ptr.end()) {
                if (mod_.is(a[1], rd::OpVariable)) memory[a[1]] = v;
                return true;
            }
            const Ptr& p = pk->second;
            if (p.kind == 0) {
                if (p.whole) memory[p.var] = v;
                else memory[p.var][p.comp & 3] = v[0];
            }
            return true;
        }
        default:
            return compute(code, a, n, val, out);
        }
    }
    /// The instructions that compute a value from values (arithmetic, comparisons, conversions, the GLSL functions, composites)
    bool compute(uint32_t code, const uint32_t* a, uint32_t n, std::unordered_map<uint32_t, Words>& val, Out& out) const {
        const auto arg = [&](uint32_t k) { return get(val, a[k]); };
        const auto lanes = [&] { return std::max<uint32_t>(1, mod_.lanes(a[1])); };
        Words r{};
        switch (code) {
        case rd::OpCompositeExtract: {
            r[0] = arg(3)[a[4] & 3];
            break;
        }
        case rd::OpCompositeInsert: {
            r = arg(4);
            r[a[5] & 3] = arg(3)[0];
            break;
        }
        case rd::OpCompositeConstruct: {
            uint32_t at = 0;
            for (uint32_t k = 3; k < n && at < 4; k++) {
                const Words part = get(val, a[k]);
                const uint32_t m = nlanes(a[k]);
                for (uint32_t l = 0; l < m && at < 4; l++) r[at++] = part[l];
            }
            break;
        }
        case rl::OpBitcast: case rd::OpCopyObject: case 113: case 114: r = arg(3); break;
        case 109: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<uint32_t>(f(arg(3)[k]) <= 0.0f ? 0 : static_cast<uint32_t>(f(arg(3)[k]))); break;   // (ConvertFToU)
        case 110: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<uint32_t>(static_cast<int32_t>(f(arg(3)[k]))); break;                               // (ConvertFToS)
        case 111: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(static_cast<float>(static_cast<int32_t>(arg(3)[k]))); break;                                 // (ConvertSToF)
        case 112: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(static_cast<float>(arg(3)[k])); break;                                                       // (ConvertUToF)
        case rl::OpSNegate: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<uint32_t>(-static_cast<int32_t>(arg(3)[k])); break;
        case rl::OpFNegate: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(-f(arg(3)[k])); break;
        case rl::OpIAdd: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] + arg(4)[k]; break;
        case rl::OpISub: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] - arg(4)[k]; break;
        case rl::OpIMul: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] * arg(4)[k]; break;
        case 134: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(4)[k] ? arg(3)[k] / arg(4)[k] : 0u; break;   // (UDiv)
        case 137: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(4)[k] ? arg(3)[k] % arg(4)[k] : 0u; break;   // (UMod)
        case rl::OpFAdd: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(f(arg(3)[k]) + f(arg(4)[k])); break;
        case rl::OpFSub: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(f(arg(3)[k]) - f(arg(4)[k])); break;
        case rl::OpFMul: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(f(arg(3)[k]) * f(arg(4)[k])); break;
        case rl::OpFDiv: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(f(arg(3)[k]) / f(arg(4)[k])); break;
        case 142: for (uint32_t k = 0; k < lanes(); k++) r[k] = u(f(arg(3)[k]) * f(arg(4)[0])); break;   // (VectorTimesScalar)
        case rl::OpShiftLeftLogical: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(4)[k] >= 32 ? 0u : arg(3)[k] << arg(4)[k]; break;
        case rl::OpShiftRightLogical: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(4)[k] >= 32 ? 0u : arg(3)[k] >> arg(4)[k]; break;
        case 195: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<uint32_t>(static_cast<int32_t>(arg(3)[k]) >> (arg(4)[k] & 31)); break;   // (ShiftRightArithmetic)
        case rl::OpBitwiseAnd: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] & arg(4)[k]; break;
        case rl::OpBitwiseOr: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] | arg(4)[k]; break;
        case rl::OpBitwiseXor: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] ^ arg(4)[k]; break;
        case rl::OpNot: for (uint32_t k = 0; k < lanes(); k++) r[k] = ~arg(3)[k]; break;
        case rl::OpBitFieldUExtract:
            for (uint32_t k = 0; k < lanes(); k++) {
                const uint32_t off = arg(4)[0], cnt = arg(5)[0];
                r[k] = cnt == 0 || off >= 32 ? 0u : (arg(3)[k] >> off) & (cnt >= 32 ? 0xffffffffu : (1u << cnt) - 1u);
            }
            break;
        case 149: {   // (IAddCarry: the sum and the carry)
            const uint32_t x = arg(3)[0], y = arg(4)[0];
            r[0] = x + y, r[1] = r[0] < x ? 1u : 0u;
            break;
        }
        case rl::OpLogicalOr: for (uint32_t k = 0; k < lanes(); k++) r[k] = (arg(3)[k] != 0) || (arg(4)[k] != 0); break;
        case rl::OpLogicalAnd: for (uint32_t k = 0; k < lanes(); k++) r[k] = (arg(3)[k] != 0) && (arg(4)[k] != 0); break;
        case rl::OpLogicalNot: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] == 0; break;
        case rl::OpSelect: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[mod_.lanes(a[3]) > 1 ? k : 0] != 0 ? arg(4)[k] : arg(5)[k]; break;
        case rl::OpIsNan: for (uint32_t k = 0; k < lanes(); k++) r[k] = std::isnan(f(arg(3)[k])); break;
        case 170: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] == arg(4)[k]; break;
        case 171: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] != arg(4)[k]; break;
        case 172: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] > arg(4)[k]; break;
        case 173: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<int32_t>(arg(3)[k]) > static_cast<int32_t>(arg(4)[k]); break;
        case 174: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] >= arg(4)[k]; break;
        case 175: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<int32_t>(arg(3)[k]) >= static_cast<int32_t>(arg(4)[k]); break;
        case 176: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] < arg(4)[k]; break;
        case 177: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<int32_t>(arg(3)[k]) < static_cast<int32_t>(arg(4)[k]); break;
        case 178: for (uint32_t k = 0; k < lanes(); k++) r[k] = arg(3)[k] <= arg(4)[k]; break;
        case 179: for (uint32_t k = 0; k < lanes(); k++) r[k] = static_cast<int32_t>(arg(3)[k]) <= static_cast<int32_t>(arg(4)[k]); break;
        case 180: case 181: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) == f(arg(4)[k]); break;
        case 182: case 183: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) != f(arg(4)[k]); break;
        case 184: case 185: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) < f(arg(4)[k]); break;
        case 186: case 187: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) > f(arg(4)[k]); break;
        case 188: case 189: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) <= f(arg(4)[k]); break;
        case 190: case 191: for (uint32_t k = 0; k < lanes(); k++) r[k] = f(arg(3)[k]) >= f(arg(4)[k]); break;
        case 12: {   // (OpExtInst: the GLSL.std.450 functions the stages use)
            if (a[3] != mod_.glsl && mod_.glsl != 0) return fail(out, "an extended instruction set that is not GLSL.std.450");
            const uint32_t fn = a[4];
            const auto x = [&](uint32_t k, uint32_t lane) { return f(get(val, a[5 + k])[lane]); };
            for (uint32_t k = 0; k < lanes(); k++) {
                float v;
                switch (fn) {
                case 3: v = std::trunc(x(0, k)); break;
                case 4: v = std::fabs(x(0, k)); break;
                case 8: v = std::floor(x(0, k)); break;
                case 9: v = std::ceil(x(0, k)); break;
                case 10: v = x(0, k) - std::floor(x(0, k)); break;
                case 13: v = std::sin(x(0, k)); break;
                case 14: v = std::cos(x(0, k)); break;
                case 26: v = std::pow(x(0, k), x(1, k)); break;
                case 27: v = std::exp(x(0, k)); break;
                case 28: v = std::log(x(0, k)); break;
                case 29: v = std::exp2(x(0, k)); break;
                case 30: v = std::log2(x(0, k)); break;
                case 31: v = std::sqrt(x(0, k)); break;
                case 32: v = 1.0f / std::sqrt(x(0, k)); break;
                case 37: case 79: v = std::isnan(x(0, k)) ? x(1, k) : std::isnan(x(1, k)) ? x(0, k) : std::fmin(x(0, k), x(1, k)); break;
                case 40: case 80: v = std::isnan(x(0, k)) ? x(1, k) : std::isnan(x(1, k)) ? x(0, k) : std::fmax(x(0, k), x(1, k)); break;
                case 43: case 81: v = std::fmin(std::fmax(x(0, k), x(1, k)), x(2, k)); break;
                case 50: v = std::fma(x(0, k), x(1, k), x(2, k)); break;
                default: return fail(out, "GLSL.std.450 function " + std::to_string(fn) + " is not implemented");
                }
                r[k] = u(v);
            }
            break;
        }
        default:
            if (code == 0 || code == 8 || code == rd::OpNoLine) return true;   // (a nop, a line)
            return fail(out, "instruction " + std::to_string(code) + " is not implemented");
        }
        val[a[2]] = r;
        return true;
    }
    /// The lanes of the value an id is (its type's, 1 for a scalar or an id with no definition)
    uint32_t nlanes(uint32_t id) const {
        const int32_t d = mod_.def_of(id);
        if (d < 0) return 1;
        const uint32_t* ins = mod_.a(static_cast<uint32_t>(d));
        return std::max<uint32_t>(1, mod_.lanes(ins[1]));
    }

    std::vector<uint32_t> code_;
    rl::Mod mod_;
    uint32_t first_ = 0;
    bool found_ = false;
    std::unordered_map<uint32_t, uint32_t> label_at_;
};

}  // namespace mkwvk::rt_spv_vm
