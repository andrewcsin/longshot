// SPDX-License-Identifier: GPL-3.0-or-later
// The reference evaluators of rt_recipe_fold.h's residual, for the test and the census (nothing of the game or Vulkan): they read the analyser's tree
// (rt_roles_spirv.h's Roles) node by node and share no code with the fold's expressions, simplifications or emission.
//   Plain:   the whole tree, every op as the analyser's apply() has it, a select takes its arm by the value of its condition, with real values for every leaf.
//            A residual that is not flagged approximate must equal it for any values of the per-pixel leaves.
//   Neutral: the tree as the fold's header describes it, value by value (a subtree of per-pixel leaves alone is its place's neutral value, the result approximate).
//            A residual flagged approximate must equal it, and the flag must be the one it derives.
#pragma once

#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "rt_recipe_fold.h"

namespace rt_recipe::ref {

struct Leaves {
    std::function<float(uint32_t sample, uint32_t comp)> sample;   // (a texture sample's channel)
    std::function<float(uint32_t loc, uint32_t comp)> vertex;      // (a vertex attribute's component)
    std::function<float(uint32_t node)> pixel;                     // (any per-pixel leaf, by its node)
};

/// Whether the sample's coordinate is one a residual can read (the analyser's UvForm), as the fold takes it
inline bool sample_is_material(const rs::Roles& r, uint32_t s) {
    return s < r.uv.size() && (r.uv[s].kind == rs::UvForm::kIdentity || r.uv[s].kind == rs::UvForm::kAffine);
}
inline bool plain_vertex(const rs::Roles& r, const rs::Node& n) { return n.a != rs::kNone && n.a < r.nodes.size() && r.nodes[n.a].kind == rs::Kind::kVertex; }

class Plain {
public:
    Plain(const rs::Roles& r, const WordSource& w, const Leaves& l) : r_(r), w_(w), l_(l), memo_(r.nodes.size()), done_(r.nodes.size(), 0) {}
    float eval(uint32_t i) {
        if (done_[i]) return memo_[i];
        const rs::Node& n = r_.nodes[i];
        float v = 0.0f;
        switch (n.kind) {
        case rs::Kind::kLit: v = detail::as_float(n.word); break;
        case rs::Kind::kConst: v = detail::as_float(w_.frag(n.block, n.word)); break;
        case rs::Kind::kConstAt: v = detail::as_float(w_.frag(n.block, detail::as_bits(eval(n.a)))); break;
        case rs::Kind::kSample: v = l_.sample(n.word, n.comp); break;
        case rs::Kind::kVertex: v = l_.vertex(n.loc, n.comp); break;
        case rs::Kind::kVarying: v = plain_vertex(r_, n) ? l_.vertex(r_.nodes[n.a].loc, r_.nodes[n.a].comp) : l_.pixel(i); break;
        case rs::Kind::kOp:
            if (n.op == rs::Op::kSelect) {
                v = eval(n.a) != 0.0f ? eval(n.b) : eval(n.c);
            } else {
                const float a = n.a != rs::kNone ? eval(n.a) : 0.0f, b = n.b != rs::kNone ? eval(n.b) : 0.0f, c = n.c != rs::kNone ? eval(n.c) : 0.0f;
                v = rs::detail::apply(n.op, n.bits, a, b, c);
            }
            break;
        default: v = l_.pixel(i); break;
        }
        done_[i] = 1;
        if (!std::isfinite(v)) finite_ = false;
        return memo_[i] = v;
    }
    /// Whether every value the evaluation came to was finite. The fold's `x * 0 = 0` is exact for finite x only; a trial in which a node went out of its domain
    /// (a log of a negative per-pixel value, say) is left out of the comparison
    bool finite() const { return finite_; }

private:
    const rs::Roles& r_;
    const WordSource& w_;
    const Leaves& l_;
    std::vector<float> memo_;
    std::vector<char> done_;
    bool finite_ = true;
};

struct Val {
    float v = 0.0f;
    bool known = false, material = false, pixel = false, approx = false;
    uint32_t id = rs::kNone;   // (the node whose value this is, after the identities below: two values of one node are one expression)
};

class Neutral {
public:
    Neutral(const rs::Roles& r, const WordSource& w, const Leaves& l) : r_(r), w_(w), l_(l), memo_(r.nodes.size()), done_(r.nodes.size(), 0) {}
    bool refused = false;   // (the tree has a material leaf the evaluator cannot take, or an op it has no op for)

    Val ev(uint32_t i) {
        if (done_[i]) return memo_[i];
        Val v = node(i);
        if (v.id == rs::kNone && !v.known) v.id = i;
        done_[i] = 1;
        return memo_[i] = v;
    }

private:
    const rs::Roles& r_;
    const WordSource& w_;
    const Leaves& l_;
    std::vector<Val> memo_;
    std::vector<char> done_;

