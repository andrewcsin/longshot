// The water's own game lighting taken out of a water program's fragment module (vk_progcache.cpp, vk_draw.cpp, docs/ray-tracing.md, Water). Nothing of Vulkan here, so that tests/test_rt_water_spirv.py can run it on stand-in
// modules compiled with glslang and check what it makes. Ours, not #727's.
//
// THE PROBLEM. The game's water is blended, drawn after the fog's composite, and lights itself in its own program (docs/ray-tracing.md, Water): a baked ambient from the vertex attributes 13 to 15, the sun by its colour in the light block,
// the game's light list (a loop over the lights of the pixel's cluster, its count read from the list's storage block), and the diffuse scale of the draw, which the three diffuse accumulators are multiplied by. The path-traced mode has
// replaced all of that for everything else; the water kept it, and in a dungeon the mode lights dark showed white glints of lights the mode has off and green patches of the baked ambient.
//
// THE PATCH. The module is made again with the VALUE those loads give replaced by zero: `%v = OpLoad %t %ptr` becomes `%v = OpCopyObject %t %zero` (the zero being a constant of the same type, found or added to the module's global
// section, the bound raised), for
//   diffuse   a load of the draw's constant block (`c5`, either view) at the word 106: the scale of the three diffuse accumulators
//   lights    a load of the storage block `ssbo0` (the u32 view) at `((x + (y + 8)) - z) >> 2`: the cluster's light count; the program tests it (> 0) before its loop, so a count of zero skips the whole loop, its diffuse and its GGX
//   sun       a load of the light block (`c6`, either view) at the words 20, 21, 22: the sun's colour
//   ambient   a load of the input attributes 13, 14 or 15 (the vertex-baked spherical harmonics), whole or by component
// What stays: the refraction of the scene's copy (which already shows the mode's picture), the tint, the thickness's absorption, the fog, and the environment cube's specular lookup, which the traced reflection replaces (bit 8). A term a
// program does not have is simply not found; the report counts what was found for each, so the status line can say a program is patched in part. The instructions are replaced in place and nothing is moved but the new
// constants (inserted before the first function), so every id is still defined before its use and no block's structure changes.
//
// What it does not do, and why: it has not been through spirv-val (none on the machine that wrote it); tests/test_rt_water_spirv.py checks the structure (ids defined before use, the types, the bound, the module parses) on stand-ins.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace mkwvk::rt_water_spirv {

/// What was found and made zero, by term; `why` is "" when the module was patched in whole or in part, else why not
struct Report {
    uint32_t diffuse = 0, lights = 0, sun = 0, ambient = 0;
    std::string why;
    uint32_t total() const { return diffuse + lights + sun + ambient; }
};

/// The three water programs the census named first (rt_refl_buf_policy.h is_water has two of them, the surface's own the third): taken whatever the rule says
inline bool is_water_key(uint64_t key) { return key == 0x51b56e5cab37da1full || key == 0x77882e71868293d1ull || key == 0x6aec94b96e0e8953ull; }
/// What makes a program a water program, by the rule and not by a list: a fragment program of the game's forward-lit family that lights itself with the draw's diffuse scale (c5 word 106 loaded for the three diffuse accumulators), the sun's colour
/// (c6 words 20 to 22) and the cluster's light list (its count read from ssbo0 at ((x + (y + 8)) - z) >> 2), and takes its ambient from the vertex-baked attributes 13 to 15 instead of the environment cube: the report finds all three, and the guide patch
/// finds no diffuse environment lookup in it. The cache has 37 such programs (the water's three, the others of the same family: ice, glass, the translucent materials), and each has the game's own light doubled over the mode's the same way
inline bool is_water_program(uint64_t key, const Report& r, bool no_diffuse_cube) { return is_water_key(key) || (no_diffuse_cube && r.diffuse >= 1 && r.lights >= 1 && r.sun >= 1); }

namespace detail {

constexpr uint32_t kOpName = 5, kOpTypeInt = 21, kOpTypeFloat = 22, kOpTypeVector = 23, kOpConstant = 43, kOpConstantComposite = 44, kOpFunction = 54, kOpVariable = 59, kOpLoad = 61, kOpAccessChain = 65,
                   kOpIAdd = 128, kOpISub = 130, kOpCopyObject = 83, kOpShiftRightLogical = 194;
constexpr uint32_t kHeader = 5;   // (words before the first instruction)

struct Inst {
    size_t at = 0;       // (the first word)
    uint32_t op = 0, n = 0;
};

inline std::string name_at(const std::vector<uint32_t>& w, const Inst& i) {
    std::string s;
    for (uint32_t k = 2; k < i.n; k++) {
        const uint32_t x = w[i.at + k];
        for (int b = 0; b < 4; b++) {
            const char c = static_cast<char>((x >> (8 * b)) & 255u);
            if (!c) return s;
            s += c;
        }
    }
    return s;
}

struct Module {
    const std::vector<uint32_t>& w;
    std::vector<Inst> insts;
    std::unordered_map<uint32_t, size_t> def;                      // (result id -> instruction)
    std::unordered_map<uint32_t, std::vector<uint32_t>> named;     // (a name -> the ids it names)
    uint32_t bound = 0;
    bool ok = false;

