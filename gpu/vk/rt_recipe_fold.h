// SPDX-License-Identifier: GPL-3.0-or-later
// The base colour of a lit program, specialised to one draw (docs/ray-tracing.md, Textured hits, "The recipe at a hit"). rt_roles_spirv.h reads a lit fragment
// program's base colour as an exact tree (Roles); this folds that tree with the words a draw's constant blocks hold into a residual: a flat array of at most
// kMaxOps ops (shaders/rt_recipe_eval.glsl's table, the very text the hit shader runs) whose leaves are literals, samples of at most kMaxSamples textures and
// vertex attribute channels. Nothing of Vulkan here, so the test and the census run it on their own.
//
// The fold. A node is evaluated as far as the words decide it: a constant is a literal, an op on literals is the literal it gives, `x * 0` is 0 and `x * 1` is
// x, a select on a known condition is its arm (the arm the draw's words switch off is not even looked at: the rim and wet gates), `x - x` is 0, `a + t * (b - a)`
// is a lerp and `min(max(x, 0), 1)` a clamp. What is left has three kinds of leaf: material (a sample at a coordinate the vertex stage makes, a vertex
// attribute), known, and per-pixel (a screen-space sample, the fragment position, a normal or view vector the vertex stage derives, a derivative). A subtree of
// per-pixel leaves alone is replaced, as a whole, by the neutral value of the place it stands in (a factor of a product: 1, the weight of a lerp, a term of a sum
// and a select's condition: 0, the operand of a min: 1; the rim's weight, the wet blend: 0, a light mask: 1) and the result is flagged approximate. A
// per-pixel leaf in a place that no material shares is not guessed at: the draw has no residual (kFbNoMaterial). Whatever the evaluator does not handle (an op,
// a gather, a sample's array layer that is not one of the draw's words, a coordinate an instance record makes, more than the limits) is refused with its reason and the draw keeps
// today's picture. A sample of an array texture (a third coordinate, the layer) is a leaf like another: its layer is a literal of the draw's words, kept with the sample.
// What an approximate residual was made of is kept as PixelKind bits (Folded::pixel_kinds), which the log tells.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <vector>

#include "rt_hitrec_math.h"
#include "rt_recipe_shim.h"
#include "rt_roles_spirv.h"

