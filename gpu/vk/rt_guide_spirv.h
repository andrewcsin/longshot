// SPDX-License-Identifier: GPL-3.0-or-later
// The guide buffers' way out of the game's lighting (vk_rt_guides.cpp, rt_guide_policy.h, docs/ray-tracing.md, Guide buffers): a lit fragment module's SPIR-V with stores of what a
// deferred pass needs, written where the lit programs have each value. Nothing of Vulkan here, so that tests/test_rt_guides.py can run it on modules it makes, and a census can run
// it over a program cache (game data: it stays local). The family of rt_gi_spirv.h, rt_refl_spirv.h and rt_roles_spirv.h: recognise, and refuse rather than guess.
//
// WHERE EACH VALUE IS (read from the translated SPIR-V of the world's, the characters', the mesh-shader and the water's programs; work/rt/research/design-guide-buffers.md section 2,
// roles-analysis.md, lit-shader-lamps.md; docs/ray-tracing.md Global illumination, Reflections):
//   the diffuse albedo   the lighting loop's accumulators add, per channel, (A_c * s) * (L_c * m) * (w / pi), A_c loop-invariant: the one invariant factor that differs by channel in the
//                        three diffuse accumulators (rt_roles_spirv.h: Finder, best_triple, order_channels; found without lifting the factor into a recipe)
//   the shading normal   the diffuse environment lookup, textureLod(cube, (n.x, n.y, -n.z) / max|n|, L[388]): its direction operand, turned back (x, y, -z) and made unit length
//   the roughness        the specular environment lookup, textureLod(cube, (r.x, r.y, -r.z) / max|r|, roughness * L[388]): the other factor of its level
//   F0                   the environment BRDF's fma(scale, F0, bias): the constant 0.04 in the world, character and mesh programs (the reflection patch's test); a program whose F0 is
//                        a material's is written 0.04 and the flags say so
// THE STORES go right after the specular lookup (the diffuse lookup, the roughness and the albedo's three ids must be available there: defined in a block that dominates its block, or
// before it in the same one), three image stores at the pixel's own place (gl_FragCoord, held inside the image's size: a draw into a smaller target writes the one texel of a scratch
// image set binds), the module given early fragment tests so that only a fragment that passes the depth test writes (the lit draws test EQUAL after the depth pre-pass and write no
// depth: vk_draw.cpp). Three storage images in a set of their own, after the sets the other parts take (rt_guide_policy.h set_index), bindings 0, 1 and 2 (the normal, the albedo, the
// specular). A module of no specular lookup or no diffuse one is left alone; one with no albedo found is given the normal and roughness only (flags say which).
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "rt_guide_policy.h"
#include "rt_guide_emission.h"   // (the emission guide: the colour's cone copied with the lights off)
#include "rt_guide_sh.h"
#include "rt_roles_spirv.h"

