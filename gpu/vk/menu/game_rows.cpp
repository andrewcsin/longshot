// The game's settings in the Insert menu (game/game.h GameSettingRow, game_setting_*): every setting a system mod declares
// (Field of view, Text speed and size, Skip title screen, Sprint, Walk, the HUD's layout, the CRT filter, Colour vision,
// Shadow resolution ...), laid out by the Game settings system mod (game/mods/game-settings: tab, section, after/before,
// order). This module adds each to the menu in place, as any module's rows, by its key; the game side keeps its value and
// its line of longshot_options.ini (game_options_*), so the rows are unsaved here: a row reads the game's value before it is
// drawn (sync) and sets it as the player does (on_change). The renderer's module reaches the game side only through MkwVkHost
// (vk_api.h, version 49).
//
// Also this file: the rest of the renderer's way to the game side (the options file's game lines, the Debug tab's actions, the
// post-process passes the game asks for), vk_menu.h's "the game side".
//
// The rows are what the game side lists when the menu is built (once, at its first use). Built for its layout alone
// (MENU_LAYOUT_ONLY: tests/menu_model_fixture.py), with no game side, the module describes nothing.
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include <atomic>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

#include "menu/sprint.h"   // (apply_sprint_layout: Sprint's controls follow the Sprint setting)
#include "vk_internal.h"   // (host, logf)
#endif

