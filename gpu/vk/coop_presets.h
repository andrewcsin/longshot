// (longshot) The Room rules page's presets (docs/coop.md, "Room presets"): named sets of the values the page's rows take, for the rooms this game makes.
// A preset is the maker's convenience and nothing else: it is not a rule, it is not signed or sent, and the room's own consent is as it was. Picking one
// sets the seven categories to the registry's defaults and every labelled rule row to the value the preset names, or to the row's default when it names none;
// the Room rules page's other settings (Co-op at start) and the rules that have no row are not the preset's. Any row the maker changes afterwards makes the
// page Custom: the preset is what the rows add up to (detect), never a state of its own that could disagree with them.
//
// Header only and free of Vulkan and of the host, like menu_restart.h: tests/coop_presets_test.cpp compiles it as it is, and tests/coop_presets_engine_test.c reads
// its table against the real registry, the rules each layer reads and the room's own refusals. Rule numbers are the registry's (host/coop_state.c, "Reserved
// numbers" in docs/coop.md); the menu has no host header, the fixture checks each id and value.
#pragma once

namespace coop_presets {

enum { kCategories = 7 };   // progress, items, songs, quest items, small keys, rupees, ammunition (HOS_COOP_RULE_CATEGORIES)
// The presets in the order the row steps through them, then Custom, which is only shown (what the rows are when no preset is)
enum { kClassic, kSharedWorld, kDownedButNotOut, kPvpQuickDuel, kPvpNative, kCount, kCustom = kCount };

struct Rule {
    int id, value;
};
struct Table {
    const Rule* rule;
    int n;
};
// One row of the page as it is now: its rule number, its value, and the registry's default for it
struct RuleRow {
    int id, value, def;
};

// The categories' values of every preset: the registry's defaults (host/coop_state.c coop_rules_default: everything shared, small keys in a pool, rupees and
// ammunition per player). No preset changes one; the fixture reads them against the engine.
inline constexpr int kCategoryDefault[kCategories] = {1, 1, 1, 1, 2, 0, 0};

// Co-op classic names nothing: every row at its default is what a room signs without a preset.

// Shared world: 48 coop_world 3 = bit 1 pots and crates, bit 2 enemies; 51 coop_difficulty, 52 coop_damage (they need bit 2). Not bit 32, the boss (Queen
// Gohma): it has run in fixtures and in test games only, and a game stopped after her death by the room's request in every such run. Once a pair of
// games has run her clean this is 35 (3 + 32), with tests/coop_presets_engine_test.c's UNPROVEN_WORLD_BITS.
inline constexpr Rule kSharedWorldRules[] = {{48, 3}, {51, 1}, {52, 1}};

// Down but not out: 56 coop_downed on, 61 coop_downed_spectate on (a bled-out player watches a friend and comes back); 58 bleed-out seconds, 59 revive
// hold in tenths of a second, 62 quarter hearts after a revive, at the values the engine was built with; 99 coop_presence_permissions 67 = 3 bodies of both
// ages + 64 the place: a revive needs exact positions and the respawn needs the place (coop_presence_permissions ORs the place bit in already: the page says it)
inline constexpr Rule kDownedRules[] = {{56, 1}, {58, 45}, {59, 30}, {61, 1}, {62, 12}, {99, 67}};

// PvP: 80 coop_room_mode 1 (PvP room setup), 16 coop_combat_mode 1, and every labelled term coop_duel_terms requires: 97 native damage model, 19 sword,
// 21 native shield, 34 best of 3, 20 grace 700 ms, 35 no healing, 36 no revive, 37 arena 1 (a surveyed one: no coordinates ship), 38 no hazards, 39 the authored
// time policy; and the two balance numbers of the user's decision: 31 hearts and 18 damage percent. The sword-practice kit rules (32 age, 83 catalog, 40 mask)
// have no row, so no preset signs them. Quick duel: 5 hearts at 200% (a hit takes a heart); Native: 10 hearts at 100%.
inline constexpr Rule kPvpQuickDuelRules[] = {{80, 1}, {16, 1}, {18, 200}, {19, 1}, {20, 700}, {21, 0}, {31, 5}, {34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};
inline constexpr Rule kPvpNativeRules[] = {{80, 1}, {16, 1}, {18, 100}, {19, 1}, {20, 700}, {21, 0}, {31, 10}, {34, 3}, {35, 0}, {36, 0}, {37, 1}, {38, 0}, {39, 0}, {97, 1}};

/// The rules a preset names (none for Co-op classic, Custom, or a number that is no preset)
inline constexpr Table table(int preset) {
    switch (preset) {
    case kSharedWorld: return {kSharedWorldRules, (int)(sizeof kSharedWorldRules / sizeof kSharedWorldRules[0])};
    case kDownedButNotOut: return {kDownedRules, (int)(sizeof kDownedRules / sizeof kDownedRules[0])};
    case kPvpQuickDuel: return {kPvpQuickDuelRules, (int)(sizeof kPvpQuickDuelRules / sizeof kPvpQuickDuelRules[0])};
    case kPvpNative: return {kPvpNativeRules, (int)(sizeof kPvpNativeRules / sizeof kPvpNativeRules[0])};
    default: return {nullptr, 0};
    }
}

/// What the preset makes row `id` of the page: the value it names, else def (the registry's default for that row). Custom and any number that is no
/// preset give def: they set nothing.
inline constexpr int value(int preset, int id, int def) {
    const Table t = table(preset);
    for (int i = 0; i < t.n; i++)
        if (t.rule[i].id == id) return t.rule[i].value;
    return def;
}

/// Whether the page is the preset whole: every category at its default, every rule row at value() of the preset, and a row for every rule the preset
/// names (a page without one cannot have the preset: a registry that lacks a rule, or an older host)
inline bool matches(int preset, const int (&category)[kCategories], const RuleRow* row, int n) {
    if (preset < 0 || preset >= kCount) return false;
    for (int i = 0; i < kCategories; i++)
        if (category[i] != kCategoryDefault[i]) return false;
    for (int i = 0; i < n; i++)
        if (row[i].value != value(preset, row[i].id, row[i].def)) return false;
    const Table t = table(preset);
    for (int k = 0; k < t.n; k++) {
        bool found = false;
        for (int i = 0; i < n && !found; i++) found = row[i].id == t.rule[k].id;
        if (!found) return false;
    }
    return true;
}

/// The first preset the page is, else kCustom
inline int detect(const int (&category)[kCategories], const RuleRow* row, int n) {
    for (int p = 0; p < kCount; p++)
        if (matches(p, category, row, n)) return p;
    return kCustom;
}

}  // namespace coop_presets