namespace rt_guide_spirv {

constexpr uint32_t kVersion = 1;
namespace rr = rt_roles_spirv;
namespace rd = rt_refl_spirv::detail;
namespace pol = mkwvk::rt_guide;

enum class Reason : uint8_t {
    kFound = 0,
    kNotSpirv, kBroken, kNotFragment, kOldSpirv, kNoGlsl, kDepthReplacing, kNoFloat,
    kNoSpecular,      // (no specular environment lookup: not a lit program of the usual end)
    kNoNormal,        // (a specular lookup but no diffuse one)
    kNotAvailable,    // (the lookups, the roughness found, but not where a store may go: none of their sites has the values defined in a dominating block)
    kTypes,           // (a value of a type the stores do not take)
    kNoLoop, kNoAccumulators, kNoDiffuse,   // (the albedo's: no loop with accumulators, none of the diffuse shape)
    kAlbedoNotAvailable,                    // (the albedo's three ids are found, and not defined where the store is)
    kCount
};
inline const char* reason_text(Reason r) {
    static const char* const text[] = {"found", "not SPIR-V", "a broken module", "not a fragment module", "SPIR-V older than 1.4", "no GLSL.std.450", "writes the fragment's depth",
                                       "no 32-bit float", "no specular environment lookup", "no diffuse environment lookup", "no store place where the values are defined",
                                       "a value of another type", "no lighting loop", "a loop with no accumulators", "no diffuse accumulators with a channel-specific factor",
                                       "the albedo is not defined where the store is"};
    return static_cast<size_t>(r) < sizeof text / sizeof *text ? text[static_cast<size_t>(r)] : "?";
}

/// What a patch made, or why not
struct Result {
    uint32_t flags = 0;                 // (rt_guide_policy.h kFlag*: what the module writes)
    Reason why = Reason::kFound;        // (a refusal's reason; for a module patched with no albedo, the albedo's)
    uint32_t sites = 0;                 // (stores placed: one for each specular lookup that had everything defined)
    bool emission = false;              // (the emission guide: the module stores its own emission term, binding 3)
    rt_guide_emission::Why emission_why = rt_guide_emission::Why::kFound;   // (when it does not: why)
    bool emission_textured = false;     // (the stored emission has a texture sample in it; false: a colour of the draw's words alone)
    uint32_t emission_at = 0;           // (the id of the module the refusal was at)
};

namespace detail {
constexpr uint32_t kMagic = 0x07230203, kBuiltIn = 11, kFragCoord = 15, kDescriptorSet = 34, kBinding = 33, kUniformConstant = 0, kInput = 1, kLod = 2, kCube = 3,
                   kCapImageQuery = 50, kCapExtendedFormats = 49, kEarly = 9, kDepthReplacing = 12, kMip = 388, kFma = 50, kSMin = 39, kNormalize = 69;
enum : uint32_t {
    OpCapability = 17, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypePointer = 32, OpConstant = 43, OpConstantComposite = 44,
    OpFunction = 54, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpDecorate = 71, OpMemberDecorate = 72, OpVectorShuffle = 79, OpCompositeConstruct = 80,
    OpCompositeExtract = 81, OpSampledImage = 86, OpImageSampleExplicitLod = 88, OpImageWrite = 99, OpImageQuerySize = 104, OpConvertFToS = 110, OpCopyObject = 83, OpBitcast = 124, OpFNegate = 127, OpISub = 130,
    OpPhi = 245, OpFAdd = 129, OpFMul = 133, OpExtInst = 12, OpEntryPoint = 15, OpExecutionMode = 16, OpLabel = 248,
};
constexpr uint32_t kShL0 = 0x3e906ec1u;   // (0.282095: the harmonics' L0 factor, in the ground programs that light by them)
constexpr uint32_t kF0 = 0x3d23d70au, kNegF0 = 0xbd23d70au, kOne = 0x3f800000u;   // (0.04f, -0.04f, 1.0f)

struct Out {
    std::vector<uint32_t>& w;
    void op(uint32_t code, std::initializer_list<uint32_t> operands) {
        w.push_back(static_cast<uint32_t>(operands.size() + 1) << 16 | code);
        w.insert(w.end(), operands);
    }
};

/// The type of the value an id is (its defining instruction's result type), 0 when it is not told
inline uint32_t type_of(const rr::detail::Mod& m, uint32_t id) {
    const int32_t d = m.def_of(id);
    if (d < 0) return 0;
    const uint32_t* a = m.a(static_cast<uint32_t>(d));
    return rd::shape_of(m.op(static_cast<uint32_t>(d))).result == 2 ? a[1] : 0;
}
}   // namespace detail

/// in: a fragment module. out: the same with the stores added (true); else out is left alone and r.why says what was missing. `set`: the descriptor set the three images are in
/// (ours, not #727's: RX_VK_RT_GUIDE_SH=0 turns the harmonics' ground programs' guides off)
inline const bool g_emission_on = std::getenv("RX_VK_RT_GUIDE_EMISSION") && std::atoi(std::getenv("RX_VK_RT_GUIDE_EMISSION")) != 0;   // (ours: the emission guide's store: OFF unless RX_VK_RT_GUIDE_EMISSION=1; the patch is checked by spirv-val offline, its value is not tried in the game yet)
inline const bool g_sh_on = !std::getenv("RX_VK_RT_GUIDE_SH") || std::atoi(std::getenv("RX_VK_RT_GUIDE_SH")) != 0;
inline bool patch(const std::vector<uint32_t>& in, std::vector<uint32_t>& out, uint32_t set, Result& r) {
    using namespace detail;
    namespace rrd = rr::detail;
    r = Result{};
    const auto refuse = [&](Reason why) { return r.why = why, false; };
    if (in.size() < 6 || in[0] != kMagic) return refuse(Reason::kNotSpirv);
    if (in[1] < 0x10400) return refuse(Reason::kOldSpirv);
    bool sh_candidate = false;
    {   // (a module with no cube image is no lit program: told before the module is read, which most of the cache's are)
        bool cube = false;
        for (size_t at = 5; at < in.size() && !cube;) {
            const uint32_t n = in[at] >> 16, code = in[at] & 0xffff;
            if (!n || at + n > in.size()) return refuse(Reason::kBroken);
            cube = code == OpTypeImage && n >= 9 && in[at + 3] == kCube;
            sh_candidate |= code == OpConstant && n == 4 && in[at + 3] == kShL0;
            at += n;
        }
        if (!cube && !(sh_candidate && g_sh_on)) return refuse(Reason::kNoSpecular);   // (ours, not #727's: or the harmonics' constant 0.282095: the ground programs with no cube, rt_guide_sh.h)
    }
    rrd::Mod m;
    if (rrd::read_module(in.data(), in.size(), m) != rr::Reason::kFound) return refuse(Reason::kBroken);
    if (m.model != 4) return refuse(Reason::kNotFragment);
    if (!m.glsl) return refuse(Reason::kNoGlsl);
    rrd::Cfg c(m);
    if (!c.read()) return refuse(Reason::kBroken);
    const uint32_t count = static_cast<uint32_t>(m.at.size());

    // ---- the module's declarations, and where things go
    std::map<std::vector<uint32_t>, uint32_t> decl;    // (a type or constant before the first function: its words but its result -> its id)
    std::unordered_set<uint32_t> caps, cube_images, cube_sampled, cube_values;
    uint32_t f32 = 0, frag_coord = 0, entry_at = 0, first_function = 0;
    size_t last_capability_end = 0, last_decorate_end = 0;
    bool early = false, have_image_query = false;
    uint32_t entry_id = m.entry;
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t* a = m.a(i);
        const uint32_t code = m.op(i), n = m.len(i);
        const size_t end = m.at[i] + n;
        if (code == OpFunction && !first_function) first_function = i;
        if (!first_function) {
            if (code >= 19 && code <= 39 && n >= 2) {   // (a type: its result is word 1)
                std::vector<uint32_t> key{code};
                key.insert(key.end(), a + 2, a + n);
                decl.emplace(std::move(key), a[1]);
            } else if (code >= 41 && code <= 46 && n >= 3) {   // (a constant: the type is word 1, the result word 2)
                std::vector<uint32_t> key{code, a[1]};
                key.insert(key.end(), a + 3, a + n);
                decl.emplace(std::move(key), a[2]);
            }
        }
        switch (code) {
        case OpCapability:
            caps.insert(a[1]);
            last_capability_end = end;
            if (a[1] == kCapImageQuery) have_image_query = true;
            break;
        case OpEntryPoint: entry_at = i; break;
        case OpExecutionMode:
            if (n >= 3 && a[2] == kEarly) early = true;
            if (n >= 3 && a[2] == kDepthReplacing) return refuse(Reason::kDepthReplacing);
            break;
        case OpDecorate:
            if (n == 4 && a[2] == kBuiltIn && a[3] == kFragCoord) frag_coord = a[1];
            last_decorate_end = end;
            break;
        case OpMemberDecorate: last_decorate_end = end; break;
        case OpTypeFloat:
            if (n >= 3 && a[2] == 32 && !f32) f32 = a[1];
            break;
        case OpTypeImage:
            if (n >= 9 && a[3] == kCube) cube_images.insert(a[1]);
            break;
        case OpTypeSampledImage:
            if (cube_images.count(a[2])) cube_sampled.insert(a[1]);
            break;
        default: break;
        }
    }
    if (!f32) return refuse(Reason::kNoFloat);
    if (!first_function || !entry_at || !last_capability_end || !last_decorate_end) return refuse(Reason::kBroken);

