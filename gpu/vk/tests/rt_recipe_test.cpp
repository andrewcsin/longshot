// SPDX-License-Identifier: GPL-3.0-or-later
// rt_recipe_fold.h on invented trees and invented draw words (nothing of the game): the residual the fold makes, run by the evaluator the hit shader includes
// (shaders/rt_recipe_eval.glsl, compiled here as C++ through rt_recipe_shim.h), equals the whole tree evaluated with the same words and leaf values,
// over many random inputs: the shapes of roles-analysis.md section 4 (a texture alone, a tint, a vertex colour, tex.rgb * tex.a, a gate off and on, a per-pixel
// leaf, a tree too big) and a fuzz of random trees. A residual not flagged approximate equals the plain tree for any per-pixel values; one flagged
// approximate equals the reference that replaces the per-pixel subtrees (tests/rt_recipe_ref.h). Then the record and its table: a hit's colour from invented
// memory, the streams and slots that must be readable, the layout.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <array>
#include <map>
#include <random>
#include <vector>

#include "../rt_recipe_fold.h"
#include "../rt_recipe_unlit.h"
#include "rt_recipe_ref.h"

using namespace rt_recipe;
using rs::Kind;
using rs::Op;

static int failures = 0, last_fail_line = 0;
#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);       \
            std::printf(__VA_ARGS__);                                         \
            std::printf("\n");                                                \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/// The draw's words: a table by (block, word), the vertex stage's as the fragment stage's with another salt
struct Words : WordSource {
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> set;
    uint32_t salt = 0;
    uint32_t frag(uint32_t block, uint32_t word) const override {
        const auto f = set.find({block, word});
        if (f != set.end()) return f->second;
        uint32_t h = (block * 0x9e3779b1u) ^ (word * 0x85ebca6bu) ^ salt;
        h ^= h >> 15, h *= 0x2c1b3c6du, h ^= h >> 12;
        return detail::as_bits(static_cast<float>(h & 1023u) / 512.0f);
    }
    uint32_t vert(uint32_t block, uint32_t word) const override { return frag(block + 100, word); }
    void put(uint32_t block, uint32_t word, float v) { set[{block, word}] = detail::as_bits(v); }
};

struct Tree {
    rs::Roles r;
    std::map<std::array<uint32_t, 9>, uint32_t> seen;   // (equal nodes are one node, as the analyser's pool has them)
    uint32_t add(rs::Node n) {
        const std::array<uint32_t, 9> key = {static_cast<uint32_t>(n.kind), static_cast<uint32_t>(n.op), n.comp, n.bits, static_cast<uint32_t>(n.block) | static_cast<uint32_t>(n.loc) << 16, n.word, n.a, n.b, n.c};
        const auto f = seen.find(key);
        if (f != seen.end()) return f->second;
        r.nodes.push_back(n);
        return seen[key] = static_cast<uint32_t>(r.nodes.size() - 1);
    }
    uint32_t lit(float v) {
        rs::Node n;
        n.kind = Kind::kLit, n.word = detail::as_bits(v);
        return add(n);
    }
    uint32_t cst(uint32_t block, uint32_t word) {
        rs::Node n;
        n.kind = Kind::kConst, n.block = static_cast<uint16_t>(block), n.word = word;
        return add(n);
    }
    uint32_t samp(uint32_t s, uint32_t comp) {
        rs::Node n;
        n.kind = Kind::kSample, n.word = s, n.comp = static_cast<uint8_t>(comp);
        return add(n);
    }
    /// A varying that carries a vertex attribute as it is
    uint32_t vert(uint32_t loc, uint32_t comp) {
        rs::Node v;
        v.kind = Kind::kVertex, v.loc = static_cast<uint16_t>(loc), v.comp = static_cast<uint8_t>(comp);
        const uint32_t a = add(v);
        rs::Node n;
        n.kind = Kind::kVarying, n.loc = static_cast<uint16_t>(loc + 1), n.comp = static_cast<uint8_t>(comp), n.a = a;
        return add(n);
    }
    /// A varying the vertex stage derives (a normal, say): per-pixel
    uint32_t derived(uint32_t loc, uint32_t comp) {
        rs::Node n;
        n.kind = Kind::kVarying, n.loc = static_cast<uint16_t>(loc), n.comp = static_cast<uint8_t>(comp);
        return add(n);
    }
    uint32_t fragcoord(uint32_t comp) {
        rs::Node n;
        n.kind = Kind::kFragCoord, n.comp = static_cast<uint8_t>(comp);
        return add(n);
    }
    uint32_t op(Op o, uint32_t a, uint32_t b = rs::kNone, uint32_t c = rs::kNone, uint8_t bits = 0) {
        rs::Node n;
        n.kind = Kind::kOp, n.op = o, n.a = a, n.b = b, n.c = c, n.bits = bits;
        return add(n);
    }
    /// A texture: descriptor c<cbuf> + offset, its coordinate attribute `attr` through the matrix of vertex words (kAffine, `word` the first of six: m_i = c5[word + i])
    /// or as it is (kIdentity), or made by the fragment stage (kComputed)
    uint32_t texture(uint32_t cbuf, uint32_t offset, rs::UvForm::Kind kind, uint32_t attr = 8, uint32_t word = 0) {
        rs::Sample s;
        s.cbuf = cbuf, s.offset = offset;
        r.samples.push_back(s);
        rs::UvForm f;
        f.kind = kind, f.attr = static_cast<uint16_t>(attr);
        if (kind == rs::UvForm::kAffine)
            for (int k = 0; k < 6; k++) {
                f.present[k] = true;
                f.m[k].has_a = true, f.m[k].block_a = 5, f.m[k].word_a = word + static_cast<uint32_t>(k);
            }
        r.uv.push_back(f);
        return static_cast<uint32_t>(r.samples.size() - 1);
    }
    void roots(uint32_t a, uint32_t b, uint32_t c) { r.albedo[0] = a, r.albedo[1] = b, r.albedo[2] = c; }
};

// ---- the leaves: a texture's channel and an attribute's component are functions of what names them, so that two samples the fold merges agree
static float unit_of(uint32_t h) {
    h ^= h >> 16, h *= 0x7feb352du, h ^= h >> 15, h *= 0x846ca68bu, h ^= h >> 16;
    return static_cast<float>(h & 0xffffffu) / 16777216.0f;
}
struct Trial {
    uint32_t seed;
    uint32_t pixel_seed;
    ref::Leaves leaves(const rs::Roles& r) const {
        ref::Leaves l;
        const uint32_t sd = seed, ps = pixel_seed;
        l.sample = [&r, sd](uint32_t s, uint32_t comp) {   // (by descriptor, coordinate attribute and the channel: samples that read one texture at one place read one value)
            const rs::Sample& sm = r.samples[s];
            return unit_of(sd ^ (sm.cbuf * 977u + sm.offset * 31u + r.uv[s].attr * 7919u + comp * 104729u));
        };
        l.vertex = [sd](uint32_t loc, uint32_t comp) { return unit_of(sd * 3u + loc * 613u + comp * 7u); };
        l.pixel = [ps](uint32_t node) { return unit_of(ps + node * 2654435761u) * 4.0f - 2.0f; };
        return l;
    }
};

/// A residual's leaves as the shader gets them: the samples and streams of the folded record
static gl::vec3 run(const Folded& f, const ref::Leaves& l, const rs::Roles& r, std::vector<uint32_t>* sample_ids) {
    float smp[24] = {}, vtx[16] = {};
    for (uint32_t s = 0; s < f.nsamples; s++) {
        // (the roles' sample the residual's k-th is: the first with its descriptor and stream; leaves are functions of the descriptor and the attribute)
        uint32_t id = 0;
        for (uint32_t k = 0; k < r.samples.size(); k++)
            if (r.samples[k].cbuf == f.samples[s].cbuf && r.samples[k].offset == f.samples[s].offset && r.uv[k].attr == f.stream_loc[f.samples[s].stream]) id = k;
        if (sample_ids) sample_ids->push_back(id);
        for (uint32_t c = 0; c < 4; c++) smp[s * 4 + c] = l.sample(id, c);
    }
    for (uint32_t s = 0; s < f.nstreams; s++)
        for (uint32_t c = 0; c < 4; c++) vtx[s * 4 + c] = l.vertex(f.stream_loc[s], c);
    gl::uvec2 ops[gl::RR_MAX_OPS];
    for (uint32_t k = 0; k < f.n && k < gl::RR_MAX_OPS; k++) ops[k].x = f.op[k][0], ops[k].y = f.op[k][1];
    return gl::rr_run(ops, f.n, f.outs, smp, vtx);
}

