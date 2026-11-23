// The Debug tools' Progress page (cheat 12, opened from the Debug tab like the Inventory): the story's parts and the side
// quests as groups that fold, each with its own switch (done, part done, not done); open, a group lists what it is made
// of (its chapters' steps, its chests, the items it gives, its flags), each set by hand, so a group can be left part
// done. Then the overworld's chests and every other named flag, as folded lists. The game side is host/oot_progress.c
// (the flags read from the player's own RomFS, their values read and set on the game's thread); this file draws the page
// and takes its input, for vk_menu.cpp's page 6 (progress_page_draw, progress_page_input). What it asks of vk_menu.cpp
// (the banner, the column, the mouse's map, the Inventory editor's counts) is menu_page.h's.
//
// Up and Down a line, Q and E the previous or next group; on a group, Confirm does it all (or undoes it, when done) and
// Right and Left open and fold it; on a line, Confirm turns it over and Left and Right step an Int or an Enum (a chapter's
// step). Each group has a switch at its right (Not done, Part done, Done) and each line of two values one (Off, On; Not
// had, Have), as the menu's On/Off rows; a click on a part sets it, a click on a group's name folds or opens it. The
// lines are named in words (readable), the game's own name beside the one chosen, in the order they come in play
// (build_lines). Every change is the game's data in memory only, as the game's own are until it saves: the page keeps a snapshot
// from the first change (host/oot_progress.h hos_progress_pending), and leaving with changes asks whether to keep them
// (Confirm: a save the player makes then keeps them) or put them back (Back: the game as it was). Until one or the other,
// the game's autosaves at a map change wait.
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "../menu_page.h"
#include "../vk_menu_hit.h"
#include "../vk_ui.h"
#include "../vk_internal.h"   // (host: the page's host side, MkwVkHost's progress)
#include "../../../host/oot_progress.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace mkwvk {

