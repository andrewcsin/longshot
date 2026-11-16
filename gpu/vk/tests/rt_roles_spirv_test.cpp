// rt_roles_spirv.h alone, on modules made here (nothing of the game's): a lit fragment module with the lighting loop's shape (three
// accumulators, each adding (albedo_c * light_c) * (1/pi) per iteration) and a base colour of each shape the recogniser lifts must give
// back the tree it was made with (checked by evaluating it), a texture's coordinate the form its vertex stage was made with, the discard
// and the normal map found, and every near miss refused with its reason.
//   clang++ -std=c++20 -Wall -Wextra -Werror -I.. rt_roles_spirv_test.cpp -o rt_roles_spirv_test && rt_roles_spirv_test
#include <cmath>
#include <limits>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <string>
#include <unordered_map>
#include <vector>

#include "rt_roles_spirv.h"

namespace {
namespace rr = rt_roles_spirv;

enum Op : uint32_t {
    OpName = 5, OpExtInstImport = 11, OpExtInst = 12, OpMemoryModel = 14, OpEntryPoint = 15, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20,
    OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25, OpTypeSampledImage = 27, OpTypeArray = 28, OpTypeRuntimeArray = 29,
    OpTypeStruct = 30, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61,
    OpStore = 62, OpAccessChain = 65, OpDecorate = 71, OpCompositeConstruct = 80, OpCompositeExtract = 81, OpImageSampleImplicitLod = 87,
    OpConvertFToU = 109, OpIAdd = 128, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpFDiv = 136, OpFRem = 140, OpFUnordNotEqual = 183,
    OpFOrdLessThan = 184, OpULessThan = 176, OpSelect = 169, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248,
    OpBranch = 249, OpBranchConditional = 250, OpReturn = 253, OpKill = 252,
};
constexpr uint32_t kLocation = 30, kBuiltIn = 11, kFragCoord = 15;
constexpr float kInvPi = 0.318309886f;

/// A shader module being written: declarations (types, variables, constants) as they are asked for, then the body, one id counter
struct Mod {
    std::vector<uint32_t> decl, body, names, decor;
    uint32_t next = 1;
    const bool fragment;
    bool named = true;
    uint32_t t_void, t_bool, t_f32, t_u32, t_v4, t_v2, t_fn, glsl, main;
    uint32_t p_in_v4, p_in_f32, p_out_v4, p_out_f32, p_cb_f32, p_sb_f32 = 0, p_simg = 0, t_simg = 0, t_img = 0;
    std::unordered_map<uint32_t, uint32_t> floats, uints, in_vars, out_vars, textures;
    uint32_t cb5 = 0, cb6 = 0, ssbo = 0, frag_coord = 0;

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

