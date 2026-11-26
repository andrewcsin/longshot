"""Game-free unit tests for per-area ReShade presets, OoT canonical area keys,
and the live in-game ReShade parameter editor (navigation, sliders, technique
toggling/reordering, Save As... text prompt, generation caching, and area-switch pause).

    python -I -B tests/test_reshade_editor.py [--cxx g++]
"""
import argparse
import os
import subprocess
import tempfile
from pathlib import Path

RUN_ALL_ARGS = ["--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"

STUB_VK_UI = r'''#pragma once
#include <cfloat>
#include <cstdint>
#include <cstring>
#include <string>

struct ImVec2 { float x = 0, y = 0; ImVec2() = default; ImVec2(float a, float b) : x(a), y(b) {} };
using ImU32 = uint32_t;
struct ImFont {
    ImVec2 CalcTextSizeA(float, float, float, const char* s) const { return {s ? float(std::strlen(s) * 8) : 0.0f, 14.0f}; }
};
struct ImDrawList {
    void AddRectFilled(ImVec2, ImVec2, ImU32, float = 0) {}
    void AddRect(ImVec2, ImVec2, ImU32, float = 0, int = 0, float = 1.0f) {}
    void AddLine(ImVec2, ImVec2, ImU32, float = 1.0f) {}
    void AddText(ImFont*, float, ImVec2, ImU32, const char*) {}
    void PushClipRect(ImVec2, ImVec2, bool = false) {}
    void PopClipRect() {}
};

namespace mkwvk::ui {
struct Fonts { ImFont body_f, strong_f, heading_f; ImFont* body = &body_f; ImFont* strong = &strong_f; ImFont* heading = &heading_f; };
struct Ctx { ImDrawList* d = nullptr; Fonts f{}; float s = 1, w = 1280, h = 720, safe = 16; bool pad = false; };
inline constexpr float kRound = 4.0f;
inline constexpr ImU32 kBox = 0, kBoxEdge = 0, kEdge = 0, kCellName = 0, kCellNameSel = 0, kCellDark = 0;
inline constexpr ImU32 kGold = 0, kGoldHi = 0, kGoldInk = 0, kInk = 0, kInkBright = 0, kSoft = 0, kAccent = 0;
inline ImU32 rgba(int r, int g, int b, int a = 255) { return (uint32_t(a) << 24) | (uint32_t(b) << 16) | (uint32_t(g) << 8) | uint32_t(r); }
inline void gold(Ctx&, ImVec2, ImVec2) {}
inline float mid_top(ImFont*, float, float y) { return y; }
inline float text(Ctx&, ImFont*, float, ImVec2, ImU32, const char*) { return 0; }
inline void text_mid_centre(Ctx&, ImFont*, float, float, float, ImU32, const char*) {}
enum Glyph { kUpDown, kLeftRight, kTabs, kConfirm, kBack, kKey, kCompact, kPaste, kAddChar, kRemoveChar, kClear };
struct Prompt { Glyph g; const char* what; const char* key = nullptr; };
inline float prompt_bar_top(const Ctx& c) { return c.h - 48.0f; }
inline float prompt_bar(Ctx&, const Prompt*, int) { return 0; }
}
'''

STUB_I18N = r'''#pragma once
namespace mkwvk::i18n {
inline const char* tr(const char* s) { return s ? s : ""; }
}
'''

STUB_INTERNAL = r'''#pragma once
#include <cstdint>
#define HOS_TEXT_KEY 0x80000000u
enum {
    VK_BACK = 0x08, VK_RETURN = 0x0d, VK_ESCAPE = 0x1b, VK_END = 0x23, VK_HOME = 0x24,
    VK_LEFT = 0x25, VK_UP = 0x26, VK_RIGHT = 0x27, VK_DOWN = 0x28, VK_INSERT = 0x2d, VK_DELETE = 0x2e
};
struct VkCommandBuffer_T;
using VkCommandBuffer = VkCommandBuffer_T*;
namespace mkwvk {
inline void logf(const char*, ...) {}
}
'''

STUB_MENU_MODULE = r'''#pragma once
#include <functional>
#include <string>
#include <vector>

namespace mkwvk {
struct Options {
    int reshade = 1;
    int reshade_per_area = 0;
    int reshade_area_exact = 0;
};
extern Options opts;
inline void menu_row_top(int*, int) {}
namespace menu {
enum class Kind { Choice, Toggle, Slider, Action, Page, Heading };
struct Place {};
inline Place before(const char*) { return {}; }
inline Place order(int) { return {}; }
struct RowSpec {
    const char* key = nullptr;
    const char* label = nullptr;
    const char* help = nullptr;
    Kind kind = Kind::Choice;
    int* value = nullptr;
    int lo = 0, hi = 0, step = 1;
    std::vector<const char*> choices;
    bool preset_exempt = false;
    bool restart = false;
    std::function<bool()> shown;
    std::function<const char*()> locked;
    std::function<std::string(int)> text;
    std::function<const char*(int, int)> hint;
    std::function<void(int)> on_change;
    std::function<void()> on_activate;
    const char* opens = nullptr;
    const char* verb = nullptr;
};
struct Builder {
    Builder& heading(const char*, const char*, Place = {}) { return *this; }
    Builder& row(const RowSpec&, Place = {}) { return *this; }
};
inline Builder tab(const char*) { return {}; }
inline Builder page(const char*) { return {}; }
}
#define MENU_HOOK(fn) fn
#define MENU_MODULE(name) [[maybe_unused]] static void menu_module_unused_##name()
}
'''

HARNESS = r'''#include "menu_module.h"
#include "menu/reshade.h"
#include "reshade/fx_areas.h"
#include "reshade/fx_builtin.h"
#include "reshade/fx_preset.h"
#include "reshade/fx_runtime.h"
#include "vk_menu_hit.h"
#include "vk_ui.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

extern "C" int game_area_info(const char* map, char* default_key, size_t key_cap, char* label, size_t label_cap);

#define CHECK(cond) do { \
    if (!(cond)) { std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); std::exit(1); } \
} while (0)

namespace mkwvk {
Options opts;

namespace reshade {
std::atomic<bool> enabled{true};
std::atomic<bool> needs_tick{false};
std::atomic<bool> depth_requested{false};

struct FakeRuntime {
    uint64_t gen = 1;
    int snapshot_calls = 0;
    bool editor_active = false;
    bool per_area = false;
    bool area_exact = false;
    bool bypassed = false;
    int selected_preset = 1;
    std::string selected_user = "Warm_Custom.ini";
    std::string last_saved_name;
    bool last_saved_bind_area = false;
    int reset_all_calls = 0;
    bool async_select = false;
    LiveSnapshot snap;
    AreaInfo area;
};
static FakeRuntime rt;

static void init_fake() {
    rt = {};
    rt.snap.active = true;
    rt.snap.is_builtin = true;
    rt.snap.preset_id = 1;
    rt.snap.preset_name = "Warm";
    rt.snap.techniques = {
        {0, "TechA", "Test.fx", true},
        {1, "TechB", "Test.fx", true},
    };
    LiveParam p;
    p.id = 0;
    p.shader = "Test.fx";
    p.name = "Strength";
    p.label = "Strength";
    p.base_type = ParamBaseType::Float;
    p.ui_type = ParamUiType::Slider;
    p.rows = 1;
    p.ui_min = 0.0f;
    p.ui_max = 1.0f;
    p.ui_step = 0.05f;
    float def = 0.25f;
    float preset_v = 0.50f;
    std::memcpy(&p.default_bits[0], &def, 4);
    std::memcpy(&p.preset_bits[0], &preset_v, 4);
    std::memcpy(&p.current_bits[0], &preset_v, 4);
    rt.snap.params.push_back(p);

    rt.area.in_map = true;
    rt.area.raw_map = "HyruleField_Child";
    rt.area.default_key = "HyruleField";
    rt.area.label = "Hyrule Field";
}

void select(int preset) { rt.selected_preset = preset; ++rt.gen; }
void preview_bypass(bool bypass) { rt.bypassed = bypass; }
void preview_select(int preset, std::string user_file) { rt.selected_preset = preset; rt.selected_user = std::move(user_file); }
void preview_end(int) {}
void select_user(std::string name) { rt.selected_user = std::move(name); ++rt.gen; }
std::vector<std::string> user_presets() { return {"AreaA.ini", "Warm_Custom.ini"}; }
std::string user_selection() { return rt.selected_user; }
std::string status() { return "Ready for SDR gameplay"; }
void tick() {}
bool record(VkCommandBuffer, Texture*, uint32_t, bool) { return false; }

void set_per_area(bool on) { rt.per_area = on; ++rt.gen; }
void set_area_exact(bool on) { rt.area_exact = on; ++rt.gen; }
AreaInfo current_area_info() { return rt.area; }
bool bind_current_area(int preset_id, std::string user_file) {
    rt.area.has_override = true;
    rt.area.override_preset = preset_id;
    rt.area.override_file = std::move(user_file);
    rt.area.override_count = 1;
    ++rt.gen;
    return true;
}
bool clear_current_area() {
    rt.area.has_override = false;
    rt.area.override_preset = -1;
    rt.area.override_file.clear();
    rt.area.override_count = 0;
    ++rt.gen;
    return true;
}
bool clear_all_areas() { return clear_current_area(); }
void reload_area_presets() { ++rt.gen; }

void set_editor_active(bool on) { rt.editor_active = on; ++rt.gen; }
void editor_select_preset(int preset, std::string user_file) {
    rt.selected_preset = preset;
    if (preset == user_preset && !user_file.empty()) rt.selected_user = user_file;
    if (!rt.async_select) {
        rt.snap.preset_id = preset;
        if (preset == user_preset) {
            rt.snap.preset_name = user_file;
            rt.snap.is_builtin = false;
        } else {
            rt.snap.is_builtin = preset != 0;
            rt.snap.active = preset != 0;
        }
    }
    ++rt.gen;
}
uint64_t live_generation() { return rt.gen; }
LiveSnapshot live_snapshot() { ++rt.snapshot_calls; return rt.snap; }
bool set_param_bits(size_t id, std::array<uint32_t, 4> bits) {
    if (id >= rt.snap.params.size()) return false;
    rt.snap.params[id].current_bits = bits;
    rt.snap.dirty = true;
    ++rt.gen;
    return true;
}
bool revert_param(size_t id) {
    if (id >= rt.snap.params.size()) return false;
    if (rt.snap.params[id].current_bits == rt.snap.params[id].preset_bits) return false;
    rt.snap.params[id].current_bits = rt.snap.params[id].preset_bits;
    ++rt.gen;
    return true;
}
bool revert_all_params() {
    for (auto& p : rt.snap.params) p.current_bits = p.preset_bits;
    for (auto& t : rt.snap.techniques) t.enabled = true;
    rt.snap.dirty = false;
    ++rt.gen;
    return true;
}
bool reset_param(size_t id) {
    if (id >= rt.snap.params.size()) return false;
    rt.snap.params[id].current_bits = rt.snap.params[id].default_bits;
    ++rt.gen;
    return true;
}
bool reset_all_params() {
    ++rt.reset_all_calls;
    for (auto& p : rt.snap.params) p.current_bits = p.default_bits;
    ++rt.gen;
    return true;
}
bool set_technique_enabled(size_t id, bool on) {
    for (auto& t : rt.snap.techniques)
        if (t.id == id) { t.enabled = on; ++rt.gen; return true; }
    return false;
}
bool move_technique(size_t id, int delta) {
    for (size_t i = 0; i < rt.snap.techniques.size(); ++i) {
        if (rt.snap.techniques[i].id == id) {
            const ptrdiff_t n = static_cast<ptrdiff_t>(i) + (delta > 0 ? 1 : -1);
            if (n < 0 || n >= static_cast<ptrdiff_t>(rt.snap.techniques.size())) return false;
            std::swap(rt.snap.techniques[i], rt.snap.techniques[static_cast<size_t>(n)]);
            ++rt.gen;
            return true;
        }
    }
    return false;
}
SaveResult save_preset_as(std::string filename, bool bind_to_area) {
    SaveResult res;
    if (filename.find_first_of("/\\:") != filename.npos || filename.find("..") != filename.npos) {
        res.message = "Preset name cannot contain path characters";
        return res;
    }
    if (!filename.ends_with(".ini")) filename += ".ini";
    rt.last_saved_name = filename;
    rt.last_saved_bind_area = bind_to_area;
    rt.snap.is_builtin = false;
    rt.snap.dirty = false;
    rt.snap.preset_id = user_preset;
    rt.snap.preset_name = filename;
    res.ok = true;
    res.filename = filename;
    res.message = "Saved " + filename;
    ++rt.gen;
    return res;
}
SaveResult save_current_preset(bool bind_to_area) { return save_preset_as("Warm_Custom.ini", bind_to_area); }
}  // namespace reshade
}  // namespace mkwvk

static float read_strength() {
    float v = 0;
    std::memcpy(&v, &mkwvk::reshade::rt.snap.params[0].current_bits[0], 4);
    return v;
}

static void test_oot_area_info() {
    char key[96]{}, label[128]{};
    // Shared area collapses _Child/_Adult/_MQ to canonical key
    CHECK(game_area_info("KokiriForest_Child", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "KokiriForest") == 0);
    CHECK(std::strcmp(label, "Kokiri Forest") == 0);

    CHECK(game_area_info("KokiriForest_Adult_MQ", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "KokiriForest") == 0);

    // Visually transformed areas keep distinct canonical keys
    CHECK(game_area_info("Market_Adult", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "Market_Adult") == 0);
    CHECK(std::strcmp(label, "Market Ruins") == 0);

    CHECK(game_area_info("ZoraDomain_Adult_Alternative", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "ZoraDomain_Adult_Alternative") == 0);

    // Master Quest dungeon strips _MQ
    CHECK(game_area_info("InsideTheDekuTree_MQ", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "InsideTheDekuTree") == 0);

    // Unknown/mod map strips _MQ and _Child fallback cleanly
    CHECK(game_area_info("CustomTemple_Child_MQ", key, sizeof(key), label, sizeof(label)) == 1);
    CHECK(std::strcmp(key, "CustomTemple") == 0);
}

static void test_area_map_and_hdr_roundtrip() {
    using namespace ls::reshade;
    AreaPresetMap map;
    map.set("HyruleField", {7, {}});
    map.set("HyruleField_Adult", {2, {}});
    CHECK(map.size() == 2);
    CHECK(map.resolve("HyruleField_Child", "HyruleField")->preset_id == 7);
    CHECK(map.resolve("HyruleField_Adult", "HyruleField")->preset_id == 2);
    CHECK(!map.resolve("GerudoValley_Child", "GerudoValley").has_value());

    const auto tmp = std::filesystem::temp_directory_path() / "longshot_reshade_editor_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp, ec);
    CHECK(save_area_presets(tmp, map));
    const auto loaded = load_area_presets(tmp);
    CHECK(loaded.size() == 2);
    CHECK(loaded.resolve("HyruleField_Adult", "HyruleField")->preset_id == 2);

    // Exported Native HDR preset round-trip
    FxPreset hdr_p;
    hdr_p.linear_hdr = true;
    hdr_p.techniques = {{"LongshotWarm", "LongshotWarm.fx"}};
    hdr_p.shader_options["LongshotWarm.fx"]["Strength"] = "0.75";
    std::string diag;
    CHECK(save_preset(tmp / "presets", "WarmHDR.ini", hdr_p, diag));
    const auto reloaded = load_preset(tmp / "presets", "WarmHDR.ini", diag);
    CHECK(reloaded && reloaded->linear_hdr && mkwvk::reshade::supports_color_space(true, reloaded->linear_hdr, false));
    CHECK(!save_preset(tmp / "presets", "../evil.ini", hdr_p, diag));
    std::filesystem::remove_all(tmp, ec);
}

static void test_editor_navigation_and_save_as() {
    using namespace mkwvk;
    reshade::init_fake();
    menu_hit::Map hits;
    bool close_ov = false;
    auto tick = [&](int h, int v, bool ok, bool esc, bool rst = false, bool fast = false, bool peek = false,
                    int wheel = 0, const uint32_t* typed = nullptr, int typed_n = 0) {
        return reshade_menu::update_editor(h, v, ok, esc, rst, fast, peek, wheel, {}, false, 0, hits,
                                           typed, typed_n, false, false, &close_ov);
    };

    // Opening editor pauses area auto-switching; closing restores it.
    reshade_menu::open_editor(false);
    CHECK(reshade_menu::editing_params());
    CHECK(reshade::rt.editor_active);

    // Generation caching: idle update does not re-fetch snapshot.
    const int calls_after_open = reshade::rt.snapshot_calls;
    tick(0, 0, false, false);
    CHECK(reshade::rt.snapshot_calls == calls_after_open);

    // Hold-to-Compare Peek (Space / LT): temporarily bypasses, then restores on release.
    tick(0, 0, false, false, false, false, true);
    CHECK(reshade::rt.bypassed);
    tick(0, 0, false, false, false, false, false);
    CHECK(!reshade::rt.bypassed);

    // Initial focus is List row 1 (TechA, first non-header row). Confirm toggles off; Right reorders after TechB.
    tick(0, 0, true, false);
    CHECK(!reshade::rt.snap.techniques[0].enabled);
    tick(1, 0, false, false);
    CHECK(reshade::rt.snap.techniques[0].name == "TechB" && reshade::rt.snap.techniques[1].name == "TechA");

    // Up to Techniques header (row 0): Left collapses it, Right expands it back.
    tick(0, -1, false, false);
    tick(-1, 0, false, false);
    // While collapsed, Down jumps straight to Test.fx header -> Down again lands on Strength!
    tick(0, 1, false, false);
    tick(0, 1, false, false);

    // O(1) slider steps must NOT trigger live_snapshot() rebuilds.
    const int calls_before_sliders = reshade::rt.snapshot_calls;
    tick(1, 0, false, false);
    CHECK(std::fabs(read_strength() - 0.55f) < 0.001f);
    // Fast step (+0.25), clamp (<=1.0).
    tick(1, 0, false, false, false, true);
    CHECK(std::fabs(read_strength() - 0.80f) < 0.001f);
    tick(1, 0, false, false, false, true);
    CHECK(std::fabs(read_strength() - 1.00f) < 0.001f);
    CHECK(reshade::rt.snapshot_calls == calls_before_sliders);

    // Mouse slider click + drag also updates in-place with zero extra live_snapshot() calls.
    {
        ImDrawList dl;
        ui::Ctx ctx{};
        ctx.d = &dl;
        ctx.w = 1280;
        ctx.h = 720;
        reshade_menu::draw_editor(ctx, hits);
        menu_hit::Hit strength_hit{};
        float slider_x = 0, slider_y = 0;
        for (float py = 120.0f; py < 660.0f; py += 6.0f) {
            const auto h = hits.at(ctx.w - 140.0f, py);
            if (h.part == menu_hit::kSlider && h.index == 2) {
                strength_hit = h;
                slider_x = ctx.w - 140.0f;
                slider_y = py;
                break;
            }
        }
        CHECK(strength_hit.part == menu_hit::kSlider);
        reshade_menu::update_editor(0, 0, false, false, false, false, false, 0, strength_hit, true, slider_x, hits,
                                    nullptr, 0, false, false, &close_ov);
        reshade_menu::update_editor(0, 0, false, false, false, false, false, 0, {}, true, slider_x - 60.0f, hits,
                                    nullptr, 0, false, false, &close_ov);
        reshade_menu::update_editor(0, 0, false, false, false, false, false, 0, {}, false, slider_x - 60.0f, hits,
                                    nullptr, 0, false, false, &close_ov);
        (void)slider_y;
        CHECK(std::fabs(read_strength() - 0.35f) < 0.001f);
        CHECK(reshade::rt.snapshot_calls == calls_before_sliders);
    }

    // Smart 2-step Del reset: 1st press reverts to preset INI value (0.50), 2nd press resets to raw .fx default (0.25).
    tick(0, 0, false, false, true);
    CHECK(std::fabs(read_strength() - 0.50f) < 0.001f);
    tick(0, 0, false, false, true);
    CHECK(std::fabs(read_strength() - 0.25f) < 0.001f);

    // Down past last row wraps to Toolbar0 (col 0 = Enabled); Right x2 -> Revert (col 2) restores preset INI (0.50) & clears dirty.
    tick(0, 1, false, false);
    tick(1, 0, false, false);
    tick(1, 0, false, false);
    tick(0, 0, true, false);
    CHECK(std::fabs(read_strength() - 0.50f) < 0.001f);
    CHECK(!reshade::rt.snap.dirty);

    // Down to Toolbar1 (still col 2 = Save As...) -> Confirm opens Save As modal.
    tick(0, 1, false, false);
    tick(0, 0, true, false);
    CHECK(reshade_menu::editor_wants_text());

    // Cancel closes Save As modal without closing the editor.
    tick(0, 0, false, true);
    CHECK(!reshade_menu::editor_wants_text());
    CHECK(reshade_menu::editing_params());

    // Cold-review regressions for Save As... modal:
    // 1. A leaked opening VK_RETURN immediately after opening must not prematurely commit.
    // 2. Keyboard Up/Down in typed[] must not mutate filename characters (only gamepad D-pad cycles chars).
    // 3. Leading-dot / empty-stem names ("." / ".ini") must be rejected while keeping the modal open.
    tick(0, 0, true, false);
    CHECK(reshade_menu::editor_wants_text());
    const uint32_t leaked_ret[] = {HOS_TEXT_KEY | VK_RETURN};
    tick(0, 0, false, false, false, false, false, 0, leaked_ret, 1);
    CHECK(reshade_menu::editor_wants_text());
    CHECK(reshade::rt.last_saved_name.empty());

    // Keyboard Up/Down must leave prefilled "Warm_Custom" untouched; typing '/' / '\\' is ignored, 'X' + Enter saves "Warm_CustomX.ini".
    const uint32_t typed[] = {HOS_TEXT_KEY | VK_UP, HOS_TEXT_KEY | VK_DOWN, '/', '\\', 'X', HOS_TEXT_KEY | VK_RETURN};
    tick(0, 0, false, false, false, false, false, 0, typed, 6);
    CHECK(!reshade_menu::editor_wants_text());
    CHECK(reshade::rt.last_saved_name == "Warm_CustomX.ini");

    // Re-open Save As, clear text, type "." and press Enter -> rejected, modal stays open.
    tick(0, 0, true, false);
    CHECK(reshade_menu::editor_wants_text());
    uint32_t clear_and_dot[32];
    int n_dot = 0;
    for (int i = 0; i < 20; ++i) clear_and_dot[n_dot++] = HOS_TEXT_KEY | VK_BACK;
    clear_and_dot[n_dot++] = '.';
    clear_and_dot[n_dot++] = HOS_TEXT_KEY | VK_RETURN;
    tick(0, 0, false, false, false, false, false, 0, clear_and_dot, n_dot);
    CHECK(reshade_menu::editor_wants_text());
    CHECK(reshade::rt.last_saved_name == "Warm_CustomX.ini");
    // Cancel out of Save As modal
    tick(0, 0, false, true);
    CHECK(!reshade_menu::editor_wants_text());

    // Mouse-wheel scrolling does not get snapped back by draw_editor().
    // Expand Techniques again so list has 5 rows (Hdr, TechB, TechA, Hdr, Strength); keep selection on row 0,
    // scroll down via wheel (-1 -> +2 rows), draw into a 2-row viewport, and verify row 2+ is rendered (not snapped back to 0).
    ImDrawList dl;
    ui::Ctx ctx{};
    ctx.d = &dl;
    ctx.w = 1280;
    ctx.h = 340;
    // Navigate back to Techniques header (row 0) and expand it
    tick(0, -1, false, false);   // Toolbar0
    tick(0, -1, false, false);   // Strength (last row)
    tick(0, -1, false, false);   // Test.fx header
    tick(0, -1, false, false);   // Techniques header
    tick(1, 0, false, false);    // Expand Techniques -> 5 rows total, selected=0
    reshade_menu::draw_editor(ctx, hits);
    tick(0, 0, false, false, false, false, false, -1);   // Mouse wheel down -> scroll=2
    reshade_menu::draw_editor(ctx, hits);
    // Row 2 (TechA) should now be the first drawn list row inside the viewport (not row 0!)
    bool saw_row_0 = false, saw_row_2 = false;
    for (float py = 120.0f; py < 290.0f; py += 10.0f) {
        const auto h = hits.at(ctx.w - 100.0f, py);
        if (h.part == menu_hit::kRow && h.index == 0) saw_row_0 = true;
        if (h.part == menu_hit::kRow && h.index == 2) saw_row_2 = true;
    }
    CHECK(!saw_row_0 && saw_row_2);

    // Cancel on editor closes it and unpauses area auto-switching.
    tick(0, 0, false, true);
    CHECK(!reshade_menu::editing_params());
    CHECK(!reshade::rt.editor_active);
    CHECK(close_ov);
}

static void test_async_preset_and_user_cycling() {
    using namespace mkwvk;
    reshade::init_fake();
    reshade::rt.async_select = true;   // s.active stays at Warm (1) while async compile runs
    menu_hit::Map hits;
    bool close_ov = false;
    auto tick = [&](int h, int v, bool ok, bool esc) {
        return reshade_menu::update_editor(h, v, ok, esc, false, false, false, 0, {}, false, 0, hits,
                                           nullptr, 0, false, false, &close_ov);
    };

    reshade_menu::open_editor(false);
    // Navigate up from List -> Toolbar0 -> Preset stepper
    tick(0, -1, false, false);   // Header (row 0)
    tick(0, -1, false, false);   // UserFile (not shown yet) -> Preset? Wait: row 0 Up goes to Preset (when User not shown)
    // Right: Warm (1) -> Cool (2) -> User (3) -> HDR Vibrance (4)
    tick(1, 0, false, false);
    CHECK(reshade::rt.selected_preset == 2);
    tick(1, 0, false, false);
    CHECK(reshade::rt.selected_preset == reshade::user_preset);
    tick(1, 0, false, false);
    CHECK(reshade::rt.selected_preset == 4);
    // Left symmetrically back: 4 -> User (3) -> Cool (2) -> Warm (1) -> Off (0)
    tick(-1, 0, false, false);
    CHECK(reshade::rt.selected_preset == reshade::user_preset);
    tick(-1, 0, false, false);
    CHECK(reshade::rt.selected_preset == 2);
    tick(-1, 0, false, false);
    CHECK(reshade::rt.selected_preset == 1);
    tick(-1, 0, false, false);
    CHECK(reshade::rt.selected_preset == 0);
    // Right x3 -> back onto User (3) even though s.active is still Warm (1)
    tick(1, 0, false, false);
    tick(1, 0, false, false);
    tick(1, 0, false, false);
    CHECK(reshade::rt.selected_preset == reshade::user_preset);
    // Down from Preset lands on UserFile (shown because preview_preset == user_preset); cycle both directions
    tick(0, 1, false, false);
    const std::string first_user = reshade::rt.selected_user;
    tick(1, 0, false, false);
    const std::string second_user = reshade::rt.selected_user;
    CHECK(first_user != second_user);
    tick(-1, 0, false, false);
    CHECK(reshade::rt.selected_user == first_user);
    reshade_menu::close_editor();
}

int main() {
    test_oot_area_info();
    test_area_map_and_hdr_roundtrip();
    test_editor_navigation_and_save_as();
    test_async_preset_and_user_cycling();
    std::puts("PASS: OoT area keys, per-area presets, HDR export, and live editor navigation/Save As");
    return 0;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    windows = os.name == "nt"
    with tempfile.TemporaryDirectory(prefix="reshade-editor-") as temp:
        tmp = Path(temp)
        (tmp / "vk_ui.h").write_text(STUB_VK_UI, encoding="utf-8")
        (tmp / "vk_menu_i18n.h").write_text(STUB_I18N, encoding="utf-8")
        (tmp / "vk_internal.h").write_text(STUB_INTERNAL, encoding="utf-8")
        (tmp / "menu_module.h").write_text(STUB_MENU_MODULE, encoding="utf-8")
        harness = tmp / "harness.cpp"
        harness.write_text(HARNESS, encoding="utf-8")

        # Compile oot_area_names.c as C object first (C11)
        cc = "clang" if "clang" in args.cxx.lower() else "gcc"
        area_obj = tmp / "oot_area_names.o"
        subprocess.run([cc, "-std=c11", "-c", "-I", str(ROOT), str(ROOT / "game" / "oot_area_names.c"), "-o", str(area_obj)], check=True)

        exe = tmp / ("reshade_editor_test.exe" if windows else "reshade_editor_test")
        cmd = [
            args.cxx, "-std=c++20", "-O0", "-fno-char8_t", "-Wall", "-Wextra",
            "-Wno-missing-designated-field-initializers",
            "-I", str(tmp),
            "-I", str(VK),
            "-I", str(VK / "reshade"),
            "-I", str(ROOT / "third_party" / "reshade_fx" / "source"),
            str(harness),
            str(VK / "menu" / "reshade.cpp"),
            str(VK / "reshade" / "fx_areas.cpp"),
            str(VK / "reshade" / "fx_files.cpp"),
            str(VK / "reshade" / "fx_preset.cpp"),
            str(area_obj),
            "-o", str(exe),
        ]
        if windows:
            cmd.insert(4, "-static")
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