namespace {

enum LineKind { kHeading, kGroup, kChapter, kChest, kReward, kFlag, kOtherGroup };
struct Line {
    LineKind kind;
    int group = -1;            // (its group; for kOtherGroup, which of the two folded lists: the overworld's chests, the rest)
    uint32_t flag = 0;
    const char* item = nullptr;    // (a chest's drop, a reward's pouch name)
    const char* where = nullptr;   // (a chest's map)
    bool matters = false;          // (a chest its group opens)
    const char* text = nullptr;    // (a heading's)
};
std::vector<Line> lines;
struct Cell {
    float x0 = 0, x1 = 0;   // (a line's value at the right, as last drawn)
    int parts = 0;          // (its switch's parts: switch_parts)
};
std::vector<Cell> cells;   // (by line, for the mouse)
std::vector<char> open_groups;   // (a group folded open: the groups, then the overworld's chests, the areas, the rest)
int choice = 0, first_line = 0, rows_shown = 1;
bool asking = false;             // (leaving with changes: keep them or put them back)
unsigned seen_version = ~0u;

bool is_open(int k) { return k >= 0 && k < (int)open_groups.size() && open_groups[k]; }

/// a game name in words: its parts ('_', '.') and its CamelCase apart, a letter and a number apart, the small words in
/// lower case after the first ("SageOfForest_IsAfter_Step01" "Sage of Forest Is After Step 01")
std::string readable(const char* raw) {
    std::string out;
    char prev = 0;
    for (const char* p = raw; *p; p++) {
        const char ch = *p;
        if (ch == '_' || ch == '.') {
            if (!out.empty() && out.back() != ' ') out += ' ';
            prev = ' ';
            continue;
        }
        const bool up = isupper((unsigned char)ch), digit = isdigit((unsigned char)ch);
        const bool apart = prev && prev != ' ' &&
                           ((up && (islower((unsigned char)prev) || isdigit((unsigned char)prev))) ||
                            (digit && isalpha((unsigned char)prev)) ||
                            (up && isupper((unsigned char)prev) && islower((unsigned char)p[1])));
        if (apart) out += ' ';
        out += ch;
        prev = ch;
    }
    static const char* const small[] = {"Of", "The", "In", "To", "And", "At", "On", "For", "From", "With"};
    std::string words;
    size_t at = 0;
    for (int w = 0; at <= out.size(); w++) {
        size_t end = out.find(' ', at);
        if (end == std::string::npos) end = out.size();
        std::string word = out.substr(at, end - at);
        if (w)
            for (const char* s : small)
                if (word == s) word[0] = (char)tolower((unsigned char)word[0]);
        if (!word.empty()) words += (words.empty() ? "" : " ") + word;
        at = end + 1;
    }
    return words;
}

/// where a flag falls in its chapter: the step its name says (Step01, Step07_00: 100 a step, then the part), -1 none
int step_of(const char* name) {
    const char* p = strstr(name, "Step");
    while (p && !isdigit((unsigned char)p[4])) p = strstr(p + 4, "Step");
    if (!p) return -1;
    const int step = atoi(p + 4);
    const char* q = p + 4;
    while (isdigit((unsigned char)*q)) q++;
    return step * 100 + (*q == '_' && isdigit((unsigned char)q[1]) ? atoi(q + 1) : 0);
}

/// the lines as shown: the story's groups, the side quests', then the three lists, each group's lines under it when open.
/// A group's lines in the order they come in play: its chapters (the story's order), the chests it opens (by map), its
/// items, its flags (by the step their name says, then by name); the lists by name
void build_lines() {
    lines.clear();
    const int n = hos_progress_groups();
    const ProgressCatalog* cat = hos_progress_catalog();
    if (!cat || !n) return;
    if ((int)open_groups.size() != n + 3) open_groups.assign(n + 3, 0);
    auto name_of = [&](uint32_t f) { return progress_flag_name(cat, &cat->flags[f]); };
    auto by_step = [&](const Line& x, const Line& y) {   // (no step after the steps, then by name)
        const int sx = step_of(name_of(x.flag)), sy = step_of(name_of(y.flag));
        if ((sx < 0) != (sy < 0)) return sy < 0;
        if (sx != sy) return sx < sy;
        return strcmp(name_of(x.flag), name_of(y.flag)) < 0;
    };
    auto by_name = [&](const Line& x, const Line& y) { return strcmp(name_of(x.flag), name_of(y.flag)) < 0; };
    auto by_map = [&](const Line& x, const Line& y) {   // (the ones it opens first, then by map and drop)
        if (x.matters != y.matters) return x.matters;
        const int w = strcmp(x.where ? x.where : "", y.where ? y.where : "");
        return w ? w < 0 : strcmp(x.item ? x.item : "", y.item ? y.item : "") < 0;
    };
    auto chests = [&](int g) {
        std::vector<Line> out;
        for (int i = 0; i < hos_progress_group_chests(g); i++) {
            Line l{kChest, g};
            int matters = 0;
            l.flag = hos_progress_group_chest(g, i, &l.item, &l.where, &matters);
            l.matters = matters != 0;
            out.push_back(l);
        }
        std::stable_sort(out.begin(), out.end(), by_map);
        lines.insert(lines.end(), out.begin(), out.end());
    };
    for (int side = 0; side < 2; side++) {
        lines.push_back({kHeading, -1, 0, nullptr, nullptr, false, side ? "Side quests" : "Story"});
        for (int g = 0; g < n; g++) {
            if (hos_progress_group_side(g) != side) continue;
            lines.push_back({kGroup, g});
            if (!is_open(g)) continue;
            for (int i = 0; i < hos_progress_group_chapters(g); i++) lines.push_back({kChapter, g, hos_progress_group_chapter(g, i)});
            chests(g);
            for (int i = 0; i < hos_progress_group_rewards(g); i++) lines.push_back({kReward, g, 0, hos_progress_group_reward(g, i)});
            std::vector<Line> flags;
            for (int i = 0; i < hos_progress_group_flags(g); i++) flags.push_back({kFlag, g, hos_progress_group_flag(g, i)});
            std::stable_sort(flags.begin(), flags.end(), by_step);
            lines.insert(lines.end(), flags.begin(), flags.end());
        }
    }
    lines.push_back({kHeading, -1, 0, nullptr, nullptr, false, "Everything else"});
    lines.push_back({kOtherGroup, n});
    if (is_open(n)) chests(n);
    auto visit = [&](uint32_t f) { return !strncmp(name_of(f), "IsVisitLocation.", 16); };
    auto listed = [&](int k, auto take) {
        lines.push_back({kOtherGroup, k});
        if (!is_open(k)) return;
        std::vector<Line> out;
        for (uint32_t f = 0; f < cat->nflags; f++)
            if (cat->flags[f].name && hos_progress_flag_group(f) < 0 && take(f)) out.push_back({kFlag, -1, f});
        std::stable_sort(out.begin(), out.end(), by_name);
        lines.insert(lines.end(), out.begin(), out.end());
    };
    listed(n + 1, visit);   // (the areas' title cards seen, the overworld's: a dungeon's is its group's)
    listed(n + 2, [&](uint32_t f) { return cat->flags[f].kind != PROGRESS_BOOL64 && !visit(f); });   // (every other named flag)
    choice = std::clamp(choice, 0, std::max(0, (int)lines.size() - 1));
}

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

/// a flag stepped (dir -1, 1) or turned over (dir 0: a Bool flipped, an Enum to Complete, or back from it)
void change(uint32_t f, int dir) {
    const ProgressCatalog* cat = hos_progress_catalog();
    int32_t v = 0;
    if (!cat || !hos_progress_value(f, &v)) return;
    const ProgressFlag& pf = cat->flags[f];
    if (pf.kind == PROGRESS_BOOL || pf.kind == PROGRESS_BOOL64) {
        if (dir == 0 || (dir > 0) != (v != 0)) hos_progress_set(f, v ? 0 : 1);
    } else if (pf.kind == PROGRESS_INT) {
        if (dir) hos_progress_set(f, v + dir);
    } else if (pf.kind == PROGRESS_ENUM && pf.chapter >= 0) {
        const ProgressEnum& e = cat->chapters[pf.chapter];
        int at = 0;
        for (uint32_t j = 0; j < e.count; j++)
            if (cat->values[e.first + j].hash == (uint32_t)v) at = (int)j;
        at = dir ? std::clamp(at + dir, 0, (int)e.count - 1) : (at + 1 < (int)e.count ? (int)e.count - 1 : 0);
        hos_progress_set(f, (int32_t)cat->values[e.first + at].hash);
    }
}

/// an item's name as the Inventory editor says it (a chest's drop, a reward), else in words
std::string item_words(const char* item) {
    const char* label = nullptr;
    if (item && *item && menu_inventory_count(item, &label) >= 0 && label && strcmp(label, item)) return label;
    return item ? readable(item) : "";
}

/// a line's name in words, the game's own name for it (*raw: "" when the words are all there is) and its value
void line_text(const ProgressCatalog* cat, const Line& l, std::string* name, std::string* value, std::string* raw) {
    *raw = "";
    switch (l.kind) {
    case kGroup: {
        *name = hos_progress_group_label(l.group);
        const int s = hos_progress_group_state(l.group);
        *value = s == PROGRESS_GROUP_DONE ? "Done" : s == PROGRESS_GROUP_PART ? "Part done" : s == PROGRESS_GROUP_NONE ? "Not done" : "…";
        return;
    }
    case kOtherGroup:
        *name = l.group == hos_progress_groups() ? "Overworld chests" : l.group == hos_progress_groups() + 1 ? "Areas visited (title cards)" : "Other flags";
        *value = "";
        return;
    case kChapter: {
        const char* chapter = progress_flag_name(cat, &cat->flags[l.flag]);
        *name = "Chapter: " + readable(strncmp(chapter, "Step_", 5) ? chapter : chapter + 5);
        *raw = chapter, *value = value_text(cat, l.flag);
        return;
    }
    case kChest: {
        const std::string what = item_words(l.item);
        *name = "Chest: " + (what.empty() ? std::string("?") : what) + (l.where && *l.where ? ", " + readable(l.where) : "") +
                (l.matters || l.group == hos_progress_groups() ? "" : " (left as it is)");
        *raw = progress_flag_name(cat, &cat->flags[l.flag]), *value = value_text(cat, l.flag);
        return;
    }
    case kReward: {
        const int have = menu_inventory_count(l.item, nullptr);
        *name = "Item: " + item_words(l.item), *raw = l.item;
        *value = have < 0 ? "…" : have ? "Have" : "Not had";
        return;
    }
    case kFlag: {
        const ProgressFlag& pf = cat->flags[l.flag];
        if (pf.name) {
            const char* n = progress_flag_name(cat, &pf);
            *name = !strncmp(n, "IsVisitLocation.", 16) ? "Title card seen: " + readable(n + 16) : readable(n);
            *raw = n;
        } else {
            char b[64];
            snprintf(b, sizeof b, "%s %08llx", pf.kind == PROGRESS_INT ? "Int" : pf.kind == PROGRESS_ENUM ? "Enum" : "Flag",
                     (unsigned long long)pf.key);
            *name = b;
        }
        *value = value_text(cat, l.flag);
        return;
    }
    default:
        *name = l.text ? l.text : "", *value = "";
    }
}

/// a line whose value steps (a chapter's step, an Enum, an Int): *text its value in words with where it is among its
/// steps ("Step 05 (9 of 12)"), *back and *on whether it can step that way; false: not one
bool stepper(const ProgressCatalog* cat, const Line& l, std::string* text, bool* back, bool* on) {
    if (!cat || (l.kind != kChapter && l.kind != kChest && l.kind != kFlag)) return false;
    const ProgressFlag& pf = cat->flags[l.flag];
    if (pf.kind != PROGRESS_INT && !(pf.kind == PROGRESS_ENUM && pf.chapter >= 0)) return false;
    int32_t v = 0;
    *back = *on = true;
    if (!hos_progress_value(l.flag, &v)) {
        *text = "…", *back = *on = false;
        return true;
    }
    if (pf.kind == PROGRESS_INT) {
        *text = std::to_string(v);
        return true;
    }
    const ProgressEnum& e = cat->chapters[pf.chapter];
    int at = -1;
    for (uint32_t j = 0; j < e.count; j++)
        if (cat->values[e.first + j].hash == (uint32_t)v) at = (int)j;
    if (at < 0) {
        *text = "?";
        return true;
    }
    *text = readable(cat->text + cat->values[e.first + at].name) + "  (" + std::to_string(at + 1) + " of " +
            std::to_string(e.count) + ")";
    *back = at > 0, *on = at + 1 < (int)e.count;
    return true;
}

/// a line with a switch (its value one of two, or a group's three) rather than a value to step: how many parts, 0 none
int switch_parts(const ProgressCatalog* cat, const Line& l) {
    if (l.kind == kGroup) return 3;
    if (l.kind == kReward) return 2;
    if ((l.kind == kChest || l.kind == kFlag) && cat) {
        const int k = cat->flags[l.flag].kind;
        return k == PROGRESS_BOOL || k == PROGRESS_BOOL64 ? 2 : 0;
    }
    return 0;
}

/// what Confirm does on a line (dir 0), or Left and Right (dir -1, 1)
void act(int i, int dir) {
    if (i < 0 || i >= (int)lines.size()) return;
    const Line& l = lines[i];
    switch (l.kind) {
    case kGroup:
        if (dir) {   // (Right opens, Left folds)
            open_groups[l.group] = dir > 0;
            return;
        }
        hos_progress_group_set(l.group, hos_progress_group_state(l.group) != PROGRESS_GROUP_DONE);
        return;
    case kOtherGroup:
        open_groups[l.group] = dir ? dir > 0 : !open_groups[l.group];
        return;
    case kReward: {
        const int have = menu_inventory_count(l.item, nullptr);
        if (have >= 0 && (dir == 0 || (dir > 0) != (have > 0))) hos_progress_item(l.item, have == 0);
        return;
    }
    case kChapter:
    case kChest:
    case kFlag:
        change(l.flag, dir);
        return;
    default:
        return;
    }
}

/// the next line from i in dir that is not a heading
int step_line(int i, int dir) {
    for (int k = i + dir; k >= 0 && k < (int)lines.size(); k += dir)
        if (lines[k].kind != kHeading) return k;
    return i;
}
/// the previous or next group's line
int step_group(int i, int dir) {
    for (int k = i + dir; k >= 0 && k < (int)lines.size(); k += dir)
        if (lines[k].kind == kGroup || lines[k].kind == kOtherGroup) return k;
    return i;
}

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

void progress_page_enter() {
    hos_progress_open();
    asking = false, choice = 0, first_line = 0;
}

void progress_page_draw(ui::Ctx& c) {
    hos_progress_open();   // (drawn: the game's thread reads the values while it is)
    const float s = c.s;
    const int state = hos_progress_state();
    const float hh = title_banner(c, "Progress", nullptr);
    float cx0, cx1, hx0, hx1;
    bool narrow;
    columns(c, &cx0, &cx1, &hx0, &hx1, &narrow);
    cx1 = hx1;   // (the whole width: the names are long)
    column(c, cx0, cx1, hh);
    const float left = cx0 + 28 * s, right = cx1 - 28 * s, bar = ui::prompt_bar_top(c);
    float y = hh + 22 * s;
    if (state != 2) {
        ui::text_mid(c, c.f.body, 17 * s, left, y + 10 * s, ui::kSoft,
                     state < 0 ? "The game's list of flags could not be read (the log says why)." : "Reading the game's flags…");
        const ui::Prompt prompts[] = {{ui::kBack, "Back"}};
        ui::prompt_bar(c, prompts, 1);
        return;
    }
    build_lines();
    // ---- the line under the banner: the changes not kept yet, or the last change ----
    const int pending = hos_progress_pending();
    char line[200];
    if (pending) snprintf(line, sizeof line, "%d changes not kept yet: leaving the page asks to keep or put them back", pending);
    else snprintf(line, sizeof line, "%s", hos_progress_status());
    ui::text_mid(c, c.f.body, 15 * s, left, y, pending ? ui::kGoldHi : ui::kSoft, line);
    y += 24 * s;
    // ---- the lines ----
    const ProgressCatalog* cat = hos_progress_catalog();
    const float pitch = 30 * s, bottom = bar - 10 * s;
    rows_shown = std::max(1, (int)((bottom - y) / pitch));
    if (choice < first_line) first_line = choice;
    if (choice >= first_line + rows_shown) first_line = choice - rows_shown + 1;
    first_line = std::clamp(first_line, 0, std::max(0, (int)lines.size() - rows_shown));
    c.d->PushClipRect(ImVec2(left - 8 * s, y - 4 * s), ImVec2(right + 8 * s, bottom), true);
    for (int i = first_line; i < (int)lines.size() && i < first_line + rows_shown; i++) {
        const Line& l = lines[i];
        const float ry = y + (i - first_line) * pitch, my = ry + (pitch - 4 * s) * .5f;
        if (l.kind == kHeading) {
            ui::text_mid(c, c.f.heading, 18 * s, left + 2 * s, my, ui::kGoldHi, l.text);
            continue;
        }
        const bool group = l.kind == kGroup || l.kind == kOtherGroup, sel = i == choice;
        const float indent = group ? 0 : 30 * s;
        const ImVec2 a(left + indent, ry), b(right, ry + pitch - 4 * s);
        c.d->AddRectFilled(a, b, sel ? ui::kCellNameSel : group ? ui::kCellName : ui::alpha(ui::kCellName, 0.6f), 3 * s);
        std::string name, value, raw;
        line_text(cat, l, &name, &value, &raw);
        float tx = a.x + 10 * s;
        if (group) {   // (its fold: an arrow down when open)
            ui::triangle(c, ImVec2(tx + 5 * s, my), 7 * s, is_open(l.group) ? 3 : 1, sel ? ui::kGoldHi : ui::kInk);
            tx += 20 * s;
        }
        // (the value at the right: a switch of two or three parts (Off/On, Not had/Have; a group's Not done, Part done,
        // Done), the chosen one filled; else its value in words)
        const int parts = switch_parts(cat, l);
        std::string step;   // (a value that steps: arrows at its ends, where it is among its steps)
        bool step_back = false, step_on = false;
        const bool steps = !parts && stepper(cat, l, &step, &step_back, &step_on);
        const float cw = parts == 3 || steps ? 276 * s : parts == 2 ? 150 * s : ui::size_of(c.f.strong, 15 * s, value.c_str()).x + 20 * s;
        const ImVec2 va(b.x - cw, a.y + 1 * s), vb(b.x - 1 * s, b.y - 1 * s);
        c.d->PushClipRect(a, ImVec2(va.x - 12 * s, b.y), true);
        const float nw = ui::text_mid(c, group ? c.f.strong : c.f.body, 15 * s, tx, my, sel ? ui::kInkBright : ui::kInk, name.c_str());
        if (sel && !raw.empty())   // (the game's own name beside the words, for the one chosen)
            ui::text_mid(c, c.f.body, 12 * s, tx + nw + 12 * s, my, ui::kDim, raw.c_str());
        c.d->PopClipRect();
        if (parts) {
            static const char* const group_parts[] = {"Not done", "Part done", "Done"};
            static const char* const had[] = {"Not had", "Have"};
            static const char* const onoff[] = {"Off", "On"};
            const int chosen = l.kind == kGroup ? hos_progress_group_state(l.group)   // (NONE 0, PART 1, DONE 2; -1 not read yet)
                             : l.kind == kReward ? (value == "Have" ? 1 : value == "Not had" ? 0 : -1)
                                                 : (value == "On" ? 1 : value == "Off" ? 0 : -1);
            segments_cell(c, va, vb, l.kind == kGroup ? group_parts : l.kind == kReward ? had : onoff, parts, chosen, sel, 14 * s);
        } else if (steps) {
            choice_cell(c, va, vb, step, sel, step_back, step_on, false, 14);
        } else {
            const bool on = value == "Complete";
            ui::text_mid_right(c, c.f.strong, 15 * s, b.x - 10 * s, my, on ? ui::kAccent : ui::kSoft, value.c_str());
        }
        if (sel) ui::glow(c, a, b);
        if ((int)cells.size() < (int)lines.size()) cells.resize(lines.size());
        cells[i] = {va.x, vb.x, parts};
        hits.add(a.x, a.y, b.x, b.y, menu_hit::kListLine, i, va.x, vb.x);
    }
    c.d->PopClipRect();
    if (asking) {
        draw_question(c, pending);
        const ui::Prompt ask[] = {{ui::kConfirm, "Keep"}, {ui::kBack, "Put back"}};
        ui::prompt_bar(c, ask, 2);
        return;
    }
    const Line* l = choice < (int)lines.size() ? &lines[choice] : nullptr;
    const bool on_group = l && (l->kind == kGroup || l->kind == kOtherGroup);
    std::string step;
    bool step_back = false, step_on = false;
    const bool steps = l && stepper(cat, *l, &step, &step_back, &step_on);
    const bool is_int = steps && cat->flags[l->flag].kind == PROGRESS_INT;
    const char* confirm = !l ? "" : l->kind == kGroup ? (hos_progress_group_state(l->group) == PROGRESS_GROUP_DONE ? "Undo all" : "Do all")
                        : l->kind == kOtherGroup ? "Open" : is_int ? "" : steps ? (step_on ? "To the last step" : "To the first step")
                        : "Toggle";
    ui::Prompt prompts[5] = {{ui::kUpDown, "Move"}, {ui::kLeftRight, on_group ? "Fold" : steps ? "Step" : "Change"},
                             {ui::kTabs, "Group"}, {ui::kConfirm, confirm}, {ui::kBack, "Back"}};
    if (!*confirm) prompts[3] = prompts[4];   // (an Int: Confirm does nothing)
    ui::prompt_bar(c, prompts, *confirm ? 5 : 4);
}

bool progress_page_input(const bool* press, bool tab_left, bool tab_right, bool mouse, const MkwVkPointer& ptr, int mx, int my,
                         bool& changed) {
    if (hos_progress_version() != seen_version) seen_version = hos_progress_version(), changed = true;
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
    bool back = press[5];
    if (mouse) {
        const menu_hit::Hit hit = hits.at((float)mx, (float)my);
        if ((ptr.pressed & HOS_MOUSE_LEFT) && hit.part == menu_hit::kListLine && hit.index >= 0 && hit.index < (int)lines.size()) {
            const Line& l = lines[hit.index];
            const Cell cell = hit.index < (int)cells.size() ? cells[hit.index] : Cell{};
            const int part = cell.parts && hit.side && cell.x1 > cell.x0
                                 ? std::clamp((int)((mx - cell.x0) * cell.parts / (cell.x1 - cell.x0)), 0, cell.parts - 1)
                                 : -1;
            if (part >= 0) {   // (a switch's part: that value; a group's Part done is only shown)
                if (l.kind == kGroup) {
                    if (part != 1) hos_progress_group_set(l.group, part == 2);
                } else {
                    act(hit.index, part ? 1 : -1);
                }
            } else if (l.kind == kGroup || l.kind == kOtherGroup) {   // (the name folds and opens it)
                open_groups[l.group] = !open_groups[l.group];
            } else if (hit.side && (l.kind == kChapter || l.kind == kChest || l.kind == kFlag)) {   // (a value that steps: its halves)
                act(hit.index, hit.side);
            } else if (choice == hit.index) {
                act(hit.index, hit.side);
            }
            choice = hit.index, changed = true;
        }
        if (ptr.pressed & HOS_MOUSE_RIGHT) back = true;
        if (ptr.wheel) choice = std::clamp(choice - ptr.wheel * 3, 0, std::max(0, (int)lines.size() - 1)), changed = true;
    }
    if (back) {   // (back: the page, which asks first when there are changes)
        if (hos_progress_pending()) {
            asking = true, changed = true;
            return false;
        }
        return true;
    }
    const int n = (int)lines.size();
    if (tab_left || tab_right) choice = step_group(choice, tab_left ? -1 : 1), changed = true;
    if (press[1] || press[2]) choice = step_line(choice, press[2] ? 1 : -1), changed = true;
    if (press[13] || press[14]) choice = std::clamp(choice + (press[14] - press[13]) * rows_shown, 0, std::max(0, n - 1)), changed = true;
    if (press[15]) choice = step_line(-1, 1), changed = true;
    if (press[16]) choice = step_line(n, -1), changed = true;
    if (n && (press[3] || press[4])) act(choice, press[4] ? 1 : -1), changed = true;
    if (n && press[7]) act(choice, 0), changed = true;
    return false;
}

} // namespace mkwvk

