// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) A small SPIR-V interpreter for tests/seg_shader_ir.cpp (reports/2026-11-14-texel-codec.md): it runs the back end's
// texel codec functions, and whole compute entry points over texel and storage buffers held in memory, on the CPU, as a Vulkan
// device runs them: 32-bit integer operations, the selections and branches, function calls, Function variables, and the
// buffer and image accesses those programs make. What the back end does not emit there throws, so a module it cannot run is a
// failure, never a pass. A texel buffer is its elements as an R8, R16 or R32 UINT view gives them: (v, 0, 0, 1) inside, zero
// past the end (robust buffer access), and a write past the end or of a value its format cannot hold is counted.
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spirv/unified1/spirv.hpp>

namespace spirv_run {

using u32 = std::uint32_t;

struct Val {
    std::array<u32, 4> w{};
};

/// A texel buffer view: its elements; max, the largest value its format holds (R8 UINT 0xff)
struct TexelView {
    std::vector<u32> elements;
    u32 max{0xffffffffu};
    size_t reads_past{};   // (fetches and reads past its end: zero)
    size_t bad_writes{};   // (writes past its end, or of a value it cannot hold)
};

class Machine {
public:
    static constexpr size_t kMaxDepth{16};

    explicit Machine(std::vector<u32> module) : code{std::move(module)} {
        Parse();
        frames.reserve(kMaxDepth + 1);   // (a frame is held by reference while the calls it makes add theirs)
    }

    /// The function OpName names so (0: none)
    u32 FunctionNamed(const std::string& name) const {
        for (const auto& [id, text] : names) {
            if (text == name && functions.contains(id)) {
                return id;
            }
        }
        return 0;
    }

    Val Call(u32 function, const std::vector<Val>& args) {
        return Run(functions.at(function), args.data(), args.size(), 0);
    }

    /// The entry point, for one invocation
    void RunEntry(std::array<u32, 3> workgroup_id, std::array<u32, 3> local_id) {
        workgroup = workgroup_id;
        local = local_id;
        Run(functions.at(entry), nullptr, 0, 0);
    }

    /// Texel buffers by (binding, array element: the piece), storage buffers' words by binding
    std::map<std::pair<u32, u32>, TexelView> texels;
    std::map<u32, std::vector<u32>> storage;
    size_t steps{};   // (instructions run)

private:
    struct Type {
        spv::Op op{};
        u32 a{};   // (int: width; vector: component type; array: element type; pointer: storage class; image: sampled type)
        u32 b{};   // (int: signed; vector: count; array: length; pointer: pointee)
        std::vector<u32> members;
    };
    struct Ins {
        spv::Op op;
        u32 count;        // (operand words)
        const u32* w;     // (the operand words)
    };
    struct Func {
        std::vector<u32> params;
        std::vector<Ins> body;
        std::unordered_map<u32, size_t> labels;   // (label -> its OpLabel's index in body)
    };
    // A pointer as a Val: space, object, word offset or element, its pointee type
    enum Space : u32 { FunctionMemory = 1, StorageBuffer = 2, ImageVariable = 3, BuiltinInput = 4 };

    std::vector<u32> code;
    u32 bound{};
    u32 entry{};
    std::unordered_map<u32, Type> types;
    std::unordered_map<u32, std::string> names;
    std::unordered_map<u32, u32> bindings;
    std::unordered_map<u32, u32> builtins;
    std::unordered_map<u32, std::vector<u32>> array_constants;   // (constant arrays' words)
    std::unordered_map<u32, Func> functions;
    std::vector<Val> base;          // (constants and global variables' pointers, by id)
    std::vector<u32> type_of;       // (each result's type)
    std::vector<std::vector<Val>> frames;
    std::vector<std::vector<u32>> memory;   // (Function variables, a stack)
    std::array<u32, 3> workgroup{}, local{};

    [[noreturn]] static void Fail(const std::string& what) {
        throw std::runtime_error("spirv_run: " + what);
    }

