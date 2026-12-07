// (longshot) The mirror syncs by 256-byte blocks, an opt-in experiment for slow PCIe links (RX_VK_SLOW_LINK=1; off for
// everyone unless set; the start's "vk: pcie link:" line, pcie_link.h, says how fast the link is). A mirror sync copies
// each page the CPU wrote since the pool's last sync into its VRAM mirror whole, over the link: 4.9 MB a frame in Hyrule
// Field on an RTX 3060 Laptop at PCIe 3.0 x8 (6.7 GB/s measured), most of each page unchanged. With the switch, a page
// whose blocks' hashes are known sends only the blocks whose hash changed since its last sync, the neighbouring ones as
// one region: 41% of the bytes there, but 3% fewer fps, the hashing costing more than that link saves, and +0 on an x16
// desktop. A slower link (an eGPU, a x4 slot) may gain. The hashes are made while the capture copies the page
// (vk_memory.cpp copy_part), from the bytes the mirror is then given. The idea of copying only changed blocks on a slow
// link is HeyListen's (Sacrappy, GPL-3); no code was taken, it is Longshot's own.
//
// What a skipped block rests on: the mirror still holds what this pool's last sync of the page gave it. So a page is known
// only after a sync that copied it from a capture with its hashes, and the caller forgets it (the next sync copies it whole)
// whenever anything else may have written the mirror there, or made it again: a mirror made, given back or moved to other
// bounds (State's key), a sparse block's fill, the readback refresh, a page synced from live guest memory (the GPU reads
// those bytes later than the CPU could hash them) or kept for the GPU. A pool the GPU writes (a written binding, a pointer's
// guessed range) or with a write-back shadow is never diffed: there a CPU write of a block's old value must still reach the
// mirror over the GPU's words (mem_check.h: a sync that copied only changed words lost the game's counter resets).
// Plain code with no Vulkan calls: tests/test_msync_diff.py runs it.
#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace mkwvk::msync_diff {

constexpr uint32_t kPage = 4096, kBlock = 256, kBlocks = kPage / kBlock, kChunkPages = 512;