static bool close(float a, float b) {
    if (a != a && b != b) return true;
    if (std::isinf(a) || std::isinf(b)) return a == b;
    return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
}

/// What a residual must be, structurally: the encoding the shader trusts
static void verify_encoding(const Folded& f, const char* name) {
    CHECK(f.n >= 1 && f.n <= kMaxOps, "%s: %u ops", name, f.n);
    CHECK(f.nsamples <= kMaxSamples && f.nstreams <= kMaxStreams, "%s: %u samples, %u streams", name, f.nsamples, f.nstreams);
    uint32_t used_samples = 0, used_streams = 0;
    for (uint32_t k = 0; k < f.n; k++) {
        const uint32_t w = f.op[k][0], op = w & 255u, a = (w >> 8) & 255u, b = (w >> 16) & 255u, c = w >> 24;
        CHECK(op >= gl::RR_LIT && op <= gl::RR_LAST, "%s: op %u of op %u", name, op, k);
        if (op == gl::RR_LIT) {
            CHECK(a == 0 && b == 0 && c == 0, "%s: a literal with operands", name);
        } else if (op == gl::RR_SAMPLE) {
            CHECK(a < f.nsamples && b < 4 && c == 0, "%s: sample leaf %u.%u", name, a, b);
            used_samples |= 1u << a;
        } else if (op == gl::RR_VERT) {
            CHECK(a < f.nstreams && b < 4 && c == 0, "%s: vertex leaf %u.%u", name, a, b);
            used_streams |= 1u << a;
        } else {
            const uint32_t ar = detail::op_arity(op);
            CHECK(a < k && (ar < 2 || b < k) && (ar < 3 || c < k), "%s: op %u reads a register that is not below it", name, k);
            CHECK(f.op[k][1] == 0, "%s: an op with a literal", name);
        }
    }
    for (uint32_t s = 0; s < f.nsamples; s++) {
        CHECK(f.samples[s].stream < f.nstreams, "%s: sample %u's stream", name, s);
        used_streams |= 1u << f.samples[s].stream;
        CHECK((used_samples >> s) & 1u, "%s: sample %u is listed and not read", name, s);
    }
    CHECK(used_streams == (1u << f.nstreams) - 1u, "%s: a stream listed and not read", name);
    for (int c = 0; c < 3; c++) CHECK(((f.outs >> (8 * c)) & 255u) < f.n, "%s: output %d", name, c);
    for (uint32_t a = 0; a < f.n; a++)
        for (uint32_t b = a + 1; b < f.n; b++) CHECK(f.op[a][0] != f.op[b][0] || f.op[a][1] != f.op[b][1], "%s: ops %u and %u are the same op", name, a, b);
}

struct Tally {
    long folded = 0, refused = 0, exact = 0, approx = 0, compared = 0, skipped = 0, over = 0, noreason = 0;
    std::map<uint32_t, long> why;
    long max_ops = 0;
};

/// One tree, one set of words, `trials` leaf values: the residual against the reference it must equal
static void check_tree_body(const Tree& t, const Words& w, int trials, uint32_t seed, Tally& tl, const char* name, bool expect_ok, bool expect_approx);
static void check_tree(const Tree& t, const Words& w, int trials, uint32_t seed, Tally& tl, const char* name, bool expect_ok = false, bool expect_approx = false) {
    const int before = failures;
    check_tree_body(t, w, trials, seed, tl, name, expect_ok, expect_approx);
    static std::map<int, int> dumped;
    if (failures > before && dumped[last_fail_line]++ == 0) {   // (the first failing tree of each kind of failure, whole, so that it can be read)
        std::printf("%s\nsalt %u words:", rs::roles_text(t.r).c_str(), w.salt);
        for (const auto& e : w.set) std::printf(" c%u[%u]=%g", e.first.first, e.first.second, static_cast<double>(detail::as_float(e.second)));
        Folded f;
        const bool ok = fold(t.r, w, f);
        std::printf("\nfold %d approx %d ops:", ok, f.approx);
        for (uint32_t k = 0; k < f.n; k++)
            std::printf(" [%u: op %u a %u b %u c %u lit %g]", k, f.op[k][0] & 255u, (f.op[k][0] >> 8) & 255u, (f.op[k][0] >> 16) & 255u, f.op[k][0] >> 24, static_cast<double>(detail::as_float(f.op[k][1])));
        std::printf(" outs %x\napprox by channel: fold %d %d %d, reference", f.outs, f.channel_approx[0], f.channel_approx[1], f.channel_approx[2]);
        const Trial tr{1, 2};
        const ref::Leaves lv = tr.leaves(t.r);
        ref::Neutral nt(t.r, w, lv);
        for (int c = 0; c < 3; c++) std::printf(" %d", nt.ev(t.r.albedo[c]).approx);
        std::printf("\n");
        Folded f2;
        detail::Lower lo(t.r, w, f2);
        for (int c = 0; c < 3; c++) {
            const uint32_t e = lo.lower(t.r.albedo[c]);
            std::printf("root %d: node %u -> ex %u op %u known %d val %g approx %d material %d\n", c, t.r.albedo[c], e, lo.at(e).op, lo.at(e).known, static_cast<double>(lo.at(e).val),
                        lo.at(e).approx, lo.at(e).material);
        }
        const rs::Node& m = t.r.nodes[t.r.albedo[0]];
        std::printf("node a %u b %u: ", m.a, m.b);
        for (const uint32_t k : {m.a, m.b}) {
            const uint32_t e = lo.lower(k);
            std::printf(" [%u -> ex %u op %u known %d val %g approx %d]", k, e, lo.at(e).op, lo.at(e).known, static_cast<double>(lo.at(e).val), lo.at(e).approx);
        }
        std::printf("\n");
    }
}
static void check_tree_body(const Tree& t, const Words& w, int trials, uint32_t seed, Tally& tl, const char* name, bool expect_ok, bool expect_approx) {
    Folded f;
    const bool ok = fold(t.r, w, f);
    if (!ok) {
        tl.refused++, tl.why[f.why]++;
        CHECK(!expect_ok, "%s: refused: %s", name, why_text(f.why));
        // (a refusal for the tree's own content is the reference's too: the size and no-material reasons are the fold's alone)
        if (f.why == kFbOp || f.why == kFbSampleShape || f.why == kFbInstanced || f.why == kFbCoordinate || f.why == kFbUnknown || f.why == kFbTable || f.why == kFbLayer) {
            const Trial tr{seed, seed ^ 0x5555u};
            const ref::Leaves l = tr.leaves(t.r);
            ref::Neutral n(t.r, w, l);
            for (const uint32_t a : t.r.albedo) n.ev(a);
            CHECK(n.refused, "%s: the fold refused (%s) and the reference did not", name, why_text(f.why));
        }
        return;
    }
    tl.folded++;
    (f.approx ? tl.approx : tl.exact)++;
    tl.max_ops = std::max<long>(tl.max_ops, f.n);
    CHECK(!expect_approx || f.approx, "%s: not approximate", name);
    CHECK(expect_approx || !f.approx || !expect_ok, "%s: approximate", name);
    verify_encoding(f, name);
    for (int k = 0; k < trials; k++) {
        const Trial a{seed + static_cast<uint32_t>(k) * 7919u, seed * 31u + static_cast<uint32_t>(k)}, b{a.seed, a.pixel_seed ^ 0xabcdefu};
        const ref::Leaves la = a.leaves(t.r), lb = b.leaves(t.r);
        const gl::vec3 got = run(f, la, t.r, nullptr);
        const float g[3] = {got.x, got.y, got.z};
        ref::Neutral neutral(t.r, w, la);
        for (int c = 0; c < 3; c++) {
            const ref::Val v = neutral.ev(t.r.albedo[c]);
            CHECK(!neutral.refused, "%s: the reference refused what the fold took", name);
            CHECK(close(g[c], v.v), "%s: channel %d: residual %g, neutral reference %g", name, c, static_cast<double>(g[c]), static_cast<double>(v.v));
            if (!f.approx) {
                // (not approximate: the whole tree, whatever the per-pixel values are. The reference, which weighs values and not symbols, may call a lerp whose two
                // ends are one expression approximate where the fold sees the weight cancel: the equality to the whole tree under two per-pixel assignments is the proof)
                ref::Plain pa(t.r, w, la), pb(t.r, w, lb);
                const float x = pa.eval(t.r.albedo[c]), y = pb.eval(t.r.albedo[c]);
                if (pa.finite() && pb.finite()) {
                    tl.compared++;
                    CHECK(close(g[c], x), "%s: channel %d: residual %g, whole tree %g", name, c, static_cast<double>(g[c]), static_cast<double>(x));
                    CHECK(close(g[c], y), "%s: channel %d: residual %g, whole tree (other per-pixel values) %g", name, c, static_cast<double>(g[c]), static_cast<double>(y));
                } else {
                    tl.skipped++;
                }
            }
        }
        // (the flag: the reference's over the three channels is the fold's, or the fold saw a cancellation the reference cannot and the whole tree proved exact above)
        bool ref_approx = false;
        for (int c = 0; c < 3; c++) ref_approx = ref_approx || neutral.ev(t.r.albedo[c]).approx;
        CHECK(ref_approx == f.approx || (ref_approx && !f.approx), "%s: approximate: fold %d, reference %d", name, f.approx, ref_approx);
    }
}

