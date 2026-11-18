// gpu/vk/shader_store.h against a temporary folder (tests/test_shader_store.py): the store off and on, the stamp's folder and the
// shared one, what a game folder's cache/ gives the store (moved, merged, left), the record for the launcher, and a second holder
// of a part falling back to cache/. No Vulkan, no game.
#include "../gpu/vk/shader_store.h"

#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
static int failures = 0;
#define CHECK(c)                                                                \
    do {                                                                        \
        if (!(c)) std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c), failures++; \
    } while (0)

static void write(const std::string& path, const std::vector<char>& bytes) {
    fs::create_directories(fs::path(path).parent_path());
    FILE* f = std::fopen(path.c_str(), "wb");
    std::fwrite(bytes.data(), 1, bytes.size(), f);
    std::fclose(f);
}
static std::vector<char> read(const std::string& path) {
    std::vector<char> out;
    if (FILE* f = std::fopen(path.c_str(), "rb")) {
        char b[4096];
        for (size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) out.insert(out.end(), b, b + n);
        std::fclose(f);
    }
    return out;
}
static void put64(std::vector<char>& v, uint64_t x) { v.insert(v.end(), (char*)&x, (char*)&x + 8); }
static void put32(std::vector<char>& v, uint32_t x) { v.insert(v.end(), (char*)&x, (char*)&x + 4); }
/// A program cache's head as disk_init writes it: magic, version, the stamp at 8
static std::vector<char> programs(uint64_t stamp) {
    std::vector<char> v;
    put32(v, 0x47504b48), put32(v, 1), put64(v, stamp);
    v.insert(v.end(), 64, 'p');
    return v;
}
/// Pipeline notes: the stamp, the record's size (24 here), then records
static std::vector<char> notes(uint64_t stamp, const std::vector<int>& recs) {
    std::vector<char> v;
    put64(v, stamp), put64(v, 24);
    for (int r : recs) v.insert(v.end(), 24, (char)('a' + r));
    return v;
}
static std::vector<char> computes(const std::vector<uint64_t>& keys) {
    std::vector<char> v = {'H', 'K', 'C', 'O', 'M', 'P', '1', 0};
    for (uint64_t k : keys) put64(v, k);
    return v;
}
static size_t records(const std::string& path, size_t head, size_t rec) {
    const size_t n = read(path).size();
    return n < head ? 0 : (n - head) / rec;
}

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    const std::string top = std::string(argv[1]) + "/";
    const uint64_t stamp = 0x1122334455667788ull, other = 0x99aabbccddeeff00ull;
    using shader_store::Where;

    {   // (a stamp's folder: named by the stamp and this toolchain; another stamp, another folder)
        CHECK(shader_store::folder_key(stamp) != stamp);
        CHECK(shader_store::folder_key(stamp) != shader_store::folder_key(other));
        CHECK(shader_store::toolchain_key() != 0xCBF29CE484222325ull);   // (this compiler and library named something)
    }

    {   // (off: unset, empty or 0; every file in cache/, no store made)
        CHECK(shader_store::root_from_env(nullptr).empty());
        CHECK(shader_store::root_from_env("").empty());
        CHECK(shader_store::root_from_env("0").empty());
        CHECK(shader_store::root_from_env("C:/s") == "C:/s/");
        shader_store::state() = {};
        const std::string cache = top + "off/cache/";
        fs::create_directories(cache);
        auto& s = shader_store::open_stamped(nullptr, cache, stamp);
        shader_store::open_shared(nullptr, cache);
        CHECK(s.stamped == Where::Off && s.shared == Where::Off);
        CHECK(shader_store::stamped_path("longshot_programs.bin") == cache + "longshot_programs.bin");
        CHECK(shader_store::shared_path("longshot_computes.bin") == cache + "longshot_computes.bin");
        CHECK(!fs::exists(cache + shader_store::kRecord));
    }

    const std::string store = top + "store/";
    {   // (on: the stamp's folder and the shared one, the record, the last use; a cache/ of this stamp moved in, whole)
        shader_store::state() = {};
        const std::string cache = top + "a/cache/";
        write(cache + "longshot_programs.bin", programs(stamp));
        write(cache + "longshot_programs.idx", {'i', 'd', 'x'});
        write(cache + "longshot_pipelines.bin", notes(stamp, {0, 1}));
        write(cache + "longshot_prepared.bin", {'r'});
        uint64_t st = stamp;
        write(cache + "longshot_vk_pipelines.stamp", std::vector<char>((char*)&st, (char*)&st + 8));
        write(cache + "longshot_vk_pipelines.bin", {'v', 'k'});
        write(cache + "longshot_vk_pipelines_play_3.bin", {'p', '3'});
        write(cache + "longshot_computes.bin", computes({1, 2}));
        write(cache + "longshot_prepare_skipped", {});   // (the game folder's own: never moved)
        auto& s = shader_store::open_stamped(store.c_str(), cache, stamp);
        shader_store::open_shared(store.c_str(), cache);
        const std::string dir = store + shader_store::hex(shader_store::folder_key(stamp)) + "/";
        CHECK(s.stamped == Where::Store && s.shared == Where::Store);
        CHECK(shader_store::stamped_path("longshot_programs.bin") == dir + "longshot_programs.bin");
        CHECK(shader_store::stamped_path("") == dir);
        CHECK(shader_store::shared_path("longshot_computes.bin") == store + "shared/longshot_computes.bin");
        for (const char* n : {"longshot_programs.bin", "longshot_programs.idx", "longshot_pipelines.bin", "longshot_prepared.bin",
                              "longshot_vk_pipelines.bin"}) {
            CHECK(fs::exists(dir + n));
            CHECK(!fs::exists(cache + n));
        }
        CHECK(read(dir + "longshot_programs.bin") == programs(stamp));
        CHECK(fs::exists(store + "shared/longshot_computes.bin") && !fs::exists(cache + "longshot_computes.bin"));
        CHECK(fs::exists(cache + "longshot_prepare_skipped"));
        int plays = 0;
        for (const auto& e : fs::directory_iterator(dir))
            plays += e.path().filename().string().rfind(shader_store::kPlayPrefix, 0) == 0;
        CHECK(plays == 1 && !fs::exists(cache + "longshot_vk_pipelines_play_3.bin"));
        CHECK(fs::exists(dir + shader_store::kLastUsed));
        const std::vector<char> rec = read(cache + shader_store::kRecord);
        const std::string text(rec.begin(), rec.end());
        CHECK(text == "store=" + store + "\nstamp=" + shader_store::hex(shader_store::folder_key(stamp)) + "\ntranslation=" +
                      shader_store::hex(stamp) + "\n");
    }

    {   // (a second build of the same stamp: the store's files stay, cache/'s notes and lists give what it lacks, a pipeline cache
        // goes in as a play file; the program cache the store has is left in cache/)
        // (the first holder above still holds both parts in this process: a holder that is not this one is what a second
        // process sees; the parts' locks are by folder, so a store under another name stands in for it here)
        shader_store::state() = {};
        const std::string store2 = top + "store2/", dir = store2 + shader_store::hex(shader_store::folder_key(stamp)) + "/";
        write(dir + "longshot_programs.bin", programs(stamp));
        write(dir + "longshot_pipelines.bin", notes(stamp, {0, 1}));
        write(dir + "longshot_vk_pipelines.bin", {'m'});
        write(dir + "longshot_pipelines.bin.built", {'s'});
        write(store2 + "shared/longshot_computes.bin", computes({1, 2}));
        const std::string cache = top + "b/cache/";
        std::vector<char> theirs = programs(stamp);
        theirs.push_back('x');
        write(cache + "longshot_programs.bin", theirs);
        write(cache + "longshot_pipelines.bin", notes(stamp, {1, 2, 3}));
        uint64_t st = stamp;
        write(cache + "longshot_vk_pipelines.stamp", std::vector<char>((char*)&st, (char*)&st + 8));
        write(cache + "longshot_vk_pipelines.bin", {'b'});
        write(cache + "longshot_pipelines.bin.built", {'c'});
        write(cache + "longshot_computes.bin", computes({2, 3}));
        auto& s = shader_store::open_stamped(store2.c_str(), cache, stamp);
        shader_store::open_shared(store2.c_str(), cache);
        CHECK(records(dir + "longshot_pipelines.bin", 16, 24) == 4);   // (0, 1 kept; 2, 3 taken in; 1 once)
        CHECK(!fs::exists(cache + "longshot_pipelines.bin"));
        CHECK(records(store2 + "shared/longshot_computes.bin", 8, 8) == 3);
        CHECK(!fs::exists(cache + "longshot_computes.bin"));
        CHECK(read(dir + "longshot_vk_pipelines.bin") == std::vector<char>{'m'});
        CHECK(!fs::exists(cache + "longshot_vk_pipelines.bin"));
        CHECK(read(dir + "longshot_programs.bin") == programs(stamp));   // (the store's own)
        CHECK(read(cache + "longshot_programs.bin") == theirs);            // (left, for a later merge)
        // (the notes' pipeline cache came in, as a play file: the store's precompile record stays; cache/'s, of its own notes, goes)
        CHECK(read(dir + "longshot_pipelines.bin.built") == std::vector<char>{'s'});
        CHECK(!fs::exists(cache + "longshot_pipelines.bin.built"));
        bool left_said = false;   // (the program cache left in cache/ is said, so its GB can go)
        for (const auto& line : s.said) left_said |= line.find("a program cache of this stamp stays in " + cache) == 0;
        CHECK(left_said);
    }

    {   // (notes taken in without their pipeline cache: not built, so the store's precompile record goes and the next start builds)
        shader_store::state() = {};
        const std::string store5 = top + "store5/", dir = store5 + shader_store::hex(shader_store::folder_key(stamp)) + "/";
        write(dir + "longshot_programs.bin", programs(stamp));
        write(dir + "longshot_pipelines.bin", notes(stamp, {0}));
        write(dir + "longshot_pipelines.bin.built", {'s'});
        const std::string cache = top + "e/cache/";
        write(cache + "longshot_programs.bin", programs(stamp));
        write(cache + "longshot_pipelines.bin", notes(stamp, {4}));
        write(cache + "longshot_pipelines.bin.built", {'c'});   // (says cache/'s notes were built, not the store's)
        shader_store::open_stamped(store5.c_str(), cache, stamp);
        CHECK(records(dir + "longshot_pipelines.bin", 16, 24) == 2);
        CHECK(!fs::exists(dir + "longshot_pipelines.bin.built"));
        CHECK(!fs::exists(cache + "longshot_pipelines.bin.built"));
    }

    {   // (another stamp's cache/: nothing of it moves; notes of another stamp are not merged. Its program cache and its driver's
        // pipeline cache, which a start without the store drops in place, are dropped here too, and said)
        shader_store::state() = {};
        const std::string store3 = top + "store3/", cache = top + "c/cache/", dir = store3 + shader_store::hex(shader_store::folder_key(stamp)) + "/";
        write(cache + "longshot_programs.bin", programs(other));
        write(cache + "longshot_programs.idx", {'i'});
        write(cache + "longshot_prepared.bin", {'r'});
        write(cache + "longshot_vk_pipelines.bin", std::vector<char>(32, 'v'));
        write(cache + "longshot_vk_pipelines_play_3.bin", {'p'});
        write(cache + "longshot_vk_pipelines.stamp", std::vector<char>((char*)&other, (char*)&other + 8));
        write(dir + "longshot_pipelines.bin", notes(stamp, {0}));
        write(cache + "longshot_pipelines.bin", notes(other, {5}));
        auto& s = shader_store::open_stamped(store3.c_str(), cache, stamp);
        CHECK(!fs::exists(cache + "longshot_programs.bin") && !fs::exists(cache + "longshot_programs.idx"));
        CHECK(!fs::exists(dir + "longshot_programs.bin"));
        CHECK(!fs::exists(cache + "longshot_vk_pipelines.bin") && !fs::exists(cache + "longshot_vk_pipelines_play_3.bin"));
        CHECK(!fs::exists(cache + "longshot_vk_pipelines.stamp") && !fs::exists(dir + "longshot_vk_pipelines.bin"));
        CHECK(fs::exists(cache + "longshot_prepared.bin"));
        CHECK(records(dir + "longshot_pipelines.bin", 16, 24) == 1);
        bool said = false;
        for (const auto& line : s.said) said |= line.rfind("dropped 5 files made for another translator from " + cache, 0) == 0;
        CHECK(said);
    }
    {   // (a program cache whose stamp cannot be read, and a pipeline cache with no stamp file: nothing says another translator
        // made them, so they stay)
        shader_store::state() = {};
        const std::string store7 = top + "store7/", cache = top + "c7/cache/";
        write(cache + "longshot_programs.bin", {'x', 'y'});
        write(cache + "longshot_vk_pipelines.bin", std::vector<char>(32, 'v'));
        shader_store::open_stamped(store7.c_str(), cache, stamp);
        CHECK(fs::exists(cache + "longshot_programs.bin") && fs::exists(cache + "longshot_vk_pipelines.bin"));
    }

    {   // (a part another holds: this run's files of that part stay in cache/, and the record is left as it was, naming the stamp
        // before, so the next start that holds the store lets that one go)
        shader_store::state() = {};
        const std::string cache = top + "d/cache/";
        const std::string before = "store=" + store + "\nstamp=" + shader_store::hex(shader_store::folder_key(other)) + "\n";
        write(cache + shader_store::kRecord, std::vector<char>(before.begin(), before.end()));
        auto& s = shader_store::open_stamped(store.c_str(), cache, stamp);   // (store's parts are held: the first block)
        shader_store::open_shared(store.c_str(), cache);
        CHECK(s.stamped == Where::Fallback && s.shared == Where::Fallback);
        CHECK(shader_store::stamped_path("longshot_programs.bin") == cache + "longshot_programs.bin");
        CHECK(shader_store::shared_path("longshot_computes.bin") == cache + "longshot_computes.bin");
        const std::vector<char> rec = read(cache + shader_store::kRecord);
        CHECK(std::string(rec.begin(), rec.end()) == before);
    }

    // (the hand-over: a game folder moving to another stamp lets go of the one it used before, unless another folder uses it, keep
    // is asked for, or another holds it. A store each, since this process keeps every part it took)
    const uint64_t moved_to = 0x0102030405060708ull;
    const std::string prev_name = shader_store::hex(shader_store::folder_key(stamp));   // (the folder's stamp before)
    const auto setup = [&](const std::string& name) {
        const std::string root = top + name + "/", cache = top + name + "-g1/cache/";
        write(root + prev_name + "/longshot_programs.bin", programs(stamp));
        write(cache + shader_store::kRecord, std::vector<char>{});
        const std::string rec = "store=" + root + "\nstamp=" + prev_name + "\n";
        write(cache + shader_store::kRecord, std::vector<char>(rec.begin(), rec.end()));
        const std::string game = shader_store::game_of(cache);
        write(shader_store::user_marker(root + prev_name + "/", game), std::vector<char>(game.begin(), game.end()));
        return std::make_pair(root, cache);
    };
    const auto other_user = [&](const std::string& root, const std::string& name, bool alive) {
        const std::string cache = top + name + "/cache/";
        const std::string rec = "stamp=" + prev_name + "\n";
        write(cache + shader_store::kRecord, std::vector<char>(rec.begin(), rec.end()));
        const std::string game = shader_store::game_of(cache);
        write(shader_store::user_marker(root + prev_name + "/", game), std::vector<char>(game.begin(), game.end()));
        if (!alive) fs::remove_all(top + name);
    };
    const auto gone_soon = [](const std::string& root) {   // (no folder set aside left: the deletion runs on a thread)
        for (int i = 0; i < 100; i++) {
            bool left = false;
            for (const auto& e : fs::directory_iterator(root)) left |= e.path().filename().string().find(".going-") != std::string::npos;
            if (!left) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    };
    {   // (no other user: the old stamp goes, the new one has this folder's marker, and the record names the new one)
        shader_store::state() = {};
        auto [root, cache] = setup("h1");
        auto& s = shader_store::open_stamped(root.c_str(), cache, moved_to);
        const std::string now = shader_store::hex(shader_store::folder_key(moved_to));
        CHECK(s.stamped == Where::Store);
        CHECK(!fs::exists(root + prev_name));
        CHECK(gone_soon(root));
        CHECK(fs::exists(shader_store::user_marker(root + now + "/", shader_store::game_of(cache))));
        CHECK(shader_store::recorded_stamp(cache) == now);
    }
    {   // (another game folder still on it: it stays, without this folder's marker)
        shader_store::state() = {};
        auto [root, cache] = setup("h2");
        other_user(root, "h2-g2", true);
        shader_store::open_stamped(root.c_str(), cache, moved_to);
        CHECK(fs::exists(root + prev_name + "/longshot_programs.bin"));
        CHECK(!fs::exists(shader_store::user_marker(root + prev_name + "/", shader_store::game_of(cache))));
    }
    {   // (a marker whose folder is gone does not count: let go)
        shader_store::state() = {};
        auto [root, cache] = setup("h3");
        other_user(root, "h3-g3", false);
        shader_store::open_stamped(root.c_str(), cache, moved_to);
        CHECK(!fs::exists(root + prev_name));
    }
    {   // (keep asked for: both stay)
        shader_store::state() = {};
        auto [root, cache] = setup("h4");
        shader_store::open_stamped(root.c_str(), cache, moved_to, "1");
        CHECK(fs::exists(root + prev_name + "/longshot_programs.bin"));
        CHECK(fs::exists(root + shader_store::hex(shader_store::folder_key(moved_to))));
    }
    {   // (another holds it: it stays)
        shader_store::state() = {};
        auto [root, cache] = setup("h5");
        CHECK(shader_store::hold(root + prev_name + "/"));   // (as a running game would)
        CHECK(shader_store::held_elsewhere(root + prev_name + "/"));
        shader_store::open_stamped(root.c_str(), cache, moved_to);
        CHECK(fs::exists(root + prev_name + "/longshot_programs.bin"));
    }
    {   // (the same stamp again: nothing let go; a folder an earlier run set aside is swept)
        shader_store::state() = {};
        auto [root, cache] = setup("h6");
        fs::create_directories(root + ".dead.going-1/sub");
        shader_store::open_stamped(root.c_str(), cache, stamp);
        CHECK(fs::exists(root + prev_name + "/longshot_programs.bin"));
        CHECK(gone_soon(root));
    }
    {   // (a folder's marker: on Windows every spelling of one path is one folder; elsewhere a path's case and a backslash in a name
        // make other folders, each its own marker, and one moving to another stamp leaves the other's stamp where it is)
#ifdef _WIN32
        CHECK(shader_store::user_marker(top, "C:\\Games\\Longshot\\") == shader_store::user_marker(top, "c:/games/longshot/"));
#else
        CHECK(shader_store::user_marker(top, "/games/A/") != shader_store::user_marker(top, "/games/a/"));
        CHECK(shader_store::user_marker(top, "/games/a\\b/") != shader_store::user_marker(top, "/games/a/b/"));
        shader_store::state() = {};
        auto [root, cache] = setup("h7");   // (its game folder: <top>h7-g1/)
        other_user(root, "H7-g1", true);    // (the same name in capitals: another folder here, still on the stamp)
        shader_store::open_stamped(root.c_str(), cache, moved_to);
        CHECK(fs::exists(root + prev_name + "/longshot_programs.bin"));
        CHECK(fs::exists(shader_store::user_marker(root + prev_name + "/", top + "H7-g1/")));
#endif
    }

    {   // (a lock only looked at for a moment, as scripts/shader_store.py ls does: hold waits it out instead of falling back)
        const std::string dir = top + "w1/";
        fs::create_directories(dir);
#ifdef _WIN32
        const HANDLE peek = CreateFileA((dir + ".lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        CHECK(peek != INVALID_HANDLE_VALUE);
        std::thread done([peek] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); CloseHandle(peek); });
#else
        const int peek = open((dir + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        CHECK(peek >= 0 && flock(peek, LOCK_EX | LOCK_NB) == 0);
        std::thread done([peek] { std::this_thread::sleep_for(std::chrono::milliseconds(300)); close(peek); });
#endif
        CHECK(shader_store::hold(dir));
        done.join();
    }

    {   // (merge_records: different heads, nothing; a record cut short is not taken)
        const std::string a = top + "m/a.bin", b = top + "m/b.bin";
        write(a, computes({1}));
        std::vector<char> other_head = {'X', 'X', 'X', 'X', 'X', 'X', 'X', 0};
        put64(other_head, 7);
        write(b, other_head);
        CHECK(shader_store::merge_records(a, b, 8, 8) == -1 && fs::exists(b));
        std::vector<char> cut = computes({2});
        cut.push_back(1);
        write(b, cut);
        CHECK(shader_store::merge_records(a, b, 8, 8) == 1 && !fs::exists(b));
        CHECK(records(a, 8, 8) == 2);
    }

    std::printf(failures ? "shader store: %d failed\n" : "shader store: ok\n", failures);
    return failures ? 1 : 0;
}
