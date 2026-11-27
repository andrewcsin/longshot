// Admission and accounting for speculative texture work. No Vulkan, allocation or eviction.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>

namespace mkwvk::stream_pressure {

constexpr uint64_t kMiB = 1ull << 20;
constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
constexpr uint64_t add(uint64_t a, uint64_t b) {
    return b > kMax - a ? kMax : a + b;
}
constexpr uint64_t subtract(uint64_t a, uint64_t b) {
    return a > b ? a - b : 0;
}
constexpr uint64_t divide_up(uint64_t n, uint64_t d) {
    return n / d + (n % d != 0);
}

// Recover enough texture-cache headroom for an imminent demand burst. Only previous
// uploads with a live CPU source are eligible, and each sweep gives back at most 12 MiB.
inline uint64_t cold_allowance(uint64_t budget, uint64_t used, uint64_t host_available, bool forecast,
                               uint64_t physical_reserve = 1792 * kMiB) {
    if (!budget || !host_available)
        return 0;
    const uint64_t free = subtract(budget, used);
    const uint64_t cushion = std::min<uint64_t>(320 * kMiB, budget / 5);
    const bool tight = host_available < physical_reserve;
    if (!tight && (!forecast || free >= cushion))
        return 0;
    const uint64_t need =
        tight ? std::max(subtract(cushion, free), subtract(physical_reserve, host_available)) : subtract(cushion, free);
    return std::min<uint64_t>(12 * kMiB, need);
}
inline bool cold_fits(uint64_t allowance, uint64_t bytes, uint64_t unused_frames) {
    return bytes && bytes <= allowance && unused_frames >= 180;
}
struct Config {
    uint64_t host_low_bytes = 1536 * kMiB;
    uint64_t host_high_bytes = 1792 * kMiB;
    uint64_t memory_sample_max_age_ns = 500000000;
    uint64_t demand_headroom_bytes = 256 * kMiB;
    uint64_t budget_clear_margin_bytes = 64 * kMiB;
    uint64_t speculative_cap_bytes = 128 * kMiB;
    uint64_t max_request_resident_bytes = 8 * kMiB;
    uint64_t max_request_total_bytes = 16 * kMiB;
    uint64_t max_frame_resident_bytes = 16 * kMiB;
    uint64_t frame_budget_ns = 16666667;
    uint64_t frame_guard_ns = 1000000;
    uint64_t max_cpu_slice_ns = 500000;
    uint64_t max_gpu_slice_ns = 500000;
    uint64_t loading_cpu_slice_ns = 4000000;
    uint64_t loading_gpu_slice_ns = 2000000;
    uint64_t imminent_cpu_slice_ns = 2000000;
    uint64_t imminent_gpu_slice_ns = 1000000;
    uint64_t imminent_resident_bytes = 2 * kMiB;
    uint64_t imminent_total_bytes = 4 * kMiB;
    uint64_t seed_cpu_ns_per_mib = 2000000;
    uint64_t seed_gpu_ns_per_mib = 1000000;
    uint64_t paced_tolerance_ns = 1000000;
    uint64_t request_setup_ns = 20000;
    uint64_t direction_settle_ns = 150000000;
    uint64_t return_grace_ns = 2000000000;
    uint32_t healthy_frames_to_resume = 3;
    uint32_t max_requests_per_frame = 2;
    uint32_t max_attempts_per_frame = 16;
    uint32_t max_timing_age_frames = 3;
    uint32_t imminent_interval_frames = 8;
};

struct Sample {
    uint64_t frame = 0;
    uint64_t now_ns = 0;
    uint64_t host_sample_ns = 0;
    uint64_t host_available_bytes = 0;           // MemAvailable, excluding SwapFree.
    uint64_t texture_bytes = 0;                  // Renderer total_bytes, including allocation padding.
    uint64_t effective_texture_budget_bytes = 0; // Final budget after all pressure/hold rules.
    uint64_t timing_frame = 0;                   // Completed frame represented by the timing values.
    uint64_t frame_ns = 0;                       // Optional observed frame time; zero uses the busy measurements alone.
    uint64_t pacing_ns = 0;                      // Measured intentional pacing included in frame_ns.
    uint64_t cpu_busy_ns = 0;                    // Previous frame's serial CPU critical-path work.
    uint64_t gpu_busy_ns = 0;                    // Previous frame's measured GPU work.
    bool uma = true;
    bool host_known = false;
    bool timing_known = false;
    bool paced = false;   // A capped frame near its target may be mostly idle.
    bool loading = false; // Explicit loading/light-draw frame, not inferred from elapsed time.
    bool renderer_pressure = false;
    bool demand_pending = false;
};

struct Request {
    uint64_t resident_upper_bound_bytes = 0;  // Image allocation + pad, or retained decoded data.
    uint64_t transient_upper_bound_bytes = 0; // Additional decode/staging storage until finish/cancel.
    uint64_t work_bytes = 0; // Same byte convention as observe_upload; expanded texel bytes are useful for seeds.
    bool imminent = false;   // A verified near-demand candidate may use the infrequent recovery allowance.
};

// Bounds for the loading path's restricted single-layer 2D compressed sources.
// Include expanded mip texels, source gather/linearization copies, arena growth,
// and one MiB for small upload metadata. The final VkImage requirement is still
// checked against resident_upper_bound_bytes before its allocation.
inline Request loading_request(uint32_t width, uint32_t height, uint32_t levels, uint64_t source_bytes) {
    if (!width || !height || width > 1024 || height > 1024 || !levels || levels > 11 || !source_bytes ||
        source_bytes > 4 * kMiB)
        return {};
    uint64_t expanded = 0;
    for (uint32_t level = 0; level < levels; ++level)
        expanded += uint64_t(std::max(1u, width >> level)) * std::max(1u, height >> level) * 4;
    const uint64_t image = uint64_t(width) * height * 8 + kMiB;
    return {image, 32 * kMiB + 2 * expanded + 4 * source_bytes + kMiB, expanded};
}

struct Ticket {
    uint64_t id = 0;
    uint64_t resident_limit_bytes = 0;
    uint64_t transient_limit_bytes = 0;
    explicit operator bool() const {
        return id != 0;
    }
};

struct Reclaim {
    bool speculative = false;
    bool cpu_recoverable = false;
    bool gpu_written = false;
    bool renderer_safe_unused = false; // Existing age/liveness checks must already pass.
    bool in_flight = false;
    bool demanded = false;
    uint64_t last_demand_ns = 0;
    uint64_t last_gpu_use_value = 0;
};

enum class Stop {
    none,
    memory,
    slow_frame,
    demand,
    recovering,
    turn,
    cost_unknown,
    capacity,
    chunk,
    time,
    in_flight,
    invalid
};

// Serialize on the owning replay/stream thread. Tickets survive begin_frame().
class Controller {
  public:
    explicit Controller(Config config = {})
        : config_(config), cpu_rate_(config.seed_cpu_ns_per_mib), gpu_rate_(config.seed_gpu_ns_per_mib) {}
    Controller(const Controller &) = delete;
    Controller &operator=(const Controller &) = delete;