    explicit Mod(bool frag) : fragment(frag) {
        t_void = id(), t_bool = id(), t_f32 = id(), t_u32 = id(), t_v4 = id(), t_v2 = id(), t_fn = id(), glsl = id(), main = id();
        d(OpTypeVoid, {t_void}), d(OpTypeBool, {t_bool}), d(OpTypeFloat, {t_f32, 32}), d(OpTypeInt, {t_u32, 32, 0});
        d(OpTypeVector, {t_v4, t_f32, 4}), d(OpTypeVector, {t_v2, t_f32, 2}), d(OpTypeFunction, {t_fn, t_void});
        p_in_v4 = ptr(1, t_v4), p_in_f32 = ptr(1, t_f32), p_out_v4 = ptr(3, t_v4), p_out_f32 = ptr(3, t_f32), p_cb_f32 = ptr(2, t_f32);
    }
    uint32_t ptr(uint32_t sc, uint32_t to) {
        const uint32_t p = id();
        d(OpTypePointer, {p, sc, to});
        return p;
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
        if (runtime) d(OpTypeRuntimeArray, {arr, t_f32});
        else d(OpTypeArray, {arr, t_f32, u(4096)});
        d(OpTypeStruct, {st, arr});
        return variable(ptr(sc, st), sc, nm);
    }
    uint32_t cbuf(int n) {
        uint32_t& v = n == 5 ? cb5 : cb6;
        if (!v) v = block(2, false, n == 5 ? "c5" : "c6");
        return v;
    }
    uint32_t storage() {
        if (!ssbo) ssbo = block(12, true, "ssbo1"), p_sb_f32 = ptr(12, t_f32);
        return ssbo;
    }
    uint32_t io(std::unordered_map<uint32_t, uint32_t>& cache, uint32_t loc, bool in) {
        const auto k = cache.find(loc);
        if (k != cache.end()) return k->second;
        const uint32_t var = variable(in ? p_in_v4 : p_out_v4, in ? 1 : 3, (in ? "in_attr" : "out_attr") + std::to_string(loc));
        put(decor, OpDecorate, {var, kLocation, loc});
        return cache[loc] = var;
    }
    uint32_t input(uint32_t loc) { return io(in_vars, loc, true); }
    uint32_t output(uint32_t loc) { return io(out_vars, loc, false); }
    uint32_t texture(uint32_t offset) {
        const auto k = textures.find(offset);
        if (k != textures.end()) return k->second;
        if (!t_img) {
            t_img = id(), t_simg = id();
            d(OpTypeImage, {t_img, t_f32, 1, 0, 0, 0, 1, 0});
            d(OpTypeSampledImage, {t_simg, t_img});
            p_simg = ptr(0, t_simg);
        }
        char nm[32];
        std::snprintf(nm, sizeof nm, "fs_tex2_%02x", offset);
        return textures[offset] = variable(p_simg, 0, nm);
    }
    // ---- values
    uint32_t cword(int block_no, uint32_t word) { return emit(OpLoad, t_f32, {emit(OpAccessChain, p_cb_f32, {cbuf(block_no), u(0), u(word)})}); }
    uint32_t attr(uint32_t loc, uint32_t comp) { return emit(OpLoad, t_f32, {emit(OpAccessChain, p_in_f32, {input(loc), u(comp)})}); }
    uint32_t frag_w() {
        if (!frag_coord) {
            frag_coord = variable(p_in_v4, 1, "v34");
            put(decor, OpDecorate, {frag_coord, kBuiltIn, kFragCoord});
        }
        return emit(OpLoad, t_f32, {emit(OpAccessChain, p_in_f32, {frag_coord, u(3)})});
    }
    uint32_t sample(uint32_t offset, uint32_t uu, uint32_t vv) {
        const uint32_t si = emit(OpLoad, t_simg ? t_simg : (texture(offset), t_simg), {texture(offset)});
        return emit(OpImageSampleImplicitLod, t_v4, {si, emit(OpCompositeConstruct, t_v2, {uu, vv})});
    }
    uint32_t chan(uint32_t vec, uint32_t c) { return emit(OpCompositeExtract, t_f32, {vec, c}); }
    uint32_t mul(uint32_t a, uint32_t c) { return emit(OpFMul, t_f32, {a, c}); }
    uint32_t add(uint32_t a, uint32_t c) { return emit(OpFAdd, t_f32, {a, c}); }
    uint32_t sub(uint32_t a, uint32_t c) { return emit(OpFSub, t_f32, {a, c}); }
    uint32_t fma(uint32_t a, uint32_t c, uint32_t e) { return emit(OpExtInst, t_f32, {glsl, 50, a, c, e}); }
    void store_out(uint32_t loc, uint32_t comp, uint32_t value) { b(OpStore, {emit(OpAccessChain, p_out_f32, {output(loc), u(comp)}), value}); }

