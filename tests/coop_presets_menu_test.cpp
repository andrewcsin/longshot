// The Room rules page's Preset row, as gpu/vk/vk_menu.cpp has it (tests/test_coop_presets.py cuts the real functions out of the source and includes them
// here, with the registry the host gives the menu: host/coop_state.c itself): the page's order, what each preset makes of every row, the arrows round Custom, the
// preset a change leaves, and what is not the preset's. No GPU, window, game or network.
#include MENU_CUT
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)

namespace cp = coop_presets;

// the page, as the menu lists it: a row's name at each place of the editable page
static const Row& at(int i) { return menu_row(tab_row_to_global(TAB_RULES, i)); }
static Row& page_row(const char* name) {
    for (int i = 0; i < tab_row_count(TAB_RULES); i++)
        if (!std::strcmp(at(i).name, name)) return const_cast<Row&>(at(i));
    std::fprintf(stderr, "FAIL: no row %s on the page\n", name);
    std::exit(1);
}
static CoopFeatureRow& feature(int id) {
    for (int i = 0; i < coop_feature_count; i++)
        if (coop_feature_rows[i].def.id == id) return coop_feature_rows[i];
    std::fprintf(stderr, "FAIL: no row for rule %d\n", id);
    std::exit(1);
}
static int* const kCategory[cp::kCategories] = {&opts.coop_progress, &opts.coop_items, &opts.coop_songs, &opts.coop_quest, &opts.coop_keys, &opts.coop_rupees, &opts.coop_ammo};

// Every row off the value any preset gives it, as a maker's own page can be: the categories the other way, every rule at its largest value
static void dirty() {
    for (int i = 0; i < cp::kCategories; i++) *kCategory[i] = cp::kCategoryDefault[i] == 0 ? 1 : 0;
    for (int i = 0; i < coop_feature_count; i++) coop_feature_rows[i].value = coop_feature_rows[i].def.hi;
    opts.coop = 1;
    opts.coop_preset = detect_coop_preset();
}