    // Returns false for a duplicate/backward frame or clock. That frame's counters stay intact.
    void time_target(uint64_t ns) {
        config_.frame_budget_ns = std::clamp<uint64_t>(ns, 16666667, 33333333);
    }

    bool begin_frame(const Sample &sample) {
        if (have_sample_ && (sample.frame <= sample_.frame || sample.now_ns < sample_.now_ns))
            return false;
        sample_ = sample;
        have_sample_ = true;
        frame_requests_ = frame_attempts_ = 0;
        frame_resident_ = 0;
        frame_cpu_ = frame_gpu_ = 0;
        demand_seen_ = sample.demand_pending;
        halted_ = false;
        for (const auto &slot : slots_)
            if (slot.ticket) {
                frame_cpu_ = add(frame_cpu_, slot.cpu_ns);
                frame_gpu_ = add(frame_gpu_, slot.gpu_ns);
                halted_ |= slot.bounds_failed;
            }
        const uint64_t free = budget_free();
        const bool fresh = sample.host_known && sample.now_ns >= sample.host_sample_ns &&
                           sample.now_ns - sample.host_sample_ns <= config_.memory_sample_max_age_ns;
        const uint64_t available = subtract(sample.host_available_bytes, reserved_host());
        const bool bad = !sample.effective_texture_budget_bytes || sample.renderer_pressure ||
                         free <= config_.demand_headroom_bytes || !fresh || available <= config_.host_low_bytes;
        const bool clear = !sample.renderer_pressure && sample.effective_texture_budget_bytes &&
                           free >= add(config_.demand_headroom_bytes, config_.budget_clear_margin_bytes) && fresh &&
                           available >= config_.host_high_bytes;
        if (bad)
            memory_stopped_ = true;
        else if (clear)
            memory_stopped_ = false;
        const uint64_t natural_ns = subtract(sample.frame_ns, sample.pacing_ns);
        const uint64_t wall_limit = add(config_.frame_budget_ns, sample.paced ? config_.paced_tolerance_ns : 0);
        const bool slow = !sample.timing_known || sample.timing_frame > sample.frame ||
                          sample.frame - sample.timing_frame > config_.max_timing_age_frames ||
                          sample.pacing_ns > sample.frame_ns || (sample.frame_ns && natural_ns >= wall_limit) ||
                          add(sample.cpu_busy_ns, config_.frame_guard_ns) >= config_.frame_budget_ns ||
                          add(sample.gpu_busy_ns, config_.frame_guard_ns) >= config_.frame_budget_ns;
        cpu_slack_ = subtract(config_.frame_budget_ns, add(sample.cpu_busy_ns, config_.frame_guard_ns));
        gpu_slack_ = subtract(config_.frame_budget_ns, add(sample.gpu_busy_ns, config_.frame_guard_ns));
        cpu_limit_ = std::min(sample.loading ? config_.loading_cpu_slice_ns : config_.max_cpu_slice_ns, cpu_slack_);
        gpu_limit_ = std::min(sample.loading ? config_.loading_gpu_slice_ns : config_.max_gpu_slice_ns, gpu_slack_);
        if (memory_stopped_ || slow || halted_ || demand_seen_ || sample.now_ns < pause_until_ns_)
            healthy_ = 0;
        else if (healthy_ < config_.healthy_frames_to_resume)
            ++healthy_;
        stopped_ = memory_stopped_                               ? Stop::memory
                   : slow                                        ? Stop::slow_frame
                   : demand_seen_                                ? Stop::demand
                   : sample.now_ns < pause_until_ns_             ? Stop::turn
                   : halted_                                     ? Stop::invalid
                   : healthy_ < config_.healthy_frames_to_resume ? Stop::recovering
                                                                 : Stop::none;
        frame_open_ = stopped_ == Stop::none;
        return true;
    }

