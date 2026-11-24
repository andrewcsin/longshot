// The Debug tools' Progress page (cheat 12, opened from the Debug tab like the Inventory): the story's parts and the side
// quests as groups that fold, each with its own switch (done, part done, not done); open, a group lists what it is made
// of (its chapters' steps, its chests, the items it gives, its flags), each set by hand, so a group can be left part
// done. Then the overworld's chests and every other named flag, as folded lists. The game side is host/oot_progress.c
// (the flags read from the player's own RomFS, their values read and set on the game's thread); this file draws the page
// and takes its input, for vk_menu.cpp's page 6 (progress_page_draw, progress_page_input). What it asks of vk_menu.cpp
// (the banner, the column, the mouse's map, the Inventory editor's counts) is menu_page.h's.
//
// The first line searches: Confirm (or a click) gives it the keyboard, and the lines are then the ones whose words or
// game name hold every word typed, from every group and list as if all were open; Back clears it. A scroll bar beside
// the lines says where they are, and while a group or list runs past the top its line (and the place it is in) stays
// pinned there, a click on it folding it. The bar drags, and a click on its track takes the lines there. Everything
// else (the flags no group takes) is in lists by kind (categories: places, people, Navi's hints, ...), and a group
// lists last the flags of its maps its switch leaves as they are (rooms, fights, records).
//
// Up and Down a line, Q and E the previous or next group (from inside one, its own line first); on a group, Confirm
// does it all (or undoes it, when done) and Right and Left open and fold it; on a line, Confirm turns it over and Left
// and Right step an Int or an Enum (a chapter's step). Each group has a switch at its right (Not done, Part done, Done)
// and each line of two values one (Off, On; Not had, Have), as the menu's On/Off rows; a click on a part sets it, a
// click on a group's name folds or opens it. The lines are named in words (readable), the game's own name beside the
// one chosen, in the order they come in play (build_lines). Every change is the game's data in memory only, as the
// game's own are until it saves: the page keeps a snapshot from the first change (host/oot_progress.h
// hos_progress_pending), and leaving with changes asks whether to keep them (Confirm: a save the player makes then
// keeps them) or put them back (Back: the game as it was). Until one or the other, the game's autosaves at a map change
// wait.
#include "menu_module.h"

#ifndef MENU_LAYOUT_ONLY
#include "../menu_page.h"
#include "../vk_menu_hit.h"
#include "../vk_ui.h"
#include "../vk_internal.h"   // (host: the page's host side, MkwVkHost's progress)
#include "../vk_imgui.h"      // (ui::icon: the game's pictures of items, songs and markers, from its own files)
#include "imgui.h"
#include "../../../host/oot_progress.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace mkwvk {

