// (longshot) One store of shader caches for every game folder (LONGSHOT_SHADER_CACHE=<folder>): a build whose shader translation
// is the same as one the store holds (program_cache_stamp: the translator, the cache format, and what of this GPU and these
// switches the translation reads) uses those caches as they are, so it prepares nothing. Set by the Longshot Launcher (beside its
// builds) and scripts/dev_packs.py; unset, empty or 0: every file stays in the game folder's cache/, as before.
//
//   <store>/<stamp>/   (named by the program cache's stamp and the toolchain: folder_key) what is good for one stamp only: the translated programs, the module ids, the pipeline notes and their
//                      predictions, the prepare's record, the driver's pipeline cache and its play files
//   <store>/shared/    what is good for any build: the compute lists and the pipeline-state lists play adds to
//
// One game at a time on each: a second run of the same stamp (two folders, an A/B) keeps its files in its own cache/, and the
// store takes them in at a later start (consume). The game never deletes a stamp's folder: it writes which stamp it used
// (<game folder>/cache/longshot_shader_store.txt, and <stamp>/longshot_last_used's time), and the launcher lets go of the
// stamps no build uses (and keeps the newest LONGSHOT_SHADER_CACHE_KEEP of the rest).
//
// Standard library and the platform's lock only, no Vulkan: tests/test_shader_store.py builds it alone.
#pragma once
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#undef min
#undef max
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace shader_store {

// (the files of one stamp, and the play files' prefix: what consume moves in from a game folder's cache/; scripts/dev_packs.py's
// CACHES and tests/test_shader_store.py name the same)
inline const char* const kStamped[] = {"longshot_programs.bin", "longshot_programs.idx", "longshot_programs.zst.bin",
                                       "longshot_programs.zst.idx", "longshot_module_ids.bin", "longshot_pipelines.bin",
                                       "longshot_pipelines.bin.predicted", "longshot_pipelines.bin.predicted_keys",
                                       "longshot_pipelines.bin.built", "longshot_prepared.bin", "longshot_vk_pipelines.bin",
                                       "longshot_vk_pipelines.stamp"};
inline const char* const kShared[] = {"longshot_computes.bin", "longshot_compute_variants.bin", "longshot_pipeline_states.bin",
                                      "longshot_pipeline_states_v1.bin"};
inline const char* kPlayPrefix = "longshot_vk_pipelines_play_";
inline const char* kRecord = "longshot_shader_store.txt";   // (in the game folder's cache/: the stamp this folder last used)
inline const char* kLastUsed = "longshot_last_used";        // (in a stamp's folder: its time is the last start that used it)

enum class Where { Off, Store, Fallback };

struct State {
    Where stamped = Where::Off, shared = Where::Off;
    std::string root, stamp_dir, shared_dir, cache_dir;   // (each with its separator at the end)
    uint64_t stamp = 0;
    std::vector<std::string> said;   // (what open did, for the log)
};

inline State& state() {
    static State s;
    return s;
}

/// (the two parts open on whichever threads first ask for a file of each)
inline std::mutex& mutex() {
    static std::mutex mu;
    return mu;
}

inline std::string hex(uint64_t v) {
    char b[17];
    snprintf(b, sizeof b, "%016llx", (unsigned long long)v);
    return b;
}

/// The compiler and the C++ library this back end was built with. A stamp's folder is named by both and the stamp (folder_key),
/// so caches never cross a toolchain: the program cache keeps its records' Shader::Info as it lies in memory, and the stamp has the
/// library's version for libc++ and Microsoft's but nothing for libstdc++ (vk_shader.cpp translator_stamp; HumanBean on
/// LongshotLauncher#78). Before the store each version had its folder and its tools, so its caches never met another toolchain
inline uint64_t toolchain_key() {
    uint64_t h = 0xCBF29CE484222325ull;
    const auto add = [&h](const std::string& s) {
        for (const char c : s) h = (h ^ (uint8_t)c) * 1099511628211ull;
    };
#if defined(__VERSION__)
    add(__VERSION__);
#elif defined(_MSC_FULL_VER)
    add("msc " + std::to_string(_MSC_FULL_VER));
#endif
#if defined(_LIBCPP_VERSION)
    add("libc++ " + std::to_string(_LIBCPP_VERSION));
#elif defined(__GLIBCXX__)
    add("libstdc++ " + std::to_string(__GLIBCXX__));
#elif defined(_MSVC_STL_VERSION)
    add("msvc stl " + std::to_string(_MSVC_STL_VERSION));
#endif
    return h;
}

/// A stamp's folder's name: the program cache's stamp and the toolchain's (toolchain_key)
inline uint64_t folder_key(uint64_t stamp) {
    uint64_t h = toolchain_key();
    for (int i = 0; i < 8; i++) h = (h ^ ((stamp >> (8 * i)) & 0xff)) * 1099511628211ull;
    return h;
}

inline std::string with_sep(std::string p) {
    if (!p.empty() && p.back() != '/' && p.back() != '\\') p += '/';
    return p;
}

/// The store's folder LONGSHOT_SHADER_CACHE names, or "" (unset, empty or 0)
inline std::string root_from_env(const char* value) {
    if (!value || !*value || !strcmp(value, "0")) return {};
    return with_sep(value);
}

/// One process at a time on dir, held until the process ends: false when another holds it. A file, <dir>/.lock, so that anything
/// can tell a folder in use the same way whatever it calls the path (the launcher before it lets a stamp go, scripts/shader_store.py):
/// on Windows kept open with no sharing (another open of it fails), elsewhere locked with flock
inline bool hold(const std::string& dir) {
#ifdef _WIN32
    const HANDLE held = CreateFileA((dir + ".lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    return held != INVALID_HANDLE_VALUE;   // (the handle stays open: the folder is this process's until it ends)
#else
    const int fd = open((dir + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return false;
    }
    return true;
#endif
}

inline bool exists(const std::string& p) {
    std::error_code ec;
    return std::filesystem::exists(p, ec);
}

/// The 8 bytes at offset in path, or 0
inline uint64_t read_u64(const std::string& path, long offset) {
    uint64_t v = 0;
    if (FILE* f = fopen(path.c_str(), "rb")) {
        if (fseek(f, offset, SEEK_SET) != 0 || fread(&v, 8, 1, f) != 1) v = 0;
        fclose(f);
    }
    return v;
}

/// from moved to to, whole: a rename, else (another drive) a copy as to.part renamed in, then from removed. false: left as it was
inline bool move_file(const std::string& from, const std::string& to) {
    std::error_code ec;
    std::filesystem::rename(from, to, ec);
    if (!ec) return true;
    const std::string part = to + ".part";
    std::filesystem::copy_file(from, part, std::filesystem::copy_options::overwrite_existing, ec);
    if (!ec) std::filesystem::rename(part, to, ec);
    if (ec) {
        std::filesystem::remove(part, ec);
        return false;
    }
    std::filesystem::remove(from, ec);
    return true;
}

/// The records of src that dst lacks appended to dst, then src removed: both a header of head bytes, the same in both, then records
/// of rec bytes (rec_at: where the header says how long a record is, a u32 at that offset, else rec as given). Records are told
/// apart by their bytes. Nothing done (-1) when the headers differ (another stamp, another layout) or a file cannot be read;
/// the count appended otherwise
inline int merge_records(const std::string& dst, const std::string& src, size_t head, size_t rec, long rec_at = -1) {
    FILE* a = fopen(dst.c_str(), "rb");
    FILE* b = fopen(src.c_str(), "rb");
    std::vector<char> ha(head), hb(head);
    const bool heads = a && b && fread(ha.data(), 1, head, a) == head && fread(hb.data(), 1, head, b) == head && ha == hb;
    if (heads && rec_at >= 0) {
        uint32_t n = 0;
        memcpy(&n, ha.data() + rec_at, 4);
        rec = n;
    }
    if (!heads || rec == 0 || rec > (1u << 20)) {
        if (a) fclose(a);
        if (b) fclose(b);
        return -1;
    }
    const auto hash = [](const std::vector<char>& r) {
        uint64_t h = 0xCBF29CE484222325ull;
        for (const char c : r) h = (h ^ (uint8_t)c) * 1099511628211ull;
        return h;
    };
    std::vector<char> r(rec);
    std::vector<uint64_t> have;
    while (fread(r.data(), 1, rec, a) == rec) have.push_back(hash(r));
    fclose(a);
    std::sort(have.begin(), have.end());
    std::vector<std::vector<char>> add;
    while (fread(r.data(), 1, rec, b) == rec)
        if (!std::binary_search(have.begin(), have.end(), hash(r))) add.push_back(r), have.insert(std::upper_bound(have.begin(), have.end(), hash(r)), hash(r));
    fclose(b);
    if (!add.empty()) {
        FILE* out = fopen(dst.c_str(), "ab");
        if (!out) return -1;
        bool ok = true;
        for (const auto& x : add) ok = ok && fwrite(x.data(), 1, rec, out) == rec;
        ok = fclose(out) == 0 && ok;
        if (!ok) return -1;   // (src kept: what reached dst is read again as known next time)
    }
    std::error_code ec;
    std::filesystem::remove(src, ec);
    return (int)add.size();
}

/// The next free play file's name in dir (longshot_vk_pipelines_play_<n>.bin), for a pipeline cache taken in to be merged
inline std::string free_play_name(const std::string& dir) {
    for (int n = 1000000;; n++) {
        const std::string name = std::string(kPlayPrefix) + std::to_string(n) + ".bin";
        if (!exists(dir + name)) return name;
    }
}

/// (consume) A game folder's cache/ files of this stamp into the store's folder, when that is this process's. The program-side
/// files (the programs, their index, the module ids, the notes and what goes with them, the prepare's record) move when the
/// cache/'s program cache was made for this stamp (its head's 8 bytes at 8, vk_progcache.cpp disk_init), and only where the store
/// has none of its own: the store's are this stamp's already. The driver's pipeline cache moves when its stamp file is this
/// stamp (pcache_stamp.h); where the store has a main file, cache/'s goes in as a play file, which the game merges into it at
/// its start (vk_draw.cpp play_files_merge), as its own play files. Notes the store has already get cache/'s records it lacks
/// (merge_records: the same stamp and record size in both heads)
inline void consume(State& s) {
    const std::string& from = s.cache_dir;
    const std::string& to = s.stamp_dir;
    int moved = 0;
    const bool programs = read_u64(from + "longshot_programs.bin", 8) == s.stamp || read_u64(from + "longshot_programs.zst.bin", 8) == s.stamp;
    const bool pcache = read_u64(from + "longshot_vk_pipelines.stamp", 0) == s.stamp;
    for (const char* name : kStamped) {
        const bool pc = !strncmp(name, "longshot_vk_pipelines", 21);
        if (!(pc ? pcache : programs) || !exists(from + name)) continue;
        if (!strcmp(name, "longshot_pipelines.bin") && exists(to + name)) {   // (head: the stamp, then the record's size)
            const int n = merge_records(to + name, from + name, 16, 0, 8);
            if (n > 0) s.said.push_back("took in " + std::to_string(n) + " pipeline notes from " + from);
            continue;
        }
        if (!exists(to + name)) {
            moved += move_file(from + name, to + name);
        } else if (!strcmp(name, "longshot_vk_pipelines.bin")) {
            moved += move_file(from + name, to + free_play_name(to));
        }
    }
    if (pcache) {
        std::error_code ec;
        for (std::filesystem::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) {
            const std::string name = i->path().filename().string();
            if (name.rfind(kPlayPrefix, 0) == 0 && name.size() > 4 && name.compare(name.size() - 4, 4, ".bin") == 0)
                moved += move_file(from + name, to + free_play_name(to));
        }
        std::filesystem::remove(from + "longshot_vk_pipelines.stamp", ec);   // (with its files gone, or kept: the store's stamp file rules)
    }
    if (moved) s.said.push_back("took in " + std::to_string(moved) + " files of this stamp from " + from);
}

/// The lists for any build, into the store's shared folder: moved where it has none, else their records it lacks (merge_records,
/// with each list's layout: vk_draw.cpp's kComputesMagic + keys, kComputeVariantsMagic + key and variant, kStateMagic2 + the
/// record's size + records). The version 1 state list is only moved: the game reads it once, at a preparation
inline void consume_shared(State& s) {
    int moved = 0, merged = 0;
    for (const char* name : kShared) {
        const std::string from = s.cache_dir + name, to = s.shared_dir + name;
        if (!exists(from)) continue;
        if (!exists(to)) {
            moved += move_file(from, to);
            continue;
        }
        int n = -1;
        if (!strcmp(name, "longshot_computes.bin")) n = merge_records(to, from, 8, 8);
        else if (!strcmp(name, "longshot_compute_variants.bin")) n = merge_records(to, from, 8, 16);
        else if (!strcmp(name, "longshot_pipeline_states.bin")) n = merge_records(to, from, 12, 0, 8);
        if (n > 0) merged += n;
    }
    if (moved) s.said.push_back("took in " + std::to_string(moved) + " lists from " + s.cache_dir);
    if (merged) s.said.push_back("took in " + std::to_string(merged) + " list records from " + s.cache_dir);
}

/// What this folder uses, for the launcher: written whole (a .tmp renamed in)
inline void write_record(const State& s) {
    const std::string path = s.cache_dir + kRecord, tmp = path + ".tmp";
    if (FILE* f = fopen(tmp.c_str(), "wb")) {
        // (stamp: the folder's name in the store, what the launcher keeps; translation: the program cache's stamp alone)
        const std::string text = "store=" + s.root + "\nstamp=" + hex(folder_key(s.stamp)) + "\ntranslation=" + hex(s.stamp) + "\n";
        const bool ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        if (fclose(f) == 0 && ok) {
            std::error_code ec;
            std::filesystem::rename(tmp, path, ec);
            if (!ec) return;
        }
    }
    std::error_code ec;
    std::filesystem::remove(tmp, ec);
}

/// The shared part, opened once (by the first list asked for; it needs no stamp): root from LONGSHOT_SHADER_CACHE, cache_dir the
/// game folder's cache/. The store's when this process holds it, else this run's lists stay in cache_dir (Fallback); off, they do
inline State& open_shared(const char* env_value, const std::string& cache_dir) {
    std::lock_guard<std::mutex> lk(mutex());
    State& s = state();
    if (s.cache_dir.empty()) s.cache_dir = with_sep(cache_dir), s.root = root_from_env(env_value);
    if (s.root.empty() || s.shared != Where::Off) return s;
    s.shared_dir = s.root + "shared/";
    std::error_code ec;
    std::filesystem::create_directories(s.shared_dir, ec);
    if (!exists(s.shared_dir) || !hold(s.shared_dir)) {
        s.shared = Where::Fallback;
        s.said.push_back("the shared lists stay in " + s.cache_dir + (exists(s.shared_dir) ? " (another Longshot uses the store's)" :
                                                                       " (cannot make " + s.shared_dir + ")"));
        return s;
    }
    s.shared = Where::Store;
    consume_shared(s);
    return s;
}

/// The stamp's part, opened once, by the first stamped file asked for: what the game asks for right before it takes the stamp
/// itself (the program cache's path, the notes', the prepare's record), so the stamp is taken no sooner than before. The store's
/// folder for it when this process holds it, else this run's stamped files stay in cache_dir (Fallback); off, they do
inline State& open_stamped(const char* env_value, const std::string& cache_dir, uint64_t stamp) {
    std::lock_guard<std::mutex> lk(mutex());
    State& s = state();
    if (s.cache_dir.empty()) s.cache_dir = with_sep(cache_dir), s.root = root_from_env(env_value);
    if (s.root.empty() || s.stamped != Where::Off) return s;
    s.stamp = stamp;
    s.stamp_dir = s.root + hex(folder_key(stamp)) + "/";   // (the stamp and the toolchain: folder_key)
    std::error_code ec;
    std::filesystem::create_directories(s.stamp_dir, ec);
    if (!exists(s.stamp_dir) || !hold(s.stamp_dir)) {
        s.stamped = Where::Fallback;
        s.said.push_back("stamp " + hex(folder_key(stamp)) + ": this run's shader caches stay in " + s.cache_dir +
                         (exists(s.stamp_dir) ? " (another Longshot uses the store's; taken in at a later start)" :
                                                " (cannot make " + s.stamp_dir + ")"));
    } else {
        s.stamped = Where::Store;
        consume(s);
        if (FILE* f = fopen((s.stamp_dir + kLastUsed).c_str(), "wb")) fclose(f);   // (its time: the launcher keeps the newest)
        s.said.push_back("stamp " + hex(folder_key(stamp)) + ": the shader caches are in " + s.stamp_dir);
    }
    write_record(s);
    return s;
}

/// Where one of this run's stamped files goes: the stamp's folder, or the game folder's cache/
inline std::string stamped_path(const char* name) {
    const State& s = state();
    return (s.stamped == Where::Store ? s.stamp_dir : s.cache_dir) + name;
}

/// Where one of the lists for any build goes: the store's shared folder, or the game folder's cache/
inline std::string shared_path(const char* name) {
    const State& s = state();
    return (s.shared == Where::Store ? s.shared_dir : s.cache_dir) + name;
}

}  // namespace shader_store
