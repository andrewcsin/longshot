#pragma once

// The simulated-turf page's state and guest resource edits. Included once by
// menu/sim_turf.cpp; the game-free fixture includes the same implementation
// over a small host stand-in.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <map>
#include <string>
#include <unordered_map>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace mkwvk::sim_turf_settings {

struct Field {
    uint64_t offset, flag;
    int scale, minimum, maximum;
    bool integer;
};
constexpr Field fields[] = {
    {0x7c, 0xb0, 10, 0, 2000, false},
    {0x68, 0x9c, 1, 1, 5000, false},
    {0x70, 0x9d, 1, 0, 128, true},
    {0x6c, 0xb1, 100, 0, 2000, false},
};
constexpr size_t count = std::size(fields);
constexpr uint64_t vtable = 0x84b43228;
constexpr int one = 10, max_factor = 100;
constexpr int custom_preset = 0, off_preset = 1, low_preset = 2, game_preset = 3, high_preset = 4, highest_preset = 5, extreme_preset = 6;
constexpr int stock_endpoint = 650, max_distance = 2000;
constexpr unsigned all_custom = (1u << (count + 1)) - 1;
constexpr char area_note[] = "Named presets apply globally from each area's "
                             "installed values. Custom changes save per area.";

int global = 0;
std::array<int, count> multipliers{one, one, one, one};
std::array<int, count> values{};
int endpoint = stock_endpoint;
int selected_preset = game_preset;

struct Preset {
    unsigned changed = 0;
    std::array<int, count> values{};
    int endpoint = stock_endpoint;
};
std::map<std::string, Preset> presets;
std::map<std::string, Preset> legacy_presets;
bool legacy_global = false;
bool ready = false;
bool config_dirty = false;
bool save_failed = false;
int64_t dirty_at = 0;

template<class T> bool read(uint64_t address, T& out) {
    if (!host || !host->guest_base || !host->guest_size) return false;
    const auto size = host->guest_size();
    if (size < sizeof(T) || address > size - sizeof(T)) return false;
#ifdef _WIN32
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), host->guest_base() + address, &out, sizeof(T), &got) && got == sizeof(T);
#else
    // On Linux the guest window is one readable mapping; returned pages read as
    // zero (vk_memory.cpp).
    std::memcpy(&out, host->guest_base() + address, sizeof(T));
    return true;
#endif
}

template<class T> bool write(uint64_t address, const T& value) {
    if (!host || !host->guest_base || !host->guest_size) return false;
    const auto size = host->guest_size();
    if (size < sizeof(T) || address > size - sizeof(T)) return false;
    auto* target = host->guest_base() + address;
#ifdef _WIN32
    SIZE_T wrote = 0;
    if (!WriteProcessMemory(GetCurrentProcess(), target, &value, sizeof(T), &wrote) || wrote != sizeof(T)) return false;
#else
    std::memcpy(target, &value, sizeof(T));
#endif
    if (host->mark_written) host->mark_written(target, sizeof(T));
    return true;
}

struct Scene {
    uint64_t address = 0, identity = 0, manager = 0;
    bool operator==(const Scene&) const = default;
};

Scene scene() {
    uint64_t manager = 0, native = 0, holder = 0, resource = 0, type = 0, identity = 0;
    if (!read(0x84e42540, manager) || !manager || !read(manager + 0xf0, native) || !native || !read(native + 0x2a90, holder) || !holder ||
        !read(holder + 0x150, resource) || !resource || !read(resource, type) || type != vtable || !read(resource + 8, identity))
        return {};
    return {resource, identity, manager};
}

struct Location {
    Scene scene;
    std::string area;
    bool operator==(const Location&) const = default;
};
Location location;

Location observe() {
    const auto current = scene();
    if (!current.address || !host || !host->perf_info) return {};
    char area[100]{};
    int64_t movies[5]{};
    float pose[5]{};
    int has_pose = 0;
    host->perf_info(area, sizeof area, movies, pose, &has_pose);
    return area[0] ? Location{current, area} : Location{};
}

struct Word {
    uint32_t value = 0;
    uint8_t flag = 0;
    bool operator==(const Word&) const = default;
};
struct Resource {
    Scene scene;
    std::array<Word, count> original{}, applied{};
    std::array<double, count> baseline{};
};
std::unordered_map<uint64_t, Resource> resources;

