// (longshot) Hot-path helpers for replay(), begin_recording(), and draw_begin_recording() (RX_VK_REPLAY_FAST).
// Standalone header with no Vulkan or Device/NvnState dependencies so unit tests can exercise it directly.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

namespace mkwvk::replay_fast {

inline thread_local int t_mode = 1;   // 0 = baseline, 1 = fast, 2 = check
inline thread_local uint64_t t_recordings = 0;

inline std::atomic<uint64_t> g_checks{0};
inline std::atomic<uint64_t> g_mismatches{0};
inline std::atomic<bool> g_check_ever{false};

/// Parse RX_VK_REPLAY_FAST: 0/false/off/no -> 0, "check" -> 2, unset/empty/other -> 1.
inline int parse_env(const char* e) {
    if (!e || !*e) return 1;
    if (std::strcmp(e, "check") == 0) return 2;
    if (std::strcmp(e, "0") == 0 || std::strcmp(e, "false") == 0 || std::strcmp(e, "off") == 0 ||
        std::strcmp(e, "no") == 0)
        return 0;
    return 1;
}

inline int mode() { return t_mode; }
inline bool enabled() { return t_mode != 0; }
inline bool checking() { return t_mode == 2; }

/// Latch mode for the current recording and log parity telemetry every ~60 recordings in check mode.
template <class LogFn>
inline void begin_recording(int mode, LogFn&& log_fn) {
    t_mode = mode < 0 ? 0 : mode > 2 ? 2 : mode;
    if (t_mode == 2) g_check_ever.store(true, std::memory_order_relaxed);
    const uint64_t rec = ++t_recordings;
    if (t_mode == 2 && (rec % 60) == 0) {
        log_fn(g_checks.load(std::memory_order_relaxed), g_mismatches.load(std::memory_order_relaxed));
    }
}

inline void record_check(bool ok) {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!ok) g_mismatches.fetch_add(1, std::memory_order_relaxed);
}

template <class LogFn>
inline void teardown_log(LogFn&& log_fn) {
    if (g_check_ever.load(std::memory_order_relaxed) || g_checks.load(std::memory_order_relaxed) > 0 ||
        g_mismatches.load(std::memory_order_relaxed) > 0) {
        log_fn(g_checks.load(std::memory_order_relaxed), g_mismatches.load(std::memory_order_relaxed));
    }
}

/// Hint the CPU to fetch the next ring command header while the current op executes.
[[gnu::always_inline]] inline void prefetch_op(const void* p) {
#if defined(__GNUC__) || defined(__clang__)
    __builtin_prefetch(p, 0, 3);
#else
    (void)p;
#endif
}

/// Branchless single-test comparison of a UBO/SSBO binding against the stored slot.
[[gnu::always_inline]] inline bool buf_unchanged(int32_t stage, int32_t index, uint64_t addr, uint64_t size,
                                                 int32_t nstage, int32_t nindex, uint64_t naddr, uint64_t nsize) {
    const uint64_t si_diff =
        ((uint64_t)(uint32_t)(stage ^ nstage) << 32) | (uint64_t)(uint32_t)(index ^ nindex);
    return ((addr ^ naddr) | (size ^ nsize) | si_diff) == 0;
}

/// Compare n stored 64-bit handles against an aligned uint64_t array, fast-pathing n == 1.
[[gnu::always_inline]] inline bool handles_unchanged(const uint64_t* have, const uint64_t* next, int n) {
    if (n <= 0) return n == 0;
    if (n == 1) return have[0] == next[0];
    for (int i = 0; i < n; i++)
        if (have[i] != next[i]) return false;
    return true;
}

/// Compare n stored 64-bit handles against raw stream bytes (avoids 280-byte temp copy/memset).
[[gnu::always_inline]] inline bool handles_unchanged_bytes(const uint64_t* have, const uint8_t* next_bytes, int n) {
    if (n <= 0) return n == 0;
    if (n == 1) {
        uint64_t v;
        std::memcpy(&v, next_bytes, sizeof v);
        return have[0] == v;
    }
    for (int i = 0; i < n; i++) {
        uint64_t v;
        std::memcpy(&v, next_bytes + (size_t)i * sizeof v, sizeof v);
        if (have[i] != v) return false;
    }
    return true;
}

struct BindBufsHdr {
    int32_t ssbo, stage, first, n;
    uint64_t src;
};

struct BindHandlesHdr {
    int32_t stage, first, n, pad_;
    uint64_t src;
};

/// Fast path for single-viewport NOP_VIEWPORTS records; returns false to fall back to baseline.
[[gnu::always_inline]] inline bool apply_viewports_fast(float (*viewport)[4], const uint8_t* a, size_t avail) {
    if (avail < 24) return false;
    int32_t vn[2];
    std::memcpy(vn, a, sizeof vn);
    if (vn[1] != 1 || (unsigned)vn[0] >= 16u) return false;
    std::memcpy(viewport[vn[0]], a + 8, 16);
    return true;
}

