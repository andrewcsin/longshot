// The Progress editor's engine on a game of tests/test_progress_catalog.py's own making (the files are written by that script, and
// world.h, which it generates, says the ids of the placements): the readers (game_files.h, game_byml.h), the catalogue
// (progress_catalog.h) and the editor (progress_editor.h). Argument 1: the romfs folder it made; argument 2: a folder that is not there.
#include "game_byml.h"
#include "game_files.h"
#include "progress_boss_sets.h"
#include "progress_catalog.h"
#include "progress_editor.h"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <string>
#include <vector>

#include "world.h"

#define CHECK(name, condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL %s at line %d\n", name, __LINE__); std::exit(1); } } while (0)

using namespace mkwvk;
using game_files::Bytes;

static std::string text(const Bytes& b) { return std::string(b.begin(), b.end()); }

// ---------------------------------------------------------------------------------------------------------- the readers
/// Every node of a file, down to a depth: what a reader of the game does, so that damage anywhere is walked into
static uint64_t walk(const byml::Node& n, int depth) {
    uint64_t sum = (uint64_t)n.type() + n.size();
    if (depth > 6) return sum;
    switch (n.type()) {
    case byml::Type::Array:
    case byml::Type::Dict:
    case byml::Type::HashDict:
        for (uint32_t i = 0; i < n.size() && i < 64; i++) {
            sum += walk(n[i], depth + 1) + n.key_at(i).size() + n.hash_at(i);
        }
        sum += (uint64_t)n.at("k").valid() + n.at_hash(7).valid();
        break;
    case byml::Type::String: sum += n.as_string().size(); break;
    case byml::Type::Binary: sum += n.as_binary().size(); break;
    default: sum += (uint64_t)n.as_int() + (uint64_t)n.as_u64() + (uint64_t)n.as_float() + n.as_bool(); break;
    }
    return sum;
}
static uint64_t walk_file(const Bytes& b) {
    byml::Doc d(b.data(), b.size());
    return d.valid() ? walk(d.root(), 0) : 0;
}

static void check_sample(const Bytes& file, const char* order) {
    byml::Doc d(file.data(), file.size());
    CHECK(order, d.valid());
    const byml::Node r = d.root();
    CHECK(order, r.type() == byml::Type::Dict && r.size() == 15);
    CHECK(order, r.at("bool").type() == byml::Type::Bool && r.at("bool").as_bool());
    CHECK(order, r.at("int").type() == byml::Type::Int && r.at("int").as_int() == -5);
    CHECK(order, r.at("uint").type() == byml::Type::UInt && r.at("uint").as_int() == 4000000000ll && r.at("uint").as_u64() == 4000000000ull);
    CHECK(order, r.at("int64").type() == byml::Type::Int64 && r.at("int64").as_int() == -(1ll << 40));
    CHECK(order, r.at("uint64").type() == byml::Type::UInt64 && r.at("uint64").as_u64() == 0xFEDCBA9876543210ull);
    CHECK(order, r.at("float").type() == byml::Type::Float && r.at("float").as_float() == 1.5);
    CHECK(order, r.at("double").type() == byml::Type::Double && r.at("double").as_float() == -2.25);
    CHECK(order, r.at("null").type() == byml::Type::Null && r.at("null").valid());
    CHECK(order, r.at("text").type() == byml::Type::String && r.at("text").as_string() == "hello" && r.at("text").size() == 5);
    const byml::Node list = r.at("list");
    CHECK(order, list.type() == byml::Type::Array && list.size() == 4 && list[0].as_int() == 1 && list[1].as_string() == "two");
    CHECK(order, list[2].type() == byml::Type::Array && list[2][0].as_u64() == 3 && list[3].at("k").as_bool());
    CHECK(order, !list[4].valid() && !list[9999].valid());
    const byml::Node dict = r.at("dict");
    CHECK(order, dict.size() == 2 && dict.key_at(0) == "a" && dict.key_at(1) == "b" && dict[0].as_int() == 1 && dict[1].as_int() == 2);
    CHECK(order, r.at("empty list").type() == byml::Type::Array && r.at("empty list").size() == 0);
    CHECK(order, r.at("empty dict").type() == byml::Type::Dict && r.at("empty dict").size() == 0);
    CHECK(order, !r.at("nothing").valid() && !r.at("nothing").at("deeper").valid() && r.at("nothing").as_int(77) == 77);
    const byml::Node h32 = r.at("hash32");
    CHECK(order, h32.type() == byml::Type::HashDict && h32.size() == 3 && h32.at_hash(7).as_int() == 70);
    CHECK(order, h32.at_hash(0xFFFFFFFFull).as_string() == "last" && h32.at_hash(3)[0].as_int() == 30 && !h32.at_hash(4).valid());
    CHECK(order, h32.hash_at(0) == 3 && h32.hash_at(2) == 0xFFFFFFFFull);
    const byml::Node h64 = r.at("hash64");
    CHECK(order, h64.type() == byml::Type::HashDict && h64.size() == 3 && h64.at_hash(1ull << 40).as_int() == 1);
    CHECK(order, h64.at_hash(0xFEDCBA9876543210ull).as_string() == "big" && h64.at_hash(5).type() == byml::Type::Null);
    CHECK(order, h64.hash_at(2) == 0xFEDCBA9876543210ull);
    // (a value read as the wrong kind answers what it is given, and iteration gives the values in order)
    CHECK(order, r.at("text").as_int(9) == 9 && r.at("int").as_string("none") == "none" && r.at("bool").as_float(3.5) == 1.0);
    uint32_t n = 0;
    for (byml::Node v : list) n += v.valid();
    CHECK(order, n == 4);
    n = 0;
    for (byml::Node v : r.at("text")) n += v.valid();
    CHECK(order, n == 0);
}

