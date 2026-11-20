#include "menu_module.h"
#include "reshade/fx_builtin.h"

#ifndef MENU_LAYOUT_ONLY
#include "reshade/fx_runtime.h"
#endif

namespace mkwvk {
namespace {

int user_pick = 0;

std::vector<const char*> preset_choices() {
    std::vector<const char*> choices{"Off", "Warm", "Cool", "User"};
    for (const auto& preset : reshade::clarity_presets) choices.push_back(preset.name);
    choices.push_back("HDR Vibrance");
    choices.push_back("Depth View");
    choices.push_back("Depth Haze");
    return choices;
}

#ifndef MENU_LAYOUT_ONLY
std::vector<std::string> user_names;

void scan_presets() {
    user_names = reshade::user_presets();
    const auto current = std::ranges::find(user_names, reshade::user_selection());
    user_pick = current == user_names.end() ? 0 : static_cast<int>(current - user_names.begin()) + 1;
    menu_row_top(&user_pick, static_cast<int>(user_names.size()));
    if (opts.reshade == reshade::user_preset) reshade::select(reshade::user_preset);
}

void user_picked(int choice) {
    if (choice > 0 && static_cast<size_t>(choice) <= user_names.size()) {
        reshade::select_user(user_names[choice - 1]);
        if (opts.reshade == reshade::user_preset) reshade::select(reshade::user_preset);
    }
}

std::string filename(int choice) {
    return choice > 0 && static_cast<size_t>(choice) <= user_names.size() ? user_names[choice - 1] : "Choose a preset";
}

const char* preset_hint(int v, int variant) {
    static thread_local std::string hint;
    if (!v || variant >= 0) return nullptr;
    hint = reshade::status();
    return hint.empty() ? nullptr : hint.c_str();
}
#endif

}  // namespace

MENU_MODULE(reshade) {
    menu::tab("graphics")
        .heading("post_processing", "Post-processing", menu::before("detail"))
        .row({.key = "reshade_preset", .label = "ReShade preset",
              .help = "Apply a ReShade FX preset to the gameplay scene before the HUD.",
              .value = &opts.reshade, .lo = 0, .hi = reshade::last_builtin_preset, .choices = preset_choices(),
              .preset_exempt = true, .hint = MENU_HOOK(preset_hint), .on_change = MENU_HOOK(reshade::select)})
        .row({.key = "reshade_user_pick", .label = "User preset file",
              .help = "Copy INI presets into reshade/presets, their FX and FXH files into reshade/shaders, then rescan.",
              .value = &user_pick, .lo = 0, .hi = 0, .preset_exempt = true, .shown = [] { return opts.reshade == reshade::user_preset; },
              .text = MENU_HOOK(filename), .on_change = MENU_HOOK(user_picked)})
        .row({.key = "reshade_rescan", .label = "Rescan ReShade presets", .kind = menu::Kind::Action,
              .shown = [] { return opts.reshade == reshade::user_preset; }, .on_activate = MENU_HOOK(scan_presets)});
}

}  // namespace mkwvk