/// Fast path for NOP_BIND_VATTR on exact-sized records; returns false to fall back to baseline.
[[gnu::always_inline]] inline bool apply_bind_vattr_fast(uint32_t* vattr, int& nvattr, const uint8_t* a,
                                                         size_t avail) {
    if (avail < 8) return false;
    int32_t vn[2];
    std::memcpy(vn, a, sizeof vn);
    if (vn[1] < 0 || vn[1] > 16 || avail < 8 + (size_t)vn[1] * 4) return false;
    std::memset(vattr, 0, 16 * sizeof(uint32_t));
    if (vn[1]) std::memcpy(vattr, a + 8, (size_t)vn[1] * 4);
    nvattr = vn[1];
    return true;
}

/// Fast path for NOP_BIND_VSTREAM on exact-sized records; returns false to fall back to baseline.
template <class VStream>
[[gnu::always_inline]] inline bool apply_bind_vstream_fast(VStream* vstream, const uint8_t* a, size_t avail) {
    static_assert(sizeof(VStream) == 8);
    if (avail < 8) return false;
    int32_t vn[2];
    std::memcpy(vn, a, sizeof vn);
    if (vn[1] < 0 || vn[1] > 16 || avail < 8 + (size_t)vn[1] * 8) return false;
    if (vn[1] == 1) std::memcpy(&vstream[0], a + 8, 8);
    else if (vn[1]) std::memcpy(vstream, a + 8, (size_t)vn[1] * 8);
    return true;
}

/// Fast path for NOP_BIND_VBUF on exact-sized records; returns false to fall back to baseline.
template <class VBuf>
[[gnu::always_inline]] inline bool apply_bind_vbuf_fast(VBuf* vbuf, const uint8_t* a, size_t avail) {
    static_assert(sizeof(VBuf) == 16);
    if (avail < 8) return false;
    int32_t vn[2];
    std::memcpy(vn, a, sizeof vn);
    if (vn[1] < 0 || vn[1] > 16 || avail < 8 + (size_t)vn[1] * 16) return false;
    if (vn[1] == 1 && (unsigned)vn[0] < 16u) {
        std::memcpy(&vbuf[vn[0]], a + 8, 16);
        return true;
    }
    if (vn[0] >= 0 && vn[0] < 16) {
        const int k = vn[1] < (16 - vn[0]) ? vn[1] : (16 - vn[0]);
        if (k > 0) std::memcpy(&vbuf[vn[0]], a + 8, (size_t)k * 16);
    }
    return true;
}

/// Fast path for NOP_BIND_BUFS (n == 1 & n > 1) on exact-sized records; returns false to fall back to baseline.
template <class BufSlot>
[[gnu::always_inline]] inline bool apply_bind_bufs_fast(BufSlot (*ubos)[16], BufSlot (*ssbos)[16],
                                                        uint64_t* ubo_gen, uint64_t* ssbo_gen,
                                                        uint64_t& bind_gen, int max_stages,
                                                        const uint8_t* a, size_t avail) {
    if (avail < sizeof(BindBufsHdr)) return false;
    BindBufsHdr bh;
    std::memcpy(&bh, a, sizeof bh);
    const int cnt = bh.n < 0 ? 0 : bh.n > 16 ? 16 : bh.n;
    if (avail < sizeof(BindBufsHdr) + (size_t)cnt * 16) return false;
    if ((unsigned)bh.stage >= (unsigned)max_stages) return true;
    BufSlot* arr = (bh.ssbo ? ssbos : ubos)[bh.stage];
    uint64_t& gen_slot = (bh.ssbo ? ssbo_gen : ubo_gen)[bh.stage];
    if (cnt == 1) {
        if ((unsigned)bh.first < 16u) {
            uint64_t addr, size;
            std::memcpy(&addr, a + 24, sizeof addr);
            std::memcpy(&size, a + 32, sizeof size);
            BufSlot& u = arr[bh.first];
            if (!buf_unchanged(u.stage, u.index, u.addr, u.size, bh.stage, bh.first, addr, size)) {
                bind_gen++;
                gen_slot = bind_gen;
                u.stage = bh.stage, u.index = bh.first, u.addr = addr, u.size = size;
            }
        }
    } else {
        for (int i = 0; i < cnt; i++) {
            const int index = bh.first + i;
            if ((unsigned)index >= 16u) continue;
            uint64_t addr, size;
            std::memcpy(&addr, a + 24 + (size_t)i * 16, sizeof addr);
            std::memcpy(&size, a + 24 + (size_t)i * 16 + 8, sizeof size);
            BufSlot& u = arr[index];
            if (!buf_unchanged(u.stage, u.index, u.addr, u.size, bh.stage, index, addr, size)) {
                bind_gen++;
                gen_slot = bind_gen;
                u.stage = bh.stage, u.index = index, u.addr = addr, u.size = size;
            }
        }
    }
    return true;
}