namespace rt_recipe {

namespace rs = rt_roles_spirv;

constexpr uint32_t kMaxOps = gl::RR_MAX_OPS, kMaxSamples = 6, kMaxStreams = 4, kMaxDepth = 1200;

/// What a per-pixel subtree is made of (Folded::pixel_kinds: the kinds of the subtrees an approximate residual has a neutral value for)
enum PixelKind : uint16_t {
    kPxVarying = 1,    // (a normal, a view vector or a position the vertex stage derives: a varying that is not one attribute)
    kPxFragCoord = 2,  // (the fragment's position)
    kPxFront = 4,      // (the front-facing flag)
    kPxScreen = 8,     // (a texture sampled at a coordinate the fragment stage makes: a screen-space buffer)
    kPxTexSize = 16,   // (a texture's size or level of detail)
    kPxOther = 32,     // (a storage read, the instance or vertex index, a subgroup value)
    kPxDeriv = 64,     // (a screen-space derivative)
    kPxTable = 128     // (a table of the draw's words read at a per-pixel index)
};
inline const char* pixel_kind_name(uint32_t bit) {
    switch (bit) {
    case kPxVarying: return "varying (normal/view/position)";
    case kPxFragCoord: return "fragment position";
    case kPxFront: return "front facing";
    case kPxScreen: return "screen-space sample";
    case kPxTexSize: return "texture size or level";
    case kPxOther: return "storage/instance index/subgroup";
    case kPxDeriv: return "derivative";
    case kPxTable: return "per-pixel table index";
    default: return "?";
    }
}

/// The limits of a residual (the table entry's: Folded and the hit shader are made for kMaxOps, kMaxSamples, kMaxStreams; the census asks with larger ones to measure)
struct Limits {
    uint32_t ops = kMaxOps, samples = kMaxSamples, streams = kMaxStreams;
};
constexpr uint32_t kCapOps = 255, kCapSamples = 8, kCapStreams = 8;   // (what the census asks a fold for at most: the ops are kept as made, the samples and streams in arrays of these)

/// Why a draw has no residual. 1 to 22 are rt_roles_spirv::Reason (the analyser refused the program); the others are the fold's (32 and up: it understood
/// the program and not this draw) and the scene's (48 and up: the residual is made and a hit cannot use it)
enum Why : uint32_t {
    kFbOps = 32,      // (more than kMaxOps ops left)
    kFbSamples,       // (more than kMaxSamples textures left)
    kFbStreams,       // (more than kMaxStreams vertex attributes left)
    kFbOp,            // (an op the evaluator has no op for, on a value that is not known: detail = its number)
    kFbSampleShape,   // (a gather, a coordinate of other than two or three components, or three where the third is not a layer: not seen)
    kFbInstanced,     // (a coordinate the instance's record makes)
    kFbCoordinate,    // (a coordinate that is not a vertex attribute through a matrix: unknown to the analyser)
    kFbNoMaterial,    // (a colour no material leaf is left in: only per-pixel terms, or none at all)
    kFbUnknown,       // (an arm of the tree that was not lifted, and the words do not decide against it)
    kFbTable,         // (a table read at an index that is not known)
    kFbMatrix,        // (a coordinate matrix that is not finite or not of a size a texture is tiled by)
    kFbDepth,         // (a tree deeper than the fold goes)
    kFbLayer,         // (a sample's array layer that is not one of the draw's words: made per pixel, per vertex or approximate)
    kFbCount,
    kPlNoAnalysis = 48,   // (the program's SPIR-V is not at hand: translated in an earlier run's cache that is compressed, or not noted when made)
    kPlPending,           // (the program waits its turn for the analysis, which takes a share of each frame)
    kPlTableFull,         // (the residuals' table is full of this frame's)
    kPlNoUv,              // (the draw has no coordinate stream the record can read: today's record's reason)
    kPlStream,            // (an attribute the residual reads is not in a stream the record can read: format, or another buffer than the coordinate's)
    kPlSlot,              // (a texture of the residual cannot be borrowed into the bindless table)
    kPlNoTexture,         // (a sample's texture handle names no texture)
    kPlStale,             // (the geometry's last lit draw is older than its residual's table entry: the entry went to another, until the next lit draw makes it again)
    kPlCount
};
static_assert(rt_hitrec::kPlStream == kPlStream && rt_hitrec::kPlSlot == kPlSlot, "rt_hitrec_math.h's reasons are this enum's");
inline const char* why_text(uint32_t w) {
    static const char* const fb[] = {"more than 24 ops left", "more than 4 textures left", "more than 4 vertex attributes left", "an op the evaluator has no op for",
                                     "a gather, or a sample with three coordinates", "a coordinate made by the instance's record",
                                     "a coordinate that is not an attribute through a matrix", "no material leaf left", "an arm that was not lifted", "a table read at an unknown index",
                                     "a coordinate matrix out of range", "a tree too deep", "an array layer that is not a draw's word"};
    static const char* const pl[] = {"the program's SPIR-V is not at hand", "the analysis is waiting its turn", "the residuals' table is full", "no coordinate stream of the draw",
                                     "an attribute the record cannot read", "a texture the table cannot borrow", "a texture handle that names no texture",
                                     "the residual's table entry went to another"};
    if (w == 0) return "none";
    if (w < 32) return rs::reason_text(static_cast<rs::Reason>(w));
    if (w >= kFbOps && w < kFbCount) return fb[w - kFbOps];
    if (w >= kPlNoAnalysis && w < kPlCount) return pl[w - kPlNoAnalysis];
    return "?";
}

/// Where a word is read: the fragment stage's constant blocks, or the vertex stage's (a coordinate's matrix is the vertex stage's)
struct WordRef {
    uint8_t stage = 0;     // (0 fragment, 1 vertex)
    uint16_t block = 0, word = 0;
    bool operator<(const WordRef& o) const { return std::array<uint32_t, 3>{stage, block, word} < std::array<uint32_t, 3>{o.stage, o.block, o.word}; }
    bool operator==(const WordRef& o) const { return stage == o.stage && block == o.block && word == o.word; }
};
struct WordSource {
    virtual ~WordSource() = default;
    /// The 4-byte word `word` (index) of constant block `block` of the stage
    virtual uint32_t frag(uint32_t block, uint32_t word) const = 0;
    virtual uint32_t vert(uint32_t block, uint32_t word) const = 0;
};

/// A texture the residual samples
struct SampleUse {
    uint32_t cbuf = 0, offset = 0;   // (the descriptor: the texture's handle is the word at constant block cbuf + offset)
    uint32_t stream = 0;             // (the index in Folded::stream_loc of the attribute its coordinate is)
    float m[6] = {1, 0, 0, 1, 0, 0};
    float layer = 0.0f;              // (the array layer: a word of the draw, as the sampler takes it: rounded to the nearest, clamped to the view's layers)
};
/// A table word the fold read at an index it made from the draw's words (the cache's key does not name it)
struct DynRead {
    uint32_t block = 0, word = 0, value = 0;
};
/// What the fold makes
struct Folded {
    uint32_t why = 0;                      // (0: a residual was made; else a Why)
    uint32_t detail = 0;                   // (the op or the node the fold stopped at)
    bool approx = false;                   // (a per-pixel subtree was replaced by its neutral value)
    bool channel_approx[3] = {false, false, false};   // (... in this channel's tree)
    uint32_t pixel_kinds = 0;              // (PixelKind bits: what the replaced subtrees were made of)
    bool channels_known = false;           // (the three channels are in r, g, b order by the analyser's proof, else its guess)
    uint32_t n = 0, outs = 0;              // (ops, and the three channels' registers, 8 bits each)
    std::vector<std::array<uint32_t, 2>> op;   // (the n ops, as the table has them: word 0 and the literal's bits)
    uint32_t nsamples = 0, nstreams = 0;
    SampleUse samples[kCapSamples];
    uint32_t stream_loc[kCapStreams] = {};
    // the discard's compare, as the recipe names it (rt_roles_spirv.h's alpha_*): the texture, its channel, the comparison (an RR_LT .. RR_NE) and the value
    // it is compared with once the words are in (NaN: not known)
    bool alpha = false;
    uint32_t alpha_cbuf = 0, alpha_offset = 0, alpha_chan = 0, alpha_cmp = 0;
    float alpha_ref = 0.0f;
    std::vector<DynRead> dyn;
    uint32_t lowered = 0;                  // (nodes the fold looked at: the cost)
};

namespace detail {

inline float as_float(uint32_t b) { return rs::detail::as_float(b); }
inline uint32_t as_bits(float f) { return rs::detail::as_bits(f); }

/// An expression of the residual
struct Ex {
    uint8_t op = 0;          // (gl::RR_*; 0: a per-pixel leaf, which is never emitted)
    uint8_t chan = 0;
    uint16_t approx = 0;     // (0: exact; else the PixelKind bits of the subtrees this expression has a neutral value for)
    uint16_t pix = 0;        // (a per-pixel leaf: the PixelKind bits of what it is made of)
    bool material = false, known = false;
    uint16_t idx = 0;        // (RR_SAMPLE: the analyser's sample; RR_VERT: the attribute's location)
    float val = 0.0f;        // (known)
    uint32_t a = rs::kNone, b = rs::kNone, c = rs::kNone;
    uint32_t base = rs::kNone;   // (the expression this is, apart from the flag: a copy that is flagged approximate has its original's)
    bool pixel() const { return op == 0; }
};

inline uint32_t op_arity(uint32_t op) {
    using namespace gl;
    switch (op) {
    case RR_FMA: case RR_SELECT: case RR_LERP: return 3;
    case RR_NEG: case RR_ABS: case RR_SQRT: case RR_RSQRT: case RR_EXP2: case RR_LOG2: case RR_RCP: case RR_FLOOR: case RR_FRACT: case RR_CLAMP: case RR_NOT: case RR_CEIL:
    case RR_SIN: case RR_COS: case RR_TRUNC: case RR_ROUNDEVEN: case RR_ISNAN: return 1;
    default: return 2;
    }
}
/// The evaluator's op for an analyser op (0: none). A comparison's `bits` (rt_roles_lift.h's apply): 0 as C compares floats, 3 unordered (true on NaN), 4 ordered not-equal;
/// 1 and 2 compare words (integers), which have no op, nor do the integer ops
inline uint32_t map_op(rs::Op o, uint8_t bits) {
    using namespace gl;
    if (o >= rs::Op::kLt && o <= rs::Op::kNe && bits) {
        if (bits == 4) return o == rs::Op::kNe ? RR_NEO : 0;
        if (bits != 3) return 0;
        switch (o) {
        case rs::Op::kLt: return RR_LTU;
        case rs::Op::kLe: return RR_LEU;
        case rs::Op::kGt: return RR_GTU;
        case rs::Op::kGe: return RR_GEU;
        case rs::Op::kEq: return RR_EQU;
        default: return RR_NE;   // (unordered not-equal is C's !=)
        }
    }
    switch (o) {
    case rs::Op::kAdd: return RR_ADD;
    case rs::Op::kSub: return RR_SUB;
    case rs::Op::kMul: return RR_MUL;
    case rs::Op::kDiv: return RR_DIV;
    case rs::Op::kRcp: return RR_RCP;
    case rs::Op::kFma: return RR_FMA;
    case rs::Op::kMin: return RR_MIN;
    case rs::Op::kMax: return RR_MAX;
    case rs::Op::kNeg: return RR_NEG;
    case rs::Op::kAbs: return RR_ABS;
    case rs::Op::kSqrt: return RR_SQRT;
    case rs::Op::kRsqrt: return RR_RSQRT;
    case rs::Op::kExp2: return RR_EXP2;
    case rs::Op::kLog2: return RR_LOG2;
    case rs::Op::kPow: return RR_POW;
    case rs::Op::kFloor: return RR_FLOOR;
    case rs::Op::kFract: return RR_FRACT;
    case rs::Op::kCeil: return RR_CEIL;
    case rs::Op::kSelect: return RR_SELECT;
    case rs::Op::kLt: return RR_LT;
    case rs::Op::kLe: return RR_LE;
    case rs::Op::kGt: return RR_GT;
    case rs::Op::kGe: return RR_GE;
    case rs::Op::kEq: return RR_EQ;
    case rs::Op::kNe: return RR_NE;
    case rs::Op::kAnd: return RR_AND;
    case rs::Op::kOr: return RR_OR;
    case rs::Op::kNot: return RR_NOT;
    case rs::Op::kIsNan: return RR_ISNAN;
    case rs::Op::kRoundEven: return RR_ROUNDEVEN;
    case rs::Op::kTrunc: return RR_TRUNC;
    case rs::Op::kSin: return RR_SIN;
    case rs::Op::kCos: return RR_COS;
    default: return 0;
    }
}
/// The value a per-pixel subtree is given in the place it stands in: operand `i` of op `o`
inline float neutral_of(rs::Op o, int i) {
    switch (o) {
    case rs::Op::kMul: case rs::Op::kMin: case rs::Op::kPow: return 1.0f;
    case rs::Op::kDiv: return i == 1 ? 1.0f : 0.0f;
    default: return 0.0f;   // (a term of a sum, a lerp's weight, a select's condition, a comparison's operand, a max's)
    }
}

class Lower {
public:
    Lower(const rs::Roles& r, const WordSource& w, Folded& out) : r_(r), w_(w), out_(out), memo_(r.nodes.size(), kUnset) {}