bool read_word(uint64_t address, const Field& field, Word& word) {
    return read(address + field.offset, word.value) && read(address + field.flag, word.flag);
}

uint64_t parent(uint64_t address) {
    // The resource getters resolve the parent through its handle and generation.
    uint64_t handle = 0, link = 0, found = 0, type = 0;
    uint32_t generation = 0, linked_generation = 0;
    if (!read(address + 0x10, handle) || !handle || !read(address + 0x18, link) || !link || !read(address + 0x20, generation) ||
        !read(link + 0xc, linked_generation) || generation != linked_generation || !read(link, found) || !found || !read(found, type) ||
        type != vtable)
        return 0;
    return found;
}

double original_value(uint64_t address, const Field& field, Word word) {
    for (int depth = 0; depth < 8 && !(word.flag & 1); ++depth) {
        const auto inherited_from = parent(address);
        Word inherited;
        if (!inherited_from || inherited_from == address || !read_word(inherited_from, field, inherited)) break;
        address = inherited_from;
        word = inherited;
    }
    if (field.integer) return static_cast<int32_t>(word.value);
    float value = 0;
    std::memcpy(&value, &word.value, sizeof value);
    return value;
}

bool capture(const Scene& current) {
    std::array<Word, count> observed;
    for (size_t i = 0; i < count; ++i)
        if (!read_word(current.address, fields[i], observed[i])) return false;
    if (!(scene() == current)) return false;

    // A map can reuse a cached resource. Keep the baseline for fields that still
    // contain our writes.
    auto& resource = resources[current.address];
    for (size_t i = 0; i < count; ++i) {
        if (!(resource.scene == current) || !(observed[i] == resource.applied[i])) {
            resource.original[i] = observed[i];
            resource.baseline[i] = original_value(current.address, fields[i], observed[i]);
        }
    }
    resource.scene = current;
    resource.applied = observed;
    return true;
}

std::filesystem::path config_path() {
    const std::string options = options_path();
    if (options.empty()) return {};
    const std::u8string utf8(reinterpret_cast<const char8_t*>(options.data()), options.size());
    return std::filesystem::path(utf8).parent_path() / "sim_turf_settings.ini";
}

void load_config() {
    const auto path = config_path();
    if (path.empty()) return;
    std::ifstream in(path);
    std::string key;
    int version = 0;
    if (!(in >> key >> version) || key != "version" || (version != 1 && version != 2)) return;
    while (in >> key) {
        if (key == "preset" && version == 2) {
            int preset = game_preset;
            if (!(in >> preset)) break;
            selected_preset = std::clamp(preset, custom_preset, extreme_preset);
        } else if ((key == "global" && version == 1) || (key == "legacy_global" && version == 2)) {
            int enabled = 0;
            auto factors = multipliers;
            if (!(in >> enabled >> factors[0] >> factors[1] >> factors[2] >> factors[3])) break;
            global = enabled == 1;
            legacy_global = global;
            if (version == 1) selected_preset = custom_preset;
            for (size_t i = 0; i < count; ++i) multipliers[i] = std::clamp(factors[i], 0, max_factor);
        } else if (key == "area" || (key == "legacy_area" && version == 2)) {
            std::string area;
            Preset preset;
            auto& v = preset.values;
            if (!(in >> std::quoted(area) >> preset.changed >> v[0] >> v[1] >> v[2] >> v[3])) break;
            if (version == 2 && !(in >> preset.endpoint)) break;
            if (area.empty() || area.size() >= 100 || preset.changed > all_custom) continue;
            v[0] = std::clamp(v[0], 0, version == 1 || key == "legacy_area" ? fields[0].maximum : max_distance - one);
            v[1] = std::clamp(v[1], 1, version == 1 || key == "legacy_area" ? fields[1].maximum : 200);
            v[2] = std::clamp(v[2], 0, 128);
            v[3] = std::clamp(v[3], fields[3].minimum, fields[3].maximum);
            preset.endpoint = std::clamp(preset.endpoint, one, max_distance);
            if (version == 1 || key == "legacy_area") legacy_presets[std::move(area)] = preset;
            else presets[std::move(area)] = preset;
        } else {
            std::getline(in, key);
        }
    }
}