    // ---- the lookups of the environment cube, in the entry function, and the 0.04 of the environment BRDF
    struct Look {
        uint32_t at, coord, rough;   // (the instruction, its direction, and for the specular one the roughness)
    };
    std::vector<Look> diffuse, specular;
    bool fixed_f0 = false;
    struct F0Term {
        uint32_t result, metal;   // (an fma(metal, x - 0.04, 0.04): the game's lerp(0.04, x, metal), the F0 of a program that takes it from its material)
    };
    std::vector<F0Term> f0_terms;
    const auto word_of = [&](uint32_t id) -> uint32_t {   // (a float loaded from a constant block's word: the word's number)
        const uint32_t* l = m.is(id, OpLoad);
        if (!l) return ~0u;
        const int32_t d = m.def_of(l[3]);
        if (d < 0 || m.op(static_cast<uint32_t>(d)) != OpAccessChain || m.len(static_cast<uint32_t>(d)) != 6) return ~0u;
        const auto k = m.value.find(m.a(static_cast<uint32_t>(d))[5]);
        return k == m.value.end() ? ~0u : k->second;
    };
    const auto strip = [&](uint32_t id) {   // (a bit-cast or copy taken off: the translator casts a word to a float at each use)
        for (int guard = 0; guard < 16; guard++) {
            const uint32_t* b = m.is(id, OpBitcast);
            if (!b) b = m.is(id, OpCopyObject);
            if (!b) break;
            id = b[3];
        }
        return id;
    };
    for (uint32_t i = c.first; i < c.end; i++) {
        const uint32_t* a = m.a(i);
        const uint32_t code = m.op(i), n = m.len(i);
        if (code == OpLoad && cube_sampled.count(a[1])) cube_values.insert(a[2]);
        else if (code == OpSampledImage && cube_sampled.count(a[1])) cube_values.insert(a[2]);
        else if (code == OpExtInst && n == 8 && a[3] == m.glsl && a[4] == kFma) {
            const auto k = m.value.find(a[6]);
            if (k != m.value.end() && k->second == kF0 && m.is(a[6], OpConstant)) fixed_f0 = true;
            const auto last = m.value.find(a[7]);
            if (last != m.value.end() && last->second == kF0 && m.is(a[7], OpConstant))
                for (const uint32_t swap : {0u, 1u}) {   // (fma(metal, x - 0.04, 0.04), the product's factors either way round)
                    const uint32_t* add = m.is(a[swap ? 5 : 6], OpFAdd);
                    if (!add) continue;
                    const auto x = m.value.find(add[3]), y = m.value.find(add[4]);
                    if ((x != m.value.end() && x->second == kNegF0 && m.is(add[3], OpConstant)) || (y != m.value.end() && y->second == kNegF0 && m.is(add[4], OpConstant))) {
                        f0_terms.push_back({a[2], strip(a[swap ? 6 : 5])});
                        break;
                    }
                }
        } else if (code == OpImageSampleExplicitLod && n == 7 && a[5] == kLod && cube_values.count(a[3])) {
            if (word_of(a[6]) == kMip) {
                diffuse.push_back({i, a[4], 0});
            } else if (const uint32_t* mul = m.is(a[6], OpFMul)) {
                if (word_of(mul[3]) == kMip) specular.push_back({i, a[4], mul[4]});
                else if (word_of(mul[4]) == kMip) specular.push_back({i, a[4], mul[3]});
            }
        }
    }
    rt_guide_sh::Found sh;
    bool sh_mode = false;
    if (specular.empty() && sh_candidate && g_sh_on && rt_guide_sh::find(m, c, sh)) sh_mode = true, fixed_f0 = true;
    if (!sh_mode) {
        if (specular.empty()) return refuse(Reason::kNoSpecular);
        if (diffuse.empty()) return refuse(Reason::kNoNormal);
    }

