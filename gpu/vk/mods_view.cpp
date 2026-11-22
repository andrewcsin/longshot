// (longshot, MkwVkHost version 46) The Mods tab's rows from the host's published snapshot: mods_view.h.
//
// The host builds the snapshot on the game's thread (host/mods.c) and the renderer takes the newest at the start of each
// frame (mods_view_frame, before menu_tick): every row, string and array the tab reads in that frame is the snapshot's,
// unchanged while it is held, and given back to the host only when a newer one is taken. The tab's index calls (gpu/vk/
// vk_menu.cpp's host->mod_info ...) are answered here from it, by the row's place in the list the frame shows.
//
// An edit is sent by the row's id and made on the game's thread later. Until a snapshot built after it comes (its
// MkwVkModsSnapshot.edits counts it), the switches and the moves the tab sent are shown here as sent, so the line the
// player moves or switches answers at once and the next press names the right mod; the host's snapshot then has the last
// word (a move above a system mod, a required mod's Off: refused there, and the row comes back).
//
// The restart question's answer (mods_changed) and the permission prompt waiting (mod_prompt) are the snapshot's too, so
// the menu's thread reads nothing of the host's live state; a prompt answered here is not shown again while the
// snapshot that carried it is held. The take says whether the tab read rows since the last one: the host builds a
// snapshot every quarter second only while it does (the tab open), and otherwise only when something changed.
#ifndef _Static_assert
#define _Static_assert static_assert   // (gpu/render/rx_nvn.h is C; a C++ compiler may not take its keyword)
#endif
#include "mods_view.h"

#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

// (the host's own: the snapshot and the edits by id)
const MkwVkModsSnapshot* (*take)(int reading);
void (*prompt_answer)(uint32_t serial, int allow);
void (*edit_id)(const char* id, int op);
void (*setting_set_id)(const char* id, const char* setting, const char* json);
void (*permission_set_id)(const char* id, const char* permission, int on);
void (*restart_id)(const char* id);

const MkwVkModsSnapshot* snap;   // the frame's (the menu's thread)
bool read_rows;                  // the tab read a row of snap since the last take
uint32_t answered;               // the prompt answered here: not shown again from a snapshot built before the host had it
struct Sent {
    uint64_t seq;
    int op;
    std::string id;
};
std::vector<Sent> sent;          // the switches and moves sent, not in snap yet
uint64_t edits_sent;             // every edit sent (the host counts each in MkwVkModsSnapshot.edits)
std::vector<int> order;          // the list as the tab shows it: each place's row in snap
std::vector<int> on, accepted;   // each place's switch, and its code's warning accepted since

void view() {
    order.clear(), on.clear(), accepted.clear();
    if (!snap) return;
    std::vector<Sent> still;
    for (Sent& s : sent)
        if (s.seq > snap->edits) still.push_back(std::move(s));
    sent = std::move(still);
    for (int i = 0; i < snap->count; i++) order.push_back(i), on.push_back(snap->rows[i].enabled), accepted.push_back(0);
    for (const Sent& s : sent) {
        int j = 0;
        while (j < (int)order.size() && s.id != snap->rows[order[j]].id) j++;
        if (j == (int)order.size()) continue;   // (gone from the list since)
        if (s.op == 0 || s.op == 1) on[j] = s.op == 1 && snap->rows[order[j]].asks && !accepted[j] ? on[j] : s.op;
        else if (s.op == 4) on[j] = 1, accepted[j] = 1;
        else if (s.op == 2 && j > 0) std::swap(order[j], order[j - 1]), std::swap(on[j], on[j - 1]), std::swap(accepted[j], accepted[j - 1]);
        else if (s.op == 3 && j + 1 < (int)order.size())
            std::swap(order[j], order[j + 1]), std::swap(on[j], on[j + 1]), std::swap(accepted[j], accepted[j + 1]);
    }
}

const MkwVkModRow* row(int i) {
    if (!snap) mods_view_frame();   // (a call before the first frame's take)
    read_rows = true;
    return snap && i >= 0 && i < (int)order.size() ? &snap->rows[order[i]] : nullptr;
}