    uint32_t lower(uint32_t i) {
        if (failed() || i >= r_.nodes.size()) return fail(kFbUnknown, i);
        if (memo_[i] != kUnset) return memo_[i];
        if (depth_ >= kMaxDepth) return fail(kFbDepth, i);
        depth_++;
        out_.lowered++;
        const uint32_t e = node(i);
        depth_--;
        return memo_[i] = e;
    }
    bool failed() const { return out_.why != 0; }
    void clear_failure() { out_.why = 0, out_.detail = 0; }
    const Ex& at(uint32_t e) const { return ex_[e]; }
    const std::vector<Ex>& all() const { return ex_; }
    uint32_t literal(float v, uint16_t approx = 0) {
        Ex x;
        x.op = gl::RR_LIT, x.known = true, x.val = v, x.approx = approx;
        return put(x);
    }

    /// Operand `i` of an op as the op takes it: a per-pixel subtree is its place's neutral value
    uint32_t place(uint32_t e, rs::Op o, int i) { return ex_[e].pixel() ? literal(neutral_of(o, i), ex_[e].pix) : e; }

private:
    static constexpr uint32_t kUnset = 0xfffffffeu;
    const rs::Roles& r_;
    const WordSource& w_;
    Folded& out_;
    std::vector<uint32_t> memo_;
    std::vector<Ex> ex_;
    std::map<std::array<uint32_t, 8>, uint32_t> index_;
    uint32_t depth_ = 0;