    u32 Words(u32 type) const {
        const Type& t{types.at(type)};
        switch (t.op) {
        case spv::Op::OpTypeInt:
        case spv::Op::OpTypeFloat:
            if (t.a != 32) Fail("a type not 32 bits wide");
            return 1;
        case spv::Op::OpTypeBool:
            return 1;
        case spv::Op::OpTypeVector:
            return Words(t.a) * t.b;
        case spv::Op::OpTypeArray:
            return Words(t.a) * t.b;
        case spv::Op::OpTypeStruct: {
            u32 n{};
            for (const u32 m : t.members) n += Words(m);
            return n;
        }
        default:
            Fail("the size of type op " + std::to_string(static_cast<u32>(t.op)));
        }
    }
    u32 Lanes(u32 type) const {
        const Type& t{types.at(type)};
        return t.op == spv::Op::OpTypeVector ? t.b : 1;
    }

    void Parse() {
        if (code.size() < 5 || code[0] != spv::MagicNumber) Fail("not SPIR-V");
        bound = code[3];
        base.assign(bound, Val{});
        type_of.assign(bound, 0);
        Func* func{};
        for (size_t at = 5; at < code.size();) {
            const u32 count{code[at] >> 16};
            if (count == 0 || at + count > code.size()) Fail("malformed");
            const auto op{static_cast<spv::Op>(code[at] & 0xffff)};
            const u32* w{&code[at + 1]};
            const u32 n{count - 1};
            switch (op) {
            case spv::Op::OpEntryPoint: entry = w[1]; break;
            case spv::Op::OpName: names[w[0]] = reinterpret_cast<const char*>(w + 1); break;
            case spv::Op::OpDecorate:
                if (w[1] == static_cast<u32>(spv::DecorationBinding)) bindings[w[0]] = w[2];
                if (w[1] == static_cast<u32>(spv::DecorationBuiltIn)) builtins[w[0]] = w[2];
                break;
            case spv::Op::OpTypeVoid:
            case spv::Op::OpTypeBool: types[w[0]] = {op}; break;
            case spv::Op::OpTypeInt: types[w[0]] = {op, w[1], w[2]}; break;
            case spv::Op::OpTypeFloat: types[w[0]] = {op, w[1]}; break;
            case spv::Op::OpTypeVector: types[w[0]] = {op, w[1], w[2]}; break;
            case spv::Op::OpTypeArray: types[w[0]] = {op, w[1], base.at(w[2]).w[0]}; break;
            case spv::Op::OpTypeRuntimeArray: types[w[0]] = {op, w[1]}; break;
            case spv::Op::OpTypeStruct: types[w[0]] = {op, 0, 0, std::vector<u32>(w + 1, w + n)}; break;
            case spv::Op::OpTypePointer: types[w[0]] = {op, w[1], w[2]}; break;
            case spv::Op::OpTypeImage: types[w[0]] = {op, w[1], w[2]}; break;
            case spv::Op::OpTypeFunction:
            case spv::Op::OpTypeSampledImage:
            case spv::Op::OpTypeSampler: types[w[0]] = {op}; break;
            case spv::Op::OpConstant:
                if (n != 3) Fail("a constant not 32 bits wide");
                type_of[w[1]] = w[0];
                base[w[1]].w[0] = w[2];
                break;
            case spv::Op::OpConstantTrue:
            case spv::Op::OpConstantFalse:
                type_of[w[1]] = w[0];
                base[w[1]].w[0] = op == spv::Op::OpConstantTrue;
                break;
            case spv::Op::OpConstantNull:
                type_of[w[1]] = w[0];
                if (types.at(w[0]).op == spv::Op::OpTypeArray) array_constants[w[1]].assign(Words(w[0]), 0);
                break;
            case spv::Op::OpConstantComposite: {
                type_of[w[1]] = w[0];
                const Type& t{types.at(w[0])};
                if (t.op == spv::Op::OpTypeArray) {
                    std::vector<u32>& words{array_constants[w[1]]};
                    for (u32 i = 2; i < n; ++i) {
                        if (types.at(type_of[w[i]]).op == spv::Op::OpTypeArray) Fail("a constant array of arrays");
                        for (u32 l = 0; l < Lanes(type_of[w[i]]); ++l) words.push_back(base[w[i]].w[l]);
                    }
                } else if (t.op == spv::Op::OpTypeVector) {
                    u32 lane{};
                    for (u32 i = 2; i < n; ++i)
                        for (u32 l = 0; l < Lanes(type_of[w[i]]); ++l) base[w[1]].w[lane++] = base[w[i]].w[l];
                } else {
                    Fail("a constant composite of a struct");
                }
                break;
            }
            case spv::Op::OpVariable:
                type_of[w[1]] = w[0];
                if (!func) {
                    const auto storage_class{static_cast<spv::StorageClass>(w[2])};
                    Val& p{base[w[1]]};
                    switch (storage_class) {
                    case spv::StorageClassStorageBuffer: p.w = {StorageBuffer, w[1], 0, 0}; break;
                    case spv::StorageClassUniformConstant: p.w = {ImageVariable, w[1], 0, 0}; break;
                    case spv::StorageClassInput: p.w = {BuiltinInput, w[1], 0, 0}; break;
                    default: break;   // (Uniform, PushConstant, Private, Workgroup, Output: a load or store of one throws)
                    }
                    break;
                }
                func->body.push_back({op, n, w});
                break;
            case spv::Op::OpFunction:
                type_of[w[1]] = w[0];
                func = &functions[w[1]];
                break;
            case spv::Op::OpFunctionParameter:
                type_of[w[1]] = w[0];
                func->params.push_back(w[1]);
                break;
            case spv::Op::OpFunctionEnd: func = nullptr; break;
            default:
                if (func) {
                    if (op == spv::Op::OpLabel) func->labels[w[0]] = func->body.size();
                    func->body.push_back({op, n, w});
                    if (HasResult(op) && n >= 2) type_of[w[1]] = w[0];
                }
                break;
            }
            at += count;
        }
    }
    static bool HasResult(spv::Op op) {
        switch (op) {
        case spv::Op::OpLabel:
        case spv::Op::OpBranch:
        case spv::Op::OpBranchConditional:
        case spv::Op::OpSelectionMerge:
        case spv::Op::OpLoopMerge:
        case spv::Op::OpReturn:
        case spv::Op::OpReturnValue:
        case spv::Op::OpStore:
        case spv::Op::OpImageWrite:
        case spv::Op::OpUnreachable:
        case spv::Op::OpLine:
        case spv::Op::OpNoLine:
            return false;
        default:
            return true;
        }
    }