// ---- the shapes of roles-analysis.md section 4 -------------------------------------------------------------------------------------------------
static void shapes(Tally& tl) {
    Words w;
    {   // texture alone
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        t.roots(t.samp(s, 0), t.samp(s, 1), t.samp(s, 2));
        Folded f;
        CHECK(fold(t.r, w, f) && f.n == 3 && f.nsamples == 1 && f.nstreams == 1 && !f.approx, "texture alone: %u ops %u samples", f.n, f.nsamples);
        check_tree(t, w, 20, 1, tl, "texture alone", true);
    }
    {   // texture x tint (a draw word), the word 1 and 0 and another: x * 1 is x and x * 0 is 0
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kAffine, 8, 0);
        t.roots(t.op(Op::kMul, t.samp(s, 0), t.cst(5, 40)), t.op(Op::kMul, t.samp(s, 1), t.cst(5, 41)), t.op(Op::kMul, t.samp(s, 2), t.cst(5, 42)));
        for (const float v : {1.0f, 0.0f, 0.37f}) {
            Words x;
            x.put(5, 40, v), x.put(5, 41, 1.0f), x.put(5, 42, 0.5f);
            Folded f;
            CHECK(fold(t.r, x, f), "tint");
            CHECK(f.n == (v == 0.37f ? 7u : 5u), "tint %g: %u ops", static_cast<double>(v), f.n);
            check_tree(t, x, 20, 2, tl, "texture x tint", true);
        }
    }
    {   // vertex colour x texture (the timber), attribute 12
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        t.roots(t.op(Op::kMul, t.vert(12, 0), t.samp(s, 0)), t.op(Op::kMul, t.vert(12, 1), t.samp(s, 1)), t.op(Op::kMul, t.vert(12, 2), t.samp(s, 2)));
        Folded f;
        CHECK(fold(t.r, w, f) && f.n == 9 && f.nsamples == 1 && f.nstreams == 2, "vertex colour: %u ops %u streams", f.n, f.nstreams);
        check_tree(t, w, 20, 3, tl, "vertex colour x texture", true);
    }
    {   // tex.rgb x tex.a
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        const uint32_t a = t.samp(s, 3);
        t.roots(t.op(Op::kMul, t.samp(s, 0), a), t.op(Op::kMul, t.samp(s, 1), a), t.op(Op::kMul, t.samp(s, 2), a));
        Folded f;
        CHECK(fold(t.r, w, f) && f.n == 7, "tex.rgb x tex.a: %u ops", f.n);
        check_tree(t, w, 20, 4, tl, "tex.rgb x tex.a", true);
    }
    // a gate: select(c5[201] != 0, wet, dry): off, then on (the wet branch has a per-pixel mask and a second texture: approximate)
    for (const float gate : {0.0f, 1.0f}) {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kAffine, 8, 0), m = t.texture(3, 0x20, rs::UvForm::kComputed, 0, 0);
        const uint32_t cond = t.op(Op::kNe, t.cst(5, 201), t.lit(0.0f));
        uint32_t ch[3];
        for (uint32_t c = 0; c < 3; c++) {
            const uint32_t dry = t.samp(s, c), wet = t.op(Op::kMul, dry, t.op(Op::kSub, t.lit(1.0f), t.samp(m, 0)));   // (wet: the colour darkened by a screen-space mask)
            ch[c] = t.op(Op::kSelect, cond, wet, dry);
        }
        t.roots(ch[0], ch[1], ch[2]);
        Words x;
        x.put(5, 201, gate);
        Folded f;
        CHECK(fold(t.r, x, f), "gate");
        CHECK(f.approx == (gate != 0.0f), "gate %g: approx %d", static_cast<double>(gate), f.approx);
        CHECK(f.n == 3, "gate %g: %u ops", static_cast<double>(gate), f.n);
        check_tree(t, x, 30, 5, tl, gate ? "gate on" : "gate off", true, gate != 0.0f);
    }
    // the rim: lerp(t, t * k, w) with w per-pixel: with k = 1 the weight drops out and it is exact, else approximate (w = 0, the neutral weight)
    for (const float k : {1.0f, 0.6f}) {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        const uint32_t w_rim = t.op(Op::kExp2, t.op(Op::kMul, t.op(Op::kLog2, t.op(Op::kSub, t.lit(1.0f), t.derived(3, 0))), t.cst(5, 93)));
        uint32_t ch[3];
        for (uint32_t c = 0; c < 3; c++) {
            const uint32_t base = t.samp(s, c), rim = t.op(Op::kMul, base, t.cst(5, 94));
            ch[c] = t.op(Op::kFma, w_rim, t.op(Op::kAdd, t.op(Op::kNeg, base), rim), base);   // (the translator's lerp: fma(w, rim - base, base))
        }
        t.roots(ch[0], ch[1], ch[2]);
        Words x;
        x.put(5, 93, 2.0f), x.put(5, 94, k);
        Folded f;
        CHECK(fold(t.r, x, f), "rim");
        CHECK(f.approx == (k != 1.0f), "rim k %g: approx %d", static_cast<double>(k), f.approx);
        CHECK(f.n == 3, "rim k %g: %u ops", static_cast<double>(k), f.n);
        check_tree(t, x, 30, 6, tl, k == 1.0f ? "rim off" : "rim on", true, k != 1.0f);
    }
    // a lerp and a clamp as the tree writes them become the ops of that name
    {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity), u = t.texture(2, 0x38, rs::UvForm::kIdentity);
        uint32_t ch[3];
        for (uint32_t c = 0; c < 3; c++) {
            const uint32_t a = t.samp(s, c), b = t.samp(u, c), k = t.cst(5, 70 + c);
            const uint32_t mix = t.op(Op::kFma, k, t.op(Op::kAdd, t.op(Op::kNeg, a), b), a);
            ch[c] = t.op(Op::kMin, t.op(Op::kMax, mix, t.lit(0.0f)), t.lit(1.0f));
        }
        t.roots(ch[0], ch[1], ch[2]);
        Folded f;
        CHECK(fold(t.r, w, f), "lerp");
        uint32_t lerps = 0, clamps = 0;
        for (uint32_t k = 0; k < f.n; k++) lerps += (f.op[k][0] & 255u) == gl::RR_LERP, clamps += (f.op[k][0] & 255u) == gl::RR_CLAMP;
        CHECK(lerps == 3 && clamps == 3, "lerp %u clamp %u", lerps, clamps);
        check_tree(t, w, 30, 7, tl, "lerp and clamp", true);
    }
    // a tree too big: 7 distinct textures' sums (more than 6 samples)
    {
        Tree t;
        uint32_t sum = rs::kNone;
        for (uint32_t i = 0; i < 7; i++) {
            const uint32_t s = t.texture(2, 0x20 + 8 * i, rs::UvForm::kIdentity, 8);
            sum = sum == rs::kNone ? t.samp(s, 0) : t.op(Op::kAdd, sum, t.samp(s, 0));
        }
        t.roots(sum, sum, sum);
        Folded f;
        CHECK(!fold(t.r, w, f) && f.why == kFbSamples, "seven textures: %s", why_text(f.why));
        check_tree(t, w, 1, 8, tl, "seven textures");
        Tree u;
        const uint32_t s = u.texture(2, 0x20, rs::UvForm::kIdentity);
        uint32_t x = u.samp(s, 0);
        for (uint32_t i = 0; i < 60; i++) x = u.op(Op::kAdd, x, u.op(Op::kMul, u.cst(5, 100 + i), u.samp(s, i & 3)));   // (60 terms: past the 128 ops)
        u.roots(x, x, x);
        CHECK(!fold(u.r, w, f) && f.why == kFbOps, "a long sum: %s", why_text(f.why));
    }
    // five coordinate attributes: more than 4 streams
    {
        Tree t;
        uint32_t sum = rs::kNone;
        for (uint32_t i = 0; i < 5; i++) {
            const uint32_t v = t.vert(4 + i, 0);
            sum = sum == rs::kNone ? v : t.op(Op::kAdd, sum, v);
        }
        t.roots(sum, sum, sum);
        Folded f;
        CHECK(!fold(t.r, w, f) && f.why == kFbStreams, "five attributes: %s", why_text(f.why));
    }
    // an explicit level is not read (a hit samples level 0), a ceil is an op; refusals: a gather, three coordinates, an instance's coordinate, an integer op on a material, no material at all
    {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        t.r.samples[s].gather = 1;
        t.roots(t.samp(s, 0), t.samp(s, 0), t.samp(s, 0));
        Folded f;
        CHECK(!fold(t.r, w, f) && f.why == kFbSampleShape, "gather: %s", why_text(f.why));
        t.r.samples[s].gather = 0, t.r.samples[s].lod = t.lit(0.0f);
        CHECK(fold(t.r, w, f), "a level: %s", why_text(f.why));
        t.r.samples[s].lod = rs::kNone, t.r.samples[s].coord[2] = t.lit(0.0f);
        CHECK(!fold(t.r, w, f) && f.why == kFbSampleShape, "three coordinates: %s", why_text(f.why));
        Tree c;
        const uint32_t sc = c.texture(2, 0x20, rs::UvForm::kIdentity);
        c.roots(c.op(Op::kCeil, c.samp(sc, 0)), c.samp(sc, 1), c.samp(sc, 2));
        CHECK(fold(c.r, w, f) && (f.op[1][0] & 255u) == gl::RR_CEIL, "ceil");
        check_tree(c, w, 10, 11, tl, "ceil", true);
        Tree u;
        const uint32_t s2 = u.texture(2, 0x20, rs::UvForm::kInstanced);
        u.roots(u.samp(s2, 0), u.samp(s2, 0), u.samp(s2, 0));
        CHECK(!fold(u.r, w, f) && f.why == kFbInstanced, "instanced: %s", why_text(f.why));
        Tree v;
        const uint32_t s3 = v.texture(2, 0x20, rs::UvForm::kIdentity);
        v.roots(v.op(Op::kIAdd, v.samp(s3, 0), v.cst(5, 1)), v.samp(s3, 1), v.samp(s3, 2));
        CHECK(!fold(v.r, w, f) && f.why == kFbOp, "integer op: %s", why_text(f.why));
        Tree p;
        p.roots(p.fragcoord(0), p.fragcoord(1), p.fragcoord(2));
        CHECK(!fold(p.r, w, f) && f.why == kFbNoMaterial, "per-pixel alone: %s", why_text(f.why));
        Tree k;
        k.roots(k.cst(5, 1), k.op(Op::kMul, k.cst(5, 2), k.lit(3.0f)), k.lit(0.5f));
        CHECK(fold(k.r, w, f) && f.n == 3 && f.nsamples == 0 && f.nstreams == 0, "constants alone: %u ops", f.n);
        check_tree(k, w, 5, 9, tl, "constants alone", true);
        // an unselected arm is not looked at: a select decided by the words keeps an arm the evaluator could not take out of it
        Tree g;
        const uint32_t s4 = g.texture(2, 0x20, rs::UvForm::kIdentity), bad = g.texture(2, 0x28, rs::UvForm::kInstanced);
        const uint32_t cond = g.op(Op::kNe, g.cst(5, 201), g.lit(0.0f));
        const uint32_t pick = g.op(Op::kSelect, cond, g.samp(bad, 0), g.samp(s4, 0));
        g.roots(pick, pick, pick);
        Words off;
        off.put(5, 201, 0.0f);
        CHECK(fold(g.r, off, f), "an arm the words switch off: %s", why_text(f.why));
        Words on;
        on.put(5, 201, 1.0f);
        CHECK(!fold(g.r, on, f) && f.why == kFbInstanced, "the arm switched on: %s", why_text(f.why));
    }
    // a table read at an index the words make (the c8 material table): the cache must be told the word it read
    {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        rs::Node at;
        at.kind = Kind::kConstAt, at.block = 8, at.a = t.cst(5, 3);
        const uint32_t tab = t.add(at);
        t.roots(t.op(Op::kMul, t.samp(s, 0), tab), t.samp(s, 1), t.samp(s, 2));
        Words x;
        x.put(5, 3, detail::as_float(7u));
        x.set[{8, 7}] = detail::as_bits(0.25f);
        Folded f;
        CHECK(fold(t.r, x, f) && f.dyn.size() == 1 && f.dyn[0].block == 8 && f.dyn[0].word == 7 && f.dyn[0].value == detail::as_bits(0.25f), "table read: %zu dyn", f.dyn.size());
        check_tree(t, x, 10, 10, tl, "table read", true);
    }
    // the alpha test: the sample's descriptor and channel, the comparison, the words' value of the reference
    {
        Tree t;
        const uint32_t s = t.texture(2, 0x40, rs::UvForm::kIdentity), a = t.texture(2, 0x48, rs::UvForm::kIdentity);
        t.roots(t.samp(s, 0), t.samp(s, 1), t.samp(s, 2));
        t.r.alpha_sample = a, t.r.alpha_comp = 3, t.r.alpha_cmp = Op::kLt, t.r.alpha_ref = t.cst(5, 108);
        Words x;
        x.put(5, 108, 0.5f);
        Folded f;
        CHECK(fold(t.r, x, f) && f.alpha && f.alpha_cbuf == 2 && f.alpha_offset == 0x48 && f.alpha_chan == 3 && f.alpha_cmp == gl::RR_LT && f.alpha_ref == 0.5f, "alpha");
        const std::vector<WordRef> list = detail::word_list(t.r);
        bool has108 = false;
        for (const WordRef& r : list) has108 = has108 || (r.stage == 0 && r.block == 5 && r.word == 108);
        CHECK(has108, "the discard's reference word is among the words the draw is read by");
    }
}