    uint32_t fail(uint32_t why, uint32_t detail) {
        if (!out_.why) out_.why = why, out_.detail = detail;
        return rs::kNone;
    }
    uint32_t put(const Ex& x) {
        const std::array<uint32_t, 8> k = {static_cast<uint32_t>(x.op) | static_cast<uint32_t>(x.chan) << 8 | static_cast<uint32_t>(x.idx) << 16, x.a, x.b, x.c,
                                           as_bits(x.val), static_cast<uint32_t>(x.approx), x.pix, 0};
        const auto f = index_.find(k);
        if (f != index_.end()) return f->second;
        ex_.push_back(x);
        const uint32_t at = static_cast<uint32_t>(ex_.size() - 1);
        if (ex_[at].base == rs::kNone) ex_[at].base = at;
        return index_[k] = at;
    }
    uint32_t pixel_leaf(uint16_t kinds) {
        Ex x;   // (op 0)
        x.pix = kinds ? kinds : static_cast<uint16_t>(kPxOther);   // (a per-pixel leaf is never exact: its kind is never 0)
        return put(x);
    }
    bool is_lit(uint32_t e, float v) const { return ex_[e].known && ex_[e].val == v; }

    /// An op on operands that are not all known, simplified as far as it goes without changing a value, and emitted as an expression
    uint32_t make(uint32_t op, uint32_t a, uint32_t b = rs::kNone, uint32_t c = rs::kNone) {
        using namespace gl;
        const uint32_t ar = op_arity(op);
        if (ar < 3) c = rs::kNone;
        if (ar < 2) b = rs::kNone;
        if (ex_[a].known && (b == rs::kNone || ex_[b].known) && (c == rs::kNone || ex_[c].known)) {
            const uint16_t ap = static_cast<uint16_t>(ex_[a].approx | (b != rs::kNone ? ex_[b].approx : 0) | (c != rs::kNone ? ex_[c].approx : 0));
            return literal(rr_op(op, ex_[a].val, b != rs::kNone ? ex_[b].val : 0.0f, c != rs::kNone ? ex_[c].val : 0.0f), ap);
        }
        const auto same = [&](uint32_t x, uint32_t y) { return x != rs::kNone && y != rs::kNone && ex_[x].base == ex_[y].base; };
        const bool commutes = op == RR_ADD || op == RR_MUL || op == RR_MIN || op == RR_MAX;
        if (commutes && ((ex_[a].known && !ex_[b].known) || (!ex_[a].known == !ex_[b].known && a > b))) std::swap(a, b);
        const auto join = [&](std::initializer_list<uint32_t> es) {
            uint16_t ap = 0;
            for (const uint32_t e : es) ap = static_cast<uint16_t>(ap | (e != rs::kNone ? ex_[e].approx : 0));
            return ap;
        };
        const auto with = [&](uint32_t keep, std::initializer_list<uint32_t> dropped) {   // (an operand the op reduces to, its dropped neutral operands' approximation kept)
            const uint16_t kinds = join(dropped);
            if (!kinds) return keep;
            Ex x = ex_[keep];
            x.approx = static_cast<uint16_t>(x.approx | kinds);
            return put(x);
        };
        if (op == RR_MUL) {
            if (ex_[b].known && ex_[b].val == 0.0f) return literal(0.0f, ex_[b].approx);
            if (is_lit(b, 1.0f)) return with(a, {b});
        } else if (op == RR_ADD) {
            if (is_lit(b, 0.0f)) return with(a, {b});
            if (ex_[b].op == RR_NEG && same(ex_[b].a, a)) return literal(0.0f, join({a, b}));
            if (ex_[a].op == RR_NEG && same(ex_[a].a, b)) return literal(0.0f, join({a, b}));
            if (ex_[a].op == RR_NEG) return with(make(RR_SUB, b, ex_[a].a), {a});   // (b + -a is b - a, to the bit)
            if (ex_[b].op == RR_NEG) return with(make(RR_SUB, a, ex_[b].a), {b});
        } else if (op == RR_SUB) {
            if (same(a, b)) return literal(0.0f, join({a, b}));
            if (is_lit(b, 0.0f)) return with(a, {b});
        } else if (op == RR_NEG) {
            if (ex_[a].op == RR_NEG) return with(ex_[a].a, {a});
        } else if (op == RR_FMA) {
            if ((ex_[a].known && ex_[a].val == 0.0f) || (ex_[b].known && ex_[b].val == 0.0f)) {
                const uint32_t z = ex_[a].known && ex_[a].val == 0.0f ? a : b;
                return with(c, {z});
            }
            if (is_lit(a, 1.0f)) return with(make(RR_ADD, b, c), {a});
            if (is_lit(b, 1.0f)) return with(make(RR_ADD, a, c), {b});
            if (is_lit(c, 0.0f)) return with(make(RR_MUL, a, b), {c});
            // a + t * (b - a): the weight is whichever operand is not the difference
            for (int k = 0; k < 2; k++) {
                const uint32_t t = k ? a : b, d = k ? b : a;
                if (ex_[d].op == RR_SUB && same(ex_[d].b, c)) return with(make(RR_LERP, c, ex_[d].a, t), {d});
            }
        } else if (op == RR_MIN || op == RR_MAX) {
            if (same(a, b)) return with(a, {b});
            const uint32_t other = op == RR_MIN ? RR_MAX : RR_MIN;
            const float edge = op == RR_MIN ? 1.0f : 0.0f, inner = op == RR_MIN ? 0.0f : 1.0f;
            if (is_lit(b, edge) && !ex_[b].approx && ex_[a].op == other && is_lit(ex_[a].b, inner) && !ex_[ex_[a].b].approx)
                return with(make(RR_CLAMP, ex_[a].a), {a});   // (min(max(x, 0), 1) and max(min(x, 1), 0))
        } else if (op == RR_SELECT) {
            if (same(b, c)) return with(b, {a, c});
        }
        Ex x;
        x.op = static_cast<uint8_t>(op), x.a = a, x.b = b, x.c = c;
        for (const uint32_t o : {a, b, c})
            if (o != rs::kNone) x.material = x.material || ex_[o].material, x.approx = static_cast<uint16_t>(x.approx | ex_[o].approx);
        return put(x);
    }