    TexelView& View(const Val& image) {
        const auto it{texels.find({image.w[0], image.w[1]})};
        if (it == texels.end()) Fail("no texel buffer at binding " + std::to_string(image.w[0]) + " element " + std::to_string(image.w[1]));
        return it->second;
    }
    std::vector<u32>& Buffer(u32 variable) {
        const auto it{storage.find(bindings.at(variable))};
        if (it == storage.end()) Fail("no storage buffer at binding " + std::to_string(bindings.at(variable)));
        return it->second;
    }

    Val Load(const Val& p, u32 result_type) {
        Val v{};
        const u32 words{types.at(result_type).op == spv::Op::OpTypeImage ? 0 : Words(result_type)};
        switch (p.w[0]) {
        case FunctionMemory: {
            const std::vector<u32>& m{memory.at(p.w[1])};
            if (p.w[2] + words > m.size()) Fail("a Function variable read past its end");
            for (u32 i = 0; i < words; ++i) v.w[i] = m[p.w[2] + i];
            return v;
        }
        case StorageBuffer: {
            const std::vector<u32>& m{Buffer(p.w[1])};
            if (p.w[2] + words > m.size()) Fail("a storage buffer read past its end");
            for (u32 i = 0; i < words; ++i) v.w[i] = m[p.w[2] + i];
            return v;
        }
        case ImageVariable:
            if (types.at(result_type).op != spv::Op::OpTypeImage) Fail("a load of a descriptor not an image");
            v.w = {bindings.at(p.w[1]), p.w[2], 0, 0};
            return v;
        case BuiltinInput: {
            const auto builtin{static_cast<spv::BuiltIn>(builtins.at(p.w[1]))};
            const std::array<u32, 3>& source{builtin == spv::BuiltInWorkgroupId ? workgroup : local};
            if (builtin != spv::BuiltInWorkgroupId && builtin != spv::BuiltInLocalInvocationId) Fail("an input not run here");
            for (u32 i = 0; i < words; ++i) v.w[i] = source.at(p.w[2] + i);
            return v;
        }
        default:
            Fail("a load from a variable not run here");
        }
    }
    void Store(const Val& p, const Val& v, u32 value_type) {
        const u32 words{Words(value_type)};
        std::vector<u32>* m{};
        if (p.w[0] == FunctionMemory) m = &memory.at(p.w[1]);
        else if (p.w[0] == StorageBuffer) m = &Buffer(p.w[1]);
        else Fail("a store to a variable not run here");
        if (p.w[2] + words > m->size()) Fail("a store past a variable's end");
        for (u32 i = 0; i < words; ++i) (*m)[p.w[2] + i] = v.w[i];
    }