    explicit Module(const std::vector<uint32_t>& words) : w(words) {
        if (w.size() < kHeader + 1 || w[0] != 0x07230203u) return;
        bound = w[3];
        for (size_t at = kHeader; at < w.size();) {
            const uint32_t n = w[at] >> 16, op = w[at] & 0xffffu;
            if (!n || at + n > w.size()) return;
            insts.push_back({at, op, n});
            at += n;
        }
        for (size_t k = 0; k < insts.size(); k++) {
            const Inst& i = insts[k];
            const auto has_result = [&](uint32_t o) {
                // (the ops this module needs to know: the types, the constants, the variables, the loads and the arithmetic)
                return o == kOpTypeInt || o == kOpTypeFloat || o == kOpTypeVector;
            };
            if (has_result(i.op)) def[w[i.at + 1]] = k;
            else if (i.op == kOpConstant || i.op == kOpConstantComposite || i.op == kOpVariable || i.op == kOpLoad || i.op == kOpAccessChain || i.op == kOpIAdd || i.op == kOpISub || i.op == kOpShiftRightLogical ||
                     i.op == kOpCopyObject)
                def[w[i.at + 2]] = k;
        }
        ok = true;
    }
    const Inst* get(uint32_t id) const {
        const auto it = def.find(id);
        return it == def.end() ? nullptr : &insts[it->second];
    }
    /// The value of an integer constant (one word), -1 when the id is not one
    int64_t int_const(uint32_t id) const {
        const Inst* c = get(id);
        return c && c->op == kOpConstant && c->n == 4 ? static_cast<int64_t>(w[c->at + 3]) : -1;
    }
};

inline std::vector<std::pair<std::string, uint32_t>> names_of(const Module& m) {
    std::vector<std::pair<std::string, uint32_t>> out;
    for (const Inst& i : m.insts)
        if (i.op == kOpName) out.emplace_back(name_at(m.w, i), m.w[i.at + 1]);
    return out;
}

}  // namespace detail

