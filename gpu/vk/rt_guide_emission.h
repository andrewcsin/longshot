// SPDX-License-Identifier: GPL-3.0-or-later
// THE EMISSION GUIDE's patch (ours, not #727's; vk_rt_guides.cpp, rt_guide_spirv.h, docs/ray-tracing.md "The emission guide"). A lit program's colour is its emission plus what the lights give; the guide stores the
// first, as the program's own shader computes it for the pixel (its real textures and state words: the burn state of a web, the glow of a lantern's glass), into a fourth image of the guide set.
//
// How. rt_emit_spirv.h's Dark pass says which ids are 0 when every light's source is 0 (the lighting loops' accumulators, the light block's words, the lamp lists, the probe, the environment lookups).
// The cone of the colour the program writes to attachment 0 is copied to the albedo store's site with those ids replaced by 0 (OpConstantNull of their type): an id that does not depend on one of them
// and is defined at the site is used as it is, every other instruction of the cone is copied with its operands mapped. What the copy may not contain, and the patch is then refused with the reason:
//   a phi (a loop's or a branch's value: the copy would need the control flow), a call or an atomic, a load of memory the program writes (a function variable defined after the site), a built-in input
//   (the fragment's position, front face: the screen's, not the surface's: fog, a depth term). The program's own varyings are the draw's vertex data: the emission is "solid" in rt_emit_spirv.h's sense;
//   a varying that is a view or a normal (a rim light) cannot be told from the fragment stage alone and is stored as the shader gives it.
// The value is written with alpha 1 into an R11G11B10 image (unsigned: negative values are 0, above 65504 held). A program whose copy is 0 whatever the state (no emission) is left without the store.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_emit_spirv.h"

