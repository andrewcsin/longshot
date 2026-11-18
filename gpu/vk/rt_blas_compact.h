// Bottom-level compaction's bookkeeping (docs/ray-tracing.md, "Compacting the bottom levels"): which structure waits for its compacted size, which is being copied, which is swapped in and when the old one may be
// destroyed. Pure logic for tests/test_rt_blas_compact.cpp; vk_rt_scene.cpp makes the Vulkan calls it names. Nothing of Vulkan here. OFF unless blascompact=1.
//
// The life of an entry (a bottom level built with ALLOW_COMPACTION by a build the word asked for):
//   kBuilt   -> after `query_after` frames (its build has long run) a query slot is given and the size is asked for      -> kQueried
//   kQueried -> the size comes back (available): smaller by enough -> kSized; else skipped (kNotSmaller); not back in `query_timeout` frames -> skipped (kQueryTimeout)
//   kSized   -> a destination of that size is made and the copy recorded                                                   -> kCopying (the scene reports a refusal: kNoRoom)
//   kCopying -> `swap_after` frames later the copy has run: the scene swaps the structure in, its rows are written again, the old one is destroyed `old_free_after` frames on -> kDone
// A model let go (kDropped), rebuilt from changed memory (kRebuilt) or the word switched off (kDisabled) cancels what is pending. A copy already recorded is let to finish and its destination destroyed, never swapped in.
// A query slot a cancelled entry held may still be written by the GPU: it comes back to the free list `quarantine` frames later, not at once.
#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace mkwvk::rt::blas_compact {

enum class Phase : uint8_t { kBuilt, kQueried, kSized, kCopying, kDone };
enum class Skip : uint8_t { kNotSmaller, kQueryTimeout, kDropped, kDisabled, kRebuilt, kNoRoom, kFailed, kCount };
inline const char* skip_name(Skip s) {
    static const char* const n[] = {"not smaller by enough", "the size query never returned", "the model was let go while pending", "the word was switched off", "rebuilt from changed memory while pending", "no room for the copy", "the size came back 0"};
    return n[static_cast<int>(s)];
}

struct Limits {
    uint32_t slots = 256;             // (the query pool's size)
    uint32_t queries_per_frame = 16;
    uint32_t copies_per_frame = 8;
    uint64_t query_after = 3;         // (frames after the build before the size is asked: its build has run)
    uint64_t query_timeout = 120;     // (frames a size may take)
    uint64_t swap_after = 4;          // (frames after the copy was recorded before the new structure is swapped in)
    uint64_t old_free_after = 8;      // (frames after the swap before the old structure is destroyed: the rows that hold its address are written again next frame, and the top level built from them is done by then; the scene's later() waits 8 more)
    uint64_t quarantine = 8;          // (frames a cancelled entry's query slot is kept back)
    uint64_t min_saving_pct = 15, min_saving_bytes = 32768;
};

struct Entry {
    uint64_t id = 0;
    Phase phase = Phase::kBuilt;
    uint64_t bytes = 0, built = 0, asked = 0, copied = 0, compact = 0;
    int32_t slot = -1;
    bool swapped = false;   // (the structure in place is the compacted one)
};

struct Counters {
    uint64_t added = 0, queried = 0, compacted = 0, saved = 0, copies = 0;
    uint64_t skipped[static_cast<int>(Skip::kCount)] = {};
    uint64_t skipped_total() const {
        uint64_t n = 0;
        for (const uint64_t v : skipped) n += v;
        return n;
    }
};

/// What the scene does with a cancelled entry: nothing, or destroy the destination it made for a copy already recorded (after the frames in flight)
struct Cancel {
    bool known = false;
    bool discard_destination = false;
};

class Compactor {
public:
    Limits limits;
    Counters counters;