    // ---- the albedo: the three invariant factors of the diffuse accumulators (rt_roles_spirv.h's find_triple without the lifting)
    rrd::Triple best;
    Reason albedo_why = Reason::kNoLoop;
    if (!sh_mode) {
        uint32_t loops = 0, total = 0;
        for (uint32_t b = 0; b < c.b.size(); b++) {
            if (c.b[b].merge_op != rd::OpLoopMerge) continue;
            rrd::Finder f(m, c);
            f.lh = b, f.lm = c.block_of_label(c.b[b].merge);
            if (f.lm == rr::kNone) continue;
            loops++;
            const auto acc = f.accumulators();
            total += static_cast<uint32_t>(acc.size());
            const int before = best.score;
            rrd::best_triple(acc, best);
            if (best.score > before) rrd::order_channels(f, acc, best);
        }
        albedo_why = !loops ? Reason::kNoLoop : !total ? Reason::kNoAccumulators : !best.found ? Reason::kNoDiffuse : Reason::kFound;
    }

    // ---- where the stores may go: after a specular lookup with the diffuse one's direction, the roughness and the albedo defined for it
    const auto avail = [&](uint32_t id, uint32_t site) {
        const int32_t d = m.def_of(id);
        if (d < 0) return false;
        const uint32_t bd = c.block_of[static_cast<uint32_t>(d)], bs = c.block_of[site];
        if (bd == rr::kNone) return true;   // (a global: a constant)
        if (bd == bs) return static_cast<uint32_t>(d) < site;
        return c.dominates(bd, bs);
    };
    // (the translator keeps its values as 32-bit words and takes a float out of one with a bitcast: a factor found before the cast is an integer id, stored through a bitcast of ours)
    const auto scalar_ok = [&](uint32_t id) {
        const uint32_t t = type_of(m, id);
        if (t == f32) return true;
        const auto k = m.type.find(t);
        return k != m.type.end() && k->second.op == OpTypeInt && k->second.x == 32;
    };
    uint32_t f32x3 = 0;   // (the cube lookups' coordinate type: a vec3 of floats the module has)
    if (const auto v3 = decl.find({OpTypeVector, f32, 3}); v3 != decl.end()) f32x3 = v3->second;
    if (!f32x3) return refuse(Reason::kTypes);
    // (the material F0's three terms: the first three with one `metal` factor, in the order the program has them)
    uint32_t f0_ids[3] = {0, 0, 0};
    bool have_f0 = false;
    for (size_t i = 0; i < f0_terms.size() && !have_f0; i++) {
        size_t n = 0;
        uint32_t ids[3];
        for (size_t j = i; j < f0_terms.size() && n < 3; j++)
            if (f0_terms[j].metal == f0_terms[i].metal) ids[n++] = f0_terms[j].result;
        if (n == 3) std::memcpy(f0_ids, ids, sizeof ids), have_f0 = true;
    }
    struct Site {
        uint32_t at, coord, rough;
        bool albedo, f0;
        bool sh = false;                 // (the harmonics' ground program: the normal and the albedo from the ids below, the roughness 1)
        uint32_t alb[3]{}, nrm[3]{};
    };
    std::vector<Site> sites;
    bool types_ok = true, any_albedo_missing = false;
    std::unordered_set<uint32_t> placed;
    if (sh_mode) {
        uint32_t at = 0;
        for (const uint32_t id : {sh.albedo[0], sh.albedo[1], sh.albedo[2], sh.normal[0], sh.normal[1], sh.normal[2]}) at = std::max(at, static_cast<uint32_t>(m.def_of(id)));
        while (at + 1 < count && m.op(at + 1) == OpPhi) at++;   // (the stores go after the phis of the block, not between them)
        bool ok = c.block_of[at] != rr::kNone;
        for (const uint32_t id : {sh.albedo[0], sh.albedo[1], sh.albedo[2], sh.normal[0], sh.normal[1], sh.normal[2]}) ok = ok && scalar_ok(id) && (static_cast<uint32_t>(m.def_of(id)) == at || avail(id, at));   // (the stores go after the last of them: that one is defined at the site itself)
        if (ok) {
            Site st{at, 0, 0, true, false};
            st.sh = true;
            std::copy(sh.albedo, sh.albedo + 3, st.alb), std::copy(sh.normal, sh.normal + 3, st.nrm);
            sites.push_back(st);
            best.found = true, best.ordered = true;
        }
    } else for (const Look& s : specular) {
        if (!scalar_ok(s.rough)) { types_ok = false; continue; }
        // (the nearest diffuse lookup with its direction and the roughness defined at the later of the two: the stores go after that one. The game's programs have either first)
        const Look* pick = nullptr;
        uint32_t at = 0, gap = ~0u;
        for (const Look& d : diffuse) {
            const uint32_t x = std::max(s.at, d.at), distance = d.at > s.at ? d.at - s.at : s.at - d.at;
            if (distance < gap && type_of(m, d.coord) == f32x3 && avail(d.coord, x) && avail(s.rough, x)) pick = &d, at = x, gap = distance;
        }
        if (!pick || !placed.insert(at).second) continue;
        bool with_albedo = best.found;
        if (with_albedo)
            for (const uint32_t id : best.id)
                if (!scalar_ok(id) || !avail(id, at)) with_albedo = false;
        any_albedo_missing |= best.found && !with_albedo;
        bool with_f0 = have_f0 && !fixed_f0;
        if (with_f0)
            for (const uint32_t id : f0_ids)
                if (!scalar_ok(id) || !avail(id, at)) with_f0 = false;
        sites.push_back({at, pick->coord, s.rough, with_albedo, with_f0});
    }
    if (sites.empty()) return refuse(types_ok ? Reason::kNotAvailable : Reason::kTypes);
    bool all_albedo = true, all_f0 = true;
    for (const Site& s : sites) all_albedo &= s.albedo, all_f0 &= s.f0;
    // (one flags word for the module: the albedo only where every site has it, else none of them writes it: a pixel's flags must tell what its image holds)
    uint32_t flags = pol::kFlagShading | (fixed_f0 ? pol::kFlagF0Fixed : 0u) | (!fixed_f0 && all_f0 ? pol::kFlagF0Read : 0u);
    if (all_albedo) flags |= pol::kFlagAlbedo | (best.ordered ? 0u : pol::kFlagOrderGuess);
    else if (!fixed_f0 && all_f0) flags |= pol::kFlagOrderGuess;   // (the F0's channels are in the program's own order too)
    if (sh_mode) flags |= pol::kFlagGround;
    r.flags = flags, r.sites = static_cast<uint32_t>(sites.size());
    r.why = all_albedo ? Reason::kFound : any_albedo_missing ? Reason::kAlbedoNotAvailable : albedo_why;