namespace rt_guide_emission {

namespace rr = rt_roles_spirv;
namespace rrd = rt_roles_spirv::detail;
namespace rd = rt_refl_spirv::detail;

enum class Why : uint8_t {
    kFound = 0,
    kNotLit,        // (no lighting loop that reads a light: not a lit program)
    kNoOutput,      // (no store of attachment 0 the copy can read)
    kPhi,           // (the colour depends on a phi that is not an accumulator of the lights)
    kCall,          // (a function call or an atomic in the cone)
    kState,         // (a load of memory the program writes, defined after the site)
    kScreen,        // (a built-in input: the fragment's place or face)
    kTooBig,        // (more than kMaxClones instructions)
    kNothing,       // (the colour is 0 with the lights off whatever the state: no emission)
    kGround,        // (a harmonics' ground program (rt_guide_sh.h): not read)
    kWordsOnly,     // (the colour is the draw's words alone, no texture: the neutral default block of a window's frame (a record of 1.3 grey over white frames), not an emission)
    kNotAvailable,  // (an operand is not defined where the copy goes)
    kType,          // (a type the copy does not take)
    kCount
};
inline const char* why_text(Why w) {
    static const char* const text[] = {"found", "no lighting loop that reads a light", "no single store of attachment 0", "the colour depends on a phi (a loop or a branch)", "a call or an atomic in the colour's cone",
                                       "a load of memory the program writes", "a built-in input (the fragment's place or face: fog, a depth term)", "the colour's cone is too large to copy", "no emission: the colour is 0 with the lights off",
                                       "a harmonics' ground program", "a colour of the draw's words alone, no texture: the neutral default block, not an emission", "an operand is not defined where the copy goes", "a type the copy does not take"};
    return static_cast<size_t>(w) < sizeof text / sizeof *text ? text[static_cast<size_t>(w)] : "?";
}
constexpr uint32_t kMaxClones = 600;
inline std::vector<uint32_t> g_trail;   // (the ids from the colour down to the refusal, of the last failed copy: the census tool prints it)

/// What the module says once: the dark ids and where attachment 0's channels are written
struct Plan {
    rt_emit_spirv::detail::Dark dark;
    Why why = Why::kFound;
    // attachment 0: a whole-vector store (value id), or one store per channel (the values), in the function's order
    uint32_t whole = 0, comp[4] = {0, 0, 0, 0};
    uint32_t lit_loops = 0;
    Plan(const rrd::Mod& m, const rrd::Cfg& c) : dark(m, c) {}
};

/// The module's dark ids and attachment 0's stores. The setup is emit_find_impl's (the same loops, the same light block); the emission scale's product c6[225] * c5[106] is exempt (the real value is the point here)
inline void plan(const rrd::Mod& m, const rrd::Cfg& c, Plan& p) {
    using namespace rt_emit_spirv::detail;
    const std::string cap = find_light_block(m, c);
    if (!cap.empty()) p.dark.light_block = cap;
    p.dark.exempt = true;
    uint32_t accumulators = 0;
    for (uint32_t b = 0; b < c.b.size(); b++) {
        if (c.b[b].merge_op != rd::OpLoopMerge) continue;
        Finder f(m, c);
        f.lh = b, f.lm = c.block_of_label(c.b[b].merge);
        if (f.lm == rr::kNone) continue;
        const auto acc = f.accumulators();
        accumulators += static_cast<uint32_t>(acc.size());
        bool reads = false;
        for (uint32_t i = c.b[b].first; i < c.b[f.lm].first && !reads; i++) reads = f.in_loop(c.block_of[i]) && m.op(i) == rd::OpLoad && p.dark.light_pointer(m.a(i)[3]);
        if (!reads) continue;
        p.lit_loops++;
        for (uint32_t k = b; k <= f.lm; k++) p.dark.loop_labels.insert(c.b[k].label);
        for (uint32_t i = c.b[b].first; i < c.b[b].first + 4096 && i < c.end && c.block_of[i] == b; i++) {
            if (m.op(i) != rd::OpPhi || m.len(i) != 7) continue;
            const uint32_t* a = m.a(i);
            for (uint32_t k = 3; k + 1 < 7; k += 2) {
                if (f.in_loop(c.block_of_label(a[k + 1]))) p.dark.back_of[a[k]] = a[2];
                else p.dark.header_init[a[2]] = a[k];
            }
        }
    }
    if (!(accumulators > 0 && !cap.empty() && p.lit_loops > 0)) return void(p.why = Why::kNotLit);
    p.dark.run();
    // (attachment 0: its stores)
    uint32_t counts[4] = {0, 0, 0, 0}, whole_n = 0;
    for (uint32_t i = c.first; i < c.end; i++) {
        if (m.op(i) != rd::OpStore) continue;
        const uint32_t* a = m.a(i);
        const uint32_t* ch = m.is(a[1], rd::OpAccessChain);
        const uint32_t var = ch ? ch[3] : a[1];
        const uint32_t* vd = m.is(var, rd::OpVariable);
        if (!vd || vd[3] != rrd::kOutput || m.loc_of(var) != 0) continue;
        if (!ch) {
            whole_n++, p.whole = a[2];
            continue;
        }
        uint32_t comp = 0;
        const auto k = m.len(static_cast<uint32_t>(m.def_of(a[1]))) == 5 ? m.value.find(ch[4]) : m.value.end();
        if (k == m.value.end() || (comp = k->second) > 3) return void(p.why = Why::kNoOutput);
        counts[comp]++, p.comp[comp] = a[2];
    }
    const bool per = counts[0] == 1 && counts[1] == 1 && counts[2] == 1;
    if (!((whole_n == 1 && !counts[0] && !counts[1] && !counts[2]) || (!whole_n && per))) p.why = Why::kNoOutput;
}

/// The copy of the colour's cone at `site` (the instruction after which it is placed): appended to w, with fresh ids from bound. Returns the id of a vec3 of the colour's red, green and blue (f32x3), or 0 and the reason
struct Cloner {
    const rrd::Mod& m;
    const rrd::Cfg& c;
    Plan& plan;
    uint32_t site;
    std::vector<uint32_t>& w;
    uint32_t& bound;
    uint32_t f32, f32x3;
    std::function<uint32_t(uint32_t type)> null_of;   // (an OpConstantNull of a type, made once: the patch's declarations)
    std::unordered_map<uint32_t, uint32_t> memo;
    Why why = Why::kFound;
    uint32_t clones = 0, depth = 0, fail_id = 0, cur = 0;
    std::vector<uint32_t> trail;   // (fail_id: the id the refusal was at)
    bool any_texture = false;   // (a texture sample in the copy: the emission has a pattern; none: a colour of the draw's words alone)
    bool any_leaf = false;   // (a texture sample or a constant-block word in the copy: the colour is not a literal)

    Cloner(const rrd::Mod& mod, const rrd::Cfg& cfg, Plan& p, uint32_t at, std::vector<uint32_t>& out, uint32_t& b, uint32_t f, uint32_t f3) : m(mod), c(cfg), plan(p), site(at), w(out), bound(b), f32(f), f32x3(f3) {}

