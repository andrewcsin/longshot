// Linux UMA speculation admission and bounded cold-cache advice. No allocator or Vulkan calls.
#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include "linux_pressure.h"
#include "stream_cgroup_pressure.h"
#if defined(__linux__)
#include <unistd.h>
#include <pthread.h>
#endif

namespace stream_uma_pressure {
constexpr uint64_t MiB = 1ull << 20, second = 1000000000ull;
inline uint64_t clock_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
inline uint64_t sub(uint64_t a, uint64_t b) {
    return a > b ? a - b : 0;
}
inline uint64_t rate(uint64_t value, uint64_t dt) {
    if (!dt)
        return 0;
    const long double r = static_cast<long double>(value) * second / dt;
    return r >= std::numeric_limits<uint64_t>::max() ? UINT64_MAX : static_cast<uint64_t>(r);
}
enum class Reason : uint32_t {
    none,
    growing_reserve,
    system_pageout,
    system_stall,
    cgroup_headroom,
    cgroup_high,
    cgroup_max
};
inline const char *reason_name(Reason r) {
    switch (r) {
    case Reason::growing_reserve:
        return "growth-reserve";
    case Reason::system_pageout:
        return "system-pageout-growth";
    case Reason::system_stall:
        return "system-stall-growth";
    case Reason::cgroup_headroom:
        return "cgroup-headroom";
    case Reason::cgroup_high:
        return "cgroup-high";
    case Reason::cgroup_max:
        return "cgroup-max";
    default:
        return "none";
    }
}
struct Sample {
    uint64_t now = 0, available = 0, ram = 0, textures = 0, swapout_pages = 0, full_us = 0, page_bytes = 4096;
    bool valid = false, have_swapout = false, have_full = false;
};
struct Decision {
    uint64_t sample_ns = 0, available = 0, ram = 0, textures = 0, reserve = 0, pageout_bps = 0, full_us_per_second = 0,
             fall_bps = 0;
    uint64_t fall_bytes = 0, growth_bytes = 0;
    Reason reason = Reason::none;
    bool inhibited = false, reclaim = false, valid = false;
    stream_cgroup_pressure::Decision cgroup{};
};
// One hidden signal per renderer image; consumers never read procfs or take a lock.
#if defined(__GNUC__)
__attribute__((visibility("hidden")))
#endif
inline std::atomic<uint32_t>
    shared_signal{0};
inline bool speculation_inhibited() noexcept {
    return shared_signal.load(std::memory_order_relaxed) != 0;
}
inline bool cgroup_speculation_inhibited() noexcept {
    const auto reason = static_cast<Reason>(shared_signal.load(std::memory_order_relaxed));
    return reason == Reason::cgroup_headroom || reason == Reason::cgroup_high || reason == Reason::cgroup_max;
}
inline bool cgroup_enabled(bool low_spec, const char *override_value) {
    return low_spec && !(override_value && !std::strcmp(override_value, "0"));
}

// Pure sampled hysteresis. System counters are evidence of global pressure, not process attribution.
class Policy {
    std::array<Sample, 8> history_{};
    Sample previous_{};
    Decision last_{};
    uint64_t entered_ = 0;
    unsigned cursor_ = 0, healthy_ = 0, votes_ = 0;