    static Val known(float v, bool approx = false) {
        Val x;
        x.v = v, x.known = true, x.approx = approx;
        return x;
    }
    static Val material(float v) {
        Val x;
        x.v = v, x.material = true;
        return x;
    }
    Val pixel(uint32_t i) {
        Val x;
        x.v = l_.pixel(i), x.pixel = true;
        return x;
    }
    /// The operand in its place: a subtree of per-pixel leaves alone is the place's neutral value
    static Val placed(Val x, rs::Op o, int k) { return x.pixel ? known(detail::neutral_of(o, k), true) : x; }

    Val node(uint32_t i) {
        const rs::Node& n = r_.nodes[i];
        switch (n.kind) {
        case rs::Kind::kLit: return known(detail::as_float(n.word));
        case rs::Kind::kConst: return known(detail::as_float(w_.frag(n.block, n.word)));
        case rs::Kind::kConstAt: {
            const Val x = ev(n.a);
            if (x.pixel) return pixel(i);
            if (!x.known) return refused = true, Val();
            return known(detail::as_float(w_.frag(n.block, detail::as_bits(x.v))), x.approx);
        }
        case rs::Kind::kSample: {
            const rs::Sample& sm = r_.samples[n.word];
            const bool layered = sm.coord[2] != rs::kNone;
            if (sm.gather || sm.lanes != (layered ? 3u : 2u)) return refused = true, Val();
            if (n.word < r_.uv.size() && r_.uv[n.word].kind == rs::UvForm::kComputed) return pixel(i);
            if (!sample_is_material(r_, n.word)) return refused = true, Val();
            if (layered) {   // (an array layer: one of the draw's words, as it is)
                const Val layer = ev(sm.coord[2]);
                if (!layer.known || layer.approx || !std::isfinite(layer.v)) return refused = true, Val();
            }
            return material(l_.sample(n.word, n.comp));
        }
        case rs::Kind::kVertex: return material(l_.vertex(n.loc, n.comp));
        case rs::Kind::kVarying: return plain_vertex(r_, n) ? material(l_.vertex(r_.nodes[n.a].loc, r_.nodes[n.a].comp)) : pixel(i);
        case rs::Kind::kUnknown: return refused = true, Val();
        case rs::Kind::kOp: return op(n);
        default: return pixel(i);
        }
    }

    Val op(const rs::Node& n) {
        using rs::Op;
        if (n.op == Op::kSelect) {
            const Val c = ev(n.a);
            if (c.known || c.pixel) {
                Val r = ev(c.known && c.v != 0.0f ? n.b : n.c);
                if (c.pixel || c.approx) r.approx = true;
                return r;
            }
            Val b = ev(n.b), e = ev(n.c);
            if (b.pixel && e.pixel) return b;
            b = placed(b, Op::kSelect, 1), e = placed(e, Op::kSelect, 2);
            if (b.id != rs::kNone && b.id == e.id) return with(with(b, c), e);
            Val r = material(c.v != 0.0f ? b.v : e.v);
            r.approx = c.approx || b.approx || e.approx;
            return r;
        }
        Val kid[3];
        bool have[3] = {n.a != rs::kNone, n.b != rs::kNone, n.c != rs::kNone};
        const uint32_t src[3] = {n.a, n.b, n.c};
        for (int k = 0; k < 3; k++) {
            if (!have[k]) continue;
            kid[k] = ev(src[k]);
            if (refused) return Val();
            if (n.op == Op::kFma && k < 2 && kid[k].known && kid[k].v == 0.0f) {   // (fma(0, x, c) is c, and x is not looked at)
                Val c = ev(n.c);
                if (!c.pixel && kid[k].approx) c.approx = true;
                return c;
            }
            if (kid[k].known && ((kid[k].v == 0.0f && (n.op == Op::kMul || n.op == Op::kAnd)) || (kid[k].v != 0.0f && n.op == Op::kOr))) return known(n.op == Op::kOr ? 1.0f : 0.0f, kid[k].approx);
        }
        bool all_known = true, any_material = false, approx = false;
        for (int k = 0; k < 3; k++) {
            if (!have[k]) continue;
            all_known = all_known && kid[k].known;
            any_material = any_material || kid[k].material;
            approx = approx || kid[k].approx;
        }
        const auto val = [&](int k) { return have[k] ? kid[k].v : 0.0f; };
        if (all_known) return known(rs::detail::apply(n.op, n.bits, val(0), val(1), val(2)), approx);
        if (!any_material) {
            Val p;
            p.pixel = true;
            return p;
        }
        if (!detail::map_op(n.op, n.bits)) return refused = true, Val();
        for (int k = 0; k < 3; k++)
            if (have[k]) kid[k] = placed(kid[k], n.op, k);
        if (const auto simple = identities(n, kid)) return *simple;
        approx = false;
        for (int k = 0; k < 3; k++) approx = approx || (have[k] && kid[k].approx);
        Val r = material(rs::detail::apply(n.op, n.bits, val(0), val(1), val(2)));
        r.approx = approx;
        return r;
    }

