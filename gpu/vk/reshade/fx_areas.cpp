#include "fx_areas.h"
#include "fx_files.h"

#include <charconv>
#include <ranges>

namespace ls::reshade {
namespace {

std::string_view trim(std::string_view text) {
    constexpr std::string_view ws = " \r\t";
    const auto first = text.find_first_not_of(ws);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(ws) - first + 1);
}

bool valid_key(std::string_view key) {
    if (key.empty() || key.size() > 95) return false;
    return key.find_first_of("=[]\r\n/\\:") == key.npos;
}

bool valid_user_file(std::string_view name) {
    if (name.empty() || name.size() > 255) return false;
    return name.find_first_of("/\\\r\n:") == name.npos && name.ends_with(".ini");
}

}  // namespace

std::optional<AreaPreset> AreaPresetMap::exact(std::string_view key) const {
    if (key.empty()) return std::nullopt;
    if (auto it = entries.find(key); it != entries.end()) return it->second;
    return std::nullopt;
}

std::optional<AreaPreset> AreaPresetMap::resolve(std::string_view raw_map, std::string_view default_key) const {
    if (auto hit = exact(raw_map)) return hit;
    if (!default_key.empty() && default_key != raw_map) {
        if (auto hit = exact(default_key)) return hit;
    }
    return std::nullopt;
}

void AreaPresetMap::set(std::string_view key, AreaPreset binding) {
    const auto k = trim(key);
    if (!valid_key(k)) return;
    entries[std::string(k)] = std::move(binding);
}

bool AreaPresetMap::erase(std::string_view key) {
    auto it = entries.find(key);
    if (it == entries.end()) return false;
    entries.erase(it);
    return true;
}

AreaPresetMap parse_area_presets(std::string_view text) {
    AreaPresetMap result;
    if (text.starts_with("\xef\xbb\xbf")) text.remove_prefix(3);
    std::string section;
    for (const auto line_chars : std::views::split(text, '\n')) {
        const auto line = trim(std::string_view(line_chars.begin(), line_chars.end()));
        if (line.empty() || line[0] == ';' || line[0] == '#') continue;
        if (line.starts_with('[') && line.ends_with(']')) {
            section = trim(line.substr(1, line.size() - 2));
            continue;
        }
        if (!section.empty() && section != "Areas") continue;
        const auto eq = line.find('=');
        if (eq == line.npos) continue;
        const auto key = trim(line.substr(0, eq));
        const auto val = trim(line.substr(eq + 1));
        if (!valid_key(key) || val.empty()) continue;
        if (val == "off") {
            result.entries[std::string(key)] = AreaPreset{0, {}};
        } else if (val.starts_with("builtin:")) {
            int id = 0;
            const auto num = val.substr(8);
            const auto [end, ec] = std::from_chars(num.data(), num.data() + num.size(), id);
            if (ec == std::errc{} && end == num.data() + num.size() && id > 0)
                result.entries[std::string(key)] = AreaPreset{id, {}};
        } else if (val.starts_with("user:")) {
            const auto file = trim(val.substr(5));
            if (valid_user_file(file)) result.entries[std::string(key)] = AreaPreset{3, std::string(file)};
        }
    }
    return result;
}

std::string serialize_area_presets(const AreaPresetMap& map) {
    std::string out = "[Areas]\n";
    for (const auto& [key, binding] : map.entries) {
        if (!valid_key(key)) continue;
        if (binding.preset_id == 0) {
            out += key + "=off\n";
        } else if (binding.preset_id == 3 && valid_user_file(binding.user_file)) {
            out += key + "=user:" + binding.user_file + "\n";
        } else if (binding.preset_id > 0 && binding.preset_id != 3) {
            out += key + "=builtin:" + std::to_string(binding.preset_id) + "\n";
        }
    }
    return out;
}

AreaPresetMap load_area_presets(const std::filesystem::path& reshade_root) {
    const auto path = fx_asset(reshade_root, "areas.ini");
    if (path.empty()) return {};
    const FxFileScope scope(std::span(&reshade_root, 1));
    std::string text;
    if (!read_fx_file(path, text)) return {};
    return parse_area_presets(text);
}

bool save_area_presets(const std::filesystem::path& reshade_root, const AreaPresetMap& map) {
    return write_fx_file_atomic(reshade_root, "areas.ini", serialize_area_presets(map));
}

}  // namespace ls::reshade
