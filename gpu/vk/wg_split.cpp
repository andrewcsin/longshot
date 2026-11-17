// (longshot) A compute program's workgroups split in z: see wg_split.h
#include "wg_split.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace mkwvk::wgsplit {
namespace {

enum : uint32_t {
    OpExtInst = 12, OpEntryPoint = 15, OpExecutionMode = 16, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypeArray = 28, OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpFunctionCall = 57,
    OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71,
    OpMemberDecorate = 72, OpCompositeExtract = 81, OpCompositeInsert = 82, OpCopyObject = 83, OpBitcast = 124, OpIAdd = 128,
    OpISub = 130, OpIMul = 132, OpUDiv = 134, OpUMod = 137, OpShiftRightLogical = 194, OpShiftRightArithmetic = 195,
    OpShiftLeftLogical = 196, OpControlBarrier = 224, OpMemoryBarrier = 225, OpPhi = 245, OpExecutionModeId = 331,
};
enum : uint32_t { ExecGLCompute = 5, ModeLocalSize = 17, ModeLocalSizeId = 38, DecoBuiltIn = 11 };
enum : uint32_t { StorageInput = 1, StorageWorkgroup = 4 };
enum : uint32_t {
    BiNumWorkgroups = 24, BiWorkgroupSize = 25, BiWorkgroupId = 26, BiLocalInvocationId = 27, BiGlobalInvocationId = 28,
    BiLocalInvocationIndex = 29, BiNumSubgroups = 38, BiSubgroupId = 40,
};
enum : uint32_t { ScopeSubgroup = 3, ScopeInvocation = 4, SemWorkgroupMemory = 0x100 };

struct Ins {
    size_t at;   // (word index of its first word)
    uint32_t op, len;
};

/// An index affine in the local IDs: cx*x + cy*y + cz*z + c
struct Affine {
    int64_t cx = 0, cy = 0, cz = 0, c = 0;
    bool operator==(const Affine& o) const { return cx == o.cx && cy == o.cy && cz == o.cz && c == o.c; }
    bool constant() const { return !cx && !cy && !cz; }
    /// every coefficient within 2^31: each step below then stays far inside int64 (a product of two is at most 2^62), and a
    /// value past it is refused rather than followed
    bool small() const {
        constexpr int64_t kLimit = (int64_t)1 << 31;
        return cx > -kLimit && cx < kLimit && cy > -kLimit && cy < kLimit && cz > -kLimit && cz < kLimit && c > -kLimit &&
               c < kLimit;
    }
};

struct Module {
    const uint32_t* w;
    size_t n;
    std::vector<Ins> ins;
    std::map<uint32_t, size_t> def;   // (result id -> its instruction, for the instructions read below)
    std::map<uint32_t, uint32_t> builtin;   // (variable -> its BuiltIn)
    uint32_t word(const Ins& i, uint32_t k) const { return k < i.len ? w[i.at + k] : 0; }
    const Ins* of(uint32_t id) const {
        auto it = def.find(id);
        return it == def.end() ? nullptr : &ins[it->second];
    }
    /// a 32-bit integer OpConstant's value
    bool constant(uint32_t id, uint32_t& v) const {
        const Ins* d = of(id);
        if (!d || d->op != OpConstant || d->len != 4) return false;
        const Ins* t = of(word(*d, 1));
        if (!t || t->op != OpTypeInt || word(*t, 2) != 32) return false;
        v = word(*d, 3);
        return true;
    }
};

bool has_result(uint32_t op, uint32_t& type_at, uint32_t& id_at) {
    // (the instructions this file reads the result of; the others' results are never looked up)
    switch (op) {
    case OpTypeInt: case OpTypeFloat: case OpTypeVector: case OpTypeArray: case OpTypePointer:
        type_at = 0, id_at = 1;
        return true;
    case OpConstant: case OpFunction: case OpVariable: case OpLoad: case OpAccessChain: case OpInBoundsAccessChain:
    case OpCompositeExtract: case OpCopyObject: case OpBitcast: case OpIAdd: case OpISub: case OpIMul:
    case OpShiftRightLogical: case OpShiftRightArithmetic: case OpShiftLeftLogical: case OpPhi:
        type_at = 1, id_at = 2;
        return true;
    default:
        return false;
    }
}

/// Group operations whose scope (their third word) must be a subgroup's: the old group ops and the non-uniform ones
bool scoped_group_op(uint32_t op) {
    return (op >= 261 && op <= 273) || (op >= 333 && op <= 366) || op == 4431 /* OpGroupNonUniformRotateKHR */ ||
           (op >= 5000 && op <= 5007) /* AMD group ops */;
}

/// Whether word k of an instruction is a literal, not an id, for the instructions with literals among their words that a
/// shader's functions commonly have (a literal that equals a variable's id would otherwise read as a use of it; one this
/// misses is taken as a use, and the module is refused, never split wrongly)
bool literal_at(uint32_t op, uint32_t k) {
    switch (op) {
    case OpExtInst: return k == 4;   // (the extended instruction's number)
    case OpCompositeExtract: return k >= 4;
    case OpCompositeInsert: return k >= 5;
    case 79 /* OpVectorShuffle */: return k >= 5;
    case 247 /* OpSelectionMerge */: return k == 2;
    case 246 /* OpLoopMerge */: return k >= 3;
    case OpLoad: return k >= 4;
    case OpStore: return k >= 3;
    case 251 /* OpSwitch */: return k >= 3 && k % 2 == 1;   // (selector, default, then literal / label pairs)
    default: return false;
    }
}

struct Evaluator {
    const Module& m;
    uint32_t lid_var;
    std::map<uint32_t, int> state;   // (1 in progress, 2 done, 3 failed)
    std::map<uint32_t, Affine> value;