    // ---- what the stores need that the module has not: each made once, in the order the declarations depend on each other
    uint32_t bound = in[3];
    std::vector<uint32_t> globals;
    Out g{globals};
    const auto type = [&](uint32_t code, std::initializer_list<uint32_t> ops) -> uint32_t {
        std::vector<uint32_t> key{code};
        key.insert(key.end(), ops.begin(), ops.end());
        const auto have = decl.find(key);
        if (have != decl.end()) return have->second;
        const uint32_t id = bound++;
        globals.push_back(static_cast<uint32_t>(ops.size() + 2) << 16 | code), globals.push_back(id), globals.insert(globals.end(), ops.begin(), ops.end());
        decl.emplace(std::move(key), id);
        return id;
    };
    const auto constant = [&](uint32_t code, uint32_t t, std::initializer_list<uint32_t> ops) -> uint32_t {
        std::vector<uint32_t> key{code, t};
        key.insert(key.end(), ops.begin(), ops.end());
        const auto have = decl.find(key);
        if (have != decl.end()) return have->second;
        const uint32_t id = bound++;
        globals.push_back(static_cast<uint32_t>(ops.size() + 3) << 16 | code), globals.push_back(t), globals.push_back(id), globals.insert(globals.end(), ops.begin(), ops.end());
        decl.emplace(std::move(key), id);
        return id;
    };
    const uint32_t f32x2 = type(OpTypeVector, {f32, 2}), f32x4 = type(OpTypeVector, {f32, 4}), s32 = type(OpTypeInt, {32, 1}), s32x2 = type(OpTypeVector, {s32, 2});
    const uint32_t one = constant(OpConstant, s32, {1}), one2 = constant(OpConstantComposite, s32x2, {one, one});
    const uint32_t c_f0 = constant(OpConstant, f32, {kF0}), c_one = constant(OpConstant, f32, {kOne}), c_zero = constant(OpConstant, f32, {0});
    float alpha = pol::flags_to_alpha(flags);
    uint32_t alpha_bits;
    std::memcpy(&alpha_bits, &alpha, 4);
    const uint32_t c_flags = constant(OpConstant, f32, {alpha_bits});
    const uint32_t image_nr = type(OpTypeImage, {f32, 1, 0, 0, 0, 2, 2}), image_rgba8 = type(OpTypeImage, {f32, 1, 0, 0, 0, 2, 4});   // (2D, not depth, not arrayed, one sample, storage; Rgba16f, Rgba8)
    const uint32_t ptr_nr = type(OpTypePointer, {kUniformConstant, image_nr}), ptr_rgba8 = type(OpTypePointer, {kUniformConstant, image_rgba8});
    const uint32_t var_nr = bound++, var_albedo = bound++, var_f0 = bound++;
    g.op(OpVariable, {ptr_nr, var_nr, kUniformConstant}), g.op(OpVariable, {ptr_rgba8, var_albedo, kUniformConstant}), g.op(OpVariable, {ptr_rgba8, var_f0, kUniformConstant});
    // ---- THE EMISSION GUIDE (ours, rt_guide_emission.h): the colour's cone copied with the lights off, at each site, ahead of the stores that follow; all the sites or none
    std::vector<std::vector<uint32_t>> emission_code(sites.size());
    std::vector<uint32_t> emission_value(sites.size(), 0u);
    uint32_t var_emission = 0, image_emission = 0;
    bool emission_all = false;
    if (g_emission_on && sh_mode) r.emission_why = rt_guide_emission::Why::kGround;
    if (g_emission_on && !sh_mode) {
        rt_guide_emission::Plan eplan(m, c);
        rt_guide_emission::plan(m, c, eplan);
        r.emission_why = eplan.why;
        if (eplan.why == rt_guide_emission::Why::kFound) {
            emission_all = true;
            for (size_t i = 0; i < sites.size() && emission_all; i++) {
                rt_guide_emission::Cloner cl(m, c, eplan, sites[i].at, emission_code[i], bound, f32, f32x3);
                cl.null_of = [&](uint32_t t) { return constant(46 /*OpConstantNull*/, t, {}); };
                emission_value[i] = cl.colour();
                if (!emission_value[i]) r.emission_at = cl.fail_id;
                if (!emission_value[i]) r.emission_why = cl.why == rt_guide_emission::Why::kFound ? rt_guide_emission::Why::kType : cl.why, emission_all = false;
                else if (cl.any_texture) r.emission_textured = true;
                if (emission_value[i] && !cl.any_texture) r.emission_why = rt_guide_emission::Why::kWordsOnly, emission_all = false;   // (a colour of the draw's words alone is the neutral default block of a window's frame, not an emission: left alone)
                if (emission_value[i] && !cl.any_leaf) r.emission_why = rt_guide_emission::Why::kNothing, emission_all = false;   // (a colour of literals and nothing the draw says: no emission to measure)
            }
        }
        if (emission_all) {
            image_emission = type(OpTypeImage, {f32, 1, 0, 0, 0, 2, 8});   // (2D, storage, R11fG11fB10f)
            const uint32_t ptr_em = type(OpTypePointer, {kUniformConstant, image_emission});
            var_emission = bound++;
            g.op(OpVariable, {ptr_em, var_emission, kUniformConstant});
            r.emission = true;
        }
    }
    bool new_frag_coord = false;
    if (!frag_coord) {
        const uint32_t ptr_in = type(OpTypePointer, {kInput, f32x4});
        g.op(OpVariable, {ptr_in, frag_coord = bound++, kInput});
        new_frag_coord = true;
    }