    bool is_op(uint32_t id, rs::Op o) const { return id != rs::kNone && r_.nodes[id].kind == rs::Kind::kOp && r_.nodes[id].op == o; }
    static bool is_val(const Val& x, float v) { return x.known && x.v == v; }
    static Val with(Val keep, const Val& dropped) {
        keep.approx = keep.approx || dropped.approx;
        return keep;
    }
    /// The identities the fold applies that change what is known: x * 1, x + 0, x - 0, x - x, x + -x, --x, min(x, x), fma with a weight of 1 or an addend of 0, a select of one value
    std::optional<Val> identities(const rs::Node& n, const Val* kid) {
        using rs::Op;
        const auto neg_of = [&](const Val& a, const Val& b) { return is_op(a.id, Op::kNeg) && r_.nodes[a.id].a == b.id && b.id != rs::kNone; };
        const auto zero = [&](const Val& a, const Val& b) {
            Val z = known(0.0f, a.approx || b.approx);
            return std::optional<Val>(z);
        };
        switch (n.op) {
        case Op::kMul:
            if (is_val(kid[1], 0.0f)) return known(0.0f, kid[1].approx);   // (a weight the place made 0)
            if (is_val(kid[0], 0.0f)) return known(0.0f, kid[0].approx);
            if (is_val(kid[1], 1.0f)) return with(kid[0], kid[1]);
            if (is_val(kid[0], 1.0f)) return with(kid[1], kid[0]);
            return std::nullopt;
        case Op::kAdd:
            if (is_val(kid[1], 0.0f)) return with(kid[0], kid[1]);
            if (is_val(kid[0], 0.0f)) return with(kid[1], kid[0]);
            if (neg_of(kid[0], kid[1]) || neg_of(kid[1], kid[0])) return zero(kid[0], kid[1]);
            return std::nullopt;
        case Op::kSub:
            if (kid[0].id != rs::kNone && kid[0].id == kid[1].id) return zero(kid[0], kid[1]);
            if (is_val(kid[1], 0.0f)) return with(kid[0], kid[1]);
            return std::nullopt;
        case Op::kNeg:
            if (is_op(kid[0].id, Op::kNeg)) return with(ev(r_.nodes[kid[0].id].a), kid[0]);
            return std::nullopt;
        case Op::kMin: case Op::kMax:
            if (kid[0].id != rs::kNone && kid[0].id == kid[1].id) return with(kid[0], kid[1]);
            return std::nullopt;
        case Op::kSelect: return std::nullopt;
        case Op::kFma: {
            if (is_val(kid[0], 0.0f) || is_val(kid[1], 0.0f)) return with(kid[2], is_val(kid[0], 0.0f) ? kid[0] : kid[1]);
            if (is_val(kid[0], 1.0f) || is_val(kid[1], 1.0f)) {   // (1 * y + c: y + c)
                const Val& one = is_val(kid[0], 1.0f) ? kid[0] : kid[1];
                const Val& y = is_val(kid[0], 1.0f) ? kid[1] : kid[0];
                rs::Node add;
                add.kind = rs::Kind::kOp, add.op = Op::kAdd;
                const Val pair[3] = {y, kid[2], Val()};
                if (const auto v = identities(add, pair)) return with(*v, one);
                Val r = material(rs::detail::apply(Op::kAdd, 0, y.v, kid[2].v, 0.0f));
                r.approx = y.approx || kid[2].approx || one.approx;
                return r;
            }
            if (is_val(kid[2], 0.0f)) {   // (a * b + 0: a * b)
                rs::Node mul;
                mul.kind = rs::Kind::kOp, mul.op = Op::kMul;
                const Val pair[3] = {kid[0], kid[1], Val()};
                if (const auto v = identities(mul, pair)) return with(*v, kid[2]);
                Val r = material(kid[0].v * kid[1].v);
                r.approx = kid[0].approx || kid[1].approx || kid[2].approx;
                return r;
            }
            return std::nullopt;
        }
        default: return std::nullopt;
        }
    }
};

}   // namespace rt_recipe::ref