    // Demand bypasses this controller. Stop new speculation as soon as demand arrives.
    void note_demand() {
        demand_seen_ = true;
        healthy_ = 0;
        frame_open_ = false;
        stopped_ = Stop::demand;
    }

    // A newly reported allocator/OS pressure event closes admission within the current frame.
    void note_pressure() {
        memory_stopped_ = true;
        healthy_ = 0;
        frame_open_ = false;
        stopped_ = Stop::memory;
    }

    void note_turn(uint64_t now_ns) {
        pause_until_ns_ = std::max(pause_until_ns_, add(now_ns, config_.direction_settle_ns));
        keep_until_ns_ = std::max(keep_until_ns_, add(now_ns, config_.return_grace_ns));
        healthy_ = 0;
        frame_open_ = false;
        if (have_sample_)
            stopped_ = Stop::turn;
    }

    // A sample can describe one upload or an aggregate batch. Zero timing means unavailable:
    // keep its seeded/previous rate. Aggregate GPU time must cover the submitted upload work.
    bool observe_upload(uint64_t bytes, uint64_t cpu_ns, uint64_t gpu_ns) {
        if (!bytes)
            return false;
        if (cpu_ns) {
            const uint64_t rate = per_mib(cpu_ns, bytes);
            if (!cpu_measured_)
                cpu_rate_ = rate;
            else
                update_rate(cpu_rate_, rate);
            cpu_measured_ = true;
        }
        if (gpu_ns) {
            const uint64_t rate = per_mib(gpu_ns, bytes);
            if (!gpu_measured_)
                gpu_rate_ = rate;
            else
                update_rate(gpu_rate_, rate);
            gpu_measured_ = true;
        }
        return cpu_ns || gpu_ns;
    }

