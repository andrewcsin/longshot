// Predictive scheduling owns metadata only. Every image is still made by texture_get
// from the current registration and submitted guest memory. ahead_mu protects the
// registration lists, model, reservations and statistics; GPU work runs unlocked.
struct StreamCandidate {
    nvn_tex item{};
    uint64_t signature = 0, resident_id = 0, eligible_ns = 0;
    uint64_t estimated_ns = 0, last_attempt_frame = 0;
    size_t index = 0;
};
struct StreamFlight {
    stream_pressure::Ticket ticket;
    uint64_t id, bytes, completion, cpu;
    bool consumed = false, quarantined = false;
};
struct StreamLoadingQuota {
    uint64_t bytes = 0, generation = 0;
    bool gate = false;
};
struct StreamCounts {
    uint64_t poses = 0, changes = 0, uses = 0, predicted = 0, legacy = 0, prepared = 0, selected = 0, hits = 0,
             wasted = 0;
    uint64_t evictions = 0, short_returns = 0, retained = 0, trims = 0, scan = 0, denied = 0, bad_bounds = 0;
};
static uint64_t stream_clock() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}
struct Streaming {
    stream_prediction::Model model;
    stream_portals::Book gates;
    struct ArrivalSample {
        uint64_t sig, cost, time;
    };
    std::deque<ArrivalSample> new_demand;
    std::unordered_map<uint64_t, uint64_t> gate_hints;
    stream_portals::Warmup gate_window;
    uint64_t gate_until = 0, scene_changed = 0;
    uint64_t gate_missing = 0, gate_known = 0, gate_alias = 0, gate_stale = 0, gate_dirty = 0;
    uint64_t crossings = 0, approaches = 0, gate_prepared = 0, gate_selected = 0, gate_hit = 0, entry_novel = 0,
             entry_performed = 0;
    stream_pressure::Controller pressure;
    ::stream_uma_pressure::Monitor uma_monitor;
    ::stream_uma_pressure::Decision uma_sample;
    ::stream_uma_pressure::ColdBudget uma_cold;
    uint64_t uma_log_sample = 0;
    bool uma_log_valid = false;
    std::unordered_map<uint64_t, StreamCandidate> registered;
    std::unordered_multimap<uint64_t, uint64_t> by_signature;
    std::vector<uint64_t> keys, predicted;
    std::deque<uint64_t> urgent;
    std::deque<std::pair<uint64_t, uint64_t>> to_index;
    std::priority_queue<std::pair<double, uint64_t>> boot_queue;
    std::unordered_map<uint64_t, uint64_t> boot_prior, boot_learn;
    uint64_t first_scene = 0, boot_scene = 0, learn_until = 0, extra_entry_bytes = 0, entry_jobs = 0, entry_hits = 0;
    std::atomic<bool> legacy_open{true}, work_available{false};
    bool loading = false;
    double cadence_ns = 16666667.0;
    std::unordered_map<uint64_t, uint64_t> charged, ghost, protect_until;
    std::vector<StreamFlight> flights;
    uint64_t observation = 0, observation_stale = 0;
    stream_observations::Batch<stream_observations::Observation, 1024> observations;
    std::atomic<uint64_t> observation_dropped{0}, effective_budget{0};
    StreamCounts counts;
    size_t cursor = 0;
    uint64_t gpu_sample_frame = 0;
    uint64_t previous_cpu_clock = 0, available = 0, mem_at = 0, pose_at = 0, scene = 0;
    uint64_t cold_allowance = 0, cold_images = 0, cold_bytes = 0;
    uint64_t loading_admissions = 0, loading_denied = 0, loading_cancelled = 0;
    uint64_t peak_reserved_bytes = 0, peak_realized_bytes = 0;
    uint64_t startup_generation = 1, loading_reserved_total = 0, loading_realized_total = 0, loading_refunded = 0,
             loading_refund_stale = 0;
    std::atomic<bool> trim_pending{false};
    uint64_t frame = 0, next_work_frame = 0, gpu_frame_ns = 0, decomp_bytes = 0, decomp_ns = 0;
    uint32_t scanned = 0, inspected = 0;
    bool loaded = false, positioned = false, demand_this_frame = false;
    std::atomic<bool> soft_pressure{false};
    float previous_yaw_rate = 0;
    Streaming()
        : pressure([] {
              stream_pressure::Config c;
              c.speculative_cap_bytes = 128ull << 20;
              c.max_request_total_bytes = 64ull << 20;
              c.max_request_resident_bytes = 12ull << 20;
              c.max_cpu_slice_ns = 350000;
              c.max_gpu_slice_ns = 500000;
              return c;
          }()) {}
};
static Streaming &streaming() {
    static Streaming s;
    return s;
}
static std::string stream_history_path() {
    const char *path = getenv("RX_VK_STREAM_HISTORY");
    return path && *path ? path : cache_path("longshot_view_history.bin");
}
static void stream_forget_signature(Streaming &s, uint64_t gpu, uint64_t sig) {
    if (!sig)
        return;
    auto span = s.by_signature.equal_range(sig);
    for (auto it = span.first; it != span.second; ++it)
        if (it->second == gpu) {
            s.by_signature.erase(it);
            break;
        }
}
static void stream_signature_set(Streaming &s, StreamCandidate &e, uint64_t sig) {
    if (e.signature == sig)
        return;
    stream_forget_signature(s, e.item.gpu, e.signature);
    e.signature = sig;
    if (sig)
        s.by_signature.emplace(sig, e.item.gpu);
}
static uint64_t stream_content(const nvn_texdesc &d, const nvn_texlayout &l, uint64_t gpu) {
    return stream_content_at(d, l, gpu);
}
static void stream_unreg(Streaming &s, uint64_t gpu) {
    auto pos = s.registered.find(gpu);
    if (pos == s.registered.end())
        return;
    auto &e = pos->second;
    stream_forget_signature(s, gpu, e.signature);
    if (e.index + 1 != s.keys.size()) {
        s.keys[e.index] = s.keys.back();
        s.registered.at(s.keys.back()).index = e.index;
    }
    s.keys.pop_back();
    s.registered.erase(pos);
}
static void stream_register_locked(const nvn_tex &t) {
    auto &s = streaming();
    if (auto it = s.registered.find(t.gpu); it != s.registered.end()) {
        if (it->second.item.serial == t.serial)
            return;
        stream_unreg(s, t.gpu);
    }
    constexpr size_t maximum = 8192;
    if (s.keys.size() >= maximum)
        stream_unreg(s, s.keys[s.cursor++ % s.keys.size()]);
    StreamCandidate e;
    e.item = t;
    e.eligible_ns = stream_clock() + 1000000000ull;
    e.index = s.keys.size();
    s.keys.push_back(t.gpu);
    s.registered.emplace(t.gpu, e);
    if (s.to_index.size() >= 16384)
        s.to_index.pop_front();
    s.to_index.emplace_back(t.gpu, t.serial);
}
// Bounded arrival manifest. Signatures select registrations to prewarm; original
// texture bytes always come from the registered object. The previous spawn is
// only a prior for loading frames, before the current camera snapshot exists.
struct StreamBootRecord {
    uint64_t signature, benefit_ns;
};
static void stream_boot_read(Streaming &s) {
    const std::string path = stream_history_path() + ".entry";
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file)
        return;
    uint64_t h[4]{};
    bool ok = std::fread(h, sizeof(h), 1, file) == 1 && h[0] == 0x32544f4f424c5355ull && h[1] && h[2] <= 1024;
    std::vector<StreamBootRecord> rows;
    if (ok) {
        rows.resize(h[2]);
        ok = std::fread(rows.data(), sizeof(StreamBootRecord), rows.size(), file) == rows.size() &&
             std::fgetc(file) == EOF && !std::ferror(file);
    }
    std::fclose(file);
    uint64_t check = 1469598103934665603ull;
    for (auto row : rows) {
        check = (check ^ row.signature) * 1099511628211ull;
        check = (check ^ row.benefit_ns) * 1099511628211ull;
    }
    if (ok && check == h[3]) {
        s.boot_scene = h[1];
        for (auto row : rows)
            if (row.signature)
                s.boot_prior[row.signature] = std::min<uint64_t>(row.benefit_ns, 1000000000);
    }
}
static void stream_boot_save(Streaming &s) {
    if (!s.first_scene || s.boot_learn.empty())
        return;
    std::vector<StreamBootRecord> rows;
    rows.reserve(s.boot_learn.size());
    for (auto [sig, cost] : s.boot_learn)
        rows.push_back({sig, cost});
    std::sort(rows.begin(), rows.end(), [](auto a, auto b) {
        return a.benefit_ns == b.benefit_ns ? a.signature < b.signature : a.benefit_ns > b.benefit_ns;
    });
    if (rows.size() > 1024)
        rows.resize(1024);
    uint64_t check = 1469598103934665603ull;
    for (auto row : rows) {
        check = (check ^ row.signature) * 1099511628211ull;
        check = (check ^ row.benefit_ns) * 1099511628211ull;
    }
    const uint64_t h[] = {0x32544f4f424c5355ull, s.first_scene, rows.size(), check};
    stream_cache_file::replace(stream_history_path() + ".entry", [&](FILE *file) {
        return std::fwrite(h, sizeof(h), 1, file) == 1 &&
               std::fwrite(rows.data(), sizeof(StreamBootRecord), rows.size(), file) == rows.size();
    });
}
static void stream_learn_entry(Streaming &s, uint64_t sig, uint64_t benefit) {
    auto it = s.boot_learn.find(sig);
    if (it != s.boot_learn.end())
        it->second = std::max(it->second, benefit);
    else if (s.boot_learn.size() < 2048)
        s.boot_learn.emplace(sig, benefit);
}
// Called only on the replay thread, with ahead_mu held. A registration is live
// metadata, whereas resident_id is only a remembered image claim. Validate the
// current source and resolve any still-uploaded alias before spending work on it.
static bool stream_same_storage(const nvn_tex &item, const Texture &tex);
static bool stream_gate_ready_locked(Streaming &s, StreamCandidate &e) {
    const uint64_t sig = stream_content(e.item.d, e.item.L, e.item.gpu);
    if (!sig || sig != e.signature) {
        stream_signature_set(s, e, sig);
        e.resident_id = 0;
        ++s.gate_stale;
        return false;
    }
    auto [a, b] = by_gpu.equal_range(e.item.gpu);
    for (; a != b; ++a) {
        Texture &t = *a->second;
        if (!t.uploaded || t.released || t.reuse_retire || !stream_same_storage(e.item, t))
            continue;
        // A current GPU-owned image is already the authoritative source. The
        // original draw path remains responsible for its synchronization.
        if (t.gpu_written) {
            e.resident_id = t.id;
            return false;
        }
        if (t.stream_signature.load(std::memory_order_relaxed) != sig)
            continue;
        static thread_local Ranges dirty;
        if (texture_dirty(t, t.upload_gen, dirty)) {
            ++s.gate_dirty;
            continue;
        }
        if (e.resident_id != t.id)
            ++s.gate_alias;
        e.resident_id = t.id;
        return false;
    }
    e.resident_id = 0;
    return true;
}
static void stream_index(Streaming &s, uint64_t now, bool loading) {
    const size_t attempts = loading ? 40 : 4;
    for (size_t i = 0; i < attempts && !s.to_index.empty(); ++i) {
        auto [gpu, serial] = s.to_index.front();
        auto it = s.registered.find(gpu);
        if (it == s.registered.end() || it->second.item.serial != serial) {
            s.to_index.pop_front();
            continue;
        }
        auto &e = it->second;
        if (e.eligible_ns > now)
            break;
        s.to_index.pop_front();
        ++s.counts.scan;
        if (!e.signature)
            stream_signature_set(s, e, stream_content(e.item.d, e.item.L, e.item.gpu));
        auto gate = s.gate_hints.find(e.signature);
        if (gate != s.gate_hints.end() && now < s.gate_until) {
            if (s.urgent.size() < 64)
                s.urgent.push_back(gpu);
            if (loading && s.boot_queue.size() < 1024)
                s.boot_queue.emplace(1e6 + double(gate->second) / (65536.0 + e.item.L.size), gpu);
        }
        auto h = s.boot_prior.find(e.signature);
        if (h != s.boot_prior.end() && !e.resident_id && loading && s.boot_queue.size() < 1024) {
            const double benefit = double(h->second) / (65536.0 + e.item.L.size);
            s.boot_queue.emplace(benefit, gpu);
        }
    }
}
static void stream_memory_peaks_locked(Streaming &s) {
    s.peak_reserved_bytes = std::max(s.peak_reserved_bytes, s.pressure.reserved_bytes());
    uint64_t realized = s.pressure.resident_bytes();
    for (const auto &flight : s.flights)
        if (!flight.consumed)
            realized = stream_pressure::add(realized, flight.bytes);
    s.peak_realized_bytes = std::max(s.peak_realized_bytes, realized);
}
static void stream_finish_flights_locked(Streaming &s) {
    for (auto it = s.flights.begin(); it != s.flights.end();) {
        if (it->completion > completed_value) {
            ++it;
            continue;
        }
        const auto bytes = it->consumed ? 0 : it->bytes;
        if (s.pressure.finish(it->ticket, bytes, it->cpu, 0)) {
            if (bytes)
                s.charged[it->id] = stream_pressure::add(s.charged[it->id], bytes);
            it = s.flights.erase(it);
        } else {
            // A live over-bound image keeps its claim until demand/retirement.
            if (!it->quarantined) {
                ++s.counts.bad_bounds;
                it->quarantined = true;
            }
            s.next_work_frame = s.frame + 300;
            ++it;
        }
    }
}
static stream_pressure::Ticket stream_loading_reserve_locked(Streaming &s, const nvn_tex &t) {
    if (::stream_uma_pressure::cgroup_speculation_inhibited()) {
        ++s.loading_denied;
        return {};
    }
    // Unsupported shapes retain the demand path; no unbounded sparse/layered work.
    if (t.d.depth > 1 || t.L.layers != 1 || t.d.samples > 1 || t.L.tileH > 5 || t.L.tileD) {
        ++s.loading_denied;
        return {};
    }
    for (const auto &flight : s.flights)
        if (flight.quarantined) {
            ++s.loading_denied;
            return {};
        }
    // Existing images do not pass texture_make's image-ceiling check. Their
    // retry upload must not recreate an unreserved persistent BC scratch set.
    auto [first, last] = by_gpu.equal_range(t.gpu);
    for (; first != last; ++first)
        if (stream_same_storage(t, *first->second) && first->second->bc) {
            std::lock_guard lock(bc_mu);
            if (!bc_have || (first->second->bc_resized && !bc_scratch2)) {
                ++s.loading_denied;
                return {};
            }
        }
    const auto request = stream_pressure::loading_request(t.d.width, t.d.height, t.d.levels, t.L.size);
    stream_pressure::Sample memory;
    memory.now_ns = stream_clock();
    memory.host_sample_ns = s.mem_at;
    memory.host_available_bytes = s.available;
    memory.host_known = s.mem_at != 0;
    memory.texture_bytes = total_bytes;
    memory.effective_texture_budget_bytes = s.effective_budget.load(std::memory_order_relaxed);
    memory.uma = dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    memory.renderer_pressure = linux_shortfall_bytes.load(std::memory_order_relaxed) > 0;
    memory.loading = s.loading;
    auto ticket = s.pressure.reserve_loading_memory(request, memory);
    if (ticket) {
        ++s.loading_admissions;
        stream_memory_peaks_locked(s);
    } else
        ++s.loading_denied;
    return ticket;
}
static void stream_loading_refund_locked(Streaming &s, StreamLoadingQuota &quota, uint64_t actual) {
    if (!quota.bytes)
        return;
    const uint64_t refund = quota.bytes - std::min(quota.bytes, actual);
    bool current = false;
    if (quota.gate)
        current = s.gate_window.refund(refund, quota.generation);
    else if (quota.generation == s.startup_generation && refund <= s.extra_entry_bytes) {
        s.extra_entry_bytes -= refund;
        current = true;
    }
    if (current)
        s.loading_refunded = stream_pressure::add(s.loading_refunded, refund);
    else
        ++s.loading_refund_stale;
    s.loading_realized_total = stream_pressure::add(s.loading_realized_total, actual);
    quota = {};
}
static bool stream_take_entry_locked(Streaming &s, nvn_tex &t, stream_pressure::Ticket &ticket,
                                     StreamLoadingQuota &quota) {
    if (!s.loading)
        return false;
    for (unsigned tries = 0; tries < 12 && !s.boot_queue.empty(); ++tries) {
        const uint64_t gpu = s.boot_queue.top().second;
        s.boot_queue.pop();
        auto it = s.registered.find(gpu);
        if (it == s.registered.end())
            continue;
        auto &e = it->second;
        const bool gate = s.gate_hints.count(e.signature) && stream_clock() < s.gate_until;
        const bool entry = s.boot_prior.count(e.signature) && (!s.scene || !s.boot_scene || s.scene == s.boot_scene);
        if (!e.signature || !(entry || gate) || !e.item.L.size || e.item.L.size > (4ull << 20) ||
            e.last_attempt_frame == s.frame)
            continue;
        if (!stream_gate_ready_locked(s, e))
            continue;
        e.last_attempt_frame = s.frame;
        ticket = stream_loading_reserve_locked(s, e.item);
        if (!ticket)
            continue;
        // Episode quotas cap final image memory; concurrent staging/decode is
        // bounded separately by the shared resident+transient ticket ledger.
        const uint64_t image_bound = ticket.resident_limit_bytes;
        if ((gate && !s.gate_window.charge(image_bound, stream_clock())) ||
            (!gate && image_bound > (64ull << 20) - std::min<uint64_t>(s.extra_entry_bytes, 64ull << 20))) {
            s.pressure.cancel(ticket);
            ticket = {};
            ++s.loading_cancelled;
            continue;
        }
        if (!gate)
            s.extra_entry_bytes += image_bound;
        quota = {image_bound, gate ? s.gate_window.generation() : s.startup_generation, gate};
        s.loading_reserved_total = stream_pressure::add(s.loading_reserved_total, image_bound);
        t = e.item;
        ++s.entry_jobs;
        if (!ahead_drawn.count(texture_ahead::place(e.signature, gpu)))
            ++s.entry_novel;
        if (gate)
            ++s.gate_selected;
        ++s.counts.selected;
        return true;
    }
    return false;
}