// ---- a fuzz of random trees ------------------------------------------------------------------------------------------------------------------
static Tree random_tree(std::mt19937& g, bool allow_bad) {
    Tree t;
    const uint32_t kinds[] = {rs::UvForm::kIdentity, rs::UvForm::kAffine, rs::UvForm::kAffine, rs::UvForm::kComputed, rs::UvForm::kIdentity};
    for (uint32_t i = 0; i < 5; i++) t.texture(2 + i / 3, 0x20 + 8 * i, static_cast<rs::UvForm::Kind>(kinds[i]), 8 + (i % 3), 10 * i);
    if (allow_bad && g() % 5 == 0) t.r.samples[g() % 5].gather = 1;
    std::vector<uint32_t> pool;
    const auto pick = [&] { return g() % 5 < 2 ? pool[pool.size() - 1 - (g() % std::min<size_t>(pool.size(), 12))] : pool[g() % pool.size()]; };
    for (uint32_t i = 0; i < 6; i++) pool.push_back(t.samp(g() % 5, g() % 4));
    for (uint32_t i = 0; i < 3; i++) pool.push_back(t.vert(10 + g() % 4, g() % 4));
    for (uint32_t i = 0; i < 6; i++) pool.push_back(t.cst(5, g() % 10));
    for (uint32_t i = 0; i < 3; i++) pool.push_back(t.lit(static_cast<float>(g() % 5) * 0.5f));
    if (g() % 3 == 0) pool.push_back(t.derived(3, g() % 3));
    if (g() % 3 == 0) pool.push_back(t.fragcoord(g() % 3));
    const Op binary[] = {Op::kAdd, Op::kSub, Op::kMul, Op::kMul, Op::kMin, Op::kMax, Op::kAdd, Op::kMul};
    const Op unary[] = {Op::kNeg, Op::kAbs, Op::kSqrt, Op::kExp2, Op::kFloor, Op::kFract};
    const int count = 6 + static_cast<int>(g() % 22);
    for (int i = 0; i < count; i++) {
        const uint32_t kind = g() % 12;
        uint32_t n;
        if (kind < 5) n = t.op(binary[g() % 8], pick(), pick());
        else if (kind < 6) n = t.op(unary[g() % 6], pick());
        else if (kind < 8) n = t.op(Op::kFma, pick(), pick(), pick());
        else if (kind < 10) {   // (a gate: select on a comparison of a constant word with a literal, or on a free comparison)
            const uint32_t cond = g() % 3 ? t.op(g() % 2 ? Op::kNe : Op::kGt, t.cst(5, g() % 10), t.lit(0.0f)) : t.op(Op::kLt, pick(), pick());
            n = t.op(Op::kSelect, cond, pick(), pick());
        } else if (kind < 11) {   // (lerp as the translator writes it)
            const uint32_t a = pick(), b = pick();
            n = t.op(Op::kFma, pick(), t.op(Op::kAdd, t.op(Op::kNeg, a), b), a);
        } else {   // (clamp)
            n = t.op(Op::kMin, t.op(Op::kMax, pick(), t.lit(0.0f)), t.lit(1.0f));
        }
        pool.push_back(n);
    }
    t.roots(pick(), pick(), pick());
    return t;
}


