// gpu/vk/progress_tab.h on a catalogue written here: the reads' pace, a failed read, the story's next steps first, the
// areas in their order (Link's first, then those with something feasible, then the story's), the three choices of what is
// shown and the chapters they stop at, the selection (headings stepped over, a jump to the next area, kept on its line),
// and each value cell's one thing to know.
#include "../gpu/vk/progress_tab.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace mkwvk::progress_tab;
using mkwvk::progress_track::kNone;

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                                                           \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

// (columns: chapter, place, name, note "reward║needs║detail", test, needs, EN name, EN note, area, kind)
static const char* const kText =
    "#chapter\t0\tUn\tOne\n#chapter\t1\tDeux\tTwo\n"
    "#place\tStory\tHistoire\tStory\n#place\tKokiriForest\tForêt Kokiri\tKokiri Forest\n#place\tLakeHylia\tLac Hylia\tLake Hylia\n"
    "0\tStory\tL'arbre\témeraude║║Vaincre Gohma\tbool 1 0\t\t\t\tInsideTheDekuTree\tstory\n"        // 0
    "1\tStory\tLe château\t║║Voir Zelda\tbool 2 0\tbool 1 0\t\t\tHyruleCastle\tstory\n"              // 1
    "0\tKokiriForest\tCoffre\tRubis rouge║║Derrière la boutique\tbool 10 0\t\t\t\tKokiriForest\tchest\n"   // 2
    "0\tKokiriForest\tFragment de cœur : la souche\tFragment║insectes║La nuit, payer 10 rubis\tbool 11 0\t\t\t\tKokiriForest\theart\n"   // 3
    "0\tLakeHylia\tSkulltula d'or : le labo\t║boomerang (enfant) ou grappin (adulte)║De nuit\tbool 12 0\tbool 30 0\t\t\tLakeHylia\tskulltula\n"   // 4
    "0\tLakeHylia\tCoffre du lac\tRubis bleu║║Au fond, de jour\tbool 13 0\t\t\t\tLakeHylia\tchest\n"       // 5
    "1\tLakeHylia\tPlongée\tÉcaille║║Plonger\tbool 14 0\t\t\t\tLakeHylia\tminigame\n";      // 6

static std::vector<int32_t> values(const Tab& t, std::vector<std::pair<uint64_t, int32_t>> set) {
    std::vector<int32_t> v(t.track().flags().size(), kNone);
    for (size_t i = 0; i < v.size(); i++)
        for (auto& s : set)
            if (t.track().flags()[i].key == s.first) v[i] = s.second;
    return v;
}
static std::vector<std::string> shape(Tab& t) {   // ("#" an area's heading, "#" alone the story's, then line numbers)
    std::vector<std::string> out;
    for (const Entry& e : t.entries()) out.push_back(e.kind == Entry::kHeading ? "#" + e.area : std::to_string(e.index));
    return out;
}

