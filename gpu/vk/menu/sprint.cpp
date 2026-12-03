// Sprint's controls (thegrandao's #196): the Sprint row is the sprint-walk system mod's setting now (game/mods/sprint-walk),
// and turning it on gives Sprint Shift and the left stick's press, where they are still
// the defaults'; off puts them back (its applier, MENU_SETTINGS(sprint), calls apply_sprint_layout when the game's snapshot moves it). Sprint's
// own controls are the Controls page's Sprint line (vk_menu.cpp's grid, pad_sprint and key_sprint in the options file).
#include "menu_module.h"

#include "menu/sprint.h"

#include "menu/bindings.h"   // (can_bind)
#include "vk_internal.h"     // (host: the bindings, hos_bind)
#include "menu/settings_apply.h"

#include <string>

namespace mkwvk {

/// The Sprint row turned on: Sprint gets Shift and the left stick's press where they are still the defaults' (Shift on B,
/// which moves to V when no control has V; the press on LS, which keeps its other input), and only when Sprint has none of
/// its own. Off: those go back to B and LS. A control the player rebound is left as it is. The host does it in one call
/// (MkwVkHost.sprint_layout, host/nn_hid.c hos_sprint_layout), Sprint and its bindings published together
void apply_sprint_layout(bool on) {
    if (!can_bind() || !host->sprint_layout) return;
    host->sprint_layout(on ? 1 : 0);
    if (!on) binds_moved();   // (the game reads the moved bindings' lines back)
}

// (#2434: Sprint from the game's snapshot, wherever it was changed (the menu, LONGSHOT_SET, the control bridge): its
// controls follow it. The value the run started from (the start's snapshot) moves nothing: the file's bindings already
// follow it)
MENU_SETTINGS(sprint, "sprint") {
    static int held = -1;
    if (held < 0) held = at_start.sprint != 0;
    const int on = now.sprint != 0;
    if (on == held) return;
    held = on;
    apply_sprint_layout(on != 0);
}

} // namespace mkwvk