/// Fast path for NOP_BIND_TEX / NOP_BIND_SAMP / NOP_BIND_IMG (kind: 0=tex, 1=samp, 2=img); returns false to fall back.
[[gnu::always_inline]] inline bool apply_bind_handles_fast(uint64_t (*tex)[128], uint64_t (*samp)[128],
                                                           uint64_t (*img)[32], uint64_t* tex_gen,
                                                           uint64_t& bind_gen, int max_stages, int kind,
                                                           const uint8_t* a, size_t avail) {
    if (avail < sizeof(BindHandlesHdr)) return false;
    BindHandlesHdr bh;
    std::memcpy(&bh, a, sizeof bh);
    if (bh.stage < 0 || bh.stage >= max_stages || bh.first < 0) return true;
    uint64_t* to = kind == 0 ? tex[bh.stage] : kind == 1 ? samp[bh.stage] : img[bh.stage];
    const int lim = kind == 2 ? 32 : 128;
    const int n = bh.first < lim && bh.n > 0 ? (bh.n < (lim - bh.first) ? bh.n : (lim - bh.first)) : 0;
    if (bh.n > 32 || avail < sizeof(BindHandlesHdr) + (size_t)n * 8) return false;
    if (n == 1) {
        uint64_t v;
        std::memcpy(&v, a + 24, sizeof v);
        if (to[bh.first] != v) {
            bind_gen++;
            tex_gen[bh.stage] = bind_gen;
            to[bh.first] = v;
        }
    } else if (n > 1) {
        if (!handles_unchanged_bytes(to + bh.first, a + 24, n)) {
            bind_gen++;
            tex_gen[bh.stage] = bind_gen;
            std::memcpy(to + bh.first, a + 24, (size_t)n * 8);
        }
    }
    return true;
}

/// Open-addressed integer-keyed map with O(1) epoch invalidation so per-recording resets preserve
/// heap capacity and avoid walking or freeing slots.
template <class K, class V>
class EpochMap {
public:
    struct Slot {
        K first{};
        uint64_t epoch = 0;
        V second{};
    };

    Slot* find(K key) {
        if (!count_) return nullptr;
        for (size_t i = index(key);; i = (i + 1) & mask_) {
            Slot& s = slots_[i];
            if (s.epoch != epoch_) return nullptr;
            if (s.first == key) return &s;
        }
    }
    Slot* end() const { return nullptr; }

    V& operator[](K key) {
        if (Slot* s = find(key)) return s->second;
        if ((count_ + 1) * 4 > slots_.size() * 3) grow();
        return place(key).second;
    }

    size_t size() const { return count_; }
    size_t capacity() const { return slots_.size(); }
    uint64_t epoch() const { return epoch_; }

    /// O(1) per-recording invalidation: preserves vector capacity and skips walking slots_.
    void reset_epoch() {
        count_ = 0;
        if (++epoch_ == 0) {
            for (Slot& s : slots_) s.epoch = 0;
            epoch_ = 1;
        }
    }

    /// Baseline reset: clears active slots in place while keeping capacity.
    void reset() {
        if (!count_) return;
        count_ = 0;
        for (Slot& s : slots_)
            if (s.epoch == epoch_) s = Slot{};
    }

    void clear() {
        if (count_ && slots_.size() > kKeptSlots) {
            count_ = 0;
            std::vector<Slot>().swap(slots_);
            mask_ = 0, shift_ = 64;
            return;
        }
        reset();
    }

    void set_epoch_for_test(uint64_t e) { epoch_ = e ? e : 1; }

private:
    static constexpr size_t kKeptSlots = 4096;

    size_t index(K key) const { return (size_t)((uint64_t)key * 0x9E3779B97F4A7C15ull >> shift_); }

    Slot& place(K key) {
        size_t i = index(key);
        while (slots_[i].epoch == epoch_) i = (i + 1) & mask_;
        Slot& s = slots_[i];
        s.first = key, s.epoch = epoch_, s.second = V{};
        count_++;
        return s;
    }

    void grow() {
        std::vector<Slot> old(slots_.empty() ? 16 : slots_.size() * 2);
        old.swap(slots_);
        mask_ = slots_.size() - 1;
        shift_ = 64;
        for (size_t n = slots_.size(); n > 1; n >>= 1) shift_--;
        count_ = 0;
        for (Slot& s : old)
            if (s.epoch == epoch_) place(s.first).second = std::move(s.second);
    }

    std::vector<Slot> slots_;
    size_t count_ = 0, mask_ = 0;
    unsigned shift_ = 64;
    uint64_t epoch_ = 1;
};

} // namespace mkwvk::replay_fast