void mark_dirty() {
    config_dirty = true;
    dirty_at = host && host->now_ns ? host->now_ns() : 0;
}

void flush_config() {
    if (!config_dirty) return;
    const auto path = config_path();
    if (path.empty()) {
        save_failed = true;
        return;
    }
    auto temp = path;
#ifdef _WIN32
    temp += L".tmp." + std::to_wstring(GetCurrentProcessId());
#else
    temp += ".tmp." + std::to_string((long long)getpid());
#endif
    std::ofstream out(temp, std::ios::trunc);
    out << "version 2\npreset " << selected_preset << "\nlegacy_global " << legacy_global;
    for (const int factor : multipliers) out << ' ' << factor;
    out << '\n';
    for (const auto& [area, preset] : presets) {
        out << "area " << std::quoted(area) << ' ' << preset.changed;
        for (const int value : preset.values) out << ' ' << value;
        out << ' ' << preset.endpoint << '\n';
    }
    // Version-one area records retain their raw values until each corresponding
    // row is explicitly edited through the new controls.
    for (const auto& [area, preset] : legacy_presets) {
        out << "legacy_area " << std::quoted(area) << ' ' << preset.changed;
        for (const int value : preset.values) out << ' ' << value;
        out << ' ' << preset.endpoint << '\n';
    }
    out.close();
    bool moved = !!out;
#ifdef _WIN32
    if (moved) moved = MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    const unsigned error = moved ? 0 : (unsigned)GetLastError();
    if (!moved) DeleteFileW(temp.c_str());
#else
    std::error_code error;
    if (moved) std::filesystem::rename(temp, path, error), moved = !error;
    if (!moved) std::filesystem::remove(temp, error);
#endif
    save_failed = !moved;
    if (moved) {
        config_dirty = false;
        return;
    }
#ifdef _WIN32
    logf("simulated turf: could not save settings (Windows error %u)", error);
#else
    logf("simulated turf: could not save settings");
#endif
}

bool matches() { return ready && observe() == location; }

std::array<double, count> legacy_scaled(const std::array<double, count>& base) {
    const auto factor = [](size_t i) { return double(multipliers[i]) / one; };
    // TurfDensity divides the shader's density terms. A large finite divisor is
    // the zero-density approximation.
    const double density = multipliers[1] == 0 ? std::max(base[1], 1'000'000.0) : std::max(1.0, base[1] / factor(1));
    return {std::clamp(base[0] * factor(0), 0.0, 200.0), density, std::clamp(std::round(base[2] * factor(2)), 0.0, 128.0),
            std::clamp(base[3] * factor(3), 0.0, 20.0)};
}

int blade_choice(double value) { return value < 18.0 ? 12 : value < 30.0 ? 24 : 36; }

void normalize_range(int& start, int& end) {
    end = std::clamp(end, one, max_distance);
    start = std::clamp(start, 0, max_distance - one);
    if (start >= end) start = end - one;
}

const Preset& area_preset() {
    static constexpr Preset defaults;
    const auto saved = presets.find(location.area);
    return saved == presets.end() ? defaults : saved->second;
}

struct Desired {
    std::array<double, count> fields{};
    std::array<bool, count> edit{};
    std::array<int, count> display{};
    int endpoint = stock_endpoint;
    bool edit_endpoint = false;
};