// ---- what the second version adds: the ops the real programs need, the larger budget, the array layers, the unlit programs --------------------------------
static void more_ops(Tally& tl) {
    Words w;
    // the unordered compares and the ordered not-equal on materials (OpFUnord*, OpFOrdNotEqual): one op each, equal to the whole tree
    struct Cmp {
        Op op;
        uint8_t bits;
        uint32_t want;
    };
    const Cmp cmps[] = {{Op::kLt, 3, gl::RR_LTU}, {Op::kLe, 3, gl::RR_LEU}, {Op::kGt, 3, gl::RR_GTU}, {Op::kGe, 3, gl::RR_GEU}, {Op::kEq, 3, gl::RR_EQU}, {Op::kNe, 3, gl::RR_NE}, {Op::kNe, 4, gl::RR_NEO}};
    for (const Cmp& c : cmps) {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity), u = t.texture(2, 0x28, rs::UvForm::kIdentity);
        const uint32_t gate = t.op(c.op, t.samp(s, 0), t.samp(u, 0), rs::kNone, c.bits);
        t.roots(t.op(Op::kSelect, gate, t.samp(s, 0), t.samp(u, 0)), t.op(Op::kSelect, gate, t.samp(s, 1), t.samp(u, 1)), t.op(Op::kSelect, gate, t.samp(s, 2), t.samp(u, 2)));
        Folded f;
        CHECK(fold(t.r, w, f), "compare %s bits %u: %s", rs::op_name(c.op), c.bits, why_text(f.why));
        uint32_t found = 0;
        for (uint32_t k = 0; k < f.n; k++) found += (f.op[k][0] & 255u) == c.want;
        CHECK(found == 1, "compare %s bits %u: %u ops of its number", rs::op_name(c.op), c.bits, found);
        check_tree(t, w, 40, 100 + c.want, tl, "compare on materials", true);
    }
    {   // (a comparison of words, bits 1 and 2, has no op)
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        for (const uint8_t bits : {1, 2}) {
            const uint32_t gate = t.op(Op::kGe, t.samp(s, 0), t.lit(0.5f), rs::kNone, bits);
            t.roots(t.op(Op::kSelect, gate, t.samp(s, 0), t.samp(s, 1)), t.samp(s, 1), t.samp(s, 2));
            Folded f;
            CHECK(!fold(t.r, w, f) && f.why == kFbOp, "a compare of words, bits %u: %s", bits, why_text(f.why));
        }
    }
    // the NaN rules, of the evaluator and of the analyser's apply() (which had the unordered compares wrong: it took them as compares of words with nothing to compare)
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(gl::rr_op(gl::RR_GEU, nan, 1.0f, 0) == 1.0f && gl::rr_op(gl::RR_GE, nan, 1.0f, 0) == 0.0f && gl::rr_op(gl::RR_GEU, 0.0f, 1.0f, 0) == 0.0f && gl::rr_op(gl::RR_GEU, 1.0f, 0.0f, 0) == 1.0f,
          "unordered >=");
    CHECK(gl::rr_op(gl::RR_LTU, nan, 1.0f, 0) == 1.0f && gl::rr_op(gl::RR_LTU, 1.0f, 2.0f, 0) == 1.0f && gl::rr_op(gl::RR_LTU, 2.0f, 1.0f, 0) == 0.0f, "unordered <");
    CHECK(gl::rr_op(gl::RR_EQU, nan, nan, 0) == 1.0f && gl::rr_op(gl::RR_EQU, 1.0f, 2.0f, 0) == 0.0f && gl::rr_op(gl::RR_EQU, 2.0f, 2.0f, 0) == 1.0f, "unordered ==");
    CHECK(gl::rr_op(gl::RR_NEO, nan, 1.0f, 0) == 0.0f && gl::rr_op(gl::RR_NEO, 1.0f, 2.0f, 0) == 1.0f && gl::rr_op(gl::RR_NEO, 2.0f, 2.0f, 0) == 0.0f, "ordered !=");
    CHECK(rs::detail::apply(Op::kGe, 3, 0.0f, 1.0f, 0.0f) == 0.0f && rs::detail::apply(Op::kGe, 3, 1.0f, 0.0f, 0.0f) == 1.0f && rs::detail::apply(Op::kLt, 3, nan, 0.0f, 0.0f) == 1.0f &&
              rs::detail::apply(Op::kLt, 3, 0.0f, 1.0f, 0.0f) == 1.0f && rs::detail::apply(Op::kLt, 3, 1.0f, 0.0f, 0.0f) == 0.0f && rs::detail::apply(Op::kGt, 3, 0.0f, 1.0f, 0.0f) == 0.0f &&
              rs::detail::apply(Op::kEq, 3, 2.0f, 2.0f, 0.0f) == 1.0f && rs::detail::apply(Op::kNe, 4, 1.0f, 2.0f, 0.0f) == 1.0f && rs::detail::apply(Op::kNe, 4, nan, 2.0f, 0.0f) == 0.0f,
          "apply(): the unordered compares on numbers");
    CHECK(gl::rr_op(gl::RR_TRUNC, -2.7f, 0, 0) == -2.0f && gl::rr_op(gl::RR_ROUNDEVEN, 2.5f, 0, 0) == 2.0f && gl::rr_op(gl::RR_ROUNDEVEN, 3.5f, 0, 0) == 4.0f && gl::rr_op(gl::RR_ISNAN, nan, 0, 0) == 1.0f &&
              gl::rr_op(gl::RR_ISNAN, 1.0f, 0, 0) == 0.0f && close(gl::rr_op(gl::RR_SIN, 0.5f, 0, 0), std::sin(0.5f)) && close(gl::rr_op(gl::RR_COS, 0.5f, 0, 0), std::cos(0.5f)), "trunc, roundEven, isnan, sin, cos");
    for (const Op o : {Op::kSin, Op::kCos, Op::kTrunc, Op::kRoundEven, Op::kIsNan}) {
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        const auto scaled = [&](uint32_t c) { return t.op(Op::kMul, t.samp(s, c), t.cst(5, 77)); };
        t.roots(t.op(o, scaled(0)), t.op(o, scaled(1)), t.op(o, scaled(2)));
        Words x;
        x.put(5, 77, 4.3f);
        Folded f;
        CHECK(fold(t.r, x, f), "%s: %s", rs::op_name(o), why_text(f.why));
        check_tree(t, x, 40, 200 + static_cast<uint32_t>(o), tl, "a float op", true);
    }
}

template <class Texel>
static bool hit_one(const Folded& f, uint32_t slot0, Texel&& texel, float out[3]);

/// A chain of `n` products of a draw word and a texture channel, summed: 4 sample leaves and three ops a term (the word's literal, the product, the sum)
static Tree long_sum(uint32_t n, Words& x) {
    Tree u;
    const uint32_t s = u.texture(2, 0x20, rs::UvForm::kIdentity);
    uint32_t sum = u.samp(s, 0);
    for (uint32_t i = 0; i < n; i++) {
        x.put(5, 100 + i, 0.3f + 0.011f * static_cast<float>(i));
        sum = u.op(Op::kAdd, sum, u.op(Op::kMul, u.cst(5, 100 + i), u.samp(s, i & 3)));
    }
    u.roots(sum, sum, sum);
    return u;
}

