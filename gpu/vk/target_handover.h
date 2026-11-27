// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// (longshot) The render-target hand-over's decisions (vk_texture.cpp: handover_take, texture_touch, texture_written),
// apart from the renderer so a test runs them without a GPU or the game: tests/test_target_handover.cpp.
//
// The game packs a frame's render targets one after another in its scratch heap. When one comes or goes, every target
// behind it moves to a new address, and the renderer, which keys its images by address and create info, made each moved
// target a new image: bursts of 10-40 new images (up to 600 MB at 4K) in one frame, each one a stall. The hand-over gives
// a new target the image of a target of exactly its create info (its pool key) whose content is dead, instead of making
// one. Dead the way the console's memory is: what a target holds lives in its storage until something is drawn over it.
//
// T is the renderer's Texture or a test's stand-in; the fields each function reads or writes are named at it.
#include <algorithm>
#include <cstdint>

namespace target_handover {

/// Why a target may or may not give its image to a new target of its kind
enum class Verdict {
    donor,     // it may give its image
    no_image,  // it has none to give (handed over already, sparse, made of blocks), or the GPU never drew it
    in_use,    // used in this present: the frame still needs it
    carries,   // read before it was drawn in a present (a frame builds on its last one): its picture is still needed
    alive,     // nothing was drawn over its storage since its own last drawing, and the new target is not in it
};

inline const char* verdict_name(Verdict v) {
    switch (v) {
    case Verdict::donor: return "donor";
    case Verdict::no_image: return "no image";
    case Verdict::in_use: return "in use";
    case Verdict::carries: return "carries content";
    case Verdict::alive: return "alive";
    }
    return "?";
}

/// Whether [a_lo, a_hi) and [b_lo, b_hi) share a byte
constexpr bool overlap(uint64_t a_lo, uint64_t a_hi, uint64_t b_lo, uint64_t b_hi) { return a_lo < b_hi && b_lo < a_hi; }

/// Whether target `o` may give its image to a new target of its kind at [req_lo, req_hi), at present `frame`. Reads
/// o.gpu_written, o.last_frame, o.carries, o.drawn_over, o.gpu, o.guest_size; `has_image`: an image of its own, not
/// sparse, not made of blocks (the caller's to know)
template <class T>
Verdict donor(const T& o, uint64_t frame, bool has_image, uint64_t req_lo, uint64_t req_hi) {
    if (!has_image || !o.gpu_written) return Verdict::no_image;
    if (o.last_frame >= frame) return Verdict::in_use;
    // (the castle's passes that build on their last frame: given away, a median frame of 1.8 ms more and their history lost)
    if (o.carries) return Verdict::carries;
    // (its content is dead once something was drawn over its storage since its own last drawing, the drawer alive or gone
    // since, or the game placed the new target in it: Hyrule Field's terrain tiles and the far LODs, drawn once and read
    // for long after, are drawn over by nothing and keep their image)
    if (!o.drawn_over && !overlap(o.gpu, o.gpu + o.guest_size, req_lo, req_hi)) return Verdict::alive;
    return Verdict::donor;
}

/// Of two donors for a new target at `gpu`, whether `o` is the better one than `best` (none yet: nullptr): the one closest in
/// memory, the one used most recently of equals. The game moves a target by the size of what came or went before it, so the
/// target that was here before is the near one; the one used most recently would take a steady target's image (used later
/// in the same present) and leave that one to be made new in its turn. Reads o.gpu, o.last_frame
template <class T>
bool better_donor(const T& o, const T* best, uint64_t gpu) {
    if (!best) return true;
    const auto dist = [gpu](const T& t) { return t.gpu > gpu ? t.gpu - gpu : gpu - t.gpu; };
    const uint64_t a = dist(o), b = dist(*best);
    return a != b ? a < b : o.last_frame > best->last_frame;
}

/// A use of a texture (texture_touch): a read in a present before any drawing into it there marks it carrying content.
/// Reads o.gpu_written; writes o.touch_w_frame, o.carries
template <class T>
void touched(T& o, bool read, uint64_t frame) {
    if (!read) o.touch_w_frame = frame;
    else if (o.gpu_written && o.touch_w_frame != frame) o.carries = true;
}

/// A GPU write of `w`'s storage (texture_written): its own content is new (w.drawn_over cleared), and every other target
/// whose storage it covers part of is drawn over. `targets`: pointers sorted by .gpu; `longest`: no target's .guest_size
/// is larger (where the search for the ones starting before w begins). Reads and writes .gpu, .guest_size, .drawn_over
template <class T, class Sorted>
void drawn(T& w, const Sorted& targets, uint64_t longest) {
    w.drawn_over = false;
    const uint64_t lo = w.gpu, hi = w.gpu + w.guest_size;
    if (hi <= lo) return;
    auto it = std::lower_bound(targets.begin(), targets.end(), lo > longest ? lo - longest : 0,
                               [](const auto* t, uint64_t g) { return t->gpu < g; });
    for (; it != targets.end() && (*it)->gpu < hi; ++it)
        if (*it != &w && overlap((*it)->gpu, (*it)->gpu + (*it)->guest_size, lo, hi)) (*it)->drawn_over = true;
}

/// Where `t` goes in `targets`, sorted by .gpu (texture_rendered inserts there, so drawn's search holds)
template <class Sorted, class T>
auto sorted_place(Sorted& targets, const T* t) {
    return std::upper_bound(targets.begin(), targets.end(), t->gpu, [](uint64_t g, const auto* o) { return g < o->gpu; });
}

}  // namespace target_handover
