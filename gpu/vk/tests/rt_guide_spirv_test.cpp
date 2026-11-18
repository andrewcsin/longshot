// rt_guide_spirv.h alone, on modules made here (nothing of the game's): a lit fragment module with the lighting loop's shape (three accumulators adding (albedo_c * light_c) * (1/pi)),
// the two lookups of the environment cube at the level of the light block's word 388 (the diffuse one alone, the specular one times a roughness), and the environment BRDF's fma(.., 0.04, ..)
// must come out with the three stores at the right place, the normal turned back (x, y, -z) and made unit length, the albedo's three ids, the roughness and F0, the interface, the decorations,
// the early tests and the capability; the module checked for every operand defined where it is used (rt_guide_check.h: there is no spirv-val on this PC); and every near miss refused or
// cut down with its reason: no lookup, no loop (normal and roughness only), an albedo not defined where the store is, a depth write, an older SPIR-V.
//   clang++ -std=c++20 -Wall -Wextra -Werror -I.. rt_guide_spirv_test.cpp -o rt_guide_spirv_test && rt_guide_spirv_test
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_guide_check.h"
#include "rt_guide_spirv.h"

namespace {
namespace gs = rt_guide_spirv;
namespace pol = mkwvk::rt_guide;

enum Op : uint32_t {
    OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21,
    OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43,
    OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpDecorate = 71, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpImageSampleExplicitLod = 88,
    OpImageWrite = 99, OpBitcast = 124, OpFNegate = 127, OpIAdd = 128, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpULessThan = 176, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247,
    OpLabel = 248, OpBranch = 249, OpBranchConditional = 250, OpReturn = 253,
};
constexpr uint32_t kBuiltIn = 11, kFragCoord = 15;
constexpr float kInvPi = 0.318309886f;

struct Cfg {
    bool loop = true;
    bool diffuse = true, specular = true;
    bool specular_first = false;     // (the specular lookup before the diffuse one)
    bool int_albedo = false;         // (the albedo's ids are 32-bit words, cast to float at their use in the loop: the translator's way)
    bool fixed_f0 = true;            // (the environment BRDF's fma(x, 0.04, y))
    bool material_f0 = false;        // (fma(metal, c - 0.04, 0.04) three times)
    bool albedo_in_branch = false;   // (the albedo is made inside an if that the lookups are not in)
    bool depth_replacing = false;
    bool early_already = false;
    uint32_t version = 0x00010600;
    bool two_sites = false;          // (two specular lookups with a diffuse one before each, in different blocks)
};

struct Module {
    std::vector<uint32_t> names, decor, decl, body;
    uint32_t next = 1;
    uint32_t t_void, t_bool, t_f32, t_u32, t_v3, t_v4, t_fn, glsl, main;
    uint32_t p_cb_f32, p_sb_f32 = 0, cb6 = 0, ssbo = 0, frag_coord = 0, p_in_v4 = 0;
    std::unordered_map<uint32_t, uint32_t> floats, uints;