// (the host's side of the page, host/oot_progress.h, through MkwVkHost's progress: the renderer calls nothing of the game's
// by name. A host without it (before version 46) has no catalog, and the page says it is not ready)
namespace {
const MkwVkProgress* P() { return mkwvk::host && mkwvk::host->version >= 46 ? mkwvk::host->progress : nullptr; }
}
extern "C" {
const char* progress_flag_name(const ProgressCatalog* cat, const ProgressFlag* f) { return P() ? P()->flag_name(cat, f) : ""; }
int hos_progress_state(void) { return P() ? P()->state() : -1; }
void hos_progress_open(void) { if (P()) P()->open(); }
unsigned hos_progress_version(void) { return P() ? P()->version() : 0; }
const ProgressCatalog* hos_progress_catalog(void) { return P() ? P()->catalog() : nullptr; }
int hos_progress_value(uint32_t flag, int32_t* value) { return P() ? P()->value(flag, value) : 0; }
int hos_progress_set(uint32_t flag, int32_t value) { return P() ? P()->set(flag, value) : 0; }
int hos_progress_item(const char* name, int have) { return P() ? P()->item(name, have) : 0; }
int hos_progress_groups(void) { return P() ? P()->groups() : 0; }
const char* hos_progress_group_label(int g) { return P() ? P()->group_label(g) : ""; }
int hos_progress_group_side(int g) { return P() ? P()->group_side(g) : 0; }
int hos_progress_group_state(int g) { return P() ? P()->group_state(g) : -1; }
int hos_progress_group_set(int g, int done) { return P() ? P()->group_set(g, done) : 0; }
int hos_progress_group_chapters(int g) { return P() ? P()->group_chapters(g) : 0; }
uint32_t hos_progress_group_chapter(int g, int i) { return P() ? P()->group_chapter(g, i) : 0; }
int hos_progress_group_chests(int g) { return P() ? P()->group_chests(g) : 0; }
uint32_t hos_progress_group_chest(int g, int i, const char** item, const char** where, int* matters) {
    return P() ? P()->group_chest(g, i, item, where, matters) : 0;
}
int hos_progress_group_rewards(int g) { return P() ? P()->group_rewards(g) : 0; }
const char* hos_progress_group_reward(int g, int i) { return P() ? P()->group_reward(g, i) : ""; }
int hos_progress_group_flags(int g) { return P() ? P()->group_flags(g) : 0; }
uint32_t hos_progress_group_flag(int g, int i) { return P() ? P()->group_flag(g, i) : 0; }
int hos_progress_flag_group(uint32_t flag) { return P() ? P()->flag_group(flag) : -1; }
int hos_progress_pending(void) { return P() ? P()->pending() : 0; }
void hos_progress_keep(void) { if (P()) P()->keep(); }
int hos_progress_put_back(void) { return P() ? P()->put_back() : 0; }
const char* hos_progress_status(void) { return P() ? P()->status() : ""; }
}
#endif