    std::vector<uint32_t> finish() const {
        std::vector<uint32_t> w{0x07230203, 0x00010600, 0, next, 0};
        put(w, OpCapability, {1});
        put_text(w, OpExtInstImport, "GLSL.std.450", {glsl});
        put(w, 14, {0, 1});
        put_text(w, OpEntryPoint, "main", {fragment ? 4u : 0u, main});
        if (named) w.insert(w.end(), names.begin(), names.end());
        w.insert(w.end(), decor.begin(), decor.end());
        w.insert(w.end(), decl.begin(), decl.end());
        w.insert(w.end(), body.begin(), body.end());
        return w;
    }
};


// ---- the fragment module: the lighting loop's shape around a base colour made by `albedo(m, channel)`
using Albedo = std::function<uint32_t(Mod&, int)>;

struct Frag {
    bool loop = true;
    bool second_factor = false;          // (a second channel-specific invariant factor in each accumulator: no channel is told apart)
    bool sun_channels = false;           // (each light colour reads the sun's colour word of its channel, in the reverse order of the accumulators)
    bool named = true;
    std::function<void(Mod&)> before;    // (instructions at the start of the entry block: a discard, a normal map's decode)
    uint32_t ids[3] = {0, 0, 0};         // (the ids the base colour's channels have in the module)
};

std::vector<uint32_t> make_fragment(Frag& fr, const Albedo& albedo) {
    Mod m(true);
    m.named = fr.named;
    const uint32_t entry = m.id(), header = m.id(), body = m.id(), cont = m.id(), exit = m.id();
    m.b(OpFunction, {m.t_void, m.main, 0, m.t_fn});
    m.b(OpLabel, {entry});
    if (fr.before) fr.before(m);
    for (int c = 0; c < 3; c++) fr.ids[c] = albedo(m, c);
    uint32_t second[3] = {0, 0, 0};
    if (fr.second_factor)
        for (uint32_t c = 0; c < 3; c++) second[c] = m.cword(5, 70 + c);
    if (!fr.loop) {
        m.b(OpReturn, {});
        m.b(OpFunctionEnd, {});
        return m.finish();
    }
    m.cbuf(6), m.storage();
    m.b(OpBranch, {header});
    const uint32_t counter = m.id(), next_counter = m.id();
    uint32_t acc[3], carry[3], carry2[3], back[3];
    for (int c = 0; c < 3; c++) acc[c] = m.id(), carry[c] = m.id(), carry2[c] = m.id(), back[c] = m.id();
    m.b(OpLabel, {header});
    m.b(OpPhi, {m.t_u32, counter, m.u(0), entry, next_counter, cont});
    for (int c = 0; c < 3; c++) {
        m.b(OpPhi, {m.t_f32, acc[c], m.f(0.0f), entry, back[c], cont});
        m.b(OpPhi, {m.t_f32, carry[c], fr.ids[c], entry, carry[c], cont});
        if (fr.second_factor) m.b(OpPhi, {m.t_f32, carry2[c], second[c], entry, carry2[c], cont});
    }
    m.b(OpLoopMerge, {exit, cont, 0});
    m.b(OpBranch, {body});
    m.b(OpLabel, {body});
    for (uint32_t c = 0; c < 3; c++) {
        // the light's colour: a record's word (a storage read, so it varies), and the sun's colour word when asked for (reverse order)
        uint32_t light = m.emit(OpLoad, m.t_f32, {m.emit(OpAccessChain, m.p_sb_f32, {m.ssbo, m.u(0), m.u(c)})});
        if (fr.sun_channels) light = m.add(light, m.cword(6, 22 - c));
        uint32_t product = m.mul(carry[c], light);
        if (fr.second_factor) product = m.mul(product, carry2[c]);
        m.emit(OpExtInst, m.t_f32, {m.glsl, 50, product, m.f(kInvPi), acc[c]}, back[c]);
    }
    m.b(OpBranch, {cont});
    m.b(OpLabel, {cont});
    m.emit(OpIAdd, m.t_u32, {counter, m.u(1)}, next_counter);
    const uint32_t again = m.emit(OpULessThan, m.t_bool, {next_counter, m.u(3)});
    m.b(OpBranchConditional, {again, header, exit});
    m.b(OpLabel, {exit});
    m.b(OpReturn, {});
    m.b(OpFunctionEnd, {});
    return m.finish();
}

// ---- the vertex module: varying 6 from attribute 8, as `form` says
enum class Uv { kIdentity, kMatrix, kProduct };

std::vector<uint32_t> make_vertex(Uv form) {
    Mod m(false);
    const uint32_t entry = m.id();
    m.b(OpFunction, {m.t_void, m.main, 0, m.t_fn});
    m.b(OpLabel, {entry});
    const uint32_t x = m.attr(8, 0), y = m.attr(8, 1);
    for (uint32_t c = 0; c < 3; c++) m.store_out(12, c, m.attr(12, c));   // (attribute 12 on, as a vertex colour)
    m.store_out(9, 0, m.attr(9, 0));                                       // (and attribute 9's first component, a table's index)
    if (form == Uv::kIdentity) {
        m.store_out(6, 0, x), m.store_out(6, 1, y);
    } else if (form == Uv::kMatrix) {   // u' = x c5[0] + y c5[2] + c5[4], v' = x c5[1] + y c5[3] + c5[5]
        m.store_out(6, 0, m.add(m.fma(x, m.cword(5, 0), m.mul(y, m.cword(5, 2))), m.cword(5, 4)));
        m.store_out(6, 1, m.add(m.fma(x, m.cword(5, 1), m.mul(y, m.cword(5, 3))), m.cword(5, 5)));
    } else {                             // (not affine: x * y)
        m.store_out(6, 0, m.mul(x, y)), m.store_out(6, 1, y);
    }
    m.b(OpReturn, {});
    m.b(OpFunctionEnd, {});
    return m.finish();
}

// ---- evaluating a recipe's node on invented inputs
struct Env {
    std::function<float(uint32_t, uint32_t)> konst, vertex, varying;   // (block, word), (loc, comp)
    std::function<float(const rr::Sample&, uint32_t, const std::vector<float>&)> sample;
};

float eval(const rr::Roles& r, uint32_t i, const Env& e, int depth = 0) {
    if (i == rr::kNone || depth > 200) return 0.0f;
    const rr::Node& n = r.nodes[i];
    switch (n.kind) {
    case rr::Kind::kLit: return rr::detail::as_float(n.word);
    case rr::Kind::kConst: return e.konst(n.block, n.word);
    case rr::Kind::kVertex: return e.vertex(n.loc, n.comp);
    case rr::Kind::kVarying: return e.varying(n.loc, n.comp);
    case rr::Kind::kSample: {
        const rr::Sample& s = r.samples[n.word];
        std::vector<float> c;
        for (uint32_t k = 0; k < s.lanes; k++) c.push_back(eval(r, s.coord[k], e, depth + 1));
        return e.sample(s, n.comp, c);
    }
    case rr::Kind::kOp: return rr::detail::apply(n.op, n.bits, eval(r, n.a, e, depth + 1), n.b != rr::kNone ? eval(r, n.b, e, depth + 1) : 0.0f, n.c != rr::kNone ? eval(r, n.c, e, depth + 1) : 0.0f);
    default: return 0.0f;
    }
}

Env make_env() {
    Env e;
    e.konst = [](uint32_t b, uint32_t w) { return 0.25f + 0.01f * static_cast<float>(w) + 0.5f * static_cast<float>(b); };
    e.vertex = e.varying = [](uint32_t loc, uint32_t comp) { return 0.1f + 0.07f * static_cast<float>(loc) + 0.11f * static_cast<float>(comp); };
    e.sample = [](const rr::Sample& s, uint32_t comp, const std::vector<float>& c) {
        return 0.3f + 0.1f * static_cast<float>(comp) + 0.2f * c[0] + 0.05f * c[1] + 0.001f * static_cast<float>(s.offset);
    };
    return e;
}

// ---- the checks
int failures = 0;
void check(bool ok, const char* what) {
    if (!ok) failures++, std::printf("FAIL: %s\n", what);
}
bool near(float a, float b) { return std::fabs(a - b) <= 1e-5f * (1.0f + std::fabs(a) + std::fabs(b)); }

rr::Reason run(const std::vector<uint32_t>& frag, const std::vector<uint32_t>* vert, rr::Roles& r) {
    return rr::roles_find(frag.data(), frag.size(), vert ? vert->data() : nullptr, vert ? vert->size() : 0, r);
}

/// u, v of the coordinate the fragment stage reads from varying 6, with the perspective restore the translator writes
std::pair<uint32_t, uint32_t> coord6(Mod& m, bool restore) {
    if (!restore) return {m.attr(6, 0), m.attr(6, 1)};
    const uint32_t w = m.frag_w(), rcp = m.emit(OpFDiv, m.t_f32, {m.f(1.0f), w});
    return {m.mul(rcp, m.mul(m.attr(6, 0), w)), m.mul(rcp, m.mul(m.attr(6, 1), w))};
}

void test_texture_alone() {
    Frag fr;
    const auto frag = make_fragment(fr, [](Mod& m, int c) {
        const auto uv = coord6(m, false);
        return m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c));
    });
    const auto vert = make_vertex(Uv::kIdentity);
    rr::Roles r;
    check(run(frag, &vert, r) == rr::Reason::kFound, "texture alone: found");
    check(r.samples.size() == 1 && r.samples[0].cbuf == 2 && r.samples[0].offset == 0x20, "texture alone: one sample, descriptor c2+0x20");
    for (uint32_t c = 0; c < 3; c++)
        check(r.albedo[c] != rr::kNone && r.nodes[r.albedo[c]].kind == rr::Kind::kSample && r.nodes[r.albedo[c]].comp == c, "texture alone: channel c is the sample's channel c");
    check(r.uv.size() == 1 && r.uv[0].kind == rr::UvForm::kIdentity && r.uv[0].attr == 8 && r.uv[0].varying == 6, "texture alone: coordinate identity, attribute 8 through varying 6");
    check(r.albedo_cone.samples.size() == 1 && r.albedo_cone.coord_varyings.size() == 1 && r.albedo_cone.vertex_data.empty() && r.albedo_cone.derived.empty(),
          "texture alone: one texture, its coordinate varying, no other vertex data");
    check(r.discard == rr::kNone && r.kills == 0 && r.normal_sample == rr::kNone, "texture alone: no discard, no normal map");
    check(r.channels_known, "texture alone: no sun words, but each channel reads its own texture channel: the order is told by that");
}