    uint32_t id() { return next++; }
    static void put(std::vector<uint32_t>& w, uint32_t code, std::initializer_list<uint32_t> operands) {
        w.push_back(static_cast<uint32_t>(operands.size() + 1) << 16 | code);
        w.insert(w.end(), operands);
    }
    static void put_text(std::vector<uint32_t>& w, uint32_t code, const std::string& s, std::initializer_list<uint32_t> before) {
        std::vector<uint32_t> o(before);
        for (size_t i = 0; i <= s.size(); i += 4) {
            uint32_t word = 0;
            for (size_t k = 0; k < 4 && i + k < s.size(); k++) word |= static_cast<uint32_t>(static_cast<unsigned char>(s[i + k])) << (8 * k);
            o.push_back(word);
        }
        w.push_back(static_cast<uint32_t>(o.size() + 1) << 16 | code);
        w.insert(w.end(), o.begin(), o.end());
    }
    void d(uint32_t code, std::initializer_list<uint32_t> operands) { put(decl, code, operands); }
    void b(uint32_t code, std::initializer_list<uint32_t> operands) { put(body, code, operands); }
    uint32_t emit(uint32_t code, uint32_t type, std::initializer_list<uint32_t> operands, uint32_t result = 0) {
        const uint32_t r = result ? result : id();
        std::vector<uint32_t> o{type, r};
        o.insert(o.end(), operands);
        body.push_back(static_cast<uint32_t>(o.size() + 1) << 16 | code);
        body.insert(body.end(), o.begin(), o.end());
        return r;
    }
    uint32_t ptr(uint32_t sc, uint32_t to) {
        const uint32_t p = id();
        d(OpTypePointer, {p, sc, to});
        return p;
    }
    Module() {
        t_void = id(), t_bool = id(), t_f32 = id(), t_u32 = id(), t_v3 = id(), t_v4 = id(), t_fn = id(), glsl = id(), main = id();
        d(OpTypeVoid, {t_void}), d(OpTypeBool, {t_bool}), d(OpTypeFloat, {t_f32, 32}), d(OpTypeInt, {t_u32, 32, 0});
        d(OpTypeVector, {t_v3, t_f32, 3}), d(OpTypeVector, {t_v4, t_f32, 4}), d(OpTypeFunction, {t_fn, t_void});
        p_cb_f32 = ptr(2, t_f32), p_in_v4 = ptr(1, t_v4);
    }
    uint32_t u(uint32_t v) {
        const auto k = uints.find(v);
        if (k != uints.end()) return k->second;
        const uint32_t i = id();
        d(OpConstant, {t_u32, i, v});
        return uints[v] = i;
    }
    uint32_t f(float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, 4);
        const auto k = floats.find(bits);
        if (k != floats.end()) return k->second;
        const uint32_t i = id();
        d(OpConstant, {t_f32, i, bits});
        return floats[bits] = i;
    }
    void name(uint32_t target, const std::string& s) { put_text(names, OpName, s, {target}); }
    uint32_t variable(uint32_t type, uint32_t sc, const std::string& nm) {
        const uint32_t var = id();
        d(OpVariable, {type, var, sc});
        name(var, nm);
        return var;
    }
    uint32_t block(uint32_t sc, bool runtime, const std::string& nm) {
        const uint32_t arr = id(), st = id();
        if (runtime) d(29, {arr, t_f32});
        else d(OpTypeArray, {arr, t_f32, u(4096)});
        d(OpTypeStruct, {st, arr});
        return variable(ptr(sc, st), sc, nm);
    }
    uint32_t cword(uint32_t word) { return emit(OpLoad, t_f32, {emit(OpAccessChain, p_cb_f32, {cb6, u(0), u(word)})}); }
    uint32_t mul(uint32_t a, uint32_t c) { return emit(OpFMul, t_f32, {a, c}); }
    uint32_t fma(uint32_t a, uint32_t c, uint32_t e) { return emit(OpExtInst, t_f32, {glsl, 50, a, c, e}); }
};

struct Made {
    std::vector<uint32_t> words;
    uint32_t albedo[3], rough, coord, coord2, f0[3];
};