    uint32_t sample_leaf(const rs::Node& n) {
        const uint32_t s = n.word;
        if (s >= r_.samples.size() || n.comp > 3) return fail(kFbSampleShape, s);
        const rs::Sample& sm = r_.samples[s];
        // (an explicit level is not read: a hit's sample is at level 0 whatever the program asks, as the whole picture's is)
        const bool layered = sm.coord[2] != rs::kNone;
        if (sm.gather || sm.lanes != (layered ? 3u : 2u)) return fail(kFbSampleShape, s);
        const rs::UvForm::Kind k = s < r_.uv.size() ? r_.uv[s].kind : rs::UvForm::kUnknown;
        if (k == rs::UvForm::kComputed) return pixel_leaf(kPxScreen);   // (a screen-space mask, as the census saw them)
        if (k == rs::UvForm::kInstanced) return fail(kFbInstanced, s);
        if (k != rs::UvForm::kIdentity && k != rs::UvForm::kAffine) return fail(kFbCoordinate, s);
        float layer = 0.0f;
        if (layered) {   // (a layer that is a word of the draw, or a literal: its value is part of the sample, and its words are in the cache's key)
            const uint32_t l = lower(sm.coord[2]);
            if (failed()) return rs::kNone;
            if (!ex_[l].known || ex_[l].approx) return fail(kFbLayer, s);
            layer = ex_[l].val;
            if (!std::isfinite(layer)) return fail(kFbLayer, s);
        }
        Ex x;
        x.op = gl::RR_SAMPLE, x.idx = static_cast<uint16_t>(s), x.chan = n.comp, x.material = true, x.val = layer;
        return put(x);
    }