static void budget(Tally& tl) {
    Words x;
    const Tree at = long_sum(41, x);
    Folded f;
    CHECK(fold(at.r, x, f) && f.n == 127 && !f.approx, "41 terms: %u ops (%s)", f.n, why_text(f.why));
    check_tree(at, x, 30, 300, tl, "127 ops", true);
    Tree full = at;   // (one op more: 128, the table's own limit)
    const uint32_t negated = full.op(Op::kNeg, full.r.albedo[0]);
    full.roots(negated, negated, negated);
    CHECK(fold(full.r, x, f) && f.n == kMaxOps, "the table's own limit: %u ops (%s)", f.n, why_text(f.why));
    check_tree(full, x, 30, 301, tl, "128 ops", true);
    const Tree over = long_sum(42, x);
    CHECK(!fold(over.r, x, f) && f.why == kFbOps, "42 terms: %s", why_text(f.why));
    // (the census's own limits: what a residual needs is measurable beyond the table's)
    CHECK(fold(over.r, x, f, Limits{kCapOps, kCapSamples, kCapStreams}) && f.n == 130, "42 terms under the census's limits: %u ops", f.n);
    {   // (six textures, the most a residual holds: each at its own bindless slot, in a hit)
        Tree t;
        uint32_t sum = rs::kNone;
        for (uint32_t i = 0; i < 6; i++) {
            const uint32_t s = t.texture(2, 0x20 + 8 * i, rs::UvForm::kIdentity, 8);
            sum = sum == rs::kNone ? t.samp(s, 0) : t.op(Op::kAdd, sum, t.op(Op::kMul, t.samp(s, 0), t.lit(static_cast<float>(i + 1))));
        }
        t.roots(sum, sum, sum);
        Folded f2;
        CHECK(fold(t.r, x, f2) && f2.nsamples == 6 && kMaxSamples == 6, "six textures: %u samples (%s)", f2.nsamples, why_text(f2.why));
        check_tree(t, x, 20, 310, tl, "six textures", true);
        const rt_hitrec::Resid res = pack(f2);
        CHECK(((res.smeta >> 16) & 7u) == 6 && ((res.smeta >> 12) & 15u) == 1, "the counts in smeta");
        rt_hitrec::Rec rec = rt_hitrec::no_texture(0, 0);
        for (uint32_t s = 0; s < 6; s++) CHECK(rt_hitrec::rslot_of(rec, s) == rt_hitrec::kNoSlot, "a record with no texture has no slot %u", s);
        for (uint32_t s = 0; s < 6; s++) rt_hitrec::set_rslot(rec, s, 100 + s);
        for (uint32_t s = 0; s < 6; s++) CHECK(rt_hitrec::rslot_of(rec, s) == 100 + s, "slot %u: %u", s, rt_hitrec::rslot_of(rec, s));
        float out[3] = {};
        const auto texel = [](uint32_t slot, float, float, float, uint32_t c) { return c == 0 ? static_cast<float>(slot - 40) * 0.125f : 0.0f; };   // (slots 41..46: 1/8 to 6/8)
        CHECK(hit_one(f2, 41, texel, out), "a hit with six textures");
        float want = 0.125f;   // (the first texture's, then i + 1 times each of the others)
        for (uint32_t i = 1; i < 6; i++) want += static_cast<float>(i + 1) * static_cast<float>(i + 1) * 0.125f;
        CHECK(close(out[0], want) && close(out[1], want) && close(out[2], want), "six textures' sum: %g, expected %g", static_cast<double>(out[0]), static_cast<double>(want));
    }
    CHECK(kMaxOps == 128 && gl::RR_MAX_OPS == 128 && sizeof(rt_hitrec::Resid) == 1200 && 65536 / sizeof(rt_hitrec::Resid) == 54 && 54 * sizeof(rt_hitrec::Resid) <= 65536, "the budget and the entry's size");
}

/// A hit from invented memory, one texture at the coordinate stream: the layer the residual gives the texel function
static void layers(Tally& tl) {
    Words w;
    {   // (the layer is a word of the draw; two samples of one texture at two layers are two samples, at one layer one)
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity), u = t.texture(2, 0x20, rs::UvForm::kIdentity);
        t.r.samples[s].lanes = 3, t.r.samples[s].coord[2] = t.cst(5, 50);
        t.r.samples[u].lanes = 3, t.r.samples[u].coord[2] = t.cst(5, 51);
        t.roots(t.op(Op::kMul, t.samp(s, 0), t.samp(u, 0)), t.samp(s, 1), t.samp(u, 2));
        Words x;
        x.put(5, 50, 2.0f), x.put(5, 51, 3.0f);
        Folded f;
        CHECK(fold(t.r, x, f) && f.nsamples == 2 && f.samples[0].layer != f.samples[1].layer && !f.approx, "two layers: %u samples (%s)", f.nsamples, why_text(f.why));
        CHECK((f.samples[0].layer == 2.0f && f.samples[1].layer == 3.0f) || (f.samples[0].layer == 3.0f && f.samples[1].layer == 2.0f), "the layers are the words'");
        const rt_hitrec::Resid res = pack(f);
        CHECK(res.layer[0] == f.samples[0].layer && res.layer[1] == f.samples[1].layer, "the layers are packed");
        check_tree(t, x, 20, 400, tl, "two layers", true);
        x.put(5, 51, 2.0f);
        CHECK(fold(t.r, x, f) && f.nsamples == 1, "one layer twice is one sample: %u", f.nsamples);
        check_tree(t, x, 20, 401, tl, "one layer", true);
        bool listed = false;
        for (const WordRef& r : detail::word_list(t.r)) listed = listed || (r.stage == 0 && r.block == 5 && r.word == 50);
        CHECK(listed, "the layer's word is among the words the draw is read by (the cache's key)");
        // (a layer made of anything but the draw's words is not guessed)
        for (int k = 0; k < 3; k++) {
            Tree v;
            const uint32_t sv = v.texture(2, 0x20, rs::UvForm::kIdentity);
            v.r.samples[sv].lanes = 3, v.r.samples[sv].coord[2] = k == 0 ? v.vert(10, 0) : k == 1 ? v.derived(3, 0) : v.op(Op::kSelect, v.derived(3, 1), v.lit(1.0f), v.lit(2.0f));
            v.roots(v.samp(sv, 0), v.samp(sv, 1), v.samp(sv, 2));
            CHECK(!fold(v.r, w, f) && f.why == kFbLayer, "a layer from %s: %s", k == 0 ? "a vertex attribute" : k == 1 ? "a varying" : "a per-pixel select", why_text(f.why));
            check_tree(v, w, 1, 402, tl, "a layer that is not a word");
        }
        Tree z;   // (three components where lanes says two, and the reverse)
        const uint32_t sz = z.texture(2, 0x20, rs::UvForm::kIdentity);
        z.r.samples[sz].lanes = 3;
        z.roots(z.samp(sz, 0), z.samp(sz, 1), z.samp(sz, 2));
        CHECK(!fold(z.r, w, f) && f.why == kFbSampleShape, "three lanes and no layer: %s", why_text(f.why));
    }
    {   // (the hit: the texel function gets the layer)
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kIdentity);
        t.r.samples[s].lanes = 3, t.r.samples[s].coord[2] = t.cst(5, 50);
        t.roots(t.samp(s, 0), t.samp(s, 1), t.samp(s, 2));
        Words x;
        x.put(5, 50, 5.0f);
        Folded f;
        CHECK(fold(t.r, x, f), "a layered texture alone");
        float seen_layer = -1.0f, out[3] = {};
        const auto texel = [&](uint32_t, float, float, float layer, uint32_t) { return seen_layer = layer, 0.5f; };
        CHECK(hit_one(f, 9, texel, out) && seen_layer == 5.0f && out[0] == 0.5f, "the texel function is given the layer: %g", static_cast<double>(seen_layer));
    }
}

/// A hit on the first triangle of a draw of invented memory (indices of 16 bits, the one coordinate stream RG16F every texture of the residual reads): the residual's colour,
/// the textures in the bindless slots slot0, slot0 + 1, ...
template <class Texel>
static bool hit_one(const Folded& f, uint32_t slot0, Texel&& texel, float out[3]) {
    using namespace rt_hitrec;
    const Resid res = pack(f);
    std::vector<uint32_t> mem(64, 0);
    const uint64_t base = 0x20000, ia = base, va = base + 32;
    mem[0] = 0u | 1u << 16, mem[1] = 2u | 0u << 16, mem[2] = 1u | 2u << 16;   // (two triangles of 16-bit indices: the words of the indices end by the range, rt_hitrec_math.h)
    const auto half = [](float v) { return v == 0.0f ? 0u : 0x3c00u; };
    for (uint32_t i = 0; i < 3; i++) mem[(va - base) / 4 + i] = half(i == 1 ? 1.0f : 0.0f) | half(i == 2 ? 1.0f : 0.0f) << 16;
    Inputs in;
    in.cls = kStatic, in.index_address = ia, in.index_unit = 2, in.count = 6, in.vertex_address = va, in.vertex_bytes = 12, in.stride = 4, in.format = kRG16F;
    in.has_uv = true, in.has_colour = true, in.slot = 7;
    in.recipe.state = kRExact, in.recipe.resid = 0, in.recipe.nsamples = f.nsamples, in.recipe.nstreams = f.nstreams;
    in.recipe.stream[0] = {va, 12, 4, 0, kRG16F};
    for (uint32_t s = 0; s < f.nsamples; s++) in.recipe.slot[s] = slot0 + s;
    const Rec r = make(in);
    const auto read = [&](uint64_t a) { return mem[(a - base) / 4]; };
    return has_residual(r) && hit_recipe(r, res, 0, 0.25f, 0.25f, read, texel, out);
}

