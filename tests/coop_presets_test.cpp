// The Room rules page's presets (gpu/vk/coop_presets.h) without a menu: the table's shape, what a preset gives a row, and what the rows add up to.
// With --dump <file> it also writes the table as text for tests/coop_presets_engine_test.c, which reads it against the real engine.
#include COOP_PRESETS_HEADER
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); std::exit(1); } } while (0)
namespace cp = coop_presets;

static_assert(cp::kCategories == 7, "the seven categories of the Room rules page");
static_assert(cp::kCount == 5 && cp::kCustom == cp::kCount, "Co-op classic, Shared world, Down but not out, PvP: Quick duel, PvP: Native, then Custom");

// A page: the seven categories and the labelled rules the menu has a row for. Every default is -1, a value no preset names, so that a row a preset
// sets can never be mistaken for one at its default (the engine test has the real registry's defaults).
static const int kIds[] = {16, 18, 19, 20, 21, 31, 34, 35, 36, 37, 38, 39, 48, 51, 52, 56, 58, 59, 61, 62, 72, 80, 97, 99, 101};
constexpr int kRowCount = sizeof kIds / sizeof kIds[0];
static cp::RuleRow rows[kRowCount];
static int category[cp::kCategories];

static void set(int preset) {
    for (int i = 0; i < cp::kCategories; i++) category[i] = cp::kCategoryDefault[i];
    for (int i = 0; i < kRowCount; i++) rows[i] = {kIds[i], cp::value(preset, kIds[i], -1), -1};
}
static int detect(int count = kRowCount) { return cp::detect(category, rows, count); }

int main(int argc, char** argv) {
    // the table's shape
    for (int p = 0; p < cp::kCount; p++) {
        const cp::Table t = cp::table(p);
        CHECK((p == cp::kClassic) == (t.n == 0));
        for (int i = 0; i < t.n; i++) {
            CHECK(t.rule[i].id >= 1 && t.rule[i].id <= 255);
            for (int k = 0; k < i; k++) CHECK(t.rule[k].id != t.rule[i].id);
            CHECK(cp::value(p, t.rule[i].id, 12345) == t.rule[i].value);   // what the preset names, it gives
        }
    }
    CHECK(cp::table(cp::kCustom).n == 0 && cp::table(-1).n == 0 && cp::table(cp::kCount + 3).n == 0);
    CHECK(cp::value(cp::kCustom, 48, 77) == 77 && cp::value(-1, 48, 77) == 77);   // Custom names nothing
    CHECK(cp::value(cp::kClassic, 48, 77) == 77 && cp::value(cp::kSharedWorld, 72, 77) == 77);   // a rule a preset does not name keeps its default
    CHECK(cp::value(cp::kSharedWorld, 48, 77) == 3);
    // each preset's own rows are the preset, and nothing else is
    for (int p = 0; p < cp::kCount; p++) {
        set(p);
        CHECK(detect() == p);
        for (int q = 0; q < cp::kCount; q++) CHECK((q == p) == cp::matches(q, category, rows, kRowCount));
        for (int i = 0; i < kRowCount; i++) {   // one rule row off its value: Custom, whichever it is (named by the preset or not)
            rows[i].value += 1;
            CHECK(detect() == cp::kCustom);
            rows[i].value -= 2;
            CHECK(detect() == cp::kCustom);
            rows[i].value += 1;
        }
        for (int i = 0; i < cp::kCategories; i++) {   // one category row off its value
            category[i] ^= 1;
            CHECK(detect() == cp::kCustom);
            category[i] ^= 1;
        }
        CHECK(detect() == p);
    }
    // Custom is what no preset is: a page, whatever it holds, is never matched to it
    set(cp::kClassic);
    CHECK(!cp::matches(cp::kCustom, category, rows, kRowCount) && !cp::matches(-1, category, rows, kRowCount) && !cp::matches(cp::kCount + 1, category, rows, kRowCount));
    // a page without a row a preset names cannot have that preset whole; one without a row it does not name still can
    for (int i = 0; i < kRowCount; i++) {
        set(cp::kSharedWorld);
        const int id = rows[i].id;
        rows[i] = rows[kRowCount - 1];   // (the last row takes its place: the page is one row short)
        const bool named = id == 48 || id == 51 || id == 52;
        CHECK(detect(kRowCount - 1) == (named ? cp::kCustom : cp::kSharedWorld));
    }
    // no rows at all: only the categories, and Classic's (it names nothing)
    set(cp::kSharedWorld);
    CHECK(cp::detect(category, rows, 0) == cp::kClassic);
    category[0] = 0;
    CHECK(cp::detect(category, rows, 0) == cp::kCustom);
    // setting one preset over another leaves nothing of the first: the later table alone
    set(cp::kDownedButNotOut);
    set(cp::kSharedWorld);
    CHECK(detect() == cp::kSharedWorld);
    if (argc == 3 && !std::strcmp(argv[1], "--dump")) {
        std::FILE* f = std::fopen(argv[2], "w");
        CHECK(f);
        std::fprintf(f, "categories");
        for (int i = 0; i < cp::kCategories; i++) std::fprintf(f, " %d", cp::kCategoryDefault[i]);
        std::fprintf(f, "\n");
        for (int p = 0; p < cp::kCount; p++) {
            const cp::Table t = cp::table(p);
            std::fprintf(f, "preset %d %d\n", p, t.n);
            for (int i = 0; i < t.n; i++) std::fprintf(f, "rule %d %d %d\n", p, t.rule[i].id, t.rule[i].value);
        }
        CHECK(!std::fclose(f));
    }
    std::puts("PASS: the table's shape, what each preset gives a row, and what a page adds up to (Custom for any other)");
    return 0;
}