    uint32_t node(uint32_t i) {
        using rs::Kind;
        const rs::Node& n = r_.nodes[i];
        switch (n.kind) {
        case Kind::kLit: return literal(as_float(n.word));
        case Kind::kConst: return literal(as_float(w_.frag(n.block, n.word)));
        case Kind::kConstAt: {
            const uint32_t x = lower(n.a);
            if (failed()) return rs::kNone;
            if (ex_[x].pixel() || ex_[x].material) return ex_[x].pixel() ? pixel_leaf(static_cast<uint16_t>(ex_[x].pix | kPxTable)) : fail(kFbTable, i);
            const uint32_t word = as_bits(ex_[x].val), v = w_.frag(n.block, word);
            out_.dyn.push_back({n.block, word, v});
            return literal(as_float(v), ex_[x].approx);
        }
        case Kind::kSample: return sample_leaf(n);
        case Kind::kVertex: return vertex_leaf(n.loc, n.comp);
        case Kind::kVarying:
            if (n.a != rs::kNone && n.a < r_.nodes.size() && r_.nodes[n.a].kind == Kind::kVertex) return vertex_leaf(r_.nodes[n.a].loc, r_.nodes[n.a].comp);
            return pixel_leaf(kPxVarying);   // (a normal, a view vector, a position the vertex stage derives)
        case Kind::kFragCoord: return pixel_leaf(kPxFragCoord);
        case Kind::kFrontFacing: return pixel_leaf(kPxFront);
        case Kind::kTexSize: case Kind::kTexLod: return pixel_leaf(kPxTexSize);
        case Kind::kBuiltin: case Kind::kWave: case Kind::kStorage: return pixel_leaf(kPxOther);
        case Kind::kUnknown: return fail(kFbUnknown, i);
        case Kind::kOp: return op_node(n);
        }
        return fail(kFbUnknown, i);
    }
    uint32_t vertex_leaf(uint32_t loc, uint32_t comp) {
        if (comp > 3) return fail(kFbCoordinate, loc);
        Ex x;
        x.op = gl::RR_VERT, x.idx = static_cast<uint16_t>(loc), x.chan = static_cast<uint8_t>(comp), x.material = true;
        return put(x);
    }

    uint32_t op_node(const rs::Node& n) {
        using rs::Op;
        // (what stops a product, a conjunction and a disjunction early: an operand that decides it, and the other is not looked at)
        if (n.op == Op::kSelect) return select_node(n);
        const auto short_circuit = [&](uint32_t e, bool* done, float* v) {
            const Ex& x = ex_[e];
            if (!x.known) return;
            if ((n.op == Op::kMul || n.op == Op::kAnd) && x.val == 0.0f) *done = true, *v = 0.0f;
            if (n.op == Op::kOr && x.val != 0.0f) *done = true, *v = 1.0f;
        };
        uint32_t kid[3] = {rs::kNone, rs::kNone, rs::kNone};
        const uint32_t src[3] = {n.a, n.b, n.c};
        for (int k = 0; k < 3; k++) {
            if (src[k] == rs::kNone) continue;
            kid[k] = lower(src[k]);
            if (failed()) return rs::kNone;
            bool done = false;
            float v = 0.0f;
            if (n.op == Op::kFma && k < 2 && ex_[kid[k]].known && ex_[kid[k]].val == 0.0f) return zero_weight(kid[k], n.c);   // (fma(0, x, c) = c: x is not looked at)
            short_circuit(kid[k], &done, &v);
            if (done) return literal(v, ex_[kid[k]].approx);
        }
        bool all_known = true, any_material = false;
        for (const uint32_t e : kid) {
            if (e == rs::kNone) continue;
            all_known = all_known && ex_[e].known;
            any_material = any_material || ex_[e].material;
        }
        if (all_known) {
            const float va = kid[0] != rs::kNone ? ex_[kid[0]].val : 0.0f, vb = kid[1] != rs::kNone ? ex_[kid[1]].val : 0.0f, vc = kid[2] != rs::kNone ? ex_[kid[2]].val : 0.0f;
            uint16_t ap = 0;
            for (const uint32_t e : kid) ap = static_cast<uint16_t>(ap | (e != rs::kNone ? ex_[e].approx : 0));
            return literal(rs::detail::apply(n.op, n.bits, va, vb, vc), ap);
        }
        if (!any_material) {   // (known and per-pixel operands only: itself per-pixel, replaced as a whole by whoever has a material to put it beside)
            uint16_t kinds = n.op == Op::kDdx || n.op == Op::kDdy || n.op == Op::kFwidth ? kPxDeriv : 0;
            for (const uint32_t e : kid) kinds = static_cast<uint16_t>(kinds | (e != rs::kNone ? ex_[e].pix : 0));
            return pixel_leaf(kinds);
        }
        const uint32_t op = map_op(n.op, n.bits);
        if (!op) return fail(kFbOp, static_cast<uint32_t>(n.op) | static_cast<uint32_t>(n.bits) << 8);
        for (int k = 0; k < 3; k++)
            if (kid[k] != rs::kNone) kid[k] = place(kid[k], n.op, k);
        return make(op, kid[0], kid[1], kid[2]);
    }

    /// fma(zero, x, c) is c, as approximate as the zero is
    uint32_t zero_weight(uint32_t zero, uint32_t c_node) {
        const uint32_t c = lower(c_node);
        if (failed()) return rs::kNone;
        if (ex_[c].pixel() || !ex_[zero].approx) return c;
        Ex x = ex_[c];
        x.approx = static_cast<uint16_t>(x.approx | ex_[zero].approx);
        return put(x);
    }