    // ---- the stores' code, one copy to a site (fresh ids each)
    std::unordered_map<uint32_t, std::vector<uint32_t>> after;   // (the instruction's index -> the code that follows it)
    for (const Site& s : sites) {
        std::vector<uint32_t>& w = after[s.at];
        Out o{w};
        const uint32_t fc = bound++, xyf = bound++, xy = bound++, img_nr = bound++, size = bound++, size_m1 = bound++, p = bound++;
        o.op(OpLoad, {f32x4, fc, frag_coord});
        o.op(OpVectorShuffle, {f32x2, xyf, fc, fc, 0, 1});
        o.op(OpConvertFToS, {s32x2, xy, xyf});
        o.op(OpLoad, {image_nr, img_nr, var_nr});
        o.op(OpImageQuerySize, {s32x2, size, img_nr});
        o.op(OpISub, {s32x2, size_m1, size, one2});
        o.op(OpExtInst, {s32x2, p, m.glsl, kSMin, xy, size_m1});   // (the pixel, held inside the image: a scratch image of one texel for a draw into any other target)
        const uint32_t dx = bound++, dy = bound++, dz = bound++, nz = bound++, v = bound++, n = bound++, nr = bound++;
        const auto as_float = [&](uint32_t id) {   // (the id as a float: itself, or its bits cast)
            if (type_of(m, id) == f32) return id;
            const uint32_t cast = bound++;
            o.op(OpBitcast, {f32, cast, id});
            return cast;
        };
        if (s.sh) {   // (the harmonics' program: the normal is the three results of its matrix, made a unit vector here; no flip: they are the space its harmonics are in)
            o.op(OpCompositeConstruct, {f32x3, v, as_float(s.nrm[0]), as_float(s.nrm[1]), as_float(s.nrm[2])});
        } else {
            o.op(OpCompositeExtract, {f32, dx, s.coord, 0});
            o.op(OpCompositeExtract, {f32, dy, s.coord, 1});
            o.op(OpCompositeExtract, {f32, dz, s.coord, 2});
            o.op(OpFNegate, {f32, nz, dz});
            o.op(OpCompositeConstruct, {f32x3, v, dx, dy, nz});
        }
        o.op(OpExtInst, {f32x3, n, m.glsl, kNormalize, v});
        o.op(OpCompositeConstruct, {f32x4, nr, n, s.sh ? c_one : as_float(s.rough)});
        o.op(OpImageWrite, {img_nr, p, nr});
        const uint32_t img_albedo = bound++, albedo = bound++;
        o.op(OpLoad, {image_rgba8, img_albedo, var_albedo});
        if (all_albedo) o.op(OpCompositeConstruct, {f32x4, albedo, as_float(s.sh ? s.alb[0] : best.id[0]), as_float(s.sh ? s.alb[1] : best.id[1]), as_float(s.sh ? s.alb[2] : best.id[2]), c_one});   // (a vec4 of a scalar each: three and the 1)
        else o.op(OpCompositeConstruct, {f32x4, albedo, c_zero, c_zero, c_zero, c_one});   // (no albedo: rgb written as 0, the flags tell it is none)
        o.op(OpImageWrite, {img_albedo, p, albedo});
        const uint32_t img_f0 = bound++, f0 = bound++;
        o.op(OpLoad, {image_rgba8, img_f0, var_f0});
        if (!fixed_f0 && all_f0) o.op(OpCompositeConstruct, {f32x4, f0, as_float(f0_ids[0]), as_float(f0_ids[1]), as_float(f0_ids[2]), c_flags});   // (a material's)
        else o.op(OpCompositeConstruct, {f32x4, f0, c_f0, c_f0, c_f0, c_flags});
        o.op(OpImageWrite, {img_f0, p, f0});
        if (emission_all) {   // (the emission guide: the copy's colour, written with alpha 1 where the lights' own stores are)
            w.insert(w.end(), emission_code[static_cast<size_t>(&s - sites.data())].begin(), emission_code[static_cast<size_t>(&s - sites.data())].end());
            const uint32_t img_em = bound++, val = bound++;
            o.op(OpLoad, {image_emission, img_em, var_emission});
            o.op(OpCompositeConstruct, {f32x4, val, emission_value[static_cast<size_t>(&s - sites.data())], c_one});
            o.op(OpImageWrite, {img_em, p, val});
        }
    }

