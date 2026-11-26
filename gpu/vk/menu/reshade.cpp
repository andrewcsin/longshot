#include "menu_module.h"
#include "reshade/fx_builtin.h"

#ifndef MENU_LAYOUT_ONLY
#include "menu/reshade.h"
#include "reshade/fx_runtime.h"
#include "vk_menu_hit.h"
#include "vk_menu_i18n.h"
#include "vk_ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#endif

namespace mkwvk {
namespace {

// (the User preset file row: 1 + its file's place in user_names, 0 none. The file itself is reshade/selected.txt, the
// runtime's: this number only places the row on it, filled from that file when the row is first shown, so the line save()
// writes for it is never what the row shows)
int user_pick = 0;

const std::vector<const char*>& preset_choices() {
    static const auto choices = [] {
        // (in the order of their numbers, fx_builtin.h: the Clarity looks last)
        std::vector<const char*> values{"Off", "Warm", "Cool", "User", "HDR Vibrance", "Depth View", "Depth Haze"};
        for (const auto& preset : reshade::clarity_presets) values.push_back(preset.name);
        return values;
    }();
    return choices;
}

#ifndef MENU_LAYOUT_ONLY
std::vector<std::string> user_names;
enum CompareControl { Enabled, Back, Preset, UserFile };
struct Comparison {
    bool open = false;
    bool enabled = true;
    CompareControl focus = Enabled;
    int preset = 1;
    bool files_scanned = false;
    std::vector<std::string> files;
    size_t file = 0;

