// The device addresses of the game's memory that the ray tracing keeps (docs/ray-tracing.md, Persistent instances, "A record never names memory that is gone").
// A hit record of the instance store is written once and read by every frame after it, until its slot is made again (a turn in four): the addresses of the game's
// index and vertex streams in it are those of the buffers the replay bound when it was made. When the replay gives such a buffer back (a mirror, an import, a block
// of a sparse mirror) the record's addresses point at memory that is gone, and the next ray that hits the instance is a GPU page fault.
// The replay keeps a ring of the ranges it gave back (Ring, in numbered order); the scene asks, before every upload of the records, which came since it last looked,
// and a record with an address in one of them is withdrawn: written as "in no buffer" (kWhyAddress), which the shaders answer with the instance's mean albedo, until its
// slot is made again. The check is by range, so a buffer that came back at the same address with other contents does not revive a record. A ring that has been
// overrun since the last look says so (lost): every record that names an address is withdrawn.
// Nothing of Vulkan here (tests/test_rt_addr_guard.cpp builds it).
#pragma once

#include <cstdint>
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "rt_hitrec_math.h"

namespace mkwvk::rt::addr_guard {

/// A range of device addresses that is gone, or about to be (the replay's queue frees the buffer once the GPU is past the work recorded so far)
struct Range {
    uint64_t address = 0, size = 0;   // (size 0: the buffer's address was not known: every address counts)
    uint64_t pool = 0;                // (the guest address of the pool the buffer belonged to)
    uint64_t submission = 0;          // (the replay's submission count when it was given back)
    uint64_t seq = 0;                 // (numbered from 1, in the order they were given back)
    const char* kind = "";            // ("mirror", "import", "sparse block")
    bool unknown() const { return !size; }
    bool holds(uint64_t a) const { return unknown() || (a >= address && a - address < size); }
};

/// The last kCapacity ranges given back
class Ring {
public:
    static constexpr size_t kCapacity = 256;
    uint64_t push(uint64_t address, uint64_t size, uint64_t pool, uint64_t submission, const char* kind) {
        const uint64_t seq = ++last_;
        Range& r = ring_[seq % kCapacity];
        r = {address, size, pool, submission, seq, kind};
        return seq;
    }
    uint64_t last() const { return last_; }
    /// The ranges given back after `seen` (a number last() answered before), oldest first. False: more than the ring holds came since, the oldest are gone
    bool since(uint64_t seen, std::vector<Range>* out) const {
        out->clear();
        if (seen >= last_) return true;
        const bool whole = last_ - seen <= kCapacity;
        for (uint64_t s = whole ? seen + 1 : last_ - kCapacity + 1; s <= last_; s++) out->push_back(ring_[s % kCapacity]);
        return whole;
    }
    /// The newest range that holds the address (a device fault's), or null
    const Range* find(uint64_t address) const {
        for (uint64_t s = last_; s && last_ - s < kCapacity; s--) {
            const Range& r = ring_[s % kCapacity];
            if (!r.unknown() && r.holds(address)) return &r;
        }
        return nullptr;
    }

private:
    Range ring_[kCapacity] = {};
    uint64_t last_ = 0;
};

/// Whether an address is in a range (or the ring lost some: lost, then any address)
inline bool gone(uint64_t address, const std::vector<Range>& ranges, bool lost) {
    if (!address) return false;
    if (lost) return true;
    for (const Range& r : ranges)
        if (r.holds(address)) return true;
    return false;
}

inline uint64_t join(const uint32_t w[2]) { return w[0] | static_cast<uint64_t>(w[1]) << 32; }

/// Whether a record names an address of the game's memory that is gone. A card's (kind 3) index is the card soup of ours, not the game's; the ground's
/// has no streams; every other address the record carries is the game's
inline bool names_gone(const rt_hitrec::Rec& r, const std::vector<Range>& ranges, bool lost) {
    if (!lost && ranges.empty()) return false;
    if (rt_hitrec::kind_of(r) != rt_hitrec::kKindCard && (gone(join(r.index), ranges, lost) || gone(join(r.vertex), ranges, lost))) return true;
    if (gone(join(r.vcol), ranges, lost)) return true;
    for (const auto& s : r.s_addr)
        if (gone(join(s), ranges, lost)) return true;
    return false;
}

/// Whether a record names an address of the game's memory at all (the self-check's count of the rows the guard has something to test)
inline bool names_address(const rt_hitrec::Rec& r) {
    if (rt_hitrec::kind_of(r) != rt_hitrec::kKindCard && (join(r.index) || join(r.vertex))) return true;
    if (join(r.vcol)) return true;
    for (const auto& s : r.s_addr)
        if (join(s)) return true;
    return false;
}

/// The record written in its place: in no buffer. The programs' key stays (it tells which pixels of a picture the instance's are)
inline rt_hitrec::Rec withdrawn(const rt_hitrec::Rec& r) {
    rt_hitrec::Rec n = rt_hitrec::no_texture(rt_hitrec::kWhyAddress, rt_hitrec::class_of(r));
    n.program[0] = r.program[0], n.program[1] = r.program[1];
    return n;
}

/// The device fault's line: whether the address is in a buffer given back (which, and how many submissions ago), else what `live` says (a live mirror, import or
/// bottom level's buffer, found by the caller), else none known
inline std::string describe(uint64_t address, const Ring& ring, uint64_t submission_now, const std::string& live) {
    char text[256];
    if (const Range* r = ring.find(address)) {
        std::snprintf(text, sizeof text, "%#llx is in a %s given back: %#llx..%#llx of pool %#llx, %llu submissions ago",
                      static_cast<unsigned long long>(address), r->kind, static_cast<unsigned long long>(r->address), static_cast<unsigned long long>(r->address + r->size),
                      static_cast<unsigned long long>(r->pool), static_cast<unsigned long long>(submission_now - std::min(submission_now, r->submission)));
        return text;
    }
    if (!live.empty()) {
        std::snprintf(text, sizeof text, "%#llx is in %s", static_cast<unsigned long long>(address), live.c_str());
        return text;
    }
    std::snprintf(text, sizeof text, "%#llx is in no buffer known (not a live mirror or import, not one given back lately, not a bottom level's)", static_cast<unsigned long long>(address));
    return text;
}

}  // namespace mkwvk::rt::addr_guard
