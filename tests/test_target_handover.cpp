// The render-target hand-over's rules (gpu/vk/target_handover.h, the code vk_texture.cpp runs), without a GPU or the game:
// 1. each rule by itself, on stand-in textures;
// 2. scenarios: a small model of the renderer's texture map (keyed by address and kind, as vk_texture.cpp keys it) and of
//    the game's frames (its render targets packed one after another, moved when one comes or goes; draws and reads), played
//    through the rules frame by frame. Each scenario is a case seen in the game: it counts targets made new, handed over,
//    bursts, bytes, and drawings lost (a read that got something else than the game drew there last), and checks that the
//    rule made for it is what keeps it (the scenario run with that rule left out loses the drawing, or makes more new);
// 3. a timing of the rules at the renderer's sizes (printed; a loose bound only).
#include "../gpu/vk/target_handover.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

static int failed = 0;
#define CHECK(name, condition)                                           \
    do {                                                                 \
        if (!(condition)) {                                              \
            std::fprintf(stderr, "FAIL %s (line %d)\n", name, __LINE__); \
            failed = 1;                                                  \
        }                                                                \
    } while (0)

namespace th = target_handover;
constexpr uint64_t kVirtualPool = 1ull << 40;   // (where the game's render-target pool lies: the scenarios' addresses)
using V = th::Verdict;

// ---- 1. the rules by themselves ----

struct Stub {   // (the fields the rules read and write, named as the renderer's Texture names them)
    uint64_t gpu = 0, guest_size = 0, last_frame = 0, last_written = 0, touch_w_frame = 0;
    bool gpu_written = false, carries = false, drawn_over = false;
};

static void rules_alone() {
    Stub s;
    s.gpu = 0x1000, s.guest_size = 0x1000, s.gpu_written = true, s.last_frame = 9, s.drawn_over = true;
    CHECK("a target drawn over, used last present, is a donor", th::donor(s, 10, true, 0x8000, 0x9000) == V::donor);
    CHECK("not one used this present", th::donor(s, 9, true, 0x8000, 0x9000) == V::in_use);
    CHECK("not one without an image", th::donor(s, 10, false, 0x8000, 0x9000) == V::no_image);
    Stub nd = s;
    nd.gpu_written = false;
    CHECK("not one the GPU never drew", th::donor(nd, 10, true, 0x8000, 0x9000) == V::no_image);
    Stub c = s;
    c.carries = true;
    CHECK("not one that carries content, drawn over or not", th::donor(c, 10, true, 0x1000, 0x2000) == V::carries);
    Stub a = s;
    a.drawn_over = false;
    CHECK("not one nothing was drawn over (its content alive)", th::donor(a, 10, true, 0x8000, 0x9000) == V::alive);
    CHECK("but one the new target lies in", th::donor(a, 10, true, 0x1800, 0x2800) == V::donor);
    CHECK("and one lying in the new target", th::donor(a, 10, true, 0x0000, 0x8000) == V::donor);
    CHECK("not one only touching it", th::donor(a, 10, true, 0x2000, 0x3000) == V::alive);

    Stub near, far;
    near.gpu = 0x10000, far.gpu = 0x90000, near.last_frame = 8, far.last_frame = 9;
    CHECK("the closest donor is the better one, used later or not", th::better_donor(near, &far, 0x12000) && !th::better_donor(far, &near, 0x12000));
    Stub below = near;
    below.gpu = 0x14000, below.last_frame = 9;
    CHECK("of equally close ones, the one used last", th::better_donor(below, &near, 0x12000) && !th::better_donor(near, &below, 0x12000));
    CHECK("any donor is better than none", th::better_donor(far, static_cast<const Stub*>(nullptr), 0));

    Stub t;
    t.gpu_written = true, t.touch_w_frame = 9;
    th::touched(t, true, 10);
    CHECK("a read before its drawing in a present finds it carrying", t.carries);
    Stub rd;
    rd.gpu_written = true;
    th::touched(rd, false, 10), th::touched(rd, true, 10);
    CHECK("a read after its drawing in the same present is not carrying", !rd.carries && rd.touch_w_frame == 10);
    Stub nw;
    th::touched(nw, true, 10);
    CHECK("a read of what the GPU never drew is not carrying", !nw.carries);

    // drawn: a write marks the targets under it, by the sorted search
    std::vector<Stub> st(5);
    const uint64_t at[5] = {0x0000, 0x4000, 0x8000, 0xC000, 0x40000};
    const uint64_t sz[5] = {0x4000, 0x4000, 0x4000, 0x30000, 0x1000};
    std::vector<Stub*> sorted;
    for (int i = 0; i < 5; i++) {
        st[i].gpu = at[i], st[i].guest_size = sz[i], st[i].drawn_over = i == 2;
        sorted.insert(th::sorted_place(sorted, &st[i]), &st[i]);
    }
    CHECK("sorted_place keeps the order", std::is_sorted(sorted.begin(), sorted.end(), [](auto* x, auto* y) { return x->gpu < y->gpu; }));
    Stub w;
    w.gpu = 0x6000, w.guest_size = 0x8000, w.drawn_over = true;   // (over the second's end, the third, the fourth's start)
    th::drawn(w, sorted, 0x30000);
    CHECK("a write marks every target it covers part of", st[1].drawn_over && st[2].drawn_over && st[3].drawn_over);
    CHECK("not the ones beside it", !st[0].drawn_over && !st[4].drawn_over);
    CHECK("and its own content is new", !w.drawn_over);
    Stub w2;
    w2.gpu = 0x3B000, w2.guest_size = 0x100;   // (in the fourth's last page only: it starts 0x2F000 before)
    st[3].drawn_over = false;
    th::drawn(w2, sorted, 0x30000);
    CHECK("a target that starts far before the write is found (the search starts at the longest one's reach)", st[3].drawn_over);

}