    Val Run(const Func& f, const Val* args, size_t nargs, size_t depth) {
        if (depth > kMaxDepth) Fail("calls too deep");
        while (frames.size() <= depth) frames.push_back(base);
        std::vector<Val>& r{frames[depth]};
        if (nargs != f.params.size()) Fail("a call with the wrong arguments");
        for (size_t i = 0; i < nargs; ++i) r[f.params[i]] = args[i];
        const size_t memory_mark{memory.size()};
        u32 block{}, previous{};
        const auto get{[&](u32 id) -> const Val& { return r[id]; }};
        const auto lanes{[&](const Ins& in) { return Lanes(in.w[0]); }};
        const auto binary{[&](const Ins& in, auto&& fn) {
            Val v{};
            const Val& x{get(in.w[2])};
            const Val& y{get(in.w[3])};
            for (u32 l = 0; l < lanes(in); ++l) v.w[l] = fn(x.w[l], y.w[l]);
            r[in.w[1]] = v;
        }};
        const auto unary{[&](const Ins& in, auto&& fn) {
            Val v{};
            const Val& x{get(in.w[2])};
            for (u32 l = 0; l < lanes(in); ++l) v.w[l] = fn(x.w[l]);
            r[in.w[1]] = v;
        }};
        const auto s32{[](u32 x) { return static_cast<std::int32_t>(x); }};
        for (size_t pc = 0; pc < f.body.size();) {
            const Ins& in{f.body[pc++]};
            ++steps;
            switch (in.op) {
            case spv::Op::OpLabel: previous = block, block = in.w[0]; break;
            case spv::Op::OpSelectionMerge:
            case spv::Op::OpLoopMerge:
            case spv::Op::OpLine:
            case spv::Op::OpNoLine: break;
            case spv::Op::OpBranch: pc = f.labels.at(in.w[0]); break;
            case spv::Op::OpBranchConditional: pc = f.labels.at(get(in.w[0]).w[0] ? in.w[1] : in.w[2]); break;
            case spv::Op::OpReturn: memory.resize(memory_mark); return {};
            case spv::Op::OpReturnValue: {
                const Val v{get(in.w[0])};
                memory.resize(memory_mark);
                return v;
            }
            case spv::Op::OpPhi: {
                bool found{};
                for (u32 i = 2; i + 1 < in.count; i += 2)
                    if (in.w[i + 1] == previous) r[in.w[1]] = get(in.w[i]), found = true;
                if (!found) Fail("a phi with no entry for its predecessor");
                break;
            }
            case spv::Op::OpVariable: {
                const u32 pointee{types.at(in.w[0]).b};
                std::vector<u32> words(Words(pointee), 0);
                if (in.count > 3) {
                    if (const auto it{array_constants.find(in.w[3])}; it != array_constants.end()) words = it->second;
                    else for (u32 i = 0; i < words.size(); ++i) words[i] = get(in.w[3]).w[i];
                }
                memory.push_back(std::move(words));
                r[in.w[1]].w = {FunctionMemory, static_cast<u32>(memory.size() - 1), 0, 0};
                break;
            }
            case spv::Op::OpAccessChain:
            case spv::Op::OpInBoundsAccessChain: {
                Val p{get(in.w[2])};
                u32 type{types.at(type_of[in.w[2]]).b};
                for (u32 i = 3; i < in.count; ++i) {
                    const u32 index{get(in.w[i]).w[0]};
                    const Type& t{types.at(type)};
                    if (t.op == spv::Op::OpTypeStruct) {
                        for (u32 m = 0; m < index; ++m) p.w[2] += Words(t.members.at(m));
                        type = t.members.at(index);
                    } else if (t.op == spv::Op::OpTypeArray || t.op == spv::Op::OpTypeRuntimeArray) {
                        if (t.op == spv::Op::OpTypeArray && index >= t.b) Fail("an access chain past an array's end");
                        const bool images{types.at(t.a).op == spv::Op::OpTypeImage};
                        p.w[2] += images ? index : index * Words(t.a);
                        type = t.a;
                    } else if (t.op == spv::Op::OpTypeVector) {
                        p.w[2] += index;
                        type = t.a;
                    } else {
                        Fail("an access chain into a type not run here");
                    }
                }
                r[in.w[1]] = p;
                break;
            }
            case spv::Op::OpLoad: r[in.w[1]] = Load(get(in.w[2]), in.w[0]); break;
            case spv::Op::OpStore: Store(get(in.w[0]), get(in.w[1]), type_of[in.w[1]]); break;
            case spv::Op::OpCopyObject:
            case spv::Op::OpBitcast: {
                if (Words(in.w[0]) != Words(type_of[in.w[2]])) Fail("a bitcast between sizes");
                r[in.w[1]] = get(in.w[2]);
                break;
            }
            case spv::Op::OpCompositeConstruct: {
                Val v{};
                u32 lane{};
                for (u32 i = 2; i < in.count; ++i)
                    for (u32 l = 0; l < Lanes(type_of[in.w[i]]); ++l) v.w.at(lane++) = get(in.w[i]).w[l];
                r[in.w[1]] = v;
                break;
            }
            case spv::Op::OpCompositeExtract: {
                if (in.count != 4 || types.at(type_of[in.w[2]]).op != spv::Op::OpTypeVector) Fail("an extract not from a vector");
                r[in.w[1]] = Val{};
                r[in.w[1]].w[0] = get(in.w[2]).w.at(in.w[3]);
                break;
            }
            case spv::Op::OpIAdd: binary(in, [](u32 x, u32 y) { return x + y; }); break;
            case spv::Op::OpISub: binary(in, [](u32 x, u32 y) { return x - y; }); break;
            case spv::Op::OpIMul: binary(in, [](u32 x, u32 y) { return x * y; }); break;
            case spv::Op::OpUDiv:
                binary(in, [](u32 x, u32 y) {
                    if (y == 0) Fail("a division by zero");
                    return x / y;
                });
                break;
            case spv::Op::OpUMod:
                binary(in, [](u32 x, u32 y) {
                    if (y == 0) Fail("a division by zero");
                    return x % y;
                });
                break;
            case spv::Op::OpShiftLeftLogical:
                binary(in, [](u32 x, u32 y) {
                    if (y >= 32) Fail("a shift past the width");
                    return x << y;
                });
                break;
            case spv::Op::OpShiftRightLogical:
                binary(in, [](u32 x, u32 y) {
                    if (y >= 32) Fail("a shift past the width");
                    return x >> y;
                });
                break;
            case spv::Op::OpShiftRightArithmetic:
                binary(in, [&](u32 x, u32 y) {
                    if (y >= 32) Fail("a shift past the width");
                    return static_cast<u32>(s32(x) >> y);
                });
                break;
            case spv::Op::OpBitwiseAnd: binary(in, [](u32 x, u32 y) { return x & y; }); break;
            case spv::Op::OpBitwiseOr: binary(in, [](u32 x, u32 y) { return x | y; }); break;
            case spv::Op::OpBitwiseXor: binary(in, [](u32 x, u32 y) { return x ^ y; }); break;
            case spv::Op::OpNot: unary(in, [](u32 x) { return ~x; }); break;
            case spv::Op::OpSNegate: unary(in, [](u32 x) { return 0u - x; }); break;
            case spv::Op::OpIEqual: binary(in, [](u32 x, u32 y) -> u32 { return x == y; }); break;
            case spv::Op::OpINotEqual: binary(in, [](u32 x, u32 y) -> u32 { return x != y; }); break;
            case spv::Op::OpULessThan: binary(in, [](u32 x, u32 y) -> u32 { return x < y; }); break;
            case spv::Op::OpULessThanEqual: binary(in, [](u32 x, u32 y) -> u32 { return x <= y; }); break;
            case spv::Op::OpUGreaterThan: binary(in, [](u32 x, u32 y) -> u32 { return x > y; }); break;
            case spv::Op::OpUGreaterThanEqual: binary(in, [](u32 x, u32 y) -> u32 { return x >= y; }); break;
            case spv::Op::OpSLessThan: binary(in, [&](u32 x, u32 y) -> u32 { return s32(x) < s32(y); }); break;
            case spv::Op::OpSLessThanEqual: binary(in, [&](u32 x, u32 y) -> u32 { return s32(x) <= s32(y); }); break;
            case spv::Op::OpSGreaterThan: binary(in, [&](u32 x, u32 y) -> u32 { return s32(x) > s32(y); }); break;
            case spv::Op::OpSGreaterThanEqual: binary(in, [&](u32 x, u32 y) -> u32 { return s32(x) >= s32(y); }); break;
            case spv::Op::OpLogicalAnd: binary(in, [](u32 x, u32 y) -> u32 { return x && y; }); break;
            case spv::Op::OpLogicalOr: binary(in, [](u32 x, u32 y) -> u32 { return x || y; }); break;
            case spv::Op::OpLogicalEqual: binary(in, [](u32 x, u32 y) -> u32 { return (x != 0) == (y != 0); }); break;
            case spv::Op::OpLogicalNotEqual: binary(in, [](u32 x, u32 y) -> u32 { return (x != 0) != (y != 0); }); break;
            case spv::Op::OpLogicalNot: unary(in, [](u32 x) -> u32 { return !x; }); break;
            case spv::Op::OpSelect: {
                const Val& c{get(in.w[2])};
                const Val& x{get(in.w[3])};
                const Val& y{get(in.w[4])};
                const bool scalar{Lanes(type_of[in.w[2]]) == 1};
                Val v{};
                for (u32 l = 0; l < lanes(in); ++l) v.w[l] = (scalar ? c.w[0] : c.w[l]) ? x.w[l] : y.w[l];
                r[in.w[1]] = v;
                break;
            }
            case spv::Op::OpBitFieldUExtract:
            case spv::Op::OpBitFieldSExtract: {
                const u32 offset{get(in.w[3]).w[0]};
                const u32 width{get(in.w[4]).w[0]};
                if (offset + width > 32) Fail("a bit field past the width");
                const bool sign{in.op == spv::Op::OpBitFieldSExtract};
                unary(in, [&](u32 x) {
                    if (width == 0) return 0u;
                    const u32 field{width == 32 ? x : (x >> offset) & ((1u << width) - 1)};
                    return sign && width < 32 && (field >> (width - 1)) ? field | ~((1u << width) - 1) : field;
                });
                break;
            }
            case spv::Op::OpFunctionCall: {
                std::vector<Val> call_args;
                for (u32 i = 3; i < in.count; ++i) call_args.push_back(get(in.w[i]));
                const Val v{Run(functions.at(in.w[2]), call_args.data(), call_args.size(), depth + 1)};
                r[in.w[1]] = v;
                break;
            }
            case spv::Op::OpImageQuerySize: {
                if (Lanes(in.w[0]) != 1) Fail("a size query of more than one dimension");
                r[in.w[1]] = Val{};
                r[in.w[1]].w[0] = static_cast<u32>(View(get(in.w[2])).elements.size());
                break;
            }
            case spv::Op::OpImageFetch:
            case spv::Op::OpImageRead: {
                if (in.count > 4) Fail("an image access with operands");
                TexelView& view{View(get(in.w[2]))};
                const u32 at{get(in.w[3]).w[0]};
                Val v{};
                if (at < view.elements.size()) {
                    v.w = {view.elements[at], 0, 0, 1};
                } else {
                    ++view.reads_past;
                }
                r[in.w[1]] = v;
                break;
            }
            case spv::Op::OpImageWrite: {
                TexelView& view{View(get(in.w[0]))};
                const u32 at{get(in.w[1]).w[0]};
                const u32 value{get(in.w[2]).w[0]};
                if (at >= view.elements.size() || value > view.max) {
                    ++view.bad_writes;
                } else {
                    view.elements[at] = value;
                }
                break;
            }
            default:
                Fail("instruction op " + std::to_string(static_cast<u32>(in.op)) + " not run here");
            }
        }
        Fail("a function ran past its end");
    }
};

} // namespace spirv_run