    uint32_t select_node(const rs::Node& n) {
        const uint32_t cond = lower(n.a);
        if (failed()) return rs::kNone;
        const Ex c = ex_[cond];   // (a copy: lowering the arms grows the vector)
        if (c.known || c.pixel()) {   // (the words decide it, or nothing can: the draw's neutral condition is false)
            const bool take = c.known && c.val != 0.0f;
            const uint32_t arm = lower(take ? n.b : n.c);
            if (failed()) return rs::kNone;
            const uint16_t ap = static_cast<uint16_t>(c.pixel() ? c.pix : c.approx);
            if (!ap) return arm;
            Ex x = ex_[arm];
            x.approx = static_cast<uint16_t>(x.approx | ap);
            return put(x);
        }
        const uint32_t b = lower(n.b), cc = lower(n.c);
        if (failed()) return rs::kNone;
        if (ex_[b].pixel() && ex_[cc].pixel()) return pixel_leaf(static_cast<uint16_t>(ex_[b].pix | ex_[cc].pix));
        return make(gl::RR_SELECT, cond, place(b, rs::Op::kSelect, 1), place(cc, rs::Op::kSelect, 2));
    }
};

/// The words a recipe's draw is read by: every constant word its base colour, its discard's value and its coordinates' matrices name
inline std::vector<WordRef> word_list(const rs::Roles& r) {
    std::vector<WordRef> out;
    std::vector<char> seen(r.nodes.size(), 0);
    std::vector<uint32_t> todo;
    for (const uint32_t a : r.albedo)
        if (a != rs::kNone) todo.push_back(a);
    if (r.alpha_sample != rs::kNone && r.alpha_ref != rs::kNone) todo.push_back(r.alpha_ref);
    while (!todo.empty()) {
        const uint32_t i = todo.back();
        todo.pop_back();
        if (i >= r.nodes.size() || seen[i]) continue;
        seen[i] = 1;
        const rs::Node& n = r.nodes[i];
        if (n.kind == rs::Kind::kConst) out.push_back({0, n.block, static_cast<uint16_t>(n.word)});
        if (n.kind == rs::Kind::kOp || n.kind == rs::Kind::kConstAt)
            for (const uint32_t k : {n.a, n.b, n.c})
                if (k != rs::kNone) todo.push_back(k);
        if (n.kind == rs::Kind::kSample && n.word < r.samples.size() && r.samples[n.word].coord[2] != rs::kNone) todo.push_back(r.samples[n.word].coord[2]);   // (the layer)
        if (n.kind == rs::Kind::kSample && n.word < r.uv.size()) {
            const rs::UvForm& f = r.uv[n.word];
            if (f.kind == rs::UvForm::kAffine)
                for (int k = 0; k < 6; k++) {
                    if (!f.present[k]) continue;
                    if (f.m[k].has_a) out.push_back({1, f.m[k].block_a, static_cast<uint16_t>(f.m[k].word_a)});
                    if (f.m[k].has_b) out.push_back({1, f.m[k].block_b, static_cast<uint16_t>(f.m[k].word_b)});
                }
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

/// A sample's coordinate matrix at the draw (the vertex stage's words); false when it is not finite or not of a size a texture is tiled by
inline bool sample_matrix(const rs::Roles& r, uint32_t s, const WordSource& w, float m[6]) {
    const rs::UvForm& f = r.uv[s];
    const float ident[6] = {1, 0, 0, 1, 0, 0};
    std::memcpy(m, ident, sizeof ident);
    if (f.kind == rs::UvForm::kAffine)
        for (int k = 0; k < 6; k++) {
            float v = 0.0f;
            if (f.present[k]) {
                const rs::Coef& c = f.m[k];
                v = c.lit;
                if (c.has_a) v *= detail::as_float(w.vert(c.block_a, c.word_a));
                if (c.has_b) v *= detail::as_float(w.vert(c.block_b, c.word_b));
            }
            m[k] = v;
        }
    for (int k = 0; k < 6; k++)
        if (!std::isfinite(m[k]) || std::fabs(m[k]) > 4096.0f) return false;
    return true;
}

}   // namespace detail

/// Folds a recipe with a draw's words. True: a residual was made (out.why == 0); false: out.why says why not, and the draw keeps the old picture
inline bool fold(const rs::Roles& r, const WordSource& w, Folded& out, const Limits& lim = Limits()) {
    out = Folded();
    out.channels_known = r.channels_known;
    detail::Lower lo(r, w, out);
    uint32_t root[3];
    for (int c = 0; c < 3; c++) {
        root[c] = r.albedo[c] == rs::kNone ? rs::kNone : lo.lower(r.albedo[c]);
        if (lo.failed()) return false;
        if (root[c] == rs::kNone) return out.why = kFbNoMaterial, false;
        if (lo.at(root[c]).pixel()) return out.why = kFbNoMaterial, false;
    }
    out.approx = false;
    for (int c = 0; c < 3; c++) {
        out.channel_approx[c] = lo.at(root[c]).approx != 0;
        out.approx = out.approx || out.channel_approx[c];
        out.pixel_kinds |= lo.at(root[c]).approx;
    }
    // the emission: the registers in post order from the three roots; the samples (by descriptor, coordinate and matrix) and the attributes numbered as they are met
    std::vector<uint32_t> reg(lo.all().size(), rs::kNone), stack;
    std::vector<std::array<uint32_t, 10>> sample_keys;
    std::map<std::array<uint32_t, 2>, uint32_t> by_words;   // (an expression twice, once flagged and once not, is one op)
    for (int c = 0; c < 3; c++) {
        stack.push_back(root[c]);
        while (!stack.empty()) {
            const uint32_t e = stack.back();
            if (reg[e] != rs::kNone) {
                stack.pop_back();
                continue;
            }
            const detail::Ex& x = lo.at(e);
            bool ready = true;
            for (const uint32_t k : {x.c, x.b, x.a})
                if (k != rs::kNone && reg[k] == rs::kNone) stack.push_back(k), ready = false;
            if (!ready) continue;
            stack.pop_back();
            uint32_t w0 = x.op, w1 = 0;
            if (x.op == gl::RR_LIT) {
                w1 = detail::as_bits(x.val);
            } else if (x.op == gl::RR_SAMPLE) {
                const rs::Sample& sm = r.samples[x.idx];
                SampleUse u;
                u.cbuf = sm.cbuf, u.offset = sm.offset, u.layer = x.val;
                if (!detail::sample_matrix(r, x.idx, w, u.m)) return out.why = kFbMatrix, out.detail = x.idx, false;
                const uint32_t attr = r.uv[x.idx].attr;
                uint32_t stream = 0;
                while (stream < out.nstreams && out.stream_loc[stream] != attr) stream++;
                if (stream == out.nstreams) {
                    if (out.nstreams >= lim.streams) return out.why = kFbStreams, false;
                    out.stream_loc[out.nstreams++] = attr;
                }
                u.stream = stream;
                std::array<uint32_t, 10> key = {u.cbuf, u.offset, stream};
                for (int k = 0; k < 6; k++) key[3 + k] = detail::as_bits(u.m[k]);
                key[9] = detail::as_bits(u.layer);
                uint32_t s = 0;
                while (s < sample_keys.size() && sample_keys[s] != key) s++;
                if (s == sample_keys.size()) {
                    if (out.nsamples >= lim.samples) return out.why = kFbSamples, false;
                    sample_keys.push_back(key);
                    out.samples[out.nsamples++] = u;
                }
                w0 |= s << 8 | static_cast<uint32_t>(x.chan) << 16;
            } else if (x.op == gl::RR_VERT) {
                uint32_t stream = 0;
                while (stream < out.nstreams && out.stream_loc[stream] != x.idx) stream++;
                if (stream == out.nstreams) {
                    if (out.nstreams >= lim.streams) return out.why = kFbStreams, false;
                    out.stream_loc[out.nstreams++] = x.idx;
                }
                w0 |= stream << 8 | static_cast<uint32_t>(x.chan) << 16;
            } else {
                for (int k = 0; k < 3; k++) {
                    const uint32_t src = k == 0 ? x.a : k == 1 ? x.b : x.c;
                    if (src != rs::kNone) w0 |= reg[src] << (8 + 8 * k);
                }
            }
            const auto known_op = by_words.find({w0, w1});
            if (known_op != by_words.end()) {
                reg[e] = known_op->second;
                continue;
            }
            if (out.n >= lim.ops) return out.why = kFbOps, false;
            out.op.push_back({w0, w1});
            by_words[{w0, w1}] = out.n;
            reg[e] = out.n++;
        }
    }
    out.outs = reg[root[0]] | reg[root[1]] << 8 | reg[root[2]] << 16;
    // the discard's compare
    if (r.alpha_sample != rs::kNone && r.alpha_sample < r.samples.size()) {
        const rs::Sample& sm = r.samples[r.alpha_sample];
        out.alpha = true, out.alpha_cbuf = sm.cbuf, out.alpha_offset = sm.offset, out.alpha_chan = r.alpha_comp;
        const uint32_t cmp = detail::map_op(r.alpha_cmp, 0);
        out.alpha_cmp = cmp >= gl::RR_LT && cmp <= gl::RR_NE ? cmp : 0;
        out.alpha_ref = std::numeric_limits<float>::quiet_NaN();
        if (r.alpha_ref != rs::kNone) {
            const uint32_t keep_why = out.why;
            const uint32_t keep_detail = out.detail;
            const uint32_t e = lo.lower(r.alpha_ref);
            if (!lo.failed() && e != rs::kNone && lo.at(e).known) out.alpha_ref = lo.at(e).val;
            lo.clear_failure();
            out.why = keep_why, out.detail = keep_detail;
        }
    }
    return true;
}

/// The shared part of a residual as the table of residuals has it (rt_hitrec_math.h's Resid)
inline rt_hitrec::Resid pack(const Folded& f) {
    rt_hitrec::Resid r{};
    for (uint32_t k = 0; k < f.n && k < kMaxOps; k++) r.op[2 * k] = f.op[k][0], r.op[2 * k + 1] = f.op[k][1];
    r.meta = f.n | f.outs << 8;
    for (uint32_t s = 0; s < f.nsamples && s < kMaxSamples; s++) {
        r.smeta |= f.samples[s].stream << (2 * s);
        for (int k = 0; k < 6; k++) r.m[s * 6 + k] = f.samples[s].m[k];
        r.layer[s] = f.samples[s].layer;
    }
    r.smeta |= f.nstreams << 12 | f.nsamples << 16;
    return r;
}

}   // namespace rt_recipe
