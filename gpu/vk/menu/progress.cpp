// The Debug tools' Progress page (cheat 12, opened from the Debug tab like the Inventory): the story as a slider with a
// marker at each milestone (a dungeon done), and the game's saved flags by section, each set by hand. The game side is
// host/oot_progress.c (the flags read from the player's own RomFS, their values read and set on the game's thread); this
// file draws the page and takes its input, for vk_menu.cpp's page 6 (progress_page_draw, progress_page_input). What it
// asks of vk_menu.cpp (the banner, the column, the mouse's map) is menu_page.h's.
//
// The slider: Left and Right move it a step (a chapter's step), Page Up and Page Down to the previous or next marker, a click
// or a drag along the track (near a marker it takes the marker). Confirm applies it; back from where the story is asks a
// second confirm (going back undoes the dungeons passed: their flags, chests, items and rewards). Down goes to the list:
// Up and Down a flag, Q and E (or a click on a tab) another section, Confirm turns a Bool over, Left and Right step an Int or
// an Enum (a chapter's step).
//
// Every change is the game's data in memory only, as the game's own are until it saves: the page keeps a snapshot from the
// first change (host/oot_progress.h hos_progress_pending), and leaving with changes asks whether to keep them (Confirm: a
// save the player makes then keeps them) or put them back (Back: the game as it was). Until one or the other, the game's
// autosaves at a map change wait.
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "../menu_page.h"
#include "../vk_menu_hit.h"
#include "../vk_ui.h"
#include "../../../host/oot_progress.h"

#include <vector>