void test_tint_and_matrix() {
    Frag fr;
    const auto frag = make_fragment(fr, [](Mod& m, int c) {
        const auto uv = coord6(m, true);
        return m.mul(m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c)), m.cword(5, 32 + static_cast<uint32_t>(c)));
    });
    const auto vert = make_vertex(Uv::kMatrix);
    rr::Roles r;
    check(run(frag, &vert, r) == rr::Reason::kFound, "tint and matrix: found");
    check(r.uv.size() == 1 && r.uv[0].kind == rr::UvForm::kAffine && r.uv[0].attr == 8, "tint and matrix: coordinate affine on attribute 8 (the perspective restore cancelled)");
    bool words = r.uv.size() == 1;
    for (int k = 0; k < 6 && words; k++) words = r.uv[0].present[k] && r.uv[0].m[k].has_a && r.uv[0].m[k].block_a == 5 && r.uv[0].m[k].word_a == static_cast<uint32_t>(k);
    check(words, "tint and matrix: the matrix is c5 words 0..5 (u' = m0 u + m2 v + m4)");
    const Env e = make_env();
    for (uint32_t c = 0; c < 3; c++) {
        const float u = e.varying(6, 0), v = e.varying(6, 1);
        const float want = e.sample(r.samples[0], c, {u, v}) * e.konst(5, 32 + c);
        check(near(eval(r, r.albedo[c], e), want), "tint and matrix: the tree evaluates to texture * tint");
    }
    check(r.albedo_cone.blocks == (1u << 5), "tint and matrix: only constant block 5 is read");
}

