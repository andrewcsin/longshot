// The recipe table of Link's colours (gpu/vk/link_look_recipes.h): the text the builder writes (look/recipes.txt), read by the renderer.
// No game, no GPU: made-up lines only.
#include <cstdint>
#include <cstdio>
#include <string>

#include "../gpu/vk/link_look_recipes.h"

using namespace mkwvk::link_look;

static int failures = 0;
#define CHECK(...)                                                                         \
    do {                                                                                   \
        if (!(__VA_ARGS__)) {                                                              \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__);             \
            failures++;                                                                    \
        }                                                                                  \
    } while (0)

static const char* kHead = "# longshot link look recipes 1\n";

static std::string lines(const char* body) { return std::string(kHead) + body; }

static bool problem_mentions(const Table& t, const char* word) {
    for (const std::string& p : t.problems)
        if (p.find(word) != std::string::npos) return true;
    return false;
}

static void good_lines() {
    const Table t = parse_recipes(lines(
        "# a comment\n"
        "\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 224 Some_Tile_Alb\n"
        "tunic FEDCBA9876543210 647168 1536 1536 astc 224 Some_Vest_Alb\r\n"
        "tunic 00000000000000ff 46080 256 256 bc1 224 Some_Parts_Alb\n"));
    CHECK(t.problems.empty());
    CHECK(t.recipes.size() == 3);
    if (t.recipes.size() != 3) return;
    const Recipe& a = t.recipes[0];
    CHECK(a.part == kTunicPart);
    CHECK(a.hash == 0x0123456789abcdefull);
    CHECK(a.size == 351744 && a.width == 512 && a.height == 512);
    CHECK(a.format == CoopLookPaint::Format::bc3);
    CHECK(a.tones == 224);
    CHECK(a.name == "Some_Tile_Alb");
    CHECK(t.recipes[1].hash == 0xFEDCBA9876543210ull);   // (either case of hex digit)
    CHECK(t.recipes[1].format == CoopLookPaint::Format::astc);
    CHECK(t.recipes[1].name == "Some_Vest_Alb");           // (a CR before the newline is not part of the name)
    CHECK(t.recipes[2].format == CoopLookPaint::Format::bc1);
    CHECK(t.recipes[2].hash == 0xffull);
}

static void head_is_required() {
    for (const char* text : {"", "tunic 0123456789abcdef 351744 512 512 bc3 224 N\n", "# longshot link look recipes 2\ntunic 0123456789abcdef 351744 512 512 bc3 224 N\n",
                             "# longshot link look recipes\n", "# longshot link look recipes 1x\n"}) {
        const Table t = parse_recipes(text);
        CHECK(t.recipes.empty());
        CHECK(!t.problems.empty());
    }
    CHECK(problem_mentions(parse_recipes("# longshot link look recipes 2\n"), "version"));
    CHECK(parse_recipes(std::string(kHead)).problems.empty());   // (a table with no lines is a good table that names nothing)
}

static void bad_lines_are_skipped_one_by_one() {
    const Table t = parse_recipes(lines(
        "tunic 0123456789abcde 351744 512 512 bc3 224 Short_Hash\n"         // 15 digits
        "tunic 0123456789abcdeg 351744 512 512 bc3 224 Not_Hex\n"
        "tunic 0123456789abcdef 0 512 512 bc3 224 No_Size\n"
        "tunic 0123456789abcdef 67108865 512 512 bc3 224 Huge\n"            // over 64 MiB
        "tunic 0123456789abcdef 351744 0 512 bc3 224 No_Width\n"
        "tunic 0123456789abcdef 351744 512 16385 bc3 224 Tall\n"
        "tunic 0123456789abcdef 351744 512 512 rgba8 224 Format\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 0 No_Tones\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 2048 Unknown_Tone_Bit\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 224\n"                    // no name
        "tunic 0123456789abcdef 351744 512 512 bc3 224 Name extra\n"         // one field too many
        "tunic 0123456789abcdef 351744 512 512 bc3 22x Bad_Tones\n"
        "tunic 0123456789abcdef -1 512 512 bc3 224 Negative\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 224 Good_One\n"));
    CHECK(t.recipes.size() == 1);
    CHECK(t.recipes.size() == 1 && t.recipes[0].name == "Good_One");
    CHECK(t.problems.size() == 13);
}