/// An unlit program's colour as the fold takes it: the emission analysis's tree (a texture times a draw's tint at a coordinate the vertex stage makes) with the
/// samples' coordinates classified by rt_roles_spirv.h's coordinate_forms, as rt_recipe_unlit.h's find does after the analysis
static void unlit(Tally& tl) {
    Words w;
    {
        Tree t;
        const uint32_t u = t.vert(8, 0), v = t.vert(8, 1);   // (the varying 9, from attribute 8)
        rs::Sample sm;
        sm.cbuf = 2, sm.offset = 0x20, sm.coord[0] = u, sm.coord[1] = v;
        t.r.samples.push_back(sm);
        const auto sample = [&](uint32_t c) {
            rs::Node n;
            n.kind = Kind::kSample, n.word = 0, n.comp = static_cast<uint8_t>(c);
            return t.add(n);
        };
        t.roots(t.op(Op::kMul, sample(0), t.cst(5, 32)), t.op(Op::kMul, sample(1), t.cst(5, 33)), t.op(Op::kMul, sample(2), t.cst(5, 34)));
        const std::vector<uint32_t> used = rt_recipe_unlit::samples_of(t.r, t.r.albedo);
        CHECK(used.size() == 1 && used[0] == 0, "the unlit tree reads one sample");
        CHECK(rs::coordinate_forms(t.r, used) == rs::Reason::kFound && t.r.uv.size() == 1 && t.r.uv[0].kind == rs::UvForm::kIdentity && t.r.uv[0].attr == 8, "the coordinate is attribute 8 as it is");
        t.r.channels_known = true;
        Words x;
        x.put(5, 32, 1.0f), x.put(5, 33, 0.5f), x.put(5, 34, 0.25f);
        Folded f;
        CHECK(fold(t.r, x, f) && !f.approx && f.nsamples == 1 && f.nstreams == 1 && f.channels_known, "an unlit texture times a tint: %s", why_text(f.why));
        check_tree(t, x, 20, 500, tl, "unlit: texture x tint", true);
        // (the same with a fog factor of the fragment position: the neutral value, approximate)
        const uint32_t fog = t.op(Op::kExp2, t.op(Op::kMul, t.fragcoord(2), t.lit(-3.0f)));
        const uint32_t foggy[3] = {t.op(Op::kMul, t.r.albedo[0], fog), t.op(Op::kMul, t.r.albedo[1], fog), t.op(Op::kMul, t.r.albedo[2], fog)};
        t.roots(foggy[0], foggy[1], foggy[2]);
        CHECK(fold(t.r, x, f) && f.approx && (f.pixel_kinds & kPxFragCoord) && f.nsamples == 1, "an unlit texture with a fog of the fragment position is approximate: %s", why_text(f.why));
        check_tree(t, x, 20, 501, tl, "unlit: fog", true, true);
    }
    {   // (an unlit colour with no texture or attribute at all: constants alone fold to a residual; a program with only a screen buffer has no material)
        Tree t;
        rs::Sample sm;
        sm.cbuf = 2, sm.offset = 0x20, sm.coord[0] = t.fragcoord(0), sm.coord[1] = t.fragcoord(1);
        t.r.samples.push_back(sm);
        rs::Node n;
        n.kind = Kind::kSample, n.word = 0, n.comp = 0;
        const uint32_t smp = t.add(n);
        t.roots(smp, smp, smp);
        CHECK(rs::coordinate_forms(t.r, rt_recipe_unlit::samples_of(t.r, t.r.albedo)) == rs::Reason::kFound && t.r.uv[0].kind == rs::UvForm::kComputed, "a screen coordinate");
        Folded f;
        CHECK(!fold(t.r, w, f) && f.why == kFbNoMaterial, "a screen buffer alone has no material: %s", why_text(f.why));
    }
    CHECK((rt_hitrec::rflags_of(rt_hitrec::kRApprox, 0, false, false, true) & rt_hitrec::kRUnlit) && !(rt_hitrec::rflags_of(rt_hitrec::kRApprox, 0, false, false) & rt_hitrec::kRUnlit) &&
              rt_hitrec::kRUnlit == 64,
          "the record's unlit flag");
}