void test_vertex_colour_and_lerp() {
    Frag fr;
    const auto frag = make_fragment(fr, [](Mod& m, int c) {
        const auto uv = coord6(m, false);
        const uint32_t t = m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c));
        const uint32_t mask = m.chan(m.sample(0x28, uv.first, uv.second), 0);
        const uint32_t tinted = m.mul(t, m.attr(12, static_cast<uint32_t>(c)));
        const uint32_t other = m.cword(5, 40 + static_cast<uint32_t>(c));
        return m.fma(mask, m.sub(other, tinted), tinted);   // lerp(tinted, other, mask)
    });
    const auto vert = make_vertex(Uv::kIdentity);
    rr::Roles r;
    check(run(frag, &vert, r) == rr::Reason::kFound, "vertex colour and lerp: found");
    check(r.albedo_cone.samples.size() == 2 && r.albedo_cone.vertex_data.size() == 1 && r.albedo_cone.vertex_data[0] == 12,
          "vertex colour and lerp: two textures, attribute 12 read as a value");
    const Env e = make_env();
    for (uint32_t c = 0; c < 3; c++) {
        const float u = e.varying(6, 0), v = e.varying(6, 1);
        const rr::Sample& s20 = r.samples[r.samples[0].offset == 0x20 ? 0 : 1];
        const rr::Sample& s28 = r.samples[r.samples[0].offset == 0x20 ? 1 : 0];
        const float tex = e.sample(s20, c, {u, v}), mask = e.sample(s28, 0, {u, v});
        const float tinted = tex * e.varying(12, c), other = e.konst(5, 40 + c);
        check(near(eval(r, r.albedo[c], e), std::fma(mask, other - tinted, tinted)), "vertex colour and lerp: the tree evaluates to lerp(tex * colour, tint, mask)");
    }
}