  public:
    Decision step(const Sample &s) {
        if (!s.valid || !s.ram || !s.now) {
            last_.reclaim = false;
            last_.valid = false;
            if (previous_.now && s.now > previous_.now && s.now - previous_.now > 3 * second) {
                last_ = {};
                votes_ = healthy_ = 0;
            }
            return last_;
        }
        if (previous_.now && s.now <= previous_.now)
            return last_;
        const uint64_t dt = previous_.now ? s.now - previous_.now : 0;
        if (dt && dt < second / 2)
            return last_;
        if (dt > 4 * second) {
            history_ = {};
            previous_ = {};
            votes_ = healthy_ = 0;
            last_ = {};
        }
        Decision d{};
        d.valid = true;
        d.sample_ns = s.now;
        d.available = s.available;
        d.ram = s.ram;
        d.textures = s.textures;
        d.reserve = std::clamp<uint64_t>(s.ram / 4, 2 * 1024 * MiB, 4 * 1024 * MiB);
        if (previous_.now && dt <= 4 * second) {
            if (s.page_bytes && s.have_swapout && previous_.have_swapout &&
                s.swapout_pages >= previous_.swapout_pages) {
                const uint64_t pages = s.swapout_pages - previous_.swapout_pages;
                d.pageout_bps = rate(pages > UINT64_MAX / s.page_bytes ? UINT64_MAX : pages * s.page_bytes, dt);
            }
            if (s.have_full && previous_.have_full && s.full_us >= previous_.full_us)
                d.full_us_per_second = rate(s.full_us - previous_.full_us, dt);
        }
        uint64_t peak_available = s.available, min_textures = s.textures, oldest = s.now;
        for (const auto &h : history_)
            if (h.now && s.now >= h.now && s.now - h.now <= 5 * second) {
                peak_available = std::max(peak_available, h.available);
                min_textures = std::min(min_textures, h.textures);
                oldest = std::min(oldest, h.now);
            }
        d.fall_bytes = sub(peak_available, s.available);
        d.growth_bytes = sub(s.textures, min_textures);
        const uint64_t fall_rate = rate(d.fall_bytes, s.now - oldest);
        d.fall_bps = fall_rate;
        const uint64_t projected = sub(s.available, fall_rate > UINT64_MAX / 3 ? UINT64_MAX : fall_rate * 3);
        const bool near = s.available <= d.reserve + 256 * MiB || projected < d.reserve;
        const bool correlated = near && d.growth_bytes >= 16 * MiB && d.fall_bytes >= 64 * MiB;
        const bool pageout = d.pageout_bps >= 4 * MiB, stall = d.full_us_per_second >= 5000;
        if (correlated) {
            ++votes_;
            healthy_ = 0;
            if (last_.inhibited || votes_ >= 2 || ((pageout || stall) && s.available < d.reserve)) {
                d.inhibited = true;
                if (!last_.inhibited)
                    entered_ = s.now;
                d.reason = pageout ? Reason::system_pageout : stall ? Reason::system_stall : Reason::growing_reserve;
            }
        } else {
            votes_ = 0;
            const bool recovered = s.available >= d.reserve + 384 * MiB && d.fall_bytes < 32 * MiB;
            healthy_ = recovered ? healthy_ + 1 : 0;
            d.inhibited = last_.inhibited && !(healthy_ >= 3 && s.now - entered_ >= 4 * second);
            if (d.inhibited)
                d.reason = last_.reason;
        }
        d.reclaim = d.inhibited && (pageout || stall) && s.available < d.reserve;
        history_[cursor_++ % history_.size()] = s;
        previous_ = s;
        last_ = d;
        return d;
    }
};

// Only extra UMA-origin cold selections use this budget. Existing cold advice is untouched.
class ColdBudget {
    struct Pending {
        uint64_t id = 0, bytes = 0;
    };
    std::array<Pending, 16> pending_{};
    uint64_t sample_ = 0, remaining_ = 0, episode_ = 0, spent_ns_ = 0;
    uint32_t attempts_ = 0, images_ = 0;

