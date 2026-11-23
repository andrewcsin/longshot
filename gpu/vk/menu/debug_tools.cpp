// The Insert menu's Debug tab's own rows (#1633): the Debug tools' switch (turning it on asks first: vk_menu.cpp set_row's
// debug warning), Autosave (works with the tools off) and Damage taken (with the tools on: row_shown). The tools themselves,
// the panel's rows drawn and pressed by the ImGui menu's own code (cheat_press, draw_debug_rows), stay vk_menu.cpp's custom
// section until the panels' rework.
//
// Debug tools and Damage taken are system mods' settings now (the cheats mod's and the damage mod's: game/mods/cheats,
// game/mods/damage), kept and saved by the game side: these rows show the game's value (sync) and set it (on_change), and
// are not saved by the menu (unsaved). The Debug tools' row keeps its value in opts.debug_tools too, which the panel's
// rows read (cheats_on).
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
int damage_taken = 1;   // (the damage mod's Damage taken as the panel shows it: 0 Half, 1 Normal, 2 Double, 3 Quadruple)
const char* tx_damage_taken(int v) {
    static const char* const names[] = {"Half", "Normal", "Double", "Quadruple"};
    return names[v >= 0 && v < 4 ? v : 1];
}
#ifndef MENU_LAYOUT_ONLY
/// A game setting's value for a row (its own while the game side has none)
int game_value(const char* key, int otherwise) {
    int v = otherwise;
    menu_game_setting(key, &v);
    return v;
}
#endif
} // namespace

const int* menu_damage_taken_row() { return &damage_taken; }

MENU_MODULE(debug_tools) {
    menu::tab("debug")
        .row({.key = "debug_tools",
              .label = "Debug tools",
              .help = "Testing tools: no-clip flight, a free camera, teleport, Link's age, the inventory, the clock, heart protection and "
                      "movement speed. Off puts flight, the free camera and heart protection away and Link back to his own speed and damage.",
              .kind = menu::Kind::Toggle,
              .value = &opts.debug_tools,
              .lo = 0, .hi = 1,
              .preset_exempt = true,
              .on_change = MENU_HOOK([](int v) { menu_game_set("debug_tools", v); }),
              .unsaved = true,
              .sync = MENU_HOOK([] { return game_value("debug_tools", opts.debug_tools); })}, menu::first())
        .row({.key = "autosave:",
              .label = "Autosave:",
              .help = "Works with Debug tools off. Turning it off skips supported autosaves. You can still save manually.",
              .kind = menu::Kind::Toggle,
              .value = &opts.transition_autosave,
              .lo = 0, .hi = 1,
              .preset_exempt = true}, menu::after("@Heart protection").order(10))   // (where the table had it: the tools' panel lays them out)
        .row({.key = "damage_taken",
              .label = "Damage taken",
              .help = "How much health Link loses from a hit. Normal is unchanged. Half rounds up to the next quarter heart. "
                      "Changes apply at once; healing is unchanged. Heart protection takes priority. Debug tools Off makes it Normal "
                      "until they are on again.",
              .value = &damage_taken,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_damage_taken(v)); },
              .on_change = MENU_HOOK([](int v) { menu_game_set("damage_taken", v); }),
              .unsaved = true,
              .sync = MENU_HOOK([] { return game_value("damage_taken", damage_taken); })}, menu::after("@Heart protection").order(20));
}

} // namespace mkwvk