Desired desired() {
    Desired out;
    if (!ready) return out;
    const auto& base = resources.at(location.scene.address).baseline;
    out.fields = base;
    out.display[0] = std::isfinite(base[0]) ? std::clamp(int(std::lround(base[0] * 10)), 0, max_distance - one) : 0;
    out.display[1] = 100;
    out.display[2] = std::isfinite(base[2]) ? blade_choice(base[2]) : 12;
    out.display[3] = std::isfinite(base[3]) ? std::clamp(int(std::lround(base[3] * 100)), 0, 2000) : 100;

    if (selected_preset == custom_preset) {
        if (legacy_global) {
            out.fields = legacy_scaled(base);
            for (size_t i = 0; i < count; ++i) out.edit[i] = multipliers[i] != one;
            out.display[0] = std::clamp(int(std::lround(out.fields[0] * 10)), 0, max_distance - one);
            // The old raw density factor divided the installed field, whereas
            // the new percentage multiplies it. Zero has no exact percentage;
            // show the closest available value while retaining the legacy base
            // until this area's density row is explicitly changed.
            out.display[1] = multipliers[1] == 0 ? 200 : std::clamp(int(std::lround(1000.0 / multipliers[1])), 1, 200);
            out.display[2] = blade_choice(out.fields[2]);
            out.display[3] = std::clamp(int(std::lround(out.fields[3] * 100)), 0, 2000);
        } else {
            const auto old = legacy_presets.find(location.area);
            if (old != legacy_presets.end()) {
                const auto& preset = old->second;
                for (size_t i = 0; i < count; ++i) {
                    if (!(preset.changed & (1u << i))) continue;
                    out.edit[i] = true;
                    out.fields[i] = double(preset.values[i]) / fields[i].scale;
                    if (i == 0) out.display[i] = std::clamp(preset.values[i], 0, max_distance - one);
                    if (i == 1) {
                        const double percent = std::isfinite(base[i]) && base[i] > 0 ? preset.values[i] * 100.0 / base[i] : 100.0;
                        out.display[i] = std::clamp(int(std::lround(percent)), 1, 200);
                    }
                    if (i == 2) out.display[i] = blade_choice(preset.values[i]);
                    if (i == 3) out.display[i] = std::clamp(preset.values[i], fields[i].minimum, fields[i].maximum);
                }
            }
        }
        const auto& preset = area_preset();
        for (size_t i = 0; i < count; ++i) {
            if (!(preset.changed & (1u << i))) continue;
            out.edit[i] = true;
            out.display[i] = preset.values[i];
            out.fields[i] = double(preset.values[i]) / fields[i].scale;
        }
        if (preset.changed & (1u << 1)) {
            const double factor = double(preset.values[1]) / 100.0;
            out.fields[1] = std::isfinite(base[1]) && base[1] > 0 ? std::max(1.0, base[1] * factor) : base[1];
        }
        if (preset.changed & (1u << count)) {
            out.endpoint = preset.endpoint;
            out.edit_endpoint = true;
        }
    } else if (selected_preset != game_preset) {
        double start_factor = 1.0, endpoint_factor = 1.0;
        int density = 100, blades = out.display[2], far_power = out.display[3];
        if (selected_preset == off_preset) {
            out.display[0] = 0;
            out.fields[0] = 0;
            out.edit[0] = true;
        } else if (selected_preset == low_preset) {
            density = 25;
            far_power = 100;
            out.edit[1] = out.edit[3] = true;
        } else if (selected_preset == high_preset) {
            start_factor = 4.0;
            endpoint_factor = 1.5;
            density = 200;
            blades = 24;
            far_power = 100;
            out.edit.fill(true);
            out.edit_endpoint = true;
        } else if (selected_preset == highest_preset) {
            start_factor = 10.0;
            endpoint_factor = 2.0;
            density = 100;
            blades = 36;
            far_power = 100;
            out.edit.fill(true);
            out.edit_endpoint = true;
        } else if (selected_preset == extreme_preset) {
            start_factor = 12.5;
            endpoint_factor = 1.7;
            density = 50;
            blades = 24;
            far_power = 50;
            out.edit.fill(true);
            out.edit_endpoint = true;
        }
        if (selected_preset == low_preset || selected_preset >= high_preset) {
            out.display[1] = density;
            out.display[2] = blades;
            out.display[3] = far_power;
            if (std::isfinite(base[1]) && base[1] > 0) out.fields[1] = std::max(1.0, base[1] * density / 100.0);
            out.fields[2] = blades;
            out.fields[3] = double(far_power) / 100.0;
        }
        if (selected_preset >= high_preset) {
            out.display[0] = std::clamp(int(std::lround(base[0] * start_factor * 10)), 0, max_distance - one);
            out.endpoint = std::clamp(int(std::lround(stock_endpoint * endpoint_factor)), one, max_distance);
            normalize_range(out.display[0], out.endpoint);
            out.fields[0] = double(out.display[0]) / 10.0;
        }
    }
    // The controls need an ordered range, but a legacy or installed start can
    // lie beyond the displayed endpoint. Do not change the live field until its
    // own row is edited.
    normalize_range(out.display[0], out.endpoint);
    return out;
}

struct EndpointState {
    uint64_t manager = 0;
    uint32_t original_start = 0, original_end = 0;
    uint32_t applied_start = 0, applied_end = 0;
    bool edited = false;
} endpoint_state;