    bool avail(uint32_t id) const {
        const int32_t d = m.def_of(id);
        if (d < 0) return false;
        const uint32_t di = static_cast<uint32_t>(d);
        if (di < c.first) return true;
        const uint32_t bd = c.block_of[di], bs = c.block_of[site];
        if (bd == rr::kNone) return true;
        if (bd == bs) return di <= site;
        return c.dominates(bd, bs);
    }
    bool fail(Why x) {
        if (why == Why::kFound) why = x, fail_id = cur, g_trail = trail;
        return false;
    }
    /// The storage class of the variable a pointer id reaches (the chain's base), 0xffffffff when unknown
    uint32_t storage_of(uint32_t ptr) const {
        for (int guard = 0; guard < 8; guard++) {
            const int32_t d = m.def_of(ptr);
            if (d < 0) return 0xffffffffu;
            const uint32_t code = m.op(static_cast<uint32_t>(d));
            const uint32_t* a = m.a(static_cast<uint32_t>(d));
            if (code == rd::OpVariable) return a[3];
            if (code == rd::OpAccessChain || code == rd::OpInBoundsAccessChain) ptr = a[3];
            else return 0xffffffffu;
        }
        return 0xffffffffu;
    }
    uint32_t variable_of(uint32_t ptr) const {
        for (int guard = 0; guard < 8; guard++) {
            const int32_t d = m.def_of(ptr);
            if (d < 0) return 0;
            const uint32_t code = m.op(static_cast<uint32_t>(d));
            const uint32_t* a = m.a(static_cast<uint32_t>(d));
            if (code == rd::OpVariable) return a[2];
            if (code == rd::OpAccessChain || code == rd::OpInBoundsAccessChain) ptr = a[3];
            else return 0;
        }
        return 0;
    }

    /// A phi of a structured if (two incoming values, one from each side of the header's conditional branch, merged where the selection ends) is the select of its condition between the two values: both arms are copied and
    /// the select takes the right one. Any other phi (a loop's, three arms') is refused
    uint32_t phi_select(uint32_t id, uint32_t di) {
        const uint32_t* a = m.a(di);
        const uint32_t n = m.len(di);
        if (n != 7) return fail(Why::kPhi), 0;
        // (a loop's header phi of a value the loop does not change: the back edge brings the phi itself, the value is the one from before the loop; the translator makes one for every register)
        if (a[3] == id || a[5] == id) {
            const uint32_t x = go(a[3] == id ? a[5] : a[3]);
            return x ? memo[id] = x : 0;
        }
        const uint32_t blk = c.block_of[di];
        const auto h = c.header_of.find(c.b[blk].label);
        if (h == c.header_of.end()) return fail(Why::kPhi), 0;
        const auto& head = c.b[h->second];
        if (head.term == 0 || m.op(head.term) != rd::OpBranchConditional) return fail(Why::kPhi), 0;
        const uint32_t* br = m.a(head.term);
        const uint32_t merge_label = c.b[blk].label;
        const auto side_of = [&](uint32_t pred_label) -> int {   // (1 the true arm, 0 the false arm, -1 neither)
            const auto pb = c.by_label.find(pred_label);
            if (pb == c.by_label.end()) return -1;
            int found = -1;
            for (int arm = 0; arm < 2; arm++) {
                const uint32_t target = br[2 + arm];
                const bool direct = target == merge_label;
                const bool hit = direct ? pb->second == h->second : c.dominates(c.by_label.at(target), pb->second);
                if (hit) found = found < 0 ? 1 - arm : -2;
            }
            return found;
        };
        const int s0 = side_of(a[4]), s1 = side_of(a[6]);
        if (s0 < 0 || s1 < 0 || s0 == s1) return fail(Why::kPhi), 0;
        const uint32_t vt = go(s0 == 1 ? a[3] : a[5]);
        const uint32_t vf = vt ? go(s0 == 1 ? a[5] : a[3]) : 0;
        if (!vt || !vf) return 0;
        if (vt == vf) return memo[id] = vt;   // (the same value from both arms: no select, and no copy of the condition: a loop's "skip when the list is empty" is made of the lights' cluster)
        const uint32_t cond = go(br[1]);
        if (!cond) return 0;
        if (++clones > kMaxClones) return fail(Why::kTooBig), 0;
        const uint32_t fresh = bound++;
        const uint32_t words[7] = {6u << 16 | 169u, a[1], fresh, cond, vt, vf};
        w.insert(w.end(), words, words + 6);
        return memo[id] = fresh;
    }