void test_constants_and_gate() {
    Frag fr;
    auto frag = make_fragment(fr, [](Mod& m, int c) { return m.cword(5, 40 + static_cast<uint32_t>(c)); });
    rr::Roles r;
    check(run(frag, nullptr, r) == rr::Reason::kFound, "constants: found with no vertex stage (no coordinate needed)");
    check(r.samples.empty() && r.nodes[r.albedo[1]].kind == rr::Kind::kConst && r.nodes[r.albedo[1]].block == 5 && r.nodes[r.albedo[1]].word == 41, "constants: channel 1 is c5 word 41");
    check(!r.channels_known, "constants: nothing tells the channels' order, and none is claimed");
    Frag g;
    frag = make_fragment(g, [](Mod& m, int c) {   // wet ? tex * c5[94] : tex, the wetness a per-draw word
        const auto uv = coord6(m, false);
        const uint32_t t = m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c));
        const uint32_t cond = m.emit(OpFUnordNotEqual, m.t_bool, {m.f(0.0f), m.cword(5, 201)});
        return m.emit(OpSelect, m.t_f32, {cond, m.mul(t, m.cword(5, 94)), t});
    });
    const auto vert = make_vertex(Uv::kIdentity);
    check(run(frag, &vert, r) == rr::Reason::kFound, "gate: found");
    check(r.albedo_cone.selects == 3 && r.albedo_cone.gates == 3, "gate: a select by a constant word is a gate (a draw decides), one per channel");
}