uint32_t float_word(float value) {
    uint32_t word = 0;
    std::memcpy(&word, &value, sizeof word);
    return word;
}

void apply_endpoint(bool edit, int start, int end) {
    const auto manager = location.scene.manager;
    uint32_t observed_start = 0, observed_end = 0;
    if (!manager || !read(manager + 0x14c, observed_start) || !read(manager + 0x150, observed_end)) return;
    if (endpoint_state.manager != manager) {
        endpoint_state = {manager, observed_start, observed_end, 0, 0, false};
    } else if (endpoint_state.edited) {
        // Timeline and flowchart nodes set and clear the pair together. Preserve
        // either newly observed game value before restoring our selected pair.
        if (observed_start != endpoint_state.applied_start) endpoint_state.original_start = observed_start;
        if (observed_end != endpoint_state.applied_end) endpoint_state.original_end = observed_end;
    }

    if (!edit) {
        if (endpoint_state.edited) {
            if (observed_start == endpoint_state.applied_start) write(manager + 0x14c, endpoint_state.original_start);
            if (observed_end == endpoint_state.applied_end) write(manager + 0x150, endpoint_state.original_end);
        }
        endpoint_state.edited = false;
        return;
    }
    // The foliage renderer uses its runtime override only when both members are
    // set. Writing the endpoint alone leaves the pair disabled (the game's unset
    // value is a NaN), even though the menu and persistence have changed.
    const auto wanted_start = float_word(float(start) / 10.0f);
    const auto wanted_end = float_word(float(end) / 10.0f);
    const bool changed_start = observed_start != wanted_start;
    if (changed_start && !write(manager + 0x14c, wanted_start)) return;
    if (observed_end != wanted_end && !write(manager + 0x150, wanted_end)) {
        if (changed_start && scene() == location.scene) write(manager + 0x14c, observed_start);
        return;
    }
    endpoint_state.applied_start = wanted_start;
    endpoint_state.applied_end = wanted_end;
    endpoint_state.edited = true;
}

bool can_reset_area() {
    return ready && selected_preset == custom_preset && (area_preset().changed != 0 || legacy_presets.contains(location.area));
}

bool endpoint_override_selected() {
    if (selected_preset == custom_preset) return (area_preset().changed & (1u << count)) != 0;
    return selected_preset >= high_preset;
}

void apply() {
    if (!matches()) return;
    auto& resource = resources.at(location.scene.address);
    const auto target_values = desired();
    for (size_t i = 0; i < count; ++i) {
        const auto& field = fields[i];
        auto target = resource.original[i];
        const double value = target_values.fields[i];
        if (target_values.edit[i] && std::isfinite(value) && std::isfinite(resource.baseline[i]) && (i != 1 || resource.baseline[i] > 0)) {
            if (field.integer) target.value = static_cast<uint32_t>(value);
            else {
                const float real = static_cast<float>(value);
                std::memcpy(&target.value, &real, sizeof real);
            }
            target.flag |= 1;
        }
        if (target == resource.applied[i] || !(scene() == location.scene)) continue;
        const uint64_t address = resource.scene.address;
        if (!write(address + field.offset, target.value)) continue;
        if (write(address + field.flag, target.flag)) resource.applied[i] = target;
        else if (scene() == location.scene) write(address + field.offset, resource.applied[i].value);
    }
    if (scene() == location.scene) apply_endpoint(target_values.edit_endpoint, target_values.display[0], target_values.endpoint);
}

void display_values() {
    if (!ready) return;
    const auto shown = desired();
    values = shown.display;
    endpoint = shown.endpoint;
}

void reset_area() {
    if (!can_reset_area() || !matches()) return;
    const auto saved = presets.find(location.area);
    const bool had_saved = saved != presets.end();
    const Preset previous = had_saved ? saved->second : Preset{};
    const auto old = legacy_presets.find(location.area);
    const bool had_old = old != legacy_presets.end();
    const Preset previous_old = had_old ? old->second : Preset{};
    presets.erase(location.area);
    legacy_presets.erase(location.area);
    mark_dirty();
    flush_config();
    if (save_failed) {
        if (had_saved) presets[location.area] = previous;
        if (had_old) legacy_presets[location.area] = previous_old;
        return;
    }
    display_values();
    apply();
    menu_redraw();
}