static void test_readers(const std::string& romfs, const std::string& missing) {
    // ---- files ----
    Bytes b;
    CHECK("a missing file", !game_files::read_file(romfs + "/Plain/none.bin", b));
    CHECK("a file", game_files::read_file(romfs + "/Plain/plain.bin", b) && text(b) == "plain");
    const std::string empty_path = romfs + "/Samples/zero.bin";
    {
        FILE* f = fopen(empty_path.c_str(), "wb");
        CHECK("made an empty file", f);
        fclose(f);
    }
    CHECK("an empty file is no file", !game_files::read_file(empty_path, b));

    // ---- the pack and the dictionaries ----
    game_files::ZsFiles absent;
    CHECK("no game folder", !absent.open(missing) && absent.error().find("ZsDic") != std::string::npos);
    CHECK("no folder name", !absent.open("") && !absent.error().empty());
    CHECK("an unopened set reads nothing", !absent.read("Plain/plain.bin", b) && absent.list("Banc").empty());
    game_files::ZsFiles files;
    CHECK("opens", files.open(romfs) && files.error().empty());
    CHECK("three dictionaries (the raw one and the text are passed over)", files.dictionaries() == 3);
    CHECK("a plain file as it is", files.read("Plain/plain.bin", b) && text(b) == "plain");
    CHECK("a frame without a dictionary", files.read("Samples/text.zs", b) && text(b) == "not a dictionary frame");
    CHECK("a frame that names a dictionary of the pack", files.read("Samples/named.zs", b) && text(b) == "named a dictionary the pack has");
    CHECK("a frame that names one the pack has not", !files.read("Samples/unknown.zs", b));
    CHECK("a frame cut short", !files.read("Samples/cut.zs", b));
    CHECK("not a frame", !files.read("Samples/garbage.zs", b));
    CHECK("an empty .zs", !files.read("Samples/empty.zs", b));
    CHECK("a missing .zs", !files.read("Samples/none.zs", b));
    CHECK("a placement file (the dictionary of its frame)", files.read("Banc/Meadow/Meadow_Child_Dynamic.bcett.byml.zs", b) && b.size() > 16);
    CHECK("the same by a path with another name", !files.read("Banc/Meadow/Meadow_Child_Nope.bcett.byml.zs", b));
    {
        const auto names = files.list("Banc");
        CHECK("a folder's entries, sorted", !names.empty() && std::is_sorted(names.begin(), names.end()) &&
                                                std::find(names.begin(), names.end(), "Meadow") != names.end());
        CHECK("a folder that is not there", files.list("Nope").empty());
        const auto in = files.list("Banc/Cave");
        CHECK("files too", in.size() == 2 && in[0] == "Cave_Dynamic.bcett.byml.zs" && in[1] == "Cave_Static.bcett.byml.zs");
    }

    // ---- SARC ----
    Bytes pack;
    CHECK("the archive", game_files::read_file(romfs + "/Samples/two.sarc", pack));
    std::vector<game_files::SarcEntry> entries;
    CHECK("its entries", game_files::sarc_entries(pack, entries) && entries.size() == 2);
    CHECK("their names", entries[0].name == "a/one.txt" && entries[1].name == "b.bin" && entries[0].size == 10 && entries[1].size == 40);
    CHECK("their bytes", std::string((const char*)pack.data() + entries[0].offset, entries[0].size) == "first file" &&
                             pack[entries[1].offset + 39] == 39);
    Bytes one;
    CHECK("a file by name", game_files::sarc_file(pack, "a/one.txt", one) && text(one) == "first file");
    CHECK("a name that only starts the same", !game_files::sarc_file(pack, "a/one", one) && !game_files::sarc_file(pack, "a/one.txt2", one));
    for (size_t cut = 0; cut < pack.size(); cut++) {   // (every length: an archive cut short gives entries inside it, or none)
        Bytes part(pack.begin(), pack.begin() + (std::ptrdiff_t)cut);
        std::vector<game_files::SarcEntry> got;
        if (game_files::sarc_entries(part, got))
            for (const auto& e : got) CHECK("an entry inside a cut archive", e.offset <= part.size() && e.size <= part.size() - e.offset);
        else
            CHECK("no entries from a cut archive", got.empty());
        Bytes any;
        game_files::sarc_file(part, "b.bin", any);
    }
    Bytes bad = pack;
    bad[0x14 + 12 + 16 + 4 + 1] = 0x7F;   // (the second name's offset, far past the archive)
    CHECK("a name offset past the archive", !game_files::sarc_entries(bad, entries) && entries.empty());

    // ---- BYML ----
    Bytes le, be;
    CHECK("the samples", game_files::read_file(romfs + "/Samples/le.byml", le) && game_files::read_file(romfs + "/Samples/be.byml", be));
    CHECK("the two byte orders differ", le != be);
    check_sample(le, "little endian");
    check_sample(be, "big endian");
    byml::Doc none;
    CHECK("an unopened file", !none.valid() && !none.root().valid());
    CHECK("no bytes", !byml::Doc(nullptr, 0).valid());
    CHECK("too short", !byml::Doc(le.data(), 15).valid());
    {
        Bytes damaged = le;
        damaged[0] = 'X';
        CHECK("a wrong magic", !byml::Doc(damaged.data(), damaged.size()).valid());
        damaged = le;
        damaged[2] = 1;
        CHECK("a version it does not know", !byml::Doc(damaged.data(), damaged.size()).valid());
        damaged = le;
        damaged[12] = damaged[13] = damaged[14] = damaged[15] = 0x7F;   // (a root far past the file)
        CHECK("a root past the file", byml::Doc(damaged.data(), damaged.size()).valid() && !byml::Doc(damaged.data(), damaged.size()).root().valid());
    }
    uint64_t sink = 0;
    for (const Bytes* f : {&le, &be}) {
        for (size_t cut = 0; cut < f->size(); cut++) sink += walk_file(Bytes(f->begin(), f->begin() + (std::ptrdiff_t)cut));
        for (size_t at = 0; at < f->size(); at++)   // (every byte damaged in turn, three ways)
            for (unsigned v : {0x00u, 0x7Fu, 0xFFu}) {
                Bytes damaged = *f;
                damaged[at] = (unsigned char)v;
                sink += walk_file(damaged);
            }
    }
    CHECK("damaged files were walked", sink != 0);
}

// ------------------------------------------------------------------------------------------------------- the catalogue
using namespace mkwvk::progress;

static std::string flag_text(const Catalogue& c, Fid f) {
    char b[80];
    snprintf(b, sizeof b, "%u:%llx", f == kNoFid ? 9u : (unsigned)c.flags[f].type, f == kNoFid ? 0ull : (unsigned long long)c.flags[f].key);
    return b;
}
static std::string flag_of(int type, uint64_t key) {
    char b[80];
    snprintf(b, sizeof b, "%u:%llx", (unsigned)type, (unsigned long long)key);
    return b;
}
static const Category* category(const Area& a, Category::Kind k) {
    for (const Category& c : a.categories)
        if (c.kind == k) return &c;
    return nullptr;
}
static const Area* area(const Catalogue& c, const char* key) {
    for (const Area& a : c.areas)
        if (a.key == key) return &a;
    return nullptr;
}
static const Boss* boss(const Catalogue& c, const char* id) {
    for (const Boss& b : c.bosses)
        if (b.id == id) return &b;
    return nullptr;
}

/// The end sets the test game has (the real table's hashes are the real game's, which no file of this test names)
static std::vector<BossSetHashes> test_sets() {
    std::vector<BossSetHashes> v(3);
    BossSetHashes& z = v[0];
    z = BossSetHashes{};
    z.counter = kZorbCounter, z.quest = kZorbQuest, z.end = kZorbEnd, z.end_at = 4;
    for (int i = 0; i < 6; i++) z.steps[i] = kZorbSteps[i];
    z.proof[0] = {kZorbProof[0], 1}, z.proof[1] = {kZorbProof[1], 1};
    z.members[0] = {kZorbMembers[0], 1}, z.members[1] = {kZorbMembers[1], 0};
    BossSetHashes& g = v[1];
    g = z;
    g.counter = kGaleCounter, g.proof[0] = {kGaleProof, 1}, g.proof[1] = {kGaleMissing, 1}, g.members[0] = {0, 0}, g.members[1] = {0, 0};
    BossSetHashes& other = v[2];   // (a boss the game does not place)
    other = z;
    other.counter = 0x12345678u;
    return v;
}

static Catalogue test_build(game_files::ZsFiles& files) {
    ZsSource source(files);
    const auto sets = test_sets();
    return build(source, sets.data(), (int)sets.size());
}