void test_discard_and_normal() {
    Frag fr;
    fr.before = [](Mod& m) {
        const auto uv = coord6(m, false);
        const uint32_t s = m.sample(0x20, uv.first, uv.second), n = m.sample(0x28, uv.first, uv.second);
        const uint32_t cond = m.emit(OpFOrdLessThan, m.t_bool, {m.chan(s, 3), m.cword(5, 75)});
        const uint32_t killb = m.id(), merge = m.id();
        m.b(OpSelectionMerge, {merge, 0});
        m.b(OpBranchConditional, {cond, killb, merge});
        m.b(OpLabel, {killb});
        m.b(OpKill, {});
        m.b(OpLabel, {merge});
        const uint32_t x = m.fma(m.chan(n, 0), m.f(2.0f), m.f(-1.0f)), y = m.fma(m.chan(n, 1), m.f(2.0f), m.f(-1.0f));
        m.store_out(3, 0, m.mul(x, y));
    };
    const auto frag = make_fragment(fr, [](Mod& m, int c) {
        const auto uv = coord6(m, false);
        return m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c));
    });
    const auto vert = make_vertex(Uv::kIdentity);
    rr::Roles r;
    check(run(frag, &vert, r) == rr::Reason::kFound, "discard and normal: found");
    check(r.kills == 1 && r.discard != rr::kNone && !r.discard_fail.failed(), "discard and normal: one discard, its condition lifted");
    check(r.alpha_sample != rr::kNone && r.samples[r.alpha_sample].offset == 0x20 && r.alpha_comp == 3 && r.alpha_cmp == rr::Op::kLt, "discard and normal: the discard tests texture c2+0x20's alpha");
    check(r.alpha_ref != rr::kNone && r.nodes[r.alpha_ref].kind == rr::Kind::kConst && r.nodes[r.alpha_ref].word == 75, "discard and normal: against the constant word c5[75]");
    check(r.normal_sample != rr::kNone && r.samples[r.normal_sample].offset == 0x28 && r.normal_plain, "discard and normal: the normal map is c2+0x28 (x and y through 2c - 1)");
}

void test_channel_order() {
    Frag fr;
    fr.sun_channels = true;
    const auto frag = make_fragment(fr, [](Mod& m, int c) { return m.cword(5, 50 + static_cast<uint32_t>(c)); });
    rr::Roles r;
    check(run(frag, nullptr, r) == rr::Reason::kFound, "channel order: found");
    // (the light of accumulator k reads the sun's word 22 - k = channel 2 - k: the base colour of channel c is accumulator 2 - c's)
    check(r.channels_known && r.albedo_id[0] == fr.ids[2] && r.albedo_id[1] == fr.ids[1] && r.albedo_id[2] == fr.ids[0], "channel order: by the sun's colour words, not the header's order");
}

void test_table_read() {
    Frag fr;
    const auto frag = make_fragment(fr, [](Mod& m, int c) {   // c5[ f2u(attr 9) + c ]: a table indexed by a per-vertex number
        const uint32_t index = m.emit(OpIAdd, m.t_u32, {m.emit(OpConvertFToU, m.t_u32, {m.attr(9, 0)}), m.u(static_cast<uint32_t>(c))});
        return m.emit(OpLoad, m.t_f32, {m.emit(OpAccessChain, m.p_cb_f32, {m.cbuf(5), m.u(0), index})});
    });
    rr::Roles r;
    const auto vert = make_vertex(Uv::kIdentity);
    const auto why = run(frag, &vert, r);
    if (why != rr::Reason::kFound) std::printf("table read: %s (%u)\n", rr::reason_text(why), r.fail.detail);
    check(why == rr::Reason::kFound, "table read: found");
    check(r.nodes[r.albedo[0]].kind == rr::Kind::kConstAt && r.nodes[r.albedo[0]].block == 5, "table read: a word of c5 at a computed index");
}