    bool has_user_row() const { return preset == reshade::user_preset; }
};
Comparison comparison;

bool user_listed = false;   // (user_names read: at the row's first showing, then again by each Rescan)

void list_user_presets() {
    user_names = reshade::user_presets();
    const auto current = std::ranges::find(user_names, reshade::user_selection());
    user_pick = current == user_names.end() ? 0 : static_cast<int>(current - user_names.begin()) + 1;
    menu_row_top(&user_pick, static_cast<int>(user_names.size()));
    user_listed = true;
}

void scan_presets() {
    list_user_presets();
    reshade::reload_area_presets();
    if (opts.reshade == reshade::user_preset) reshade::select(reshade::user_preset);
}

void user_picked(int choice) {
    if (choice > 0 && static_cast<size_t>(choice) <= user_names.size()) {
        reshade::select_user(user_names[choice - 1]);
        if (opts.reshade == reshade::user_preset) reshade::select(reshade::user_preset);
    }
}

std::string filename(int choice) {
    // (the row's first showing: the list read and the row put on the file in use, not "Choose a preset" until a Rescan.
    // This call's choice is the value from before; the row draws the one now from the next frame)
    if (!user_listed) list_user_presets();
    return choice > 0 && static_cast<size_t>(choice) <= user_names.size() ? user_names[choice - 1] : "Choose a preset";
}

const char* preset_hint(int v, int variant) {
    static thread_local std::string hint;
    if (!v || variant >= 0) return nullptr;
    hint = reshade::status();
    return hint.empty() ? nullptr : hint.c_str();
}

void per_area_changed(int v) { reshade::set_per_area(v != 0); }

void area_exact_changed(int v) { reshade::set_area_exact(v != 0); }

const char* area_bind_locked() {
    return reshade::current_area_info().in_map ? nullptr : "Load an area.";
}

std::string area_bind_value(int) {
    const auto area = reshade::current_area_info();
    if (!area.in_map) return "Load an area";
    return area.has_override ? "Clear override" : "Assign";
}

const char* area_bind_hint(int, int variant) {
    if (variant >= 0) return nullptr;
    static thread_local std::string hint;
    const auto area = reshade::current_area_info();
    if (!area.in_map) {
        hint = i18n::tr("Enter gameplay to bind a preset to an area.");
        return hint.c_str();
    }
    if (area.has_override) {
        const auto& choices = preset_choices();
        std::string target = (area.override_preset == reshade::user_preset && !area.override_file.empty())
                                 ? area.override_file
                                 : (area.override_preset >= 0 && static_cast<size_t>(area.override_preset) < choices.size()
                                        ? std::string(i18n::tr(choices[area.override_preset]))
                                        : std::string(i18n::tr("Off")));
        hint = area.label + ": " + target;
    } else {
        hint = area.label + ": " + std::string(i18n::tr("Global preset"));
    }
    return hint.c_str();
}

void toggle_current_area_bind() {
    const auto area = reshade::current_area_info();
    if (!area.in_map) return;
    if (area.has_override) {
        reshade::clear_current_area();
    } else {
        const std::string file = opts.reshade == reshade::user_preset ? reshade::user_selection() : std::string{};
        reshade::bind_current_area(opts.reshade, file);
    }
}

const char* area_clear_all_locked() {
    return reshade::current_area_info().override_count > 0 ? nullptr : "No area overrides saved.";
}

std::string area_clear_all_value(int) {
    const size_t count = reshade::current_area_info().override_count;
    return count ? std::to_string(count) : "None";
}

void clear_all_area_binds() { reshade::clear_all_areas(); }

void preview_preset() {
    std::string name;
    if (comparison.has_user_row()) {
        if (!comparison.files_scanned) {
            comparison.files = reshade::user_presets();
            const auto current = std::ranges::find(comparison.files, reshade::user_selection());
            if (current != comparison.files.end()) comparison.file = current - comparison.files.begin();
            comparison.files_scanned = true;
        }
        if (!comparison.files.empty()) name = comparison.files[comparison.file];
    }
    reshade::preview_select(comparison.preset, std::move(name));
    logf("vk: ReShade comparison preset %d, user file %zu/%zu", comparison.preset,
         comparison.has_user_row() && !comparison.files.empty() ? comparison.file + 1 : 0,
         comparison.has_user_row() ? comparison.files.size() : 0);
}

void start_comparison() {
    comparison = {};
    comparison.open = true;
    comparison.enabled = opts.reshade != 0;
    comparison.preset = std::clamp(opts.reshade, 1, reshade::last_builtin_preset);
    reshade::preview_bypass(!comparison.enabled);
    preview_preset();
    logf("vk: ReShade comparison opened");
}

// ---- Live ReShade Parameter Editor overlay ----
enum EditorButton {
    EdBtnEnabled = 0,
    EdBtnAreaBind,
    EdBtnRevert,
    EdBtnClose,
    EdBtnSave,
    EdBtnSaveArea,
    EdBtnSaveAs,
    EdBtnResetAll,
    EdBtnPreset,
    EdBtnUserFile,
    EdBtnNameConfirm,
    EdBtnNameCancel,
    EdBtnCount,
};

enum class EditorFocus {
    Toolbar0,
    Toolbar1,
    Preset,
    UserFile,
    List,
};

struct EditorRow {
    enum Kind { Header, Technique, Param };
    Kind kind = Param;
    std::string label;
    size_t target_id = 0;   // technique_id or param_id
    int component = 0;      // 0..3 for vector parameters
    std::string section_key;
    bool collapsed = false;
    int section_count = 0;
};

struct EditorState {
    bool open = false;
    bool opened_from_menu = false;
    bool bypassed = false;
    bool peeking = false;
    bool refreshed = false;
    bool scroll_to_selection = false;
    uint64_t cached_gen = 0;
    EditorFocus focus = EditorFocus::List;
    int toolbar_col = 0;
    int preview_preset = 0;
    std::string preview_user_file;
    int selected = 0;          // index into editor.rows
    int scroll = 0;            // first visible row index
    int dragging_row = -1;     // row index currently dragged on slider
    bool naming = false;       // inline Save As... modal active
    bool naming_enter_guard = false;
    char name_buf[56]{};
    int name_len = 0;
    int name_caret = 0;
    std::string notice;
    std::set<std::string> collapsed_sections;
    reshade::LiveSnapshot snap;
    reshade::AreaInfo area;
    std::vector<EditorRow> rows;
};
EditorState editor;

constexpr const char kNameCycleChars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";

bool is_valid_name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-' || c == ' ' || c == '.';
}

void set_name_field(const std::string& text) {
    const int cap = static_cast<int>(sizeof(editor.name_buf)) - 1;
    const int n = std::min(cap, static_cast<int>(text.size()));
    std::memcpy(editor.name_buf, text.data(), static_cast<size_t>(n));
    editor.name_buf[n] = '\0';
    editor.name_len = n;
    editor.name_caret = n;
}

// Returns: 0 = continue editing, 1 = confirm save, -1 = cancel
int edit_name_input(uint32_t in, bool allow_char_cycle) {
    const int cap = static_cast<int>(sizeof(editor.name_buf)) - 1;
    editor.name_len = std::clamp(editor.name_len, 0, cap);
    editor.name_caret = std::clamp(editor.name_caret, 0, editor.name_len);
    if (in & HOS_TEXT_KEY) {
        switch (in & ~static_cast<uint32_t>(HOS_TEXT_KEY)) {
        case VK_RETURN: return 1;
        case VK_ESCAPE: return -1;
        case VK_LEFT: editor.name_caret = std::max(0, editor.name_caret - 1); break;
        case VK_RIGHT: editor.name_caret = std::min(editor.name_len, editor.name_caret + 1); break;
        case VK_HOME: editor.name_caret = 0; break;
        case VK_END: editor.name_caret = editor.name_len; break;
        case VK_BACK:
            if (editor.name_caret > 0) {
                std::memmove(editor.name_buf + editor.name_caret - 1, editor.name_buf + editor.name_caret,
                             static_cast<size_t>(editor.name_len - editor.name_caret + 1));
                --editor.name_caret;
                --editor.name_len;
            }
            break;
        case VK_DELETE:
            if (editor.name_caret < editor.name_len) {
                std::memmove(editor.name_buf + editor.name_caret, editor.name_buf + editor.name_caret + 1,
                             static_cast<size_t>(editor.name_len - editor.name_caret));
                --editor.name_len;
            }
            break;
        case VK_UP:
        case VK_DOWN:
        case VK_INSERT: {
            if (!allow_char_cycle) break;
            const int n = static_cast<int>(sizeof(kNameCycleChars)) - 1;
            const uint32_t key = in & ~static_cast<uint32_t>(HOS_TEXT_KEY);
            const char cur = editor.name_caret < editor.name_len ? editor.name_buf[editor.name_caret] : 0;
            const char* at = cur ? std::strchr(kNameCycleChars, cur) : nullptr;
            const int next = key == VK_INSERT ? 0
                             : at             ? ((static_cast<int>(at - kNameCycleChars) + (key == VK_UP ? 1 : n - 1)) % n)
                                              : (key == VK_UP ? 0 : n - 1);
            if (key == VK_INSERT || editor.name_caret == editor.name_len) {
                if (editor.name_len < cap) {
                    const int pos = editor.name_caret;
                    std::memmove(editor.name_buf + pos + 1, editor.name_buf + pos,
                                 static_cast<size_t>(editor.name_len - pos + 1));
                    editor.name_buf[pos] = kNameCycleChars[next];
                    ++editor.name_len;
                }
            } else {
                editor.name_buf[editor.name_caret] = kNameCycleChars[next];
            }
            break;
        }
        }
        return 0;
    }
    if (in < 0x20 || in > 0x7e || editor.name_len >= cap || !is_valid_name_char(static_cast<char>(in))) return 0;
    std::memmove(editor.name_buf + editor.name_caret + 1, editor.name_buf + editor.name_caret,
                 static_cast<size_t>(editor.name_len - editor.name_caret + 1));
    editor.name_buf[editor.name_caret++] = static_cast<char>(in);
    ++editor.name_len;
    return 0;
}

std::vector<EditorRow> build_editor_rows(const reshade::LiveSnapshot& snap,
                                         const std::set<std::string>& collapsed_sections) {
    std::vector<EditorRow> rows;
    if (!snap.active) return rows;
    if (!snap.techniques.empty()) {
        const std::string key = "Techniques";
        const bool is_collapsed = collapsed_sections.contains(key);
        rows.push_back({EditorRow::Header, key, 0, 0, key, is_collapsed, static_cast<int>(snap.techniques.size())});
        if (!is_collapsed) {
            for (const auto& t : snap.techniques) {
                rows.push_back({EditorRow::Technique, t.name, t.id, 0, {}, false, 0});
            }
        }
    }
    std::string last_header;
    size_t header_row_index = 0;
    bool cur_collapsed = false;
    for (const auto& p : snap.params) {
        if (p.hidden) continue;
        const std::string header = p.category.empty() ? p.shader : (p.shader + " · " + p.category);
        if (header != last_header) {
            cur_collapsed = collapsed_sections.contains(header);
            header_row_index = rows.size();
            rows.push_back({EditorRow::Header, header, 0, 0, header, cur_collapsed, 0});
            last_header = header;
        }
        const int child_rows = p.rows <= 1 ? 1 : static_cast<int>(p.rows);
        rows[header_row_index].section_count += child_rows;
        if (cur_collapsed) continue;
        if (p.rows <= 1) {
            rows.push_back({EditorRow::Param, p.label, p.id, 0, {}, false, 0});
        } else {
            const bool color = p.ui_type == reshade::ParamUiType::Color;
            static constexpr const char* rgba_comp[4] = {"R", "G", "B", "A"};
            static constexpr const char* xyzw_comp[4] = {"X", "Y", "Z", "W"};
            for (int c = 0; c < p.rows; ++c) {
                const char* tag = color ? rgba_comp[c] : xyzw_comp[c];
                rows.push_back({EditorRow::Param, p.label + " (" + tag + ")", p.id, c, {}, false, 0});
            }
        }
    }
    return rows;
}

reshade::LiveParam* find_param_mut(reshade::LiveSnapshot& snap, size_t id) {
    for (auto& p : snap.params)
        if (p.id == id) return &p;
    return nullptr;
}

const reshade::LiveParam* find_param(const reshade::LiveSnapshot& snap, size_t id) {
    for (const auto& p : snap.params)
        if (p.id == id) return &p;
    return nullptr;
}

const reshade::LiveTechnique* find_tech(const reshade::LiveSnapshot& snap, size_t id) {
    for (const auto& t : snap.techniques)
        if (t.id == id) return &t;
    return nullptr;
}

bool row_selectable(const EditorRow&) { return true; }

int first_selectable_row() { return editor.rows.empty() ? -1 : 0; }

int first_non_header_row() {
    for (int i = 0; i < static_cast<int>(editor.rows.size()); ++i)
        if (editor.rows[i].kind != EditorRow::Header) return i;
    return editor.rows.empty() ? -1 : 0;
}

int last_selectable_row() { return static_cast<int>(editor.rows.size()) - 1; }

bool editor_has_user_row() { return editor.preview_preset == reshade::user_preset; }

void clamp_editor_selection() {
    if (editor.rows.empty()) {
        editor.selected = 0;
        editor.scroll = 0;
        if (editor.focus == EditorFocus::List) editor.focus = EditorFocus::Preset;
        return;
    }
    editor.selected = std::clamp(editor.selected, 0, static_cast<int>(editor.rows.size()) - 1);
}

void rebuild_editor_rows_keep_section(const std::string& anchor_section) {
    editor.rows = build_editor_rows(editor.snap, editor.collapsed_sections);
    if (!anchor_section.empty()) {
        for (int i = 0; i < static_cast<int>(editor.rows.size()); ++i) {
            if (editor.rows[i].kind == EditorRow::Header && editor.rows[i].section_key == anchor_section) {
                editor.selected = i;
                break;
            }
        }
    }
    clamp_editor_selection();
}

// force_state: -1 = toggle, 0 = expand, 1 = collapse
bool toggle_editor_section(const std::string& section_key, int force_state = -1) {
    if (section_key.empty()) return false;
    const bool was = editor.collapsed_sections.contains(section_key);
    const bool want = force_state < 0 ? !was : (force_state != 0);
    if (was == want) return false;
    if (want) editor.collapsed_sections.insert(section_key);
    else editor.collapsed_sections.erase(section_key);
    rebuild_editor_rows_keep_section(section_key);
    editor.scroll_to_selection = true;
    return true;
}

void refresh_editor(bool force = false) {
    const uint64_t gen = reshade::live_generation();
    if (!force && editor.refreshed && gen == editor.cached_gen) return;
    editor.cached_gen = gen;
    editor.refreshed = true;
    editor.snap = reshade::live_snapshot();
    editor.area = reshade::current_area_info();
    // Only seed the stepper selection when opening/explicitly syncing the editor; during async
    // preset compilation s.active still reports the previous preset and must not snap the stepper back.
    if (force) {
        if (editor.snap.active) {
            editor.preview_preset = editor.snap.preset_id;
            if (editor.snap.preset_id == reshade::user_preset && !editor.snap.preset_name.empty())
                editor.preview_user_file = editor.snap.preset_name;
            else
                editor.preview_user_file = reshade::user_selection();
        } else {
            editor.preview_preset = opts.reshade;
            editor.preview_user_file = reshade::user_selection();
        }
    }
    editor.rows = build_editor_rows(editor.snap, editor.collapsed_sections);
    clamp_editor_selection();
    if (!editor_has_user_row() && editor.focus == EditorFocus::UserFile) editor.focus = EditorFocus::Preset;
}

float param_component_as_float(const reshade::LiveParam& p, int comp) {
    const uint32_t bits = p.current_bits[std::clamp(comp, 0, 3)];
    switch (p.base_type) {
    case reshade::ParamBaseType::Bool: return bits ? 1.0f : 0.0f;
    case reshade::ParamBaseType::Int: {
        int32_t v = 0;
        std::memcpy(&v, &bits, sizeof(v));
        return static_cast<float>(v);
    }
    case reshade::ParamBaseType::UInt: return static_cast<float>(bits);
    case reshade::ParamBaseType::Float: {
        float v = 0.0f;
        std::memcpy(&v, &bits, sizeof(v));
        return v;
    }
    }
    return 0.0f;
}

uint32_t float_to_param_bits(const reshade::LiveParam& p, float val) {
    if (p.ui_max > p.ui_min) val = std::clamp(val, p.ui_min, p.ui_max);
    uint32_t bits = 0;
    switch (p.base_type) {
    case reshade::ParamBaseType::Bool:
        bits = val >= 0.5f ? 1u : 0u;
        break;
    case reshade::ParamBaseType::Int: {
        const int32_t v = static_cast<int32_t>(std::lround(val));
        std::memcpy(&bits, &v, sizeof(bits));
        break;
    }
    case reshade::ParamBaseType::UInt: {
        const uint32_t v = val <= 0.0f ? 0u : static_cast<uint32_t>(std::lround(val));
        bits = v;
        break;
    }
    case reshade::ParamBaseType::Float:
        std::memcpy(&bits, &val, sizeof(bits));
        break;
    }
    return bits;
}

bool set_editor_param_value(const EditorRow& row, float next_val) {
    auto* p = find_param_mut(editor.snap, row.target_id);
    if (!p) return false;
    auto bits = p->current_bits;
    const uint32_t encoded = float_to_param_bits(*p, next_val);
    if (bits[row.component] == encoded) return false;
    bits[row.component] = encoded;
    if (!reshade::set_param_bits(p->id, bits)) return false;
    p->current_bits[row.component] = encoded;
    editor.snap.dirty = true;
    editor.cached_gen = reshade::live_generation();
    editor.notice.clear();
    return true;
}

bool step_editor_param(const EditorRow& row, int dir, bool fast) {
    const auto* p = find_param(editor.snap, row.target_id);
    if (!p || !dir) return false;
    if (p->base_type == reshade::ParamBaseType::Bool) {
        const float cur = param_component_as_float(*p, row.component);
        return set_editor_param_value(row, cur < 0.5f ? 1.0f : 0.0f);
    }
    if ((p->ui_type == reshade::ParamUiType::Combo || p->ui_type == reshade::ParamUiType::Radio) &&
        !p->ui_items.empty()) {
        const int count = static_cast<int>(p->ui_items.size());
        const int cur = static_cast<int>(std::lround(param_component_as_float(*p, row.component)));
        const int next = (cur + (dir > 0 ? 1 : count - 1)) % count;
        return set_editor_param_value(row, static_cast<float>(next));
    }
    float step = p->ui_step;
    if (p->base_type == reshade::ParamBaseType::Float && p->ui_max > p->ui_min) {
        const float span_step = (p->ui_max - p->ui_min) / 100.0f;
        if (step <= 0.0f) step = span_step;
    }
    if (fast) step *= 5.0f;
    const float cur = param_component_as_float(*p, row.component);
    return set_editor_param_value(row, cur + (dir > 0 ? step : -step));
}

std::string format_editor_value(const reshade::LiveParam& p, int comp) {
    if (p.base_type == reshade::ParamBaseType::Bool) return p.current_bits[comp] ? "On" : "Off";
    const float v = param_component_as_float(p, comp);
    if ((p.ui_type == reshade::ParamUiType::Combo || p.ui_type == reshade::ParamUiType::Radio) &&
        !p.ui_items.empty()) {
        const int idx = std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(p.ui_items.size()) - 1);
        return p.ui_items[idx];
    }
    char buf[32]{};
    if (p.base_type == reshade::ParamBaseType::Float) {
        if (p.ui_step < 0.01f) snprintf(buf, sizeof(buf), "%.3f", v);
        else snprintf(buf, sizeof(buf), "%.2f", v);
    } else {
        snprintf(buf, sizeof(buf), "%d", static_cast<int>(std::lround(v)));
    }
    return buf;
}

