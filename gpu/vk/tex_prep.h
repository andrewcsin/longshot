// (longshot, smoothness) A texture's first upload prepared on worker threads as the game makes it: the rules (vk_texture.cpp,
// RX_VK_TEX_PREP; no Vulkan here; tests/test_tex_prep.py).
//
// Every texture's whole first life ran on the one replay thread inside the first frame that samples it: its image, then its
// storage read (as submitted), hashed (ASTC, for decoded images used again) and copied into staging (ASTC, for the GPU's decoder)
// or unswizzled into staging on the CPU (native BC, uncompressed under 8 MB). Yet the game hands its final bytes over at
// nvnTextureInitialize (it memcpys all the levels into its heap, then initializes and registers at once), for 77 % of the
// asset megabytes 200 ms or more before their first draw (46 % over 5 s). Here worker threads take each texture as the game
// makes it, copy its storage once, hash the copy (the same XXH64 in the same 64 MB pieces as the upload's hash for ASTC reuse)
// and lay it out in a host buffer of its own: an ASTC texture's layers as the decoder reads them, a BC or uncompressed one
// unswizzled level by level and layer by layer. The first upload then hashes the storage as it always read it (as submitted:
// the pages a capture kept, the rest from guest memory) and, only where that hash is the worker's, records its copies or
// decoder dispatches from the worker's buffer: no staging copy, no unswizzle on the replay thread. Anything else (a hash that
// differs: the game wrote the storage since; a texture not prepared yet; a shape the worker did not foresee) is today's path.
//
// Exactness: the bytes the replay would have read are the bytes hashed at the first upload; the worker's buffer was made from
// the bytes it hashed. Equal hashes (64 bits) = the same bytes, as the decoded-ASTC reuse already relies on. One read of
// today's CPU route is not "as submitted": a level whose span runs past the storage's end reads the part inside it from guest
// memory as it is (zero past the end); such a level is taken only when no page of that part is kept by a capture (then both
// reads are the same). RX_VK_TEX_PREP=2 also does each upload today's way and compares the bytes (a check).
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

#include "astc_reuse.h"