static void test_catalogue(const std::string& romfs) {
    game_files::ZsFiles files;
    CHECK("opens", files.open(romfs));
    const Catalogue c = test_build(files);
    CHECK("built", c.error.empty());
    CHECK("the names the game's rules hash", murmur3("") == 0 && murmur3("a") == 0x3c2569b2u && murmur3("abcd") == 0x43ed676au &&
                                                murmur3("hello") == 0x248bfa47u);
    CHECK("words from identifiers", humanize("Weapon_Sword_Master") == "Weapon Sword Master" && humanize("KakarikoVillage") == "Kakariko Village" &&
                                        humanize("Obj_TBox_A_01") == "Obj TBox A 01" && humanize("  a__b ") == "a b");

    // ---- areas: both ages are one area, the dream world is none, an area with nothing countable is hidden but a boss shows it ----
    CHECK("the areas, by name", c.areas.size() == 4 && c.areas[0].key == "Cave" && c.areas[1].key == "Hollow" && c.areas[2].key == "Meadow" &&
                                     c.areas[3].key == "Plains");
    CHECK("area names are words", c.areas[2].name == "Meadow" && c.areas[2].bancs.size() == 3 && c.areas[2].bancs[0] == "Meadow_Adult");
    const Area* meadow = area(c, "Meadow");
    const Area* cave = area(c, "Cave");
    const Area* hollow = area(c, "Hollow");
    CHECK("the areas are there", meadow && cave && hollow && !area(c, "ZorbStage") && !area(c, "DreamWorld"));

    // ---- chests: declared flags only, one for an id in both ages, ordered by room, then position ----
    const Category* chests = category(*meadow, Category::Kind::Chests);
    CHECK("chests", chests && chests->name == "Chests opened" && chests->entries.size() == 5);
    CHECK("the first chest's name and content", chests->entries[0].name == "Chest 1 (Thing Unlabeled)" &&
                                                    flag_text(c, chests->entries[0].flag) == flag_of(MKWVK_FLAG_BOOL, murmur3("IsTreasureBoxOpen." + std::to_string(kC2))));
    CHECK("a chest with no content", chests->entries[3].name == "Chest 4 (empty)");
    CHECK("the NoBake chest counts", chests->entries[2].name == "Chest 3 (Rupee Green)");
    CHECK("the chest of both ages once, after the rest (room 3)", chests->entries[4].name == "Chest 5 (Rupee Blue)" &&
                                                                       chests->entries[4].detail == "room 3 at 10, 2, -4");
    CHECK("a chest without a room", chests->entries[0].detail == "at -5, 1, 7");
    CHECK("the chest the flag list does not declare is none", [&] {
        for (const Entry& e : chests->entries)
            if (c.flags[e.flag].key == murmur3("IsTreasureBoxOpen." + std::to_string(kC3))) return false;
        return true;
    }());
    const Category* cave_chests = category(*cave, Category::Kind::Chests);
    CHECK("the dungeon's chests by room, their contents by the game's text", cave_chests && cave_chests->entries.size() == 5 &&
              cave_chests->entries[0].name == "Chest 1 (Dungeon Map)" && cave_chests->entries[1].name == "Chest 2 (Compass)" &&
              cave_chests->entries[2].name == "Chest 3 (Dungeon Boss Key)" && cave_chests->entries[3].name == "Chest 4 (Dungeon Small Key)");
    CHECK("no chest in the dream world", !category(*hollow, Category::Kind::Chests));

    // ---- Gold Skulltulas: keys, the shared id once, the key the game does not declare left out; their counter ----
    const Category* skull = category(*meadow, Category::Kind::Skulltulas);
    CHECK("skulltulas", skull && skull->name == "Gold Skulltulas" && skull->entries.size() == 3);
    CHECK("by position", skull->entries[0].name == "Gold Skulltula 1" && skull->entries[0].detail == "at 2, 4, 10" &&
                             skull->entries[1].detail == "at 30, 4, 10" && skull->entries[2].detail == "at 40, 4, 10");
    CHECK("a key", flag_text(c, skull->entries[1].flag) == flag_of(MKWVK_FLAG_KEY64, kS100));
    CHECK("the counter is the token row the game declares a stock of", skull->counter != kNoFid &&
              flag_text(c, skull->counter) == flag_of(MKWVK_FLAG_INT, murmur3("PouchData.Item_Token_Gold.StockNum")) && skull->counter_mod == 0);
    CHECK("another area's", category(*cave, Category::Kind::Skulltulas)->entries.size() == 1);

    // ---- heart pieces: the anchors, by what each names ----
    const Category* pieces = category(*meadow, Category::Kind::Pieces);
    CHECK("pieces", pieces && pieces->name == "Heart pieces" && pieces->entries.size() == 3);
    CHECK("a chest's", pieces->entries[0].name == "Heart piece 1 (in a chest)" &&
                           flag_text(c, pieces->entries[0].flag) == flag_of(MKWVK_FLAG_BOOL, murmur3("IsTreasureBoxOpen." + std::to_string(kC2))));
    CHECK("a key", pieces->entries[1].name == "Heart piece 2" && flag_text(c, pieces->entries[1].flag) == flag_of(MKWVK_FLAG_KEY64, kP200));
    CHECK("a flag the anchor names (numbered by its place among all the anchors, the skipped ones too)", pieces->entries[2].name == "Heart piece 4 (Meadow Scrub Heart Piece 01)" &&
                                         flag_text(c, pieces->entries[2].flag) == flag_of(MKWVK_FLAG_BOOL, murmur3("Meadow_Scrub_HeartPiece_01")));
    CHECK("the pieces' counter makes a heart of four", pieces->counter != kNoFid && pieces->counter_mod == 4 &&
              flag_text(c, pieces->counter) == flag_of(MKWVK_FLAG_INT, murmur3("PouchData.Obj_Heart_Piece.StockNum")));

    // ---- a dungeon: containers, the struct's members found by the area's name, keys counted from what is placed ----
    const Category* cont = category(*cave, Category::Kind::Containers);
    CHECK("the heart container is a key", cont && cont->entries.size() == 1 && cont->entries[0].name == "Heart container" &&
                                              flag_text(c, cont->entries[0].flag) == flag_of(MKWVK_FLAG_KEY64, kH400));
    const Category* items = category(*cave, Category::Kind::Items);
    CHECK("map, compass, boss key", items && items->entries.size() == 3 && items->entries[0].name == "Map" && items->entries[1].name == "Compass" &&
                                        items->entries[2].name == "Boss key" &&
                                        flag_text(c, items->entries[0].flag) == flag_of(MKWVK_FLAG_BOOL, murmur3("DungeonInfo.Cave.IsGetMap")));
    const Category* keys = category(*cave, Category::Kind::Keys);
    CHECK("small keys: the placed ones, a key placed twice once", keys && keys->total == 4 &&
              flag_text(c, keys->found) == flag_of(MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyTotalNum")) &&
              flag_text(c, keys->held) == flag_of(MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyNum")));
    CHECK("no dungeon items where there is no struct", !category(*meadow, Category::Kind::Items) && !category(*meadow, Category::Kind::Keys));

    // ---- bosses: the counters the game declares, found in the maps; the parts, the dream world and a boss without a counter are none ----
    CHECK("three bosses, by area", c.bosses.size() == 3 && c.bosses[0].id == "Zorb" && c.bosses[1].id == "Plain" && c.bosses[2].id == "Gale");
    const Boss* zorb = boss(c, "Zorb");
    const Boss* gale = boss(c, "Gale");
    const Boss* plain = boss(c, "Plain");
    CHECK("a boss's name from the text, else from its class", zorb->name == "Zorb the Terrible" && gale->name == "Enemy Dungeon Boss Gale");
    CHECK("a boss's area", zorb->area == "Cave" && gale->area == "Meadow" && plain->area == "Hollow");
    CHECK("the boss's counter", flag_text(c, zorb->counter) == flag_of(MKWVK_FLAG_INT, murmur3("DefeatedEnemyNum.Enemy_DungeonBoss_Zorb")));
    CHECK("a set whose hashes are all declared", zorb->has_set && zorb->editable && zorb->note.empty() && zorb->proof.size() == 2 && zorb->members.size() == 2);
    CHECK("its flags and the values the end leaves them at", flag_text(c, zorb->proof[0].flag) == flag_of(MKWVK_FLAG_BOOL, murmur3("Zorb_Proof")) &&
              zorb->proof[0].end == 1 && zorb->members[1].end == 0 && zorb->members[1].normal == 1 && zorb->members[0].normal == 0);
    CHECK("its quest and steps", flag_text(c, zorb->quest) == flag_of(MKWVK_FLAG_ENUM, kZorbQuest) && zorb->steps.size() == 6 &&
                                     zorb->end_at == 4 && zorb->steps[4] == kZorbEnd);
    CHECK("its dungeon's heart container key and boss key", flag_text(c, zorb->container) == flag_of(MKWVK_FLAG_KEY64, kH400) &&
                                                               flag_text(c, zorb->boss_key) == flag_of(MKWVK_FLAG_BOOL, murmur3("DungeonInfo.Cave.IsGetBossKey")));
    CHECK("a boss with no set or one that cannot be written has neither", gale->container == kNoFid && gale->boss_key == kNoFid && plain->container == kNoFid &&
                                                                           plain->boss_key == kNoFid);
    CHECK("a set with a hash the game does not declare is shown, not editable", gale->has_set && !gale->editable && !gale->note.empty());
    CHECK("a boss with no set has only its counter", !plain->has_set && plain->editable && plain->proof.empty() && plain->counter != kNoFid);
    CHECK("the bosses' category in the area", category(*cave, Category::Kind::Boss)->boss == 0 && category(*hollow, Category::Kind::Boss)->boss == 1);

    // ---- hearts, rupees, quests, starts ----
    CHECK("hearts: the start, the containers placed, a heart for each four pieces", c.hearts.start == 3 && c.hearts.containers == 1 && c.hearts.pieces == 5 &&
                                                                                       c.hearts.cap == 5);
    CHECK("the pouch rows for hearts", c.hearts.container_row == "Obj_Heart_Container" && c.hearts.piece_row == "Obj_Heart_Piece" &&
                                           c.hearts.piece_counter == pieces->counter);
    CHECK("life and rupees", flag_text(c, c.hearts.max_life) == flag_of(MKWVK_FLAG_INT, murmur3("PlayerStatus.MaxLife")) &&
                                 flag_text(c, c.rupees.current) == flag_of(MKWVK_FLAG_INT, murmur3("PlayerStatus.CurrentRupee")));
    CHECK("the wallets by size", c.rupees.wallets.size() == 3 && c.rupees.wallets[0].cap == 200 && c.rupees.wallets[1].cap == 500 &&
                                     c.rupees.wallets[2].cap == 1000 &&
                                     flag_text(c, c.rupees.wallets[1].get) == flag_of(MKWVK_FLAG_BOOL, murmur3("IsGet.Item_Wallet_Medium")));
    CHECK("the quests: story, then side quests, each by name; the mini-game and the one with no flag are none", c.quests.size() == 3 &&
              c.quests[0].id == "Main_Quest" && c.quests[0].name == "Main Quest" && c.quests[0].kind == "Story" && c.quests[1].id == "Zorb_Quest" &&
              c.quests[2].id == "SubEvent_Side_Quest" && c.quests[2].name == "Side Quest" && c.quests[2].kind == "Side quest");
    CHECK("a quest's steps in the game's order, and where it is done", c.quests[0].steps.size() == 5 && c.quests[0].steps[0] == murmur3("NotReady") &&
              c.quests[0].finish == murmur3("Complete") && c.quests[0].done.size() == 2 && c.quests[0].first == murmur3("NotReady") &&
              c.quests[1].done.size() == 2 && flag_text(c, c.quests[2].flag) == flag_of(MKWVK_FLAG_ENUM, murmur3("Step_SubEvent_Side_Quest")));
    CHECK("starts by area, the places that can be loaded", c.starts.size() == 4 && c.starts[0].key == "Cave" && c.starts[2].key == "Meadow" &&
              c.starts[3].key == "ZorbStage");
    CHECK("starts of both ages", c.starts[2].starts.size() == 4 && c.starts[2].starts[0].banc == "Meadow_Adult" && c.starts[2].starts[0].name.empty() &&
                                     c.starts[2].starts[0].label == "Default" && c.starts[2].starts[2].name == "FromCave" &&
                                     c.starts[2].starts[2].label == "From Cave" && c.starts[2].starts[2].banc == "Meadow_Child");
    CHECK("skipped: what has no flag", c.skipped == 5);
    CHECK("the summary has the numbers", c.summary.find("4 areas") != std::string::npos && c.summary.find("5 skipped") != std::string::npos);

    // ---- a game that lacks its files is a reason, not a crash ----
    {
        game_files::ZsFiles none;
        ZsSource source(none);
        const Catalogue bad = build(source, nullptr, 0);
        CHECK("an unopened game", !bad.error.empty() && bad.areas.empty());
    }
}

// ---------------------------------------------------------------------------------------------------------- the editor
/// The game as the editor reaches it: flags in a map, changes recorded as batches, a batch done at once or held until the test says
struct FakeIO : FlagIO {
    bool loaded = true, refuse = false, hold = false;
    std::map<std::pair<int, uint64_t>, int32_t> vals;
    std::vector<std::vector<MkwVkProgressOp>> batches;
    std::map<int, int> states;
    int reads = 0;
    bool read(const MkwVkFlag* f, int n, int32_t* v) override {
        reads++;
        if (!loaded) return false;
        for (int i = 0; i < n; i++) {
            const auto it = vals.find({f[i].type, f[i].key});
            v[i] = it == vals.end() ? 0 : it->second;
        }
        return true;
    }
    int apply(const MkwVkProgressOp* ops, int n) override {
        if (refuse || !loaded) return 0;
        batches.emplace_back(ops, ops + n);
        const int t = (int)batches.size();
        states[t] = hold ? 0 : 1;
        if (!hold) land(t);
        return t;
    }
    int state(int t) override {
        const auto it = states.find(t);
        return it == states.end() ? -1 : it->second;
    }
    void land(int t) {
        for (const MkwVkProgressOp& op : batches[(size_t)t - 1])
            if (op.op == MKWVK_PROGRESS_SET) vals[{op.flag.type, op.flag.key}] = op.value;
    }
    void finish(int t, int st = 1) {
        states[t] = st;
        if (st == 1) land(t);
    }
    void set(int type, uint64_t key, int32_t v) { vals[{type, key}] = v; }
    void set_bool(const std::string& name, int v) { set(MKWVK_FLAG_BOOL, murmur3(name), v); }
    void set_int(const std::string& name, int v) { set(MKWVK_FLAG_INT, murmur3(name), v); }
    void set_enum(const std::string& name, const std::string& step) { set(MKWVK_FLAG_ENUM, murmur3(name), (int32_t)murmur3(step)); }
    void set_chest(uint64_t id, int v) { set_bool("IsTreasureBoxOpen." + std::to_string(id), v); }
    int32_t get(int type, uint64_t key) const {
        const auto it = vals.find({type, key});
        return it == vals.end() ? 0 : it->second;
    }
};

static bool wait_for(Editor& e, State want) {
    for (int i = 0; i < 4000 && e.state() != want; i++) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    return e.state() == want;
}
static const MkwVkProgressOp& op_at(const std::vector<MkwVkProgressOp>& b, size_t i) {
    static const MkwVkProgressOp none = {0xFF, {0xFF, 0}, 0, {0}};   // (a check on an op that is not there fails, it does not throw)
    return i < b.size() ? b[i] : none;
}
static bool op_is(const MkwVkProgressOp& op, int type, uint64_t key, int32_t value) {
    return op.op == MKWVK_PROGRESS_SET && op.flag.type == type && op.flag.key == key && op.value == value;
}
static bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
static uint64_t chest_key(uint64_t id) { return murmur3("IsTreasureBoxOpen." + std::to_string(id)); }

// (the paths of the test game: areas Cave 0, Hollow 1, Meadow 2, Plains 3; Meadow's categories chests 0, skulltulas 1, pieces 2, boss 3;
//  Cave's chests 0, skulltulas 1, containers 2, items 3, small keys 4, boss 5; bosses Zorb 0, Plain 1, Gale 2)
static const Path kTop{}, kAreas{0}, kCave{0, 0}, kMeadow{0, 2}, kMeadowChests{0, 2, 0}, kMeadowSkulls{0, 2, 1}, kMeadowPieces{0, 2, 2},
    kCaveKeys{0, 0, 4}, kCaveBoss{0, 0, 5}, kHearts{1}, kBosses{2}, kQuests{3}, kStarts{4}, kMeadowStarts{4, 2};

struct Rig {
    FakeIO io;
    Editor ed{&io};
    std::vector<BossSetHashes> sets = test_sets();
    explicit Rig(const std::string& romfs) {
        ed.use_boss_sets(sets.data(), (int)sets.size());
        ed.start(romfs);
        CHECK("the files are read", wait_for(ed, State::Ready));
    }
};

static void test_editor(const std::string& romfs, const std::string& missing) {
    // ---- before it is started, and with no save loaded ----
    {
        FakeIO io;
        Editor ed(&io);
        CHECK("idle", ed.state() == State::Idle && ed.status().empty() && ed.rows(kTop).empty());
        CHECK("an edit before the files are read is refused", !ed.edit(kMeadowChests, 0, Edit::Toggle).ok);
    }
    {
        Rig r(romfs);
        r.io.loaded = false;
        CHECK("ready, and the status line has the numbers", has(r.ed.status(), "4 areas") && has(r.ed.status(), "184") == false);
        CHECK("no save: a read says nothing changed", !r.ed.refresh(kTop) && r.io.reads > 0);
        const auto top = r.ed.rows(kTop);
        CHECK("the top list", top.size() == 5 && top[0].name == "Areas" && top[1].name == "Hearts and rupees" && top[2].name == "Bosses" &&
                                  top[3].name == "Quests" && top[4].name == "Start place");
        CHECK("the top rows open lists", top[0].kind == RowKind::Folder && top[4].kind == RowKind::Folder);
        const auto chests = r.ed.rows(kMeadowChests);
        CHECK("without a save the rows are greyed", chests.size() == 5 && !chests[0].enabled);
        CHECK("and say why", r.ed.help(kMeadowChests, 0) == "Load a save to edit the progress.");
        const auto refused = r.ed.edit(kMeadowChests, 0, Edit::Toggle);
        CHECK("an edit says to load a save", !refused.ok && has(refused.message, "Load a save") && r.io.batches.empty());
        CHECK("so does a start", !r.ed.edit(kMeadowStarts, 0, Edit::Do).ok && r.io.batches.empty());
        CHECK("paths that are no list have no rows", r.ed.rows({9}).empty() && r.ed.rows({0, 9}).empty() && r.ed.rows({0, 2, 9}).empty() &&
                                                         r.ed.rows({1, 0}).empty() && r.ed.rows({4, 9}).empty());
    }

    // ---- a loaded save: have and of, at every level ----
    Rig r(romfs);
    FakeIO& io = r.io;
    Editor& ed = r.ed;
    io.set_chest(kC1, 1), io.set_chest(kC2, 1), io.set(MKWVK_FLAG_KEY64, kS100, 1), io.set(MKWVK_FLAG_KEY64, kP200, 1);
    io.set_int("PlayerStatus.MaxLife", 12);
    io.set_enum("Step_Zorb_Quest", "Fight"), io.set_bool("Zorb_Appear", 1);
    io.set_enum("Step_Main_Quest", "NotReady");
    CHECK("the first read changed things", ed.refresh(kTop));
    CHECK("the second did not", !ed.refresh(kTop));
    const auto top = ed.rows(kTop);
    CHECK("everything's total: 5 of the 1128 entries", top[0].have == 5 && top[0].of == 1128 && top[0].value == "5 of 1128");
    CHECK("hearts at the top", top[1].have == 3 && top[1].of == 5);
    CHECK("bosses and quests at the top", top[2].have == 0 && top[2].of == 3 && top[3].have == 0 && top[3].of == 3 && top[4].value == "8 places");
    ed.refresh(kAreas);
    std::string title;
    const auto areas = ed.rows(kAreas, &title);
    CHECK("the areas, with their totals, and Set all on each", title == "Areas" && areas.size() == 4 && areas[2].name == "Meadow" &&
                                                                   areas[2].have == 5 && areas[2].of == 12 && areas[2].can_set_all &&
                                                                   areas[0].name == "Cave" && areas[0].have == 0 && areas[0].of == 15 &&
                                                                   areas[1].of == 1 && areas[3].of == 1100);
    ed.refresh(kMeadow);
    const auto cats = ed.rows(kMeadow, &title);
    CHECK("an area's categories", title == "Meadow" && cats.size() == 4 && cats[0].name == "Chests opened" && cats[0].have == 2 && cats[0].of == 5 &&
                                      cats[1].name == "Gold Skulltulas" && cats[1].have == 1 && cats[1].of == 3 && cats[2].name == "Heart pieces" &&
                                      cats[2].have == 2 && cats[2].of == 3 && cats[3].name == "Boss" && cats[3].of == 1);
    CHECK("each opens a list and takes Set all", cats[0].kind == RowKind::Folder && cats[0].can_set_all && cats[2].can_set_all);
    ed.refresh(kMeadowChests);
    const auto list = ed.rows(kMeadowChests, &title);
    CHECK("the entries", title == "Meadow: Chests opened" && list.size() == 5 && list[0].kind == RowKind::Toggle && list[0].on && list[0].value == "Had" &&
                             !list[1].on && list[1].value == "Missing" && list[4].on && list[0].enabled && list[0].name == "Chest 1 (Thing Unlabeled)");
    CHECK("rows are cached until a value changes", ed.rows(kMeadowChests).size() == 5 && !ed.refresh(kMeadowChests));
    CHECK("help says what Enter does", has(ed.help(kMeadowChests, 1), "marks it done") && has(ed.help(kMeadowChests, 0), "takes it away"));
    const auto keys = (ed.refresh(kCaveKeys), ed.rows(kCaveKeys));
    CHECK("small keys are an Adjust row", keys.size() == 1 && keys[0].kind == RowKind::Adjust && keys[0].of == 4 && keys[0].have == 0);

    // ---- one toggle: one op, one batch ----
    {
        const size_t before = io.batches.size();
        const Result res = ed.edit(kMeadowChests, 1, Edit::Toggle);   // (the second chest: Chest 2, the NoBake or the one in room 3's neighbour)
        CHECK("a toggle is done", res.ok && !res.message.empty() && io.batches.size() == before + 1);
        const auto& b = io.batches.back();
        CHECK("as one op: the flag set", b.size() == 1 && op_is(op_at(b, 0), MKWVK_FLAG_BOOL, chest_key(kC5), 1));
        CHECK("the batch is done", !ed.busy());
        CHECK("the next read shows it", ed.refresh(kMeadowChests) && ed.rows(kMeadowChests)[1].on);
        const Result back = ed.edit(kMeadowChests, 4, Edit::Toggle);   // (Chest 5, which was had)
        CHECK("taken away: the flag cleared", back.ok && op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_BOOL, chest_key(kC1), 0));
    }
    // ---- Gold Skulltulas: the flag and the counter in one batch, the counter the number set in every area ----
    {
        const size_t before = io.batches.size();
        CHECK("a skulltula taken", ed.edit(kMeadowSkulls, 0, Edit::Toggle).ok && io.batches.size() == before + 1);
        const auto& b = io.batches.back();
        CHECK("its key then the counter set to the total", b.size() == 2 && op_is(op_at(b, 0), MKWVK_FLAG_KEY64, kS101, 1) &&
                                                           op_is(op_at(b, 1), MKWVK_FLAG_INT, murmur3("PouchData.Item_Token_Gold.StockNum"), 2));
        CHECK("Set all of a category", ed.edit(kMeadow, 1, Edit::SetAll).ok);
        const auto& all = io.batches.back();
        CHECK("only the missing one, and the counter at three", all.size() == 2 && op_is(op_at(all, 0), MKWVK_FLAG_KEY64, kS103, 1) &&
                                                                     op_is(op_at(all, 1), MKWVK_FLAG_INT, murmur3("PouchData.Item_Token_Gold.StockNum"), 3));
        const size_t n = io.batches.size();
        const Result again = ed.edit(kMeadow, 1, Edit::SetAll);
        CHECK("when all is set there is nothing to do", again.ok && has(again.message, "Nothing") && io.batches.size() == n);
        CHECK("Clear all of a category", ed.edit(kMeadow, 1, Edit::ClearAll).ok);
        const auto& clear = io.batches.back();
        CHECK("the three taken away, the counter 0", clear.size() == 4 && op_is(op_at(clear, 3), MKWVK_FLAG_INT, murmur3("PouchData.Item_Token_Gold.StockNum"), 0));
    }
    // ---- pieces of heart: the flags, and the stock the pouch holds beyond a heart ----
    {
        CHECK("Set all of the pieces", ed.edit(kMeadow, 2, Edit::SetAll).ok);
        const auto& b = io.batches.back();
        CHECK("the one missing, and the stock at the pieces set (3 of 4)", b.size() == 2 &&
                  op_is(op_at(b, 0), MKWVK_FLAG_BOOL, murmur3("Meadow_Scrub_HeartPiece_01"), 1) &&
                  op_is(op_at(b, 1), MKWVK_FLAG_INT, murmur3("PouchData.Obj_Heart_Piece.StockNum"), 3));
    }
    // ---- a whole area, in the order of its categories ----
    {
        ed.refresh(kTop);
        CHECK("Set all of an area", ed.edit(kAreas, 0, Edit::SetAll).ok);
        const auto& b = io.batches.back();
        // (chests 5, skulltula 1, container 1, map, compass, boss key, the two key counts, the tokens counter; the pieces' stock was right)
        CHECK("its flags, its counts, the counter", b.size() == 13 && op_is(op_at(b, 0), MKWVK_FLAG_BOOL, chest_key(kC7), 1) &&
                                                       op_is(op_at(b, 5), MKWVK_FLAG_KEY64, kS104, 1) && op_is(op_at(b, 6), MKWVK_FLAG_KEY64, kH400, 1) &&
                                                       op_is(op_at(b, 7), MKWVK_FLAG_BOOL, murmur3("DungeonInfo.Cave.IsGetMap"), 1) &&
                                                       op_is(op_at(b, 10), MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyNum"), 4) &&
                                                       op_is(op_at(b, 11), MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyTotalNum"), 4) &&
                                                       op_is(op_at(b, 12), MKWVK_FLAG_INT, murmur3("PouchData.Item_Token_Gold.StockNum"), 1));
        CHECK("never the boss", b.size() == 13);
        ed.refresh(kCave);
        const auto cave = ed.rows(kCave);
        CHECK("the area is all there", cave[0].have == 5 && cave[3].have == 3 && cave[4].have == 4 && cave[4].of == 4);
    }
    // ---- small keys ----
    {
        io.set_int("DungeonInfo.Cave.SmallKeyNum", 0), io.set_int("DungeonInfo.Cave.SmallKeyTotalNum", 2);
        ed.refresh(kCaveKeys);
        CHECK("one more key: in hand and found", ed.edit(kCaveKeys, 0, Edit::More).ok &&
                                                     op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyNum"), 1) &&
                                                     op_is(op_at(io.batches.back(), 1), MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyTotalNum"), 2) == false);
        io.set_int("DungeonInfo.Cave.SmallKeyNum", 4), io.set_int("DungeonInfo.Cave.SmallKeyTotalNum", 4);
        ed.refresh(kCaveKeys);
        const Result more = ed.edit(kCaveKeys, 0, Edit::More);
        CHECK("past the keys the game places", !more.ok && has(more.message, "4 small keys"));
        io.set_int("DungeonInfo.Cave.SmallKeyNum", 0);
        ed.refresh(kCaveKeys);
        CHECK("none to take", !ed.edit(kCaveKeys, 0, Edit::Less).ok);
        CHECK("Clear all takes all", ed.edit(kCave, 4, Edit::ClearAll).ok && op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("DungeonInfo.Cave.SmallKeyTotalNum"), 0));
    }

    // ---- a batch bigger than one ----
    {
        io.hold = true;
        ed.refresh(kAreas);
        const size_t n0 = io.batches.size();
        CHECK("Set all of the big area", ed.edit(kAreas, 3, Edit::SetAll).ok && io.batches.size() == n0 + 1);
        CHECK("its first batch is full", io.batches.back().size() == MKWVK_PROGRESS_MAX_OPS && ed.busy());
        const Result refused = ed.edit(kMeadowChests, 1, Edit::Toggle);
        CHECK("a change is refused while one is waiting", !refused.ok && has(refused.message, "still being applied") && io.batches.size() == n0 + 1);
        io.finish((int)io.batches.size());
        CHECK("the rest goes on when it is done", ed.busy() && io.batches.size() == n0 + 2);
        const size_t total = io.batches[n0].size() + io.batches[n0 + 1].size();
        std::map<uint64_t, int> seen;
        bool in_order = true;
        uint64_t last = 0;
        for (size_t k = n0; k < n0 + 2; k++)
            for (const auto& op : io.batches[k]) {
                if (op.flag.type != MKWVK_FLAG_BOOL) continue;
                seen[op.flag.key]++;
                for (int i = 0; i < 1100; i++)
                    if (op.flag.key == chest_key(1000 + (uint64_t)i)) {
                        in_order = in_order && (uint64_t)i >= last;
                        last = (uint64_t)i;
                    }
            }
        bool once = seen.size() == 1100;
        for (const auto& kv : seen) once = once && kv.second == 1;
        CHECK("all the ops, each flag once, in the order of the area", total >= 1100 && total <= 1102 && once && in_order && io.batches[n0 + 1].size() == total - 1024);
        io.finish((int)io.batches.size());
        CHECK("then it is done", !ed.busy());
        io.hold = false;
        CHECK("and the next change is taken", ed.edit(kMeadowChests, 1, Edit::Toggle).ok);
    }
    // ---- the game stopped a batch, or took none ----
    {
        io.hold = true;
        CHECK("held", ed.edit(kMeadowChests, 2, Edit::Toggle).ok && ed.busy());
        io.finish((int)io.batches.size(), 2);
        CHECK("stopped: not busy, and the status says so", !ed.busy() && has(ed.status(), "stopped"));
        io.hold = false;
        io.refuse = true;
        const Result no = ed.edit(kMeadowChests, 2, Edit::Toggle);
        CHECK("an apply the game refuses is said", !no.ok && has(no.message, "did not take"));
        io.refuse = false;
    }

    // ---- bosses: the end set, the quest and the counters in one batch ----
    {
        ed.refresh(kBosses);
        const auto bosses = ed.rows(kBosses, &title);
        CHECK("the bosses", title == "Bosses" && bosses.size() == 3 && bosses[0].name == "Zorb the Terrible" && bosses[0].kind == RowKind::Toggle &&
                                bosses[0].value == "Not beaten" && bosses[0].enabled && bosses[2].name == "Enemy Dungeon Boss Gale" && !bosses[2].enabled);
        const size_t before = io.batches.size();
        io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Zorb", 0), io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Koume", 0);
        io.set_bool("Zorb_Proof", 0), io.set_bool("Zorb_Outro", 0), io.set_bool("Zorb_Member", 0);
        io.set(MKWVK_FLAG_KEY64, kH400, 0), io.set_bool("DungeonInfo.Cave.IsGetBossKey", 0);
        ed.refresh(kBosses);
        CHECK("marked beaten", ed.edit(kBosses, 0, Edit::Toggle).ok && io.batches.size() == before + 1);
        const auto& b = io.batches.back();
        CHECK("one batch: the proof, the members, the quest step, the counters, the heart container's key, the boss key", b.size() == 9 &&
                  op_is(op_at(b, 0), MKWVK_FLAG_BOOL, murmur3("Zorb_Proof"), 1) && op_is(op_at(b, 1), MKWVK_FLAG_BOOL, murmur3("Zorb_Outro"), 1) &&
                  op_is(op_at(b, 2), MKWVK_FLAG_BOOL, murmur3("Zorb_Member"), 1) && op_is(op_at(b, 3), MKWVK_FLAG_BOOL, murmur3("Zorb_Appear"), 0) &&
                  op_is(op_at(b, 4), MKWVK_FLAG_ENUM, kZorbQuest, (int32_t)kZorbEnd) &&
                  op_is(op_at(b, 5), MKWVK_FLAG_INT, kZorbCounter, 1) &&
                  op_is(op_at(b, 6), MKWVK_FLAG_INT, murmur3("DefeatedEnemyNum.Enemy_DungeonBoss_Koume"), 1) &&
                  op_is(op_at(b, 7), MKWVK_FLAG_KEY64, kH400, 1) && op_is(op_at(b, 8), MKWVK_FLAG_BOOL, murmur3("DungeonInfo.Cave.IsGetBossKey"), 1));
        ed.refresh(kBosses);
        CHECK("beaten", ed.rows(kBosses)[0].on && ed.rows(kBosses)[0].value == "Beaten");
        CHECK("taken away", ed.edit(kBosses, 0, Edit::Toggle).ok);
        const auto& c = io.batches.back();
        CHECK("the flags back to where they start, the quest to the step the fight is at, the counters and keys 0", c.size() == 9 &&
                  op_is(op_at(c, 0), MKWVK_FLAG_BOOL, murmur3("Zorb_Proof"), 0) && op_is(op_at(c, 2), MKWVK_FLAG_BOOL, murmur3("Zorb_Member"), 0) &&
                  op_is(op_at(c, 3), MKWVK_FLAG_BOOL, murmur3("Zorb_Appear"), 1) && op_is(op_at(c, 4), MKWVK_FLAG_ENUM, kZorbQuest, (int32_t)murmur3("Win")) &&
                  op_is(op_at(c, 5), MKWVK_FLAG_INT, kZorbCounter, 0) && op_is(op_at(c, 7), MKWVK_FLAG_KEY64, kH400, 0) &&
                  op_is(op_at(c, 8), MKWVK_FLAG_BOOL, murmur3("DungeonInfo.Cave.IsGetBossKey"), 0));
        // (a quest already past the end step is left where it is)
        io.set_enum("Step_Zorb_Quest", "Complete"), io.set_bool("Zorb_Proof", 0), io.set_bool("Zorb_Outro", 0);
        io.set(MKWVK_FLAG_KEY64, kH400, 0), io.set_bool("DungeonInfo.Cave.IsGetBossKey", 0);
        io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Zorb", 0), io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Koume", 0);
        ed.refresh(kBosses);
        CHECK("marked with the quest past it", ed.edit(kBosses, 0, Edit::Toggle).ok);
        bool quest_written = false;
        for (const auto& op : io.batches.back()) quest_written = quest_written || (op.flag.type == MKWVK_FLAG_ENUM);
        CHECK("the quest is not lowered", !quest_written);
        // (a set the game does not fully declare: shown, not changed)
        const size_t n = io.batches.size();
        const Result gale = ed.edit(kBosses, 2, Edit::Toggle);
        CHECK("refused with the reason", !gale.ok && has(gale.message, "does not have") && io.batches.size() == n);
        CHECK("and help says so", has(ed.help(kBosses, 2), "can be seen, not changed"));
        // (a boss with no set: its counter only)
        CHECK("a boss with only a counter", ed.edit(kBosses, 1, Edit::Toggle).ok && io.batches.back().size() == 1 &&
                  op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("DefeatedEnemyNum.Enemy_DungeonBoss_Plain"), 1));
        // (Set all on the list: the editable ones, in one batch)
        io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Zorb", 0), io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Plain", 0);
        io.set_bool("Zorb_Proof", 0), io.set_bool("Zorb_Outro", 0), io.set_bool("Zorb_Member", 0), io.set_bool("Zorb_Appear", 1);
        io.set_enum("Step_Zorb_Quest", "Fight"), io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Koume", 0);
        io.set(MKWVK_FLAG_KEY64, kH400, 0), io.set_bool("DungeonInfo.Cave.IsGetBossKey", 0);
        ed.refresh(kBosses);
        const size_t m = io.batches.size();
        CHECK("Set all of the bosses", ed.edit(kBosses, 0, Edit::SetAll).ok && io.batches.size() == m + 1 && io.batches.back().size() == 10);
        // (from the area's own page)
        io.set_int("DefeatedEnemyNum.Enemy_DungeonBoss_Zorb", 0);
        ed.refresh(kCaveBoss);
        const auto boss_row = ed.rows(kCaveBoss);
        CHECK("the boss in its area", boss_row.size() == 1 && boss_row[0].name == "Zorb the Terrible" && boss_row[0].kind == RowKind::Toggle);
        CHECK("toggled from there", ed.edit(kCaveBoss, 0, Edit::Toggle).ok);
    }

    // ---- hearts and rupees ----
    {
        io.set_int("PlayerStatus.MaxLife", 20);   // (five hearts: the game's own total here)
        ed.refresh(kHearts);
        auto hearts = ed.rows(kHearts, &title);
        CHECK("hearts, pieces, rupees", title == "Hearts and rupees" && hearts.size() == 3 && hearts[0].name == "Hearts" && hearts[0].kind == RowKind::Adjust &&
                                            hearts[0].have == 5 && hearts[0].of == 5 && hearts[1].name == "Pieces of Heart" && hearts[2].name == "Rupees");
        const Result most = ed.edit(kHearts, 0, Edit::More);
        CHECK("not past the game's hearts", !most.ok && has(most.message, "5 hearts at most"));
        io.set_int("PlayerStatus.MaxLife", 12);
        ed.refresh(kHearts);
        CHECK("not under the start", !ed.edit(kHearts, 0, Edit::Less).ok);
        io.set_int("PlayerStatus.MaxLife", 16);
        ed.refresh(kHearts);
        const size_t n = io.batches.size();
        CHECK("one more heart is a container given through the pouch", ed.edit(kHearts, 0, Edit::More).ok && io.batches.size() == n + 1);
        const MkwVkProgressOp& give = op_at(io.batches.back(), 0);
        CHECK("a pouch add of one", give.op == MKWVK_PROGRESS_POUCH && give.value == 1 && std::string(give.text) == "Obj_Heart_Container" && io.batches.back().size() == 1);
        CHECK("a heart taken", ed.edit(kHearts, 0, Edit::Less).ok && op_at(io.batches.back(), 0).value == -1 && op_at(io.batches.back(), 0).op == MKWVK_PROGRESS_POUCH);
        CHECK("Set all to the game's hearts", ed.edit(kHearts, 0, Edit::SetAll).ok && op_at(io.batches.back(), 0).value == 1);
        CHECK("Clear all to the start", ed.edit(kHearts, 0, Edit::ClearAll).ok && op_at(io.batches.back(), 0).value == -1);
        CHECK("no direct write of life", [&] {
            for (const auto& b : io.batches)
                for (const auto& op : b)
                    if (op.op == MKWVK_PROGRESS_SET && op.flag.key == murmur3("PlayerStatus.MaxLife")) return false;
            return true;
        }());
        io.set_int("PouchData.Obj_Heart_Piece.StockNum", 3), io.set_int("PlayerStatus.MaxLife", 20);
        ed.refresh(kHearts);
        CHECK("a fourth piece would be a heart too many", !ed.edit(kHearts, 1, Edit::More).ok);
        io.set_int("PlayerStatus.MaxLife", 16), io.set_int("PouchData.Obj_Heart_Piece.StockNum", 1);
        ed.refresh(kHearts);
        CHECK("a piece given through the pouch", ed.edit(kHearts, 1, Edit::More).ok && std::string(op_at(io.batches.back(), 0).text) == "Obj_Heart_Piece" &&
                                                     op_at(io.batches.back(), 0).value == 1);
        CHECK("a piece taken", ed.edit(kHearts, 1, Edit::Less).ok && op_at(io.batches.back(), 0).value == -1);
        io.set_int("PouchData.Obj_Heart_Piece.StockNum", 0);
        ed.refresh(kHearts);
        CHECK("none to take", !ed.edit(kHearts, 1, Edit::Less).ok);
        // rupees: against the largest wallet
        io.set_int("PlayerStatus.CurrentRupee", 30);
        ed.refresh(kHearts);
        const Result nowallet = ed.edit(kHearts, 2, Edit::More);
        CHECK("no wallet, no rupees", !nowallet.ok && has(nowallet.message, "wallet"));
        io.set_bool("IsGet.Item_Wallet_Small", 1), io.set_bool("IsGet.Item_Wallet_Medium", 1);
        io.set_int("PlayerStatus.CurrentRupee", 480);
        ed.refresh(kHearts);
        hearts = ed.rows(kHearts);
        CHECK("the wallet's size", hearts[2].of == 500 && hearts[2].have == 480 && hearts[2].value == "480 of 500");
        CHECK("more, clamped to the wallet", ed.edit(kHearts, 2, Edit::More).ok && op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("PlayerStatus.CurrentRupee"), 500));
        io.set_int("PlayerStatus.CurrentRupee", 500);
        ed.refresh(kHearts);
        CHECK("not past it", !ed.edit(kHearts, 2, Edit::More).ok);
        CHECK("Set all fills it, Clear all empties it", ed.edit(kHearts, 2, Edit::ClearAll).ok && op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("PlayerStatus.CurrentRupee"), 0) &&
                                                          (ed.refresh(kHearts), ed.edit(kHearts, 2, Edit::SetAll).ok) &&
                                                          op_is(op_at(io.batches.back(), 0), MKWVK_FLAG_INT, murmur3("PlayerStatus.CurrentRupee"), 500));
    }

    // ---- quests: listed, read-only (a live Enum written under the game's quest manager is undone) ----
    {
        ed.refresh(kQuests);
        const auto q = ed.rows(kQuests, &title);
        CHECK("the quests", title == "Quests" && q.size() == 3 && q[0].name == "Main Quest" && q[0].detail == "Story: Not Ready" && q[0].value == "Not done" &&
                                q[2].name == "Side Quest" && q[2].detail.rfind("Side quest", 0) == 0);
        CHECK("greyed, and help says why", !q[0].enabled && !q[2].enabled && has(ed.help(kQuests, 0), "quest manager"));
        const size_t n = io.batches.size();
        const Result no = ed.edit(kQuests, 0, Edit::Toggle);
        CHECK("an edit is refused and nothing is sent", !no.ok && has(no.message, "quest manager") && io.batches.size() == n);
        io.set_enum("Step_Main_Quest", "Fetch");   // (the last step the game's quest list names counts as done)
        ed.refresh(kQuests);
        CHECK("the last step is done too", ed.rows(kQuests)[0].on && ed.rows(kQuests)[0].value == "Done");
        io.set_enum("Step_Main_Quest", "NotReady");
    }

    // ---- start places ----
    {
        io.set(MKWVK_FLAG_BOOL, kChildhoodFlag, 1);   // (Link is the child)
        ed.refresh(kStarts);
        const auto areas2 = ed.rows(kStarts, &title);
        CHECK("start areas", title == "Start place" && areas2.size() == 4 && areas2[2].name == "Meadow" && areas2[2].kind == RowKind::Folder && areas2[2].value == "4 places");
        const auto places = ed.rows(kMeadowStarts, &title);
        CHECK("places are actions", title == "Start place: Meadow" && places.size() == 4 && places[2].name == "From Cave" && places[2].kind == RowKind::Action &&
                                        places[2].detail == "Meadow Child" && places[0].name == "Default");
        CHECK("with Link the child his map's places are open and the adult's is greyed", places[1].enabled && places[2].enabled && places[3].enabled && !places[0].enabled);
        CHECK("and the help says why", has(ed.help(kMeadowStarts, 0), "other age") && has(ed.help(kMeadowStarts, 2), "takes Link there"));
        const size_t sent = io.batches.size();
        const Result other = ed.edit(kMeadowStarts, 0, Edit::Do);
        CHECK("a start on the other age's map is refused, nothing is sent", !other.ok && has(other.message, "other age") && io.batches.size() == sent);
        CHECK("a start is a travel", ed.edit(kMeadowStarts, 2, Edit::Do).ok);
        const MkwVkProgressOp& t = op_at(io.batches.back(), 0);
        CHECK("the map, a 0, the start", t.op == MKWVK_PROGRESS_TRAVEL && std::string(t.text) == "Meadow_Child" && std::string(t.text + 13) == "FromCave");
        CHECK("Enter on the wrong kind of row is said", !ed.edit(kMeadowStarts, 2, Edit::Toggle).ok);
        io.set(MKWVK_FLAG_BOOL, kChildhoodFlag, 0);   // (the adult: the other way round)
        ed.refresh(kStarts);
        const auto adult = ed.rows(kMeadowStarts);
        CHECK("with Link the adult the adult's place is open and the child's are greyed", adult[0].enabled && !adult[1].enabled && !adult[2].enabled && !adult[3].enabled);
        CHECK("an area's default start has an empty name", ed.edit(kMeadowStarts, 0, Edit::Do).ok && op_at(io.batches.back(), 0).text[std::strlen("Meadow_Adult") + 1] == 0);
        CHECK("a child's start is refused for the adult", !ed.edit(kMeadowStarts, 1, Edit::Do).ok);
        const Path kCaveStarts{4, 0};   // (a map for neither age: Cave, whichever Link is)
        const auto cave = ed.rows(kCaveStarts);
        CHECK("a map for neither age is open to both", cave.size() == 2 && cave[0].enabled && cave[1].enabled);
        io.set(MKWVK_FLAG_BOOL, kChildhoodFlag, MKWVK_FLAG_NONE);   // (the game does not say: nothing is held back)
        ed.refresh(kStarts);
        const auto unknown = ed.rows(kMeadowStarts);
        CHECK("an age the game does not say holds nothing back", unknown[0].enabled && unknown[1].enabled && unknown[2].enabled && unknown[3].enabled);
    }

    // ---- the files are missing ----
    {
        FakeIO fake;
        Editor ed2(&fake);
        ed2.start(missing);
        CHECK("it fails", wait_for(ed2, State::Failed));
        CHECK("with a reason the page shows", has(ed2.status(), "cannot be read") && has(ed2.status(), "ZsDic"));
        CHECK("and edits nothing", ed2.rows(kTop).empty() && !ed2.edit(kMeadowChests, 0, Edit::Toggle).ok && fake.batches.empty() && !ed2.refresh(kTop));
    }
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string romfs = argv[1], missing = argv[2];
    test_readers(romfs, missing);
    test_catalogue(romfs);
    test_editor(romfs, missing);
    std::puts("ok");
    return 0;
}
