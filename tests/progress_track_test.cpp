// gpu/vk/progress_track.h on a small catalogue written here (each kind of test, needs, the texts) and on
// assets/progress/catalogue.tsv (its path as argv[1]): it reads, and its lines are worked out from the values given.
#include "../gpu/vk/progress_track.h"

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace mkwvk::progress_track;

static int failures = 0;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            std::printf("FAIL line %d: %s\n", __LINE__, #c);                                                           \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

// (the values of t.flags(), all kNone but those given as (type, key, value))
struct Set {
    uint8_t type;
    uint64_t key;
    int32_t value;
};
static std::vector<int32_t> values(const Track& t, std::vector<Set> set) {
    std::vector<int32_t> v(t.flags().size(), kNone);
    for (size_t i = 0; i < v.size(); i++)
        for (const Set& s : set)
            if (t.flags()[i].type == s.type && t.flags()[i].key == s.key) v[i] = s.value;
    return v;
}

static void small() {
    const std::string text =
        "#chapter\t0\tUn\tOne\n"
        "#chapter\t1\tDeux\t\n"
        "#place\tKokiri\tForêt Kokiri\tKokiri Forest\n"
        "#stat\thearts\t3\n"
        "0\tKokiri\tCoffre\tbourse║une épée║au fond\tbool 10 0\t\tChest\tWallet║a sword║at the back\t\tchest\n"   // 0
        "0\tKokiri\tQuête\t\tenum 20 1 99\tbool 10 0;min 30 0 5/bool 11 1\r\n"                                     // 1
        "1\tKokiri\tMasque\t\toneof 21 0 7 8\tbool 10 0|key 40\n"                                                   // 2
        "1\tKokiri\tSkulltula\t\tgs 50\tnot bool 12 0\t\t\tLakeHylia\tgs\n"                                       // 3
        "1\tKokiri\tJamais\t\tsomething else\n";                                                                    // 4
    Track t;
    CHECK(t.load(text.data(), text.size()));
    CHECK(t.lines() == 5 && t.chapters() == 2);
    CHECK(t.chapter(1, 1) == "Deux" && t.chapter(0, 1) == "One");   // (no English: the French)
    CHECK(t.place("Kokiri", 0) == "Forêt Kokiri" && t.place("Kokiri", 1) == "Kokiri Forest" && t.place("x", 0).empty());
    CHECK(t.line(0).part(0, 0) == "bourse" && t.line(0).part(0, 1) == "une épée" && t.line(0).part(1, 2) == "at the back");
    CHECK(t.line(1).name[1] == "Quête" && t.line(1).part(0, 1).empty());
    CHECK(t.line(3).area == "LakeHylia" && t.line(3).kind == "gs" && t.line(0).area == "Kokiri" && t.line(1).kind == "chest");
    // (each distinct flag once: bool 10 is in three lines; gs 50 asks for its key and the key + 2)
    int b10 = 0, keys = 0;
    for (const Flag& f : t.flags()) {
        b10 += f.type == kBool && f.key == 10;
        keys += f.type == kKey64;
    }
    CHECK(b10 == 1 && keys == 3);

    // (nothing read yet: the game's first values; line 0 needs nothing, line 1 needs bool 10, line 2's second path is a
    // key not had, line 3's need is not bool 12)
    CHECK(!t.line(0).done && t.line(0).doable && !t.line(1).doable);
    CHECK(!t.line(2).doable && t.line(3).doable && !t.line(4).done && t.line(4).doable);
    CHECK(t.counts(-1).total == 5 && t.counts(-1).done == 0 && t.counts(-1).doable == 3 && t.counts(1).doable == 2);

    std::vector<int32_t> v = values(t, {{kBool, 10, 1}, {kInt, 30, 4}, {kBool, 11, 0}});
    CHECK(t.update(v.data()));
    CHECK(t.line(0).done && !t.line(0).doable);
    CHECK(!t.line(1).doable);   // (min 30 is 4, bool 11 now 0)
    CHECK(t.line(2).doable);    // (first path)
    CHECK(!t.update(v.data()));   // (the same values: nothing worked out again)

    v = values(t, {{kInt, 30, 5}, {kBool, 10, 1}, {kEnum, 20, 99}, {kEnum, 21, 8}, {kKey64, 52, 1}, {kBool, 12, 1}});
    CHECK(t.update(v.data()));
    CHECK(t.line(1).done && t.line(2).done && t.line(3).done);   // (the Skulltula by its key + 2)
    CHECK(t.counts(-1).done == 4 && t.counts(0).done == 2 && t.counts(1).doable == 1);

    v = values(t, {{kEnum, 21, 9}, {kKey64, 40, 1}, {kBool, 12, 1}});
    t.update(v.data());
    CHECK(!t.line(2).done && t.line(2).doable);   // (second path: the key)
    CHECK(!t.line(3).doable);                     // (not bool 12)

    // (what is not a catalogue)
    const std::string bad[] = {"", "#chapter\t0\tUn\t\n", "#chapter\t0\tUn\t\nx\tK\tN\t\tbool 1 0\n",
                               "#chapter\t0\tUn\t\n0\tK\tN\n", "#chapter\t0\tUn\t\n3\tK\tN\t\tbool 1 0\n",
                               "#chapter\t0\tUn\t\n0\tK\tN\t\tbool x 0\n", "#chapter\t0\tUn\t\n0\tK\tN\t\tbool 1 0\tmin 2 0\n"};
    for (const std::string& b : bad) {
        Track u;
        CHECK(!u.load(b.data(), b.size()) && !u.error().empty());
    }
}

static void shipped(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::stringstream s;
    s << f.rdbuf();
    const std::string text = s.str();
    Track t;
    if (!t.load(text.data(), text.size())) {
        std::printf("FAIL: %s: %s\n", path, t.error().c_str());
        failures++;
        return;
    }
    CHECK(t.lines() == 439 && t.chapters() == 12);
    for (int i = 0; i < t.lines(); i++) {
        CHECK(!t.line(i).name[0].empty() && !t.line(i).name[1].empty());
        CHECK(!t.place(t.line(i).place, 1).empty());
    }
    std::vector<int32_t> v(t.flags().size(), kNone);
    t.update(v.data());   // (the same as loaded: nothing to work out)
    std::printf("catalogue: %d lines, %zu flags, %d doable on a new game\n", t.lines(), t.flags().size(),
                t.counts(-1).doable);
}

int main(int argc, char** argv) {
    small();
    if (argc > 1) shipped(argv[1]);
    if (failures) return 1;
    std::printf("progress_track: ok\n");
    return 0;
}