static void unknown_part_is_skipped_for_a_later_build() {
    const Table t = parse_recipes(lines(
        "cape 0123456789abcdef 351744 512 512 bc3 224 A_Cape\n"
        "tunic 1123456789abcdef 351744 512 512 bc3 224 A_Tile\n"));
    CHECK(t.recipes.size() == 1);
    CHECK(problem_mentions(t, "cape"));
}

static void a_hash_listed_twice_is_kept_once() {
    const Table t = parse_recipes(lines(
        "tunic 0123456789abcdef 351744 512 512 bc3 224 First\n"
        "tunic 0123456789abcdef 351744 512 512 bc3 224 Second\n"));
    CHECK(t.recipes.size() == 1);
    CHECK(t.recipes.size() == 1 && t.recipes[0].name == "First");
    CHECK(problem_mentions(t, "twice"));
}

static void the_table_has_a_limit() {
    std::string body;
    for (size_t i = 0; i < kMaxRecipes + 10; i++) {
        char line[160];
        std::snprintf(line, sizeof line, "tunic %016llx 4096 64 64 bc3 224 T%zu\n", (unsigned long long)(i + 1), i);
        body += line;
    }
    const Table t = parse_recipes(lines(body.c_str()));
    CHECK(t.recipes.size() == kMaxRecipes);
    CHECK(problem_mentions(t, "limit"));
    std::string longline = "tunic 0123456789abcdef 351744 512 512 bc3 224 " + std::string(5000, 'x') + "\n";
    const Table l = parse_recipes(lines(longline.c_str()));
    CHECK(l.recipes.empty());
    CHECK(!l.problems.empty());
}

static void binary_text_is_not_a_table() {
    std::string junk = std::string(kHead) + std::string("tunic \0\xff\x01 12", 12) + "\n";
    const Table t = parse_recipes(junk);
    CHECK(t.recipes.empty());
}

static void the_size_window() {
    Recipe r;
    r.size = 351744, r.width = 512, r.height = 512;
    CHECK(could_match(r, 512, 512, 351744));
    CHECK(could_match(r, 512, 512, 351744 + kSlack));
    CHECK(!could_match(r, 512, 512, 351744 + kSlack + 1));
    CHECK(!could_match(r, 512, 512, 351743));
    CHECK(!could_match(r, 512, 256, 351744));
    CHECK(!could_match(r, 256, 512, 351744));
    CHECK(!could_match(r, 0, 0, 0));
}

static void tones_are_the_paint_codes_bits() {
    // (the builder writes the number; a bit this build's paint code does not know is refused, one it does is not)
    CHECK(kKnownTones == (CoopLookPaint::kBlack | CoopLookPaint::kGrey | CoopLookPaint::kRed | CoopLookPaint::kBrown | CoopLookPaint::kGold |
                          CoopLookPaint::kYellow | CoopLookPaint::kGreen | CoopLookPaint::kCyan | CoopLookPaint::kBlue | CoopLookPaint::kPurple |
                          CoopLookPaint::kPink));
    CHECK(kTunicTones == (CoopLookPaint::kGreen | CoopLookPaint::kYellow | CoopLookPaint::kCyan));
    CHECK(kTunicTones == 224);
}

int main() {
    good_lines();
    head_is_required();
    bad_lines_are_skipped_one_by_one();
    unknown_part_is_skipped_for_a_later_build();
    a_hash_listed_twice_is_kept_once();
    the_table_has_a_limit();
    binary_text_is_not_a_table();
    the_size_window();
    tones_are_the_paint_codes_bits();
    if (failures) {
        std::printf("%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("link look recipes: all checks passed\n");
    return 0;
}
