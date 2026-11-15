// gpu/vk/shader_store.h against a temporary folder (tests/test_shader_store.py): the store off and on, the stamp's folder and the
// shared one, what a game folder's cache/ gives the store (moved, merged, left), the record for the launcher, and a second holder
// of a part falling back to cache/. No Vulkan, no game.
#include "../gpu/vk/shader_store.h"

#include <cstdio>
#include <string>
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
        write(store2 + "shared/longshot_computes.bin", computes({1, 2}));
        const std::string cache = top + "b/cache/";
        std::vector<char> theirs = programs(stamp);
        theirs.push_back('x');
        write(cache + "longshot_programs.bin", theirs);
        write(cache + "longshot_pipelines.bin", notes(stamp, {1, 2, 3}));
        uint64_t st = stamp;
        write(cache + "longshot_vk_pipelines.stamp", std::vector<char>((char*)&st, (char*)&st + 8));
        write(cache + "longshot_vk_pipelines.bin", {'b'});
        write(cache + "longshot_computes.bin", computes({2, 3}));
        shader_store::open_stamped(store2.c_str(), cache, stamp);
        shader_store::open_shared(store2.c_str(), cache);
        CHECK(records(dir + "longshot_pipelines.bin", 16, 24) == 4);   // (0, 1 kept; 2, 3 taken in; 1 once)
        CHECK(!fs::exists(cache + "longshot_pipelines.bin"));
        CHECK(records(store2 + "shared/longshot_computes.bin", 8, 8) == 3);
        CHECK(!fs::exists(cache + "longshot_computes.bin"));
        CHECK(read(dir + "longshot_vk_pipelines.bin") == std::vector<char>{'m'});
        CHECK(!fs::exists(cache + "longshot_vk_pipelines.bin"));
        CHECK(read(dir + "longshot_programs.bin") == programs(stamp));   // (the store's own)
        CHECK(read(cache + "longshot_programs.bin") == theirs);            // (left, for a later merge)
    }

    {   // (another stamp's cache/: nothing of it moves; notes of another stamp are not merged)
        shader_store::state() = {};
        const std::string store3 = top + "store3/", cache = top + "c/cache/", dir = store3 + shader_store::hex(shader_store::folder_key(stamp)) + "/";
        write(cache + "longshot_programs.bin", programs(other));
        write(cache + "longshot_prepared.bin", {'r'});
        write(dir + "longshot_pipelines.bin", notes(stamp, {0}));
        write(cache + "longshot_pipelines.bin", notes(other, {5}));
        shader_store::open_stamped(store3.c_str(), cache, stamp);
        CHECK(fs::exists(cache + "longshot_programs.bin") && !fs::exists(dir + "longshot_programs.bin"));
        CHECK(fs::exists(cache + "longshot_prepared.bin"));
        CHECK(records(dir + "longshot_pipelines.bin", 16, 24) == 1);
    }

    {   // (a part another holds: this run's files of that part stay in cache/, and the record still names the stamp)
        shader_store::state() = {};
        const std::string cache = top + "d/cache/";
        fs::create_directories(cache);
        auto& s = shader_store::open_stamped(store.c_str(), cache, stamp);   // (store's parts are held: the first block)
        shader_store::open_shared(store.c_str(), cache);
        CHECK(s.stamped == Where::Fallback && s.shared == Where::Fallback);
        CHECK(shader_store::stamped_path("longshot_programs.bin") == cache + "longshot_programs.bin");
        CHECK(shader_store::shared_path("longshot_computes.bin") == cache + "longshot_computes.bin");
        const std::vector<char> rec = read(cache + shader_store::kRecord);
        CHECK(std::string(rec.begin(), rec.end()).find("stamp=" + shader_store::hex(shader_store::folder_key(stamp))) != std::string::npos);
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