// ---- 2. scenarios ----

/// One kind of render target: its create info, by a name (the renderer's pool key)
struct Kind {
    int id;
    uint64_t bytes;
};

/// A texture in the model renderer
struct Tex : Stub {
    int kind = 0;
    bool has_image = true;
    int drawing = 0;   // (the game's drawing it holds: 0 none)
    bool pending_clear = false;   // (a handed-over image's clear waits for its first use)
};

struct Counts {
    long made_new = 0, handed_over = 0, from_memory = 0, cleared = 0, lost = 0, bursts5 = 0, bursts10 = 0;
    uint64_t bytes_made = 0;
};

/// Which of the rules the model runs: all of them, or one left out (to show it is what keeps its case)
struct Rules {
    bool handover = true;  // (off: main's way, every new target a new image)
    bool carries = true;   // (the "carries content" refusal)
    bool content = true;   // (the content rule: drawn over, or the new target in its storage)
};

/// The renderer's side: its texture map by (address, kind), its render targets sorted by address (rendered_targets); a
/// target made new may take a donor's image (handover_take); a texture first seen by a read is filled from memory (no
/// drawing: what the game's memory holds of it)
struct Model {
    Rules rules;
    std::map<std::pair<uint64_t, int>, Tex> tex;   // (node addresses stay put: `sorted` points into it)
    std::vector<Tex*> sorted;
    uint64_t longest = 0;
    std::map<int, Kind> kinds;
    Counts n;
    uint64_t frame = 1;
    long made_this_frame = 0;