    bool eval(uint32_t id, Affine& out) {
        auto st = state.find(id);
        if (st != state.end()) {
            if (st->second == 2) return out = value[id], true;
            return false;   // (failed, or in progress: a cycle the phi rule below did not allow)
        }
        state[id] = 1;
        Affine a;
        const bool ok = eval_def(id, a) && a.small();
        state[id] = ok ? 2 : 3;
        if (ok) value[id] = a, out = a;
        return ok;
    }

    bool eval_def(uint32_t id, Affine& a) {
        uint32_t v = 0;
        if (m.constant(id, v)) return a.c = (int64_t)v, true;   // (as unsigned: one of 2^31 or more is not small(), refused)
        const Ins* d = m.of(id);
        if (!d) return false;
        switch (d->op) {
        case OpCompositeExtract: {
            const Ins* src = m.of(m.word(*d, 3));
            if (d->len != 5 || !src || src->op != OpLoad || m.word(*src, 3) != lid_var) return false;
            const uint32_t c = m.word(*d, 4);
            if (c > 2) return false;
            (c == 0 ? a.cx : c == 1 ? a.cy : a.cz) = 1;
            return true;
        }
        case OpCopyObject:
        case OpBitcast:
            return eval(m.word(*d, 3), a);
        case OpIAdd:
        case OpISub: {
            Affine l, r;
            if (!eval(m.word(*d, 3), l) || !eval(m.word(*d, 4), r)) return false;
            const int64_t s = d->op == OpIAdd ? 1 : -1;
            a = {l.cx + s * r.cx, l.cy + s * r.cy, l.cz + s * r.cz, l.c + s * r.c};
            return true;
        }
        case OpIMul: {
            Affine l, r;
            if (!eval(m.word(*d, 3), l) || !eval(m.word(*d, 4), r)) return false;
            if (!l.constant() && !r.constant()) return false;
            const Affine& v = l.constant() ? r : l;
            const int64_t f = l.constant() ? l.c : r.c;
            a = {v.cx * f, v.cy * f, v.cz * f, v.c * f};
            return true;
        }
        case OpShiftLeftLogical: {
            Affine l, r;
            if (!eval(m.word(*d, 3), l) || !eval(m.word(*d, 4), r) || !r.constant() || r.c < 0 || r.c > 30) return false;
            const int64_t f = (int64_t)1 << r.c;
            a = {l.cx * f, l.cy * f, l.cz * f, l.c * f};
            return true;
        }
        case OpPhi: {
            // (every incoming value the same affine index; an incoming phi still being evaluated is a loop back to it: it
            // merges only the values found for its other incoming ones)
            bool any = false;
            for (uint32_t k = 3; k + 1 < d->len; k += 2) {
                const uint32_t in = m.word(*d, k);
                auto st = state.find(in);
                if (st != state.end() && st->second == 1) {
                    const Ins* p = m.of(in);
                    if (p && p->op == OpPhi) continue;
                    return false;
                }
                Affine v;
                if (!eval(in, v)) return false;
                if (any && !(v == a)) return false;
                a = v, any = true;
            }
            return any;
        }
        default:
            return false;
        }
    }
};

}   // namespace

