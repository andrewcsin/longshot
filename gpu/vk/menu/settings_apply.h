// (#2434 f) A module's settings applied from the game's snapshot (game/settings_abi.h), not from its rows: the game owns
// every setting, and a module reads the fields it acts on and runs its own effects when one is not what the renderer
// holds. A module registers its applier with MENU_SETTINGS(name, "key", ...): the keys are the fields it takes, which
// menu_settings_apply then leaves to it. Renderer code: a module's applier goes under #ifndef MENU_LAYOUT_ONLY.
#pragma once

#include "../../../game/game.h"   // (LsSettings, game/settings_abi.h)

#include <initializer_list>
#include <vector>

namespace mkwvk::menu {

/// A module's applier: now the game's snapshot, at_start the start's (a field that takes a restart is read from it).
/// Called on the menu's lock, after menu_init, at every snapshot.
using SettingsApply = void (*)(const LsSettings& now, const LsSettings& at_start);
struct SettingsApplier {
    const char* name;
    std::vector<const char*> keys;
    SettingsApply apply;
};
/// Registers an applier (MENU_SETTINGS does)
int add_settings_applier(const char* name, std::initializer_list<const char*> keys, SettingsApply apply);
/// Every registered applier, in registration order
const std::vector<SettingsApplier>& settings_appliers();
/// A key one applier takes
bool settings_applier_owns(const char* key);
/// The snapshot handed over before menu_init, the values this run started from; nullptr when there was none
const LsSettings* first_snapshot();

} // namespace mkwvk::menu

namespace mkwvk {
/// The renderer holds a value now (an output preview in trial, a module's lock, the environment): a snapshot leaves it,
/// and the next one tries again
bool menu_value_held(const int* value);
/// held set to v, kept in lo..hi, when it differs and the renderer does not hold it: true when it moved (run the effect)
inline bool take_setting(int& held, int v, int lo, int hi) {
    v = v < lo ? lo : v > hi ? hi : v;
    if (held == v || menu_value_held(&held)) return false;
    held = v;
    return true;
}
} // namespace mkwvk

/// MENU_SETTINGS(name, "key", ...) { ... now.field ... }: a module's applier
#define MENU_SETTINGS(name, ...)                                                                                             \
    static void menu_settings_##name(const LsSettings&, const LsSettings&);                                                  \
    [[maybe_unused]] static const int menu_settings_registered_##name =                                                     \
        ::mkwvk::menu::add_settings_applier(#name, {__VA_ARGS__}, menu_settings_##name);                                     \
    static void menu_settings_##name([[maybe_unused]] const LsSettings& now, [[maybe_unused]] const LsSettings& at_start)
