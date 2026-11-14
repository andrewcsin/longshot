// SPDX-License-Identifier: GPL-3.0-or-later
// (longshot) A small SPIR-V interpreter for tests/seg_shader_ir.cpp (reports/2026-11-14-texel-codec.md): it runs the back end's
// texel codec functions, and whole compute entry points over texel and storage buffers held in memory, on the CPU, as a Vulkan
// device runs them: 32-bit integer operations, the selections and branches, function calls, Function variables, and the
// buffer and image accesses those programs make. What the back end does not emit there throws, so a module it cannot run is a
// failure, never a pass. A texel buffer is its elements as an R8, R16 or R32 UINT view gives them: (v, 0, 0, 1) inside, zero
// past the end (robust buffer access), and a write past the end or of a value its format cannot hold is counted.
// (NullShader, reports/2026-11-14-null-shader.md) Storage buffers are addressed by the byte, as their blocks' Offset and ArrayStride
// decorations lay them out, in views of 8, 16, 32 and 64-bit elements; each binding (and descriptor array element) has a bound
// range, which OpArrayLength measures, and every access past it is counted (a read at byte 0 apart: a guard's clamped read);
// 32-bit storage and texel atomics, the 8/16/32-bit conversions and the push constants run too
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

    /// Texel buffers by (binding, array element: the piece), storage buffers' words by binding (or by binding and array element
    /// in storage_elements, element 0 too where storage has none), each bound over storage_range's bytes (default: all of them)
    std::map<std::pair<u32, u32>, TexelView> texels;
    std::map<u32, std::vector<u32>> storage;
    std::map<std::pair<u32, u32>, std::vector<u32>> storage_elements;
    std::map<std::pair<u32, u32>, u32> storage_range;
    std::vector<u32> push;          // (the push constants, as words)
    size_t steps{};                 // (instructions run)
    size_t storage_reads_past{};    // (storage reads past a bound range, at byte 0 apart)
    size_t storage_reads_at_zero{}; // (those at byte 0: past a range of fewer bytes than the read, the guards' clamped reads)
    size_t storage_writes_past{};   // (storage stores and atomics past a bound range)
    size_t atomics{};               // (storage and texel atomics run)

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
    // A pointer as a Val: space, object, offset (Function memory: words; storage and push constants: bytes) or element, and for a
    // storage buffer its descriptor array element; a texel pointer: space, binding, element, texel
    enum Space : u32 { FunctionMemory = 1, StorageBuffer = 2, ImageVariable = 3, BuiltinInput = 4, PushSpace = 5, TexelPointer = 6 };

    std::vector<u32> code;
    u32 bound{};
    u32 entry{};
    std::unordered_map<u32, Type> types;
    std::unordered_map<u32, std::string> names;
    std::unordered_map<u32, u32> bindings;
    std::unordered_map<u32, u32> builtins;
    std::unordered_map<u32, std::vector<u32>> array_constants;   // (constant arrays' words)
    std::unordered_map<u32, std::unordered_map<u32, u32>> member_offsets;   // (struct: member -> Offset)
    std::unordered_map<u32, u32> strides;   // (array type: ArrayStride)
    std::unordered_map<u32, bool> blocks;   // (struct types decorated Block)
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
            if (t.a > 64) Fail("a type wider than 64 bits");
            return t.a == 64 ? 2 : 1;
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
    /// A value's bytes as storage and push constant blocks lay them out
    u32 ByteSize(u32 type) const {
        const Type& t{types.at(type)};
        switch (t.op) {
        case spv::Op::OpTypeInt:
        case spv::Op::OpTypeFloat:
            return t.a / 8;
        case spv::Op::OpTypeBool:
            return 4;
        case spv::Op::OpTypeVector:
            return ByteSize(t.a) * t.b;
        case spv::Op::OpTypeArray:
            return Stride(type) * t.b;
        case spv::Op::OpTypeStruct: {
            u32 n{};
            for (const u32 m : t.members) n += ByteSize(m);
            return n;
        }
        default:
            Fail("the byte size of type op " + std::to_string(static_cast<u32>(t.op)));
        }
    }
    u32 Stride(u32 array_type) const {
        const auto it{strides.find(array_type)};
        return it != strides.end() ? it->second : ByteSize(types.at(array_type).a);
    }
    u32 MemberOffset(u32 struct_type, u32 member) const {
        if (const auto it{member_offsets.find(struct_type)}; it != member_offsets.end())
            if (const auto m{it->second.find(member)}; m != it->second.end()) return m->second;
        u32 at{};
        for (u32 i = 0; i < member; ++i) at += ByteSize(types.at(struct_type).members.at(i));
        return at;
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
                if (w[1] == static_cast<u32>(spv::DecorationArrayStride)) strides[w[0]] = w[2];
                if (w[1] == static_cast<u32>(spv::DecorationBlock)) blocks[w[0]] = true;
                break;
            case spv::Op::OpMemberDecorate:
                if (w[2] == static_cast<u32>(spv::DecorationOffset)) member_offsets[w[0]][w[1]] = w[3];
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
                if (n != 3 && n != 4) Fail("a constant wider than 64 bits");
                type_of[w[1]] = w[0];
                base[w[1]].w[0] = w[2];
                base[w[1]].w[1] = n == 4 ? w[3] : 0;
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
                    case spv::StorageClassPushConstant: p.w = {PushSpace, w[1], 0, 0}; break;
                    default: break;   // (Uniform, Private, Workgroup, Output: a load or store of one throws)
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
    std::vector<u32>& Buffer(u32 variable, u32 element) {
        const u32 binding{bindings.at(variable)};
        if (element == 0)
            if (const auto it{storage.find(binding)}; it != storage.end()) return it->second;
        const auto it{storage_elements.find({binding, element})};
        if (it == storage_elements.end())
            Fail("no storage buffer at binding " + std::to_string(binding) + " element " + std::to_string(element));
        return it->second;
    }
    u32 Range(u32 variable, u32 element, const std::vector<u32>& m) const {
        const auto it{storage_range.find({bindings.at(variable), element})};
        return it == storage_range.end() ? static_cast<u32>(m.size() * 4) : it->second;
    }
    /// bytes little-endian from words m at byte offset at, into v's words (a value of 1 or 2 bytes zero-extended in w[0])
    static void ReadBytes(const std::vector<u32>& m, u32 at, u32 bytes, Val& v) {
        if (static_cast<size_t>(at) + bytes > m.size() * 4) Fail("a read past a buffer's memory");
        for (u32 i = 0; i < bytes; ++i) v.w[i / 4] |= ((m[(at + i) / 4] >> (8 * ((at + i) % 4))) & 0xffu) << (8 * (i % 4));
    }
    static void WriteBytes(std::vector<u32>& m, u32 at, u32 bytes, const Val& v) {
        if (static_cast<size_t>(at) + bytes > m.size() * 4) Fail("a write past a buffer's memory");
        for (u32 i = 0; i < bytes; ++i) {
            const u32 shift{8 * ((at + i) % 4)};
            const u32 byte{(v.w[i / 4] >> (8 * (i % 4))) & 0xffu};
            m[(at + i) / 4] = (m[(at + i) / 4] & ~(0xffu << shift)) | (byte << shift);
        }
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
            const std::vector<u32>& m{Buffer(p.w[1], p.w[3])};
            const u32 bytes{ByteSize(result_type)};
            if (p.w[2] + bytes > Range(p.w[1], p.w[3], m)) {
                ++(p.w[2] == 0 ? storage_reads_at_zero : storage_reads_past);
            }
            ReadBytes(m, p.w[2], bytes, v);
            return v;
        }
        case PushSpace:
            ReadBytes(push, p.w[2], ByteSize(result_type), v);
            return v;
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
        if (p.w[0] == StorageBuffer) {
            std::vector<u32>& m{Buffer(p.w[1], p.w[3])};
            const u32 bytes{ByteSize(value_type)};
            if (p.w[2] + bytes > Range(p.w[1], p.w[3], m)) ++storage_writes_past;
            WriteBytes(m, p.w[2], bytes, v);
            return;
        }
        if (p.w[0] != FunctionMemory) Fail("a store to a variable not run here");
        const u32 words{Words(value_type)};
        std::vector<u32>& m{memory.at(p.w[1])};
        if (p.w[2] + words > m.size()) Fail("a store past a variable's end");
        for (u32 i = 0; i < words; ++i) m[p.w[2] + i] = v.w[i];
    }
    /// A 32-bit atomic's word: its old value, and the new one fn makes stored (a storage word or a texel)
    template <typename Fn>
    u32 Atomic(const Val& p, u32 type, Fn&& fn) {
        ++atomics;
        if (p.w[0] == TexelPointer) {
            TexelView& view{View({p.w[1], p.w[2], 0, 0})};
            if (p.w[3] >= view.elements.size()) {
                ++view.bad_writes;
                return 0;
            }
            const u32 old{view.elements[p.w[3]]};
            const u32 now{fn(old)};
            if (now > view.max) ++view.bad_writes;
            else view.elements[p.w[3]] = now;
            return old;
        }
        if (p.w[0] != StorageBuffer || ByteSize(type) != 4) Fail("an atomic not on a 32-bit storage word or texel");
        std::vector<u32>& m{Buffer(p.w[1], p.w[3])};
        if (p.w[2] + 4 > Range(p.w[1], p.w[3], m)) ++storage_writes_past;
        Val v{};
        ReadBytes(m, p.w[2], 4, v);
        const u32 old{v.w[0]};
        v.w[0] = fn(old);
        WriteBytes(m, p.w[2], 4, v);
        return old;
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
                const bool bytes{p.w[0] == StorageBuffer || p.w[0] == PushSpace};   // (laid out by Offset and ArrayStride)
                for (u32 i = 3; i < in.count; ++i) {
                    const u32 index{get(in.w[i]).w[0]};
                    const Type& t{types.at(type)};
                    if (t.op == spv::Op::OpTypeStruct) {
                        if (bytes) p.w[2] += MemberOffset(type, index);
                        else for (u32 m = 0; m < index; ++m) p.w[2] += Words(t.members.at(m));
                        type = t.members.at(index);
                    } else if (t.op == spv::Op::OpTypeArray || t.op == spv::Op::OpTypeRuntimeArray) {
                        if (t.op == spv::Op::OpTypeArray && index >= t.b) Fail("an access chain past an array's end");
                        const bool images{types.at(t.a).op == spv::Op::OpTypeImage};
                        if (bytes && blocks.contains(t.a)) p.w[3] = index;   // (a storage buffer descriptor array: its element)
                        else if (bytes) p.w[2] += index * Stride(type);
                        else p.w[2] += images ? index : index * Words(t.a);
                        type = t.a;
                    } else if (t.op == spv::Op::OpTypeVector) {
                        p.w[2] += bytes ? index * ByteSize(t.a) : index;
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
            // (NullShader) storage buffer lengths, the 8/16/32-bit conversions, atomics, float adds and bit field inserts
            case spv::Op::OpArrayLength: {
                const Val& p{get(in.w[2])};
                const u32 block_type{types.at(type_of[in.w[2]]).b};
                const u32 member{in.w[3]};
                const u32 array_type{types.at(block_type).members.at(member)};
                if (p.w[0] != StorageBuffer || types.at(array_type).op != spv::Op::OpTypeRuntimeArray) Fail("an array length not run here");
                const u32 at{p.w[2] + MemberOffset(block_type, member)};
                const u32 range{Range(p.w[1], p.w[3], Buffer(p.w[1], p.w[3]))};
                r[in.w[1]] = Val{};
                r[in.w[1]].w[0] = range > at ? (range - at) / Stride(array_type) : 0;
                break;
            }
            case spv::Op::OpUConvert:
            case spv::Op::OpSConvert: {
                const auto width{[&](u32 type) {
                    const Type& t{types.at(types.at(type).op == spv::Op::OpTypeVector ? types.at(type).a : type)};
                    return t.a;
                }};
                const u32 to{width(in.w[0])}, from{width(type_of[in.w[2]])};
                if (to > 32 || from > 32) Fail("a 64-bit conversion not run here");
                const bool sign{in.op == spv::Op::OpSConvert};
                unary(in, [&](u32 x) {
                    u32 v{from == 32 ? x : x & ((1u << from) - 1)};
                    if (sign && from < 32 && (v >> (from - 1))) v |= ~((1u << from) - 1);
                    return to == 32 ? v : v & ((1u << to) - 1);
                });
                break;
            }
            case spv::Op::OpAtomicIAdd:
            case spv::Op::OpAtomicSMin:
            case spv::Op::OpAtomicUMin:
            case spv::Op::OpAtomicSMax:
            case spv::Op::OpAtomicUMax:
            case spv::Op::OpAtomicAnd:
            case spv::Op::OpAtomicOr:
            case spv::Op::OpAtomicXor:
            case spv::Op::OpAtomicExchange: {
                const u32 value{get(in.w[5]).w[0]};
                const spv::Op op{in.op};
                const u32 old{Atomic(get(in.w[2]), in.w[0], [&](u32 x) -> u32 {
                    switch (op) {
                    case spv::Op::OpAtomicIAdd: return x + value;
                    case spv::Op::OpAtomicSMin: return s32(x) < s32(value) ? x : value;
                    case spv::Op::OpAtomicUMin: return x < value ? x : value;
                    case spv::Op::OpAtomicSMax: return s32(x) > s32(value) ? x : value;
                    case spv::Op::OpAtomicUMax: return x > value ? x : value;
                    case spv::Op::OpAtomicAnd: return x & value;
                    case spv::Op::OpAtomicOr: return x | value;
                    case spv::Op::OpAtomicXor: return x ^ value;
                    default: return value;
                    }
                })};
                r[in.w[1]] = Val{};
                r[in.w[1]].w[0] = old;
                break;
            }
            case spv::Op::OpAtomicCompareExchange: {
                const u32 value{get(in.w[6]).w[0]};
                const u32 comparator{get(in.w[7]).w[0]};
                const u32 old{Atomic(get(in.w[2]), in.w[0], [&](u32 x) { return x == comparator ? value : x; })};
                r[in.w[1]] = Val{};
                r[in.w[1]].w[0] = old;
                break;
            }
            case spv::Op::OpImageTexelPointer: {
                const Val& image{get(in.w[2])};
                if (image.w[0] != ImageVariable) Fail("a texel pointer not of an image variable");
                r[in.w[1]].w = {TexelPointer, bindings.at(image.w[1]), image.w[2], get(in.w[3]).w[0]};
                break;
            }
            case spv::Op::OpFAdd:
                binary(in, [](u32 x, u32 y) {
                    float a, b;
                    std::memcpy(&a, &x, 4);
                    std::memcpy(&b, &y, 4);
                    const float c{a + b};
                    u32 out;
                    std::memcpy(&out, &c, 4);
                    return out;
                });
                break;
            case spv::Op::OpBitFieldInsert: {
                const u32 offset{get(in.w[4]).w[0]};
                const u32 width{get(in.w[5]).w[0]};
                if (offset + width > 32) Fail("a bit field past the width");
                const u32 mask{width == 32 ? ~0u : ((1u << width) - 1) << offset};
                binary(in, [&](u32 x, u32 y) { return (x & ~mask) | ((y << offset) & mask); });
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