static void stream_gone_locked(const nvn_tex &t) {
    auto &s = streaming();
    auto it = s.registered.find(t.gpu);
    if (it != s.registered.end() && it->second.item.serial == t.serial)
        stream_unreg(s, t.gpu);
}
// Only hints are delayed. The owner drains them before publishing a new pose.
// Registration serials reject replacement objects; observations never claim residency.
static void stream_observations_locked(Streaming &s) {
    s.observations.drain([&](const stream_observations::Observation &observation) {
        if (!s.positioned || observation.generation != s.observation) {
            ++s.observation_stale;
            return;
        }
        auto it = s.registered.find(observation.gpu);
        if (it == s.registered.end() || it->second.item.serial != observation.registration ||
            it->second.signature != observation.signature) {
            ++s.observation_stale;
            return;
        }
        s.model.observe(observation.signature);
        ++s.counts.uses;
        if (s.gates.collecting(s.pose_at / 1e9))
            s.gates.observe_asset(observation.signature, std::max<uint64_t>(it->second.estimated_ns, 20000),
                                  s.pose_at / 1e9);
    });
}
static void stream_use(Texture &t, uint64_t generation) {
    if (ahead_running)
        return;
    auto &s = streaming();
    // Debt release is synchronous and independent of pose/history availability.
    if (t.stream.pending.load(std::memory_order_acquire)) {
        std::lock_guard lk(ahead_mu);
        const uint64_t sig = t.stream_signature.load(std::memory_order_relaxed);
        const auto reg = s.registered.find(t.gpu);
        const bool canonical = sig && t.uploaded && !t.gpu_written && !t.released && !t.reuse_retire &&
                               !t.retry_frame && reg != s.registered.end() && reg->second.signature == sig &&
                               reg->second.item.serial == t.stream.registration.load(std::memory_order_relaxed) &&
                               reg->second.resident_id == t.id && stream_same_storage(reg->second.item, t);
        const auto demand = t.stream.consume(canonical);
        if (demand.hit)
            ++s.counts.hits;
        if (demand.entry_hit)
            ++s.entry_hits;
        if (demand.gate_hit)
            ++s.gate_hit;
        // Multiple attempts can have tickets for one image. Retire all claims,
        // counting one genuine demand hit above rather than one per accounting leg.
        for (auto &flight : s.flights)
            if (flight.id == t.id)
                flight.consumed = true;
        if (auto charge = s.charged.find(t.id); charge != s.charged.end()) {
            s.pressure.release_speculative(charge->second);
            s.charged.erase(charge);
        }
    }
    const uint64_t sig = t.stream_signature.load(std::memory_order_relaxed);
    const bool learn = t.stream.learn(generation, sig);
    if (!learn || !t.uploaded || t.gpu_written || t.released || t.reuse_retire || t.retry_frame)
        return;
    const stream_observations::Observation observation{generation, sig, t.gpu,
                                                       t.stream.registration.load(std::memory_order_relaxed)};
    if (!s.observations.push(observation))
        s.observation_dropped.fetch_add(1, std::memory_order_relaxed);
}
static bool stream_same_storage(const nvn_tex &item, const Texture &tex) {
    const auto &a = item.d;
    const auto &b = tex.d;
    const auto &x = item.L;
    const auto &y = tex.L;
    return item.gpu == tex.gpu && a.target == b.target && a.format == b.format && a.flags == b.flags &&
           a.width == b.width && a.height == b.height && a.depth == b.depth && a.levels == b.levels &&
           a.samples == b.samples && a.stride == b.stride && x.size == y.size && x.layer_size == y.layer_size &&
           x.layers == y.layers && x.tileH == y.tileH && x.tileD == y.tileD && x.bpb == y.bpb;
}
// Called only following an actual upload() result, including its proven ASTC reuse path.
static void stream_after_upload(Texture &t, bool first, bool ok, int64_t ns) {
    if (!stream_enabled() || !ahead_wanted(t.d, t.gpu, t.L.size))
        return;
    stream_confirmed_texture = nullptr;
    stream_confirmed_serial = 0;
    auto &s = streaming();
    std::lock_guard lk(ahead_mu);
    const uint64_t serial = t.stream.confirm_upload(ok);
    t.stream_signature.store(0, std::memory_order_relaxed);
    t.stream.registration.store(0, std::memory_order_relaxed);
    auto it = s.registered.find(t.gpu);
    if (it != s.registered.end() && it->second.resident_id == t.id)
        it->second.resident_id = 0;
    if (!ok || t.gpu_written)
        return;
    if (ahead_running && stream_expected_gpu &&
        (stream_expected_gpu != t.gpu || it == s.registered.end() ||
         it->second.item.serial != stream_expected_registration))
        return;
    const auto sig = stream_content(t.d, t.L, t.gpu);
    if (!sig || it == s.registered.end() || !stream_same_storage(it->second.item, t))
        return;
    auto &e = it->second;
    stream_signature_set(s, e, sig);
    e.resident_id = t.id;
    t.stream_signature.store(sig, std::memory_order_relaxed);
    t.stream.registration.store(e.item.serial, std::memory_order_relaxed);
    stream_confirmed_texture = &t;
    stream_confirmed_serial = serial;
    e.estimated_ns = e.estimated_ns ? (e.estimated_ns * 3 + ns) / 4 : ns;
    if (first && !ahead_running && (!s.first_scene || stream_clock() < s.learn_until))
        stream_learn_entry(s, sig, std::max<uint64_t>(ns, 1));
    if (!ahead_running) {
        s.decomp_bytes += uint64_t(t.width) * t.height * 4;
        s.decomp_ns += ns;
        if (first) {
            s.pressure.note_demand();
            s.demand_this_frame = true;
            if (!s.positioned || s.loading) {
                if (s.new_demand.size() >= 384)
                    s.new_demand.pop_front();
                s.new_demand.push_back({sig, uint64_t(std::max<int64_t>(1, ns)), stream_clock()});
            }
            auto gone = s.ghost.find(sig);
            if (gone != s.ghost.end()) {
                if (s.frame - gone->second <= 120) {
                    ++s.counts.short_returns;
                    if (s.protect_until.size() < 512 || s.protect_until.count(sig))
                        s.protect_until[sig] = stream_clock() + 5000000000ull;
                }
                s.ghost.erase(gone);
            }
        }
    }
}
static bool stream_prepared_locked(Streaming &s, Texture &t, bool entry, uint64_t registration) {
    const uint64_t sig = t.stream_signature.load(std::memory_order_relaxed);
    const auto reg = s.registered.find(t.gpu);
    if (stream_confirmed_texture != &t || !stream_confirmed_serial || !sig || !t.uploaded || t.gpu_written ||
        t.released || t.reuse_retire || t.retry_frame || reg == s.registered.end() ||
        reg->second.item.serial != registration ||
        registration != t.stream.registration.load(std::memory_order_relaxed) || reg->second.signature != sig ||
        reg->second.resident_id != t.id || !stream_same_storage(reg->second.item, t))
        return false;
    const bool gate = s.gate_hints.count(sig) && stream_clock() < s.gate_until;
    const uint32_t kind = (entry ? stream_observations::entry : 0u) | (gate ? stream_observations::gate : 0u);
    if (!t.stream.prefetch(stream_confirmed_serial, kind))
        return false;
    ++s.counts.prepared;
    if (entry)
        ++s.entry_performed;
    if (gate)
        ++s.gate_prepared;
    return true;
}
static void stream_freed(Texture &t) {
    if (!t.stream.pending.load(std::memory_order_relaxed) && !t.stream.successful.load(std::memory_order_relaxed) &&
        !t.stream_signature.load(std::memory_order_relaxed))
        return;
    auto &s = streaming();
    std::lock_guard lk(ahead_mu);
    s.uma_cold.freed(t.id, t.bytes + t.pad); // Cache residency retired; physical VMA release is not implied.
    const auto unused = t.stream.consume(false);
    auto e = s.registered.find(t.gpu);
    if (e != s.registered.end() && e->second.resident_id == t.id)
        e->second.resident_id = 0;
    bool wasted = unused.release_debt;
    for (auto &flight : s.flights)
        if (flight.id == t.id) {
            wasted |= !flight.consumed && flight.bytes;
            flight.consumed = true;
        }
    if (auto charge = s.charged.find(t.id); charge != s.charged.end()) {
        s.pressure.release_speculative(charge->second);
        s.charged.erase(charge);
        wasted = true;
    }
    if (wasted)
        ++s.counts.wasted;
}
static void stream_evicted(const Texture &t) {
    if (!t.stream_signature || t.gpu_written)
        return;
    auto &s = streaming();
    std::lock_guard lk(ahead_mu);
    if (s.ghost.size() >= 1024 && !s.ghost.count(t.stream_signature))
        s.ghost.erase(s.ghost.begin());
    s.ghost[t.stream_signature] = s.frame;
    ++s.counts.evictions;
}
static bool stream_keep_locked(Streaming &s, const Texture &t, uint64_t now) {
    if (!t.stream_signature || t.gpu_written)
        return false;
    auto it = s.protect_until.find(t.stream_signature);
    return (it != s.protect_until.end() && it->second > now) || s.model.retain(t.stream_signature);
}
static void stream_prioritize(std::vector<std::pair<uint64_t, Texture *>> &order, uint64_t minimum_age) {
    auto &s = streaming();
    std::lock_guard lk(ahead_mu);
    const uint64_t now = stream_clock();
    const auto end =
        std::find_if(order.begin(), order.end(), [&](const auto &p) { return frame_no - p.first < minimum_age; });
    // Keep the original positions of render targets and all assets without a verified
    // source. Reorder only CPU-restorable textures within the original age frontier.
    struct Ranked {
        double cost_per_byte;
        std::pair<uint64_t, Texture *> item;
    };
    static thread_local std::vector<Ranked> ranked;
    static thread_local std::vector<size_t> positions;
    ranked.clear();
    positions.clear();
    for (auto it = order.begin(); it != end; ++it) {
        const auto *tex = it->second;
        const uint64_t sig = tex->stream_signature.load(std::memory_order_relaxed);
        if (!sig || tex->gpu_written || !tex->uploaded || tex->released)
            continue;
        auto reg = s.registered.find(tex->gpu);
        if (reg == s.registered.end() || reg->second.signature != sig || reg->second.resident_id != tex->id)
            continue;
        const bool hot = stream_keep_locked(s, *tex, now);
        const uint64_t age = frame_no - it->first, bytes = std::max<uint64_t>(1, tex->bytes + tex->pad);
        const double cost = std::clamp<uint64_t>(reg->second.estimated_ns, 20000, 25000000);
        double score = cost / (65536.0 + bytes) / (1.0 + double(age) / 90.0);
        if (s.charged.count(tex->id))
            score = -2;
        if (hot) {
            score += 1000;
            ++s.counts.retained;
        }
        if (now < s.gate_until && s.gate_hints.count(sig))
            score += 500;
        if (auto it = s.protect_until.find(sig); it != s.protect_until.end() && it->second > now)
            score += 500;
        ranked.push_back({score, *it});
        positions.push_back(size_t(it - order.begin()));
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const Ranked &a, const Ranked &b) { return a.cost_per_byte < b.cost_per_byte; });
    for (size_t i = 0; i < positions.size(); ++i)
        order[positions[i]] = ranked[i].item;
}
static bool stream_trim(const Texture &t, uint64_t completed) {
    auto &s = streaming();
    if (!s.trim_pending.load(std::memory_order_relaxed) || !t.stream_signature || t.gpu_written || t.sparse ||
        t.released || !t.uploaded || t.last_value > completed)
        return false;
    std::lock_guard lk(ahead_mu);
    const uint64_t now = stream_clock(), sig = t.stream_signature.load(std::memory_order_relaxed);
    const uint64_t bytes = t.bytes + t.pad;
    const bool speculative = s.charged.count(t.id) != 0;
    const bool base_cold = stream_pressure::cold_fits(s.cold_allowance, bytes, frame_no - t.last_frame);
    const bool extra_cold = !speculative && !base_cold;
    struct Probe {
        ::stream_uma_pressure::ColdBudget *budget = nullptr;
        uint64_t start = 0;
        void finish() {
            if (budget) {
                budget->finish_attempt(stream_clock() - start);
                budget = nullptr;
            }
        }
        ~Probe() {
            finish();
        }
    } probe;
    if (extra_cold) {
        if (!stream_pressure::cold_fits(s.uma_cold.allowance(), bytes, frame_no - t.last_frame) ||
            !s.uma_cold.begin_attempt(bytes))
            return false;
        probe.budget = &s.uma_cold;
        probe.start = now;
    }
    if (stream_keep_locked(s, t, now) || (now < s.gate_until && s.gate_hints.count(sig)))
        return false;
    stream_pressure::Reclaim asset{};
    asset.speculative = speculative;
    asset.cpu_recoverable = true;
    asset.renderer_safe_unused = true;
    asset.last_gpu_use_value = t.last_value;
    if (asset.speculative) {
        if (!s.soft_pressure || !s.pressure.may_reclaim(asset, now, completed))
            return false;
        ++s.counts.trims;
        return true;
    }
    if (!stream_pressure::cold_fits(base_cold ? s.cold_allowance : s.uma_cold.allowance(), bytes,
                                    frame_no - t.last_frame) ||
        !s.pressure.cold_reclaim_allowed(now))
        return false;
    const auto reg = s.registered.find(t.gpu);
    if (reg == s.registered.end() || reg->second.resident_id != t.id || reg->second.signature != sig ||
        !stream_same_storage(reg->second.item, t) || s.model.query(sig).priority >= 0.15f)
        return false;
    for (const auto &f : s.flights)
        if (f.id == t.id)
            return false;
    if (base_cold)
        s.cold_allowance -= bytes;
    else {
        probe.finish();
        if (!s.uma_cold.select(t.id, bytes))
            return false;
    }
    s.cold_bytes += bytes;
    ++s.cold_images;
    return true;
}
static uint64_t stream_scene_id(const char *name) {
    uint64_t h = 1469598103934665603ull;
    for (; *name; ++name)
        h = (h ^ static_cast<unsigned char>(*name)) * 1099511628211ull;
    return h ? h : 1;
}
static void stream_pose(Streaming &s, uint64_t now) {
    if (now - s.pose_at < 250000000ull)
        return;
    s.pose_at = now;
    ::stream_prediction::View view{};
    view.seconds = now / 1e9;
    view.valid = false;
    if (host && host->version >= 30 && host->perf_tracking && host->perf_info) {
        host->perf_tracking(1);
        char area[128]{};
        float pose[5]{};
        int64_t movies[5]{};
        int valid = 0;
        host->perf_info(area, sizeof area, movies, pose, &valid);
        if (*area) {
            const uint64_t scene = stream_scene_id(area);
            if (scene != s.scene) {
                s.scene = scene;
                s.scene_changed = now;
                ++s.counts.changes;
            }
            if (now - s.scene_changed < 1000000000ull)
                valid = 0;
            view.scene = scene;
            view.x = pose[0];
            view.y = pose[1];
            view.z = pose[2];
            view.yaw_degrees = pose[3] * 57.29577951308232f;
            view.valid = valid != 0;
        }
    }
    if (view.valid && !s.first_scene) {
        s.first_scene = view.scene;
        s.learn_until = now + 5000000000ull;
    }
    s.model.update(view);
    s.positioned = view.valid;
    s.urgent.clear();
    ++s.observation;
    stream_pose_generation.store(view.valid ? s.observation : 0, std::memory_order_release);
    const float rate = s.model.motion().yaw_degrees_per_second;
    if (rate * s.previous_yaw_rate < 0 && std::abs(rate - s.previous_yaw_rate) > 80)
        s.pressure.note_turn(now);
    s.previous_yaw_rate = rate;
    const stream_portals::Edge *edge = nullptr;
    if (view.valid) {
        if (s.gates.observe_pose({view.scene, view.seconds, view.x, view.y, view.z})) {
            ++s.crossings;
            for (const auto &sample : s.new_demand)
                if (now - sample.time < 2500000000ull)
                    s.gates.observe_asset(sample.sig, sample.cost, view.seconds);
            s.new_demand.clear();
        }
        edge = s.gates.next();
        if (edge) {
            if (s.gate_window.arm(view.scene, edge->to, now))
                ++s.approaches;
            s.gate_hints.clear();
            for (const auto &item : edge->assets)
                s.gate_hints.emplace(item.sig, item.cost);
        }
        ++s.counts.poses;
        s.model.suggest(s.predicted, 32, [&](uint64_t sig) {
            auto [a, b] = s.by_signature.equal_range(sig);
            for (; a != b; ++a)
                if (!s.registered.at(a->second).resident_id)
                    return true;
            return false;
        });
        for (auto sig : s.predicted) {
            auto [a, b] = s.by_signature.equal_range(sig);
            for (; a != b && s.urgent.size() < 64; ++a)
                if (!s.registered.at(a->second).resident_id)
                    s.urgent.push_back(a->second);
        }
    }
    s.gate_window.update(view.scene, view.valid, s.loading, now);
    s.gate_until = s.gate_window.until();
    if (!s.gate_window.active(now))
        s.gate_hints.clear();
    s.gate_missing = s.gate_known = 0;
    if (now < s.gate_until) {
        for (const auto &[sig, cost] : s.gate_hints) {
            auto [a, b] = s.by_signature.equal_range(sig);
            if (a == b) {
                ++s.gate_missing;
                continue;
            }
            ++s.gate_known;
            for (; a != b && s.urgent.size() < 96; ++a) {
                const auto &e = s.registered.at(a->second);
                s.urgent.push_back(a->second);
                if (s.loading && s.boot_queue.size() < 1024)
                    s.boot_queue.emplace(1e6 + double(cost) / (65536.0 + e.item.L.size), a->second);
            }
        }
    }
    for (auto it = s.protect_until.begin(); it != s.protect_until.end();)
        if (it->second <= now)
            it = s.protect_until.erase(it);
        else
            ++it;
}
static void stream_frame(int64_t draws, uint64_t gpu_total) {
    auto &s = streaming();
    const auto now = stream_clock();
    std::lock_guard lk(ahead_mu);
    if (!s.loaded) {
        s.loaded = true;
        const bool ok = ::stream_prediction::load_file(s.model, stream_history_path());
        stream_boot_read(s);
        s.gates.load(stream_history_path() + ".gates");
        logf("vk: predictive streaming history %s (%zu bins)", ok ? "loaded" : "new", s.model.bin_count());
    }
    ++s.frame;
    s.scanned = 0;
    s.inspected = 0;
    stream_observations_locked(s);
    s.loading = draws < 200;
    stream_index(s, now, s.loading);
    stream_pose(s, now);
    stream_finish_flights_locked(s);
    if (now - s.mem_at >= 250000000ull) {
#if defined(_WIN32)
        MEMORYSTATUSEX mem{};
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem)) {
            s.available = mem.ullAvailPhys;
            s.mem_at = now;
        }