void test_refusals() {
    rr::Roles r;
    const Albedo plain = [](Mod& m, int c) { return m.cword(5, 40 + static_cast<uint32_t>(c)); };
    {
        Frag fr;
        fr.named = false;
        check(run(make_fragment(fr, plain), nullptr, r) == rr::Reason::kNoNames, "refused: a module without names");
    }
    {
        Frag fr;
        fr.loop = false;
        check(run(make_fragment(fr, plain), nullptr, r) == rr::Reason::kNoLoop, "refused: no lighting loop");
    }
    {
        Frag fr;
        fr.second_factor = true;
        check(run(make_fragment(fr, plain), nullptr, r) == rr::Reason::kNoDiffuse, "refused: two channel-specific factors in an accumulator");
    }
    {
        Frag fr;
        const auto frag = make_fragment(fr, [](Mod& m, int c) { return m.emit(OpFRem, m.t_f32, {m.cword(5, 40 + static_cast<uint32_t>(c)), m.cword(5, 44)}); });
        check(run(frag, nullptr, r) == rr::Reason::kOp && r.fail.detail == OpFRem, "refused: an instruction the lifting does not know (FRem), named");
    }
    Frag fr;
    const auto textured = make_fragment(fr, [](Mod& m, int c) {
        const auto uv = coord6(m, false);
        return m.chan(m.sample(0x20, uv.first, uv.second), static_cast<uint32_t>(c));
    });
    const auto nonlinear = make_vertex(Uv::kProduct);
    check(run(textured, &nonlinear, r) == rr::Reason::kCoordinate, "refused: a coordinate the vertex stage makes as a product of its attributes");
    check(run(textured, nullptr, r) == rr::Reason::kCoordinate, "refused: a texture coordinate with no vertex stage to read it from");
    const auto vertex_as_fragment = make_vertex(Uv::kIdentity);
    check(run(vertex_as_fragment, nullptr, r) == rr::Reason::kNotFragment, "refused: a vertex module given as the fragment stage");
    const std::vector<uint32_t> junk(16, 0x12345678u);
    check(run(junk, nullptr, r) == rr::Reason::kNotSpirv, "refused: not SPIR-V");
}

}   // namespace

/// apply() on the comparisons the translator writes as the unordered ones (bits 3: OpFUnord*, true when either operand is NaN, else the float compare) and the ordered
/// not-equal (bits 4): they once took bits 3 for a compare of words and answered the same for every number
void test_unordered_compares() {
    using rr::Op;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const auto at = [](Op op, uint8_t bits, float a, float b) { return rr::detail::apply(op, bits, a, b, 0.0f); };
    check(at(Op::kGe, 3, 0.0f, 1.0f) == 0.0f && at(Op::kGe, 3, 1.0f, 0.0f) == 1.0f && at(Op::kGe, 3, 1.0f, 1.0f) == 1.0f && at(Op::kGe, 3, nan, 1.0f) == 1.0f, "unordered >=");
    check(at(Op::kLt, 3, 0.0f, 1.0f) == 1.0f && at(Op::kLt, 3, 1.0f, 0.0f) == 0.0f && at(Op::kLt, 3, 1.0f, 1.0f) == 0.0f && at(Op::kLt, 3, 1.0f, nan) == 1.0f, "unordered <");
    check(at(Op::kGt, 3, 0.0f, 1.0f) == 0.0f && at(Op::kGt, 3, 2.0f, 1.0f) == 1.0f && at(Op::kLe, 3, 2.0f, 1.0f) == 0.0f && at(Op::kLe, 3, 1.0f, 1.0f) == 1.0f, "unordered > and <=");
    check(at(Op::kEq, 3, 2.0f, 2.0f) == 1.0f && at(Op::kEq, 3, 2.0f, 3.0f) == 0.0f && at(Op::kEq, 3, nan, nan) == 1.0f && at(Op::kNe, 3, 2.0f, 2.0f) == 0.0f, "unordered == and !=");
    check(at(Op::kNe, 4, 1.0f, 2.0f) == 1.0f && at(Op::kNe, 4, 2.0f, 2.0f) == 0.0f && at(Op::kNe, 4, nan, 2.0f) == 0.0f, "ordered !=");
    check(at(Op::kGe, 0, nan, 1.0f) == 0.0f && at(Op::kGe, 0, 2.0f, 1.0f) == 1.0f, "ordered >= (false on NaN)");
}

int main() {
    test_unordered_compares();
    test_texture_alone();
    test_tint_and_matrix();
    test_vertex_colour_and_lerp();
    test_constants_and_gate();
    test_discard_and_normal();
    test_channel_order();
    test_table_read();
    test_refusals();
    if (failures) return std::printf("%d checks failed\n", failures), 1;
    std::puts("rt_roles_spirv_test: all checks passed");
    return 0;
}