    bool enabled() const { return on_; }
    /// Switched off: nothing new is asked; the sizes asked for and not back, and those sized but not copied, are given up; a copy already recorded finishes and is swapped in
    void set_enabled(bool on, uint64_t frame) {
        if (on == on_) return;
        on_ = on;
        if (on) return;
        for (auto& kv : entries_) {
            Entry& e = kv.second;
            if (e.phase == Phase::kQueried || e.phase == Phase::kSized) {
                release_slot(e, frame);
                skip(e, Skip::kDisabled);
            } else if (e.phase == Phase::kBuilt) {
                e.phase = Phase::kDone;   // (never asked: nothing to undo; counted as skipped)
                counters.skipped[static_cast<int>(Skip::kDisabled)]++;
            }
        }
    }
    /// A bottom level built with ALLOW_COMPACTION: returns its id (0 when the word is off)
    uint64_t add(uint64_t bytes, uint64_t frame) {
        if (!on_) return 0;
        Entry e;
        e.id = ++last_id_;
        e.bytes = bytes, e.built = frame;
        entries_[e.id] = e;
        counters.added++;
        return e.id;
    }
    /// The ids whose size is to be asked for this frame, each with a slot of the query pool (at most queries_per_frame, lowest id first)
    std::vector<std::pair<uint64_t, uint32_t>> to_query(uint64_t frame) {
        std::vector<std::pair<uint64_t, uint32_t>> out;
        if (!on_) return out;
        release_quarantined(frame);
        std::vector<uint64_t> ready;
        for (const auto& kv : entries_)
            if (kv.second.phase == Phase::kBuilt && frame >= kv.second.built + limits.query_after) ready.push_back(kv.first);
        std::sort(ready.begin(), ready.end());
        for (const uint64_t id : ready) {
            if (out.size() >= limits.queries_per_frame) break;
            const int32_t slot = take_slot();
            if (slot < 0) break;
            Entry& e = entries_[id];
            e.phase = Phase::kQueried, e.slot = slot, e.asked = frame;
            counters.queried++;
            out.push_back({id, static_cast<uint32_t>(slot)});
        }
        return out;
    }
    /// The entries waiting for their size, to be polled
    std::vector<std::pair<uint64_t, uint32_t>> asked() const {
        std::vector<std::pair<uint64_t, uint32_t>> out;
        for (const auto& kv : entries_)
            if (kv.second.phase == Phase::kQueried) out.push_back({kv.first, static_cast<uint32_t>(kv.second.slot)});
        std::sort(out.begin(), out.end());
        return out;
    }
    /// A poll's answer: `available` false is not back yet
    void result(uint64_t id, bool available, uint64_t compact_bytes, uint64_t frame) {
        const auto it = entries_.find(id);
        if (it == entries_.end() || it->second.phase != Phase::kQueried) return;
        Entry& e = it->second;
        if (!available) {
            if (frame - e.asked > limits.query_timeout) {
                release_slot(e, frame);
                skip(e, Skip::kQueryTimeout);
            }
            return;
        }
        release_slot_now(e);   // (the answer is back: the slot is free at once)
        if (compact_bytes == 0) return skip(e, Skip::kFailed);
        const uint64_t saved = e.bytes > compact_bytes ? e.bytes - compact_bytes : 0;
        if (saved < limits.min_saving_bytes || saved * 100 < e.bytes * limits.min_saving_pct) return skip(e, Skip::kNotSmaller);
        e.phase = Phase::kSized, e.compact = compact_bytes;
    }
    /// The entries to copy this frame: (id, the size of the destination), at most copies_per_frame
    std::vector<std::pair<uint64_t, uint64_t>> to_copy() {
        std::vector<std::pair<uint64_t, uint64_t>> out;
        if (!on_) return out;
        std::vector<uint64_t> ready;
        for (const auto& kv : entries_)
            if (kv.second.phase == Phase::kSized) ready.push_back(kv.first);
        std::sort(ready.begin(), ready.end());
        for (const uint64_t id : ready) {
            if (out.size() >= limits.copies_per_frame) break;
            out.push_back({id, entries_[id].compact});
        }
        return out;
    }
    /// The scene's answer to a copy: recorded (the destination made and the copy in the command buffer), or refused (no room for the destination)
    void copy_recorded(uint64_t id, bool recorded, uint64_t frame) {
        const auto it = entries_.find(id);
        if (it == entries_.end() || it->second.phase != Phase::kSized) return;
        if (!recorded) return skip(it->second, Skip::kNoRoom);
        it->second.phase = Phase::kCopying, it->second.copied = frame;
        counters.copies++;
    }
    /// The entries whose copy has run: the scene swaps each in
    std::vector<uint64_t> to_swap(uint64_t frame) const {
        std::vector<uint64_t> out;
        for (const auto& kv : entries_)
            if (kv.second.phase == Phase::kCopying && frame >= kv.second.copied + limits.swap_after) out.push_back(kv.first);
        std::sort(out.begin(), out.end());
        return out;
    }
    /// Swapped in: counted, and the frame from which the old structure may be destroyed is returned
    uint64_t swapped(uint64_t id, uint64_t frame) {
        const auto it = entries_.find(id);
        if (it == entries_.end() || it->second.phase != Phase::kCopying) return 0;
        Entry& e = it->second;
        counters.compacted++;
        counters.saved += e.bytes > e.compact ? e.bytes - e.compact : 0;
        e.phase = Phase::kDone, e.swapped = true, e.bytes = e.compact;
        return frame + limits.old_free_after;
    }
    /// The model was let go. A copy already recorded: its destination is to be destroyed by the scene
    Cancel dropped(uint64_t id, uint64_t frame) { return cancel(id, frame, Skip::kDropped, true); }
    /// Rebuilt from changed memory: what was pending is void and the entry starts again from kBuilt (the scene builds it again with the flag). `was_compacted`: the structure in place is the smaller one, made for the content
    /// it had: the scene destroys it whole and makes a full-size one, then adds the entry again
    Cancel rebuilt(uint64_t id, uint64_t frame, bool* was_compacted) {
        *was_compacted = false;
        const auto it = entries_.find(id);
        if (it == entries_.end()) return {};
        if (it->second.swapped) {
            *was_compacted = true;
            Cancel c;
            c.known = true;
            entries_.erase(it);
            return c;
        }
        Cancel c = cancel(id, frame, Skip::kRebuilt, false);
        Entry& e = entries_[id];
        e.phase = Phase::kBuilt, e.built = frame, e.slot = -1, e.compact = 0;
        return c;
    }
    Phase phase(uint64_t id) const {
        const auto it = entries_.find(id);
        return it == entries_.end() ? Phase::kDone : it->second.phase;
    }
    bool known(uint64_t id) const { return entries_.count(id) != 0; }
    uint32_t slots_free() const { return static_cast<uint32_t>(free_.size()) + (limits.slots - never_given_); }
    uint32_t slots_quarantined() const { return static_cast<uint32_t>(quarantine_.size()); }
    uint32_t slots_in_use() const { return in_use_; }
    size_t pending() const {
        size_t n = 0;
        for (const auto& kv : entries_) n += kv.second.phase != Phase::kDone;
        return n;
    }

private:
    bool on_ = false;
    uint64_t last_id_ = 0;
    std::unordered_map<uint64_t, Entry> entries_;
    std::vector<uint32_t> free_;
    std::vector<std::pair<uint64_t, uint32_t>> quarantine_;   // (the frame it may be taken again, the slot)
    uint32_t never_given_ = 0, in_use_ = 0;