    void erase(std::pair<uint64_t, int> key) {
        Tex* t = &tex.at(key);
        sorted.erase(std::find(sorted.begin(), sorted.end(), t));
        tex.erase(key);
    }
    /// The present: a target not used in this frame that a target drawn in it covers is let go (the renderer's dead-target
    /// sweep, simplified: any overlap). The model has no target pool: main's way makes every moved target new, which is what
    /// the renderer did in the bursts; the counts compare ways, they are not the renderer's own
    void next_frame() {
        std::vector<std::pair<uint64_t, int>> dead;
        for (auto& [key, t] : tex) {
            if (t.last_frame >= frame) continue;
            for (auto& [k2, u] : tex)
                if (&u != &t && u.last_written == frame && th::overlap(u.gpu, u.gpu + u.guest_size, t.gpu, t.gpu + t.guest_size)) {
                    dead.push_back(key);
                    break;
                }
        }
        for (auto& k : dead) erase(k);
        if (made_this_frame >= 5) n.bursts5++;
        if (made_this_frame >= 10) n.bursts10++;
        made_this_frame = 0;
        frame++;
    }
    V verdict(const Tex& o, uint64_t lo, uint64_t hi) const {
        V v = th::donor(o, frame, o.has_image, lo, hi);
        if (v == V::carries && !rules.carries)
            v = o.drawn_over || th::overlap(o.gpu, o.gpu + o.guest_size, lo, hi) ? V::donor : V::alive;
        if (v == V::alive && !rules.content) v = V::donor;
        return v;
    }
    Tex& make(uint64_t gpu, int kind, bool as_target) {
        const Kind& k = kinds.at(kind);
        Tex t;
        t.gpu = gpu, t.guest_size = k.bytes, t.kind = kind;
        if (as_target && rules.handover) {
            Tex* best = nullptr;
            for (Tex* o : sorted) {
                if (o->kind != kind || o->gpu == gpu || verdict(*o, gpu, gpu + k.bytes) != V::donor) continue;
                if (th::better_donor(*o, best, gpu)) best = o;
            }
            if (best) {   // (its image and its drawing come over; the donor leaves, as handover_take takes it)
                t.drawing = best->drawing, t.pending_clear = true;
                erase({best->gpu, best->kind});
                n.handed_over++;
                return add(t);
            }
        }
        n.made_new++, made_this_frame++, n.bytes_made += k.bytes;
        if (!as_target) n.from_memory++;
        return add(t);
    }
    Tex& add(const Tex& t) {
        Tex& in = tex[{t.gpu, t.kind}] = t;
        sorted.insert(th::sorted_place(sorted, &in), &in);
        longest = std::max(longest, in.guest_size);
        return in;
    }
    Tex& get(uint64_t gpu, int kind, bool as_target) {
        auto it = tex.find({gpu, kind});
        return it != tex.end() ? it->second : make(gpu, kind, as_target);
    }
    /// The game binds a target without drawing into it yet (texture_get's texture_touch for a write: a handed-over image's
    /// clear still waits for its first drawing or read)
    void bind(uint64_t gpu, int kind) {
        Tex& t = get(gpu, kind, true);
        th::touched(t, false, frame);
        t.last_frame = frame;
    }
    /// The game draws `drawing` into a target (texture_touch's write, then texture_written)
    void draw(uint64_t gpu, int kind, int drawing) {
        Tex& t = get(gpu, kind, true);
        th::touched(t, false, frame);
        t.last_frame = frame;
        if (t.pending_clear) t.pending_clear = false, n.cleared++;
        th::drawn(t, sorted, longest);
        t.gpu_written = true, t.last_written = frame, t.drawing = drawing;
    }
    /// The game reads what it drew there last as `expect` (0: it expects nothing in particular): a lost drawing is counted.
    /// A handed-over image read before its first drawing is cleared first, as a new image is
    int read(uint64_t gpu, int kind, int expect) {
        Tex& t = get(gpu, kind, false);
        if (t.pending_clear) t.pending_clear = false, t.drawing = 0, n.cleared++;
        th::touched(t, true, frame);
        t.last_frame = frame;
        if (expect && t.drawing != expect) n.lost++;
        return t.drawing;
    }
};

/// The game's side: its render targets of a frame packed one after another from one base, in the order it asks for them
struct Packer {
    uint64_t at = kVirtualPool;
    uint64_t place(const Kind& k) {
        const uint64_t a = at;
        at += k.bytes;
        return a;
    }
};

static Model model(Rules r) {
    Model m;
    m.rules = r;
    return m;
}

/// The market: 14 targets of 7 kinds a frame, each drawn and then read; a pass's 3 buffers come before them every third
/// frame and go again, so every target behind them moves by the buffers' size and back (the layout shift). A texture is
/// made at its first use, as texture_get makes it
static Counts market(Model m, int frames = 300) {
    const uint64_t mb = 1 << 20;
    const std::vector<Kind> kinds = {{1, 32 * mb}, {2, 8 * mb}, {3, 17 * mb}, {4, 2 * mb + 400 * 1024}, {5, 720 * 1024},
                                     {6, 576 * 1024}, {7, 8 * mb}, {9, 2 * mb + 400 * 1024}};
    for (const Kind& k : kinds) m.kinds[k.id] = k;
    for (int f = 0; f < frames; f++) {
        Packer p;
        if (f % 3 == 1)
            for (int i = 0; i < 3; i++) {
                const uint64_t a = p.place(m.kinds[9]);
                m.draw(a, 9, 900 + f), m.read(a, 9, 900 + f);
            }
        std::vector<std::pair<uint64_t, int>> placed;
        for (int round = 0; round < 2; round++)
            for (int k = 1; k <= 7; k++) placed.push_back({p.place(m.kinds[k]), k});
        int d = 0;
        for (auto& [a, k] : placed) m.draw(a, k, 1000 * f + ++d);
        d = 0;
        for (auto& [a, k] : placed) m.read(a, k, 1000 * f + ++d);
        m.next_frame();
    }
    return m.n;
}