#else
        uint64_t avail = 0, swap = 0;
        if (linux_pressure::read_meminfo(&avail, &swap)) {
            s.available = avail;
            s.mem_at = now;
        }
#endif
    }
    const auto wall = s.previous_cpu_clock ? now - s.previous_cpu_clock : 0;
    s.previous_cpu_clock = now;
    static uint64_t gpu_then = 0;
    const uint64_t measured_gpu = gpu_total >= gpu_then ? gpu_total - gpu_then : 0;
    gpu_then = gpu_total;
    if (measured_gpu && measured_gpu < 100000000ull) {
        s.gpu_frame_ns = measured_gpu;
        s.gpu_sample_frame = s.frame;
    }
    const uint64_t budget = s.effective_budget.load(std::memory_order_relaxed);
    s.soft_pressure.store(
        budget && (total_bytes > budget - budget / 8 || (s.available && s.available < 2ull * 1024 * 1024 * 1024)),
        std::memory_order_relaxed);
    const bool near_portal = now < s.gate_until && !s.gate_hints.empty();
    s.cold_allowance = stream_pressure::cold_allowance(budget, total_bytes, s.available,
                                                       s.positioned && (!s.urgent.empty() || near_portal));
    s.uma_sample = s.uma_monitor.poll(total_bytes, dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU,
                                      stream_enabled());
    const uint64_t uma_allowance =
        s.uma_sample.valid && s.uma_sample.reclaim
            ? stream_pressure::cold_allowance(budget, total_bytes, s.uma_sample.available, true, s.uma_sample.reserve)
            : 0;
    s.uma_cold.begin(s.uma_sample, uma_allowance);
    static const bool trace_memory = [] {
        const char *p = std::getenv("RX_VK_STREAM_MEMORY_TRACE");
        return p && !std::strcmp(p, "1");
    }();
    // Opt-in: at most one line per new 1Hz sample, with actual
    // renderer texture bytes and a monotonic timestamp matching hardware.csv's clock.
    if (trace_memory && (s.uma_sample.sample_ns != s.uma_log_sample || s.uma_sample.valid != s.uma_log_valid)) {
        s.uma_log_sample = s.uma_sample.sample_ns;
        s.uma_log_valid = s.uma_sample.valid;
        logf("stream UMA t_ns=%llu sample_ns=%llu texture_mib=%llu valid=%d inhibit=%d reason=%s avail_mib=%llu "
             "reserve_mib=%llu ram_mib=%llu reserve_fall_mib_s=%llu system_pageout_mib_s=%llu system_full_us_s=%llu "
             "growth_mib=%llu fall_mib=%llu selected_mib=%llu cache_reclaimed_mib=%llu "
             "cg_valid=%d cg_located=%d cg_inhibit=%d cg_limit_mib=%llu cg_current_mib=%llu cg_raw_headroom_mib=%llu "
             "cg_headroom_mib=%llu cg_clean_file_mib=%llu cg_shmem_mib=%llu cg_reserve_mib=%llu "
             "cg_high_delta=%llu cg_max_delta=%llu cg_swap0=%d cg_complete=%d cg_ancestors=%zu cg_read_us=%llu",
             (unsigned long long)now, (unsigned long long)s.uma_sample.sample_ns,
             (unsigned long long)(s.uma_sample.textures >> 20), int(s.uma_sample.valid), int(s.uma_sample.inhibited),
             ::stream_uma_pressure::reason_name(s.uma_sample.reason),
             (unsigned long long)(s.uma_sample.available >> 20), (unsigned long long)(s.uma_sample.reserve >> 20),
             (unsigned long long)(s.uma_sample.ram >> 20), (unsigned long long)(s.uma_sample.fall_bps >> 20),
             (unsigned long long)(s.uma_sample.pageout_bps >> 20), (unsigned long long)s.uma_sample.full_us_per_second,
             (unsigned long long)(s.uma_sample.growth_bytes >> 20), (unsigned long long)(s.uma_sample.fall_bytes >> 20),
             (unsigned long long)(s.uma_cold.selected_bytes >> 20),
             (unsigned long long)(s.uma_cold.reclaimed_bytes >> 20), int(s.uma_sample.cgroup.valid),
             int(s.uma_sample.cgroup.located), int(s.uma_sample.cgroup.inhibited),
             (unsigned long long)(s.uma_sample.cgroup.limit >> 20),
             (unsigned long long)(s.uma_sample.cgroup.current >> 20),
             (unsigned long long)(s.uma_sample.cgroup.raw_headroom >> 20),
             (unsigned long long)(s.uma_sample.cgroup.headroom >> 20),
             (unsigned long long)(s.uma_sample.cgroup.clean_file >> 20),
             (unsigned long long)(s.uma_sample.cgroup.shmem >> 20),
             (unsigned long long)(s.uma_sample.cgroup.reserve >> 20),
             (unsigned long long)s.uma_sample.cgroup.high_delta, (unsigned long long)s.uma_sample.cgroup.max_delta,
             int(s.uma_sample.cgroup.swap_prohibited), int(s.uma_sample.cgroup.complete), s.uma_sample.cgroup.ancestors,
             (unsigned long long)(s.uma_sample.cgroup.read_ns / 1000));
    }
    s.trim_pending.store(s.cold_allowance || s.uma_cold.allowance() || (s.soft_pressure && !s.charged.empty()),
                         std::memory_order_relaxed);
    s.legacy_open.store(s.loading && !s.soft_pressure && !s.uma_sample.inhibited, std::memory_order_relaxed);
    stream_pressure::Sample a;
    a.frame = s.frame;
    a.now_ns = now;
    a.host_sample_ns = s.mem_at;
    a.host_available_bytes = s.available;
    a.host_known = s.mem_at != 0;
    a.texture_bytes = total_bytes;
    a.effective_texture_budget_bytes = budget;
    a.renderer_pressure = linux_shortfall_bytes.load(std::memory_order_relaxed) > 0;
    a.timing_frame = s.frame - 1;
    a.uma = dev.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    const auto last = fps_breakdown_on() ? fps_last_frame() : fps_stats::Frame{};
    const uint64_t pace = (last.at_ns > 0 && now >= uint64_t(last.at_ns) && now - uint64_t(last.at_ns) < 100000000)
                              ? uint64_t(std::max(0.f, last.part[fps_stats::kPace]) * 1e6)
                              : 0;
    a.frame_ns = wall;
    a.pacing_ns = std::min<uint64_t>(pace, wall);
    a.paced = a.pacing_ns > 300000;
    a.loading = draws < 200;
    a.cpu_busy_ns = a.frame_ns - a.pacing_ns;
    a.gpu_busy_ns = s.gpu_frame_ns;
    if (last.part[fps_stats::kGame] + last.part[fps_stats::kRender] > 0 && now >= uint64_t(last.at_ns) &&
        now - uint64_t(last.at_ns) < 100000000)
        a.cpu_busy_ns = uint64_t(std::max(0.f, last.part[fps_stats::kGame] + last.part[fps_stats::kRender]) * 1e6);
    a.timing_known = wall > 0 && s.gpu_frame_ns > 0 && s.frame - s.gpu_sample_frame < 12;
    // The 60-FPS target remains the floor. On a slower traversal, use only the
    // headroom on a frame that was cheaper than its recent natural cadence.
    if (!a.loading && wall > 0 && wall < 50000000)
        s.cadence_ns += (double(wall) - s.cadence_ns) / 32.0;
    s.pressure.time_target(a.loading ? 16666667 : uint64_t(std::clamp(s.cadence_ns, 16666667.0, 33333333.0)));
    a.demand_pending = false;
    s.pressure.begin_frame(a);
    s.work_available.store(!s.uma_sample.inhibited && !s.urgent.empty() &&
                               s.pressure.stop_reason() == stream_pressure::Stop::none,
                           std::memory_order_relaxed);
    if (s.decomp_bytes && s.decomp_ns) {
        // CPU submission time is observed; GPU upload cost is a conservative startup seed until direct timing is
        // available.
        s.pressure.observe_upload(s.decomp_bytes, s.decomp_ns, 0);
    }
    s.decomp_bytes = s.decomp_ns = 0;
    s.demand_this_frame = false;
    if (s.frame % 120 == 0)
        logf("stream memory loading_admit=%llu loading_deny=%llu loading_cancel=%llu reserved_peak_mib=%.3f "
             "realized_peak_mib=%.3f reserved_mib=%.3f resident_mib=%.3f flights=%zu",
             (unsigned long long)s.loading_admissions, (unsigned long long)s.loading_denied,
             (unsigned long long)s.loading_cancelled, s.peak_reserved_bytes / 1048576.0,
             s.peak_realized_bytes / 1048576.0, s.pressure.reserved_bytes() / 1048576.0,
             s.pressure.resident_bytes() / 1048576.0, s.flights.size());
    if (s.frame % 120 == 0)
        logf("stream loading image_reserved_total_mib=%.3f image_realized_total_mib=%.3f image_refunded_mib=%.3f "
             "refund_stale=%llu",
             s.loading_reserved_total / 1048576.0, s.loading_realized_total / 1048576.0, s.loading_refunded / 1048576.0,
             (unsigned long long)s.loading_refund_stale);
    if (s.frame % 120 == 0)
        logf("stream frame=%llu draws=%lld pose=%llu bins=%zu registered=%zu indexed=%zu wanted=%zu scanned=%llu "
             "pred=%llu fallback=%llu prepared=%llu hit=%llu wasted=%llu use=%llu evict=%llu return=%llu protect=%llu "
             "trim=%llu denied=%llu bad=%llu held_mib=%llu stop=%d entry=%llu known_entry=%zu entry_hits=%llu "
             "entry_novel=%llu edges=%zu crossings=%llu approaches=%llu gate_jobs=%llu gate_hits=%llu gate_known=%llu "
             "gate_missing=%llu gate_alias=%llu gate_stale=%llu gate_dirty=%llu gate_bytes=%llu cold_images=%llu "
             "cold_mib=%llu selected=%llu entry_performed=%llu gate_selected=%llu obs_dropped=%llu obs_stale=%llu "
             "uma_inhibit=%d uma_reason=%s uma_texture_mib=%llu uma_sample_ns=%llu uma_selected_mib=%llu "
             "uma_cache_reclaimed_mib=%llu",
             (unsigned long long)s.frame, (long long)draws, (unsigned long long)s.counts.poses, s.model.bin_count(),
             s.keys.size(), s.by_signature.size(), s.urgent.size(), (unsigned long long)s.counts.scan,
             (unsigned long long)s.counts.predicted, (unsigned long long)s.counts.legacy,
             (unsigned long long)s.counts.prepared, (unsigned long long)s.counts.hits,
             (unsigned long long)s.counts.wasted, (unsigned long long)s.counts.uses,
             (unsigned long long)s.counts.evictions, (unsigned long long)s.counts.short_returns,
             (unsigned long long)s.counts.retained, (unsigned long long)s.counts.trims,
             (unsigned long long)s.counts.denied, (unsigned long long)s.counts.bad_bounds,
             (unsigned long long)(s.pressure.tracked_bytes() >> 20), int(s.pressure.stop_reason()),
             (unsigned long long)s.entry_jobs, s.boot_prior.size(), (unsigned long long)s.entry_hits,
             (unsigned long long)s.entry_novel, s.gates.size(), (unsigned long long)s.crossings,
             (unsigned long long)s.approaches, (unsigned long long)s.gate_prepared, (unsigned long long)s.gate_hit,
             (unsigned long long)s.gate_known, (unsigned long long)s.gate_missing, (unsigned long long)s.gate_alias,
             (unsigned long long)s.gate_stale, (unsigned long long)s.gate_dirty,
             (unsigned long long)s.gate_window.bytes(), (unsigned long long)s.cold_images,
             (unsigned long long)(s.cold_bytes >> 20), (unsigned long long)s.counts.selected,
             (unsigned long long)s.entry_performed, (unsigned long long)s.gate_selected,
             (unsigned long long)s.observation_dropped.load(std::memory_order_relaxed),
             (unsigned long long)s.observation_stale, int(s.uma_sample.inhibited),
             ::stream_uma_pressure::reason_name(s.uma_sample.reason), (unsigned long long)(s.uma_sample.textures >> 20),
             (unsigned long long)s.uma_sample.sample_ns, (unsigned long long)(s.uma_cold.selected_bytes >> 20),
             (unsigned long long)(s.uma_cold.reclaimed_bytes >> 20));
}
static bool stream_small(const nvn_tex &t) {
    return t.d.width <= 1024 && t.d.height <= 1024 && t.d.depth <= 1 && t.L.layers == 1 && t.d.samples <= 1 &&
           t.L.size && t.L.size <= (1ull << 20);
}
static bool stream_pick_locked(Streaming &s, uint64_t now, nvn_tex &out, stream_pressure::Ticket &ticket) {
    if (::stream_uma_pressure::speculation_inhibited() || s.next_work_frame > s.frame || s.keys.empty() ||
        s.urgent.empty() || s.inspected >= 16 || s.pressure.stop_reason() != stream_pressure::Stop::none)
        return false;
    auto resolve = [&](StreamCandidate &e) -> bool {
        if (e.eligible_ns > now || !stream_small(e.item))
            return false;
        const bool gate = s.gate_hints.count(e.signature) && now < s.gate_until;
        if (gate) {
            if (!stream_gate_ready_locked(s, e))
                return false;
        } else if (e.resident_id)
            return false;
        if (!e.signature) {
            if (s.scanned >= 8)
                return false;
            ++s.scanned;
            stream_signature_set(s, e, stream_content(e.item.d, e.item.L, e.item.gpu));
        }
        return e.signature != 0;
    };
    StreamCandidate *best = nullptr;
    double score = 0;
    const auto consider = [&](uint64_t gpu, bool predicted) {
        auto pos = s.registered.find(gpu);
        if (pos == s.registered.end())
            return;
        auto &e = pos->second;
        if (!resolve(e) || e.last_attempt_frame == s.frame)
            return;
        const auto v = s.model.query(e.signature);
        const bool history = ahead_drawn.count(texture_ahead::place(e.signature, gpu)) != 0;
        const bool gate = s.gate_hints.count(e.signature) && now < s.gate_until;
        if (!v.learned && !history && !gate)
            return;
        const double probability = gate ? 0.8 : v.learned ? std::max(0.03f, v.priority) : (s.positioned ? 0.018 : 0.16);
        const double cost = e.estimated_ns ? e.estimated_ns : 40000.0 + 2.0 * e.item.L.size;
        const double value = probability * cost / (65536.0 + e.item.L.size);
        if (!best || value > score) {
            best = &e;
            score = value;
        }
        if (predicted)
            ++s.counts.predicted;
    };
    while (!s.urgent.empty() && s.inspected < 16) {
        uint64_t gpu = s.urgent.front();
        s.urgent.pop_front();
        ++s.inspected;
        consider(gpu, true);
    }
    if (!best)
        return false;
    best->last_attempt_frame = s.frame;
    const uint64_t current = stream_content(best->item.d, best->item.L, best->item.gpu);
    if (current != best->signature) {
        stream_signature_set(s, *best, current);
        return false;
    }
    // The actual VkImage requirement is checked again before allocation. Reserve up to two 16-MiB staging arenas.
    const uint64_t image_bound =
        std::min<uint64_t>(12ull << 20, (uint64_t(best->item.d.width) * best->item.d.height * 8) + (1ull << 20));
    stream_pressure::Request req{image_bound, (32ull << 20) + image_bound * 2,
                                 uint64_t(best->item.d.width) * best->item.d.height * 4};
    ticket = s.pressure.reserve(req);
    if (!ticket) {
        ++s.counts.denied;
        return false;
    }
    stream_memory_peaks_locked(s);
    if (!s.model.query(best->signature).learned)
        ++s.counts.legacy;
    ++s.counts.selected;
    if (s.gate_hints.count(best->signature) && now < s.gate_until)
        ++s.gate_selected;
    out = best->item;
    return true;
}
static bool stream_complete_job_locked(Streaming &s, const nvn_tex &item, stream_pressure::Ticket ticket, Texture *tex,
                                       bool entry, uint64_t cost, StreamLoadingQuota *quota = nullptr) {
    Texture *allocated = stream_created_image;
    stream_created_image = nullptr;
    const uint64_t bytes = allocated ? allocated->bytes + allocated->pad : 0;
    if (quota)
        stream_loading_refund_locked(s, *quota, bytes);
    const bool already_demanded = allocated && !allocated->stream.charge();
    const bool performed = tex && stream_prepared_locked(s, *tex, entry, item.serial);
    // Debt belongs to the allocated image, even if resolution selected an alias.
    // A demand before publication consumes its late ticket without a later hit.
    const uint64_t id = allocated ? allocated->id : performed ? tex->id : 0;
    const bool consumed = allocated ? already_demanded : performed && tex->stream.demanded;
    const bool bounded = s.pressure.check_resident_bound(ticket, bytes);
    if (!bounded) {
        ++s.counts.bad_bounds;
        s.next_work_frame = s.frame + 300;
    }
    s.flights.push_back({ticket, id, bytes, rec_value, cost, consumed, !bounded});
    stream_memory_peaks_locked(s);
    return performed;
}
static void stream_run() {
    auto &s = streaming();
    if (!s.work_available.load(std::memory_order_relaxed))
        return;
    nvn_tex item{};
    stream_pressure::Ticket ticket;
    {
        std::lock_guard lk(ahead_mu);
        ahead_load();
        if (!stream_pick_locked(s, stream_clock(), item, ticket)) {
            if (s.urgent.empty() || s.inspected >= 16 || s.pressure.stop_reason() != stream_pressure::Stop::none)
                s.work_available.store(false, std::memory_order_relaxed);
            return;
        }
    }
    const auto start = stream_clock();
    stream_created_image = nullptr;
    stream_confirmed_texture = nullptr;
    stream_confirmed_serial = 0;
    ahead_running = true;
    stream_image_ceiling = ticket.resident_limit_bytes;
    stream_expected_gpu = item.gpu;
    stream_expected_registration = item.serial;
    Texture *tex = texture_get(&item, true);
    stream_expected_gpu = stream_expected_registration = 0;
    stream_image_ceiling = 0;
    ahead_running = false;
    const uint64_t cost = stream_clock() - start;
    std::lock_guard lk(ahead_mu);
    stream_complete_job_locked(s, item, ticket, tex, false, cost);
}