namespace detail {
constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull,
                   P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
inline uint64_t rotl(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
inline uint64_t lane(uint64_t acc, uint64_t w) { return rotl(acc + w * P2, 31) * P1; }
inline uint64_t merge(uint64_t h, uint64_t v) { return (h ^ lane(0, v)) * P1 + P4; }
}  // namespace detail

/// A 256-byte block's 64-bit hash: xxHash64's rounds over four lanes, its merge and its final mix (the published
/// algorithm, seed 0, written here). 64 bits, as a changed block taken for unchanged is a wrong picture: at ~1.4 million
/// blocks a second compared, 32 bits would miss one every hour or so
inline uint64_t block_hash(const uint8_t* b) {
    using namespace detail;
    uint64_t v1 = P1 + P2, v2 = P2, v3 = 0, v4 = 0 - P1;
    for (uint32_t at = 0; at < kBlock; at += 32) {
        uint64_t w[4];
        std::memcpy(w, b + at, sizeof w);
        v1 = lane(v1, w[0]), v2 = lane(v2, w[1]), v3 = lane(v3, w[2]), v4 = lane(v4, w[3]);
    }
    uint64_t h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
    h = merge(merge(merge(merge(h, v1), v2), v3), v4) + kBlock;
    h ^= h >> 33, h *= P2, h ^= h >> 29, h *= P3, h ^= h >> 32;
    return h;
}
/// A page's kBlocks hashes, in order
inline void page_hashes(const uint8_t* page, uint64_t* out) {
    for (uint32_t i = 0; i < kBlocks; i++) out[i] = block_hash(page + (uint64_t)i * kBlock);
}

/// A pool's blocks as its mirror has them: each page's hashes, and whether they are known. Made for one mirror at one range
/// (the key): a pool whose mirror or bounds changed starts again with nothing known
struct State {
    uint64_t lo = 0, hi = 0, mirror = 0;   // (the key: the pool's range and its mirror's handle)
    uint64_t first = 0;                    // (lo's page: page numbers in the state count from it)
    uint64_t npages = 0;                   // (the pool's pages)
    std::vector<std::vector<uint64_t>> chunk;   // (kBlocks a page, kChunkPages pages a chunk, each made at its first synced page)
    std::vector<uint64_t> known;           // (a bit a page)
    bool made_for(uint64_t l, uint64_t h, uint64_t m) const { return m && lo == l && hi == h && mirror == m && !known.empty(); }
    /// Nothing known, for this pool's range and mirror
    void reset(uint64_t l, uint64_t h, uint64_t m) {
        lo = l, hi = h, mirror = m, first = l / kPage;
        const uint64_t pages = h > l ? (h + kPage - 1) / kPage - first : 0;
        npages = pages;
        chunk.clear();
        chunk.resize((pages + kChunkPages - 1) / kChunkPages);   // (empty: a pool of 256 MB is not 8 MB of zeros at its first sync)
        known.assign((pages + 63) / 64 + 1, 0);
    }
    /// Nothing at all, its memory let go: made_for answers false until the next reset
    void drop() { *this = State{}; }
    uint64_t pages() const { return npages; }
    /// A page's kBlocks kept hashes (page - first < pages()); its chunk made here, the first time
    uint64_t* kept_of(uint64_t i) {
        std::vector<uint64_t>& c = chunk[i / kChunkPages];
        if (c.empty()) c.assign((size_t)kChunkPages * kBlocks, 0);
        return c.data() + (i % kChunkPages) * kBlocks;
    }
    bool is_known(uint64_t page) const {
        const uint64_t i = page - first;
        return page >= first && i < pages() && (known[i >> 6] >> (i & 63) & 1);
    }
    void forget_page(uint64_t page) {
        const uint64_t i = page - first;
        if (page >= first && i < pages()) known[i >> 6] &= ~(1ull << (i & 63));
    }
    /// The pages a range of the pool (offsets from lo) touches, even in part, forgotten
    void forget(uint64_t off, uint64_t len) {
        if (!len || known.empty()) return;
        const uint64_t a = (lo + off) / kPage, b = (lo + off + len - 1) / kPage;
        for (uint64_t page = a; page <= b; page++) forget_page(page);
    }
};

/// A capture's hashes as they are kept for its pages: the late ones' (copied again after the hashes were made, so their bytes
/// are not the ones hashed) have none. A slot past ok's end has none already
inline void drop_late(std::vector<uint8_t>& ok, const std::vector<uint32_t>& late) {
    for (uint32_t i : late)
        if (i < ok.size()) ok[i] = 0;
}

/// One page's sync by its blocks: now, the kBlocks hashes of what this sync copies into it. A page not known is sent whole,
/// emit(0, kPage); a known one, each run of neighbouring blocks whose hash differs from the kept one, emit(offset in the page,
/// bytes); nothing when none differs. Either way the page is known from now on, with now's hashes. Returns the bytes emitted.
/// A page out of the state's range is sent whole and stays unknown
template <class Emit> uint32_t sync_page(State& s, uint64_t page, const uint64_t* now, Emit&& emit) {
    const uint64_t i = page - s.first;
    if (page < s.first || i >= s.pages()) {
        emit(0u, kPage);
        return kPage;
    }
    uint64_t* kept = s.kept_of(i);
    const bool known = s.known[i >> 6] >> (i & 63) & 1;
    uint32_t sent = 0;
    if (!known) {
        emit(0u, kPage);
        sent = kPage;
    } else {
        for (uint32_t b = 0; b < kBlocks;) {
            if (kept[b] == now[b]) {
                b++;
                continue;
            }
            uint32_t e = b + 1;
            while (e < kBlocks && kept[e] != now[e]) e++;
            emit(b * kBlock, (e - b) * kBlock);
            sent += (e - b) * kBlock;
            b = e;
        }
    }
    std::memcpy(kept, now, kBlocks * sizeof(uint64_t));
    s.known[i >> 6] |= 1ull << (i & 63);
    return sent;
}

}  // namespace mkwvk::msync_diff
