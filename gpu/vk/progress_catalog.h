// (longshot) What the Debug tools' Progress editor can show and change: the player's own game files turned into areas, categories and
// entries by rules, once per start (progress_editor.h reads them on a worker thread). Nothing of the game's data is in the source:
// no flag name list, no placement list, no hash taken from the game (progress_boss_sets.h excepted, see there). A rule is a class
// name's prefix (a chest is a placement of a class that starts with Obj_TBox), a name pattern (IsTreasureBoxOpen.<the placement's id>),
// a member of the game's own DungeonInfo struct, a row of the game's own pouch table; a rule only counts what the game's flag list
// declares, so a placement whose flag the game does not have is left out and counted as skipped. The same rules are written again in
// scripts/longshot_save_editor.py (the offline editor), whose categories, ids, order and labels these follow. The flags are kept once
// each in Catalogue::flags and named by their index (Fid) everywhere else, so the editor reads and writes them in one batch.
// No Vulkan or ImGui here: tests/test_progress_catalog.py checks it on a game of its own making.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "game_byml.h"
#include "game_files.h"
#include "progress_api.h"
#include "progress_boss_sets.h"

namespace mkwvk::progress {

// ---------------------------------------------------------------------------------------------------------------- names
/// MurmurHash3 (x86, 32 bits, seed 0): the hash the game names its flags by (of the flag's full name)
inline uint32_t murmur3(std::string_view s) {
    const uint32_t c1 = 0xcc9e2d51u, c2 = 0x1b873593u;
    uint32_t h = 0;
    const size_t blocks = s.size() / 4;
    auto rotl = [](uint32_t x, int r) { return x << r | x >> (32 - r); };
    for (size_t i = 0; i < blocks; i++) {
        uint32_t k = (uint32_t)(unsigned char)s[4 * i] | (uint32_t)(unsigned char)s[4 * i + 1] << 8 | (uint32_t)(unsigned char)s[4 * i + 2] << 16 |
                     (uint32_t)(unsigned char)s[4 * i + 3] << 24;
        k *= c1, k = rotl(k, 15), k *= c2;
        h ^= k, h = rotl(h, 13), h = h * 5 + 0xe6546b64u;
    }
    uint32_t k = 0;
    const size_t tail = blocks * 4;
    switch (s.size() & 3) {
    case 3: k ^= (uint32_t)(unsigned char)s[tail + 2] << 16; [[fallthrough]];
    case 2: k ^= (uint32_t)(unsigned char)s[tail + 1] << 8; [[fallthrough]];
    case 1:
        k ^= (uint32_t)(unsigned char)s[tail];
        k *= c1, k = rotl(k, 15), k *= c2;
        h ^= k;
        break;
    default: break;
    }
    h ^= (uint32_t)s.size();
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

/// Weapon_Sword_Master -> Weapon Sword Master; KakarikoVillage -> Kakariko Village
inline std::string humanize(std::string_view id) {
    std::string out;
    for (size_t i = 0; i < id.size(); i++) {
        const char c = id[i] == '_' ? ' ' : id[i];
        if (i && id[i - 1] != '_' && ((id[i - 1] >= 'a' && id[i - 1] <= 'z') || (id[i - 1] >= '0' && id[i - 1] <= '9')) && c >= 'A' && c <= 'Z')
            out += ' ';
        if (c == ' ' && (out.empty() || out.back() == ' ')) continue;
        out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

/// The area a map belongs to: its name without the age and the variant the game adds (KakarikoVillage_Adult_Alternative)
inline std::string area_of(std::string_view banc) {
    auto strip = [&](std::string_view suffix) {
        if (banc.size() >= suffix.size() && banc.substr(banc.size() - suffix.size()) == suffix) banc.remove_suffix(suffix.size());
    };
    strip("_Alternative");
    if (banc.size() >= 6 && banc.substr(banc.size() - 6) == "_Child") strip("_Child");
    else strip("_Adult");
    return std::string(banc);
}

/// The game's own flag for Link's age: the Bool Sequence_IsChildhood, as the hash of its name (host/hos_main.c reads the same one)
inline constexpr uint32_t kChildhoodFlag = 0xcea220d3u;

/// The age a map is for: 1 the child's (its name ends _Child), 2 the adult's (_Adult, with the variant the game may add after it),
/// 0 either (a map the game names for neither age: a dungeon, a stage)
inline int age_of(std::string_view banc) {
    auto ends = [&](std::string_view suffix) { return banc.size() >= suffix.size() && banc.substr(banc.size() - suffix.size()) == suffix; };
    if (ends("_Alternative")) banc.remove_suffix(12);
    return ends("_Child") ? 1 : ends("_Adult") ? 2 : 0;
}

/// {label: text} of an MSBT message file in UTF-8 (this game's), the text's control tags left out
inline std::unordered_map<std::string, std::string> msbt_strings(const unsigned char* d, size_t size) {
    std::unordered_map<std::string, std::string> out;
    if (size < 0x20 || memcmp(d, "MsgStdBn", 8) || d[0xC] != 0) return out;
    const bool le = d[8] == 0xff && d[9] == 0xfe;
    auto u16 = [&](size_t o) { return o + 2 <= size ? (le ? (unsigned)(d[o] | d[o + 1] << 8) : (unsigned)(d[o] << 8 | d[o + 1])) : 0u; };
    auto u32 = [&](size_t o) {
        if (o + 4 > size) return (uint32_t)0;
        return le ? (uint32_t)d[o] | (uint32_t)d[o + 1] << 8 | (uint32_t)d[o + 2] << 16 | (uint32_t)d[o + 3] << 24
                  : (uint32_t)d[o] << 24 | (uint32_t)d[o + 1] << 16 | (uint32_t)d[o + 2] << 8 | (uint32_t)d[o + 3];
    };
    const unsigned sections = u16(0xE);
    size_t o = 0x20;
    std::vector<std::pair<std::string, uint32_t>> labels;
    std::vector<std::pair<size_t, size_t>> texts;   // (offset, end) of each text in the file
    for (unsigned s = 0; s < sections && o + 16 <= size; s++) {
        const uint32_t len = u32(o + 4);
        const size_t body = o + 16;
        if (len > size - body) break;
        if (!memcmp(d + o, "LBL1", 4)) {
            const uint32_t groups = u32(body);
            for (uint32_t g = 0; g < groups && g < 4096 && 4 + 8 * (size_t)g + 8 <= len; g++) {
                const uint32_t count = u32(body + 4 + 8 * (size_t)g);
                size_t at = u32(body + 8 + 8 * (size_t)g);
                for (uint32_t i = 0; i < count && at < len; i++) {
                    const size_t n = d[body + at];
                    if (at + 1 + n + 4 > len) break;
                    labels.emplace_back(std::string((const char*)d + body + at + 1, n), u32(body + at + 1 + n));
                    at += 1 + n + 4;
                }
            }
        } else if (!memcmp(d + o, "TXT2", 4)) {
            const uint32_t count = u32(body);
            for (uint32_t i = 0; i < count && 4 + 4 * (size_t)i + 4 <= len; i++) {
                const size_t from = u32(body + 4 + 4 * (size_t)i), to = i + 1 < count ? u32(body + 8 + 4 * (size_t)i) : len;
                if (from > to || to > len) break;
                texts.emplace_back(body + from, body + to);
            }
        }
        o = (o + 16 + len + 15) & ~(size_t)15;
    }
    for (const auto& l : labels) {
        if (l.second >= texts.size()) continue;
        std::string text;
        const size_t end = texts[l.second].second;
        for (size_t i = texts[l.second].first; i < end && d[i];) {
            if (d[i] == 0x0E) i += i + 7 <= end ? 7 + u16(i + 5) : end;   // (a control tag: group, type, parameter size, parameters)
            else if (d[i] == 0x0F) i += 5;
            else text += (char)d[i++];
        }
        while (!text.empty() && (text.back() == ' ' || text.back() == '\n' || text.back() == '\t')) text.pop_back();
        size_t lead = 0;
        while (lead < text.size() && (text[lead] == ' ' || text[lead] == '\n' || text[lead] == '\t')) lead++;
        out[l.first] = text.substr(lead);
    }
    return out;
}

// ---------------------------------------------------------------------------------------------------------------- files
/// Where the catalogue reads the game from: the player's romfs (ZsSource), or plain bytes in a test
struct FileSource {
    virtual ~FileSource() = default;
    /// The decoded bytes of a file of the romfs by its path ("GameData/GameDataList.Product.110.byml.zs")
    virtual bool read(const std::string& rel, game_files::Bytes& out) = 0;
    /// The names in a folder of the romfs (files and folders)
    virtual std::vector<std::string> list(const std::string& dir) = 0;
};
class ZsSource final : public FileSource {
public:
    explicit ZsSource(const game_files::ZsFiles& f) : f_(f) {}
    bool read(const std::string& rel, game_files::Bytes& out) override { return f_.read(rel, out); }
    std::vector<std::string> list(const std::string& dir) override { return f_.list(dir); }

private:
    const game_files::ZsFiles& f_;
};

// ------------------------------------------------------------------------------------------------------------- the model
/// A flag is named by its index in Catalogue::flags
using Fid = uint32_t;
constexpr Fid kNoFid = ~0u;

/// One thing to have or miss: a chest opened, a Gold Skulltula taken, a map found
struct Entry {
    std::string name, detail;
    Fid flag = kNoFid;   ///< a Bool (a chest, a dungeon's map) or a key (a Gold Skulltula, a heart container or piece)
};

struct Category {
    enum class Kind : uint8_t { Chests, Skulltulas, Containers, Pieces, Items, Keys, Boss };
    Kind kind = Kind::Chests;
    std::string name;
    std::vector<Entry> entries;
    /// Skulltulas and Pieces: the Int the game counts them in (its pouch stock), which the editor makes equal to what is set
    /// (counter_mod 4: four pieces make a heart, so the stock holds the pieces beyond the last four; 0: the count itself)
    Fid counter = kNoFid;
    int counter_mod = 0;
    /// Keys: the dungeon's small keys in hand and found (Ints), and how many the game places in it
    Fid held = kNoFid, found = kNoFid;
    int total = 0;
    int boss = -1;   ///< Boss: the place in Catalogue::bosses
};

/// A scene as the player knows it: both ages of a map are one area; a placement id that is in both counts once
struct Area {
    std::string key, name;       ///< "KakarikoVillage", "Kakariko Village"
    int order = 0;               ///< the game's own area index (GameBancParam AreaIndex), the least of its maps'
    std::vector<std::string> bancs;
    std::vector<Category> categories;
};

struct BossFlag {
    Fid flag = kNoFid;
    int end = 0;      ///< the value the end of the fight leaves it at
    int normal = 0;   ///< its default: what clearing the boss writes back
};
struct Boss {
    std::string id, name, area;   ///< "Gohma", what the game calls it, the area it is placed in
    Fid counter = kNoFid;         ///< DefeatedEnemyNum.<boss>
    std::vector<Fid> parts;       ///< the kill counters of the parts that count as it (the two sisters of one boss)
    bool has_set = false;         ///< progress_boss_sets.h has an end set for it
    bool editable = true;         ///< false: the set names a flag this game does not declare
    std::string note;             ///< why it is not editable
    std::vector<BossFlag> proof, members;
    Fid quest = kNoFid;           ///< the quest's Enum
    std::vector<uint32_t> steps;  ///< its enumerators' hashes in the game's order
    unsigned end_at = 0;          ///< the place in steps the end of the fight leaves it at
    Fid container = kNoFid;       ///< the key of the heart container the dungeon holds (a boss with an end set; none: no such flag)
    Fid boss_key = kNoFid;        ///< the dungeon's IsGetBossKey (a dungeon that has a boss key)
};

struct Quest {
    std::string id, name, kind;   ///< "Main_Quest", "Main Quest", "Story" or "Side quest"
    Fid flag = kNoFid;            ///< Step_<id>, an Enum
    std::vector<uint32_t> steps;  ///< the hashes of its enumerators in the game's order
    std::vector<std::string> step_names;
    std::vector<uint32_t> done;   ///< the values that are the quest done: Complete, and the last step the game's quest list names
    uint32_t finish = 0, first = 0;   ///< the value that finishes it, and the one that is not started
};

struct Start {
    std::string banc, name, label;   ///< the map and the start's name in it ("" for the map's own), words for the page
    int age = 0;                     ///< the age the map is for (age_of)
};
struct StartArea {
    std::string key, name;
    std::vector<Start> starts;
};

struct Hearts {
    Fid max_life = kNoFid, piece_counter = kNoFid;
    int start = 0, containers = 0, pieces = 0, cap = 0;   ///< hearts at the start, containers and pieces the game places, hearts at most
    std::string container_row, piece_row;                 ///< the pouch contents that raise it
};

struct Rupees {
    struct Wallet {
        Fid get = kNoFid;   ///< IsGet.<row>
        int cap = 0;
    };
    Fid current = kNoFid;
    std::vector<Wallet> wallets;   ///< by size
};

struct Catalogue {
    std::string error;   ///< why nothing was made (the files are not there)
    std::vector<MkwVkFlag> flags;
    std::vector<Area> areas;     ///< those with something to show, by name
    std::vector<Boss> bosses;    ///< by area, then name
    std::vector<Quest> quests;
    std::vector<StartArea> starts;
    Fid age_child = kNoFid;   ///< the Bool for Link being the child: a start on the other age's map is not offered
    Hearts hearts;
    Rupees rupees;
    int skipped = 0;             ///< placements the game keeps no flag of: left out
    std::string summary;         ///< the numbers, for the page's status line
};

// --------------------------------------------------------------------------------------------------------------- building
namespace detail {

using byml::Node;
using byml::Type;
using game_files::Bytes;

inline bool starts_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }
inline bool ends_with(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(s.size() - p.size()) == p; }

/// An id as the game writes it into a flag's name: the decimal of its 64 bits (signed only when the file stores it so)
inline std::string id_text(const Node& n) { return n.type() == Type::Int64 ? std::to_string(n.as_int()) : std::to_string(n.as_u64()); }

/// The highest-numbered file of a family in a folder: the stem, a number, the end ("GameDataList.Product.", "110", ".byml.zs")
inline std::string find_versioned(FileSource& src, const std::string& dir, std::string_view stem, std::string_view end) {
    std::string best;
    long best_n = -1;
    for (const std::string& name : src.list(dir)) {
        if (!starts_with(name, stem) || !ends_with(name, end) || name.size() <= stem.size() + end.size()) continue;
        const std::string mid = name.substr(stem.size(), name.size() - stem.size() - end.size());
        if (mid.find_first_not_of("0123456789") != std::string::npos) continue;
        const long n = atol(mid.c_str());
        if (n > best_n) best_n = n, best = dir + "/" + name;
    }
    return best;
}

struct Decl {
    uint8_t kind = 0;   // 1 Bool, 2 Int, 3 Enum, 4 Struct
    int32_t def = 0;
};

class Builder {
public:
    Builder(FileSource& src, const BossSetHashes* sets, int nsets, const char* language) : src_(src), sets_(sets), nsets_(nsets), lang_(language) {}

    Catalogue run() {
        if (!read_flags()) return std::move(c_);
        if (!read_placements()) return std::move(c_);
        read_text();
        read_pouch();
        make_areas();
        make_bosses();
        read_quests();
        read_starts();
        make_summary();
        return std::move(c_);
    }

private:
    // ---- the flag list: which flags the game declares, and of what kind ----
    bool read_flags() {
        const std::string path = find_versioned(src_, "GameData", "GameDataList.Product.", ".byml.zs");
        if (path.empty() || !src_.read(path, gd_bytes_)) return fail("the game folder has no GameData/GameDataList");
        gd_.open(gd_bytes_.data(), gd_bytes_.size());
        const Node data = gd_.root().at("Data");
        if (!data.valid()) return fail("GameData/GameDataList is not a flag list this version reads");
        decl_.reserve(32768);
        for (const auto& kv : {std::pair<const char*, uint8_t>{"Bool", 1}, {"Int", 2}, {"Enum", 3}, {"Struct", 4}}) {
            const Node list = data.at(kv.first);
            for (uint32_t i = 0; i < list.size(); i++) {
                const Node e = list[i];
                const uint32_t h = (uint32_t)e.at("Hash").as_u64();
                Decl d;
                d.kind = kv.second;
                if (kv.second <= 3) d.def = (int32_t)e.at("DefaultValue").as_int();
                decl_[h] = d;
                if (kv.second == 3) enums_[h] = e;
                if (kv.second == 4) structs_[h] = e;
            }
        }
        const Node keys = data.at("Bool64bitKey");
        key_set_.reserve(keys.size() * 2);
        for (uint32_t i = 0; i < keys.size(); i++) key_set_.insert(keys[i].at("Hash").as_u64());
        if (decl_.empty()) return fail("GameData/GameDataList holds no flags");
        return true;
    }
    bool fail(const char* why) {
        c_.error = why;
        return false;
    }
    const Decl* find_decl(const std::string& name, uint8_t kind) const {
        const auto it = decl_.find(murmur3(name));
        return it != decl_.end() && it->second.kind == kind ? &it->second : nullptr;
    }
    bool declared(uint32_t hash, uint8_t kind) const {
        const auto it = decl_.find(hash);
        return it != decl_.end() && it->second.kind == kind;
    }
    Fid intern(int type, uint64_t key) {
        const auto k = std::make_pair(type, key);
        const auto it = fids_.find(k);
        if (it != fids_.end()) return it->second;
        MkwVkFlag f;
        f.type = (uint8_t)type, f.key = key;
        c_.flags.push_back(f);
        return fids_[k] = (Fid)c_.flags.size() - 1;
    }
    Fid bool_flag(const std::string& name) { return find_decl(name, 1) ? intern(MKWVK_FLAG_BOOL, murmur3(name)) : kNoFid; }
    Fid int_flag(const std::string& name) { return find_decl(name, 2) ? intern(MKWVK_FLAG_INT, murmur3(name)) : kNoFid; }

    // ---- the placements: what each map holds ----
    struct Chest {
        std::string banc, where, drop;
        int room = -1;
        bool has_room = false;
    };
    struct Placed {
        std::string banc, where;
    };
    struct Anchor {
        std::string kind;       // "flag", "actor" or "anchor"
        std::string text;       // the payload as the offline editor sorts it
        std::string banc, where;
        std::string path;       // flag
        uint64_t ref = 0;       // actor: the placement the anchor refers to
        std::string chest_name; // actor: the chest flag's id text
    };

    static std::string where_text(const Node& translate) {
        std::string w;
        for (uint32_t i = 0; i < 3 && i < translate.size(); i++) {
            char b[40];
            snprintf(b, sizeof b, "%.0f", translate[i].as_float());
            if (i) w += ", ";
            w += b;
        }
        return w;
    }

    bool read_placements() {
        std::map<std::string, std::string> folder;   // banc -> its folder
        for (const std::string& dir : src_.list("Banc")) {
            for (const std::string& name : src_.list("Banc/" + dir)) {
                for (const char* kind : {"_Dynamic", "_Static"}) {
                    const std::string tail = std::string(kind) + ".bcett.byml.zs";
                    if (ends_with(name, tail) && name.size() > tail.size()) folder[name.substr(0, name.size() - tail.size())] = dir;
                }
            }
        }
        if (folder.empty()) return fail("the game folder has no Banc placements");
        for (const auto& b : folder) {
            const std::string area = area_of(b.first);
            bancs_[area].push_back(b.first);
            all_bancs_.insert(b.first);
        }
        // (the dream world holds the boss rush's copies of the boss rooms and chests: none of it is progress)
        for (const auto& b : folder) {
            if (b.second == "DreamWorld") continue;
            for (const char* kind : {"Dynamic", "Static"}) {
                Bytes bytes;
                if (!src_.read("Banc/" + b.second + "/" + b.first + "_" + kind + ".bcett.byml.zs", bytes)) continue;
                byml::Doc doc(bytes.data(), bytes.size());
                const Node actors = doc.root().at("Actors");
                for (uint32_t i = 0; i < actors.size(); i++) scan_actor(b.first, actors[i]);
            }
        }
        return true;
    }

    void scan_actor(const std::string& banc, const Node& a) {
        const std::string_view gy = a.at("Gyaml").as_string();
        if (gy.empty()) return;
        const Node hash = a.at("Hash");
        const uint64_t hs = hash.as_u64();
        const Node dyn = a.at("Dynamic");
        const bool is_chest = starts_with(gy, "Obj_TBox"), is_skull = gy == "Enemy_Skulltula_Gold", is_container = gy == "Obj_Heart_Container",
                   is_anchor = gy == "HeartPieceAnchor";
        std::string_view drop;
        if (dyn.valid()) drop = dyn.at("Drop__DropActor").as_string();
        const std::string area = area_of(banc);
        if (is_chest || is_skull || is_container || is_anchor) {
            const std::string where = where_text(a.at("Translate"));
            if (is_chest && !chests_.count(hs)) {
                if (decl_.count(murmur3("IsTreasureBoxOpen." + id_text(hash)))) {
                    Chest c;
                    c.banc = banc, c.where = where, c.drop = std::string(drop);
                    if (dyn.valid() && dyn.at("DefaultDungeonRoomIndex").valid()) c.has_room = true, c.room = (int)dyn.at("DefaultDungeonRoomIndex").as_int();
                    chests_[hs] = c, chest_ids_[hs] = id_text(hash);
                } else {
                    missing_chests_.insert(hs);
                }
            } else if (is_skull) {
                if (key_set_.count(hs)) skulls_.emplace(hs, Placed{banc, where});
                else missing_skulls_.insert(hs);
            } else if (is_container) {
                if (key_set_.count(hs)) containers_.emplace(hs, Placed{banc, where});
                else missing_containers_.insert(hs);
            } else if (is_anchor) {
                Anchor an;
                an.banc = banc, an.where = where;
                const std::string_view path = dyn.valid() ? dyn.at("HeartPieceAnchor_GameDataPath").as_string() : std::string_view();
                uint64_t ref = 0;
                bool has_ref = false;
                const Node links = a.at("Links");
                for (uint32_t i = 0; i < links.size() && !has_ref; i++)
                    if (links[i].at("Src").as_u64() == hs) ref = links[i].at("Dst").as_u64(), has_ref = true;
                if (!path.empty()) {
                    an.kind = "flag", an.path = std::string(path), an.text = "'" + an.path + "'";
                } else if (has_ref) {
                    an.kind = "actor", an.ref = ref, an.text = std::to_string(ref);
                } else {
                    an.kind = "anchor", an.ref = hs, an.text = std::to_string(hs);
                }
                const std::string key = "('" + an.kind + "', " + an.text + ")";
                anchors_.emplace(key, std::move(an));
            }
        }
        // (the dungeon's contents: a chest or a pickup that drops a map, a compass, the boss key or a small key)
        if (!drop.empty() || starts_with(gy, "Obj_Dungeon_SmallKey")) {
            for (const char* what : {"Map", "Compass", "BossKey"})
                if (drop == std::string("Item_Dungeon_") + what) dungeon_items_[area][what]++;
            if (drop == "Item_Dungeon_SmallKey" || gy == "Obj_Dungeon_SmallKey") small_keys_[area].insert("a" + std::to_string(hs));
            for (std::string_view source : {gy, drop})
                if (starts_with(source, "Obj_Dungeon_SmallKey_") && source.size() > 21) small_keys_[area].insert("n" + std::string(source.substr(21)));
        }
        // (a boss: Enemy_DungeonBoss_<Name>; the parts of a boss and its variants have an underscore more)
        if (starts_with(gy, "Enemy_DungeonBoss_")) {
            const std::string_view id = gy.substr(18);
            if (!id.empty() && std::all_of(id.begin(), id.end(), [](char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'); })) {
                const std::string counter = "DefeatedEnemyNum." + std::string(gy);
                if (find_decl(counter, 2) && !boss_seen_.count(std::string(id))) {
                    boss_seen_.insert(std::string(id));
                    placed_bosses_.push_back({std::string(id), std::string(gy), area, counter});
                }
            }
        }
    }

    // ---- the game's own words ----
    void read_text() {
        const std::string path = find_versioned(src_, "Mals", std::string(lang_) + ".Product.", ".sarc.zs");
        Bytes archive;
        if (path.empty() || !src_.read(path, archive)) return;
        std::vector<game_files::SarcEntry> files;
        if (!game_files::sarc_entries(archive, files)) return;
        for (const game_files::SarcEntry& f : files)
            if (f.name == "ActorMsg/PouchContent.msbt" || f.name == "ActorMsg/Enemy.msbt")
                for (auto& kv : msbt_strings(archive.data() + f.offset, f.size)) text_[kv.first] = std::move(kv.second);
    }
    std::string name_of(const std::string& id) const {
        const auto it = text_.find(id + "_Name");
        return it != text_.end() && !it->second.empty() ? it->second : humanize(id);
    }

    // ---- the pouch: the rows hearts, tokens and the wallet come from ----
    void read_pouch() {
        Bytes bytes;
        const std::string path = find_versioned(src_, "RSDB", "PouchActorInfo.Product.", ".rstbl.byml.zs");
        if (path.empty() || !src_.read(path, bytes)) return;
        byml::Doc doc(bytes.data(), bytes.size());
        const Node rows = doc.root();
        for (uint32_t i = 0; i < rows.size(); i++) {
            const Node row = rows[i];
            const std::string id(row.at("__RowId").as_string());
            const std::string_view deal = row.at("PouchSpecialDeal").as_string();
            if (id.empty()) continue;
            if (deal == "HeartContainer" && c_.hearts.container_row.empty()) c_.hearts.container_row = id;
            if (deal == "HeartPiece" && c_.hearts.piece_row.empty()) {
                const Fid f = int_flag("PouchData." + id + ".StockNum");
                if (f != kNoFid) c_.hearts.piece_row = id, c_.hearts.piece_counter = f;
            }
            if (deal == "TokenGold" && token_counter_ == kNoFid) token_counter_ = int_flag("PouchData." + id + ".StockNum");
            if (row.at("MaxNumGameData").as_string() == "Rupee" && row.at("AfterExpansionMaxNum").as_int() > 0) {
                const Fid get = bool_flag("IsGet." + id);
                if (get != kNoFid) {
                    Rupees::Wallet w;
                    w.get = get, w.cap = (int)row.at("AfterExpansionMaxNum").as_int();
                    c_.rupees.wallets.push_back(w);
                }
            }
        }
        std::sort(c_.rupees.wallets.begin(), c_.rupees.wallets.end(), [](const Rupees::Wallet& a, const Rupees::Wallet& b) { return a.cap < b.cap; });
    }

    // ---- areas and their categories ----
    static Category make(Category::Kind kind, const char* name) {
        Category c;
        c.kind = kind, c.name = name;
        return c;
    }

    void make_areas() {
        c_.hearts.max_life = int_flag("PlayerStatus.MaxLife");
        c_.rupees.current = int_flag("PlayerStatus.CurrentRupee");
        auto cat = [&](const std::string& area, Category::Kind kind, const char* name) -> Category& {
            Area& a = area_entry(area);
            for (Category& c : a.categories)
                if (c.kind == kind) return c;
            a.categories.push_back(make(kind, name));
            return a.categories.back();
        };

        // chests: IsTreasureBoxOpen.<the placement's id>, in the order room, position, id
        {
            struct Row {
                int room;
                std::string where;
                uint64_t id;
                const Chest* chest;
            };
            std::map<std::string, std::vector<Row>> rows;
            for (const auto& kv : chests_) rows[area_of(kv.second.banc)].push_back({kv.second.has_room ? kv.second.room : -1, kv.second.where, kv.first, &kv.second});
            for (auto& r : rows) {
                std::sort(r.second.begin(), r.second.end(), [](const Row& a, const Row& b) {
                    if (a.room != b.room) return a.room < b.room;
                    if (a.where != b.where) return a.where < b.where;
                    if (a.id != b.id) return a.id < b.id;
                    return a.chest->drop < b.chest->drop;
                });
                Category& c = cat(r.first, Category::Kind::Chests, "Chests opened");
                int n = 0;
                for (const Row& row : r.second) {
                    Entry e;
                    std::string content = "empty";
                    if (!row.chest->drop.empty()) {
                        const auto t = text_.find(row.chest->drop + "_Name");
                        std::string d = row.chest->drop;
                        if (starts_with(d, "TBox_")) d = d.substr(5);
                        else if (starts_with(d, "Item_")) d = d.substr(5);
                        content = t != text_.end() && !t->second.empty() ? t->second : humanize(d);
                    }
                    e.name = "Chest " + std::to_string(++n) + " (" + content + ")";
                    e.detail = (row.chest->has_room ? "room " + std::to_string(row.room) + " at " : std::string("at ")) + row.where;
                    e.flag = intern(MKWVK_FLAG_BOOL, murmur3("IsTreasureBoxOpen." + chest_ids_[row.id]));
                    c.entries.push_back(std::move(e));
                }
            }
        }
        // Gold Skulltulas and heart containers: one key each; the game places the same one in the child's and the adult's map
        auto placed_by_area = [&](const std::map<uint64_t, Placed>& placed, Category::Kind kind, const char* title, bool numbered, const char* single) {
            std::map<std::string, std::vector<std::pair<std::string, uint64_t>>> rows;
            for (const auto& kv : placed) rows[area_of(kv.second.banc)].push_back({kv.second.where, kv.first});
            for (auto& r : rows) {
                std::sort(r.second.begin(), r.second.end());
                Category& c = cat(r.first, kind, title);
                int n = 0;
                for (const auto& p : r.second) {
                    Entry e;
                    e.name = numbered ? std::string(single) + " " + std::to_string(++n) : std::string(single);
                    e.detail = "at " + p.first;
                    e.flag = intern(MKWVK_FLAG_KEY64, p.second);
                    c.entries.push_back(std::move(e));
                }
            }
        };
        placed_by_area(skulls_, Category::Kind::Skulltulas, "Gold Skulltulas", true, "Gold Skulltula");
        for (auto& kv : areas_)
            for (Category& c : kv.second.categories)
                if (c.kind == Category::Kind::Skulltulas) c.counter = token_counter_, c.counter_mod = 0;
        placed_by_area(containers_, Category::Kind::Containers, "Heart containers", false, "Heart container");
        for (const auto& kv : areas_)
            for (const Category& k : kv.second.categories)
                if (k.kind == Category::Kind::Containers && !k.entries.empty()) container_of_[kv.first] = k.entries[0].flag;

        // heart pieces: what each anchor on the game's map names; one that names no flag the game keeps is left out
        {
            std::map<std::string, std::vector<const Anchor*>> rows;
            for (const auto& kv : anchors_) rows[area_of(kv.second.banc)].push_back(&kv.second);
            c_.hearts.pieces = (int)anchors_.size();
            for (auto& r : rows) {
                std::vector<std::pair<std::string, const Anchor*>> sorted;
                for (const Anchor* a : r.second) sorted.push_back({"('" + a->kind + "', " + a->text + ")", a});
                std::sort(sorted.begin(), sorted.end());
                int n = 0;
                for (const auto& s : sorted) {
                    const Anchor& a = *s.second;
                    Entry e;
                    const std::string label = "Heart piece " + std::to_string(++n);   // (the place among all the anchors, a skipped one's too: the offline editor's id)
                    if (a.kind == "flag" && find_decl(a.path, 1)) {
                        e.name = label + " (" + humanize(a.path) + ")", e.flag = intern(MKWVK_FLAG_BOOL, murmur3(a.path)), e.detail = "";
                    } else if (a.kind == "actor" && chests_.count(a.ref)) {
                        e.name = label + " (in a chest)", e.flag = intern(MKWVK_FLAG_BOOL, murmur3("IsTreasureBoxOpen." + chest_ids_[a.ref])), e.detail = "at " + a.where;
                    } else if (a.kind == "actor" && key_set_.count(a.ref)) {
                        e.name = label, e.flag = intern(MKWVK_FLAG_KEY64, a.ref), e.detail = "at " + a.where;
                    } else {
                        c_.skipped++;   // (a marker that names no flag of the game's list)
                        continue;
                    }
                    Category& c = cat(r.first, Category::Kind::Pieces, "Heart pieces");
                    c.counter = c_.hearts.piece_counter, c.counter_mod = 4;
                    c.entries.push_back(std::move(e));
                }
            }
        }
        c_.skipped += (int)(missing_chests_.size() + missing_skulls_.size() + missing_containers_.size());

        // hearts: the container each boss leaves, and a heart for each four of the pieces the game marks on its map
        if (c_.hearts.max_life != kNoFid) {
            const Decl* d = find_decl("PlayerStatus.MaxLife", 2);
            c_.hearts.start = d ? d->def / 4 : 0;
        }
        c_.hearts.containers = (int)containers_.size();
        c_.hearts.cap = c_.hearts.start + c_.hearts.containers + c_.hearts.pieces / 4;

        // dungeons: the struct of each dungeon names the flags of its map, compass, boss key and keys
        const uint32_t member_map = murmur3("IsGetMap"), member_compass = murmur3("IsGetCompass"), member_boss = murmur3("IsGetBossKey"),
                       member_keys = murmur3("SmallKeyNum"), member_total = murmur3("SmallKeyTotalNum");
        for (const auto& areas : bancs_) {
            const std::string& area = areas.first;
            const auto st = structs_.find(murmur3("DungeonInfo." + area));
            if (st == structs_.end()) continue;
            std::unordered_map<uint32_t, uint32_t> members;
            const Node list = st->second.at("DefaultValue");
            for (uint32_t i = 0; i < list.size(); i++) members[(uint32_t)list[i].at("Hash").as_u64()] = (uint32_t)list[i].at("Value").as_u64();
            if (!members.count(member_map)) continue;
            const auto contents = dungeon_items_.find(area);
            for (const auto& what : {std::tuple<const char*, uint32_t, const char*>{"Map", member_map, "Map"},
                                     {"Compass", member_compass, "Compass"}, {"BossKey", member_boss, "Boss key"}}) {
                const auto m = members.find(std::get<1>(what));
                if (contents == dungeon_items_.end() || !contents->second.count(std::get<0>(what)) || m == members.end() || !declared(m->second, 1)) continue;
                Entry e;
                e.name = std::get<2>(what), e.flag = intern(MKWVK_FLAG_BOOL, m->second);
                if (std::string(std::get<0>(what)) == "BossKey") boss_key_of_[area] = e.flag;
                cat(area, Category::Kind::Items, "Maps, compasses, boss keys").entries.push_back(std::move(e));
            }
            const auto keys = small_keys_.find(area);
            const auto held = members.find(member_keys), found = members.find(member_total);
            if (keys != small_keys_.end() && !keys->second.empty() && held != members.end() && found != members.end() && declared(held->second, 2) &&
                declared(found->second, 2)) {
                Category& c = cat(area, Category::Kind::Keys, "Small keys");
                c.total = (int)keys->second.size();
                c.held = intern(MKWVK_FLAG_INT, held->second), c.found = intern(MKWVK_FLAG_INT, found->second);
            }
        }
    }

    /// The area of a key, made when it is not there yet
    Area& area_entry(const std::string& key) {
        Area& a = areas_[key];
        if (a.key.empty()) a.key = key, a.name = humanize(key);
        return a;
    }

    // ---- bosses ----
    void make_bosses() {
        std::sort(placed_bosses_.begin(), placed_bosses_.end(), [](const PlacedBoss& a, const PlacedBoss& b) {
            return a.area != b.area ? a.area < b.area : a.id < b.id;
        });
        // (the sisters of the Spirit Temple count as the boss they become: a part is no boss of its own)
        std::map<std::string, std::vector<std::string>> parts;   // area -> the kill counters of its parts
        std::vector<const PlacedBoss*> bosses;
        for (const PlacedBoss& p : placed_bosses_) {
            if (p.id == "Koume" || p.id == "Kotake") parts[p.area].push_back(p.counter);
            else bosses.push_back(&p);
        }
        for (const PlacedBoss* p : bosses) {
            Boss b;
            b.id = p->id, b.name = name_of(p->cls), b.area = p->area;
            const uint32_t counter_hash = murmur3(p->counter);
            b.counter = intern(MKWVK_FLAG_INT, counter_hash);
            for (const std::string& part : parts[p->area]) b.parts.push_back(intern(MKWVK_FLAG_INT, murmur3(part)));
            for (int i = 0; i < nsets_; i++) {
                if (sets_[i].counter != counter_hash) continue;
                b.has_set = true;
                fill_set(b, sets_[i]);
                break;
            }
            if (b.has_set && b.editable) {   // (the dungeon's own heart container and boss key come with its boss)
                const auto container = container_of_.find(b.area), key = boss_key_of_.find(b.area);
                if (container != container_of_.end()) b.container = container->second;
                if (key != boss_key_of_.end()) b.boss_key = key->second;
            }
            Category c = make(Category::Kind::Boss, "Boss");
            c.boss = (int)c_.bosses.size();
            area_entry(b.area).categories.push_back(std::move(c));
            c_.bosses.push_back(std::move(b));
        }
        // the areas, by name, each with its categories in the page's order and the game's own area index
        for (auto& kv : areas_) {
            Area a = std::move(kv.second);
            std::stable_sort(a.categories.begin(), a.categories.end(), [](const Category& x, const Category& y) { return x.kind < y.kind; });
            a.bancs = bancs_[a.key];
            std::sort(a.bancs.begin(), a.bancs.end());
            for (const std::string& banc : a.bancs) {
                Bytes bytes;
                if (!src_.read("Banc/GameBancParam/" + banc + ".game__banc__GameBancParam.bgyml", bytes)) continue;
                byml::Doc doc(bytes.data(), bytes.size());
                const int idx = (int)doc.root().at("AreaIndex").as_int();
                if (!a.order || (idx && idx < a.order)) a.order = idx;
            }
            c_.areas.push_back(std::move(a));
        }
        areas_.clear();
    }

    /// The end set of a boss, when this game's flag list declares every flag in it and the quest's enumerators
    void fill_set(Boss& b, const BossSetHashes& s) {
        auto missing = [&](const char* why) {
            b.editable = false, b.note = why;
        };
        const auto quest = enums_.find(s.quest);
        if (quest == enums_.end() || !declared(s.quest, 3)) return missing("its quest is not in this game's flag list");
        std::set<uint32_t> values;
        const Node raw = quest->second.at("RawValues");
        for (uint32_t i = 0; i < raw.size(); i++) values.insert(murmur3(raw[i].as_string()));
        unsigned n = 0;
        while (n < kBossSteps && s.steps[n]) {
            if (!values.count(s.steps[n])) return missing("its quest's steps are not those of this game");
            n++;
        }
        if (s.end_at >= n || s.steps[s.end_at] != s.end) return missing("its quest's end step is not in this game");
        for (const BossFlagHash& f : s.proof)
            if (f.hash && !declared(f.hash, 1)) return missing("its end set names a flag this game does not have");
        for (const BossFlagHash& f : s.members)
            if (f.hash && !declared(f.hash, 1)) return missing("its end set names a flag this game does not have");
        for (const BossFlagHash& f : s.proof)
            if (f.hash) b.proof.push_back({intern(MKWVK_FLAG_BOOL, f.hash), f.end, decl_[f.hash].def});
        for (const BossFlagHash& f : s.members)
            if (f.hash) b.members.push_back({intern(MKWVK_FLAG_BOOL, f.hash), f.end, decl_[f.hash].def});
        b.quest = intern(MKWVK_FLAG_ENUM, s.quest);
        b.steps.assign(s.steps, s.steps + n);
        b.end_at = s.end_at;
    }

    // ---- quests ----
    void read_quests() {
        Bytes bytes;
        const std::string path = find_versioned(src_, "RSDB", "Challenge.Product.", ".rstbl.byml.zs");
        if (path.empty() || !src_.read(path, bytes)) return;
        byml::Doc doc(bytes.data(), bytes.size());
        const Node rows = doc.root();
        const uint32_t main_kind = murmur3("Main"), sub_kind = murmur3("Sub");
        for (uint32_t i = 0; i < rows.size(); i++) {
            const Node row = rows[i];
            std::string_view id = row.at("__RowId").as_string();
            const size_t slash = id.rfind('/');
            if (slash != std::string_view::npos) id.remove_prefix(slash + 1);
            id = id.substr(0, id.find('.'));
            if (id.empty()) continue;
            const auto en = enums_.find(murmur3("Step_" + std::string(id)));
            if (en == enums_.end()) continue;
            const uint32_t kind = (uint32_t)row.at("Category").as_u64();
            if (kind != main_kind && kind != sub_kind) continue;   // (the mini-games and tutorials: state machines that go back to Ready, never finished)
            Quest q;
            q.id = std::string(id);
            q.kind = kind == main_kind ? "Story" : "Side quest";
            std::string label(id);
            for (const char* prefix : {"SubEvent_", "Minigame_"})
                if (starts_with(label, prefix)) label = label.substr(strlen(prefix));
            q.name = humanize(label);
            const Node raw = en->second.at("RawValues");
            if (!raw.size()) continue;
            std::string last;
            const Node steps = row.at("Steps");
            if (steps.size()) last = std::string(steps[steps.size() - 1].at("Name").as_string());
            bool complete = false;
            for (uint32_t k = 0; k < raw.size(); k++) {
                const std::string v(raw[k].as_string());
                q.steps.push_back(murmur3(v)), q.step_names.push_back(v);
                if (v == "Complete") complete = true;
                if ((v == "Complete" || v == last) && std::find(q.done.begin(), q.done.end(), murmur3(v)) == q.done.end()) q.done.push_back(murmur3(v));
            }
            q.finish = complete ? murmur3("Complete") : murmur3(last);
            q.first = q.steps[0];
            q.flag = intern(MKWVK_FLAG_ENUM, murmur3("Step_" + std::string(id)));
            c_.quests.push_back(std::move(q));
        }
        std::stable_sort(c_.quests.begin(), c_.quests.end(), [](const Quest& a, const Quest& b) {
            if (a.kind != b.kind) return a.kind == "Story";
            return a.id < b.id;
        });
    }

    // ---- start places ----
    void read_starts() {
        c_.age_child = intern(MKWVK_FLAG_BOOL, kChildhoodFlag);
        Bytes bytes;
        if (!src_.read("Banc/BancBasedResource/StartPos.byml.zs", bytes)) return;
        byml::Doc doc(bytes.data(), bytes.size());
        const Node table = doc.root();
        std::map<std::string, std::vector<Start>> by_area;
        for (uint32_t i = 0; i < table.size(); i++) {
            const std::string banc(table.key_at(i));
            if (!all_bancs_.count(banc)) continue;   // (it cannot be loaded: no placement files)
            const Node names = table[i];
            std::vector<std::string> sorted;
            for (uint32_t k = 0; k < names.size(); k++) sorted.push_back(std::string(names.key_at(k)));
            std::sort(sorted.begin(), sorted.end());
            for (const std::string& n : sorted) by_area[area_of(banc)].push_back({banc, n, n.empty() ? "Default" : humanize(n), age_of(banc)});
        }
        for (auto& kv : by_area) {
            StartArea a;
            a.key = kv.first, a.name = humanize(kv.first);
            std::sort(kv.second.begin(), kv.second.end(), [](const Start& x, const Start& y) {
                return x.banc != y.banc ? x.banc < y.banc : x.name < y.name;
            });
            a.starts = std::move(kv.second);
            c_.starts.push_back(std::move(a));
        }
    }

    void make_summary() {
        int chests = 0, skulls = 0, containers = 0, pieces = 0, items = 0;
        for (const Area& a : c_.areas)
            for (const Category& c : a.categories) {
                switch (c.kind) {
                case Category::Kind::Chests: chests += (int)c.entries.size(); break;
                case Category::Kind::Skulltulas: skulls += (int)c.entries.size(); break;
                case Category::Kind::Containers: containers += (int)c.entries.size(); break;
                case Category::Kind::Pieces: pieces += (int)c.entries.size(); break;
                case Category::Kind::Items: items += (int)c.entries.size(); break;
                default: break;
                }
            }
        char b[300];
        snprintf(b, sizeof b, "%d areas, %d chests, %d Gold Skulltulas, %d heart containers, %d heart pieces, %d dungeon items, %d bosses, %d quests (%d skipped)",
                 (int)c_.areas.size(), chests, skulls, containers, pieces, items, (int)c_.bosses.size(), (int)c_.quests.size(), c_.skipped);
        c_.summary = b;
    }

    struct PlacedBoss {
        std::string id, cls, area, counter;
    };

    FileSource& src_;
    const BossSetHashes* sets_;
    int nsets_;
    const char* lang_;
    Catalogue c_;
    Bytes gd_bytes_;
    byml::Doc gd_;
    std::unordered_map<uint32_t, Decl> decl_;
    std::unordered_map<uint32_t, Node> enums_, structs_;
    std::unordered_set<uint64_t> key_set_;
    std::map<std::pair<int, uint64_t>, Fid> fids_;
    std::map<std::string, std::vector<std::string>> bancs_;
    std::set<std::string> all_bancs_;
    std::unordered_map<uint64_t, Chest> chests_;
    std::unordered_map<uint64_t, std::string> chest_ids_;
    std::unordered_set<uint64_t> missing_chests_, missing_skulls_, missing_containers_;
    std::map<uint64_t, Placed> skulls_, containers_;
    std::map<std::string, Anchor> anchors_;
    std::map<std::string, std::map<std::string, int>> dungeon_items_;
    std::map<std::string, std::set<std::string>> small_keys_;
    std::set<std::string> boss_seen_;
    std::vector<PlacedBoss> placed_bosses_;
    std::unordered_map<std::string, std::string> text_;
    Fid token_counter_ = kNoFid;
    std::map<std::string, Area> areas_;
    std::map<std::string, Fid> container_of_, boss_key_of_;   // (by area)
};

}   // namespace detail

/// The catalogue of the game a FileSource reads. sets, n: the end sets of the bosses (progress_boss_sets.h's, or a test's own);
/// language: the game's text archive to take names from (Mals/<language>.Product.<n>.sarc.zs). Never throws: a game without
/// its files gives a Catalogue with error set and nothing else.
inline Catalogue build(FileSource& source, const BossSetHashes* sets, int n, const char* language = "USen") {
    return detail::Builder(source, sets, n, language).run();
}
inline Catalogue build(FileSource& source) {
    int n = 0;
    const BossSetHashes* sets = boss_set_hashes(&n);
    return build(source, sets, n);
}

}   // namespace mkwvk::progress
