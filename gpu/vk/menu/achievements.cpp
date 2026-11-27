// The Insert menu's Achievements rows and page (game/achievements.c, gpu/vk/vk_achievements.cpp).
#include "menu_module.h"

#include <string>

namespace mkwvk {

namespace {
const char* tx_ach_corner(int v) {
    static const char* const t[] = {"Top right", "Top left", "Bottom right", "Bottom left"};
    return v >= 0 && v <= 3 ? t[v] : t[0];
}
} // namespace

MENU_MODULE(achievements) {
    menu::tab("gameplay")
        .row({.key = "@Achievements",
              .label = "Achievements",
              .help = "View your unlocked achievements, progress and completion stats.",
              .kind = menu::Kind::Page,
              .opens = "achievements",
              .hint = MENU_HOOK([](int, int variant) -> const char* {
                  return variant <= 0 ? menu_achievements_summary_text() : nullptr;
              })},
             menu::before("bug_report").order(650))
        .row({.key = "achievements_toast",
              .label = "Achievement notifications",
              .help = "Show an on-screen notification when you unlock an achievement.",
              .kind = menu::Kind::Toggle,
              .value = &opts.achievements_toast,
              .lo = 0, .hi = 1,
              .preset_exempt = true},
             menu::before("bug_report").order(660))
        .row({.key = "achievements_corner",
              .label = "Achievement notification position",
              .help = "The corner where achievement unlock notifications appear.",
              .value = &opts.achievements_corner,
              .lo = 0, .hi = 3,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_ach_corner(v)); }},
             menu::before("bug_report").order(670))
        .row({.key = "achievements_screenshot",
              .label = "Achievement screenshots",
              .help = "Automatically save a PNG screenshot in the screenshots folder whenever an achievement unlocks.",
              .kind = menu::Kind::Toggle,
              .value = &opts.achievements_screenshot,
              .lo = 0, .hi = 1,
              .preset_exempt = true},
             menu::before("bug_report").order(680))
        .row({.key = "achievements_reset",
              .label = "Reset achievements",
              .help = "Clears all unlocked achievements and progress in longshot_achievements.json. Press Enter or A twice to reset. Esc or B cancels.",
              .kind = menu::Kind::Action,
              .on_activate = MENU_HOOK(menu_achievements_reset),
              .confirm = true},
             menu::before("bug_report").order(690));
}

} // namespace mkwvk
