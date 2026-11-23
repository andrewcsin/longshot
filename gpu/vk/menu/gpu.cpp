// The Insert menu's GPU and memory section (#1633): the Graphics tab's last, the rows to change when something is wrong
// or on a card short of memory. GPU device, the graphics card the game runs on: vk_main.cpp pick_device counts the cards
// (gpu_device_names) and vk_menu.cpp menu_set_gpu_count sets the row's top to them and finds the card the options file saved
// (gpu_device_id=, gpu_choice.h). The card names ask the renderer: fenced from a layout-only build (MENU_LAYOUT_ONLY, MENU_HOOK:
// menu_module.h). On the Debug tab's Developer section, two of the same kind: Robust buffers (bounds-checked reads) and
// ASTC as RGBA8 (an AMD texture workaround that takes far more video memory; RX_VK_ASTC_RGBA8 holds it for the run).
#include "menu_module.h"

#include "load_default.h"   // (the Shader loading row: start_allowed, the RAM Before the title needs)
#ifndef MENU_LAYOUT_ONLY
#include "vk_internal.h"   // (gpu_device_names: vk_main.cpp pick_device)
#endif

#include <cstdio>
#include <string>

namespace mkwvk {

namespace {
const char* tx_robust(int v) {
    static const char* t[] = {"Auto", "Off", "On"};
    return (unsigned)v < 3 ? t[v] : t[0];
}
MODULE_HINTS(hn_robust, 0, "On, on every card.", "Can be faster on some NVIDIA cards.", "Always on.")
/// (the ASTC as RGBA8 row's line while RX_VK_ASTC_RGBA8 holds it: the old readme's way, still in some longshot_env.txt files)
const char* hn_astc_rgba8(int, int variant) {
    return variant <= 0 && getenv("RX_VK_ASTC_RGBA8") ? "Set by RX_VK_ASTC_RGBA8 (longshot_env.txt or the environment): remove that line to choose here."
                                       : nullptr;
}
#ifndef MENU_LAYOUT_ONLY
const char* tx_gpu(int v) {
    static char buf[300];
    const int idx = v - 1;
    if (v <= 0) snprintf(buf, sizeof buf, "Auto");
    else if (idx < (int)gpu_device_names.size()) snprintf(buf, sizeof buf, "%d: %s", idx, gpu_device_names[idx].c_str());
    else snprintf(buf, sizeof buf, "%d: Device %d", idx, idx);
    // (the whole name shows: the selected row slides through it, see marquee_pos)
    return buf;
}
#endif
MODULE_HINTS(hn_gpu, 0, "The best dedicated GPU.")
// The Shader loading row (opts.shader_loading, vk_programs.cpp programs_load_decide): When needed (the game's default, its safety
// net included) or Before the title (start, from 32 GB of RAM: load_default.h start_allowed, and only where the shader
// preparation runs, which start loads the programs in: load_default.h asked). RX_VK_LOAD holds it for the run
#ifndef MENU_LAYOUT_ONLY
bool shader_start_allowed() { return load_default::start_allowed(dev.facts.ram); }   // (the RAM read at the device's start)
bool shader_start_prepared() { return precompile_wanted(); }
#else
bool shader_start_allowed() { return true; }
bool shader_start_prepared() { return true; }
#endif
// (where Before the title cannot apply, the row shows what does, When needed; a saved Before the title is kept in
// longshot_options.ini as the player's choice, for a PC where it can: an options file copied from a bigger PC)
#ifndef MENU_LAYOUT_ONLY   // (MENU_HOOK drops it there, as tx_gpu)
const char* tx_shader_loading(int v) {
    if (getenv("RX_VK_LOAD")) return v == 1 ? "Before the title" : "When needed";
    return v == 1 && shader_start_allowed() && shader_start_prepared() ? "Before the title" : "When needed";
}
#endif
const char* hn_shader_loading(int v, int variant) {
    static const char* const t[] = {
        ("Each one when the game first makes it, from the shader cache: the least memory. Where that is slow (some AMD cards, a CPU "
         "with few cores, a hard drive) an enemy or an effect seen for the first time can stutter, and where play waits too long for "
         "them, the game loads them before the title from the next start by itself."),
        ("Only for PCs with 32 GB of RAM or more. Every program the shader lists name is loaded before the title: a longer start "
         "and much more memory (about 10 GB more RAM and 1 GB more video memory, measured on an RTX 4070 SUPER). A program the "
         "lists do not name yet can still be loaded the first time the game makes it."),
        "Set by RX_VK_LOAD (longshot_env.txt or the environment): remove that line to choose here.",
        "Before the title is only for PCs with 32 GB of RAM or more: this PC loads them when the game makes them.",
        ("Before the title loads the programs in the shader preparation at the start, which is off here (RX_VK_PRECOMPILE=0, or a "
         "build that is not a release): they are loaded when the game makes them.")};
    if (variant >= 0) return variant < 5 ? t[variant] : nullptr;
    if (getenv("RX_VK_LOAD")) return t[2];
    if (!shader_start_allowed()) return t[3];
    if (!shader_start_prepared()) return t[4];
    return t[v == 1 ? 1 : 0];
}
} // namespace

MENU_MODULE(gpu) {
    menu::tab("graphics")
        .heading("gpu", "GPU and memory", menu::after("detail"))
        .row({.key = "gpu_device",
              .label = "GPU device",
              .help = "Which graphics card the game runs on. Applies after a restart.",
              .value = &opts.gpu_device,
              .lo = 0, .hi = 8,
              .restart = true,
              .preset_exempt = true,
              .text = MENU_HOOK([](int v) { return std::string(tx_gpu(v)); }),
              .hint = hn_gpu})
        .row({.key = "shader_loading",
              .label = "Shader loading",
              .help = "When the game's shader programs are loaded: in play, as the game makes them, or the listed ones before the "
                      "title. Before the title is only for PCs with 32 GB of RAM or more. Applies after a restart.",
              .value = &opts.shader_loading,
              .lo = 0, .hi = 1,
              .choices = {"When needed", "Before the title"},
              .restart = true,
              .preset_exempt = true,
              .locked = []() -> const char* {   // (why: RX_VK_LOAD holds it, under 32 GB of RAM, or no shader preparation)
                      if (getenv("RX_VK_LOAD")) return hn_shader_loading(0, -1);
                      return shader_start_allowed() && shader_start_prepared() ? nullptr : hn_shader_loading(1, -1);
                  },
              .text = MENU_HOOK([](int v) { return std::string(tx_shader_loading(v)); }),
              .hint = hn_shader_loading});
    menu::tab("debug")
        .row({.key = "robust_buffers",
              .label = "Robust buffers",
              .help = "Bounds-checked buffer reads: a read past a buffer's end is dropped instead of stopping the GPU. Applies after a "
                      "restart.",
              .value = &opts.robust,
              .lo = 0, .hi = 2,
              .restart = true,
              .preset_exempt = true,
              .text = [](int v) { return std::string(tx_robust(v)); },
              .hint = hn_robust}, menu::after("save_pipeline_list").order(50))
        .row({.key = "astc_as_rgba8",
              .label = "ASTC as RGBA8",
              .help = "Big ASTC textures kept as decoded RGBA8 instead of re-encoded to BC3: a workaround for texture artifacts seen on some AMD "
                      "cards (issues 57 and 1006). Takes far more video memory. Applies after restart.",
              .kind = menu::Kind::Toggle,
              .value = &opts.astc_rgba8,
              .lo = 0, .hi = 1,
              .restart = true,
              .preset_exempt = true,
              .locked = []() -> const char* {   // (why: its line while the switch holds it, hn_astc_rgba8)
                      return getenv("RX_VK_ASTC_RGBA8") ? hn_astc_rgba8(0, -1) : nullptr;
                  },
              .hint = hn_astc_rgba8}, menu::after("save_pipeline_list").order(70));
}

} // namespace mkwvk