Made make(const Cfg& c) {
    Module m;
    Made out{};
    m.cb6 = m.block(2, false, "c6");
    m.ssbo = m.block(12, true, "ssbo1");
    m.p_sb_f32 = m.ptr(12, m.t_f32);
    m.frag_coord = m.variable(m.p_in_v4, 1, "v34");
    Module::put(m.decor, OpDecorate, {m.frag_coord, kBuiltIn, kFragCoord});
    // the cube: an image type of Dim Cube, sampled, and a variable of it
    const uint32_t t_cube = m.id(), t_scube = m.id(), p_scube = m.id();
    m.d(OpTypeImage, {t_cube, m.t_f32, 3, 0, 0, 0, 1, 0});
    m.d(OpTypeSampledImage, {t_scube, t_cube});
    m.d(OpTypePointer, {p_scube, 0, t_scube});
    const uint32_t cube = m.variable(p_scube, 0, "fs_tex2_b8");
    const uint32_t entry = m.id(), header = m.id(), body = m.id(), cont = m.id(), exit = m.id(), arm = m.id(), join = m.id();
    m.b(OpFunction, {m.t_void, m.main, 0, m.t_fn});
    m.b(OpLabel, {entry});
    // the albedo's three ids: loaded from a constant block (or made in an if, or words cast to floats at their use)
    uint32_t base[3];
    for (uint32_t k = 0; k < 3; k++) base[k] = m.mul(m.cword(40 + k), m.f(0.5f));
    if (c.albedo_in_branch) {
        const uint32_t cond = m.emit(OpULessThan, m.t_bool, {m.u(1), m.u(2)});
        m.b(OpSelectionMerge, {join, 0});
        m.b(OpBranchConditional, {cond, arm, join});
        m.b(OpLabel, {arm});
        for (uint32_t k = 0; k < 3; k++) out.albedo[k] = m.mul(base[k], m.f(2.0f));
        m.b(OpBranch, {join});
        m.b(OpLabel, {join});
        // (the albedo ids are defined in `arm`, which does not dominate the exit: a phi would be the right shape; the test wants the arm's own ids used after it)
    } else {
        for (uint32_t k = 0; k < 3; k++) out.albedo[k] = m.mul(base[k], m.f(2.0f));
    }
    uint32_t carried[3];
    for (uint32_t k = 0; k < 3; k++) carried[k] = c.int_albedo ? m.emit(OpBitcast, m.t_u32, {out.albedo[k]}) : out.albedo[k];
    out.rough = m.mul(m.cword(70), m.f(0.5f));
    const uint32_t metal = m.cword(71);
    for (uint32_t k = 0; k < 3; k++) {
        const uint32_t x = m.emit(OpFAdd, m.t_f32, {m.cword(40 + k), m.f(-0.0399999991f)});
        out.f0[k] = c.material_f0 ? m.fma(metal, x, m.f(0.0399999991f)) : 0;
    }
    const uint32_t counter = m.id(), next_counter = m.id();
    uint32_t acc[3], carry[3], back[3];
    for (int k = 0; k < 3; k++) acc[k] = m.id(), carry[k] = m.id(), back[k] = m.id();
    if (c.loop) {
        m.b(OpBranch, {header});
        m.b(OpLabel, {header});
        m.b(OpPhi, {m.t_u32, counter, m.u(0), entry, next_counter, cont});
        for (int k = 0; k < 3; k++) {
            m.b(OpPhi, {m.t_f32, acc[k], m.f(0.0f), entry, back[k], cont});
            m.b(OpPhi, {c.int_albedo ? m.t_u32 : m.t_f32, carry[k], carried[k], c.albedo_in_branch ? join : entry, carry[k], cont});
        }
        m.b(OpLoopMerge, {exit, cont, 0});
        m.b(OpBranch, {body});
        m.b(OpLabel, {body});
        for (uint32_t k = 0; k < 3; k++) {
            const uint32_t light = m.emit(OpLoad, m.t_f32, {m.emit(OpAccessChain, m.p_sb_f32, {m.ssbo, m.u(0), m.u(k)})});
            const uint32_t factor = c.int_albedo ? m.emit(OpBitcast, m.t_f32, {carry[k]}) : carry[k];
            m.emit(OpExtInst, m.t_f32, {m.glsl, 50, m.mul(factor, light), m.f(kInvPi), acc[k]}, back[k]);
        }
        m.b(OpBranch, {cont});
        m.b(OpLabel, {cont});
        m.emit(OpIAdd, m.t_u32, {counter, m.u(1)}, next_counter);
        const uint32_t again = m.emit(OpULessThan, m.t_bool, {next_counter, m.u(3)});
        m.b(OpBranchConditional, {again, header, exit});
        m.b(OpLabel, {exit});
    }
    // after the loop: the lookups
    const uint32_t level = m.cword(388);
    const auto lookup = [&](bool specular, uint32_t base_word) {
        const uint32_t nx = m.cword(base_word), ny = m.cword(base_word + 1), nz = m.cword(base_word + 2);
        const uint32_t coord = m.emit(OpCompositeConstruct, m.t_v3, {nx, ny, nz});
        const uint32_t si = m.emit(OpLoad, t_scube, {cube});
        const uint32_t lod = specular ? m.mul(out.rough, level) : level;
        m.emit(OpImageSampleExplicitLod, m.t_v4, {si, coord, 2, lod});
        return coord;
    };
    if (c.fixed_f0) m.fma(m.cword(80), m.f(0.0399999991f), m.cword(81));   // (the environment BRDF: fma(x, 0.04, y))
    const bool both = c.diffuse && c.specular;
    if (c.specular_first && both) {
        if (c.specular) lookup(true, 90);
        if (c.diffuse) out.coord = lookup(false, 100);
    } else {
        if (c.diffuse) out.coord = lookup(false, 100);
        if (c.specular) lookup(true, 90);
    }
    if (c.two_sites) {   // (a second specular lookup after another diffuse one: two stores)
        out.coord2 = lookup(false, 110);
        lookup(true, 120);
    }
    m.b(OpReturn, {});
    m.b(OpFunctionEnd, {});

    std::vector<uint32_t> w{0x07230203, c.version, 0, m.next, 0};
    Module::put(w, OpCapability, {1});
    Module::put_text(w, OpExtInstImport, "GLSL.std.450", {m.glsl});
    Module::put(w, OpMemoryModel, {0, 1});
    Module::put_text(w, OpEntryPoint, "main", {4u, m.main});
    Module::put(w, OpExecutionMode, {m.main, 7});   // (OriginUpperLeft)
    if (c.depth_replacing) Module::put(w, OpExecutionMode, {m.main, 12});
    if (c.early_already) Module::put(w, OpExecutionMode, {m.main, 9});
    w.insert(w.end(), m.names.begin(), m.names.end());
    w.insert(w.end(), m.decor.begin(), m.decor.end());
    w.insert(w.end(), m.decl.begin(), m.decl.end());
    w.insert(w.end(), m.body.begin(), m.body.end());
    out.words = w;
    return out;
}