    Ticket reserve(const Request &request) {
        if (!have_sample_ || !frame_open_ || halted_ || demand_seen_)
            return {};
        if (frame_attempts_ >= config_.max_attempts_per_frame) {
            frame_open_ = false;
            return reject(Stop::capacity);
        }
        ++frame_attempts_;
        if (!cpu_rate_ || !gpu_rate_) {
            stopped_ = Stop::cost_unknown;
            return {};
        }
        if (!request.resident_upper_bound_bytes || !request.work_bytes ||
            request.resident_upper_bound_bytes > config_.max_request_resident_bytes ||
            request.transient_upper_bound_bytes > kMax - request.resident_upper_bound_bytes ||
            add(request.resident_upper_bound_bytes, request.transient_upper_bound_bytes) >
                config_.max_request_total_bytes)
            return reject(Stop::chunk);
        const uint64_t total = add(request.resident_upper_bound_bytes, request.transient_upper_bound_bytes);
        if (total > subtract(config_.speculative_cap_bytes, tracked_bytes()) ||
            request.resident_upper_bound_bytes > subtract(budget_free(), config_.demand_headroom_bytes) ||
            add(request.transient_upper_bound_bytes, sample_.uma ? request.resident_upper_bound_bytes : 0) >
                subtract(subtract(sample_.host_available_bytes, reserved_host()), config_.host_low_bytes))
            return reject(Stop::capacity);
        if (frame_requests_ >= config_.max_requests_per_frame ||
            request.resident_upper_bound_bytes > subtract(config_.max_frame_resident_bytes, frame_resident_))
            return reject(Stop::capacity);
        const uint64_t cpu = estimate(cpu_rate_, request.work_bytes), gpu = estimate(gpu_rate_, request.work_bytes);
        const bool recovery = cpu > subtract(cpu_limit_, frame_cpu_) || gpu > subtract(gpu_limit_, frame_gpu_);
        uint64_t cpu_limit = cpu_limit_, gpu_limit = gpu_limit_;
        if (recovery) {
            if (!request.imminent || frame_requests_ ||
                (have_imminent_ && sample_.frame - last_imminent_frame_ < config_.imminent_interval_frames) ||
                request.resident_upper_bound_bytes > config_.imminent_resident_bytes ||
                total > config_.imminent_total_bytes)
                return reject(Stop::time);
            cpu_limit = std::max(cpu_limit_, std::min(config_.imminent_cpu_slice_ns, cpu_slack_));
            gpu_limit = std::max(gpu_limit_, std::min(config_.imminent_gpu_slice_ns, gpu_slack_));
            if (cpu > subtract(cpu_limit, frame_cpu_) || gpu > subtract(gpu_limit, frame_gpu_))
                return reject(Stop::time);
        }
        for (auto &slot : slots_)
            if (!slot.ticket) {
                if (next_id_ == kMax)
                    return reject(Stop::invalid);
                slot.ticket = {++next_id_, request.resident_upper_bound_bytes, request.transient_upper_bound_bytes};
                slot.work_bytes = request.work_bytes;
                slot.cpu_ns = cpu;
                slot.gpu_ns = gpu;
                slot.bounds_failed = false;
                reserved_resident_ += request.resident_upper_bound_bytes;
                reserved_transient_ += request.transient_upper_bound_bytes;
                frame_resident_ += request.resident_upper_bound_bytes;
                ++frame_requests_;
                frame_cpu_ = add(frame_cpu_, cpu);
                frame_gpu_ = add(frame_gpu_, gpu);
                stopped_ = Stop::none;
                if (recovery) {
                    have_imminent_ = true;
                    last_imminent_frame_ = sample_.frame;
                    cpu_limit_ = cpu_limit;
                    gpu_limit_ = gpu_limit;
                    frame_open_ = false; // One recovery item; it cannot expand the rest of this frame's queue.
                }
                return slot.ticket;
            }
        return reject(Stop::in_flight);
    }