int main() {
    Tab t;
    CHECK(!t.loaded() && t.entries().empty() && t.selected() == -1 && t.line() == -1);
    CHECK(t.load(kText, std::char_traits<char>::length(kText)) && t.loaded());
    t.set_lang(0);

    // (the pace: the first ask reads, then not before 250 ms; a clock gone back reads again)
    CHECK(t.due(1000) && !t.due(1000 + Tab::kEvery - 1) && t.due(1000 + Tab::kEvery) && t.due(5));

    // (a new game: chapter 0; Feasible: the story's first step, then the forest (feasible), the lake (its chest; the
    // Skulltula needs bool 30); the dive is chapter 1, out of what is shown)
    CHECK(t.current() == 0);
    CHECK((shape(t) == std::vector<std::string>{"#", "0", "#KokiriForest", "2", "3", "#LakeHylia", "5"}));
    CHECK(t.line() == 0);

    // (Link at the lake: it comes first; Left: the Skulltula too, after the chest (kinds: chest before skulltula))
    t.set_map("LakeHylia_Child");
    CHECK(t.here() == "LakeHylia");
    CHECK((shape(t) == std::vector<std::string>{"#", "0", "#LakeHylia", "5", "#KokiriForest", "2", "3"}));
    t.next_show();
    CHECK(t.show() == kLeft);
    CHECK((shape(t) == std::vector<std::string>{"#", "0", "#LakeHylia", "5", "4", "#KokiriForest", "2", "3"}));

    // (the selection: on the story's line; Down steps over the lake's heading; a jump goes to the next area's first line)
    CHECK(t.line() == 0);
    t.move(1);
    CHECK(t.line() == 5);
    t.jump(1);
    CHECK(t.line() == 2);
    t.jump(-1);
    CHECK(t.line() == 5);
    t.jump(-5);
    CHECK(t.line() == 0);
    t.select(2);   // (the lake's heading: the line under it)
    CHECK(t.line() == 5);

    // (a read: the tree done, the lake's chest done; the chapter is 1 now, the castle and the dive come in)
    std::vector<int32_t> v = values(t, {{1, 1}, {13, 1}});
    t.take((int)v.size(), v.data());
    CHECK(t.status() == (int)v.size() && t.current() == 1);
    CHECK((shape(t) == std::vector<std::string>{"#", "1", "#LakeHylia", "6", "4", "#KokiriForest", "2", "3"}));   // (minigames before Skulltulas)
    CHECK(t.line() == 1);   // (the chest it was on is done and gone: the list's first line)
    t.take(-1, nullptr);   // (a failed read keeps the lines)
    CHECK(t.status() == -1 && t.entries().size() == 8);

    // (All: the whole game with what is done; the chest done comes back)
    t.next_show();
    CHECK(t.show() == kAll);
    CHECK((shape(t) == std::vector<std::string>{"#", "1", "#LakeHylia", "6", "5", "4", "#KokiriForest", "2", "3"}));
    t.next_show();
    CHECK(t.show() == kFeasible);

    // (the counts: an area's within what is shown's chapters; the story's)
    const std::string lake = "LakeHylia", story = "";
    const Counts k = t.counts(&lake), s = t.counts(&story), all = t.counts();
    CHECK(k.total == 3 && k.done == 1 && k.feasible == 1);   // (chest done, dive feasible, Skulltula not yet)
    CHECK(s.total == 2 && s.done == 1 && all.total == 7 && all.done == 2);

    // (the value cells)
    const auto& L = t.track();
    auto key = [&](int i) { return t.key(L.line(i), "Fait", "Plus tard"); };
    CHECK(key(5).tone == Key::kDone && key(5).text == "Fait");
    {   // (by day is no condition: the lake's chest, not done, says its reward alone)
        Tab u;
        u.load(kText, std::char_traits<char>::length(kText));
        u.set_lang(0);
        CHECK(u.key(u.track().line(5), "Fait", "Plus tard").text == "Rubis bleu");
    }
    CHECK(key(4).tone == Key::kMissing && key(4).text == "Boomerang (enfant)");   // (its first way)
    CHECK(key(2).tone == Key::kPlain && key(2).text == "Rubis rouge");              // (a chest: its reward)
    CHECK(key(3).text == "Insectes \xC2\xB7 la nuit \xC2\xB7 10 rubis");            // (a heart: what it takes)
    CHECK(key(6).text == "\xC3\x89" "caille" || key(6).text == "Écaille");         // (a minigame: its reward)
    CHECK(t.reward(L.line(3)).empty() && t.reward(L.line(2)) == "Rubis rouge");     // (a heart says its reward)
    v = values(t, {{1, 1}, {13, 1}, {2, 0}});
    t.take((int)v.size(), v.data());
    CHECK(key(1).text == "Voir Zelda");   // (the story without a reward: the start of how)

    if (failures) return 1;
    std::printf("progress_tab: ok\n");
    return 0;
}