    /// the copy of id (id itself when it needs none); 0 with `why` set on failure
    uint32_t go(uint32_t id) {
        if (why != Why::kFound) return 0;
        if (const auto k = memo.find(id); k != memo.end()) return k->second;
        const int32_t d = m.def_of(id);
        if (d < 0) return id;
        const uint32_t di = static_cast<uint32_t>(d);
        if (di < c.first) return memo[id] = id;   // (a constant, a type, a global variable)
        if (id < plan.dark.z.size() && plan.dark.z[id] && plan.dark.z[id] == plan.dark.full(plan.dark.type_of(id))) {   // (0 in the dark, every lane)
            const uint32_t t = plan.dark.type_of(id);
            const uint32_t z = t ? null_of(t) : 0;
            if (!z) return fail(Why::kType), 0;
            return memo[id] = z;
        }
        if (++depth > 1500) return fail(Why::kTooBig), 0;
        struct Down {
            uint32_t& d;
            ~Down() { d--; }
        } down{depth};
        cur = id;
        trail.push_back(id);
        struct Pop {
            std::vector<uint32_t>& t;
            ~Pop() { t.pop_back(); }
        } pop{trail};
        const uint32_t code = m.op(di);
        const uint32_t* a = m.a(di);
        const uint32_t n = m.len(di);
        const rd::Shape sh = rd::shape_of(code);
        if (!sh.known() || sh.result != 2) return fail(Why::kType), 0;
        if (code == rd::OpPhi) return phi_select(id, di);
        if (code == rd::OpFunctionCall || (code >= 227 && code <= 242) || code == 318 || code == 319) return fail(Why::kCall), 0;
        if (code == rd::OpLoad) {
            const uint32_t sc = storage_of(a[3]);
            const uint32_t var = variable_of(a[3]);
            if (sc == rrd::kInput && var && m.builtin.count(var) && m.builtin.at(var) != 15u /*FragCoord: the pixel's own place, the same in the copy; a screen-space buffer read at it is the program's own*/) return fail(Why::kScreen), 0;
            const bool pure = sc == 0u /*UniformConstant*/ || sc == rrd::kInput || sc == 2u /*Uniform*/ || sc == 12u /*StorageBuffer*/ || sc == 9u /*PushConstant*/ || sc == rrd::kUniform || sc == rrd::kStorage;
            if (!pure) {
                if (avail(id)) return memo[id] = id;   // (the value as it stands at the site)
                return fail(Why::kState), 0;
            }
            any_leaf = true;
        }
        if (code == rd::OpImageSampleImplicitLod || code == rd::OpImageSampleExplicitLod || code == rd::OpImageFetch) any_leaf = true, any_texture = true;
        std::vector<uint32_t> words(a, a + n);
        bool changed = false;
        bool ok = true;
        rd::ids_of(a, [&](uint32_t i) {
            if (i < 3 || i >= n || !ok) return;
            const uint32_t x = go(a[i]);
            if (!x) {
                ok = false;
                return;
            }
            if (x != a[i]) changed = true, words[i] = x;
        });
        if (!ok || why != Why::kFound) return 0;
        if (!changed && avail(id)) return memo[id] = id;
        if (++clones > kMaxClones) return fail(Why::kTooBig), 0;
        const uint32_t fresh = bound++;
        words[2] = fresh;
        w.insert(w.end(), words.begin(), words.end());
        return memo[id] = fresh;
    }

    /// the colour's red, green and blue as a vec3 of floats (appended to w)
    uint32_t colour() {
        uint32_t ch[3] = {0, 0, 0};
        const auto as_float = [&](uint32_t id) -> uint32_t {
            if (plan.dark.type_of(id) == f32) return id;
            const uint32_t cast = bound++;
            const uint32_t words[4] = {4u << 16 | 124u, f32, cast, id};
            w.insert(w.end(), words, words + 4);
            return cast;
        };
        if (plan.whole) {
            const uint32_t v = go(plan.whole);
            if (!v) return 0;
            const uint32_t vt = plan.dark.type_of(plan.whole);
            const auto k = m.type.find(vt);
            if (k == m.type.end() || k->second.op != rd::OpTypeVector || k->second.y < 3) return fail(Why::kType), 0;
            const uint32_t et = k->second.x;
            for (uint32_t i = 0; i < 3; i++) {
                const uint32_t e = bound++;
                const uint32_t words[5] = {5u << 16 | rd::OpCompositeExtract, et, e, v, i};
                w.insert(w.end(), words, words + 5);
                if (et == f32) ch[i] = e;
                else {
                    const uint32_t cast = bound++;
                    const uint32_t cw[4] = {4u << 16 | 124u, f32, cast, e};
                    w.insert(w.end(), cw, cw + 4);
                    ch[i] = cast;
                }
            }
        } else {
            for (uint32_t i = 0; i < 3; i++) {
                const uint32_t x = go(plan.comp[i]);
                if (!x) return 0;
                ch[i] = as_float(x);
            }
        }
        const uint32_t v3 = bound++;
        const uint32_t cw[6] = {6u << 16 | rd::OpCompositeConstruct, f32x3, v3, ch[0], ch[1], ch[2]};
        w.insert(w.end(), cw, cw + 6);
        return v3;
    }
};

}   // namespace rt_guide_emission