void draw_clipped_text(ui::Ctx& c, ImFont* font, float px, ImVec2 p, float max_w, ImU32 col, const char* label,
                       bool translate = true) {
    c.d->PushClipRect(p, ImVec2(p.x + std::max(0.0f, max_w), p.y + px * 1.6f), true);
    if (translate) ui::text(c, font, px, p, col, label);
    else c.d->AddText(font, px, p, col, label);
    c.d->PopClipRect();
}

void cycle_editor_preset(int dir) {
    const int step = dir < 0 ? -1 : 1;
    const int count = reshade::last_builtin_preset + 1;
    editor.preview_preset = (editor.preview_preset + step + count) % count;
    if (editor.preview_preset == reshade::user_preset) {
        list_user_presets();
        if (!user_names.empty() &&
            (editor.preview_user_file.empty() ||
             std::ranges::find(user_names, editor.preview_user_file) == user_names.end())) {
            editor.preview_user_file = user_names[0];
        }
    }
    reshade::editor_select_preset(editor.preview_preset, editor.preview_user_file);
    if (!opts.reshade_per_area || !editor.area.has_override) {
        opts.reshade = editor.preview_preset;
    }
    editor.notice.clear();
    refresh_editor();
}

void cycle_editor_user_file(int dir) {
    if (!editor_has_user_row()) return;
    if (!user_listed || user_names.empty()) list_user_presets();
    if (user_names.empty()) return;
    const int step = dir < 0 ? -1 : 1;
    const auto it = std::ranges::find(user_names, editor.preview_user_file);
    const int cur = it == user_names.end() ? 0 : static_cast<int>(it - user_names.begin());
    const int n = static_cast<int>(user_names.size());
    const int next = (cur + step + n) % n;
    editor.preview_user_file = user_names[next];
    reshade::editor_select_preset(reshade::user_preset, editor.preview_user_file);
    if (!opts.reshade_per_area || !editor.area.has_override) {
        reshade::select_user(editor.preview_user_file);
        user_pick = next + 1;
    }
    editor.notice.clear();
    refresh_editor();
}

void open_save_as_modal() {
    if (!editor.snap.active) {
        editor.notice = i18n::tr("No active ReShade preset");
        return;
    }
    std::string stem = editor.snap.preset_name;
    if (stem.ends_with(".ini")) stem.resize(stem.size() - 4);
    if (editor.snap.is_builtin) stem += "_Custom";
    std::string clean;
    for (char ch : stem) {
        if (is_valid_name_char(ch) && ch != '.') clean += ch;
        else if (ch == ' ') clean += '_';
    }
    if (clean.empty()) clean = "Custom";
    if (clean.size() > 48) clean.resize(48);
    set_name_field(clean);
    editor.naming = true;
    editor.naming_enter_guard = true;
    editor.notice.clear();
}

void commit_save_as_modal() {
    std::string name(editor.name_buf, static_cast<size_t>(editor.name_len));
    while (!name.empty() && name.front() == ' ') name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    std::string stem = name;
    if (stem.size() >= 4 && (stem.ends_with(".ini") || stem.ends_with(".INI"))) stem.resize(stem.size() - 4);
    while (!stem.empty() && stem.back() == ' ') stem.pop_back();
    if (stem.empty() || stem.front() == '.' || stem.find("..") != stem.npos) {
        editor.notice = i18n::tr("Enter a preset filename");
        return;
    }
    const auto res = reshade::save_preset_as(stem, false);
    editor.notice = res.message;
    if (res.ok) {
        editor.naming = false;
        editor.preview_preset = reshade::user_preset;
        editor.preview_user_file = res.filename;
        opts.reshade = reshade::user_preset;
        list_user_presets();
        refresh_editor();
    }
}

bool activate_editor_button(EditorButton id, int side, bool* close_overlay) {
    switch (id) {
    case EdBtnEnabled:
        editor.bypassed = !editor.bypassed;
        reshade::preview_bypass(editor.bypassed || editor.peeking);
        editor.notice = i18n::tr(editor.bypassed ? "Effect bypassed" : "Effect enabled");
        return true;
    case EdBtnRevert:
        if (reshade::revert_all_params()) {
            editor.notice = i18n::tr("Reverted to saved preset");
            refresh_editor();
        }
        return true;
    case EdBtnAreaBind:
        if (!editor.area.in_map) {
            editor.notice = i18n::tr("Enter gameplay to bind an area preset");
        } else if (editor.area.has_override) {
            reshade::clear_current_area();
            editor.notice = i18n::tr("Area uses Global preset");
            refresh_editor();
        } else {
            const int active_id = editor.snap.active ? editor.snap.preset_id : editor.preview_preset;
            const std::string file = active_id == reshade::user_preset
                                         ? (editor.snap.active ? editor.snap.preset_name : editor.preview_user_file)
                                         : std::string{};
            if (!opts.reshade_per_area) {
                opts.reshade_per_area = 1;
                reshade::set_per_area(true);
            }
            reshade::bind_current_area(active_id, file);
            editor.notice = std::string(i18n::tr("Bound preset to area")) + ": " + editor.area.label;
            refresh_editor();
        }
        return true;
    case EdBtnClose: {
        const bool from_menu = editor.opened_from_menu;
        reshade_menu::close_editor();
        if (close_overlay) *close_overlay = !from_menu;
        return true;
    }
    case EdBtnSave: {
        const auto res = reshade::save_current_preset(false);
        editor.notice = res.message;
        if (res.ok) {
            editor.preview_preset = reshade::user_preset;
            editor.preview_user_file = res.filename;
            opts.reshade = reshade::user_preset;
            list_user_presets();
            refresh_editor();
        }
        return true;
    }
    case EdBtnSaveArea: {
        if (!editor.area.in_map) {
            editor.notice = i18n::tr("Enter gameplay to save an area preset");
            return true;
        }
        if (!opts.reshade_per_area) {
            opts.reshade_per_area = 1;
            reshade::set_per_area(true);
        }
        const auto res = reshade::save_current_preset(true);
        editor.notice = res.message;
        if (res.ok) {
            editor.preview_preset = reshade::user_preset;
            editor.preview_user_file = res.filename;
            list_user_presets();
            refresh_editor();
        }
        return true;
    }
    case EdBtnSaveAs:
        open_save_as_modal();
        return true;
    case EdBtnResetAll:
        if (reshade::reset_all_params()) {
            editor.notice = i18n::tr("Reset all parameters to defaults");
            refresh_editor();
        }
        return true;
    case EdBtnPreset:
        cycle_editor_preset(side < 0 ? -1 : 1);
        return true;
    case EdBtnUserFile:
        cycle_editor_user_file(side < 0 ? -1 : 1);
        return true;
    default:
        return false;
    }
}

