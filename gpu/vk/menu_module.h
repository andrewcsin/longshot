// What a module of gpu/vk/settings/ includes (#1633, #2434): the options it acts on (vk_menu.h's Options, opts) and what it
// asks the renderer. A module is one feature's part of the renderer: its applier (MENU_SETTINGS, settings/settings_apply.h:
// an effect run when the game's snapshot moves a value, or a value the renderer holds), its buttons (MENU_PRESS), its
// locks (MENU_LOCK) and the capabilities it reports. It reads the game's settings where it uses them (settings_now).
// The settings themselves are the game's (game/mods/*/mod.toml), drawn by the menu system mod.
#pragma once

#include "vk_menu.h"

#include <algorithm>   // (what a module's texts and hints commonly use)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>

#include "settings/fmt_text.h"   // (a text from a format: fmt_text)


namespace mkwvk {

// ---- what modules ask the renderer: vk_menu.cpp defines these; tests/menu_model_fixture.py stands in for them ----
const char* menu_dlss_why_text(int why);   // (why NVIDIA DLSS does not run here, for DLSS's DlssWhy: the Upscaler's and DLSS FG's lines)
int upscaler();   // (the upscaler that runs now, upscaler_rows.h's: what the Upscaler row shows)
bool upscaler_waits();   // (the Upscaler row's value waits for the restart: vk_temporal.h temporal_row runs another)
int upscaler_row();   // (what the Upscaler row shows and steps from: upscaler(), or the value that waits for the restart)
unsigned upscalers_available();   // (one bit per upscaler that runs here: upscaler_rows.h bit)
bool dlss5_offered();   // (DLSS 5 can run here: NVIDIA's nvngx_dlssnr.dll found, an NVIDIA GPU, a build with DLSS)
bool dlss5_model_offered();   // (the DLSS 5 model row shows: an RTX 50 with both files, NVIDIA's and the FP16 one)
void bug_report_save();   // (the Bug report: gathered from the whole menu, written on a thread: vk_bug_report.h)
const char* menu_version();   // (this build's version: builder/crates/build-compile gives it to gpu/vk/vk_version.cpp alone)
void menu_redraw();   // (the menu drawn again at its next frame: a list it shows changed)
namespace i18n {   // (vk_menu_i18n.h: the languages the language rows choose between)
int lang_count();
const char* lang_name(int index);
int game_lang_count();
const char* game_lang_name(int index);
} // namespace i18n
// ---- end of what modules ask the renderer ----

} // namespace mkwvk
