// Bounded observations for texture prefetch priority. All coordinates are metres.
// Bearing is in degrees, zero toward +z and positive toward +x.
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace stream_prediction {
struct Config {
    std::size_t max_bins = 192;
    std::size_t max_entries_per_bin = 48;
    std::size_t max_recent = 512;
    float cell_metres = 8.0f;
    float vertical_cell_metres = 8.0f;
    float lookahead_seconds = 1.5f;
    float retain_seconds = 3.0f;
    float uturn_history_seconds = 6.0f;
    float max_sample_gap_seconds = 3.0f;
    float teleport_metres = 48.0f;
    float max_speed_metres_per_second = 25.0f;
};
struct View {
    std::uint64_t scene = 0;
    double seconds = 0;
    float x = 0, y = 0, z = 0, yaw_degrees = 0;
    bool valid = true;
};
struct Prediction {
    float probability = 0;
    float priority = 0;
    float eta_seconds = 0;
    bool learned = false;
    bool recent = false;
};
struct Motion {
    float x = 0, y = 0, z = 0, yaw_degrees_per_second = 0;
    bool valid = false;
};
namespace detail {
constexpr unsigned bearing_count = 16;
constexpr std::uint16_t max_visits = 4095;
constexpr std::size_t max_file_bytes = 256 * 1024;
constexpr std::size_t header_bytes = 48;
inline float wrap_degrees(float value) {
    float result = std::fmod(value + 180.0f, 360.0f);
    if (result < 0) result += 360.0f;
    return result - 180.0f;
}
inline std::uint64_t mix(std::uint64_t value) {
    value ^= value >> 30; value *= 0xbf58476d1ce4e5b9ULL;
    value ^= value >> 27; value *= 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}
struct Key {
    std::uint64_t scene;
    std::int32_t x, y, z;
    std::uint8_t bearing;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    std::size_t operator()(const Key& key) const {
        std::uint64_t hash = mix(key.scene);
        hash = mix(hash ^ std::uint32_t(key.x));
        hash = mix(hash ^ (std::uint64_t(std::uint32_t(key.y)) << 16));
        return std::size_t(mix(hash ^ (std::uint64_t(std::uint32_t(key.z)) << 8) ^ key.bearing));
    }
};
inline void append(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) out.push_back(std::uint8_t(value >> (8 * i)));
}
inline std::uint32_t crc32(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = ~0U;
    for (std::uint8_t byte : bytes) {
        crc ^= byte;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}
struct Reader {
    std::span<const std::uint8_t> bytes;
    std::size_t at = 0;
    bool ok = true;
    std::uint64_t take(unsigned count) {
        if (count > bytes.size() - std::min(at, bytes.size())) { ok = false; return 0; }
        std::uint64_t value = 0;
        for (unsigned i = 0; i < count; ++i) value |= std::uint64_t(bytes[at++]) << (8 * i);
        return value;
    }
};
} // namespace detail

class Model {
    struct Entry { std::uint16_t uses = 0; std::uint64_t sample = 0; };
    struct Bin {
        std::uint16_t visits = 0;
        std::uint64_t touched = 0;
        std::unordered_map<std::uint64_t, Entry> entries;
    };
    struct Recent { double seen = 0, until = 0; };
    struct WeightedBin { const Bin* bin; float weight, eta; };
    using Bins = std::unordered_map<detail::Key, Bin, detail::KeyHash>;
    Config config_;
    Bins bins_;
    std::unordered_map<std::uint64_t, Recent> recent_;
    std::vector<WeightedBin> queries_;
    View view_{};
    Motion motion_{};
    Bin* current_bin_ = nullptr;
    bool current_ = false, dirty_ = false;
    std::uint64_t sample_ = 0, touch_ = 0;

    static Config bounded(Config config) {
        config.max_bins = std::clamp<std::size_t>(config.max_bins, 1, 256);
        config.max_entries_per_bin = std::clamp<std::size_t>(config.max_entries_per_bin, 1, 64);
        config.max_recent = std::clamp<std::size_t>(config.max_recent, 1, 512);
        const auto finite = [](float value, float fallback, float low, float high) {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        };
        config.cell_metres = finite(config.cell_metres, 8, 1, 128);
        config.vertical_cell_metres = finite(config.vertical_cell_metres, 8, 1, 128);
        config.lookahead_seconds = finite(config.lookahead_seconds, 1.5f, 0, 3);
        config.retain_seconds = finite(config.retain_seconds, 3, 0, 10);
        config.uturn_history_seconds = finite(config.uturn_history_seconds, 6, config.retain_seconds, 15);
        config.max_sample_gap_seconds = finite(config.max_sample_gap_seconds, 3, 0.25f, 10);
        config.teleport_metres = finite(config.teleport_metres, 48, 8, 256);
        config.max_speed_metres_per_second = finite(config.max_speed_metres_per_second, 25, 1, 100);
        return config;
    }
    bool usable(const View& value) const {
        return value.valid && value.scene && std::isfinite(value.seconds) && value.seconds >= 0 &&
            value.seconds < 1e12 && std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z) &&
            std::isfinite(value.yaw_degrees) && std::abs(value.x) < 1e7f &&
            std::abs(value.y) < 1e7f && std::abs(value.z) < 1e7f;
    }
    detail::Key key_for(float x, float y, float z, float bearing) const {
        const float angle = detail::wrap_degrees(bearing);
        return {view_.scene, std::int32_t(std::floor(x / config_.cell_metres)),
            std::int32_t(std::floor(y / config_.vertical_cell_metres)),
            std::int32_t(std::floor(z / config_.cell_metres)),
            std::uint8_t(std::clamp(int((angle + 180) / (360.0f / detail::bearing_count)), 0, 15))};
    }
    void reset_runtime() {
        queries_.clear(); recent_.clear(); current_ = false; current_bin_ = nullptr; motion_ = {};
    }
    Bin& visit(const detail::Key& key) {
        auto found = bins_.find(key);
        if (found == bins_.end()) {
            Bin prepared;
            prepared.entries.reserve(config_.max_entries_per_bin);
            if (bins_.size() >= config_.max_bins) {
                const auto oldest = std::min_element(bins_.begin(), bins_.end(),
                    [](const auto& a, const auto& b) { return a.second.touched < b.second.touched; });
                bins_.erase(oldest);
            }
            found = bins_.emplace(key, std::move(prepared)).first;
        }
        Bin& bin = found->second;
        if (bin.visits == detail::max_visits) {
            bin.visits = (bin.visits + 1) / 2;
            for (auto& pair : bin.entries) pair.second.uses = (pair.second.uses + 1) / 2;
        }
        ++bin.visits;
        bin.touched = ++touch_;
        dirty_ = true;
        return bin;
    }
    void select_queries() {
        queries_.clear();
        for (unsigned step = 0; step < 3; ++step) {
            const float eta = config_.lookahead_seconds * (float(step) / 2);
            const float x = view_.x + motion_.x * eta, z = view_.z + motion_.z * eta;
            const float y = view_.y + motion_.y * eta;
            const float angle = detail::wrap_degrees(view_.yaw_degrees + motion_.yaw_degrees_per_second * eta);
            const auto center = key_for(x, y, z, angle);
            for (int dx = -1; dx <= 1; ++dx) for (int dz = -1; dz <= 1; ++dz) for (int da = -1; da <= 1; ++da) {
                detail::Key key = center;
                key.x += dx; key.z += dz;
                key.bearing = std::uint8_t((int(center.bearing) + da + 16) % 16);
                const auto found = bins_.find(key);
                if (found == bins_.end()) continue;
                const float wx = std::max(0.0f, 1 - std::abs(x / config_.cell_metres - (key.x + 0.5f)) / 1.5f);
                const float wz = std::max(0.0f, 1 - std::abs(z / config_.cell_metres - (key.z + 0.5f)) / 1.5f);
                const float center_angle = -180 + (float(key.bearing) + 0.5f) * (360.0f / 16);
                const float wa = std::max(0.0f, 1 - std::abs(detail::wrap_degrees(angle - center_angle)) / (360.0f / 16 * 1.5f));
                const float weight = wx * wz * wa * (1 - 0.125f * step);
                if (weight <= 0) continue;
                const Bin* bin = &found->second;
                const auto prior = std::find_if(queries_.begin(), queries_.end(),
                    [bin](const WeightedBin& old) { return old.bin == bin; });
                if (prior == queries_.end()) queries_.push_back({bin, weight, eta});
                else if (prior->weight < weight) *prior = {bin, weight, eta};
            }
        }
        std::sort(queries_.begin(), queries_.end(), [](const auto& a, const auto& b) { return a.weight > b.weight; });
        if (queries_.size() > 32) queries_.resize(32);
    }
public:
    Model(const Model&) = delete;
    Model& operator=(const Model&) = delete;
    Model(Model&&) = delete;
    Model& operator=(Model&&) = delete;
    explicit Model(Config config = {}) : config_(bounded(config)) {
        bins_.reserve(config_.max_bins); recent_.reserve(config_.max_recent); queries_.reserve(81);
    }
    const Config& config() const { return config_; }
    Motion motion() const { return motion_; }
    bool dirty() const { return dirty_; }
    void saved() { dirty_ = false; }
    std::size_t bin_count() const { return bins_.size(); }
    std::size_t recent_count() const { return recent_.size(); }
    std::size_t entry_count() const {
        std::size_t total = 0;
        for (const auto& pair : bins_) total += pair.second.entries.size();
        return total;
    }
    // True means this sample continued the same motion history. A reset still
    // starts a valid cold view, so actual texture observations can train it.
    bool update(View value) {
        if (!usable(value)) { reset_runtime(); return false; }
        value.yaw_degrees = detail::wrap_degrees(value.yaw_degrees);
        bool continuous = current_ && value.scene == view_.scene;
        const double dt = value.seconds - view_.seconds;
        if (continuous && dt == 0 && value.x == view_.x && value.y == view_.y &&
            value.z == view_.z && value.yaw_degrees == view_.yaw_degrees) return true;
        float dx = value.x - view_.x, dy = value.y - view_.y, dz = value.z - view_.z;
        const double distance = std::sqrt(double(dx) * dx + double(dy) * dy + double(dz) * dz);
        continuous = continuous && dt > 0 && dt <= config_.max_sample_gap_seconds &&
            distance <= config_.teleport_metres && distance / dt <= config_.max_speed_metres_per_second;
        if (continuous) {
            const float vx = float(double(dx) / dt), vy = float(double(dy) / dt), vz = float(double(dz) / dt);
            const float yaw = float(std::clamp(double(detail::wrap_degrees(value.yaw_degrees - view_.yaw_degrees)) / dt, -540.0, 540.0));
            const float old_speed = std::sqrt(motion_.x * motion_.x + motion_.z * motion_.z);
            const float speed = std::sqrt(vx * vx + vz * vz);
            const float dot = motion_.x * vx + motion_.z * vz;
            const bool uturn = (motion_.valid && old_speed > 1 && speed > 1 && dot < -0.25f * old_speed * speed) ||
                std::abs(detail::wrap_degrees(value.yaw_degrees - view_.yaw_degrees)) >= 120;
            if (uturn) for (auto& pair : recent_)
                if (value.seconds - pair.second.seen <= config_.uturn_history_seconds)
                    pair.second.until = std::max(pair.second.until, value.seconds + config_.retain_seconds);
            float blend = motion_.valid ? std::clamp(float(dt / (0.25 + dt)), 0.05f, 1.0f) : 1;
            if (uturn || distance < 0.025f) blend = 1;
            motion_.x += blend * (vx - motion_.x); motion_.y += blend * (vy - motion_.y);
            motion_.z += blend * (vz - motion_.z); motion_.yaw_degrees_per_second += blend * (yaw - motion_.yaw_degrees_per_second);
            motion_.valid = true;
        } else reset_runtime();
        view_ = value; current_ = false; current_bin_ = nullptr; ++sample_;
        queries_.clear();
        for (auto it = recent_.begin(); it != recent_.end();) {
            if (value.seconds - it->second.seen > config_.uturn_history_seconds && value.seconds > it->second.until)
                it = recent_.erase(it);
            else ++it;
        }
        current_bin_ = &visit(key_for(value.x, value.y, value.z, value.yaw_degrees));
        select_queries();
        current_ = true;
        return continuous;
    }
    // Call only for a real texture use. Repeated draws in one pose sample count once.
    void observe(std::uint64_t signature) {
        if (!current_ || !signature) return;
        auto old = recent_.find(signature);
        if (old != recent_.end() && old->second.seen == view_.seconds) return;
        if (old == recent_.end() && recent_.size() >= config_.max_recent) {
            const auto oldest = std::min_element(recent_.begin(), recent_.end(),
                [](const auto& a, const auto& b) { return a.second.seen < b.second.seen; });
            recent_.erase(oldest);
        }
        const Recent usage{view_.seconds, view_.seconds + config_.retain_seconds};
        if (old != recent_.end()) old->second = usage;
        else recent_.emplace(signature, usage);
        auto& bin = *current_bin_;
        auto found = bin.entries.find(signature);
        if (found == bin.entries.end()) {
            if (bin.entries.size() >= config_.max_entries_per_bin) {
                auto weakest = bin.entries.end();
                for (auto it = bin.entries.begin(); it != bin.entries.end(); ++it) {
                    if (it->second.sample == sample_) continue;
                    if (weakest == bin.entries.end() || it->second.uses < weakest->second.uses ||
                        (it->second.uses == weakest->second.uses && it->second.sample < weakest->second.sample)) weakest = it;
                }
                if (weakest == bin.entries.end()) return;
                bin.entries.erase(weakest);
                dirty_ = true;
            }
            found = bin.entries.try_emplace(signature).first;
        }
        if (found->second.sample != sample_) {
            found->second.uses = std::min<std::uint16_t>(bin.visits, std::uint16_t(found->second.uses + 1));
            found->second.sample = sample_; dirty_ = true;
        }
    }
    bool retain(std::uint64_t signature) const {
        if (!current_) return false;
        const auto found = recent_.find(signature);
        return found != recent_.end() && view_.seconds <= found->second.until;
    }
    Prediction query(std::uint64_t signature) const {
        Prediction result;
        if (!current_ || !signature) return result;
        result.recent = retain(signature);
        for (const auto& selection : queries_) {
            const auto found = selection.bin->entries.find(signature);
            if (found == selection.bin->entries.end()) continue;
            const float visits = selection.bin->visits;
            const float probability = float(found->second.uses) / visits;
            const float score = probability * (visits / (visits + 4)) * selection.weight;
            result.learned = true;
            if (score > result.probability) {
                result.probability = score; result.eta_seconds = selection.eta;
            }
        }
        result.priority = result.recent ? std::max(0.95f, result.probability) : result.probability;
        return result;
    }

    // Learned candidates ordered by query(signature).probability, then signature.
    // This enumeration is independent of live registrations and residency.
    static constexpr std::size_t max_suggestions = 128;
    void suggest(std::vector<std::uint64_t>& out, std::size_t limit) const {
        suggest(out, limit, [](std::uint64_t) { return true; });
    }
    template<class Accept>
    void suggest(std::vector<std::uint64_t>& out, std::size_t limit, Accept accept) const {
        out.clear();
        limit = std::min(limit, max_suggestions);
        if (!current_ || !limit) return;
        struct Candidate { std::uint64_t signature; float probability; };
        std::vector<Candidate> candidates;
        candidates.reserve(queries_.size() * config_.max_entries_per_bin);
        for (const auto& selection : queries_) {
            const float visits = selection.bin->visits;
            for (const auto& pair : selection.bin->entries) {
                const float probability = float(pair.second.uses) / visits;
                const float score = probability * (visits / (visits + 4)) * selection.weight;
                if (score > 0) candidates.push_back({pair.first, score});
            }
        }
        std::sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) { return a.signature < b.signature; });
        std::size_t count = 0;
        for (const auto& candidate : candidates) {
            if (count && candidates[count - 1].signature == candidate.signature)
                candidates[count - 1].probability = std::max(candidates[count - 1].probability, candidate.probability);
            else candidates[count++] = candidate;
        }
        candidates.resize(count);
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
            if (a.probability != b.probability) return a.probability > b.probability;
            return a.signature < b.signature;
        });
        out.reserve(std::min(limit, candidates.size()));
        for (const auto& candidate : candidates) {
            if (accept(candidate.signature)) out.push_back(candidate.signature);
            if (out.size() == limit) break;
        }
    }

    // A portable bounded codec. Runtime motion and recent texture protection are not persisted.
    std::vector<std::uint8_t> encode() const {
        using Pair = Bins::value_type;
        std::vector<const Pair*> ordered;
        ordered.reserve(bins_.size());
        for (const auto& pair : bins_) ordered.push_back(&pair);
        std::sort(ordered.begin(), ordered.end(), [](const Pair* a, const Pair* b) { return a->second.touched < b->second.touched; });
        std::vector<std::uint8_t> payload;
        for (std::size_t index = 0; index < ordered.size(); ++index) {
            const auto& key = ordered[index]->first; const auto& bin = ordered[index]->second;
            detail::append(payload, key.scene, 8);
            detail::append(payload, std::uint32_t(key.x), 4); detail::append(payload, std::uint32_t(key.y), 4);
            detail::append(payload, std::uint32_t(key.z), 4); detail::append(payload, key.bearing, 1); detail::append(payload, 0, 1);
            detail::append(payload, bin.visits, 2); detail::append(payload, bin.entries.size(), 2); detail::append(payload, 0, 2);
            detail::append(payload, index + 1, 4);
            std::vector<std::pair<std::uint64_t, std::uint16_t>> entries;
            for (const auto& pair : bin.entries) entries.emplace_back(pair.first, pair.second.uses);
            std::sort(entries.begin(), entries.end());
            for (const auto& pair : entries) {
                detail::append(payload, pair.first, 8); detail::append(payload, pair.second, 2); detail::append(payload, 0, 2);
            }
        }
        std::vector<std::uint8_t> out{'L','S','P','R','E','D','0','1'};
        detail::append(out, 1, 4);
        detail::append(out, std::bit_cast<std::uint32_t>(config_.cell_metres), 4);
        detail::append(out, std::bit_cast<std::uint32_t>(config_.vertical_cell_metres), 4);
        detail::append(out, detail::bearing_count, 2); detail::append(out, config_.max_bins, 2);
        detail::append(out, config_.max_entries_per_bin, 2); detail::append(out, 0, 2);
        detail::append(out, ordered.size(), 4); detail::append(out, payload.size(), 4);
        detail::append(out, detail::crc32(payload), 4); detail::append(out, 0, 4); detail::append(out, 0, 4);
        out.insert(out.end(), payload.begin(), payload.end());
        return out;
    }
    // Reject corruption without changing the model or its current runtime state.
    bool decode(std::span<const std::uint8_t> bytes) {
        if (bytes.size() < detail::header_bytes || bytes.size() > detail::max_file_bytes) return false;
        const std::array<std::uint8_t, 8> magic{'L','S','P','R','E','D','0','1'};
        if (!std::equal(magic.begin(), magic.end(), bytes.begin())) return false;
        detail::Reader reader{bytes, 8};
        if (reader.take(4) != 1 || reader.take(4) != std::bit_cast<std::uint32_t>(config_.cell_metres) ||
            reader.take(4) != std::bit_cast<std::uint32_t>(config_.vertical_cell_metres) ||
            reader.take(2) != detail::bearing_count || reader.take(2) != config_.max_bins ||
            reader.take(2) != config_.max_entries_per_bin || reader.take(2) != 0) return false;
        const auto count = reader.take(4), payload_bytes = reader.take(4), crc = reader.take(4);
        if (reader.take(4) != 0 || reader.take(4) != 0 || !reader.ok || count > config_.max_bins ||
            payload_bytes != bytes.size() - detail::header_bytes ||
            detail::crc32(bytes.subspan(detail::header_bytes)) != crc) return false;
        Bins loaded; loaded.reserve(config_.max_bins);
        std::uint64_t total_entries = 0;
        for (std::uint64_t index = 0; index < count; ++index) {
            detail::Key key{};
            key.scene = reader.take(8);
            key.x = std::bit_cast<std::int32_t>(std::uint32_t(reader.take(4)));
            key.y = std::bit_cast<std::int32_t>(std::uint32_t(reader.take(4)));
            key.z = std::bit_cast<std::int32_t>(std::uint32_t(reader.take(4)));
            key.bearing = std::uint8_t(reader.take(1));
            const auto reserved = reader.take(1), visits = reader.take(2), entries = reader.take(2), reserved2 = reader.take(2);
            const auto touched = reader.take(4);
            if (!reader.ok || !key.scene || key.bearing >= detail::bearing_count ||
                std::abs(std::int64_t(key.x)) > 10000000 || std::abs(std::int64_t(key.y)) > 10000000 ||
                std::abs(std::int64_t(key.z)) > 10000000 || reserved || reserved2 ||
                !visits || visits > detail::max_visits || entries > config_.max_entries_per_bin || touched != index + 1) return false;
            Bin bin; bin.visits = std::uint16_t(visits); bin.touched = touched; bin.entries.reserve(config_.max_entries_per_bin);
            std::uint64_t previous = 0;
            for (std::uint64_t entry = 0; entry < entries; ++entry) {
                const auto signature = reader.take(8), uses = reader.take(2), flags = reader.take(2);
                if (!reader.ok || !signature || signature <= previous || !uses || uses > visits || flags) return false;
                previous = signature;
                bin.entries.emplace(signature, Entry{std::uint16_t(uses), 0});
            }
            total_entries += entries;
            if (!loaded.emplace(key, std::move(bin)).second) return false;
        }
        if (!reader.ok || reader.at != bytes.size() ||
            total_entries > config_.max_bins * config_.max_entries_per_bin) return false;
        reset_runtime(); bins_ = std::move(loaded); touch_ = count; sample_ = 0; dirty_ = false;
        return true;
    }
};
} // namespace stream_prediction