    // ---- the module written out: the declarations before the first function, the interface and early tests at the entry point, the decorations, the code after the lookups
    out.clear();
    out.reserve(in.size() + globals.size() + sites.size() * 64 + 64 + (emission_all ? sites.size() * 700 : 0));
    out.insert(out.end(), in.begin(), in.begin() + 5);
    const uint32_t function_word = m.at[first_function];
    for (uint32_t i = 0; i < count; i++) {
        const uint32_t* a = m.a(i);
        const uint32_t code = m.op(i), n = m.len(i);
        const size_t end = m.at[i] + n;
        if (m.at[i] == function_word) out.insert(out.end(), globals.begin(), globals.end());
        if (i == entry_at) {   // (SPIR-V 1.4 on: every global the entry point uses is in its interface)
            const uint32_t more = (new_frag_coord ? 4 : 3) + (var_emission ? 1 : 0);
            out.push_back((n + more) << 16 | code);
            out.insert(out.end(), a + 1, a + n);
            out.push_back(var_nr), out.push_back(var_albedo), out.push_back(var_f0);
            if (var_emission) out.push_back(var_emission);
            if (new_frag_coord) out.push_back(frag_coord);
        } else {
            out.insert(out.end(), a, a + n);
        }
        if (i == entry_at && !early) {
            Out o{out};
            o.op(OpExecutionMode, {entry_id, kEarly});
        }
        if (end == last_capability_end && !have_image_query) {
            Out o{out};
            o.op(OpCapability, {kCapImageQuery});
        }
        if (end == last_capability_end && var_emission && !caps.count(kCapExtendedFormats)) {
            Out o{out};
            o.op(OpCapability, {kCapExtendedFormats});   // (R11fG11fB10f as a storage image: the emission guide)
        }
        if (end == last_decorate_end) {
            Out o{out};
            const uint32_t vars[3] = {var_nr, var_albedo, var_f0};
            for (uint32_t k = 0; k < 3; k++) o.op(OpDecorate, {vars[k], kDescriptorSet, set}), o.op(OpDecorate, {vars[k], kBinding, k});
            if (var_emission) o.op(OpDecorate, {var_emission, kDescriptorSet, set}), o.op(OpDecorate, {var_emission, kBinding, 3u});   // (the emission guide: the fourth image of the set)
            if (new_frag_coord) o.op(OpDecorate, {frag_coord, kBuiltIn, kFragCoord});
        }
        const auto placed = after.find(i);
        if (placed != after.end()) out.insert(out.end(), placed->second.begin(), placed->second.end());
    }
    out[3] = bound;
    return true;
}

}   // namespace rt_guide_spirv