    // Loading already has an explicit wall-time scheduler. Use the same memory
    // ledger without making a previous gameplay frame's timing a loading veto.
    // The caller supplies current totals and a fresh physical-memory sample;
    // demand still bypasses admission and retains its reserved headroom.
    Ticket reserve_loading_memory(const Request &request, const Sample &memory) {
        if (!memory.loading || !memory.host_known || memory.now_ns < memory.host_sample_ns ||
            memory.now_ns - memory.host_sample_ns > config_.memory_sample_max_age_ns ||
            !memory.effective_texture_budget_bytes || memory.renderer_pressure)
            return reject(Stop::memory);
        for (const auto &slot : slots_)
            if (slot.bounds_failed)
                return reject(Stop::invalid);
        if (!request.resident_upper_bound_bytes || !request.work_bytes ||
            request.resident_upper_bound_bytes > config_.max_request_resident_bytes ||
            request.transient_upper_bound_bytes > kMax - request.resident_upper_bound_bytes ||
            add(request.resident_upper_bound_bytes, request.transient_upper_bound_bytes) >
                config_.max_request_total_bytes)
            return reject(Stop::chunk);
        const uint64_t free =
            subtract(subtract(memory.effective_texture_budget_bytes, memory.texture_bytes), reserved_resident_);
        const uint64_t host_reserved = add(memory.uma ? reserved_resident_ : 0, reserved_transient_);
        const uint64_t available = subtract(memory.host_available_bytes, host_reserved);
        const bool bad = free <= config_.demand_headroom_bytes || available <= config_.host_low_bytes;
        const bool clear = free >= add(config_.demand_headroom_bytes, config_.budget_clear_margin_bytes) &&
                           available >= config_.host_high_bytes;
        if (bad)
            memory_stopped_ = true;
        else if (clear)
            memory_stopped_ = false;
        if (memory_stopped_)
            return reject(Stop::memory);
        const uint64_t total = add(request.resident_upper_bound_bytes, request.transient_upper_bound_bytes);
        if (total > subtract(config_.speculative_cap_bytes, tracked_bytes()) ||
            request.resident_upper_bound_bytes > subtract(free, config_.demand_headroom_bytes) ||
            add(request.transient_upper_bound_bytes, memory.uma ? request.resident_upper_bound_bytes : 0) >
                subtract(available, config_.host_low_bytes))
            return reject(Stop::capacity);
        for (auto &slot : slots_)
            if (!slot.ticket) {
                if (next_id_ == kMax)
                    return reject(Stop::invalid);
                slot.ticket = {++next_id_, request.resident_upper_bound_bytes, request.transient_upper_bound_bytes};
                slot.work_bytes = request.work_bytes;
                slot.memory_only = true;
                reserved_resident_ += request.resident_upper_bound_bytes;
                reserved_transient_ += request.transient_upper_bound_bytes;
                return slot.ticket;
            }
        return reject(Stop::in_flight);
    }

    // Check immediately after allocation, before admitting another job. A failure
    // keeps every reserved byte until GPU completion plus demand/retirement.
    bool check_resident_bound(Ticket ticket, uint64_t actual_resident_bytes) {
        Slot *slot = find(ticket);
        if (!slot)
            return false;
        if (actual_resident_bytes > slot->ticket.resident_limit_bytes) {
            slot->bounds_failed = true;
            halted_ = true;
            healthy_ = 0;
            frame_open_ = false;
            stopped_ = Stop::invalid;
            return false;
        }
        return true;
    }

    // Finish after transient storage is gone. The caller must honor the ticket's allocation bounds.
    // A bad bound quarantines the ticket until the candidate is safely discarded and cancel() is called.
    bool finish(Ticket ticket, uint64_t actual_resident_bytes, uint64_t cpu_ns, uint64_t gpu_ns) {
        Slot *slot = find(ticket);
        if (!slot)
            return false;
        if (!check_resident_bound(ticket, actual_resident_bytes))
            return false;
        if (!slot->memory_only) {
            const uint64_t cpu_charge = cpu_ns ? cpu_ns : slot->cpu_ns;
            const uint64_t gpu_charge = gpu_ns ? gpu_ns : slot->gpu_ns;
            frame_cpu_ = add(subtract(frame_cpu_, slot->cpu_ns), cpu_charge);
            frame_gpu_ = add(subtract(frame_gpu_, slot->gpu_ns), gpu_charge);
            if (cpu_charge > slot->cpu_ns || gpu_charge > slot->gpu_ns || frame_cpu_ > cpu_limit_ ||
                frame_gpu_ > gpu_limit_) {
                halted_ = true;
                healthy_ = 0;
                frame_open_ = false;
                stopped_ = Stop::time;
            }
        }
        observe_upload(slot->work_bytes, cpu_ns, gpu_ns);
        resident_bytes_ += actual_resident_bytes;
        retire(*slot);
        return true;
    }

