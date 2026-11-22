// (longshot, MkwVkHost version 46) The Mods tab's view of the host's published snapshot (gpu/vk/modpage.h
// MkwVkModsSnapshot): the tab reads its rows from the snapshot the frame took, never the host's live ones, which the game's
// thread rewrites on a reload; an edit names the mod by its row's id. gpu/vk/mods_view.cpp.
#pragma once

#include "vk_api.h"

// A version 46 host's table, as the renderer keeps it: its index calls of the Mods tab (mod_info, mod_edit, mod_code,
// mod_build, mod_page, mod_setting, mod_setting_set, mod_permission, mod_permission_set, mod_live, mod_dependents,
// mod_restart), the restart question (mods_changed) and the permission prompt (mod_prompt, mod_prompt_answer) answered from
// the snapshot instead, the edits sent by id (mod_edit_id ...). An older host: as it is
void mods_view_install(MkwVkHost* h);
// The frame begins (before menu_tick): the newest snapshot taken, the one held before given back. The menu's thread
void mods_view_frame();