namespace mkwvk {

namespace {

// (the sections: the story's chapters, each milestone's flags and chests, the named flags of none)
enum { kSectionStory = 0 };
int section = 0, choice = 0, list_first = 0, list_rows = 1;
bool on_list = false;      // (the list has the keys; false: the slider)
int pick = -1;             // (the slider's position chosen, -1: where the story is)
bool confirm_back = false; // (a move back asked once: the next confirm makes it)
bool dragging = false;
bool asking = false;       // (leaving with changes: keep them or put them back)
unsigned seen_version = ~0u;
float track_x0 = 0, track_x1 = 1, drawn_s = 1;   // (the slider's track and the scale as drawn, for a drag)

struct Line {
    uint32_t flag;
    const char* item;    // (a chest's drop, nullptr none)
    const char* where = nullptr;   // (a chest's map)
};
std::vector<Line> lines;
int lines_section = -1;

int sections() {
    const ProgressMilestone* m = nullptr;
    return 3 + hos_progress_milestones(&m);   // (the story, each milestone, the overworld's chests, the rest)
}
const char* section_name(int i) {
    const ProgressMilestone* m = nullptr;
    const int n = hos_progress_milestones(&m);
    if (i == kSectionStory) return "Story";
    if (i - 1 < n) return m[i - 1].label;
    if (i - 1 == n) return "Overworld chests";
    return "Other";
}

void build_lines() {
    if (lines_section == section) return;
    lines.clear();
    lines_section = section;
    const ProgressCatalog* cat = hos_progress_catalog();
    if (!cat) return;
    const ProgressMilestone* m = nullptr;
    const int n = hos_progress_milestones(&m);
    if (section == kSectionStory) {
        for (int i = 0; i < hos_progress_chapters(); i++) lines.push_back({hos_progress_chapter_flag(i), nullptr});
    } else if (section - 1 <= n) {   // (a milestone's chests and flags; past the last, the overworld's chests)
        const int k = section - 1;
        for (int i = 0; i < hos_progress_milestone_chests(k); i++) {
            const char* item = nullptr;
            const char* where = nullptr;
            const uint32_t f = hos_progress_milestone_chest(k, i, &item, &where);
            lines.push_back({f, item, where});
        }
        for (int i = 0; i < hos_progress_milestone_flags(k); i++) lines.push_back({hos_progress_milestone_flag(k, i), nullptr});
    } else {   // (every other named flag of a slot's save: Bools, Ints and Enums)
        for (uint32_t f = 0; f < cat->nflags; f++)
            if (cat->flags[f].name && cat->flags[f].kind != PROGRESS_BOOL64 && hos_progress_flag_milestone(f) < 0) lines.push_back({f, nullptr});
    }
    choice = std::clamp(choice, 0, std::max(0, (int)lines.size() - 1));
}

int story_now() {
    const int now = hos_progress_story_now();
    return now < 0 ? 0 : now;
}
int picked() { return pick < 0 ? story_now() : pick; }

/// a flag's value in words: On/Off, a number, an Enum's step
std::string value_text(const ProgressCatalog* cat, uint32_t f) {
    int32_t v = 0;
    if (!hos_progress_value(f, &v)) return "…";
    const ProgressFlag& pf = cat->flags[f];
    if (pf.kind == PROGRESS_BOOL || pf.kind == PROGRESS_BOOL64) return v ? "On" : "Off";
    if (pf.kind == PROGRESS_ENUM && pf.chapter >= 0) {
        const ProgressEnum& e = cat->chapters[pf.chapter];
        for (uint32_t j = 0; j < e.count; j++)
            if (cat->values[e.first + j].hash == (uint32_t)v) return cat->text + cat->values[e.first + j].name;
        return "?";
    }
    return std::to_string(v);
}
std::string flag_text(const ProgressCatalog* cat, const Line& l) {
    const ProgressFlag& pf = cat->flags[l.flag];
    char b[160];
    if (l.where)   // (a chest: where, and what it gives)
        snprintf(b, sizeof b, "Chest, %s%s%s", l.where, l.item && *l.item ? ": " : "", l.item ? l.item : "");
    else if (pf.kind == PROGRESS_BOOL64)
        snprintf(b, sizeof b, "Placement %016llx", (unsigned long long)pf.key);
    else if (pf.name)
        snprintf(b, sizeof b, "%s", progress_flag_name(cat, &pf));
    else
        snprintf(b, sizeof b, "%s %08llx", pf.kind == PROGRESS_INT ? "Int" : pf.kind == PROGRESS_ENUM ? "Enum" : "Flag", (unsigned long long)pf.key);
    return b;
}

/// a flag stepped (dir -1, 1) or turned over (dir 0)
void change(uint32_t f, int dir) {
    const ProgressCatalog* cat = hos_progress_catalog();
    int32_t v = 0;
    if (!cat || !hos_progress_value(f, &v)) return;
    const ProgressFlag& pf = cat->flags[f];
    if (pf.kind == PROGRESS_BOOL || pf.kind == PROGRESS_BOOL64) {
        if (dir == 0 || (dir > 0) != (v != 0)) hos_progress_set(f, v ? 0 : 1);
    } else if (pf.kind == PROGRESS_INT) {
        if (dir) hos_progress_set(f, v + dir);
    } else if (pf.kind == PROGRESS_ENUM && pf.chapter >= 0 && dir) {
        const ProgressEnum& e = cat->chapters[pf.chapter];
        int at = 0;
        for (uint32_t j = 0; j < e.count; j++)
            if (cat->values[e.first + j].hash == (uint32_t)v) at = (int)j;
        at = std::clamp(at + dir, 0, (int)e.count - 1);
        hos_progress_set(f, (int32_t)cat->values[e.first + at].hash);
    }
}

/// the marker before (dir -1) or after (dir 1) position p
int marker_step(int p, int dir) {
    const ProgressMilestone* m = nullptr;
    const int n = hos_progress_milestones(&m);
    if (dir > 0) {
        for (int i = 0; i < n; i++)
            if (m[i].end > p) return m[i].end;
        return hos_progress_story_length();
    }
    for (int i = n - 1; i >= 0; i--)
        if (m[i].end < p) return m[i].end;
    return 0;
}

/// a point along the track as a position, taken by a marker within 12 points of it
int position_at(float x) {
    const float s = drawn_s;
    const int len = std::max(1, hos_progress_story_length());
    const float t = std::clamp((x - track_x0) / std::max(1.0f, track_x1 - track_x0), 0.0f, 1.0f);
    int p = (int)(t * len + 0.5f);
    const ProgressMilestone* m = nullptr;
    const int n = hos_progress_milestones(&m);
    for (int i = 0; i < n; i++) {
        const float mx = track_x0 + (track_x1 - track_x0) * m[i].end / len;
        if (std::fabs(mx - x) < 12 * s) p = m[i].end;
    }
    return std::clamp(p, 0, len);
}

void apply_pick() {
    const int to = picked(), now = story_now();
    if (to == now) return;
    if (to < now && !confirm_back) {
        confirm_back = true;
        return;
    }
    hos_progress_story_go(to);
    confirm_back = false;
    pick = -1;
}

} // namespace

void progress_page_enter() {
    hos_progress_open();
    on_list = false, pick = -1, confirm_back = false, dragging = false, asking = false, lines_section = -1;
}

namespace {
/// leaving with changes: the question, over the page
void draw_question(ui::Ctx& c, int pending) {
    const float s = c.s, w = std::min(c.w - 2 * c.safe, 620 * s), h = 190 * s;
    const ImVec2 a((c.w - w) * .5f, (c.h - h) * .5f), b(a.x + w, a.y + h);
    c.d->AddRectFilled(ImVec2(0, 0), ImVec2(c.w, c.h), ui::rgba(0, 0, 0, 120));
    ui::box(c, a, b);
    ui::text(c, c.f.heading, 21 * s, ImVec2(a.x + 24 * s, a.y + 22 * s), ui::kInk, "Keep the changes to progress?");
    char line[160];
    snprintf(line, sizeof line, "%d changes since this page was opened. Kept, a save you make keeps them; put back, the game "
                                "is as it was.", pending);
    ui::para(c, c.f.body, 16 * s, ImVec2(a.x + 24 * s, a.y + 62 * s), ui::kSoft, line, w - 48 * s);
    const float bw = 150 * s, by = b.y - 54 * s;
    const ImVec2 k0(b.x - 24 * s - 2 * bw - 12 * s, by), k1(k0.x + bw, by + 34 * s), p0(k1.x + 12 * s, by), p1(p0.x + bw, by + 34 * s);
    ui::button(c, k0, k1, "Keep", true);
    ui::button(c, p0, p1, "Put back", false);
    hits.add(k0.x, k0.y, k1.x, k1.y, menu_hit::kButton, 10);
    hits.add(p0.x, p0.y, p1.x, p1.y, menu_hit::kButton, 11);
}
} // namespace

void progress_page_draw(ui::Ctx& c) {
    hos_progress_open();   // (drawn: the game's thread reads the values while it is)
    const float s = drawn_s = c.s;
    const int state = hos_progress_state();
    char where[96] = "";
    if (state == 2) hos_progress_story_label(story_now(), where, sizeof where);
    const float hh = title_banner(c, "Progress", where[0] ? where : nullptr);
    float cx0, cx1, hx0, hx1;
    bool narrow;
    columns(c, &cx0, &cx1, &hx0, &hx1, &narrow);
    cx1 = hx1;   // (the whole width: the slider wants it)
    column(c, cx0, cx1, hh);
    const float left = cx0 + 28 * s, right = cx1 - 28 * s, bar = ui::prompt_bar_top(c);
    float y = hh + 26 * s;
    if (state != 2) {
        ui::text_mid(c, c.f.body, 17 * s, left, y + 10 * s, ui::kSoft,
                     state < 0 ? "The game's list of flags could not be read (the log says why)." : "Reading the game's flags…");
        const ui::Prompt prompts[] = {{ui::kBack, "Back"}};
        ui::prompt_bar(c, prompts, 1);
        return;
    }
    // ---- the story slider ----
    const int len = std::max(1, hos_progress_story_length()), now = story_now(), to = picked();
    const ProgressMilestone* ms = nullptr;
    const int nm = hos_progress_milestones(&ms);
    track_x0 = left + 8 * s, track_x1 = right - 8 * s;
    const float ty = y + 34 * s;
    auto at = [&](int p) { return track_x0 + (track_x1 - track_x0) * p / len; };
    ui::text_mid(c, c.f.heading, 19 * s, left, y + 4 * s, on_list ? ui::kInk : ui::kGoldHi, "Story");
    char label[96];
    hos_progress_story_label(to, label, sizeof label);
    ui::text_mid_right(c, c.f.strong, 17 * s, right, y + 4 * s, to == now ? ui::kInkBright : ui::kGoldHi, label);
    c.d->AddRectFilled(ImVec2(track_x0, ty - 3 * s), ImVec2(track_x1, ty + 3 * s), ui::kCellName, 3 * s);
    c.d->AddRectFilled(ImVec2(track_x0, ty - 3 * s), ImVec2(at(now), ty + 3 * s), ui::kAccent, 3 * s);
    for (int i = 0; i < nm; i++) {   // (the markers, their names under them, every other one lower so that they fit)
        const float mx = at(ms[i].end);
        const bool passed = now >= ms[i].end;
        ui::diamond(c, ImVec2(mx, ty), 6 * s, passed ? ui::kAccent : ui::kEdge);
        const float ly = ty + (i % 2 ? 40 : 22) * s;
        c.d->AddLine(ImVec2(mx, ty + 7 * s), ImVec2(mx, ly - 8 * s), ui::alpha(ui::kEdge, 0.6f), std::max(1.0f, s));
        ui::text_mid_centre(c, c.f.body, 13.5f * s, std::clamp(mx, left + 40 * s, right - 40 * s), ly, passed ? ui::kInkBright : ui::kSoft,
                            ms[i].label);
    }
    const float kx = at(to);   // (the knob: where the slider is set)
    c.d->AddCircleFilled(ImVec2(kx, ty), 9 * s, !on_list ? ui::kGoldHi : ui::kInkBright);
    c.d->AddCircle(ImVec2(kx, ty), 9 * s, ui::kGoldInk, 0, std::max(1.0f, 1.5f * s));
    hits.add(track_x0 - 10 * s, ty - 14 * s, track_x1 + 10 * s, ty + 14 * s, menu_hit::kSlider, 0, 0, 0, track_x0, track_x1);
    y = ty + 58 * s;
    const char* status = hos_progress_status();
    const int pending = hos_progress_pending();
    char pending_line[160];
    if (pending) {
        snprintf(pending_line, sizeof pending_line, "%d changes not kept yet: leaving the page asks to keep or put them back", pending);
        status = pending_line;
    }
    const char* line = confirm_back ? "Going back undoes the dungeons after it: their flags, chests, items and rewards. Confirm again."
                     : to != now ? (to < now ? "Confirm to go back to here." : "Confirm to move the story here: every dungeon before it done.")
                     : status;
    if (line && *line) ui::text_mid(c, c.f.body, 15 * s, left, y, confirm_back ? ui::kGoldHi : ui::kSoft, line);
    y += 26 * s;
    // ---- the sections and their flags ----
    build_lines();
    float x = left;
    const int nsec = sections();
    for (int i = 0; i < nsec; i++) {
        const char* name = section_name(i);
        const float w = ui::size_of(c.f.strong, 14 * s, name).x + 20 * s;
        if (x > left && x + w > right) x = left, y += 30 * s;
        const ImVec2 a(x, y), b(std::min(x + w, right), y + 26 * s);
        const bool active = i == section;
        if (active) ui::gold(c, a, b);
        else c.d->AddRectFilled(a, b, ui::kCellName, 4 * s);
        c.d->AddRect(a, b, active ? ui::kGoldHi : ui::kEdge, 4 * s, std::max(1.0f, s));
        ui::text_mid_centre(c, c.f.strong, 14 * s, (a.x + b.x) * .5f, y + 13 * s, active ? ui::kGoldInk : ui::kInkBright, name);
        hits.add(a.x, a.y, b.x, b.y, menu_hit::kRow, i);
        x += w + 6 * s;
    }
    y += 40 * s;
    const ProgressCatalog* cat = hos_progress_catalog();
    const float pitch = 30 * s, bottom = bar - 10 * s;
    list_rows = std::max(1, (int)((bottom - y) / pitch));
    if (choice < list_first) list_first = choice;
    if (choice >= list_first + list_rows) list_first = choice - list_rows + 1;
    list_first = std::clamp(list_first, 0, std::max(0, (int)lines.size() - list_rows));
    c.d->PushClipRect(ImVec2(left - 8 * s, y - 4 * s), ImVec2(right + 8 * s, bottom), true);
    for (int i = list_first; i < (int)lines.size() && i < list_first + list_rows; i++) {
        const float ry = y + (i - list_first) * pitch;
        const bool sel = on_list && i == choice;
        const ImVec2 a(left, ry), b(right, ry + pitch - 4 * s);
        c.d->AddRectFilled(a, b, sel ? ui::kCellNameSel : ui::kCellName, 3 * s);
        const std::string v = value_text(cat, lines[i].flag);
        const float vw = ui::size_of(c.f.strong, 15 * s, v.c_str()).x;
        c.d->PushClipRect(a, ImVec2(b.x - vw - 24 * s, b.y), true);
        ui::text_mid(c, c.f.body, 15 * s, a.x + 10 * s, (a.y + b.y) * .5f, sel ? ui::kInkBright : ui::kInk, flag_text(cat, lines[i]).c_str());
        c.d->PopClipRect();
        ui::text_mid_right(c, c.f.strong, 15 * s, b.x - 10 * s, (a.y + b.y) * .5f, v == "On" ? ui::kAccent : sel ? ui::kGoldHi : ui::kSoft, v.c_str());
        if (sel) ui::glow(c, a, b);
        hits.add(a.x, a.y, b.x, b.y, menu_hit::kListLine, i, b.x - vw - 24 * s, b.x);
    }
    if (lines.empty()) ui::text_mid(c, c.f.body, 15 * s, left, y + 12 * s, ui::kSoft, "No flags here.");
    c.d->PopClipRect();
    char count[48];
    snprintf(count, sizeof count, "%d flags", (int)lines.size());
    ui::text_mid_right(c, c.f.body, 13.5f * s, right, y - 18 * s, ui::kSoft, count);
    if (asking) {
        draw_question(c, pending);
        const ui::Prompt ask[] = {{ui::kConfirm, "Keep"}, {ui::kBack, "Put back"}};
        ui::prompt_bar(c, ask, 2);
        return;
    }
    ui::Prompt prompts[5] = {{ui::kUpDown, "Move"}, {ui::kLeftRight, on_list ? "Change" : "Step"}, {ui::kTabs, "Section"},
                             {ui::kConfirm, on_list ? "Toggle" : confirm_back ? "Go back" : "Apply"}, {ui::kBack, "Back"}};
    ui::prompt_bar(c, prompts, 5);
}

bool progress_page_input(const bool* press, bool tab_left, bool tab_right, bool mouse, const MkwVkPointer& ptr, int mx, int my,
                         bool& changed) {
    if (hos_progress_version() != seen_version) seen_version = hos_progress_version(), changed = true;
    bool press5 = false;   // (a right click: as Back)
    if (hos_progress_state() != 2) return press[5];
    if (asking) {   // (leaving with changes: Confirm keeps them, Back puts them back; either leaves)
        const menu_hit::Hit hit = mouse && (ptr.pressed & HOS_MOUSE_LEFT) ? hits.at((float)mx, (float)my) : menu_hit::Hit{};
        const bool keep = press[7] || (hit.part == menu_hit::kButton && hit.index == 10);
        const bool back = press[5] || (hit.part == menu_hit::kButton && hit.index == 11) || (mouse && (ptr.pressed & HOS_MOUSE_RIGHT));
        if (keep) hos_progress_keep();
        else if (back) hos_progress_put_back();
        if (keep || back) asking = false, changed = true;
        return keep || back;
    }
    if (mouse) {
        const menu_hit::Hit hit = hits.at((float)mx, (float)my);
        if (dragging) {
            if (!(ptr.held & HOS_MOUSE_LEFT)) dragging = false;
            else {
                const int p = position_at((float)mx);
                if (p != picked()) pick = p, confirm_back = false, changed = true;
            }
        } else if (ptr.pressed & HOS_MOUSE_LEFT) {
            if (hit.part == menu_hit::kSlider) dragging = true, on_list = false, pick = position_at((float)mx), confirm_back = false, changed = true;
            else if (hit.part == menu_hit::kRow && hit.index >= 0) section = hit.index, choice = 0, on_list = true, changed = true;
            else if (hit.part == menu_hit::kListLine && hit.index >= 0) {
                if (choice == hit.index && on_list) change(lines[hit.index].flag, hit.side);
                choice = hit.index, on_list = true, changed = true;
            }
        }
        if (ptr.pressed & HOS_MOUSE_RIGHT) press5 = true;
        if (ptr.wheel && on_list) choice = std::clamp(choice - ptr.wheel * 3, 0, std::max(0, (int)lines.size() - 1)), changed = true;
    }
    if (press[5] || press5) {   // (back: a move asked first, then the page, which asks first when there are changes)
        if (confirm_back || pick >= 0) {
            confirm_back = false, pick = -1, changed = true;
            return false;
        }
        if (hos_progress_pending()) {
            asking = true, changed = true;
            return false;
        }
        return true;
    }
    if (tab_left || tab_right) {
        const int n = sections();
        section = (section + n + (tab_left ? -1 : 1)) % n, choice = 0, list_first = 0, on_list = true, changed = true;
        return false;
    }
    if (!on_list) {
        const int len = hos_progress_story_length(), p = picked();
        int q = p;
        if (press[3] || press[4]) q = std::clamp(p + (press[4] ? 1 : -1), 0, len);
        if (press[13] || press[14]) q = marker_step(p, press[14] ? 1 : -1);
        if (press[15]) q = 0;
        if (press[16]) q = len;
        if (q != p) pick = q, confirm_back = false, changed = true;
        if (press[7]) apply_pick(), changed = true;
        if (press[2]) on_list = true, changed = true;
        return false;
    }
    const int n = (int)lines.size();
    if (press[1] && choice == 0) on_list = false, changed = true;
    else if (press[1] || press[2] || press[13] || press[14] || press[15] || press[16]) {
        int q = choice + (press[2] - press[1]) + (press[14] - press[13]) * list_rows;
        if (press[15]) q = 0;
        if (press[16]) q = n - 1;
        choice = std::clamp(q, 0, std::max(0, n - 1)), changed = true;
    }
    if (n && (press[3] || press[4])) change(lines[choice].flag, press[4] ? 1 : -1), changed = true;
    if (n && press[7]) change(lines[choice].flag, 0), changed = true;
    return false;
}

} // namespace mkwvk
#endif