void move_editor_focus_vertical(int dir) {
    if (!dir) return;
    const int first = first_selectable_row();
    const int last = last_selectable_row();
    const bool has_list = first >= 0;
    const bool has_user = editor_has_user_row();

    if (editor.focus == EditorFocus::List && has_list) {
        int next = editor.selected + (dir > 0 ? 1 : -1);
        while (next >= 0 && next < static_cast<int>(editor.rows.size()) && !row_selectable(editor.rows[next])) {
            next += (dir > 0 ? 1 : -1);
        }
        if (next >= 0 && next < static_cast<int>(editor.rows.size())) {
            editor.selected = next;
            editor.scroll_to_selection = true;
            return;
        }
        if (dir < 0) {
            editor.focus = has_user ? EditorFocus::UserFile : EditorFocus::Preset;
        } else {
            editor.focus = EditorFocus::Toolbar0;
            editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3);
        }
        return;
    }

    if (dir > 0) {
        switch (editor.focus) {
        case EditorFocus::Toolbar0:
            editor.focus = EditorFocus::Toolbar1;
            editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3);
            break;
        case EditorFocus::Toolbar1:
            editor.focus = EditorFocus::Preset;
            break;
        case EditorFocus::Preset:
            if (has_user) editor.focus = EditorFocus::UserFile;
            else if (has_list) { editor.focus = EditorFocus::List; editor.selected = first; editor.scroll_to_selection = true; }
            else { editor.focus = EditorFocus::Toolbar0; editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3); }
            break;
        case EditorFocus::UserFile:
            if (has_list) { editor.focus = EditorFocus::List; editor.selected = first; editor.scroll_to_selection = true; }
            else { editor.focus = EditorFocus::Toolbar0; editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3); }
            break;
        case EditorFocus::List:
            editor.focus = EditorFocus::Toolbar0;
            editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3);
            break;
        }
    } else {
        switch (editor.focus) {
        case EditorFocus::Toolbar0:
            if (has_list) { editor.focus = EditorFocus::List; editor.selected = last; editor.scroll_to_selection = true; }
            else if (has_user) editor.focus = EditorFocus::UserFile;
            else editor.focus = EditorFocus::Preset;
            break;
        case EditorFocus::Toolbar1:
            editor.focus = EditorFocus::Toolbar0;
            editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3);
            break;
        case EditorFocus::Preset:
            editor.focus = EditorFocus::Toolbar1;
            editor.toolbar_col = std::clamp(editor.toolbar_col, 0, 3);
            break;
        case EditorFocus::UserFile:
            editor.focus = EditorFocus::Preset;
            break;
        case EditorFocus::List:
            editor.focus = has_user ? EditorFocus::UserFile : EditorFocus::Preset;
            break;
        }
    }
}

void start_editor_from_menu() { reshade_menu::open_editor(true); }
#endif

}  // namespace