    // Cancel only after all candidate allocations/transients have been discarded safely.
    // Estimated frame time stays charged, so cancel/retry cannot multiply the frame's work allowance.
    bool cancel(Ticket ticket) {
        Slot *slot = find(ticket);
        if (!slot)
            return false;
        retire(*slot);
        return true;
    }

    // Call exactly once when accounted resident data is destroyed or promoted into actual demand.
    bool release_speculative(uint64_t bytes) {
        if (bytes > resident_bytes_)
            return false;
        resident_bytes_ -= bytes;
        return true;
    }

    bool cold_reclaim_allowed(uint64_t now_ns) const {
        return have_sample_ && now_ns >= keep_until_ns_;
    }
    // Advice only. Existing renderer ownership/unused-age guards and GPU completion remain authoritative.
    bool may_reclaim(const Reclaim &asset, uint64_t now_ns, uint64_t completed_value) const {
        if (!asset.speculative || !asset.cpu_recoverable || asset.gpu_written || !asset.renderer_safe_unused ||
            asset.in_flight || asset.last_gpu_use_value > completed_value || now_ns < keep_until_ns_)
            return false;
        return !asset.demanded ||
               (now_ns >= asset.last_demand_ns && now_ns - asset.last_demand_ns >= config_.return_grace_ns);
    }

    uint64_t resident_bytes() const {
        return resident_bytes_;
    }
    uint64_t reserved_bytes() const {
        return add(reserved_resident_, reserved_transient_);
    }
    uint64_t tracked_bytes() const {
        return add(resident_bytes_, reserved_bytes());
    }
    Stop stop_reason() const {
        return stopped_;
    }

  private:
    struct Slot {
        Ticket ticket{};
        uint64_t work_bytes = 0, cpu_ns = 0, gpu_ns = 0;
        bool bounds_failed = false, memory_only = false;
    };
    static uint64_t per_mib(uint64_t ns, uint64_t bytes) {
        return ns > kMax / kMiB ? kMax : divide_up(ns * kMiB, bytes);
    }
    static void update_rate(uint64_t &kept, uint64_t sample) {
        if (sample >= kept)
            kept = sample;
        else
            kept -= (kept - sample) / 8;
    }
    uint64_t estimate(uint64_t rate, uint64_t bytes) const {
        if (bytes > kMax / rate)
            return kMax;
        const uint64_t measured = divide_up(bytes * rate, kMiB);
        return add(add(measured, measured), config_.request_setup_ns);
    }
    uint64_t reserved_host() const {
        return add(sample_.uma ? reserved_resident_ : 0, reserved_transient_);
    }
    uint64_t budget_free() const {
        return subtract(subtract(sample_.effective_texture_budget_bytes, sample_.texture_bytes), reserved_resident_);
    }
    Slot *find(Ticket ticket) {
        if (!ticket.id)
            return nullptr;
        for (auto &slot : slots_)
            if (slot.ticket.id == ticket.id)
                return &slot;
        return nullptr;
    }
    void retire(Slot &slot) {
        reserved_resident_ -= slot.ticket.resident_limit_bytes;
        reserved_transient_ -= slot.ticket.transient_limit_bytes;
        slot = {};
    }
    Ticket reject(Stop reason) {
        stopped_ = reason;
        return {};
    }

    Config config_;
    Sample sample_{};
    std::array<Slot, 8> slots_{};
    uint64_t resident_bytes_ = 0, reserved_resident_ = 0, reserved_transient_ = 0, next_id_ = 0;
    uint64_t cpu_rate_ = 0, gpu_rate_ = 0, frame_cpu_ = 0, frame_gpu_ = 0;
    uint64_t frame_resident_ = 0, cpu_limit_ = 0, gpu_limit_ = 0, cpu_slack_ = 0, gpu_slack_ = 0;
    uint64_t last_imminent_frame_ = 0;
    uint64_t pause_until_ns_ = 0, keep_until_ns_ = 0;
    uint32_t frame_requests_ = 0, frame_attempts_ = 0, healthy_ = 0;
    bool have_sample_ = false, memory_stopped_ = true, demand_seen_ = false, halted_ = false, frame_open_ = false;
    bool cpu_measured_ = false, gpu_measured_ = false, have_imminent_ = false;
    Stop stopped_ = Stop::invalid;
};

} // namespace mkwvk::stream_pressure