/// The castle: a history target read before it is drawn each frame (its last frame's picture, a temporal pass), and from
/// frame 5 an effect of its kind that appears every other frame before it is used. Something else writes into the history's
/// storage after its use each frame (a small buffer over its first bytes: the renderer sees storage drawn over, not which
/// bytes a later read takes), so the content rule alone would let it go: the carries refusal keeps it
static Counts castle(Model m, int frames = 60) {
    m.kinds[1] = {1, 8 << 20};
    m.kinds[2] = {2, 1 << 20};
    const uint64_t history = kVirtualPool, effect = kVirtualPool + (64 << 20);
    for (int f = 0; f < frames; f++) {
        if (f >= 5 && f % 2) m.draw(effect, 1, 500 + f), m.read(effect, 1, 500 + f);
        m.read(history, 1, f ? f : 0);   // (what it drew last frame)
        m.draw(history, 1, f + 1);
        m.draw(history, 2, 9000 + f);
        m.next_frame();
    }
    return m.n;
}

/// Hyrule Field: a terrain tile drawn when its chunk comes in and sampled three frames later; a new target of its kind is
/// made the frame after the drawing
static Counts terrain(Model m) {
    m.kinds[2] = {2, 4 << 20};
    const uint64_t tile = kVirtualPool, other = kVirtualPool + (32 << 20);
    m.draw(tile, 2, 77), m.next_frame();
    m.draw(other, 2, 5), m.read(other, 2, 5), m.next_frame();
    m.next_frame();
    m.read(tile, 2, 77), m.next_frame();
    return m.n;
}

/// The far LODs (levels or a cube in the game; their shape does not matter to the rule): a target drawn and read in the
/// present of an area's load, then read every few presents for long; meanwhile new targets of its kind are made elsewhere
static Counts far_lod(Model m) {
    m.kinds[3] = {3, 528 << 10};
    const uint64_t lod = kVirtualPool, other = kVirtualPool + (16 << 20);
    m.draw(lod, 3, 42), m.read(lod, 3, 42), m.next_frame();
    for (int f = 0; f < 30; f++) {
        if (f % 5 == 0) m.draw(other + (uint64_t)f * (1 << 20), 3, 1000 + f), m.read(other + (uint64_t)f * (1 << 20), 3, 1000 + f);
        if (f % 5 == 2) m.read(lod, 3, 42);
        m.next_frame();
    }
    return m.n;
}

/// The market's layout targets that live one present at an address: every frame the layout moves them on, back and forth,
/// by `shift` (a pass's buffers that come and go before them: less than a target's size, so the new place lies in the old
/// one's storage; a far jump with nothing drawn over the old place leaves the old one's content alive)
static Counts one_present_each(Model m, uint64_t shift) {
    m.kinds[4] = {4, 17 << 20};
    for (int f = 0; f < 60; f++) {
        const uint64_t a = kVirtualPool + (uint64_t)(f % 2) * shift;
        m.draw(a, 4, f + 1), m.read(a, 4, f + 1), m.next_frame();
    }
    return m.n;
}

static void print(const char* name, const Counts& c) {
    std::printf("  %-50s made new %5ld (%6.1f MB), handed over %5ld, bursts >=5 %3ld >=10 %3ld, from memory %3ld, cleared %4ld, "
                "drawings lost %3ld\n",
                name, c.made_new, c.bytes_made / 1048576.0, c.handed_over, c.bursts5, c.bursts10, c.from_memory, c.cleared, c.lost);
}

