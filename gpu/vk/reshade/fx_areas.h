#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace ls::reshade {

// One area's ReShade preset override in reshade/areas.ini.
// preset_id: 0 = explicitly Off for this area, >0 = built-in preset ID (or user_preset=3 with user_file).
struct AreaPreset {
    int preset_id = 0;
    std::string user_file;
    bool operator==(const AreaPreset&) const = default;
};

struct AreaPresetMap {
    std::map<std::string, AreaPreset, std::less<>> entries;

    // Exact raw_map key first (e.g. separate age/state override), then game-supplied canonical default_key.
    std::optional<AreaPreset> resolve(std::string_view raw_map, std::string_view default_key = {}) const;
    std::optional<AreaPreset> exact(std::string_view key) const;
    void set(std::string_view key, AreaPreset binding);
    bool erase(std::string_view key);
    void clear() { entries.clear(); }
    size_t size() const { return entries.size(); }
};

AreaPresetMap parse_area_presets(std::string_view text);
std::string serialize_area_presets(const AreaPresetMap& map);
AreaPresetMap load_area_presets(const std::filesystem::path& reshade_root);
bool save_area_presets(const std::filesystem::path& reshade_root, const AreaPresetMap& map);

}  // namespace ls::reshade
