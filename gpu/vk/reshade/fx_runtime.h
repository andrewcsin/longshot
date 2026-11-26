#pragma once

#include "vk_internal.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace mkwvk {

struct Texture;

namespace reshade {

// Tested only at the gameplay scene boundary. No state is allocated with Off.
extern std::atomic<bool> enabled;
extern std::atomic<bool> needs_tick;
extern std::atomic<bool> depth_requested;

enum class ParamBaseType { Bool, Int, UInt, Float };
enum class ParamUiType { Slider, Drag, Combo, Color, Radio, Input };

struct LiveParam {
    size_t id = 0;
    std::string shader;
    std::string name;
    std::string label;
    std::string category;
    std::string tooltip;
    ParamBaseType base_type = ParamBaseType::Float;
    ParamUiType ui_type = ParamUiType::Slider;
    uint8_t rows = 1;
    bool hidden = false;
    float ui_min = 0.0f;
    float ui_max = 1.0f;
    float ui_step = 0.01f;
    std::vector<std::string> ui_items;
    std::array<uint32_t, 4> default_bits{};
    std::array<uint32_t, 4> preset_bits{};
    std::array<uint32_t, 4> current_bits{};
};

struct LiveTechnique {
    size_t id = 0;
    std::string name;
    std::string shader;
    bool enabled = true;
};

struct LiveSnapshot {
    bool active = false;
    bool is_builtin = false;
    bool dirty = false;
    int preset_id = 0;
    std::string preset_name;
    std::string status;
    std::vector<LiveTechnique> techniques;
    std::vector<LiveParam> params;
};

struct AreaInfo {
    bool in_map = false;
    int flags = 0;
    std::string raw_map;
    std::string default_key;
    std::string label;
    bool has_override = false;
    bool has_exact_override = false;
    int override_preset = -1;
    std::string override_file;
    size_t override_count = 0;
};

struct SaveResult {
    bool ok = false;
    std::string filename;
    std::string message;
};

void select(int preset);
void preview_bypass(bool bypass);
void preview_select(int preset, std::string user_file);
void preview_end(int saved_preset);
void select_user(std::string name);
std::vector<std::string> user_presets();
std::string user_selection();
std::string status();
void tick();
bool record(VkCommandBuffer cmd, Texture* picture, uint32_t level, bool native_hdr);

// Per-area preset routing
void set_per_area(bool on);
void set_area_exact(bool on);
AreaInfo current_area_info();
bool bind_current_area(int preset_id, std::string user_file);
bool clear_current_area();
bool clear_all_areas();
void reload_area_presets();

// Live in-game parameter & technique editing
void set_editor_active(bool on);
void editor_select_preset(int preset, std::string user_file);
uint64_t live_generation();
LiveSnapshot live_snapshot();
bool set_param_bits(size_t param_id, std::array<uint32_t, 4> bits);
bool revert_param(size_t param_id);
bool revert_all_params();
bool reset_param(size_t param_id);
bool reset_all_params();
bool set_technique_enabled(size_t technique_id, bool on);
bool move_technique(size_t technique_id, int delta);

// Save current live edits to a user .ini (always exports a new user .ini for built-in presets)
SaveResult save_current_preset(bool bind_to_area = false);
SaveResult save_preset_as(std::string filename, bool bind_to_area = false);

}  // namespace reshade
}  // namespace mkwvk