namespace tex_prep {

/// What the worker prepares a texture for: none, the CPU route (unswizzled blocks), or the GPU's ASTC decoder (its blocks)
enum class Kind : uint8_t { none, cpu, astc };

// NVN texture targets (nvn_api.h) and flags
constexpr int kTarget2D = 0x1, kTarget2DArray = 0x4, kTargetCube = 0x8, kTargetCubeArray = 0x9;
/// display 0x1, video decode 0x2, compressible 0x8, sparse 0x20, adaptive zcull 0x80, depth16 fast clear 0x100: a render
/// target's storage (the GPU fills it; nothing of the CPU's to prepare); linear 0x10 / linear render target 0x40 apart
constexpr int kTargetFlags = 0x1 | 0x2 | 0x8 | 0x20 | 0x80 | 0x100;
constexpr int kLinearFlags = 0x10 | 0x40;
constexpr uint64_t kGuestLimit = 1ull << 39;   // (above: a virtual pool's storage, whose pages move)
/// The CPU route's textures: at most 32 MB; an uncompressed one from 8 MB is the GPU unswizzle's (upload_unswizzle_gpu)
constexpr uint64_t kCpuMax = 32ull << 20, kGpuUnswizzleFrom = 8ull << 20;
/// ASTC: at most 256 MB (Kokiri's terrain arrays are 56.5 MB)
constexpr uint64_t kAstcMax = 256ull << 20;
/// The upload's hash for ASTC reuse goes through the storage in pieces of this size (reuse_upload)
constexpr uint64_t kHashPiece = 64ull << 20;

/// The format as vk_texture.cpp sees it: known (has a Vulkan format), ASTC (decoded), depth, widened (RGB made RGBA on the
/// way), the bytes and texels of a block
struct Format {
    bool known = false, astc = false, depth = false, widened = false;
    int bpb = 0, block_w = 1, block_h = 1;
};

/// The image's layers as create() makes them for these targets (2D images only); 0: a target the worker leaves alone (1D,
/// 3D, rectangles, multisampled, buffers)
inline uint32_t layers_of(int target, uint32_t depth) {
    switch (target) {
    case kTarget2D: return 1;
    case kTarget2DArray: return std::max(1u, depth);
    case kTargetCube: return 6;
    case kTargetCubeArray: return std::max(6u, depth);
    default: return 0;
    }
}

/// The storage levels create() keeps (before any top levels left out): the description's, at most a full chain
inline uint32_t levels_of(uint32_t levels, uint32_t width, uint32_t height) {
    uint32_t m = std::max({1u, width, height}), full = 1;
    while (m >>= 1) full++;
    return std::clamp(levels, 1u, full);
}

/// Which texture a worker prepares, and for which route. contiguous: its whole storage is one run of guest memory
inline Kind kind_of(const Format& f, int target, int flags, int samples, uint32_t depth, uint64_t gpu, uint64_t size,
                    bool contiguous) {
    if (!f.known || f.bpb <= 0 || !gpu || !size || gpu >= kGuestLimit || gpu + size > kGuestLimit || !contiguous) return Kind::none;
    if (samples > 1 || (flags & (kTargetFlags | kLinearFlags)) || !layers_of(target, depth)) return Kind::none;
    if (f.astc) return size <= kAstcMax ? Kind::astc : Kind::none;
    if (f.depth || f.widened || size > kCpuMax) return Kind::none;
    if (f.block_w == 1 && f.block_h == 1 && size >= kGpuUnswizzleFrom) return Kind::none;
    return Kind::cpu;
}

/// The storage hashed as the upload hashes it for ASTC reuse: in kHashPiece pieces, each folded into the running hash.
/// read(at, n): the n bytes from at
template <class Read>
inline uint64_t hash_storage(uint64_t total, Read&& read) {
    astc_reuse::Hasher h;
    for (uint64_t at = 0; at < total; at += kHashPiece) {
        const uint64_t n = std::min(kHashPiece, total - at);
        h.add(read(at, n), n);
    }
    return h.h;
}

/// An ASTC texture's buffer: its layers one after the other, each whole from its start (the levels the image keeps start
/// inside it), a layer every `stride` bytes, zero past the storage's end. The decoder binds ranges at offsets of whole layers
/// plus a level's offset, so a layer's size must be a multiple of the binding alignment; false when it is not, or the layout
/// says nothing of a layer. layer_size: the layout's (one layer: the storage's size, if larger)
inline bool astc_layout(uint64_t total, uint32_t layers, uint64_t layer_size, uint64_t align, uint64_t* stride, uint64_t* bytes) {
    if (!layers || !align) return false;
    const uint64_t ls = layers > 1 ? layer_size : std::max(layer_size, total);
    if (!ls || (ls % align) || (ls & 15)) return false;
    *stride = ls;
    *bytes = std::max<uint64_t>((uint64_t)layers * ls, total);
    return true;
}

/// Where the next piece goes in a buffer: `at` rounded up to 16 bytes (a block's size, and a copy's offset alignment)
inline uint64_t place(uint64_t at) { return (at + 15) & ~15ull; }

/// One level and layer of a CPU-route texture in the worker's buffer
struct Sub {
    uint32_t level = 0, layer = 0;   // (the storage's level)
    uint64_t src_off = 0, span = 0;  // (the bytes of the storage the CPU route reads for it; past the storage's end: zero)
    uint64_t out = 0, out_bytes = 0; // (its unswizzled blocks in the buffer)
    uint32_t tw = 0, th = 0, td = 0, tile_h = 0, tile_d = 0;
};
/// A level and layer whose span runs past the storage's end: the CPU route reads its part inside the storage from guest memory
/// as it is, not as submitted
inline bool runs_past(const Sub& s, uint64_t total) { return s.src_off + s.span > total; }

/// The first upload's verdict on a prepared texture: the hash of what it reads now, and for the CPU route whether a part read
/// from guest memory as it is (runs_past) has pages a capture keeps (then the two reads may differ: not taken)
enum class Use : uint8_t { take, differs, live_read_kept };
inline Use judge(uint64_t prepared_hash, uint64_t read_hash, bool live_part_kept) {
    if (prepared_hash != read_hash) return Use::differs;
    if (live_part_kept) return Use::live_read_kept;
    return Use::take;
}

/// The textures prepared and not yet taken, by their serial (one per nvn_tex initialization), oldest first. Room: the bytes
/// their buffers may hold together; a new one past it lets the oldest go (an arrival draws what the loading before it made:
/// the newest). Item: anything movable the caller frees when it is handed back
template <class Item>
class Ready {
public:
    explicit Ready(uint64_t room) : room_(room) {}
    /// A prepared one: what had to go for its room (or itself, larger than the whole room) appended to `out`
    void add(uint64_t serial, uint64_t bytes, int64_t now_ms, Item item, std::vector<Item>& out) {
        if (bytes > room_) {
            out.push_back(std::move(item));
            dropped_room_++;
            return;
        }
        while (bytes_ + bytes > room_ && !order_.empty()) drop_front(out), dropped_room_++;
        if (auto it = by_serial_.find(serial); it != by_serial_.end()) {   // (one serial is prepared once; a repeat replaces it)
            bytes_ -= it->second.bytes;
            out.push_back(std::move(it->second.item));
            by_serial_.erase(it);
        }
        order_.push_back({serial, ++seq_});
        by_serial_.emplace(serial, Entry{std::move(item), bytes, now_ms, seq_});
        bytes_ += bytes;
    }
    /// The first upload's: taken out (true), or none ready
    bool take(uint64_t serial, Item* item) {
        auto it = by_serial_.find(serial);
        if (it == by_serial_.end()) return false;
        *item = std::move(it->second.item);
        bytes_ -= it->second.bytes;
        by_serial_.erase(it);
        return true;
    }
    /// The game finalized it: handed back (true) when it was ready
    bool gone(uint64_t serial, std::vector<Item>& out) {
        Item item;
        if (!take(serial, &item)) return false;
        out.push_back(std::move(item));
        return true;
    }
    /// The ones prepared more than max_ms ago handed back: how many
    int age(int64_t now_ms, int64_t max_ms, std::vector<Item>& out) {
        int n = 0;
        while (!order_.empty()) {
            auto it = by_serial_.find(order_.front().serial);
            if (it != by_serial_.end() && it->second.seq == order_.front().seq && now_ms - it->second.made_ms <= max_ms) break;
            if (it != by_serial_.end() && it->second.seq == order_.front().seq) n++;
            drop_front(out);
        }
        return n;
    }
    uint64_t bytes() const { return bytes_; }
    size_t size() const { return by_serial_.size(); }
    int64_t dropped_for_room() const { return dropped_room_; }

private:
    struct Entry {
        Item item;
        uint64_t bytes;
        int64_t made_ms;
        uint64_t seq;
    };
    struct Order {
        uint64_t serial, seq;
    };
    /// The front of the order handed back if it is still the entry it names (taken or replaced ones are skipped)
    void drop_front(std::vector<Item>& out) {
        const Order o = order_.front();
        order_.pop_front();
        auto it = by_serial_.find(o.serial);
        if (it == by_serial_.end() || it->second.seq != o.seq) return;
        bytes_ -= it->second.bytes;
        out.push_back(std::move(it->second.item));
        by_serial_.erase(it);
    }
    uint64_t room_, bytes_ = 0, seq_ = 0;
    int64_t dropped_room_ = 0;
    std::deque<Order> order_;
    std::unordered_map<uint64_t, Entry> by_serial_;
};

/// How many worker threads: RX_VK_TEX_PREP_THREADS when set (1-8), else one, two from 8 usable CPUs (they run below normal
/// priority: the game's threads and the renderer's first)
inline unsigned workers(int asked, unsigned usable_cpus) {
    if (asked > 0) return (unsigned)std::min(asked, 8);
    return usable_cpus >= 8 ? 2u : 1u;
}

/// Whether the workers prepare textures (RX_VK_TEX_PREP: 0 off, 1 on, 2 on and checked; sw -1: unset). Unset, it follows the
/// usable CPUs: on with 8 or fewer, where the first uploads on the replay thread made the arrivals' longest frames (4 cores
/// measured: smoother arrivals), off with more (16 cores measured: no change in the frames, and the prepared buffers' memory)
constexpr int mode(int sw, unsigned usable_cpus) { return sw >= 0 ? sw : usable_cpus <= 8 ? 1 : 0; }

}  // namespace tex_prep