namespace {

enum LineKind { kHeading, kGroup, kChapter, kChest, kReward, kFlag, kOtherGroup, kNote, kSearch, kSubhead };
// (kNote: a chapter's next step, in words; kSearch: the search line, the first; kSubhead: a small heading inside a list)
struct Line {
    LineKind kind;
    int group = -1;            // (its group; for kOtherGroup, which of the two folded lists: the overworld's chests, the rest)
    uint32_t flag = 0;
    const char* item = nullptr;    // (a chest's drop, a reward's pouch name)
    const char* where = nullptr;   // (a chest's map)
    bool matters = false;          // (a chest its group opens)
    const char* text = nullptr;    // (a heading's)
    bool left = false;             // (a group's flag its switch leaves as it is: hos_progress_group_shown)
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
struct Bar {   // (the scroll bar as last drawn, for the mouse: dragged, or a click on its track)
    float x = 0, top = 0, bottom = 0, reach = 0;   // (reach: how far either side of it a press takes it)
    bool drag = false, hover = false;
    float grab = 0;   // (where on the thumb it was taken, from its top)
} scroll;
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

/// Everything else's lists after the overworld's chests and the title cards: the named flags no group takes, by the first
/// words of their names (the places by their area, in the order they come in the game). The last takes the rest
struct Category {
    const char* label;
    const char* const* words;   // (names that begin with one of these; nullptr: the places, kPlaces)
};
const char* const kItemWords[] = {"IsGet", "Get_", "Item_", "Found", "MagicBean", "LookedMask", "CanEquippedWithMask",
                                  "GatheringTokenGold", nullptr};
const char* const kPeopleWords[] = {"Npc_", "NPC_", "IsNpc", "IsMalonAppear", "Pierre", "Askpierre", "Bonooru", "AskBonooru",
                                    "BlowingOcarinaForBonooru", "HappyMaskSaleMan", "GuidePoe", "ScrubBusiness", "Animal", "Hylia_",
                                    nullptr};
const char* const kCutsceneWords[] = {"HavePlayedEvent.", "Dm_", "DmF_", nullptr};
const char* const kNaviWords[] = {"Navi", "HavePlayedNaviBalloon", nullptr};
const char* const kGameWords[] = {"MiniGame", "Minigame", "HorseRace", nullptr};
const char* const kReadWords[] = {"HaveRead", "Diary", nullptr};
const char* const kObjectWords[] = {"Gimmick", "Appear", "IsAppear", "Enemy", "GossipStone", "WarpPoint", "DungeonWarp", "Unlocked",
                                    "IsTreasureBoxOpen", nullptr};
const char* const kStateWords[] = {"UI_", "UI.", "Area_", "Sequence", "PlayerStatus", "Disable", nullptr};
const char* const kTalkWords[] = {"HaveTalked", nullptr};
const char* const kNoWords[] = {nullptr};
const Category kCategories[] = {{"Places", nullptr},
                                {"Items and rewards found", kItemWords},
                                {"People", kPeopleWords},
                                {"Cutscenes seen", kCutsceneWords},
                                {"Navi's hints", kNaviWords},
                                {"Mini-games", kGameWords},
                                {"Signs and notes read", kReadWords},
                                {"Objects, enemies and switches", kObjectWords},
                                {"Game state", kStateWords},
                                {"Conversations", kTalkWords},
                                {"Other flags", kNoWords}};
constexpr int kNCategories = (int)(sizeof kCategories / sizeof kCategories[0]);
/// the places' first words (the game's spellings, its mistakes too) and their names, in the order they come in the game
const struct {
    const char* word;
    const char* place;
} kPlaces[] = {{"KokiriForest", "Kokiri Forest"}, {"LostWood", "Lost Woods"}, {"Lostwood", "Lost Woods"},
               {"SacredForestMeadow", "Sacred Forest Meadow"}, {"HyruleField", "Hyrule Field"}, {"HrlField", "Hyrule Field"},
               {"Market", "Hyrule Market"}, {"HappyMaskShop", "Hyrule Market"}, {"HyruleCastle", "Hyrule Castle"},
               {"LonLonRanch", "Lon Lon Ranch"}, {"KakarikoVillage", "Kakariko Village"}, {"GraveYard", "Graveyard"},
               {"UnderTheGrave", "Graveyard"}, {"RoyalFamilyTomb", "Graveyard"}, {"MountainTrail", "Death Mountain Trail"},
               {"DeathMountain", "Death Mountain Trail"}, {"GoronCity", "Goron City"}, {"GoronLargePot", "Goron City"},
               {"DarniaDoor", "Goron City"}, {"DeathMountainCrater", "Death Mountain Crater"},
               {"DeathMtCrater", "Death Mountain Crater"}, {"ZoraRiver", "Zora's River"}, {"Zorariver", "Zora's River"},
               {"ZoraDomain", "Zora's Domain"}, {"LakeHylia", "Lake Hylia"}, {"GerudoValley", "Gerudo Valley"},
               {"GerudoFortress", "Gerudo's Fortress"}, {"HountedWasteland", "Haunted Wasteland"},
               {"DesertColossus", "Desert Colossus"}, {"DessertClossus", "Desert Colossus"}, {"HidingHole", "Grottos"},
               {"InsideTheRoom", "Indoors"}};
constexpr int kNPlaces = (int)(sizeof kPlaces / sizeof kPlaces[0]);

/// a name's place in kPlaces (its first word, then '_' or '.'), -1 none
int place_of(const char* name) {
    for (int i = 0; i < kNPlaces; i++) {
        const size_t n = strlen(kPlaces[i].word);
        if (!strncmp(name, kPlaces[i].word, n) && (name[n] == '_' || name[n] == '.' || !name[n])) return i;
    }
    return -1;
}
/// a name's list in kCategories
int category_of(const char* name) {
    if (place_of(name) >= 0) return 0;
    for (int k = 1; k < kNCategories - 1; k++)
        for (const char* const* w = kCategories[k].words; *w; w++)
            if (!strncmp(name, *w, strlen(*w))) return k;
    return kNCategories - 1;
}
/// each flag's list (-1: not in one: a group's, unnamed, a Bool64, a title card), its place, and each list's count: made
/// once, the catalog never changes
std::vector<signed char> flag_list, flag_place;
int list_count[kNCategories];
void sort_flags(const ProgressCatalog* cat) {
    if (flag_list.size() == cat->nflags) return;
    flag_list.assign(cat->nflags, -1), flag_place.assign(cat->nflags, -1);
    std::fill(list_count, list_count + kNCategories, 0);
    for (uint32_t f = 0; f < cat->nflags; f++) {
        if (!cat->flags[f].name || cat->flags[f].kind == PROGRESS_BOOL64 || hos_progress_flag_group(f) >= 0) continue;
        const char* n = progress_flag_name(cat, &cat->flags[f]);
        if (!strncmp(n, "IsVisitLocation.", 16)) continue;
        const int k = category_of(n);
        flag_list[f] = (signed char)k, flag_place[f] = (signed char)place_of(n), list_count[k]++;
    }
}

/// the search's words, lower case
std::vector<std::string> search_words(const char* q) {
    std::vector<std::string> out;
    std::string w;
    for (const char* p = q;; p++) {
        if (!*p || *p == ' ') {
            if (!w.empty()) out.push_back(w), w.clear();
            if (!*p) break;
        } else {
            w += (char)tolower((unsigned char)*p);
        }
    }
    return out;
}
/// every word in the text (lower case)
bool has_words(const std::vector<std::string>& words, std::string text) {
    for (char& ch : text) ch = (char)tolower((unsigned char)ch);
    for (const std::string& w : words)
        if (text.find(w) == std::string::npos) return false;
    return true;
}
std::string found_words;   // (the search the found lines are for)
std::vector<Line> found;   // (its lines, made once a search: build_lines)
int found_count = 0;       // (its lines that matched, the groups and headings around them not counted)

void line_text(const ProgressCatalog* cat, const Line& l, std::string* name, std::string* value, std::string* raw);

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
    if ((int)open_groups.size() != n + 2 + kNCategories) open_groups.assign(n + 2 + kNCategories, 0);
    sort_flags(cat);
    const std::vector<std::string> words = search_words(page_search_text());
    if (!words.empty() && found_words == page_search_text()) {   // (the same search: its lines as found)
        lines = found;
        choice = std::clamp(choice, 0, std::max(0, (int)lines.size() - 1));
        return;
    }
    const bool all = !words.empty();   // (a search: every group and list open, then the lines it finds)
    auto opened = [&](int k) { return all || is_open(k); };
    lines.push_back({kSearch});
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
            if (!opened(g)) continue;
            for (int i = 0; i < hos_progress_group_chapters(g); i++) {   // (each with what to do next under it)
                lines.push_back({kChapter, g, hos_progress_group_chapter(g, i)});
                lines.push_back({kNote, g, hos_progress_group_chapter(g, i)});
            }
            chests(g);
            for (int i = 0; i < hos_progress_group_rewards(g); i++) lines.push_back({kReward, g, 0, hos_progress_group_reward(g, i)});
            std::vector<Line> flags;
            for (int i = 0; i < hos_progress_group_flags(g); i++) flags.push_back({kFlag, g, hos_progress_group_flag(g, i)});
            std::stable_sort(flags.begin(), flags.end(), by_step);
            lines.insert(lines.end(), flags.begin(), flags.end());
            std::vector<Line> shown;   // (the rest of its maps' flags: listed, left as they are)
            for (int i = 0; i < hos_progress_group_shown(g); i++) {
                Line l{kFlag, g, hos_progress_group_shown_flag(g, i)};
                l.left = true;
                shown.push_back(l);
            }
            if (!shown.empty()) {
                std::stable_sort(shown.begin(), shown.end(), by_name);
                lines.push_back({kSubhead, g, 0, nullptr, nullptr, false, "Left as they are by its switch: rooms, fights, records"});
                lines.insert(lines.end(), shown.begin(), shown.end());
            }
        }
    }
    lines.push_back({kHeading, -1, 0, nullptr, nullptr, false, "Everything else"});
    lines.push_back({kOtherGroup, n});
    if (opened(n)) chests(n);
    auto visit = [&](uint32_t f) { return !strncmp(name_of(f), "IsVisitLocation.", 16); };
    lines.push_back({kOtherGroup, n + 1});   // (the areas' title cards seen, the overworld's: a dungeon's is its group's)
    if (opened(n + 1)) {
        std::vector<Line> out;
        for (uint32_t f = 0; f < cat->nflags; f++)
            if (cat->flags[f].name && hos_progress_flag_group(f) < 0 && visit(f)) out.push_back({kFlag, -1, f});
        std::stable_sort(out.begin(), out.end(), by_name);
        lines.insert(lines.end(), out.begin(), out.end());
    }
    for (int k = 0; k < kNCategories; k++) {   // (every other named flag, in its list: sort_flags)
        if (!list_count[k]) continue;
        lines.push_back({kOtherGroup, n + 2 + k});
        if (!opened(n + 2 + k)) continue;
        std::vector<Line> out;
        for (uint32_t f = 0; f < cat->nflags; f++)
            if (flag_list[f] == k) out.push_back({kFlag, -1, f});
        if (k == 0) {   // (the places in the game's order, each under its name)
            std::stable_sort(out.begin(), out.end(), [&](const Line& x, const Line& y) {
                const char *px = kPlaces[flag_place[x.flag]].place, *py = kPlaces[flag_place[y.flag]].place;
                int ix = 0, iy = 0;
                while (strcmp(kPlaces[ix].place, px)) ix++;
                while (strcmp(kPlaces[iy].place, py)) iy++;
                return ix != iy ? ix < iy : strcmp(name_of(x.flag), name_of(y.flag)) < 0;
            });
            const char* at = nullptr;
            for (const Line& l : out) {
                const char* place = kPlaces[flag_place[l.flag]].place;
                if (!at || strcmp(at, place)) lines.push_back({kSubhead, -1, 0, nullptr, nullptr, false, at = place});
                lines.push_back(l);
            }
            continue;
        }
        std::stable_sort(out.begin(), out.end(), by_name);
        lines.insert(lines.end(), out.begin(), out.end());
    }
    if (all) {   // (the search: the lines that hold every word, under their group and heading; made once a search)
        std::vector<Line> kept;
        kept.push_back(lines[0]);
        int heading = -1, group = -1, count = 0;
        bool heading_in = false, group_in = false;
        for (size_t i = 1; i < lines.size(); i++) {
            const Line& l = lines[i];
            if (l.kind == kHeading) {
                heading = (int)i, heading_in = false, group = -1;
                continue;
            }
            if (l.kind == kSubhead || l.kind == kNote) continue;
            std::string name, value, raw;
            line_text(cat, l, &name, &value, &raw);
            const bool hit = has_words(words, name + " " + raw);
            const bool is_group = l.kind == kGroup || l.kind == kOtherGroup;
            if (is_group) group = (int)i, group_in = false;
            if (!hit) continue;
            if (!heading_in && heading >= 0) kept.push_back(lines[heading]), heading_in = true;
            if (!is_group && !group_in && group >= 0) kept.push_back(lines[group]), group_in = true;
            if (is_group) group_in = true;
            kept.push_back(l), count++;
            if (l.kind == kChapter && i + 1 < lines.size() && lines[i + 1].kind == kNote) kept.push_back(lines[i + 1]);
        }
        found = lines = kept, found_words = page_search_text(), found_count = count;
    }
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
    case kOtherGroup: {
        const int k = l.group - hos_progress_groups() - 2;
        *name = l.group == hos_progress_groups() ? "Overworld chests" : l.group == hos_progress_groups() + 1 ? "Areas visited (title cards)"
              : k >= 0 && k < kNCategories ? std::string(kCategories[k].label) + "  (" + std::to_string(list_count[k]) + ")" : "Other flags";
        *value = "";
        return;
    }
    case kSearch:
        *name = "Search", *value = page_search_text();
        return;
    case kChapter: {
        const char* chapter = progress_flag_name(cat, &cat->flags[l.flag]);
        const char* title = hos_progress_step_text(l.flag, 0, 0);   // (the quest log's name for it)
        *name = "Chapter: " + (*title ? std::string(title) : readable(strncmp(chapter, "Step_", 5) ? chapter : chapter + 5));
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

/// an Enum flag's value as its index among its values (*count how many), -1 not known
int enum_at(const ProgressCatalog* cat, uint32_t f, int* count) {
    int32_t v = 0;
    const ProgressFlag& pf = cat->flags[f];
    *count = 0;
    if (pf.kind != PROGRESS_ENUM || pf.chapter < 0 || !hos_progress_value(f, &v)) return -1;
    const ProgressEnum& e = cat->chapters[pf.chapter];
    *count = (int)e.count;
    for (uint32_t j = 0; j < e.count; j++)
        if (cat->values[e.first + j].hash == (uint32_t)v) return (int)j;
    return -1;
}

/// a step's name in words ("Step 05", "Not ready")
std::string step_name(const ProgressCatalog* cat, uint32_t f, int at) {
    const ProgressEnum& e = cat->chapters[cat->flags[f].chapter];
    return at >= 0 && at < (int)e.count ? readable(cat->text + cat->values[e.first + at].name) : "?";
}

/// what a chapter's step says to do next in the game's quest log, else what has happened there ("" neither)
std::string step_words(uint32_t f, int at) {
    const char* next = hos_progress_step_text(f, at, 2);
    return *next ? next : hos_progress_step_text(f, at, 1);
}

/// an item's icon by its name or the other spellings the game's icons use (Item_X as Weapon_X, Armor_Adult_X,
/// Armor_Child_X, Armor_X, Obj_X): the name found, "" none
std::string item_icon(const char* item) {
    ImTextureData* t = nullptr;
    float uv[4];
    if (!item || !*item) return "";
    if (ui::icon(item, &t, uv)) return item;
    const char* rest = !strncmp(item, "Item_", 5) ? item + 5 : nullptr;
    for (const char* pre : {"Weapon_", "Armor_Adult_", "Armor_Child_", "Armor_", "Obj_", "Item_"}) {
        if (!rest) break;
        const std::string n = std::string(pre) + rest;
        if (ui::icon(n.c_str(), &t, uv)) return n;
    }
    if (rest && !strncmp(rest, "Gauntlet_Goron", 14) && ui::icon("Armor_Child_Gauntlet_Goron", &t, uv)) return "Armor_Child_Gauntlet_Goron";
    return "";
}

/// a line's icon (ui::icon's names: the pouch names, Item_Melody_*, MapIcon*, Heart): an item's own (a reward, a chest's drop, a dungeon's key, map or compass), a song's
/// symbol, a side quest's map marker, a chest or a heart container; "" none
std::string line_icon(const ProgressCatalog* cat, const Line& l) {
    switch (l.kind) {
    case kGroup: {
        static const struct { const char* label; const char* icon; } kMarks[] = {
            {"Great Fairies", "MapIconGreatFairy"}, {"Running race", "MapIconRunningRace"}, {"Diving game", "MapIconDiving"},
            {"Fishing", "MapIconFishing"}, {"Target shooting", "MapIconTarget"}, {"Masks", "MapIconMaskShop"},
            {"Poe hunting", "MapIconGhostShop"}, {"Gerudo Training Ground", "MapIconTraining"}, {"Boss rush", "MapIconBoss"},
            {"Scarecrow", "Item_Melody_Scarecrow"}, {"Ganon", "MapIconBoss"}, {"Richard (the dog)", "MapIconSkullKid"}};
        const char* label = hos_progress_group_label(l.group);
        for (const auto& m : kMarks)
            if (!strcmp(label, m.label)) return m.icon;
        for (int i = 0; i < hos_progress_group_rewards(l.group); i++) {   // (else the first of its items with a picture)
            const std::string n = item_icon(hos_progress_group_reward(l.group, i));
            if (!n.empty()) return n;
        }
        return "MapIconBoss";
    }
    case kReward:
        return item_icon(l.item);
    case kChest: {
        const std::string n = item_icon(l.item);
        return n.empty() ? "MapIconTreasure" : n;
    }
    case kFlag: {
        const char* n = progress_flag_name(cat, &cat->flags[l.flag]);
        if (!n || !*n) return "";
        if (strstr(n, "HeartContainer") || strstr(n, "MaxLife")) return "Heart";
        if (strstr(n, "BossKey")) return "Item_Dungeon_BossKey";
        if (strstr(n, "SmallKey") || strstr(n, "KeyNum")) return "Item_Dungeon_SmallKey";
        if (strstr(n, "Compass")) return "Item_Dungeon_Compass";
        if (strstr(n, "DungeonMap") || strstr(n, ".Map") || strstr(n, "HasMap")) return "Item_Dungeon_Map";
        if (strstr(n, "TreasureBox") || strstr(n, "TBox")) return "MapIconTreasure";
        if (strstr(n, "Defeat") && strstr(n, "Boss")) return "MapIconBoss";
        return "";
    }
    default:
        return "";
    }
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
    case kSearch:
        if (!dir) page_search_start();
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
        if (lines[k].kind != kHeading && lines[k].kind != kNote && lines[k].kind != kSubhead) return k;
    return i;
}
/// the previous or next group's line
int step_group(int i, int dir) {
    for (int k = i + dir; k >= 0 && k < (int)lines.size(); k += dir)
        if (lines[k].kind == kGroup || lines[k].kind == kOtherGroup) return k;
    return i;
}

/// the lines above t that hold it: its group's (or list's) line, then the sub-heading it is under (a place, a group's flags
/// left as they are). They stay pinned over the lines while t is the top one, so a long list's name, and its fold, stay in
/// sight. How many (at most 2)
int holders(int t, int out[2]) {
    if (t <= 0 || t >= (int)lines.size()) return 0;
    const LineKind own = lines[t].kind;
    if (own == kHeading || own == kGroup || own == kOtherGroup || own == kSearch) return 0;
    int sub = -1;
    for (int k = t - 1; k >= 0; k--) {
        const LineKind kind = lines[k].kind;
        if (kind == kHeading || kind == kSearch) return 0;
        if (kind == kSubhead && sub < 0 && own != kSubhead) sub = k;
        if (kind == kGroup || kind == kOtherGroup) {
            out[0] = k;
            if (sub >= 0) out[1] = sub;
            return sub >= 0 ? 2 : 1;
        }
    }
    return 0;
}

/// the strip under the lines: what the chosen line is, in more words. A chapter: its step, what has happened there and the
/// steps either side (the game's quest log); a group: what its switch does and where its chapters are; else the game's name
void draw_detail(ui::Ctx& c, const ProgressCatalog* cat, const Line* l, float x0, float x1, float top, float bottom) {
    const float s = c.s, w = x1 - x0 - 28 * s;
    c.d->AddRectFilled(ImVec2(x0, top), ImVec2(x1, bottom), ui::alpha(ui::kCellName, 0.45f), 4 * s);
    if (!l || !cat) return;
    float y = top + 10 * s;
    const float tx = x0 + 14 * s;
    auto line = [&](ImFont* f, float px, ImU32 ink, const std::string& t) {
        if (y + px * s > bottom - 4 * s || t.empty()) return;
        c.d->PushClipRect(ImVec2(x0, top), ImVec2(x1, bottom - 4 * s), true);
        y += ui::para(c, f, px * s, ImVec2(tx, y), ink, t.c_str(), w) + 4 * s;
        c.d->PopClipRect();
    };
    std::string name, value, raw;
    if (l->kind == kChapter || l->kind == kNote) {
        int count = 0;
        const int at = enum_at(cat, l->flag, &count);
        line_text(cat, Line{kChapter, l->group, l->flag}, &name, &value, &raw);
        line(c.f.strong, 15, ui::kInkBright, name + (at >= 0 ? ": " + step_name(cat, l->flag, at) + " (" + std::to_string(at + 1) +
                                                                     " of " + std::to_string(count) + ")" : ""));
        const char* happened = hos_progress_step_text(l->flag, at, 1);
        line(c.f.body, 14, ui::kInk, *happened ? happened : "The game's quest log has no words for this step.");
        std::string around;
        if (at > 0) around += "Before, " + step_name(cat, l->flag, at - 1) + ": " + step_words(l->flag, at - 1);
        if (at >= 0 && at + 1 < count)
            around += std::string(around.empty() ? "" : "   ") + "After, " + step_name(cat, l->flag, at + 1) + ": " + step_words(l->flag, at + 1);
        line(c.f.body, 13, ui::kDim, around);
        return;
    }
    if (l->kind == kGroup) {
        line(c.f.strong, 15, ui::kInkBright, hos_progress_group_label(l->group));
        line(c.f.body, 14, ui::kInk, "Done sets its chapters to where it ends, sets its flags, opens the chests that matter and gives its "
                                     "items; Not done undoes them. Open it to set each one by hand.");
        std::string now;
        for (int i = 0; i < hos_progress_group_chapters(l->group); i++) {
            const uint32_t f = hos_progress_group_chapter(l->group, i);
            int count = 0;
            const int at = enum_at(cat, f, &count);
            line_text(cat, Line{kChapter, l->group, f}, &name, &value, &raw);
            const std::string words = at >= 0 ? step_words(f, at) : "";
            now += std::string(now.empty() ? "Now: " : "   ") + name.substr(name.find(':') + 2) + ", " +
                   (at >= 0 ? step_name(cat, f, at) : "?") + (words.empty() ? "" : ": " + words);
        }
        line(c.f.body, 13, ui::kDim, now);
        return;
    }
    if (l->kind == kSearch) {
        line(c.f.strong, 15, ui::kInkBright, "Search");
        line(c.f.body, 14, ui::kInk, "Type part of a name: a group, a chapter, an item, a flag's words or the game's own name. The lines "
                                     "shown are the ones that hold every word typed, from every group and list.");
        line(c.f.body, 13, ui::kDim, page_search_typing() ? "Enter keeps the search, Esc puts it back as it was."
                                                          : "Confirm types; Back clears the search.");
        return;
    }
    line_text(cat, *l, &name, &value, &raw);
    line(c.f.strong, 15, ui::kInkBright, name);
    if (l->kind == kFlag && l->left)
        line(c.f.body, 14, ui::kInk, std::string("Part of ") + hos_progress_group_label(l->group) +
                                         "'s maps; its switch leaves this as it is (where Link is, a room's switches, a fight, a record). "
                                         "Set it here by hand.");
    if (l->kind == kChest || l->kind == kFlag) {
        const ProgressFlag& pf = cat->flags[l->flag];
        static const char* const kinds[] = {"On or off", "A number", "One of its values", "On or off (by a placement's id)"};
        const char* kind = pf.kind < 4 ? kinds[pf.kind] : "";
        line(c.f.body, 13, ui::kDim, (raw.empty() ? std::string() : "The game's name: " + raw + ".   ") + kind +
                                         (pf.kept ? "; kept in the save" : "; not kept: the game resets it"));
    } else if (l->kind == kReward) {
        line(c.f.body, 13, ui::kDim, "Given or taken through the Inventory editor, as it does it (" + raw + ").");
    }
}

/// the mouse on the scroll bar: a press on it or near it takes it (on the thumb, held where it was taken; on the track,
/// the thumb's middle to the cursor), and while the button is held the lines follow, the choice kept among the lines shown
/// (under the at most 2 pinned). Whether the bar has the mouse now
bool scroll_bar_mouse(bool mouse, const MkwVkPointer& ptr, int mx, int my, bool& changed) {
    const int n = (int)lines.size();
    const float span = scroll.bottom - scroll.top;
    const bool usable = mouse && n > rows_shown && span > 0;
    const bool hover = usable && std::abs((float)mx - scroll.x) <= scroll.reach && my >= scroll.top - scroll.reach &&
                       my <= scroll.bottom + scroll.reach;
    if (hover != scroll.hover) scroll.hover = hover, changed = true;
    if (!usable || !(ptr.held & HOS_MOUSE_LEFT)) {
        if (scroll.drag) scroll.drag = false, changed = true;
        if (!usable || !(ptr.pressed & HOS_MOUSE_LEFT)) return false;   // (a press and its release within one tick: still a click)
    }
    const float t0 = scroll.top + span * first_line / n, t1 = scroll.top + span * (first_line + rows_shown) / n;
    if ((ptr.pressed & HOS_MOUSE_LEFT) && hover) scroll.drag = true, scroll.grab = my >= t0 && my <= t1 ? my - t0 : (t1 - t0) * .5f;
    if (!scroll.drag) return false;
    const int to = std::clamp((int)std::lround((my - scroll.grab - scroll.top) * n / span), 0, std::max(0, n - rows_shown));
    const int lo = to, hi = std::min(n - 1, std::max(to, to + rows_shown - 3));
    if (to != first_line || choice < lo || choice > hi) {
        first_line = to, choice = std::clamp(choice, lo, hi), changed = true;
        const LineKind k = lines[choice].kind;
        if (k == kHeading || k == kSubhead || k == kNote) {   // (on a line that is no choice: the next that is, else the one before)
            const int next = step_line(choice, 1);
            choice = next > choice && next <= hi ? next : step_line(choice, -1);
        }
    }
    if (!(ptr.held & HOS_MOUSE_LEFT)) scroll.drag = false;
    return true;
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

void progress_page_prepare() { hos_progress_read(); }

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
    const float pitch = 30 * s, detail_h = 104 * s, bottom = bar - 18 * s - detail_h;   // (the detail strip under the lines)
    rows_shown = std::max(1, (int)((bottom - y) / pitch));
    const int nlines = (int)lines.size();
    first_line = std::clamp(first_line, 0, std::max(0, nlines - rows_shown));
    if (choice < first_line) first_line = choice;
    int pins[2];   // (the top line's holders, pinned in the first rows: its group's line, its sub-heading)
    int npins = holders(first_line, pins);
    while (first_line < choice && choice >= first_line + rows_shown - npins) npins = holders(++first_line, pins);
    ImTextureData* any_icon = nullptr;
    float any_uv[4];
    const bool with_icons = ui::icon("MapIconTreasure", &any_icon, any_uv);   // (the icons are made: ui::icon, from the game's files)
    c.d->PushClipRect(ImVec2(left - 8 * s, y - 4 * s), ImVec2(right + 8 * s, bottom), true);
    auto draw_row = [&](int i, int slot) {   // (line i in row slot)
        const Line& l = lines[i];
        const float ry = y + slot * pitch, my = ry + (pitch - 4 * s) * .5f;
        if (l.kind == kHeading) {
            ui::text_mid(c, c.f.heading, 18 * s, left + 2 * s, my, ui::kGoldHi, l.text);
            return;
        }
        if (l.kind == kSubhead) {   // (a small heading inside a list: a place, a group's flags left as they are)
            ui::text_mid(c, c.f.strong, 13.5f * s, left + 34 * s, my, ui::kDim, l.text);
            return;
        }
        if (l.kind == kSearch) {   // (the search: what was typed, the caret while it has the keyboard, how many found)
            const bool sel = i == choice, typing = page_search_typing();
            const char* q = page_search_text();
            const ImVec2 a(left, ry), b(right, ry + pitch - 4 * s);
            c.d->AddRectFilled(a, b, sel || typing ? ui::kCellNameSel : ui::kCellName, 3 * s);
            float tx = a.x + 10 * s;
            tx += ui::text_mid(c, c.f.strong, 15 * s, tx, my, sel ? ui::kInkBright : ui::kInk, "Search") + 16 * s;
            const ImVec2 f0(tx - 6 * s, a.y + 3 * s), f1(b.x - 140 * s, b.y - 3 * s);
            c.d->AddRectFilled(f0, f1, ui::rgba(0, 0, 0, typing ? 150 : 90), 3 * s);
            c.d->PushClipRect(f0, f1, true);
            if (*q || typing) {
                ui::text_mid(c, c.f.body, 15 * s, tx, my, ui::kInkBright, q);
                if (typing) {
                    const std::string before(q, (size_t)std::clamp(page_search_caret(), 0, (int)strlen(q)));
                    const float cx = tx + (before.empty() ? 0 : ui::size_of(c.f.body, 15 * s, before.c_str()).x);
                    c.d->AddRectFilled(ImVec2(cx, my - 9 * s), ImVec2(cx + 2 * s, my + 9 * s), ui::kGoldHi);
                }
            } else {
                ui::text_mid(c, c.f.body, 15 * s, tx, my, ui::kDim, "a name or part of one: Confirm to type");
            }
            c.d->PopClipRect();
            if (*q) {
                const std::string n = found_count == 1 ? "1 found" : std::to_string(found_count) + " found";
                ui::text_mid_right(c, c.f.strong, 14 * s, b.x - 10 * s, my, found_count ? ui::kSoft : ui::kGoldHi, n.c_str());
            }
            if (sel) ui::glow(c, a, b);
            if ((int)cells.size() < (int)lines.size()) cells.resize(lines.size());
            cells[i] = {};
            hits.add(a.x, a.y, b.x, b.y, menu_hit::kListLine, i, b.x, b.x);
            return;
        }
        if (l.kind == kNote) {   // (under a chapter: what its step says to do next, in the game's words)
            int count = 0;
            const int at = enum_at(cat, l.flag, &count);
            const std::string words = at >= 0 ? step_words(l.flag, at) : "";
            c.d->PushClipRect(ImVec2(left + 60 * s, ry), ImVec2(right - 8 * s, ry + pitch), true);
            ui::text_mid(c, c.f.body, 13.5f * s, left + 62 * s, my - 3 * s, ui::kSoft,
                         words.empty() ? "(the quest log says nothing here)" : ("Next: " + words).c_str());
            c.d->PopClipRect();
            return;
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
        if (with_icons && l.kind != kOtherGroup && l.kind != kChapter) {   // (the game's own picture of it, its place kept when it has none)
            const float sz = pitch - 8 * s;
            ImTextureData* tex = nullptr;
            float uv[4];
            const std::string n = line_icon(cat, l);
            if (!n.empty() && ui::icon(n.c_str(), &tex, uv))
                c.d->AddImage(tex->GetTexRef(), ImVec2(tx, my - sz * .5f), ImVec2(tx + sz, my + sz * .5f), ImVec2(uv[0], uv[1]),
                              ImVec2(uv[2], uv[3]));
            tx += sz + 8 * s;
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
    };
    for (int k = 0; k < rows_shown - npins && first_line + k < nlines; k++) draw_row(first_line + k, npins + k);
    if (npins) {   // (the pinned: over a shade of their own, a line under them; a click on the group's line folds it)
        c.d->AddRectFilled(ImVec2(left - 8 * s, y - 4 * s), ImVec2(right + 8 * s, y + npins * pitch - 2 * s), ui::rgba(0, 0, 0, 70));
        for (int k = 0; k < npins; k++) draw_row(pins[k], k);
        const float ly = y + npins * pitch - 2 * s;
        c.d->AddLine(ImVec2(left, ly), ImVec2(right, ly), ui::alpha(ui::kGoldHi, 0.45f), 1.5f * s);
    }
    c.d->PopClipRect();
    scroll.x = right + 16 * s, scroll.top = y, scroll.bottom = y + rows_shown * pitch - 4 * s, scroll.reach = 12 * s;
    page_scroll_bar(c, scroll.x, scroll.top, scroll.bottom, nlines, rows_shown, (float)first_line);
    if ((scroll.hover || scroll.drag) && nlines > rows_shown) {   // (under the mouse: its thumb wider, to take)
        const float span = scroll.bottom - scroll.top, t0 = scroll.top + span * first_line / nlines,
                    t1 = scroll.top + span * (first_line + rows_shown) / nlines;
        c.d->AddRectFilled(ImVec2(scroll.x - 4 * s, t0), ImVec2(scroll.x + 4 * s, t1), scroll.drag ? ui::kGoldHi : ui::kAccent, 3 * s);
    }
    draw_detail(c, cat, choice < (int)lines.size() ? &lines[choice] : nullptr, left - 8 * s, right + 8 * s, bottom + 8 * s,
                bottom + 8 * s + detail_h);
    if (asking) {
        draw_question(c, pending);
        const ui::Prompt ask[] = {{ui::kConfirm, "Keep"}, {ui::kBack, "Put back"}};
        ui::prompt_bar(c, ask, 2);
        return;
    }
    if (page_search_typing()) {   // (the search has the keyboard: the menu's text field takes the keys)
        const ui::Prompt typing[] = {{ui::kConfirm, "Done"}, {ui::kBack, "Put back"}};
        ui::prompt_bar(c, typing, 2);
        return;
    }
    const Line* l = choice < (int)lines.size() ? &lines[choice] : nullptr;
    if (l && l->kind == kSearch) {
        const ui::Prompt search[] = {{ui::kUpDown, "Move"}, {ui::kConfirm, "Type"},
                                     {ui::kBack, *page_search_text() ? "Clear search" : "Back"}};
        ui::prompt_bar(c, search, 3);
        return;
    }
    const bool on_group = l && (l->kind == kGroup || l->kind == kOtherGroup);
    std::string step;
    bool step_back = false, step_on = false;
    const bool steps = l && stepper(cat, *l, &step, &step_back, &step_on);
    const bool is_int = steps && cat->flags[l->flag].kind == PROGRESS_INT;
    const char* confirm = !l ? "" : l->kind == kGroup ? (hos_progress_group_state(l->group) == PROGRESS_GROUP_DONE ? "Undo all" : "Do all")
                        : l->kind == kOtherGroup ? "Open" : is_int ? "" : steps ? (step_on ? "To the last step" : "To the first step")
                        : "Toggle";
    ui::Prompt prompts[5] = {{ui::kUpDown, "Move"}, {ui::kLeftRight, on_group ? "Fold" : steps ? "Step" : "Change"},
                             {ui::kTabs, "Group"}, {ui::kConfirm, confirm},
                             {ui::kBack, *page_search_text() ? "Clear search" : "Back"}};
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
    const bool on_bar = scroll_bar_mouse(mouse, ptr, mx, my, changed);
    if (mouse) {
        const menu_hit::Hit hit = hits.at((float)mx, (float)my);
        if ((ptr.pressed & HOS_MOUSE_LEFT) && !on_bar && hit.part == menu_hit::kListLine && hit.index >= 0 && hit.index < (int)lines.size()) {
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
            } else if (l.kind == kSearch) {   // (the search line: the keyboard to it)
                page_search_start();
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
    if (back && *page_search_text()) {   // (a search shown: Back clears it first)
        page_search_clear();
        choice = 0, changed = true;
        return false;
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
void hos_progress_read(void) { if (P() && P()->read) P()->read(); }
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
int hos_progress_group_shown(int g) { return P() && P()->group_shown ? P()->group_shown(g) : 0; }
uint32_t hos_progress_group_shown_flag(int g, int i) { return P() && P()->group_shown_flag ? P()->group_shown_flag(g, i) : 0; }
int hos_progress_flag_group(uint32_t flag) { return P() ? P()->flag_group(flag) : -1; }
int hos_progress_pending(void) { return P() ? P()->pending() : 0; }
void hos_progress_keep(void) { if (P()) P()->keep(); }
int hos_progress_put_back(void) { return P() ? P()->put_back() : 0; }
const char* hos_progress_status(void) { return P() ? P()->status() : ""; }
const char* hos_progress_step_text(uint32_t flag, int step, int which) { return P() ? P()->step_text(flag, step, which) : ""; }
}
#endif
