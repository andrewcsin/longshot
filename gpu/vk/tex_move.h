// (longshot) A texture the game's heap compaction moved keeps its image (vk_texture.cpp, RX_VK_TEX_MOVE; tests/test_tex_move.py).
//
// OoT's texture manager (agl::TextureDataMgr) keeps every texture in one 2.4 GB heap and compacts it: a round copies a texture's
// whole storage into a work heap, then from there to its new place, and after each copy makes the texture again over the copy:
// nvnTextureFinalize, then nvnTextureInitialize of the SAME NVN texture object with the description read back from it, then
// nvnTexturePoolRegisterTexture at the SAME slot, all on one thread under one lock (the game's f_807981f0). The renderer keys its
// images by storage address, so each move was a new texture to it: an image made, the storage hashed whole and an image copied
// (ASTC), or uploaded again from memory (BC, uncompressed), twice a move. Here such a pair is noticed as the game makes it, and the
// new texture takes the old one's image under its new address: no image made, nothing hashed, copied or uploaded.
//
// What has to hold, each checked, or the texture is made as before:
//   the game's thread: Finalize then Initialize of one object (the same pointer), back to back on one thread; the description,
//     layout and pool the same; both storages in the game's own memory (not a virtual pool), apart, of one size; and the bytes
//     the same where sampled (the start, the end and 32 pieces between; RX_VK_TEX_MOVE=2 compares all of them). The samples
//     only turn a pair away early: they prove nothing (a difference between them passes);
//   the replay, at the registration (in order with the submits): the slot held the finalized texture before; the image at the
//     old storage (or, a move not drawn in between, at the one before it) is noted, by its number and upload generation;
//   the first draw: that image is still there, not uploaded since, not drawn into, not sparse, and nothing (the CPU or a GPU
//     buffer write) wrote its old storage since its upload; then every byte of the new storage, as an upload there would read
//     it now, equals the old storage's (storages_equal), which is what the image holds. That last compare is the proof: a
//     write into the new storage after the game's thread looked (between Initialize and the first draw) differs there, and
//     the image's upload generation is the one read before the compare, so a write the compare did not see is uploaded after.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <unordered_map>

#include "../render/rx_nvn.h"