int main() {
    Tally tl;
    shapes(tl);
    more_ops(tl);
    budget(tl);
    layers(tl);
    unlit(tl);
    std::mt19937 g(12345);
    Tally fz;
    for (int i = 0; i < 6000; i++) {
        const Tree t = random_tree(g, true);
        Words w;
        w.salt = g();
        for (uint32_t k = 0; k < 10; k++) {   // (the words: mostly 0 and 1, as the draws' switches are)
            const uint32_t d = g() % 4;
            w.put(5, k, d == 0 ? 0.0f : d == 1 ? 1.0f : static_cast<float>(g() % 2000) / 1000.0f);
        }
        check_tree(t, w, 8, g(), fz, "fuzz");
        if (failures > 20) break;
    }
    std::printf("fuzz: %ld folded (%ld exact, %ld approximate), %ld refused; %ld exact values compared with the whole tree (%ld left out as not finite); most ops %ld\n", fz.folded, fz.exact,
                fz.approx, fz.refused, fz.compared, fz.skipped, fz.max_ops);
    for (const auto& r : fz.why) std::printf("  refused: %ld x %s\n", r.second, why_text(r.first));
    CHECK(fz.exact > 300 && fz.approx > 100 && fz.refused > 100, "the fuzz covers exact, approximate and refused");
    CHECK(fz.compared > 3000, "enough exact values compared");

    // the op table: every op code the evaluator knows is one the analyser's table maps to (or the fold makes itself), and the layout
    for (uint32_t op = gl::RR_ADD; op <= gl::RR_LAST; op++) CHECK(detail::op_arity(op) >= 1 && detail::op_arity(op) <= 3, "op %u arity", op);
    CHECK(gl::rr_op(gl::RR_LERP, 2.0f, 4.0f, 0.25f) == 2.5f && gl::rr_op(gl::RR_CLAMP, 1.5f, 0, 0) == 1.0f && gl::rr_op(gl::RR_CLAMP, -1.0f, 0, 0) == 0.0f, "lerp and clamp");
    CHECK(gl::rr_op(gl::RR_SELECT, 0.0f, 1.0f, 2.0f) == 2.0f && gl::rr_op(gl::RR_SELECT, 3.0f, 1.0f, 2.0f) == 1.0f && gl::rr_op(0, 1, 2, 3) == 0.0f && gl::rr_op(200, 1, 2, 3) == 0.0f, "select, unknown ops");
    CHECK(gl::rr_min(NAN, 1.0f) == 1.0f && gl::rr_max(2.0f, NAN) == 2.0f, "NaN rules");
    // a program with an out-of-range operand reads 0 rather than past its registers
    {
        gl::uvec2 ops[gl::RR_MAX_OPS];
        ops[0].x = gl::RR_LIT, ops[0].y = detail::as_bits(5.0f);
        ops[1].x = gl::RR_ADD | 7u << 8 | 9u << 16;   // (registers 7 and 9 are not below op 1)
        float smp[24] = {}, vtx[16] = {};
        const gl::vec3 c = gl::rr_run(ops, 2, 0u | 1u << 8 | 200u << 16, smp, vtx);
        CHECK(c.x == 5.0f && c.y == 0.0f && c.z == 0.0f, "operand guards: %g %g %g", static_cast<double>(c.x), static_cast<double>(c.y), static_cast<double>(c.z));
    }

    // ---- the record and a hit, end to end: a vertex colour times a texture at the coordinate through a matrix
    {
        using namespace rt_hitrec;
        Tree t;
        const uint32_t s = t.texture(2, 0x20, rs::UvForm::kAffine, 8, 0);
        t.roots(t.op(Op::kMul, t.vert(12, 0), t.samp(s, 0)), t.op(Op::kMul, t.vert(12, 1), t.samp(s, 1)), t.op(Op::kMul, t.vert(12, 2), t.samp(s, 2)));
        Words w;
        const float mat[6] = {2.0f, 0.0f, 0.0f, 3.0f, 0.25f, -0.5f};
        for (int k = 0; k < 6; k++) w.put(105, static_cast<uint32_t>(k), mat[k]);   // (the vertex stage's words: block 5 + the test's salt of 100)
        Folded f;
        CHECK(fold(t.r, w, f), "end to end: %s", why_text(f.why));
        CHECK(f.samples[0].m[0] == 2.0f && f.samples[0].m[3] == 3.0f && f.samples[0].m[4] == 0.25f && f.samples[0].m[5] == -0.5f, "the matrix from the vertex stage's words");
        const Resid res = pack(f);
        CHECK(sizeof(Rec) == 208 && sizeof(Resid) == 1200, "sizes");
        // memory: indices (16-bit), the coordinate stream (RG16F, stride 8: two bytes of padding after it... the colour at 4), the colour stream (RGBA8 in the same buffer)
        std::vector<uint32_t> mem(256, 0);
        const uint64_t base = 0x10000;
        const auto put16 = [&](uint64_t addr, uint32_t v) {
            uint32_t& word = mem[(addr - base) / 4];
            const uint32_t sh = static_cast<uint32_t>(addr & 3u) * 8u;
            word = (word & ~(0xffffu << sh)) | (v & 0xffffu) << sh;
        };
        const uint64_t ia = base, va = base + 64;   // (indices at 0, vertices at 64: 3 vertices of stride 8: coordinate RG16F then colour RGBA8)
        for (uint32_t i = 0; i < 6; i++) put16(ia + 2 * i, i % 3);   // (two triangles, so that the words of the indices end by the range, rt_hitrec_math.h)
        const float us[3] = {0.0f, 1.0f, 0.0f}, vs[3] = {0.0f, 0.0f, 1.0f};
        const auto half = [](float x) { return x == 0.0f ? 0u : x == 1.0f ? 0x3c00u : 0x3800u; };
        const uint32_t colours[3] = {0xff0000ffu, 0xff00ff00u, 0xffff0000u};
        for (uint32_t i = 0; i < 3; i++) {
            mem[(va - base) / 4 + 2 * i] = half(us[i]) | half(vs[i]) << 16;
            mem[(va - base) / 4 + 2 * i + 1] = colours[i];
        }
        Inputs in;
        in.cls = kStatic, in.index_address = ia, in.index_unit = 2, in.count = 6, in.vertex_address = va, in.vertex_bytes = 24, in.stride = 8, in.offset = 0, in.format = kRG16F;
        in.has_uv = true, in.has_colour = true, in.slot = 7;
        in.recipe.state = f.approx ? kRApprox : kRExact, in.recipe.resid = 3, in.recipe.nsamples = f.nsamples, in.recipe.nstreams = f.nstreams;
        for (uint32_t k = 0; k < f.nstreams; k++) {   // (the stream of attribute 8 is the coordinate's, 12 the colour: 4 bytes in)
            const uint32_t loc = f.stream_loc[k];
            in.recipe.stream[k].address = va, in.recipe.stream[k].bytes = 24, in.recipe.stream[k].stride = 8;
            in.recipe.stream[k].offset = loc == 8 ? 0 : 4, in.recipe.stream[k].format = loc == 8 ? kRG16F : kRGBA8;
        }
        in.recipe.slot[0] = 9;
        const Rec r = make(in);
        CHECK(has_residual(r) && rstate_of(r) == kRExact && r.resid == 3 && r.rslot[0] == 9, "the record's recipe: state %u", rstate_of(r));
        float out[3] = {};
        const auto read = [&](uint64_t a) { return mem[(a - base) / 4]; };
        const auto texel = [](uint32_t slot, float u, float v, float, uint32_t c) { return slot == 9 ? std::fmod(std::fabs(u) * 0.5f + std::fabs(v) * 0.25f + 0.125f * static_cast<float>(c), 1.0f) : 0.0f; };
        const float b1 = 0.25f, b2 = 0.5f, w0 = 1.0f - b1 - b2;
        CHECK(hit_recipe(r, res, 0, b1, b2, read, texel, out), "a hit");
        const float u = w0 * 0.0f + b1 * 1.0f + b2 * 0.0f, v = w0 * 0.0f + b1 * 0.0f + b2 * 1.0f;
        const float tu = mat[0] * u + mat[2] * v + mat[4], tv = mat[1] * u + mat[3] * v + mat[5];
        for (uint32_t c = 0; c < 3; c++) {
            float colour = 0.0f;
            for (uint32_t k = 0; k < 3; k++) colour += (k == 0 ? w0 : k == 1 ? b1 : b2) * (static_cast<float>((colours[k] >> (8 * c)) & 255u) / 255.0f);
            const float want = colour * texel(9, tu, tv, 0.0f, c);
            CHECK(close(out[c], want), "hit channel %u: %g, expected %g", c, static_cast<double>(out[c]), static_cast<double>(want));
        }
        CHECK(hit_recipe(r, res, 1, b1, b2, read, texel, out) && !hit_recipe(r, res, 2, b1, b2, read, texel, out), "a triangle past the draw's");
        // a stream that cannot be read: the state falls back and says which; so for a slot
        Inputs bad = in;
        bad.recipe.stream[0].format = 0x99;
        const Rec rb = make(bad);
        CHECK(rstate_of(rb) == kRFallback && rwhy_of(rb) == rt_hitrec::kPlStream && !has_residual(rb), "a stream of a format the record cannot read");
        bad = in, bad.recipe.slot[0] = kNoSlot;
        const Rec rs2 = make(bad);
        CHECK(rstate_of(rs2) == kRFallback && rwhy_of(rs2) == rt_hitrec::kPlSlot, "a texture with no slot");
        bad = in, bad.recipe.stream[0].bytes = 4;   // (too short for the three vertices)
        CHECK(rstate_of(make(bad)) == kRFallback, "a stream too short");
        bad = in, bad.recipe.state = kRRefused, bad.recipe.why = 9;
        const Rec rr = make(bad);
        CHECK(rstate_of(rr) == kRRefused && rwhy_of(rr) == 9 && !has_residual(rr) && rr.resid == kNoResid, "a refused program's record");
        bad = in, bad.has_uv = false;
        CHECK(kind_of(make(bad)) == kKindNone && rstate_of(make(bad)) == kRNone, "a draw with no coordinate has no recipe");
        // the alpha test is recorded beside, whatever the state
        bad = in, bad.recipe.alpha = true, bad.recipe.alpha_chan = 3, bad.recipe.alpha_cmp = gl::RR_LT, bad.recipe.alpha_ref = 0.5f, bad.recipe.alpha_desc = 2u << 16 | 0x40, bad.recipe.alpha_slot = 4;
        const Rec ra = make(bad);
        CHECK((ra.rflags & kRAlpha) && ra.alpha_slot == 4 && (ra.alpha_info & 3u) == 3 && ((ra.alpha_info >> 4) & 63u) == gl::RR_LT && (ra.alpha_info >> 16) == 1 && ra.alpha_ref == 0.5f &&
                  ra.alpha_desc == (2u << 16 | 0x40),
              "the alpha test in the record");
    }
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    // layout, for tests/test_rt_recipe.py: the C++ offsets against the shader's std430 struct
    using rt_hitrec::Rec;
    using rt_hitrec::Resid;
    std::printf("size Rec %zu Resid %zu\n", sizeof(Rec), sizeof(Resid));
#define OFF(T, m) std::printf("offset %s.%s %zu\n", #T, #m, offsetof(T, m))
    OFF(Rec, resid), OFF(Rec, rflags), OFF(Rec, sfmt), OFF(Rec, s_addr), OFF(Rec, s_stride), OFF(Rec, s_count), OFF(Rec, rslot), OFF(Rec, rslot45), OFF(Rec, alpha_slot), OFF(Rec, alpha_info), OFF(Rec, alpha_ref),
        OFF(Rec, alpha_desc), OFF(Resid, op), OFF(Resid, meta), OFF(Resid, smeta), OFF(Resid, m), OFF(Resid, layer);
    std::printf("ops RR_LIT %u RR_LAST %u RR_MAX_OPS %u\n", gl::RR_LIT, gl::RR_LAST, gl::RR_MAX_OPS);
    std::printf("ok\n");
    return 0;
}