static void scenarios() {
    const Rules on, off{false}, no_carries{true, false}, no_content{true, true, false};
    std::printf("scenarios (counts):\n");
    const Counts m_off = market(model(off)), m_on = market(model(on));
    print("market, main's way (no hand-over)", m_off);
    print("market, the hand-over", m_on);
    CHECK("market: main's way makes the moved targets new, in bursts", m_off.bursts10 >= 90 && m_off.made_new >= 1500);
    CHECK("market: the hand-over makes a fifth as many new or fewer (the pass's own buffers stay: nothing of their kind is left)",
          m_on.made_new * 5 <= m_off.made_new);
    CHECK("market: no bursts after the first frame", m_on.bursts10 <= 1 && m_on.bursts5 <= 2);
    CHECK("market: under a tenth of the bytes made", m_on.bytes_made * 10 < m_off.bytes_made);
    CHECK("market: no drawing lost", m_on.lost == 0 && m_off.lost == 0);

    const Counts c_on = castle(model(on)), c_nc = castle(model(no_carries));
    print("castle, the rules", c_on);
    print("castle, without the carries refusal", c_nc);
    CHECK("castle: the history target keeps its last frame", c_on.lost == 0);
    CHECK("castle: without the carries refusal it loses it", c_nc.lost > 0);

    const Counts t_on = terrain(model(on)), t_nc = terrain(model(no_content));
    print("terrain tile, the rules", t_on);
    print("terrain tile, without the content rule", t_nc);
    CHECK("terrain: the tile drawn and not read yet keeps its drawing", t_on.lost == 0);
    CHECK("terrain: without the content rule it is lost (black for a frame)", t_nc.lost > 0);

    const Counts l_on = far_lod(model(on)), l_nc = far_lod(model(no_content));
    print("far LOD drawn at a load, read for long, the rules", l_on);
    print("far LOD, without the content rule", l_nc);
    CHECK("far LOD: kept", l_on.lost == 0);
    CHECK("far LOD: without the content rule lost (dark)", l_nc.lost > 0);

    const Counts one = one_present_each(model(on), 6 << 20), far = one_present_each(model(on), 51 << 20);
    print("layout targets moved by 6 MB each present", one);
    print("layout targets jumping 51 MB, nothing drawn over", far);
    CHECK("layout targets moved each present are handed over (the new place lies in the old one's storage)",
          one.handed_over >= 55 && one.made_new <= 2 && one.lost == 0);
    CHECK("a far jump with nothing drawn over the old place keeps the old one (its content alive): made new", far.handed_over == 0);

}

// ---- 3. timing ----

static void timing() {
    std::vector<Stub> targets(500);
    std::vector<Stub*> sorted;
    for (size_t i = 0; i < targets.size(); i++) {
        Stub& s = targets[i];
        s.gpu = kVirtualPool + i * (1 << 20), s.guest_size = (1 + i % 4) << 19;
        s.last_frame = 1000 - i % 7, s.last_written = s.last_frame, s.gpu_written = true, s.carries = i % 11 == 0;
        s.drawn_over = i % 3 != 0;
        sorted.push_back(&s);
    }
    const int rounds = 20000;
    long donors = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int k = 0; k < rounds; k++) {
        const Stub* best = nullptr;
        const uint64_t at = kVirtualPool + (uint64_t)(k % 500) * (1 << 20) + 4096;
        for (const Stub& s : targets)
            if (th::donor(s, 1001, true, at, at + (1 << 20)) == V::donor && th::better_donor(s, best, at)) best = &s, donors++;
    }
    const double ns_target = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / rounds / targets.size();

    t0 = std::chrono::steady_clock::now();
    Stub w;
    long marked = 0;
    for (int k = 0; k < rounds; k++) {
        w.gpu = kVirtualPool + (uint64_t)(k % 500) * (1 << 20) + 4096, w.guest_size = 3 << 20;
        th::drawn(w, sorted, 2 << 20);
        marked += targets[k % 500].drawn_over;
    }
    const double ns_write = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - t0).count() / rounds;

    std::printf("timing: a donor decision %.1f ns a target (a new target over 500 of its kind: %.1f us); a write's marking among "
                "500 targets %.0f ns (%ld / %ld)\n",
                ns_target, ns_target * 500 / 1000, ns_write, donors > 0 ? 1L : 0L, marked > 0 ? 1L : 0L);
    CHECK("a donor decision stays cheap (a loose bound: 200 ns a target)", ns_target < 200);
    CHECK("a write's marking stays cheap (a loose bound: 2 us)", ns_write < 2000);
}

int main() {
    rules_alone();
    scenarios();
    timing();
    if (!failed) std::printf("target handover: all checks passed\n");
    return failed;
}