    int32_t take_slot() {
        if (!free_.empty()) {
            const uint32_t s = free_.back();
            free_.pop_back();
            in_use_++;
            return static_cast<int32_t>(s);
        }
        if (never_given_ >= limits.slots) return -1;
        in_use_++;
        return static_cast<int32_t>(never_given_++);
    }
    void release_slot_now(Entry& e) {
        if (e.slot >= 0) free_.push_back(static_cast<uint32_t>(e.slot)), in_use_--;
        e.slot = -1;
    }
    void release_slot(Entry& e, uint64_t frame) {   // (the query may still be written: kept back)
        if (e.slot >= 0) quarantine_.push_back({frame + limits.quarantine, static_cast<uint32_t>(e.slot)}), in_use_--;
        e.slot = -1;
    }
    void release_quarantined(uint64_t frame) {
        for (size_t i = 0; i < quarantine_.size();) {
            if (frame >= quarantine_[i].first) {
                free_.push_back(quarantine_[i].second);
                quarantine_[i] = quarantine_.back();
                quarantine_.pop_back();
            } else {
                i++;
            }
        }
    }
    void skip(Entry& e, Skip why) {
        counters.skipped[static_cast<int>(why)]++;
        e.phase = Phase::kDone;
    }
    Cancel cancel(uint64_t id, uint64_t frame, Skip why, bool erase) {
        Cancel c;
        const auto it = entries_.find(id);
        if (it == entries_.end()) return c;
        c.known = true;
        Entry& e = it->second;
        if (e.phase == Phase::kQueried) release_slot(e, frame), skip(e, why);
        else if (e.phase == Phase::kSized) skip(e, why);
        else if (e.phase == Phase::kCopying) c.discard_destination = true, skip(e, why);
        if (erase) entries_.erase(it);
        return c;
    }
};

}   // namespace mkwvk::rt::blas_compact