int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) failures++, std::printf("FAIL: %s\n", what);
}

/// The instructions of a module as (offset, code, count)
struct Inst {
    size_t at;
    uint32_t code, count;
};
std::vector<Inst> insts(const std::vector<uint32_t>& w) {
    std::vector<Inst> out;
    for (size_t at = 5; at < w.size(); at += w[at] >> 16) out.push_back({at, w[at] & 0xffff, w[at] >> 16});
    return out;
}
size_t count_op(const std::vector<uint32_t>& w, uint32_t code) {
    size_t n = 0;
    for (const Inst& i : insts(w)) n += i.code == code;
    return n;
}

bool run(const Cfg& c, Made& made, std::vector<uint32_t>& out, gs::Result& r, uint32_t set = 2) {
    made = make(c);
    return gs::patch(made.words, out, set, r);
}

void test_whole() {
    Cfg c;
    Made made;
    std::vector<uint32_t> out;
    gs::Result r;
    check(run(c, made, out, r), "a lit module: patched");
    check(gs::reason_text(r.why) && r.why == gs::Reason::kFound, "a lit module: no reason");
    check(r.flags == (pol::kFlagShading | pol::kFlagAlbedo | pol::kFlagF0Fixed | pol::kFlagOrderGuess), "a lit module: normal and roughness, the albedo (channel order a guess: no sun colour words), F0 the constant");
    check(r.sites == 1, "a lit module: one store place");
    check(rt_guide_check::check(out).empty(), ("a lit module: every operand defined where used: " + rt_guide_check::check(out)).c_str());
    check(count_op(out, OpImageWrite) == 3, "three image stores");
    check(count_op(out, OpVariable) == count_op(made.words, OpVariable) + 3, "three variables added");
    // the decorations: set 2, bindings 0, 1, 2
    int bindings[3] = {-1, -1, -1};
    bool set_ok = true;
    for (const Inst& i : insts(out))
        if (i.code == OpDecorate && i.count == 4 && out[i.at + 2] == 33 && out[i.at + 3] < 3) bindings[out[i.at + 3]] = static_cast<int>(out[i.at + 1]);
    for (const Inst& i : insts(out))
        if (i.code == OpDecorate && i.count == 4 && out[i.at + 2] == 34) {
            for (int b : bindings) set_ok = set_ok && b >= 0;
            set_ok = set_ok && out[i.at + 3] == 2;
        }
    check(bindings[0] > 0 && bindings[1] > 0 && bindings[2] > 0 && bindings[0] != bindings[1] && bindings[1] != bindings[2], "bindings 0, 1 and 2 are three variables");
    check(set_ok, "descriptor set 2");
    // the entry point's interface has the three, the early tests are on, the capability is there
    for (const Inst& i : insts(out))
        if (i.code == OpEntryPoint) {
            std::vector<uint32_t> in;
            for (uint32_t k = 0; k < i.count; k++) in.push_back(out[i.at + k]);
            for (int b : bindings) {
                bool have = false;
                for (uint32_t v : in) have = have || v == static_cast<uint32_t>(b);
                check(have, "the entry point's interface names each image variable");
            }
        }
    bool early = false, query = false;
    for (const Inst& i : insts(out)) {
        if (i.code == OpExecutionMode && out[i.at + 2] == 9) early = true;
        if (i.code == OpCapability && out[i.at + 1] == 50) query = true;
    }
    check(early, "early fragment tests");
    check(query, "the image query capability");
    // the stores: the normal vec4's last component is the roughness; the albedo vec4 has the three ids and 1; the F0 vec4's alpha is the flags byte over 255
    const auto words_of = [&](uint32_t code) {
        std::vector<Inst> v;
        for (const Inst& i : insts(out))
            if (i.code == code) v.push_back(i);
        return v;
    };
    bool albedo_found = false, normal_found = false, f0_found = false;
    for (const Inst& i : words_of(OpCompositeConstruct)) {
        if (i.count == 7 && out[i.at + 3] == made.albedo[0] && out[i.at + 4] == made.albedo[1] && out[i.at + 5] == made.albedo[2]) albedo_found = true;
        if (i.count == 5 && out[i.at + 4] == made.rough) normal_found = true;   // (vec4(normal, roughness): the normal is the vec3 normalised)
    }
    check(albedo_found, "the albedo's three ids are the stored vec4's first three");
    check(normal_found, "the roughness is the normal vec4's last component");
    // the normal: a vec3 made of the lookup's x, y and -z, then normalised
    bool negated = false, normalised = false;
    for (const Inst& i : words_of(OpFNegate)) negated = negated || i.count == 4;
    for (const Inst& i : words_of(OpExtInst))
        if (i.count == 6 && out[i.at + 4] == 69) normalised = true;
    check(negated && normalised, "the normal is (x, y, -z) normalised (GLSL.std.450 Normalize)");
    // F0: a vec4 of the constant 0.04 three times and the flags
    for (const Inst& i : words_of(OpCompositeConstruct))
        if (i.count == 7 && out[i.at + 3] == out[i.at + 4] && out[i.at + 4] == out[i.at + 5]) f0_found = true;
    check(f0_found, "F0 is the constant three times");
    check(out.size() > made.words.size() && out[3] > made.words[3], "the module grew and its bound with it");
}

