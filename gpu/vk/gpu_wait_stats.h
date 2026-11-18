// Host wall time inside explicit GPU resource waits, not GPU utilization or a frame's critical path.
// The recorder's drain happens before these helpers. Concurrent threads add their own elapsed time;
// nested waits count once, zero-timeout polls and explicitly excluded pacing waits count nothing.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

namespace mkwvk::gpu_wait_stats {

enum Kind { kFence, kTimeline, kIdle, kQuery, kCount };
using Snapshot = std::array<int64_t, kCount>;

struct Counters {
    std::atomic<int64_t> ns[kCount]{};
    Snapshot take() {
        Snapshot out{};
        for (int i = 0; i < kCount; i++) out[i] = ns[i].exchange(0, std::memory_order_relaxed);
        return out;
    }
};
inline Counters counters;
inline thread_local unsigned depth = 0;

/// (ours, not #727's) The waits by caller: a thread-local tag names the call site while a wait runs (a Tag at the site: __FILE__, __LINE__; vk_timeline_wait passes its caller's source_location), and the elapsed time goes to that site's row as well as to the kind's total.
/// An untagged wait goes to a row of its kind. The table is fixed (64 rows, found by file and line); the report takes it every 120 presents
struct SiteRow {
    const char* file = nullptr;
    unsigned line = 0;
    int64_t ns = 0, waits = 0, longest = 0;
};
struct SiteSlot {
    std::atomic<const char*> file{nullptr};
    std::atomic<unsigned> line{0};
    std::atomic<int64_t> ns{0}, waits{0}, longest{0};
};
inline SiteSlot sites[64];
inline thread_local const char* tag_file = nullptr;
inline thread_local unsigned tag_line = 0;
struct Tag {
    const char* saved_file;
    unsigned saved_line;
    Tag(const char* file, unsigned line) : saved_file(tag_file), saved_line(tag_line) { tag_file = file, tag_line = line; }
    ~Tag() { tag_file = saved_file, tag_line = saved_line; }
    Tag(const Tag&) = delete;
    Tag& operator=(const Tag&) = delete;
};
inline void record_site(Kind kind, int64_t elapsed) {
    static const char* const kinds[kCount] = {"untagged fence wait", "untagged timeline wait", "untagged idle wait", "untagged query wait"};
    const char* file = tag_file ? tag_file : kinds[kind];
    const unsigned line = tag_file ? tag_line : 0;
    size_t i = (reinterpret_cast<uintptr_t>(file) >> 4) * 31u + line;
    for (size_t probe = 0; probe < 64; probe++, i++) {
        SiteSlot& s = sites[i % 64];
        const char* have = s.file.load(std::memory_order_acquire);
        if (!have) {
            const char* none = nullptr;
            if (s.file.compare_exchange_strong(none, file)) s.line.store(line, std::memory_order_release);
            have = s.file.load(std::memory_order_acquire);
        }
        if (have == file && s.line.load(std::memory_order_acquire) == line) {
            s.ns.fetch_add(elapsed, std::memory_order_relaxed), s.waits.fetch_add(1, std::memory_order_relaxed);
            int64_t was = s.longest.load(std::memory_order_relaxed);
            while (elapsed > was && !s.longest.compare_exchange_weak(was, elapsed, std::memory_order_relaxed)) {}
            return;
        }
    }
}
inline std::array<SiteRow, 64> take_sites() {
    std::array<SiteRow, 64> out{};
    for (size_t i = 0; i < 64; i++) {
        out[i].file = sites[i].file.load(), out[i].line = sites[i].line.load();
        out[i].ns = sites[i].ns.exchange(0), out[i].waits = sites[i].waits.exchange(0), out[i].longest = sites[i].longest.exchange(0);
    }
    return out;
}

struct Clock {
    static int64_t now() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
};

// Reflex's latency semaphore is pacing, not completion of submitted GPU work.
struct Exclude {
    Exclude() { ++depth; }
    ~Exclude() { --depth; }
    Exclude(const Exclude&) = delete;
    Exclude& operator=(const Exclude&) = delete;
};

template<class Time = Clock> struct Scope {
    Kind kind;
    bool outer;
    int64_t start;
    explicit Scope(Kind k) : kind(k), outer(depth++ == 0), start(outer ? Time::now() : 0) {}
    ~Scope() {
        if (outer) {
            const int64_t elapsed = Time::now() - start;
            if (elapsed > 0) counters.ns[kind].fetch_add(elapsed, std::memory_order_relaxed), record_site(kind, elapsed);
        }
        --depth;
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};

template<class Time = Clock, class F, class... Args>
inline auto timed(Kind kind, bool wait, F call, Args... args) -> decltype(call(args...)) {
    if (!wait || depth) return call(args...);
    const Scope<Time> scope(kind);
    return call(args...);
}

template<class F, class Device, class Count, class Fence, class All, class Timeout>
inline auto fences(F call, Device device, Count count, const Fence* handles, All all, Timeout timeout)
    -> decltype(call(device, count, handles, all, timeout)) {
    return timed(kFence, timeout != 0, call, device, count, handles, all, timeout);
}

template<class F, class Device, class Info, class Timeout>
inline auto timeline(F call, Device device, const Info* info, Timeout timeout) -> decltype(call(device, info, timeout)) {
    return timed(kTimeline, timeout != 0, call, device, info, timeout);
}

template<class F, class Handle> inline auto idle(F call, Handle handle) -> decltype(call(handle)) {
    return timed(kIdle, true, call, handle);
}

template<class F, class Mask, class Device, class Pool, class First, class Count, class Size, class Data, class Stride, class Flags>
inline auto queries(F call, Mask wait_bit, Device device, Pool pool, First first, Count count, Size size, Data* data,
                    Stride stride, Flags flags) -> decltype(call(device, pool, first, count, size, data, stride, flags)) {
    return timed(kQuery, (flags & wait_bit) != 0, call, device, pool, first, count, size, data, stride, flags);
}

} // namespace mkwvk::gpu_wait_stats