  public:
    uint64_t selected_bytes = 0, reclaimed_bytes = 0;
    void begin(const Decision &d, uint64_t allowance) {
        if (!d.inhibited)
            episode_ = 0;
        if (!d.valid || !d.reclaim)
            remaining_ = 0;
        if (sample_ && (d.sample_ns <= sample_ || d.sample_ns - sample_ < second))
            return;
        sample_ = d.sample_ns;
        attempts_ = images_ = 0;
        spent_ns_ = 0;
        remaining_ = d.valid && d.reclaim ? std::min({allowance, 12 * MiB, sub(64 * MiB, episode_)}) : 0;
    }
    uint64_t allowance() const {
        return remaining_;
    }
    bool may_attempt(uint64_t bytes) const {
        return bytes && bytes <= remaining_ && attempts_ < 16 && images_ < 4 && spent_ns_ < 200000;
    }
    bool begin_attempt(uint64_t bytes) {
        if (!may_attempt(bytes))
            return false;
        ++attempts_;
        return true;
    }
    void finish_attempt(uint64_t ns) {
        spent_ns_ = ns > UINT64_MAX - spent_ns_ ? UINT64_MAX : spent_ns_ + ns;
    }
    bool select(uint64_t id, uint64_t bytes) {
        if (!id || !bytes || bytes > remaining_ || images_ >= 4 || spent_ns_ >= 200000)
            return false;
        for (const auto &p : pending_)
            if (p.id == id)
                return false;
        for (auto &p : pending_)
            if (!p.id) {
                p = {id, bytes};
                remaining_ -= bytes;
                episode_ += bytes;
                selected_bytes += bytes;
                ++images_;
                return true;
            }
        return false;
    }
    void freed(uint64_t id, uint64_t bytes) {
        for (auto &p : pending_)
            if (p.id == id) {
                reclaimed_bytes += std::min(bytes, p.bytes);
                p = {};
                return;
            }
    }
};

// Bounded procfs reads. Missing PSI/vmstat fields remain unavailable rather than zero evidence.
inline bool read_counter(const char *path, const char *key, uint64_t &value, bool psi = false) {
    FILE *f = std::fopen(path, "rb");
    if (!f)
        return false;
    char text[16384];
    const size_t n = std::fread(text, 1, sizeof(text) - 1, f);
    std::fclose(f);
    text[n] = 0;
    for (char *p = text; *p;) {
        char *end = std::strchr(p, '\n');
        if (end)
            *end = 0;
        if (!std::strncmp(p, key, std::strlen(key))) {
            const char *number = psi ? std::strstr(p, "total=") : p + std::strlen(key);
            unsigned long long v = 0;
            if (number && std::sscanf(number + (psi ? 6 : 0), "%llu", &v) == 1) {
                value = v;
                return true;
            }
        }
        if (!end)
            break;
        p = end + 1;
    }
    return false;
}
inline Sample read_system(uint64_t own, const char *mem = "/proc/meminfo", const char *vm = "/proc/vmstat",
                          const char *psi = "/proc/pressure/memory") {
    Sample s;
    s.now = clock_ns();
    s.textures = own;
#if defined(__linux__)
    uint64_t swap = 0;
    s.valid = linux_pressure::read_meminfo(&s.available, &swap, mem, &s.ram);
    const long page = ::sysconf(_SC_PAGESIZE);
    if (page > 0)
        s.page_bytes = static_cast<uint64_t>(page);
    s.have_swapout = read_counter(vm, "pswpout ", s.swapout_pages);
    s.have_full = read_counter(psi, "full ", s.full_us, true);
#else
    (void)mem;
    (void)vm;
    (void)psi;
#endif
    return s;
}

// Worker owns no allocator/texture pointers. Shutdown wakes the sleeper, then joins it.
class Monitor {
    std::atomic<uint64_t> own_{0};
    std::atomic<bool> cgroup_mode_{false};
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> sequence_{0};
    std::mutex sleep_mu_, snapshot_mu_;
    std::condition_variable wake_;
    Decision published_{}, cached_{};
    uint64_t seen_ = 0;
    std::thread worker_;
    bool attempted_ = false;
    void run() {
#if defined(__linux__)
        ::pthread_setname_np(::pthread_self(), "LS UMA memory");
#endif
        Policy policy;
        stream_cgroup_pressure::Policy cgroup_policy;
        std::optional<stream_cgroup_pressure::Reader> cgroup_reader;
        while (!stop_.load(std::memory_order_relaxed)) {
            const auto system = read_system(own_.load(std::memory_order_relaxed));
            Decision d = policy.step(system);
            stream_cgroup_pressure::Snapshot group;
            if (cgroup_mode_.load(std::memory_order_relaxed)) {
                try {
                    if (!cgroup_reader)
                        cgroup_reader.emplace();
                    group = cgroup_reader->read(system.now);
                } catch (...) {
                    cgroup_reader.reset();
                } // Optional input failure leaves the original policy intact.
            }
            d.cgroup = cgroup_policy.step(group);
            d.cgroup.read_ns = group.read_ns;
            d.cgroup.located = group.located;
            d.cgroup.complete = group.complete;
            d.cgroup.ancestors = group.count;
            d.cgroup.swap_prohibited = group.swap_prohibited;
            if (d.cgroup.inhibited) {
                d.inhibited = true;
                d.sample_ns = system.now;
                d.reason = d.cgroup.reason == stream_cgroup_pressure::Reason::max_event    ? Reason::cgroup_max
                           : d.cgroup.reason == stream_cgroup_pressure::Reason::high_event ? Reason::cgroup_high
                                                                                           : Reason::cgroup_headroom;
                // Suppression only. Existing cold retirement keeps its original
                // global-memory evidence, ownership checks, and bounded budget.
            }
            {
                std::lock_guard lk(snapshot_mu_);
                published_ = d;
            }
            sequence_.fetch_add(1, std::memory_order_release);
            shared_signal.store(d.inhibited ? static_cast<uint32_t>(d.reason) : 0, std::memory_order_relaxed);
            std::unique_lock lk(sleep_mu_);
            wake_.wait_for(lk, std::chrono::seconds(1), [&] { return stop_.load(std::memory_order_relaxed); });
        }
    }

  public:
    Monitor() = default;
    Monitor(const Monitor &) = delete;
    Monitor &operator=(const Monitor &) = delete;
    ~Monitor() {
        stop_.store(true, std::memory_order_relaxed);
        wake_.notify_all();
        if (worker_.joinable())
            worker_.join();
        shared_signal.store(0, std::memory_order_relaxed);
    }
    Decision poll(uint64_t own, bool uma, bool low_spec = false) {
        own_.store(own, std::memory_order_relaxed);
        static const bool override_allowed = cgroup_enabled(true, std::getenv("RX_VK_STREAM_CGROUP_PRESSURE"));
        cgroup_mode_.store(low_spec && override_allowed, std::memory_order_relaxed);
#if defined(__linux__)
        if (uma && !attempted_) {
            attempted_ = true;
            try {
                worker_ = std::thread([this] { run(); });
            } catch (...) {
                shared_signal.store(0, std::memory_order_relaxed);
            }
        }
#else
        (void)uma;
#endif
        const auto seq = sequence_.load(std::memory_order_acquire);
        if (seq != seen_ && snapshot_mu_.try_lock()) {
            cached_ = published_;
            seen_ = seq;
            snapshot_mu_.unlock();
        }
        return cached_;
    }
};
} // namespace stream_uma_pressure