namespace tex_move {

constexpr uint64_t kGuestLimit = 1ull << 39;   // (storage above it is a virtual pool's: its pages move apart)

/// The texture flags that change nothing of the storage or the image: IMAGE (0x4, usable as a storage image). The game's re-make
/// reads the flags back without it (f_807981f0: 5,483 of 81,510 moves in a market stand had 0x4 before and 0 after)
constexpr int kFlagsIgnored = 0x4;
/// Whether `now` is `was` made again over another storage: the same description, layout and pool; both storages in the game's
/// own memory, of one size, apart (not overlapping: a slide in place would have changed the old bytes as it copied them)
inline bool same_texture(const nvn_tex& was, const nvn_tex& now) {
    const nvn_texdesc &a = was.d, &b = now.d;
    if (a.target != b.target || a.format != b.format || (a.flags & ~kFlagsIgnored) != (b.flags & ~kFlagsIgnored) || a.samples != b.samples || a.width != b.width ||
        a.height != b.height || a.depth != b.depth || a.levels != b.levels || a.stride != b.stride ||
        a.pkg_block_h != b.pkg_block_h || a.swizzle_r != b.swizzle_r || a.swizzle_g != b.swizzle_g ||
        a.swizzle_b != b.swizzle_b || a.swizzle_a != b.swizzle_a)
        return false;
    if (was.has_layout != now.has_layout || std::memcmp(was.layout, now.layout, sizeof was.layout)) return false;
    const nvn_texlayout &p = was.L, &q = now.L;
    if (p.size != q.size || p.layer_size != q.layer_size || p.align != q.align || p.layers != q.layers || p.bpb != q.bpb ||
        p.tileH != q.tileH || p.tileD != q.tileD)
        return false;
    if (was.pool != now.pool || !p.size || !was.gpu || !now.gpu || was.gpu == now.gpu) return false;
    if (was.gpu >= kGuestLimit || now.gpu >= kGuestLimit || p.size >= kGuestLimit) return false;
    if (was.gpu < now.gpu + p.size && now.gpu < was.gpu + p.size) return false;   // (overlapping)
    return was.serial != now.serial;
}

/// The bytes of two storages of n bytes the same where sampled: the first and the last 4 KB and 32 pieces of 256 bytes spread
/// between them (a copy that did not happen, or another texture's bytes, differ there)
inline bool samples_match(const uint8_t* a, const uint8_t* b, uint64_t n) {
    if (!a || !b) return false;
    const uint64_t edge = n < 4096 ? n : 4096;
    if (std::memcmp(a, b, (size_t)edge) || std::memcmp(a + n - edge, b + n - edge, (size_t)edge)) return false;
    if (n <= 8192) return true;
    constexpr uint64_t kPieces = 32, kPiece = 256;
    const uint64_t step = (n - 2 * edge) / (kPieces + 1);
    if (step < kPiece) return std::memcmp(a + edge, b + edge, (size_t)(n - 2 * edge)) == 0;
    for (uint64_t i = 1; i <= kPieces; i++) {
        const uint64_t at = edge + i * step - kPiece / 2;
        if (std::memcmp(a + at, b + at, (size_t)kPiece)) return false;
    }
    return true;
}

/// What is known of one move, by the new texture's serial
struct Hint {
    uint64_t from_gpu = 0, from_serial = 0;   // (the finalized texture: its storage and serial)
    int state = 0;                            // 0: seen on the game's thread; 1: confirmed at the registration; -1: refused
    uint64_t src_gpu = 0;                     // (confirmed: the image to take, at that storage, by its number and the
    uint32_t src_id = 0;                      // generation of its last upload then)
    uint64_t src_gen = 0;
};

/// The moves seen and not yet taken, by the new texture's serial; the oldest go past `cap`
class Hints {
public:
    explicit Hints(size_t cap = 16384) : cap_(cap) {}
    void add(uint64_t serial, uint64_t from_gpu, uint64_t from_serial) {
        Hint h;
        h.from_gpu = from_gpu, h.from_serial = from_serial;
        if (by_serial_.insert_or_assign(serial, h).second) order_.push_back(serial);
        while (order_.size() > cap_) {
            by_serial_.erase(order_.front());
            order_.pop_front();
        }
    }
    Hint* find(uint64_t serial) {
        auto it = by_serial_.find(serial);
        return it == by_serial_.end() ? nullptr : &it->second;
    }
    void erase(uint64_t serial) { by_serial_.erase(serial); }   // (its place in order_ goes when it is reached)
    size_t size() const { return by_serial_.size(); }

private:
    size_t cap_;
    std::unordered_map<uint64_t, Hint> by_serial_;
    std::deque<uint64_t> order_;
};

/// The image found at a storage under the new texture's key (found false: none)
struct Image {
    bool found = false;
    uint32_t id = 0;
    uint64_t gen = 0;
};
enum class Confirm { none, confirmed, chained, wrong_slot, no_image };
/// The new texture registered, in the replay's order: `prev_serial` is what its slot held before (0: nothing), `at_old` the
/// image at the finalized texture's storage. A move whose old texture was never drawn takes what the move before it noted
inline Confirm confirm(Hints& hints, uint64_t serial, uint64_t prev_serial, const Image& at_old) {
    Hint* h = hints.find(serial);
    if (!h || h->state) return Confirm::none;
    if (prev_serial != h->from_serial) return h->state = -1, Confirm::wrong_slot;
    if (at_old.found) {
        h->src_gpu = h->from_gpu, h->src_id = at_old.id, h->src_gen = at_old.gen, h->state = 1;
        return Confirm::confirmed;
    }
    const Hint* before = hints.find(h->from_serial);
    if (before && before->state == 1) {
        h->src_gpu = before->src_gpu, h->src_id = before->src_id, h->src_gen = before->src_gen, h->state = 1;
        return Confirm::chained;
    }
    return h->state = -1, Confirm::no_image;
}

/// Whether the storages at `a` and `b` hold the same n bytes, compared in pieces read through read(which, gpu, len): the bytes an
/// upload would read there (which: 0 for a, 1 for b, two buffers, so a's piece stays valid while b's is read; null: unreadable,
/// not the same). Every byte: a sampled match is no proof (samples_match turns pairs away early, on the game's thread)
template <class Read>
bool storages_equal(uint64_t a, uint64_t b, uint64_t n, Read read, uint64_t piece = 1ull << 20) {
    if (!n || !piece) return false;
    for (uint64_t at = 0; at < n; at += piece) {
        const uint64_t len = std::min(piece, n - at);
        const uint8_t* p = read(0, a + at, len);
        const uint8_t* q = read(1, b + at, len);
        if (!p || !q || std::memcmp(p, q, (size_t)len)) return false;
    }
    return true;
}

/// The image the confirmed move names, as the cache has it at the first draw
struct Source {
    bool found = false;
    uint32_t id = 0;
    uint64_t upload_gen = 0;
    bool uploaded = false, gpu_written = false, sparse = false, retrying = false;
};
enum class Verdict { take, no_hint, not_confirmed, gone, changed, not_plain, written, differs };
/// Whether the new texture takes the image. `written()`: whether anything wrote the image's old storage since its upload, or
/// a GPU buffer write reached either storage (it reads the page generations); `differs()`: whether the new storage's bytes, as
/// an upload would read them now, are not the old storage's (storages_equal; asked last, when all else holds: it reads both)
template <class Written, class Differs>
Verdict judge(const Hint* h, const Source& s, Written written, Differs differs) {
    if (!h) return Verdict::no_hint;
    if (h->state != 1) return Verdict::not_confirmed;
    if (!s.found || s.id != h->src_id) return Verdict::gone;
    if (s.upload_gen != h->src_gen) return Verdict::changed;
    if (!s.uploaded || s.gpu_written || s.sparse || s.retrying) return Verdict::not_plain;
    if (written()) return Verdict::written;
    if (differs()) return Verdict::differs;
    return Verdict::take;
}

} // namespace tex_move