int main() {
    coop_feature_init();
    CHECK(coop_feature_count > 20);   // the real registry's labelled rules
    // ---- the page's order: Preset first, then Mode, then the rest as before (every row once)
    static const char* const fixed[] = {"Preset", nullptr, "Progress", "Items", "Songs", "Quest items", "Small keys", "Rupees", "Ammunition", "Co-op at start"};
    const int n = tab_row_count(TAB_RULES);
    CHECK(n == (int)(sizeof fixed / sizeof fixed[0]) - 1 + coop_feature_count);
    CHECK(!std::strcmp(at(0).name, "Preset") && !std::strcmp(at(1).name, "Mode") && at(1).value == &feature(80).value);
    for (int i = 2; i < 10; i++) CHECK(!std::strcmp(at(i).name, fixed[i]));
    static int seen[kRows + HOS_COOP_FEATURES];
    for (int i = 0; i < n; i++) {
        const int g = tab_row_to_global(TAB_RULES, i);
        CHECK(g >= 0 && g < kRows + coop_feature_count);
        CHECK(menu_row(g).tab == TAB_RULES);
        CHECK(++seen[g] == 1);   // no row twice
    }
    for (int g = 0; g < kRows + coop_feature_count; g++) CHECK(!!seen[g] == (menu_row(g).tab == TAB_RULES));   // none left out
    // ---- the row
    Row& preset = page_row("Preset");
    CHECK(preset.value == &opts.coop_preset && preset.lo == 0 && preset.hi == cp::kCustom && preset.step == 1 && !preset.restart && preset.preset_exempt);
    CHECK(preset.text && preset.help && preset.hint);
    static const char* const names[] = {"Co-op classic", "Shared world", "Down but not out", "PvP: Quick duel", "PvP: Native", "Custom"};
    for (int v = 0; v <= cp::kCustom; v++) {
        CHECK(!std::strcmp(preset.text(v), names[v]));
        CHECK(preset.hint(v, -1) && std::strlen(preset.hint(v, -1)) > 40 && std::strlen(preset.hint(v, -1)) < 256);
        for (int k = 0; k < v; k++) CHECK(std::strcmp(preset.hint(v, -1), preset.hint(k, -1)));
    }
    CHECK(!preset.hint(cp::kCustom + 1, -1) && !preset.hint(-1, -1));
    CHECK(std::strstr(preset.hint(cp::kPvpQuickDuel, -1), "HOS_COOP_PVP_NATIVE=1") && std::strstr(preset.hint(cp::kPvpNative, -1), "HOS_COOP_PVP_NATIVE=1"));   // (what this build does with a duel)
    CHECK(std::strstr(preset.hint(cp::kSharedWorld, -1), "Bosses are not shared") && std::strlen(preset.help) < 256);
    // ---- the page as it starts (every row at its registry default) is Co-op classic
    opts.coop_preset = detect_coop_preset();
    CHECK(opts.coop_preset == cp::kClassic);
    // ---- each preset: arrows from a page that is off every value, and the page after it is the table, whole and nothing else
    for (int p = 0; p < cp::kCount; p++) {
        dirty();
        CHECK(opts.coop_preset == cp::kCustom);
        const int before = g_saves;
        set_row(preset, p, 1);   // (from a page that is Custom a Right goes to the first preset, and on: set_row takes the value asked for)
        CHECK(g_saves == before + 1);   // one save for the whole page: the room is told once
        CHECK(opts.coop_preset == p);
        for (int i = 0; i < cp::kCategories; i++) CHECK(*kCategory[i] == cp::kCategoryDefault[i]);
        for (int i = 0; i < coop_feature_count; i++) {
            const CoopFeatureRow& f = coop_feature_rows[i];
            CHECK(f.value == cp::value(p, f.def.id, f.def.def));
            CHECK(f.value >= f.def.lo && f.value <= f.def.hi);
        }
        CHECK(opts.coop == 1);   // Co-op at start is the game's own, not the preset's
        CHECK(opts.coop_preset == detect_coop_preset());
    }
    // ---- what a preset is not: the page's other rows and the keys that have no row stay as they were
    dirty();
    opts.coop = 1;
    opts.coop_labels = 2, opts.coop_notices = 0, opts.coop_direct = 2;
    set_row(preset, cp::kPvpNative, 1);
    CHECK(opts.coop == 1 && opts.coop_labels == 2 && opts.coop_notices == 0 && opts.coop_direct == 2);
    // ---- the arrows: Right, Left, round the end and round Custom
    set_row(preset, cp::kClassic, 1);
    set_row(preset, opts.coop_preset - 1, -1);   // Left from Co-op classic
    CHECK(opts.coop_preset == cp::kPvpNative);
    set_row(preset, opts.coop_preset + 1, 1);   // Right from PvP: Native
    CHECK(opts.coop_preset == cp::kClassic);
    set_row(preset, opts.coop_preset + 1, 1);
    CHECK(opts.coop_preset == cp::kSharedWorld);
    // a change makes it Custom, and Right from Custom is the first preset, Left the last (Custom is only what the rows are)
    CHECK(feature(72).value == 1);
    set_row(page_row("Friend names"), 0, -1);
    CHECK(opts.coop_preset == cp::kCustom && feature(72).value == 0 && feature(48).value == 3);   // (the rest of the page as the preset made it)
    set_row(preset, opts.coop_preset + 1, 1);
    CHECK(opts.coop_preset == cp::kClassic && feature(72).value == 1 && feature(48).value == 0);
    set_row(page_row("Friend names"), 0, -1);
    CHECK(opts.coop_preset == cp::kCustom);
    set_row(preset, opts.coop_preset - 1, -1);
    CHECK(opts.coop_preset == cp::kPvpNative);
    // changing it back is the preset again (it is what the rows add up to)
    set_row(preset, cp::kSharedWorld, 1);
    set_row(page_row("Friend names"), 0, -1);
    CHECK(opts.coop_preset == cp::kCustom);
    set_row(page_row("Friend names"), 1, 1);
    CHECK(opts.coop_preset == cp::kSharedWorld);
    // a category row too, and the boss bit by hand (the preset leaves it to the maker)
    set_row(page_row("Rupees"), 2, 1);
    CHECK(opts.coop_preset == cp::kCustom && opts.coop_rupees == 2);
    set_row(page_row("Rupees"), 0, -1);
    CHECK(opts.coop_preset == cp::kSharedWorld);
    set_row(page_row("Shared world"), 35, 1);
    CHECK(opts.coop_preset == cp::kCustom && feature(48).value == 35);
    // every Down but not out row the maker can change makes it Custom, and the rows of a preset are the same whichever way it was reached
    set_row(preset, cp::kDownedButNotOut, 1);
    for (int id : {56, 58, 59, 61, 62, 99}) {
        CoopFeatureRow& f = feature(id);
        const int was = f.value;
        set_row(f.row, was == f.def.hi ? was - 1 : was + 1, 1);
        CHECK(opts.coop_preset == cp::kCustom);
        set_row(f.row, was, -1);
        CHECK(opts.coop_preset == cp::kDownedButNotOut);
    }
    // ---- the file's line is not trusted: the page is what it adds up to
    opts.coop_preset = cp::kPvpQuickDuel;   // (a line of the options file that says so)
    opts.coop_preset = detect_coop_preset();
    CHECK(opts.coop_preset == cp::kDownedButNotOut);
    // ---- the key: coop_preset, like the page's others
    bool keyed = false;
    for (const auto& o : coop_options) keyed |= o.value == &opts.coop_preset && !std::strcmp(o.key, "coop_preset");
    CHECK(keyed);
    CHECK(!std::strcmp(row_key(preset, "preset"), "coop_preset"));
    // ---- a signed room's page (read only): no Preset row, only the signed terms
    coop_rules_readonly = true;
    CHECK(tab_row_count(TAB_RULES) == coop_terms_count);
    coop_rules_readonly = false;
    std::puts("PASS: the Preset row is first on the page above Mode; each preset sets the categories and every rule row to its table; Co-op at start and the other rows stay; the arrows go round Custom; a change makes it Custom and changing it back restores the name; the file's line is not trusted");
    return 0;
}