void test_order_and_variants() {
    {   // the specular lookup first
        Cfg c;
        c.specular_first = true;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "the specular lookup first: patched");
        check(r.sites == 1 && (r.flags & pol::kFlagAlbedo), "the specular lookup first: one store place, the albedo's");
        check(rt_guide_check::check(out).empty(), ("the specular lookup first: every operand defined where used: " + rt_guide_check::check(out)).c_str());
    }
    {   // the albedo's ids as words cast at their use: stored through a cast of ours
        Cfg c;
        c.int_albedo = true;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "the albedo as words: patched");
        // (the finder takes the casts off: the factor it finds is the float product before the cast, whose id the store takes as it is. A factor that is a word itself, a phi of a diamond, is
        // stored through a cast of ours: the census over a program cache has those)
        check(rt_guide_check::check(out).empty(), ("the albedo as words: every operand defined where used: " + rt_guide_check::check(out)).c_str());
        check(r.flags & pol::kFlagAlbedo, "the albedo as words: the albedo is found through the casts");
    }
    {   // a material's F0: lerp(0.04, c, metal) three times
        Cfg c;
        c.fixed_f0 = false, c.material_f0 = true;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "a material's F0: patched");
        check((r.flags & pol::kFlagF0Read) && !(r.flags & pol::kFlagF0Fixed), "a material's F0: read out, not the constant");
        check(rt_guide_check::check(out).empty(), ("a material's F0: every operand defined where used: " + rt_guide_check::check(out)).c_str());
        bool stored = false;
        for (const Inst& i : insts(out))
            if (i.code == OpCompositeConstruct && i.count == 7 && out[i.at + 3] == made.f0[0] && out[i.at + 4] == made.f0[1] && out[i.at + 5] == made.f0[2]) stored = true;
        check(stored, "a material's F0: its three ids are stored");
    }
    {   // no F0 of either kind
        Cfg c;
        c.fixed_f0 = false;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "F0 not found: patched");
        check(!(r.flags & (pol::kFlagF0Read | pol::kFlagF0Fixed)), "F0 not found: neither flag (0.04 written, approximate)");
    }
    {   // two store places
        Cfg c;
        c.two_sites = true;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "two lookups of each: patched");
        check(r.sites == 2 && count_op(out, OpImageWrite) == 6, "two lookups of each: two store places, six stores");
        check(rt_guide_check::check(out).empty(), ("two store places: every operand defined where used: " + rt_guide_check::check(out)).c_str());
    }
    {   // early tests already there: not added twice
        Cfg c;
        c.early_already = true;
        Made made;
        std::vector<uint32_t> out;
        gs::Result r;
        check(run(c, made, out, r), "early tests already set: patched");
        size_t n = 0;
        for (const Inst& i : insts(out)) n += i.code == OpExecutionMode && out[i.at + 2] == 9;
        check(n == 1, "early tests already set: not added twice");
    }
}