bool tick(int64_t now) {
    if (config_dirty && (!dirty_at || now - dirty_at >= 250'000'000)) flush_config();
    static int64_t next_sample = 0, stable_since = 0;
    static Location candidate;
    if (now < next_sample) return false;
    next_sample = now + 250'000'000;
    const auto observed = observe();
    if (!(observed == candidate)) {
        candidate = observed;
        stable_since = now;
        const bool was_ready = ready;
        ready = false;
        if (!observed.scene.address) location = {};
        return was_ready;
    }
    if (!observed.scene.address || now - stable_since < 750'000'000) return false;
    if (ready) {
        // The game can clear the manager's endpoint override during events without
        // replacing the area's resource. Watch only an active endpoint override;
        // ordinary fields apply when their rows or the scene change.
        if (observed == location && endpoint_override_selected()) {
            const auto target = desired();
            apply_endpoint(true, target.display[0], target.endpoint);
        }
        return false;
    }
    if (!capture(candidate.scene)) return false;
    if (!(location == candidate)) {
        location = candidate;
        logf("simulated turf: %s (preset %d)", location.area.c_str(), selected_preset);
    }
    ready = true;
    display_values();
    apply();
    return true;
}

void mode_changed() {
    selected_preset = custom_preset;
    legacy_global = global != 0;
    if (ready) {
        display_values();
    }
    mark_dirty();
    apply();
    menu_redraw();
}

void multiplier_changed() {
    selected_preset = custom_preset;
    legacy_global = global != 0;
    mark_dirty();
    if (ready) display_values();
    apply();
}

void save_custom_values(unsigned changed) {
    Preset preset;
    if (selected_preset == custom_preset) {
        preset = area_preset();
    } else {
        const auto active = desired();
        for (size_t i = 0; i < count; ++i) {
            if (!active.edit[i]) continue;
            preset.changed |= 1u << i;
            preset.values[i] = active.display[i];
        }
        if (active.edit_endpoint) {
            preset.changed |= 1u << count;
            preset.endpoint = active.endpoint;
        }
    }
    for (size_t i = 0; i < count; ++i) {
        if (changed & (1u << i)) preset.values[i] = values[i];
    }
    if (changed & (1u << count)) preset.endpoint = endpoint;
    preset.changed |= changed;
    presets[location.area] = preset;
    auto old = legacy_presets.find(location.area);
    if (old != legacy_presets.end()) {
        old->second.changed &= ~preset.changed;
        if (!old->second.changed) legacy_presets.erase(old);
    }
    selected_preset = custom_preset;
    global = 0;
    mark_dirty();
    apply();
}

void area_changed(size_t index) {
    if (!matches() || index >= count) return;
    unsigned changed = 1u << index;
    if (index == 0) values[0] = std::clamp(values[0], 0, max_distance);
    if (index == 1) values[1] = std::clamp(values[1], 1, 200);
    if (index == 2) values[2] = blade_choice(values[2]);
    if (index == 3) values[3] = std::clamp(values[3], fields[3].minimum, fields[3].maximum);
    if (index == 0 && values[0] >= endpoint) {
        if (values[0] < max_distance) endpoint = values[0] + one;
        else values[0] = max_distance - one, endpoint = max_distance;
        changed |= 1u << count;
    }
    save_custom_values(changed);
    menu_redraw();
}

void endpoint_changed() {
    if (!matches()) return;
    unsigned changed = 1u << count;
    endpoint = std::clamp(endpoint, one, max_distance);
    if (values[0] >= endpoint) {
        values[0] = endpoint - one;
        changed |= 1u;
    }
    save_custom_values(changed);
    menu_redraw();
}

void preset_changed() {
    selected_preset = std::clamp(selected_preset, custom_preset, extreme_preset);
    global = 0;
    legacy_global = false;
    mark_dirty();
    if (ready) {
        display_values();
    }
    apply();
    menu_redraw();
}

std::string decimal(int value, int scale, int decimals, bool multiplier = false) {
    if (!multiplier && !ready) return "Load an area";
    char text[24];
    snprintf(text, sizeof text, "%.*f%s", decimals, double(value) / scale, multiplier ? "x" : "");
    return text;
}

} // namespace mkwvk::sim_turf_settings
