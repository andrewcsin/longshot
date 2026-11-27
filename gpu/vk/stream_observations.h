#pragma once
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace mkwvk::stream_observations {
enum Flags : uint32_t { debt = 1, prepared = 2, entry = 4, gate = 8, first_demand = 16 };
struct Demand {
    bool release_debt = false, hit = false, entry_hit = false, gate_hit = false;
};

// Upload/attribution methods run under ahead_mu. Only pending and observed are
// polled on every lookup. Neither accounting nor image ownership enters Batch.
struct TextureState {
    std::atomic<uint64_t> observed{0}, successful{0}, registration{0};
    std::atomic<uint32_t> pending{0};
    uint64_t speculative_serial = 0, reported_serial = 0;
    bool demanded = false;

    uint64_t confirm_upload(bool ok) {
        speculative_serial = 0;
        demanded = false;
        const uint64_t serial = ok ? successful.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
        pending.store((pending.load(std::memory_order_relaxed) & debt) | first_demand, std::memory_order_release);
        return serial;
    }
    bool charge() {
        if (demanded)
            return false;
        pending.fetch_or(debt, std::memory_order_release);
        return true;
    }
    bool prefetch(uint64_t serial, uint32_t kind) {
        if (!serial || serial != successful.load(std::memory_order_relaxed) || reported_serial == serial)
            return false;
        reported_serial = serial;
        if (!demanded) {
            speculative_serial = serial;
            pending.fetch_or(prepared | (kind & (entry | gate)), std::memory_order_release);
        }
        return true;
    }
    Demand consume(bool canonical) {
        const uint32_t bits = pending.exchange(0, std::memory_order_acq_rel);
        const bool hit = canonical && (bits & prepared) && speculative_serial &&
                         speculative_serial == successful.load(std::memory_order_relaxed);
        speculative_serial = 0;
        if (bits)
            demanded = true;
        return {bool(bits & debt), hit, hit && bool(bits & entry), hit && bool(bits & gate)};
    }
    // A delayed producer cannot move this generation backwards. Contention may
    // discard a training hint, but it cannot duplicate a claim for one texture.
    bool learn(uint64_t generation, uint64_t signature) {
        if (!generation || !signature)
            return false;
        uint64_t previous = observed.load(std::memory_order_relaxed);
        for (unsigned attempt = 0; attempt < 4 && previous < generation; ++attempt) {
            const uint64_t old = previous;
            if (observed.compare_exchange_weak(previous, generation, std::memory_order_relaxed))
                return !old || generation - old > 3 || ((generation ^ signature) & 7) == 0;
        }
        return false;
    }
};

struct Observation {
    uint64_t generation, signature, gpu, registration;
};

// Unordered, lossy MPSC batch. Each producer makes one reservation attempt and
// never waits for the consumer or another producer. The single owner scans a
// bounded number of slots. A stalled writer cannot block the other slots.
template <class T, size_t Capacity> class Batch {
    static_assert(Capacity && !(Capacity & (Capacity - 1)));
    static_assert(std::is_trivially_copyable_v<T>);
    struct Slot {
        std::atomic<uint32_t> state{0};
        T value{};
    };
    std::array<Slot, Capacity> slots_{};
    std::atomic<uint64_t> next_{0};

  public:
    bool push(const T &value) {
        Slot &slot = slots_[next_.fetch_add(1, std::memory_order_relaxed) & (Capacity - 1)];
        uint32_t empty = 0;
        if (!slot.state.compare_exchange_strong(empty, 1, std::memory_order_acquire))
            return false;
        slot.value = value;
        slot.state.store(2, std::memory_order_release);
        return true;
    }
    template <class F> size_t drain(F &&take) {
        size_t count = 0;
        for (Slot &slot : slots_) {
            if (slot.state.load(std::memory_order_acquire) != 2)
                continue;
            const T value = slot.value;
            slot.state.store(0, std::memory_order_release);
            take(value);
            ++count;
        }
        return count;
    }
};
} // namespace mkwvk::stream_observations