void test_refusals() {
    Made made;
    std::vector<uint32_t> out;
    gs::Result r;
    {
        Cfg c;
        c.specular = false;
        check(!run(c, made, out, r) && r.why == gs::Reason::kNoSpecular, "no specular lookup: refused, with its reason");
    }
    {
        Cfg c;
        c.diffuse = false;
        check(!run(c, made, out, r) && r.why == gs::Reason::kNoNormal, "no diffuse lookup: refused, with its reason");
    }
    {
        Cfg c;
        c.depth_replacing = true;
        check(!run(c, made, out, r) && r.why == gs::Reason::kDepthReplacing, "a module that writes the fragment's depth: refused");
    }
    {
        Cfg c;
        c.version = 0x00010300;
        check(!run(c, made, out, r) && r.why == gs::Reason::kOldSpirv, "SPIR-V 1.3: refused (the interface rule of 1.4)");
    }
    {   // no loop: normal and roughness only
        Cfg c;
        c.loop = false;
        check(run(c, made, out, r), "no lighting loop: patched");
        check((r.flags & pol::kFlagShading) && !(r.flags & pol::kFlagAlbedo) && r.why == gs::Reason::kNoLoop, "no lighting loop: normal and roughness only, the reason is the albedo's");
        check(rt_guide_check::check(out).empty(), ("no lighting loop: every operand defined where used: " + rt_guide_check::check(out)).c_str());
    }
    {   // the albedo made in a branch that does not dominate the lookups: no albedo, the rest stands
        Cfg c;
        c.albedo_in_branch = true;
        const bool ok = run(c, made, out, r);
        check(ok, "the albedo made in a branch: patched");
        check(!(r.flags & pol::kFlagAlbedo) && (r.flags & pol::kFlagShading), "the albedo made in a branch: not stored, the normal and roughness are");
        check(rt_guide_check::check(out).empty(), ("the albedo made in a branch: every operand defined where used: " + rt_guide_check::check(out)).c_str());
    }
    {   // not SPIR-V, and a broken one
        const std::vector<uint32_t> junk{1, 2, 3, 4, 5, 6, 7};
        check(!gs::patch(junk, out, 1, r) && r.why == gs::Reason::kNotSpirv, "not SPIR-V: refused");
    }
}

void test_policy() {
    check(pol::kBindings == 4, "four images (the emission guide is the fourth)");
    check(pol::kFlagKnown == 31 && (pol::kFlagShading | pol::kFlagAlbedo | pol::kFlagF0Fixed | pol::kFlagOrderGuess | pol::kFlagF0Read) == 31, "five flag bits, a byte holds them");
    for (uint32_t f = 0; f < 32; f++) check(pol::flags_of_alpha(pol::flags_to_alpha(f)) == f, "a flags byte survives RGBA8 UNORM");
    check(pol::kind_of(0) == pol::Kind::kNone && pol::kind_of(pol::kFlagShading) == pol::Kind::kShadingOnly && pol::kind_of(3) == pol::Kind::kFull, "kinds");
    check(pol::usable(3) && !pol::usable(1) && !pol::usable(2) && !pol::usable(0), "usable: normal, roughness and albedo");
    check(pol::set_index(false, 0, 0) == 1 && pol::set_index(true, 0, 0) == 2 && pol::set_index(true, 2, 3) == 4 && pol::set_index(false, 1, 2) == 3, "the set follows the other parts' sets");
    check(pol::sets_fit(4, 5) && !pol::sets_fit(4, 4), "sets fit under the device's limit");
}

}  // namespace

int main() {
    test_whole();
    test_order_and_variants();
    test_refusals();
    test_policy();
    if (failures) return std::printf("%d failures\n", failures), 1;
    std::puts("ok");
    return 0;
}