int v_mod_info(int i, const char** name, const char** detail, const char** note, int* enabled) {
    const MkwVkModRow* r = row(i);
    if (!r) return 0;
    *name = r->id, *detail = r->detail ? r->detail : "", *note = r->note ? r->note : "", *enabled = on[i];
    return 1;
}
void v_mod_edit(int i, int op) {
    const MkwVkModRow* r = row(i);
    if (!r || !r->id) return;
    edit_id(r->id, op);
    sent.push_back({++edits_sent, op, r->id});
    view();
}
int v_mod_code(int i, const char** warning) {
    const MkwVkModRow* r = row(i);
    *warning = r && r->warning ? r->warning : "";
    return r && r->asks && !accepted[i];
}
int v_mod_build(int i) {
    const MkwVkModRow* r = row(i);
    return r && r->build;
}
int v_mod_page(int i, MkwVkModPage* out) {
    const MkwVkModRow* r = row(i);
    if (!r || !r->has_page) return 0;
    *out = r->page;
    return 1;
}
int v_mod_setting(int i, int k, MkwVkModSetting* out) {
    const MkwVkModRow* r = row(i);
    if (r && k == MKWVK_MOD_SETTING_DEBUG_KEY) {
        if (!r->has_debug_key) return 0;
        *out = r->debug_key;
        return 1;
    }
    if (!r || !r->has_page || k < 0 || k >= r->nsettings || !r->settings[k].ok) return 0;
    *out = r->settings[k].s;
    return 1;
}
// (sent by the setting's id; 1: sent. Whether the value is one of the setting's is the host's to say, on the game's
// thread: a value it refuses is logged and leaves the setting as it was, which the next snapshot shows)
int v_mod_setting_set(int i, int k, const char* json) {
    const MkwVkModRow* r = row(i);
    const char* id = !r ? nullptr : k == MKWVK_MOD_SETTING_DEBUG_KEY ? (r->has_debug_key ? "$debugKey" : nullptr)
                     : r->has_page && k >= 0 && k < r->nsettings && r->settings[k].ok ? r->settings[k].s.id : nullptr;
    if (!id || !r->id || !json) return 0;
    setting_set_id(r->id, id, json);
    edits_sent++;
    return 1;
}
int v_mod_permission(int i, int k, MkwVkModPermission* out) {
    const MkwVkModRow* r = row(i);
    if (!r || !r->has_page || k < 0 || k >= r->npermissions || !r->permissions[k].ok) return 0;
    *out = r->permissions[k].p;
    return 1;
}
void v_mod_permission_set(int i, int k, int enable) {
    const MkwVkModRow* r = row(i);
    if (!r || !r->id || !r->has_page || k < 0 || k >= r->npermissions || !r->permissions[k].ok || !r->permissions[k].p.name)
        return;
    permission_set_id(r->id, r->permissions[k].p.name, enable);
    edits_sent++;
}
int v_mod_live(int i) {
    const MkwVkModRow* r = row(i);
    return r && r->live;
}
int v_mod_dependents(int i, const char** names) {
    const MkwVkModRow* r = row(i);
    *names = r && r->dependent_names ? r->dependent_names : "";
    return r ? r->dependents : 0;
}
int v_mod_restart(int i) {
    const MkwVkModRow* r = row(i);
    if (!r || !r->id) return 0;
    restart_id(r->id);
    edits_sent++;
    return 1;
}

uint64_t v_mods_changed() {
    if (!snap) mods_view_frame();
    return snap ? snap->changed : 0;
}
int v_mod_prompt(MkwVkModPrompt* out) {
    if (!snap) mods_view_frame();
    if (!snap || !snap->has_prompt || snap->prompt.serial == answered) return 0;
    *out = snap->prompt;
    return 1;
}
void v_mod_prompt_answer(uint32_t serial, int allow) {
    answered = serial;
    prompt_answer(serial, allow);
}

}   // namespace

void mods_view_install(MkwVkHost* h) {
    if (!h || h->version < 46 || !h->mods_snapshot || !h->mod_edit_id || !h->mod_setting_set_id || !h->mod_permission_set_id ||
        !h->mod_restart_id)
        return;
    take = h->mods_snapshot, edit_id = h->mod_edit_id, setting_set_id = h->mod_setting_set_id;
    permission_set_id = h->mod_permission_set_id, restart_id = h->mod_restart_id;
    snap = nullptr, sent.clear(), edits_sent = 0, read_rows = false, answered = 0, view();
    h->mod_info = v_mod_info, h->mod_edit = v_mod_edit, h->mod_code = v_mod_code, h->mod_build = v_mod_build;
    h->mod_page = v_mod_page, h->mod_setting = v_mod_setting, h->mod_setting_set = v_mod_setting_set;
    h->mod_permission = v_mod_permission, h->mod_permission_set = v_mod_permission_set;
    h->mod_live = v_mod_live, h->mod_dependents = v_mod_dependents, h->mod_restart = v_mod_restart;
    h->mods_changed = v_mods_changed;
    if (h->mod_prompt && h->mod_prompt_answer)   // (version 45's: the prompt from the snapshot, the answer the host's)
        prompt_answer = h->mod_prompt_answer, h->mod_prompt = v_mod_prompt, h->mod_prompt_answer = v_mod_prompt_answer;
}

void mods_view_frame() {
    if (!take) return;
    const bool reading = read_rows;
    read_rows = false;
    if (const MkwVkModsSnapshot* n = take(reading)) snap = n, view();   // (newer: the one held before is the host's again)
}