namespace mkwvk {

#ifndef MENU_LAYOUT_ONLY
extern std::atomic<bool> present_native_pq;   // (vk_replay.cpp: the presented picture is Native HDR)
namespace {
/// The game side's table, or nullptr while there is none
const MkwVkHost* game_side() { return host && host->game_setting_count && host->game_setting_row ? host : nullptr; }

/// The game's row of this key now, nullptr for none
const GameSettingRow* row_now(const char* key) {
    const MkwVkHost* g = game_side();
    if (!g || !key) return nullptr;
    const int n = g->game_setting_count();
    // (asked each present for a few keys: the place last found is tried first, then the whole list)
    static thread_local int last = 0;
    if (last < n)
        if (const GameSettingRow* r = g->game_setting_row(last); r && r->key && !strcmp(r->key, key)) return r;
    for (int i = 0; i < n; i++)
        if (const GameSettingRow* r = g->game_setting_row(i); r && r->key && !strcmp(r->key, key)) return last = i, r;
    return nullptr;
}

/// The game's rows the renderer draws itself, not this module: the Debug tab's panel (vk_menu.cpp draw_debug_rows) lays out
/// the cheats system mod's rows and Damage taken with its own actions, by their values here (menu_game_setting)
bool drawn_by_the_renderer(const char* key) {
    static const char* const keys[] = {"debug_tools", "heart_protection", "no-clip_flight", "free_camera", "movement_speed",
                                       "damage_taken"};
    for (const char* k : keys)
        if (!strcmp(k, key)) return true;
    return false;
}

/// What the renderer does when a game setting changes in the menu (not the setting itself: the game side's): Sprint's
/// controls laid out for it (gpu/vk/menu/sprint.cpp)
void renderer_follows(const char* key, int v) {
    if (!strcmp(key, "sprint")) apply_sprint_layout(v != 0);
}

/// One row's own copies of the game's texts (the menu keeps pointers to them for the run), and its value as the menu holds it
struct Kept {
    std::string key, label, help, tab, heading, after, before;
    std::vector<std::string> choices;
    int value = 0;
};
std::deque<Kept> kept;   // (a deque: what was handed out stays where it is)

menu::Kind kind_of(int kind) {
    switch (kind) {
    case GAME_SETTING_TOGGLE: return menu::Kind::Toggle;
    case GAME_SETTING_SLIDER: return menu::Kind::Slider;
    case GAME_SETTING_BUTTON: return menu::Kind::Action;
    default: return menu::Kind::Choice;
    }
}
} // namespace

bool menu_game_setting(const char* key, int* out) {
    const MkwVkHost* g = game_side();
    if (!g || !row_now(key)) return false;
    *out = g->game_setting_get(key);
    return true;
}

bool menu_game_row_values(const int* value, int* now, int* fallback) {
    const MkwVkHost* g = game_side();
    if (!g || !value) return false;
    for (const Kept& k : kept) {
        if (&k.value != value) continue;
        const GameSettingRow* r = row_now(k.key.c_str());
        if (!r) return false;
        *now = g->game_setting_get(k.key.c_str());
        *fallback = r->default_value;
        return true;
    }
    return false;
}

void menu_game_set(const char* key, int value) {
    if (const MkwVkHost* g = game_side(); g && g->game_setting_set) g->game_setting_set(key, value);
}

int menu_game_action(int code) { return host && host->game_cheat_action ? host->game_cheat_action(code) : 0; }

void menu_game_options_load(const char* key, const char* value) {
    if (host && host->game_options_load) host->game_options_load(key, value);
}
bool menu_game_options_has(const char* key) { return host && host->game_options_has && host->game_options_has(key) != 0; }
const char* menu_game_options_key(int i) { return host && host->game_options_key ? host->game_options_key(i) : nullptr; }
std::string menu_game_options_value(const char* key) {
    char v[4096] = {};
    if (host && host->game_options_value) host->game_options_value(key, v, sizeof v);
    return v;
}

GamePasses menu_game_passes() {
    GamePasses p;
    const GamePassList* list = host && host->game_post_passes ? host->game_post_passes() : nullptr;
    for (uint32_t i = 0; list && list->passes && i < list->count; i++) {
        const GamePass& pass = list->passes[i];
        if (!pass.enabled) continue;
        if (pass.kind == GAME_PASS_CRT) {
            p.crt_filter = std::clamp((int)pass.params[0], 0, 4);
            p.crt_lines = std::clamp((int)pass.params[1], 0, 2);
        } else if (pass.kind == GAME_PASS_COLOUR_VISION) {
            p.colour_vision = std::clamp((int)pass.params[0], 0, 3);
        }
    }
    return p;
}

int menu_colour_vision_mode() { return menu_game_passes().colour_vision; }
#endif

MENU_MODULE(game) {
#ifndef MENU_LAYOUT_ONLY
    const MkwVkHost* g = game_side();
    if (!g) return;
    const int n = g->game_setting_count();
    if (!n) logf("menu: the game side lists no settings yet: the Insert menu has none of the game's rows this run");
    // (the sections the game's rows need that no renderer module makes: game/mods/game-settings HEADINGS)
    bool accessibility = false;
    for (int i = 0; i < n; i++)
        if (const GameSettingRow* r = g->game_setting_row(i); r && r->heading && !strcmp(r->heading, "accessibility"))
            accessibility = true;
    if (accessibility) menu::tab("graphics").heading("accessibility", "Accessibility", menu::after("hdr"));
    for (int i = 0; i < n; i++) {
        const GameSettingRow* r = g->game_setting_row(i);
        if (!r || !r->key || !r->tab || drawn_by_the_renderer(r->key)) continue;
        if (r->kind != GAME_SETTING_TOGGLE && r->kind != GAME_SETTING_SLIDER && r->kind != GAME_SETTING_CHOICE &&
            r->kind != GAME_SETTING_BUTTON) {
            logf("menu: %s: a game setting of a kind the Insert menu doesn't draw (text, key, heading): left out", r->key);
            continue;
        }
        Kept& k = kept.emplace_back();
        k.key = r->key, k.label = r->label ? r->label : r->key, k.help = r->help ? r->help : "";
        k.tab = r->tab, k.heading = r->heading ? r->heading : "";
        k.after = r->after ? r->after : "", k.before = r->before ? r->before : "";
        for (int c = 0; r->choices && c < r->nchoices; c++) k.choices.emplace_back(r->choices[c] ? r->choices[c] : "");
        const char* key = k.key.c_str();
        menu::Setting s;
        s.key = key;
        s.label = k.label.c_str();
        s.help = k.help.c_str();
        s.kind = kind_of(r->kind);
        s.value = r->kind == GAME_SETTING_BUTTON ? nullptr : &k.value;
        s.lo = r->kind == GAME_SETTING_TOGGLE ? 0 : r->lo;
        s.hi = r->kind == GAME_SETTING_TOGGLE ? 1 : r->hi;
        s.step = r->step > 0 ? r->step : 1;
        for (const std::string& c : k.choices) s.choices.push_back(c.c_str());
        s.restart = r->restart != 0;
        s.preset_exempt = r->preset_exempt != 0;
        s.unsaved = true;   // (the game side writes its line: game_options_*)
        s.shown = [key] {
            const GameSettingRow* now = row_now(key);
            return now && now->shown;
        };
        if (r->kind == GAME_SETTING_BUTTON) {
            s.on_activate = [key] { menu_game_set(key, 1); };
        } else {
            k.value = g->game_setting_get(key);
            s.sync = [key] {
                const MkwVkHost* side = game_side();
                return side ? side->game_setting_get(key) : 0;
            };
            s.on_change = [key](int v) {
                menu_game_set(key, v);
                renderer_follows(key, v);
            };
        }
        if (r->kind == GAME_SETTING_SLIDER || (r->kind == GAME_SETTING_CHOICE && k.choices.empty())) {
            s.text = [key](int v) {
                char t[256] = {};
                if (const MkwVkHost* side = game_side(); side && side->game_setting_text) side->game_setting_text(key, v, t, sizeof t);
                return std::string(t);
            };
        }
        s.hint = [key](int v, int variant) -> const char* {
            if (variant > 0) return nullptr;   // (one line a value: its own)
            // (the renderer's own state the game side cannot see: a CRT filter is bypassed while the game presents
            // Native HDR, as gpu/vk/menu/crt.cpp's hint said)
            if (!strcmp(key, "crt_filter") && v > 0 && present_native_pq.load(std::memory_order_relaxed))
                return "Bypassed: the game is presenting Native HDR (PQ). The saved CRT choice is kept; SDR and Expanded HDR "
                       "can use it.";
            const MkwVkHost* side = game_side();
            if (!side || !side->game_setting_hint) return nullptr;
            // (a few at once, each thread its own: the menu's drawing and the control bridge's thread both ask)
            static thread_local std::string said[4];
            static thread_local int next;
            char t[512] = {};
            side->game_setting_hint(key, v, t, sizeof t);
            if (!t[0]) return nullptr;
            std::string& out = said[next++ & 3];
            out = t;
            return out.c_str();
        };
        const menu::Place p = !k.after.empty()    ? menu::after(k.after.c_str())
                              : !k.before.empty() ? menu::before(k.before.c_str())
                                                  : menu::Place{};
        menu::PageBuilder b = menu::tab(k.tab.c_str());
        if (!k.heading.empty()) b.section(k.heading.c_str());
        b.row(std::move(s), p.order(r->order));
    }
#endif
}

} // namespace mkwvk
