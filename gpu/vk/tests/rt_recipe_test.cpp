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
    float smp[16] = {}, vtx[16] = {};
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
    gl::uvec2 ops[24];
    for (uint32_t k = 0; k < 24; k++) ops[k].x = f.op[k][0], ops[k].y = f.op[k][1];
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
        if (f.why == kFbOp || f.why == kFbSampleShape || f.why == kFbInstanced || f.why == kFbCoordinate || f.why == kFbUnknown || f.why == kFbTable) {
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
    // a tree too big: 30 distinct textures' sums (more than 24 ops and more than 4 samples)
    {
        Tree t;
        uint32_t sum = rs::kNone;
        for (uint32_t i = 0; i < 6; i++) {
            const uint32_t s = t.texture(2, 0x20 + 8 * i, rs::UvForm::kIdentity, 8);
            sum = sum == rs::kNone ? t.samp(s, 0) : t.op(Op::kAdd, sum, t.samp(s, 0));
        }
        t.roots(sum, sum, sum);
        Folded f;
        CHECK(!fold(t.r, w, f) && f.why == kFbSamples, "six textures: %s", why_text(f.why));
        check_tree(t, w, 1, 8, tl, "six textures");
        Tree u;
        const uint32_t s = u.texture(2, 0x20, rs::UvForm::kIdentity);
        uint32_t x = u.samp(s, 0);
        for (uint32_t i = 0; i < 30; i++) x = u.op(Op::kAdd, x, u.op(Op::kMul, u.cst(5, 100 + i), u.samp(s, i & 3)));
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

int main() {
    Tally tl;
    shapes(tl);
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
        gl::uvec2 ops[24];
        ops[0].x = gl::RR_LIT, ops[0].y = detail::as_bits(5.0f);
        ops[1].x = gl::RR_ADD | 7u << 8 | 9u << 16;   // (registers 7 and 9 are not below op 1)
        float smp[16] = {}, vtx[16] = {};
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
        CHECK(sizeof(Rec) == 208 && sizeof(Resid) == 304, "sizes");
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
        const auto texel = [](uint32_t slot, float u, float v, uint32_t c) { return slot == 9 ? std::fmod(std::fabs(u) * 0.5f + std::fabs(v) * 0.25f + 0.125f * static_cast<float>(c), 1.0f) : 0.0f; };
        const float b1 = 0.25f, b2 = 0.5f, w0 = 1.0f - b1 - b2;
        CHECK(hit_recipe(r, res, 0, b1, b2, read, texel, out), "a hit");
        const float u = w0 * 0.0f + b1 * 1.0f + b2 * 0.0f, v = w0 * 0.0f + b1 * 0.0f + b2 * 1.0f;
        const float tu = mat[0] * u + mat[2] * v + mat[4], tv = mat[1] * u + mat[3] * v + mat[5];
        for (uint32_t c = 0; c < 3; c++) {
            float colour = 0.0f;
            for (uint32_t k = 0; k < 3; k++) colour += (k == 0 ? w0 : k == 1 ? b1 : b2) * (static_cast<float>((colours[k] >> (8 * c)) & 255u) / 255.0f);
            const float want = colour * texel(9, tu, tv, c);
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
    OFF(Rec, resid), OFF(Rec, rflags), OFF(Rec, sfmt), OFF(Rec, s_addr), OFF(Rec, s_stride), OFF(Rec, s_count), OFF(Rec, rslot), OFF(Rec, alpha_slot), OFF(Rec, alpha_info), OFF(Rec, alpha_ref),
        OFF(Rec, alpha_desc), OFF(Resid, op), OFF(Resid, meta), OFF(Resid, smeta), OFF(Resid, m);
    std::printf("ops RR_LIT %u RR_LAST %u RR_MAX_OPS %u\n", gl::RR_LIT, gl::RR_LAST, gl::RR_MAX_OPS);
    std::printf("ok\n");
    return 0;
}