#ifndef MENU_LAYOUT_ONLY
namespace reshade_menu {

bool comparing() { return comparison.open; }

bool update_comparison(int horizontal, int vertical, bool confirm, bool cancel, const menu_hit::Hit& click) {
    auto next = comparison.focus;
    const bool clicked = click.part == menu_hit::kButton && click.index >= Enabled &&
                         click.index <= (comparison.has_user_row() ? UserFile : Preset);
    if (clicked) {
        next = static_cast<CompareControl>(click.index);
        horizontal = click.side;
        confirm = true;
    } else if (vertical) {
        const int rows = comparison.has_user_row() ? 3 : 2;
        const int row = next >= Preset ? next - Preset + 1 : 0;
        const CompareControl first[] = {Enabled, Preset, UserFile};
        next = first[(row + vertical + rows) % rows];
        horizontal = 0;
    } else if (horizontal && next < Preset) {
        next = horizontal > 0 ? Back : Enabled;
    }
    if (cancel || (confirm && next == Back)) {
        comparison.open = false;
        reshade::preview_end(opts.reshade);
        logf("vk: ReShade comparison closed");
        return true;
    }
    const bool moved = next != comparison.focus;
    comparison.focus = next;
    if (next == Enabled && confirm) {
        comparison.enabled = !comparison.enabled;
        reshade::preview_bypass(!comparison.enabled);
        logf("vk: ReShade comparison: %s", comparison.enabled ? "Enabled" : "Disabled");
        return true;
    }
    if (next == Preset && horizontal) {
        const int count = reshade::last_builtin_preset;
        comparison.preset = 1 + (comparison.preset - 1 + horizontal + count) % count;
        preview_preset();
        return true;
    }
    if (next == UserFile && horizontal && comparison.files.size() > 1) {
        const size_t count = comparison.files.size();
        comparison.file = (comparison.file + (horizontal > 0 ? 1 : count - 1)) % count;
        preview_preset();
        return true;
    }
    return moved;
}

void draw_comparison(ui::Ctx& c, menu_hit::Map& hits) {
    const float s = c.s, width = std::min(660.0f * s, c.w - 2 * c.safe);
    const float row = 34 * s, gap = 5 * s;
    const float height = (row + gap) * (comparison.has_user_row() ? 3 : 2) + gap;
    const float x = (c.w - width) * 0.5f, y = c.h - c.safe - height;
    const ImVec2 start(x, y), end(x + width, y + height);
    const float rad = ui::kRound * s;
    c.d->AddRectFilled(start, end, ui::kBox, rad);
    c.d->AddRect(start, end, ui::kEdge, rad);
    hits.clear(start.x, start.y, end.x, end.y);
    c.d->PushClipRect(start, end, true);
    auto control = [&](CompareControl id, ImVec2 a, ImVec2 b, const char* label, bool arrows = false) {
        const bool focused = id == comparison.focus;
        if (focused) ui::gold(c, a, b);
        else c.d->AddRectFilled(a, b, ui::kCellName, rad);
        c.d->AddRect(a, b, focused ? ui::kGoldHi : ui::kEdge, rad, 0, std::max(1.0f, s));
        const ImU32 ink = focused ? ui::kGoldInk : ui::kInk;
        const float arrow = arrows ? std::min(38 * s, (b.x - a.x) * 0.22f) : 0;
        c.d->PushClipRect(ImVec2(a.x + arrow, a.y), ImVec2(b.x - arrow, b.y), true);
        ui::text_mid_centre(c, c.f.strong, 16 * s, (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f,
                            ink, label);
        c.d->PopClipRect();
        hits.add(a.x, a.y, b.x, b.y, menu_hit::kButton, id);
        if (arrows) {
            const float mid = (a.y + b.y) * 0.5f;
            ui::text_mid_centre(c, c.f.strong, 18 * s, a.x + arrow * 0.5f, mid, ink, "<");
            ui::text_mid_centre(c, c.f.strong, 18 * s, b.x - arrow * 0.5f, mid, ink, ">");
            hits.add(a.x, a.y, a.x + arrow, b.y, menu_hit::kButton, id, 0, 0, 0, 0, -1);
            hits.add(b.x - arrow, a.y, b.x, b.y, menu_hit::kButton, id, 0, 0, 0, 0, 1);
        }
    };
    const float top = y + gap, middle = x + width * 0.5f;
    control(Enabled, {x + gap, top}, {middle - gap * 0.5f, top + row},
            comparison.enabled ? "Enabled · On" : "Enabled · Off");
    control(Back, {middle + gap * 0.5f, top}, {end.x - gap, top + row}, "Back");
    const float second = top + row + gap;
    control(Preset, {x + gap, second}, {end.x - gap, second + row}, preset_choices()[comparison.preset], true);
    if (comparison.has_user_row()) {
        const float third = second + row + gap;
        const auto& files = comparison.files;
        const char* label = files.empty() ? "No user presets" : files[comparison.file].c_str();
        control(UserFile, {x + gap, third}, {end.x - gap, third + row}, label, files.size() > 1);
    }
    c.d->PopClipRect();
    if (comparison.enabled && (!comparison.has_user_row() || !comparison.files.empty())) {
        const auto status = reshade::status();
        if (!status.empty() && !status.starts_with("Ready")) {
            const ImVec2 a(x, y - 28 * s), b(end.x, y - gap);
            c.d->AddRectFilled(a, b, ui::kBox, rad);
            c.d->PushClipRect(a, b, true);
            ui::text_mid_centre(c, c.f.body, 13 * s, middle, (a.y + b.y) * 0.5f, ui::kSoft, status.c_str());
            c.d->PopClipRect();
        }
    }
}

bool editing_params() { return editor.open; }

bool editor_wants_text() { return editor.open && editor.naming; }

void open_editor(bool from_menu) {
    editor = {};
    editor.open = true;
    editor.opened_from_menu = from_menu;
    editor.bypassed = false;
    editor.peeking = false;
    reshade::preview_bypass(false);
    reshade::set_editor_active(true);
    if (!user_listed) list_user_presets();
    refresh_editor(true);
    const int initial = first_non_header_row();
    if (initial >= 0) {
        editor.focus = EditorFocus::List;
        editor.selected = initial;
        editor.scroll_to_selection = true;
    } else {
        editor.focus = EditorFocus::Preset;
    }
    logf("vk: ReShade editor opened");
}

void close_editor() {
    if (!editor.open) return;
    editor.open = false;
    editor.naming = false;
    editor.dragging_row = -1;
    if (editor.bypassed || editor.peeking) {
        reshade::preview_bypass(false);
        editor.bypassed = false;
        editor.peeking = false;
    }
    reshade::set_editor_active(false);
    logf("vk: ReShade editor closed");
}

bool update_editor(int horizontal, int vertical, bool confirm, bool cancel, bool reset_key, bool fast, bool peek_original,
                   int wheel, const menu_hit::Hit& click, bool mouse_down, float mx, const menu_hit::Map& hits,
                   const uint32_t* typed, int typed_n, bool pad_add_char, bool pad_del_char,
                   bool* close_overlay) {
    if (close_overlay) *close_overlay = false;
    refresh_editor();
    bool changed = false;

    const bool want_peek = !editor.naming && peek_original;
    if (want_peek != editor.peeking) {
        editor.peeking = want_peek;
        reshade::preview_bypass(editor.bypassed || editor.peeking);
        changed = true;
    }

    // Inline Save As... text prompt intercepts input cleanly
    if (editor.naming) {
        int result = 0;
        bool saw_return = false;
        for (int i = 0; i < typed_n && result == 0; ++i) {
            if (typed[i] == (HOS_TEXT_KEY | VK_RETURN)) {
                saw_return = true;
                if (editor.naming_enter_guard) continue;
            } else {
                editor.naming_enter_guard = false;
            }
            result = edit_name_input(typed[i], false);
            changed = true;
        }
        if (!saw_return) editor.naming_enter_guard = false;
        if (result == 0) {
            if (horizontal < 0) { edit_name_input(HOS_TEXT_KEY | VK_LEFT, true); changed = true; }
            else if (horizontal > 0) { edit_name_input(HOS_TEXT_KEY | VK_RIGHT, true); changed = true; }
            if (vertical < 0) { edit_name_input(HOS_TEXT_KEY | VK_UP, true); changed = true; }
            else if (vertical > 0) { edit_name_input(HOS_TEXT_KEY | VK_DOWN, true); changed = true; }
            if (pad_add_char) { edit_name_input(HOS_TEXT_KEY | VK_INSERT, true); changed = true; }
            if (pad_del_char) {
                edit_name_input(HOS_TEXT_KEY | (editor.name_caret < editor.name_len ? VK_DELETE : VK_BACK), true);
                changed = true;
            }
            if (click.part == menu_hit::kButton && click.index == EdBtnNameConfirm) result = 1;
            else if (click.part == menu_hit::kButton && click.index == EdBtnNameCancel) result = -1;
            else if (confirm) result = 1;
            else if (cancel) result = -1;
        }
        if (result > 0) {
            commit_save_as_modal();
            return true;
        }
        if (result < 0) {
            editor.naming = false;
            editor.naming_enter_guard = false;
            editor.notice.clear();
            return true;
        }
        return changed;
    }

    if (cancel) {
        const bool from_menu = editor.opened_from_menu;
        close_editor();
        if (close_overlay) *close_overlay = !from_menu;
        return true;
    }

    // Active mouse drag on a parameter slider
    if (editor.dragging_row >= 0) {
        if (!mouse_down) {
            editor.dragging_row = -1;
        } else if (editor.dragging_row < static_cast<int>(editor.rows.size())) {
            const int permille = hits.drag(mx, editor.dragging_row);
            const auto row = editor.rows[editor.dragging_row];
            if (permille >= 0 && row.kind == EditorRow::Param) {
                if (const auto* p = find_param(editor.snap, row.target_id)) {
                    const float t = static_cast<float>(permille) / 1000.0f;
                    float val = p->ui_min + t * (p->ui_max - p->ui_min);
                    if (p->ui_step > 0.0f) val = p->ui_min + std::round((val - p->ui_min) / p->ui_step) * p->ui_step;
                    changed |= set_editor_param_value(row, val);
                }
            }
            return changed;
        }
    }

    if (wheel != 0 && !editor.rows.empty()) {
        editor.scroll = std::clamp(editor.scroll - wheel * 2, 0, std::max(0, static_cast<int>(editor.rows.size()) - 1));
        editor.scroll_to_selection = false;
        changed = true;
    }

    // Toolbar and preset selector button clicks
    if (click.part == menu_hit::kButton) {
        const auto btn = static_cast<EditorButton>(click.index);
        if (btn >= EdBtnEnabled && btn <= EdBtnClose) {
            editor.focus = EditorFocus::Toolbar0;
            editor.toolbar_col = btn - EdBtnEnabled;
        } else if (btn >= EdBtnSave && btn <= EdBtnResetAll) {
            editor.focus = EditorFocus::Toolbar1;
            editor.toolbar_col = btn - EdBtnSave;
        } else if (btn == EdBtnPreset) {
            editor.focus = EditorFocus::Preset;
        } else if (btn == EdBtnUserFile) {
            editor.focus = EditorFocus::UserFile;
        }
        return activate_editor_button(btn, click.side, close_overlay);
    }

    // Slider / parameter / technique row click
    if (click.part == menu_hit::kSlider && click.index >= 0 && click.index < static_cast<int>(editor.rows.size())) {
        editor.focus = EditorFocus::List;
        editor.selected = click.index;
        editor.dragging_row = click.index;
        const auto row = editor.rows[click.index];
        if (row.kind == EditorRow::Param) {
            if (const auto* p = find_param(editor.snap, row.target_id)) {
                const float t = static_cast<float>(click.permille) / 1000.0f;
                float val = p->ui_min + t * (p->ui_max - p->ui_min);
                if (p->ui_step > 0.0f) val = p->ui_min + std::round((val - p->ui_min) / p->ui_step) * p->ui_step;
                set_editor_param_value(row, val);
            }
        }
        return true;
    }

    if (click.part == menu_hit::kRow && click.index >= 0 && click.index < static_cast<int>(editor.rows.size())) {
        editor.focus = EditorFocus::List;
        editor.selected = click.index;
        const auto row = editor.rows[click.index];
        if (row.kind == EditorRow::Header) {
            return toggle_editor_section(row.section_key, -1);
        }
        if (row.kind == EditorRow::Technique) {
            if (click.side == -2) {
                reshade::move_technique(row.target_id, -1);
                refresh_editor();
            } else if (click.side == 2) {
                reshade::move_technique(row.target_id, 1);
                refresh_editor();
            } else if (const auto* t = find_tech(editor.snap, row.target_id)) {
                reshade::set_technique_enabled(t->id, !t->enabled);
                refresh_editor();
            }
            return true;
        }
        if (row.kind == EditorRow::Param) {
            if (click.side != 0) step_editor_param(row, click.side, fast);
            else if (const auto* p = find_param(editor.snap, row.target_id); p && p->base_type == reshade::ParamBaseType::Bool)
                step_editor_param(row, 1, false);
            return true;
        }
    }

    // Keyboard / gamepad navigation across toolbar, steppers, and parameter list
    if (vertical) {
        const auto prev_focus = editor.focus;
        const int prev_sel = editor.selected;
        move_editor_focus_vertical(vertical);
        changed |= (editor.focus != prev_focus || editor.selected != prev_sel);
    }

    if (editor.focus == EditorFocus::Toolbar0) {
        if (horizontal) {
            editor.toolbar_col = (editor.toolbar_col + (horizontal > 0 ? 1 : 3)) % 4;
            changed = true;
        } else if (confirm) {
            return activate_editor_button(static_cast<EditorButton>(EdBtnEnabled + editor.toolbar_col), 0, close_overlay);
        }
    } else if (editor.focus == EditorFocus::Toolbar1) {
        if (horizontal) {
            editor.toolbar_col = (editor.toolbar_col + (horizontal > 0 ? 1 : 3)) % 4;
            changed = true;
        } else if (confirm) {
            return activate_editor_button(static_cast<EditorButton>(EdBtnSave + editor.toolbar_col), 0, close_overlay);
        }
    } else if (editor.focus == EditorFocus::Preset) {
        if (horizontal || confirm) {
            cycle_editor_preset(horizontal < 0 ? -1 : 1);
            return true;
        }
    } else if (editor.focus == EditorFocus::UserFile) {
        if (horizontal || confirm) {
            cycle_editor_user_file(horizontal < 0 ? -1 : 1);
            return true;
        }
    } else if (editor.focus == EditorFocus::List && !editor.rows.empty() &&
               editor.selected < static_cast<int>(editor.rows.size())) {
        const auto row = editor.rows[editor.selected];
        if (row.kind == EditorRow::Header) {
            if (confirm) changed |= toggle_editor_section(row.section_key, -1);
            else if (horizontal < 0) changed |= toggle_editor_section(row.section_key, 1);
            else if (horizontal > 0) changed |= toggle_editor_section(row.section_key, 0);
        } else if (row.kind == EditorRow::Technique) {
            if (confirm) {
                if (const auto* t = find_tech(editor.snap, row.target_id)) {
                    reshade::set_technique_enabled(t->id, !t->enabled);
                    refresh_editor();
                    changed = true;
                }
            } else if (horizontal) {
                if (reshade::move_technique(row.target_id, horizontal)) {
                    refresh_editor();
                    changed = true;
                }
            }
        } else if (row.kind == EditorRow::Param) {
            if (reset_key) {
                if (reshade::revert_param(row.target_id)) {
                    editor.notice = std::string(i18n::tr("Reverted")) + ": " + row.label;
                    refresh_editor();
                    changed = true;
                } else if (reshade::reset_param(row.target_id)) {
                    editor.notice = std::string(i18n::tr("Reset")) + ": " + row.label;
                    refresh_editor();
                    changed = true;
                }
            } else if (horizontal) {
                changed |= step_editor_param(row, horizontal, fast);
            } else if (confirm) {
                if (const auto* p = find_param(editor.snap, row.target_id);
                    p && (p->base_type == reshade::ParamBaseType::Bool ||
                          p->ui_type == reshade::ParamUiType::Combo ||
                          p->ui_type == reshade::ParamUiType::Radio)) {
                    changed |= step_editor_param(row, 1, false);
                }
            }
        }
    }

    return changed;
}

void draw_editor(ui::Ctx& c, menu_hit::Map& hits) {
    refresh_editor();
    const float s = c.s;
    const float rad = ui::kRound * s;
    const float pad = 8 * s, gap = 5 * s;
    const float width = std::min(480.0f * s, std::max(320.0f * s, c.w * 0.45f));
    const float x = c.w - c.safe - width;
    const float y = c.safe;
    const float bottom_limit = ui::prompt_bar_top(c) - 6 * s;
    const float height = std::max(260.0f * s, bottom_limit - y);
    const ImVec2 panel_a(x, y), panel_b(x + width, y + height);

    c.d->AddRectFilled(panel_a, panel_b, ui::kBox, rad);
    c.d->AddRect(panel_a, panel_b, ui::kBoxEdge, rad, 0, std::max(1.0f, s));
    hits.clear(panel_a.x, panel_a.y, panel_b.x, panel_b.y);
    c.d->PushClipRect(panel_a, panel_b, true);

    float cy = y + pad;
    const float inner_x = x + pad;
    const float inner_w = width - 2 * pad;

    // Header: Title + active preset name
    std::string title = i18n::tr("ReShade Editor");
    if (editor.snap.active) {
        title += " · " + editor.snap.preset_name;
        if (editor.snap.dirty) title += "*";
        if (editor.snap.is_builtin) title += " [" + std::string(i18n::tr("Built-in")) + "]";
    }
    draw_clipped_text(c, c.f.strong, 17 * s, {inner_x, cy}, inner_w, ui::kInkBright, title.c_str(), false);
    cy += 22 * s;

    // Area status line
    std::string area_line = std::string(i18n::tr("Area")) + ": ";
    if (editor.area.in_map) {
        area_line += editor.area.label;
        area_line += " (" + std::string(i18n::tr(editor.area.has_override ? "Area override" : "Global preset")) + ")";
    } else {
        area_line += i18n::tr("Title / Menu");
    }
    draw_clipped_text(c, c.f.body, 13 * s, {inner_x, cy}, inner_w, ui::kSoft, area_line.c_str(), false);
    cy += 19 * s;

    // Toolbar row 0 (3 buttons) and row 1 (4 buttons)
    const float btn_h = 28 * s;
    auto draw_btn = [&](EditorButton id, float bx, float by, float bw, const char* label, bool focused,
                        bool active_tint = false) {
        const ImVec2 a(bx, by), b(bx + bw, by + btn_h);
        if (focused) ui::gold(c, a, b);
        else c.d->AddRectFilled(a, b, active_tint ? ui::kCellNameSel : ui::kCellName, rad);
        c.d->AddRect(a, b, focused ? ui::kGoldHi : (active_tint ? ui::kAccent : ui::kEdge), rad, 0,
                     std::max(1.0f, s));
        c.d->PushClipRect(a, b, true);
        ui::text_mid_centre(c, c.f.strong, 12.5f * s, (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f,
                            focused ? ui::kGoldInk : (active_tint ? ui::kInkBright : ui::kInk), label);
        c.d->PopClipRect();
        if (!editor.naming) hits.add(a.x, a.y, b.x, b.y, menu_hit::kButton, id);
    };

    const float btn4_w = (inner_w - 3 * gap) / 4.0f;
    const bool f0 = !editor.naming && editor.focus == EditorFocus::Toolbar0;
    const char* enabled_lbl = editor.peeking ? "Original (Hold)" : (editor.bypassed ? "Bypassed" : "Enabled");
    draw_btn(EdBtnEnabled, inner_x, cy, btn4_w, enabled_lbl,
             f0 && editor.toolbar_col == 0, editor.peeking || !editor.bypassed);
    draw_btn(EdBtnAreaBind, inner_x + (btn4_w + gap), cy, btn4_w, editor.area.has_override ? "Use Global" : "Bind Area",
             f0 && editor.toolbar_col == 1, editor.area.has_override);
    draw_btn(EdBtnRevert, inner_x + 2 * (btn4_w + gap), cy, btn4_w, "Revert",
             f0 && editor.toolbar_col == 2, editor.snap.dirty);
    draw_btn(EdBtnClose, inner_x + 3 * (btn4_w + gap), cy, btn4_w, "Close", f0 && editor.toolbar_col == 3);
    cy += btn_h + gap;

    const bool f1 = !editor.naming && editor.focus == EditorFocus::Toolbar1;
    draw_btn(EdBtnSave, inner_x, cy, btn4_w, editor.snap.is_builtin ? "Export INI" : "Save",
             f1 && editor.toolbar_col == 0, editor.snap.dirty);
    draw_btn(EdBtnSaveArea, inner_x + (btn4_w + gap), cy, btn4_w, "Save Area", f1 && editor.toolbar_col == 1);
    draw_btn(EdBtnSaveAs, inner_x + 2 * (btn4_w + gap), cy, btn4_w, "Save As...", f1 && editor.toolbar_col == 2);
    draw_btn(EdBtnResetAll, inner_x + 3 * (btn4_w + gap), cy, btn4_w, "Reset All", f1 && editor.toolbar_col == 3);
    cy += btn_h + gap;

    // Quick preset selector strip
    auto draw_stepper = [&](EditorButton id, float by, const char* label, bool focused, bool translate) {
        const ImVec2 a(inner_x, by), b(inner_x + inner_w, by + btn_h);
        if (focused) ui::gold(c, a, b);
        else c.d->AddRectFilled(a, b, ui::kCellDark, rad);
        c.d->AddRect(a, b, focused ? ui::kGoldHi : ui::kEdge, rad, 0, std::max(1.0f, s));
        const ImU32 ink = focused ? ui::kGoldInk : ui::kInkBright;
        const ImU32 arrow_ink = focused ? ui::kGoldInk : ui::kInk;
        const float aw = 28 * s;
        const float mid = (a.y + b.y) * 0.5f;
        ui::text_mid_centre(c, c.f.strong, 15 * s, a.x + aw * 0.5f, mid, arrow_ink, "<");
        ui::text_mid_centre(c, c.f.strong, 15 * s, b.x - aw * 0.5f, mid, arrow_ink, ">");
        c.d->PushClipRect({a.x + aw, a.y}, {b.x - aw, b.y}, true);
        const char* shown = translate ? i18n::tr(label) : label;
        const float tw = c.f.body->CalcTextSizeA(14 * s, FLT_MAX, 0, shown).x;
        c.d->AddText(c.f.body, 14 * s, ImVec2((a.x + b.x - tw) * 0.5f, ui::mid_top(c.f.body, 14 * s, mid)), ink, shown);
        c.d->PopClipRect();
        if (!editor.naming) {
            hits.add(a.x, a.y, a.x + aw, b.y, menu_hit::kButton, id, 0, 0, 0, 0, -1);
            hits.add(b.x - aw, a.y, b.x, b.y, menu_hit::kButton, id, 0, 0, 0, 0, 1);
            hits.add(a.x + aw, a.y, b.x - aw, b.y, menu_hit::kButton, id, 0, 0, 0, 0, 1);
        }
    };
    const auto& choices = preset_choices();
    const char* preset_lbl = (editor.preview_preset >= 0 && static_cast<size_t>(editor.preview_preset) < choices.size())
                                 ? choices[editor.preview_preset]
                                 : "Off";
    draw_stepper(EdBtnPreset, cy, preset_lbl, !editor.naming && editor.focus == EditorFocus::Preset, true);
    cy += btn_h + gap;
    if (editor_has_user_row()) {
        const std::string cur_file = editor.preview_user_file.empty() ? std::string(i18n::tr("Choose a preset"))
                                                                      : editor.preview_user_file;
        draw_stepper(EdBtnUserFile, cy, cur_file.c_str(), !editor.naming && editor.focus == EditorFocus::UserFile, false);
        cy += btn_h + gap;
    }

    // Reserve footer space for tooltip / save feedback
    const float footer_h = 34 * s;
    const float list_top = cy + 2 * s;
    const float list_bottom = panel_b.y - pad - footer_h;
    const float row_h = 28 * s;
    const float row_step = row_h + 3 * s;
    const int visible = std::max(1, static_cast<int>((list_bottom - list_top) / row_step));

    if (editor.rows.empty()) {
        const char* msg = editor.snap.status.empty() ? "Select a preset to edit parameters" : editor.snap.status.c_str();
        ui::text_mid_centre(c, c.f.body, 14 * s, inner_x + inner_w * 0.5f, (list_top + list_bottom) * 0.5f, ui::kSoft, msg);
    } else {
        if (editor.scroll_to_selection && editor.focus == EditorFocus::List) {
            if (editor.selected < editor.scroll) editor.scroll = editor.selected;
            if (editor.selected >= editor.scroll + visible) editor.scroll = editor.selected - visible + 1;
            editor.scroll_to_selection = false;
        }
        editor.scroll = std::clamp(editor.scroll, 0, std::max(0, static_cast<int>(editor.rows.size()) - visible));

        const bool has_scroll = static_cast<int>(editor.rows.size()) > visible;
        const float scroll_w = has_scroll ? 6 * s : 0.0f;
        const float row_w = inner_w - (has_scroll ? scroll_w + 4 * s : 0.0f);
        const int end_i = std::min(static_cast<int>(editor.rows.size()), editor.scroll + visible);
        float ry = list_top;
        for (int i = editor.scroll; i < end_i; ++i, ry += row_step) {
            const auto& row = editor.rows[i];
            const ImVec2 ra(inner_x, ry), rb(inner_x + row_w, ry + row_h);
            const bool focused = !editor.naming && editor.focus == EditorFocus::List && i == editor.selected;
            if (row.kind == EditorRow::Header) {
                if (focused) {
                    c.d->AddRectFilled(ra, rb, ui::kCellNameSel, rad);
                    c.d->AddRect(ra, rb, ui::kGoldHi, rad, 0, std::max(1.0f, s));
                }
                const char* hdr_base = row.label == "Techniques" ? i18n::tr("Techniques") : row.label.c_str();
                std::string hdr_text = std::string(row.collapsed ? "> " : "v ") + hdr_base;
                if (row.collapsed && row.section_count > 0) hdr_text += " (" + std::to_string(row.section_count) + ")";
                draw_clipped_text(c, c.f.strong, 13 * s, {ra.x + 6 * s, ry + 7 * s}, row_w - 12 * s,
                                  focused ? ui::kInkBright : ui::kAccent, hdr_text.c_str(), false);
                if (!focused) c.d->AddLine({ra.x, rb.y - 2 * s}, {rb.x, rb.y - 2 * s}, ui::kEdge, 1.0f);
                if (!editor.naming) hits.add(ra.x, ra.y, rb.x, rb.y, menu_hit::kRow, i);
                continue;
            }
            c.d->AddRectFilled(ra, rb, focused ? ui::kCellNameSel : ui::kCellName, rad);
            c.d->AddRect(ra, rb, focused ? ui::kGoldHi : ui::kEdge, rad, 0, std::max(1.0f, s));

            if (row.kind == EditorRow::Technique) {
                const auto* t = find_tech(editor.snap, row.target_id);
                const bool on = t && t->enabled;
                const float mid = (ra.y + rb.y) * 0.5f;
                const float badge_w = 48 * s;
                const float move_w = editor.snap.techniques.size() > 1 ? 24 * s : 0.0f;
                const ImVec2 ba(rb.x - badge_w - move_w * 2, ra.y), bb(rb.x - move_w * 2, rb.y);
                draw_clipped_text(c, c.f.body, 14 * s, {ra.x + 8 * s, ry + 6 * s}, (ba.x - ra.x) - 12 * s,
                                  focused ? ui::kInkBright : ui::kInk, row.label.c_str(), false);
                c.d->AddRectFilled(ba, bb, on ? ui::kGold : ui::kCellDark, rad);
                ui::text_mid_centre(c, c.f.strong, 13 * s, (ba.x + bb.x) * 0.5f, mid, on ? ui::kGoldInk : ui::kSoft,
                                    on ? "On" : "Off");
                if (!editor.naming) hits.add(ra.x, ra.y, bb.x, rb.y, menu_hit::kRow, i);
                if (move_w > 0.0f) {
                    const ImVec2 ua(bb.x, ra.y), ub(bb.x + move_w, rb.y);
                    const ImVec2 da(ub.x, ra.y), db(rb.x, rb.y);
                    ui::text_mid_centre(c, c.f.strong, 13 * s, (ua.x + ub.x) * 0.5f, mid, ui::kInk, "^");
                    ui::text_mid_centre(c, c.f.strong, 13 * s, (da.x + db.x) * 0.5f, mid, ui::kInk, "v");
                    if (!editor.naming) {
                        hits.add(ua.x, ua.y, ub.x, ub.y, menu_hit::kRow, i, 0, 0, 0, 0, -2);
                        hits.add(da.x, da.y, db.x, db.y, menu_hit::kRow, i, 0, 0, 0, 0, 2);
                    }
                }
                continue;
            }

            // Parameter row
            const auto* p = find_param(editor.snap, row.target_id);
            if (!p) continue;
            const float val_x = ra.x + row_w * 0.48f;
            const float mid = (ra.y + rb.y) * 0.5f;

            // Color swatch preview on the first component of a color uniform
            float label_x = ra.x + 8 * s;
            if (p->ui_type == reshade::ParamUiType::Color && row.component == 0 && p->rows >= 3) {
                const float r = std::clamp(param_component_as_float(*p, 0), 0.0f, 1.0f);
                const float g = std::clamp(param_component_as_float(*p, 1), 0.0f, 1.0f);
                const float b = std::clamp(param_component_as_float(*p, 2), 0.0f, 1.0f);
                const ImU32 swatch = ui::rgba(static_cast<int>(r * 255), static_cast<int>(g * 255),
                                              static_cast<int>(b * 255));
                c.d->AddRectFilled({label_x, ry + 6 * s}, {label_x + 14 * s, rb.y - 6 * s}, swatch, rad);
                c.d->AddRect({label_x, ry + 6 * s}, {label_x + 14 * s, rb.y - 6 * s}, ui::kEdge, rad);
                label_x += 19 * s;
            }
            draw_clipped_text(c, c.f.body, 13.5f * s, {label_x, ry + 6 * s}, val_x - label_x - 6 * s,
                              focused ? ui::kInkBright : ui::kInk, row.label.c_str(), false);

            const std::string val_text = format_editor_value(*p, row.component);
            const bool is_slider = p->base_type != reshade::ParamBaseType::Bool &&
                                   p->ui_type != reshade::ParamUiType::Combo &&
                                   p->ui_type != reshade::ParamUiType::Radio &&
                                   p->ui_max > p->ui_min;
            if (is_slider) {
                const float txt_w = 54 * s;
                const float t0 = val_x + 4 * s;
                const float t1 = rb.x - txt_w - 4 * s;
                const float cur = param_component_as_float(*p, row.component);
                const float frac = std::clamp((cur - p->ui_min) / (p->ui_max - p->ui_min), 0.0f, 1.0f);
                const float ty0 = mid - 4 * s, ty1 = mid + 4 * s;
                c.d->AddRectFilled({t0, ty0}, {t1, ty1}, ui::kCellDark, rad);
                if (frac > 0.0f) c.d->AddRectFilled({t0, ty0}, {t0 + (t1 - t0) * frac, ty1}, ui::kGold, rad);
                const float kx = t0 + (t1 - t0) * frac;
                c.d->AddRectFilled({kx - 3 * s, mid - 7 * s}, {kx + 3 * s, mid + 7 * s},
                                   focused ? ui::kGoldHi : ui::kInkBright, rad * 0.5f);
                ui::text_mid_centre(c, c.f.strong, 12.5f * s, rb.x - txt_w * 0.5f, mid,
                                    focused ? ui::kInkBright : ui::kSoft, val_text.c_str());
                if (!editor.naming) hits.add(ra.x, ra.y, rb.x, rb.y, menu_hit::kRow, i, val_x, rb.x, t0, t1);
            } else {
                const ImVec2 va(val_x, ra.y), vb(rb.x, rb.y);
                if (focused) ui::gold(c, va, vb);
                else c.d->AddRectFilled(va, vb, ui::kCellDark, rad);
                ui::text_mid_centre(c, c.f.strong, 13 * s, (va.x + vb.x) * 0.5f, mid,
                                    focused ? ui::kGoldInk : ui::kInk, val_text.c_str());
                if (!editor.naming) hits.add(ra.x, ra.y, rb.x, rb.y, menu_hit::kRow, i, val_x, rb.x);
            }
        }

        // Visual scrollbar track & thumb
        if (has_scroll) {
            const float sb_x0 = inner_x + inner_w - scroll_w;
            const float sb_x1 = inner_x + inner_w;
            const float sb_h = std::max(1.0f, list_bottom - list_top);
            c.d->AddRectFilled({sb_x0, list_top}, {sb_x1, list_bottom}, ui::kCellDark, scroll_w * 0.5f);
            const float total = static_cast<float>(editor.rows.size());
            const float thumb_h = std::max(18 * s, sb_h * (static_cast<float>(visible) / total));
            const float max_scroll = std::max(1.0f, total - static_cast<float>(visible));
            const float thumb_y = list_top + (sb_h - thumb_h) * (static_cast<float>(editor.scroll) / max_scroll);
            c.d->AddRectFilled({sb_x0, thumb_y}, {sb_x1, thumb_y + thumb_h}, ui::kGold, scroll_w * 0.5f);
        }
    }

    // Footer: save notice or focused parameter tooltip
    const float fy = panel_b.y - pad - footer_h;
    c.d->AddLine({inner_x, fy}, {inner_x + inner_w, fy}, ui::kEdge, 1.0f);
    std::string foot = editor.notice;
    if (foot.empty() && editor.focus == EditorFocus::List && !editor.rows.empty() &&
        editor.selected < static_cast<int>(editor.rows.size())) {
        const auto& row = editor.rows[editor.selected];
        if (row.kind == EditorRow::Param) {
            if (const auto* p = find_param(editor.snap, row.target_id)) foot = p->tooltip;
        }
    }
    if (!foot.empty()) {
        draw_clipped_text(c, c.f.body, 12.5f * s, {inner_x, fy + 8 * s}, inner_w, ui::kSoft, foot.c_str(), false);
    }

    // Inline Save As... modal overlay inside the editor panel
    if (editor.naming) {
        c.d->AddRectFilled(panel_a, panel_b, ui::rgba(0, 0, 0, 150), rad);
        const float mw = inner_w - 12 * s;
        const float mh = 124 * s;
        const float mx0 = inner_x + 6 * s;
        const float my0 = y + (height - mh) * 0.5f;
        const ImVec2 ma(mx0, my0), mb(mx0 + mw, my0 + mh);
        c.d->AddRectFilled(ma, mb, ui::kBox, rad);
        c.d->AddRect(ma, mb, ui::kGoldHi, rad, 0, std::max(1.5f, s));
        ui::text(c, c.f.strong, 15 * s, {mx0 + 10 * s, my0 + 10 * s}, ui::kInkBright, "Save preset as");

        const ImVec2 fa(mx0 + 10 * s, my0 + 36 * s), fb(mb.x - 10 * s, my0 + 68 * s);
        c.d->AddRectFilled(fa, fb, ui::kCellDark, rad);
        c.d->AddRect(fa, fb, ui::kGoldHi, rad, 0, std::max(1.0f, s));
        const float text_x = fa.x + 8 * s;
        const float text_y = ui::mid_top(c.f.body, 14 * s, (fa.y + fb.y) * 0.5f);
        std::string shown(editor.name_buf, static_cast<size_t>(editor.name_len));
        c.d->PushClipRect(fa, fb, true);
        c.d->AddText(c.f.body, 14 * s, {text_x, text_y}, ui::kInkBright, shown.c_str());
        const std::string before = shown.substr(0, static_cast<size_t>(std::clamp(editor.name_caret, 0, editor.name_len)));
        const float cx = text_x + c.f.body->CalcTextSizeA(14 * s, FLT_MAX, 0, before.c_str()).x;
        c.d->AddLine({cx, fa.y + 5 * s}, {cx, fb.y - 5 * s}, ui::kGoldHi, std::max(1.5f, s));
        const float ext_w = c.f.body->CalcTextSizeA(13 * s, FLT_MAX, 0, ".ini").x;
        c.d->AddText(c.f.body, 13 * s, {fb.x - ext_w - 8 * s, text_y}, ui::kSoft, ".ini");
        c.d->PopClipRect();

        const float bw = (mw - 20 * s - gap) * 0.5f;
        const float by = my0 + 80 * s;
        const ImVec2 sa(mx0 + 10 * s, by), sb(mx0 + 10 * s + bw, by + 30 * s);
        const ImVec2 ca(sb.x + gap, by), cb(mb.x - 10 * s, by + 30 * s);
        ui::gold(c, sa, sb);
        c.d->AddRect(sa, sb, ui::kGoldHi, rad, 0, std::max(1.0f, s));
        ui::text_mid_centre(c, c.f.strong, 13.5f * s, (sa.x + sb.x) * 0.5f, (sa.y + sb.y) * 0.5f, ui::kGoldInk, "Save");
        c.d->AddRectFilled(ca, cb, ui::kCellName, rad);
        c.d->AddRect(ca, cb, ui::kEdge, rad, 0, std::max(1.0f, s));
        ui::text_mid_centre(c, c.f.strong, 13.5f * s, (ca.x + cb.x) * 0.5f, (ca.y + cb.y) * 0.5f, ui::kInk, "Cancel");
        hits.add(sa.x, sa.y, sb.x, sb.y, menu_hit::kButton, EdBtnNameConfirm);
        hits.add(ca.x, ca.y, cb.x, cb.y, menu_hit::kButton, EdBtnNameCancel);
    }

    c.d->PopClipRect();

    // Native bottom prompt bar (auto-switches between controller dots and keyboard caps)
    if (editor.naming) {
        const ui::Prompt p[] = {
            {ui::kConfirm, "Save"},
            {ui::kBack, "Cancel"},
            {ui::kLeftRight, "Move"},
            {ui::kPaste, "Paste"},
        };
        ui::prompt_bar(c, p, 4);
    } else if (editor.focus == EditorFocus::List && !editor.rows.empty() &&
               editor.selected < static_cast<int>(editor.rows.size())) {
        const auto& row = editor.rows[editor.selected];
        if (row.kind == EditorRow::Header) {
            const ui::Prompt p[] = {
                {ui::kUpDown, "Navigate"},
                {ui::kConfirm, row.collapsed ? "Expand" : "Collapse"},
                {ui::kKey, "Peek", c.pad ? "LT" : "Space"},
                {ui::kBack, "Close"},
            };
            ui::prompt_bar(c, p, 4);
        } else if (row.kind == EditorRow::Technique) {
            const ui::Prompt p[] = {
                {ui::kUpDown, "Navigate"},
                {ui::kConfirm, "Toggle"},
                {ui::kLeftRight, "Reorder"},
                {ui::kKey, "Peek", c.pad ? "LT" : "Space"},
                {ui::kBack, "Close"},
            };
            ui::prompt_bar(c, p, 5);
        } else {
            const ui::Prompt p[] = {
                {ui::kUpDown, "Navigate"},
                {ui::kLeftRight, "Adjust"},
                {ui::kClear, "Revert"},
                {ui::kKey, "Peek", c.pad ? "LT" : "Space"},
                {ui::kBack, "Close"},
            };
            ui::prompt_bar(c, p, 5);
        }
    } else {
        const ui::Prompt p[] = {
            {ui::kUpDown, "Navigate"},
            {ui::kConfirm, "Select"},
            {ui::kKey, "Peek", c.pad ? "LT" : "Space"},
            {ui::kBack, "Close"},
        };
        ui::prompt_bar(c, p, 4);
    }
}

}  // namespace reshade_menu
#endif

MENU_MODULE(reshade) {
    menu::tab("graphics")
        .heading("post_processing", "Post-processing", menu::before("detail"))
        .row({.key = "reshade_preset", .label = "ReShade preset",
              .help = "Native HDR supports built-in and LinearHDR presets. Use Expanded HDR for imported SDR presets.",
              .value = &opts.reshade, .lo = 0, .hi = reshade::last_builtin_preset, .choices = preset_choices(),
              .preset_exempt = true, .hint = MENU_HOOK(preset_hint), .on_change = MENU_HOOK(reshade::select)})
        .row({.key = "reshade_compare", .label = "Compare ReShade Preset",
              .help = "Preview presets. Back restores your saved selection.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(start_comparison)})
        .row({.key = "reshade_edit", .label = "Edit ReShade Parameters",
              .help = "Tune shader parameters and techniques live. Shortcut is rebindable in Controls (default Shift+F2).",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(start_editor_from_menu),
              .verb = "Edit"})
        .row({.key = "reshade_user_pick", .label = "User preset file",
              .help = "Copy INI files to reshade/presets and FX and FXH files to reshade/shaders, then rescan.",
              .value = &user_pick, .lo = 0, .hi = 0, .preset_exempt = true, .shown = [] { return opts.reshade == reshade::user_preset; },
              .text = MENU_HOOK(filename), .on_change = MENU_HOOK(user_picked)})
        .row({.key = "reshade_rescan", .label = "Rescan ReShade presets",
              .help = "Refreshes the user preset list and reloads the selected file.",
              .kind = menu::Kind::Action,
              .shown = [] { return opts.reshade == reshade::user_preset; }, .on_activate = MENU_HOOK(scan_presets)})
        .row({.key = "@Per-area ReShade presets", .label = "Per-area ReShade presets",
              .help = "Assign ReShade presets per game area using reshade/areas.ini.",
              .kind = menu::Kind::Page,
              .opens = "reshade_areas"});

    menu::page("reshade_areas")
        .row({.key = "reshade_per_area", .label = "Enable per-area presets",
              .help = "Switch presets automatically by area using reshade/areas.ini. Unassigned areas use the global preset.",
              .kind = menu::Kind::Toggle, .value = &opts.reshade_per_area, .preset_exempt = true,
              .on_change = MENU_HOOK(per_area_changed)}, menu::order(10))
        .row({.key = "reshade_area_exact", .label = "Separate by age and state",
              .help = "Save separate presets for child, adult, and alternate map variants instead of sharing one preset per area.",
              .kind = menu::Kind::Toggle, .value = &opts.reshade_area_exact, .preset_exempt = true,
              .on_change = MENU_HOOK(area_exact_changed)}, menu::order(20))
        .row({.key = "@Assign preset to current area", .label = "Assign preset to current area",
              .help = "Binds the current preset to the active area, or clears its override if already assigned.",
              .kind = menu::Kind::Action,
              .locked = MENU_HOOK(area_bind_locked),
              .text = MENU_HOOK(area_bind_value),
              .hint = MENU_HOOK(area_bind_hint),
              .on_activate = MENU_HOOK(toggle_current_area_bind),
              .verb = "Assign"}, menu::order(30))
        .row({.key = "@Clear all area overrides", .label = "Clear all area overrides",
              .help = "Remove every saved per-area preset override from reshade/areas.ini.",
              .kind = menu::Kind::Action,
              .locked = MENU_HOOK(area_clear_all_locked),
              .text = MENU_HOOK(area_clear_all_value),
              .on_activate = MENU_HOOK(clear_all_area_binds),
              .verb = "Clear"}, menu::order(40));
}

}  // namespace mkwvk