/// The patched module, or false (nothing found, or not a module this reads): `out` is then left empty
/// zero_ambient: the baked ambient inputs' loads made zero too. Off by default (2026-11-17): the game weighs the traced reflection by the ambient's luminance (a specular occlusion: 0.0843 x attr13.x + 0.1655 x attr13.y + 0.0323 x attr13.z against the
/// probe's brightest, in the three water programs read), so the zeroed ambient took the pond's whole reflection with it; the diffuse ambient is scaled by the draw's diffuse scale (c5 word 106), which is zeroed, and goes with it
inline bool patch(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, Report* report = nullptr, bool zero_ambient = false) {
    using namespace detail;
    Report local;
    Report& r = report ? *report : local;
    out.clear();
    const Module m(in);
    if (!m.ok) return r.why = "the module does not parse", false;
    // the variables by name (the translator names them: c5, c6, ssbo0, in_attr13 ...; each view of a block is a variable of its own)
    std::unordered_map<uint32_t, int> kind;   // (variable id -> 1 c5, 2 c6, 3 ssbo0, 4 an ambient input)
    for (const auto& [name, id] : names_of(m)) {
        const Inst* v = m.get(id);
        if (!v || v->op != kOpVariable) continue;
        if (name == "c5") kind[id] = 1;
        else if (name == "c6") kind[id] = 2;
        else if (name == "ssbo0") kind[id] = 3;
        else if (name == "in_attr13" || name == "in_attr14" || name == "in_attr15") kind[id] = 4;
    }
    if (kind.empty()) return r.why = "no c5, c6, ssbo0 or ambient input by name", false;
    // the loads to make zero: instruction -> which term
    std::unordered_map<size_t, int> make_zero;   // (instruction index -> 1 diffuse, 2 lights, 3 sun, 4 ambient)
    for (size_t k = 0; k < m.insts.size(); k++) {
        const Inst& l = m.insts[k];
        if (l.op != kOpLoad || l.n < 4) continue;
        const Inst* p = m.get(m.w[l.at + 3]);
        if (!p) continue;
        if (p->op == kOpVariable) {   // (a whole input)
            const auto it = kind.find(m.w[p->at + 2]);
            if (it != kind.end() && it->second == 4 && zero_ambient) make_zero[k] = 4;
            continue;
        }
        if (p->op != kOpAccessChain || p->n < 5) continue;
        const auto base = kind.find(m.w[p->at + 3]);
        if (base == kind.end()) continue;
        if (base->second == 4) {   // (a component of an ambient input)
            if (zero_ambient) make_zero[k] = 4;
            continue;
        }
        if (p->n != 6) continue;   // (the member 0 and one index)
        const uint32_t index_id = m.w[p->at + 5];
        const int64_t c = m.int_const(index_id);
        if (base->second == 1 && c == 106) make_zero[k] = 1;
        else if (base->second == 2 && (c == 20 || c == 21 || c == 22)) make_zero[k] = 3;
        else if (base->second == 3 && c < 0) {
            // ((x + (y + 8)) - z) >> 2 : the cluster's light count
            const Inst* shr = m.get(index_id);
            if (!shr || shr->op != kOpShiftRightLogical || m.int_const(m.w[shr->at + 4]) != 2) continue;
            const Inst* sub = m.get(m.w[shr->at + 3]);
            if (!sub || sub->op != kOpISub) continue;
            // (an IAdd whose one operand is an IAdd with the constant 8, in either order)
            bool found = false;
            const Inst* add1 = m.get(m.w[sub->at + 3]);
            if (add1 && add1->op == kOpIAdd)
                for (uint32_t o = 3; o <= 4 && !found; o++) {
                    const Inst* add2 = m.get(m.w[add1->at + o]);
                    if (add2 && add2->op == kOpIAdd && (m.int_const(m.w[add2->at + 3]) == 8 || m.int_const(m.w[add2->at + 4]) == 8)) found = true;
                }
            if (found) make_zero[k] = 2;
        }
    }
    if (make_zero.empty()) return r.why = "none of the water's light terms found", false;
    // the zero constants, by loaded type (found, or made and inserted before the first function)
    uint32_t next_id = m.bound;
    std::vector<uint32_t> added;                          // (the new global instructions' words)
    std::unordered_map<uint32_t, uint32_t> zero_of;       // (type id -> a constant of zero)
    const auto zero_for = [&](uint32_t type, auto&& self) -> uint32_t {
        if (const auto it = zero_of.find(type); it != zero_of.end()) return it->second;
        const Inst* t = m.get(type);
        if (!t) return 0;
        uint32_t id = 0;
        if (t->op == kOpTypeFloat || t->op == kOpTypeInt) {
            if (t->op == kOpTypeFloat && m.w[t->at + 2] != 32) return 0;
            if (t->op == kOpTypeInt && m.w[t->at + 2] != 32) return 0;
            for (const Inst& i : m.insts)
                if (i.op == kOpConstant && i.n == 4 && m.w[i.at + 1] == type && m.w[i.at + 3] == 0u) {
                    id = m.w[i.at + 2];
                    break;
                }
            if (!id) {
                id = next_id++;
                added.insert(added.end(), {(4u << 16) | kOpConstant, type, id, 0u});
            }
        } else if (t->op == kOpTypeVector) {
            const uint32_t comp = self(m.w[t->at + 2], self), count = m.w[t->at + 3];
            if (!comp) return 0;
            id = next_id++;
            added.push_back(((3u + count) << 16) | kOpConstantComposite), added.push_back(type), added.push_back(id);
            for (uint32_t k = 0; k < count; k++) added.push_back(comp);
        } else {
            return 0;
        }
        return zero_of[type] = id;
    };
    for (const auto& [k, term] : make_zero) {
        const uint32_t type = m.w[m.insts[k].at + 1];
        if (!zero_for(type, zero_for)) return r.why = "a light term of a type this does not make zero", false;
        (void)term;
    }
    // the output: the same instructions but for the loads, the new constants before the first function, the bound raised
    size_t first_function = m.insts.size();
    for (size_t k = 0; k < m.insts.size(); k++)
        if (m.insts[k].op == kOpFunction) {
            first_function = k;
            break;
        }
    if (first_function == m.insts.size()) return r.why = "no function", false;
    out.assign(in.begin(), in.begin() + kHeader);
    out[3] = next_id;
    for (size_t k = 0; k < m.insts.size(); k++) {
        const Inst& i = m.insts[k];
        if (k == first_function) out.insert(out.end(), added.begin(), added.end());
        const auto it = make_zero.find(k);
        if (it == make_zero.end()) {
            out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(i.at), in.begin() + static_cast<std::ptrdiff_t>(i.at + i.n));
            continue;
        }
        const uint32_t type = in[i.at + 1], result = in[i.at + 2];
        out.insert(out.end(), {(4u << 16) | kOpCopyObject, type, result, zero_of[type]});
        (it->second == 1 ? r.diffuse : it->second == 2 ? r.lights : it->second == 3 ? r.sun : r.ambient)++;
    }
    return true;
}

}  // namespace mkwvk::rt_water_spirv