uint32_t split_for(uint32_t x, uint32_t y, uint32_t z) {
    uint32_t k = 1;
    while ((uint64_t)x * y * z / k > 256 && k < z && z % (k * 2) == 0) k *= 2;
    return (uint64_t)x * y * z / k <= 256 ? k : 1;
}

Grid pick(bool ready, bool indirect, uint32_t x, uint32_t y, uint32_t z, uint32_t k, uint32_t max_z) {
    Grid g{false, x, y, z};
    if (ready && !indirect && k > 1 && z > 0 && (uint64_t)z * k <= max_z) g.split = true, g.z = z * k;
    return g;
}

bool listed(uint64_t key, const char* value) {
    if (!value || !*value || !strcmp(value, "0")) return false;
    if (!strcmp(value, "1")) return key == kDefaultKey;
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    for (const char* p = value; *p;) {
        const char* e = strchr(p, ',');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        bool match = len > 0 && len <= 16;
        for (size_t i = 0; match && i < len; i++) {
            char c = p[i];
            if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
            match = c == hex[i];
        }
        if (match) return true;
        p = e ? e + 1 : p + len;
    }
    return false;
}

bool rewrite(const uint32_t* words, size_t count, uint32_t k, std::vector<uint32_t>& out, std::string& why, Shape* shape,
             Mutation mutation) {
    const auto no = [&](const char* fmt, auto... a) {
        if constexpr (sizeof...(a) == 0) {
            why = fmt;
        } else {
            char b[200];
            snprintf(b, sizeof b, fmt, a...);
            why = b;
        }
        return false;
    };
    if (count < 5 || words[0] != 0x07230203u) return no("not SPIR-V");
    if (k < 2) return no("k %u: nothing to split", k);
    Module m{words, count, {}, {}, {}};
    for (size_t i = 5; i < count;) {
        const uint32_t op = words[i] & 0xFFFFu, len = words[i] >> 16;
        if (!len || i + len > count) return no("instruction at word %zu runs past the end", i);
        m.ins.push_back({i, op, len});
        uint32_t ta = 0, ia = 0;
        if (has_result(op, ta, ia) && ia < len) m.def[words[i + ia]] = m.ins.size() - 1;
        i += len;
    }

    // ---- the entry point, its size, its built-ins, its functions
    const Ins* entry = nullptr;
    size_t local_size_at = 0;
    uint32_t X = 0, Y = 0, Z = 0;
    std::set<uint32_t> interface;
    uint32_t uint_type = 0;
    for (const Ins& i : m.ins) {
        switch (i.op) {
        case OpEntryPoint: {
            if (entry) return no("more than one entry point");
            entry = &i;
            if (m.word(i, 1) != ExecGLCompute) return no("not a compute shader");
            // (the name: a nul-terminated string from word 3; the interface after it)
            size_t k3 = 3;
            while (k3 < i.len) {
                const uint32_t v = m.word(i, (uint32_t)k3++);
                if (!(v & 0xFF000000u) || !(v & 0xFF0000u) || !(v & 0xFF00u) || !(v & 0xFFu)) break;
            }
            for (; k3 < i.len; k3++) interface.insert(m.word(i, (uint32_t)k3));
            break;
        }
        case OpExecutionMode:
            if (m.word(i, 2) == ModeLocalSize) {
                local_size_at = i.at + 3, X = m.word(i, 3), Y = m.word(i, 4), Z = m.word(i, 5);
            }
            break;
        case OpExecutionModeId:
            if (m.word(i, 2) == ModeLocalSizeId) return no("its size is given by ids");
            break;
        case OpDecorate:
            if (m.word(i, 2) == DecoBuiltIn) {
                const uint32_t b = m.word(i, 3);
                if (b == BiNumWorkgroups || b == BiWorkgroupSize || b == BiGlobalInvocationId || b == BiLocalInvocationIndex ||
                    b == BiNumSubgroups || b == BiSubgroupId)
                    return no("it reads built-in %u", b);
                m.builtin[m.word(i, 1)] = b;
            }
            break;
        case OpMemberDecorate:
            if (m.word(i, 3) == DecoBuiltIn) return no("a built-in in a block");
            break;
        case OpTypeInt:
            if (!uint_type && m.word(i, 2) == 32 && m.word(i, 3) == 0) uint_type = m.word(i, 1);
            break;
        default:
            break;
        }
    }
    if (!entry) return no("no entry point");
    if (!local_size_at) return no("no LocalSize");
    if (!uint_type) return no("no 32-bit unsigned type");
    if (!X || !Y || !Z || X > 1024 || Y > 1024 || Z > 1024) return no("its size %ux%ux%u is not a workgroup's", X, Y, Z);
    if (Z % k) return no("its z size %u is not a multiple of %u", Z, k);
    if ((X * Y) % 32) return no("its z planes (%ux%u) are not whole waves of 32", X, Y);
    uint32_t wg_var = 0, lid_var = 0;
    for (const auto& [var, b] : m.builtin) {
        if (b == BiWorkgroupId) wg_var = var;
        if (b == BiLocalInvocationId) lid_var = var;
    }
    if (!wg_var || !interface.count(wg_var)) return no("no WorkgroupId in its interface");

    // (functions and which are reached from the entry point)
    struct Fn {
        size_t first = 0, last = 0;   // (instruction indices)
        std::vector<uint32_t> calls;
    };
    std::map<uint32_t, Fn> fns;
    uint32_t cur = 0;
    for (size_t ix = 0; ix < m.ins.size(); ix++) {
        const Ins& i = m.ins[ix];
        if (i.op == OpFunction) cur = m.word(i, 2), fns[cur].first = ix;
        if (cur && i.op == OpFunctionCall) fns[cur].calls.push_back(m.word(i, 3));
        if (i.op == OpFunctionEnd && cur) fns[cur].last = ix, cur = 0;
    }
    std::set<uint32_t> reached;
    std::vector<uint32_t> todo{m.word(*entry, 2)};
    while (!todo.empty()) {
        const uint32_t f = todo.back();
        todo.pop_back();
        if (!reached.insert(f).second) continue;
        if (!fns.count(f)) return no("function %u is not defined", f);
        for (uint32_t c : fns[f].calls) todo.push_back(c);
    }

    // ---- workgroup variables: each an array of 32-bit words
    std::map<uint32_t, uint32_t> shared_len;   // (variable -> its words)
    for (const Ins& i : m.ins) {
        if (i.op != OpVariable || m.word(i, 3) != StorageWorkgroup) continue;
        if (i.len > 4) return no("workgroup variable %u has an initializer", m.word(i, 2));
        const Ins* pt = m.of(m.word(i, 1));
        const Ins* at = pt ? m.of(m.word(*pt, 3)) : nullptr;
        const Ins* et = at && at->op == OpTypeArray ? m.of(m.word(*at, 2)) : nullptr;
        uint32_t len = 0;
        if (!et || (et->op != OpTypeInt && et->op != OpTypeFloat) || m.word(*et, 2) != 32 || !m.constant(m.word(*at, 3), len))
            return no("workgroup variable %u is not an array of 32-bit words", m.word(i, 2));
        shared_len[m.word(i, 2)] = len;
    }

    // ---- what the reached functions do
    Shape sh;
    sh.x = X, sh.y = Y, sh.z = Z;
    std::map<uint32_t, uint32_t> shared_ptr;   // (access chain into a workgroup variable -> the variable)
    std::map<uint32_t, int64_t> slot_of;       // (variable -> its S, once one access gave it)
    Evaluator ev{m, lid_var, {}, {}};
    // (first every access into workgroup memory and its index, then every other instruction: a phi may name a value defined
    // after it, so the pointers into workgroup memory are all known before any use of them is looked at)
    for (uint32_t f : reached) {
        const Fn& fn = fns[f];
        for (size_t ix = fn.first; ix <= fn.last; ix++) {
            const Ins& i = m.ins[ix];
            if ((i.op == OpAccessChain || i.op == OpInBoundsAccessChain) && shared_len.count(m.word(i, 3))) {
                const uint32_t var = m.word(i, 3), res = m.word(i, 2);
                if (i.len != 5) return no("an access into workgroup variable %u is not one index", var);
                // (the word index: (S*lin + c) >> 2 in bytes, or S*lin + c in words)
                uint32_t idx = m.word(i, 4), two = 0;
                bool bytes = false;
                if (const Ins* d = m.of(idx); d && (d->op == OpShiftRightArithmetic || d->op == OpShiftRightLogical) &&
                                              m.constant(m.word(*d, 4), two) && two == 2)
                    idx = m.word(*d, 3), bytes = true;
                Affine a;
                if (!ev.eval(idx, a)) return no("shared index %u is not affine in the local IDs", m.word(i, 4));
                if (bytes) {
                    if (a.cx % 4 || a.cy % 4 || a.cz % 4 || a.c % 4) return no("shared byte index %u is not word-aligned", idx);
                    a = {a.cx / 4, a.cy / 4, a.cz / 4, a.c / 4};
                }
                const int64_t S = a.cx;   // (|a.cx| < 2^31 and X, Y, Z <= 1024: the products below stay within int64)
                if (S <= 0 || S > ((int64_t)1 << 20) || a.cy != (int64_t)X * S || a.cz != (int64_t)X * Y * S || a.c < 0 || a.c >= S)
                    return no("shared index %u is not the invocation's own slot (%lld %lld %lld + %lld)", m.word(i, 4),
                              (long long)a.cx, (long long)a.cy, (long long)a.cz, (long long)a.c);
                if (slot_of.count(var) && slot_of[var] != S) return no("two slot sizes in workgroup variable %u", var);
                slot_of[var] = S;
                const int64_t most = S * X * Y * Z;   // (words; the byte index is 4x: it must not wrap or turn negative)
                if (most > shared_len[var] || most * 4 >= ((int64_t)1 << 31)) return no("the slots do not fit variable %u", var);
                shared_ptr[res] = var;
                sh.shared_accesses++, sh.slot_words = (uint32_t)S;
            }
        }
    }
    for (uint32_t f : reached) {
        const Fn& fn = fns[f];
        for (size_t ix = fn.first; ix <= fn.last; ix++) {
            const Ins& i = m.ins[ix];
            if (i.op == OpControlBarrier) {
                uint32_t e = 0, s = 0;
                if (!m.constant(m.word(i, 1), e) || !m.constant(m.word(i, 2), s)) return no("a barrier's scope is not a constant");
                if ((e != ScopeSubgroup && e != ScopeInvocation) || (s != ScopeSubgroup && s != ScopeInvocation))
                    return no("a barrier of scope %u/%u", e, s);
            } else if (i.op == OpMemoryBarrier) {
                uint32_t s = 0, sem = 0;
                if (!m.constant(m.word(i, 1), s) || !m.constant(m.word(i, 2), sem)) return no("a memory barrier is not constant");
                if (s != ScopeSubgroup && s != ScopeInvocation) return no("a memory barrier of scope %u", s);
            } else if (scoped_group_op(i.op)) {
                uint32_t s = 0;
                if (!m.constant(m.word(i, 3), s) || s != ScopeSubgroup) return no("group operation %u of scope %u", i.op, s);
            }
            // (the ID built-ins: read whole only)
            for (uint32_t v : {wg_var, lid_var}) {
                if (!v) continue;
                for (uint32_t k2 = 1; k2 < i.len; k2++)
                    if (m.word(i, k2) == v && !literal_at(i.op, k2) && !(i.op == OpLoad && k2 == 3))
                        return no("built-in %u used by instruction %u", m.builtin[v], i.op);
            }
            if ((i.op == OpAccessChain || i.op == OpInBoundsAccessChain) && shared_len.count(m.word(i, 3)))
                continue;   // (checked above)
            // (any other use of a workgroup variable, or of a pointer into it, than as an OpLoad's or OpStore's pointer)
            for (uint32_t k2 = 1; k2 < i.len; k2++) {
                if (literal_at(i.op, k2)) continue;
                const uint32_t v = m.word(i, k2);
                if (!shared_len.count(v) && !shared_ptr.count(v)) continue;
                const bool ptr_use = (i.op == OpLoad && k2 == 3 && shared_ptr.count(v)) || (i.op == OpStore && k2 == 1 && shared_ptr.count(v));
                if (!ptr_use) return no("workgroup memory used by instruction %u", i.op);
            }
        }
    }

    // ---- the rewrite
    uint32_t bound = words[3];
    const uint32_t ck = bound++, czk = bound++;
    std::vector<uint32_t> o;
    o.reserve(count + 64);
    o.insert(o.end(), words, words + 5);
    const auto emit = [&](uint32_t op, std::initializer_list<uint32_t> ops) {
        o.push_back((uint32_t)(ops.size() + 1) << 16 | op);
        o.insert(o.end(), ops.begin(), ops.end());
    };
    for (const Ins& i : m.ins) {
        const uint32_t* iw = words + i.at;
        if (i.at + 3 == local_size_at) {
            o.insert(o.end(), iw, iw + i.len);
            o[o.size() - i.len + 5] = Z / k;
            continue;
        }
        if (i.op == OpLoad && (m.word(i, 3) == wg_var || (lid_var && m.word(i, 3) == lid_var))) {
            const uint32_t vt = m.word(i, 1), res = m.word(i, 2), var = m.word(i, 3);
            const bool group = var == wg_var;
            if ((group && mutation == Mutation::no_group_divide) || (!group && mutation == Mutation::no_local_remap)) {
                o.insert(o.end(), iw, iw + i.len);
                continue;
            }
            const uint32_t raw = bound++;
            std::vector<uint32_t> load(iw, iw + i.len);
            load[2] = raw;
            o.insert(o.end(), load.begin(), load.end());
            const uint32_t z = bound++, nz = bound++;
            emit(OpCompositeExtract, {uint_type, z, raw, 2});
            if (group) {
                emit(OpUDiv, {uint_type, nz, z, ck});
            } else {
                const uint32_t w = bound++, wz = bound++, part = bound++, off = bound++;
                emit(OpLoad, {vt, w, wg_var});
                emit(OpCompositeExtract, {uint_type, wz, w, 2});
                emit(mutation == Mutation::no_local_offset ? OpUDiv : OpUMod, {uint_type, part, wz, ck});
                emit(OpIMul, {uint_type, off, part, czk});
                emit(OpIAdd, {uint_type, nz, z, off});
            }
            emit(OpCompositeInsert, {vt, res, nz, raw, 2});
            sh.loads_remapped++;
            continue;
        }
        o.insert(o.end(), iw, iw + i.len);
        if (i.op == OpTypeInt && m.word(i, 1) == uint_type) {
            emit(OpConstant, {uint_type, ck, k});
            emit(OpConstant, {uint_type, czk, Z / k});
        }
    }
    o[3] = bound;
    out.swap(o);
    if (shape) *shape = sh;
    why.clear();
    return true;
}

}   // namespace mkwvk::wgsplit
