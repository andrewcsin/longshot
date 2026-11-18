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
// store takes them in at a later start (consume). Each game folder registers in the stamp it uses (<stamp>/users/) and records it
// (<game folder>/cache/longshot_shader_store.txt). When a folder moves to another stamp (a new translator), the one it used before
// is let go if no other game folder uses it and keeping was not asked for (hand_over; LONGSHOT_SHADER_CACHE_KEEP or
// --shader-cache-keep keeps both, for an A/B): one set of caches per folder, as an update in place without the store. The
// launcher lets go of the stamps no build uses at all (a deleted build's, or kept ones past what the player asked to keep).
//
// Standard library and the platform's lock only, no Vulkan: tests/test_shader_store.py builds it alone.
#pragma once
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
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
#include <sys/stat.h>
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
/// on Windows kept open with no sharing (another open of it fails), elsewhere locked with flock. Elsewhere a lock taken on a .lock
/// whose folder was renamed aside meanwhile (let_go: opened before the rename, locked after it) is not that folder's: the folder is
/// made again and its new .lock taken. A lock only looked at (held_elsewhere, scripts/shader_store.py ls and prune, another game's
/// let_go: each holds it for a moment) is tried again for about a second, rather than this run falling back to its own cache/ and,
/// with an empty one, preparing everything; a running game holds it for good, and costs a start that second
inline bool hold(const std::string& dir) {
    constexpr int kTries = 10;   // (100 ms apart)
#ifdef _WIN32
    for (int i = 0; i < kTries; i++) {
        if (i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const HANDLE held = CreateFileA((dir + ".lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (held != INVALID_HANDLE_VALUE) return true;   // (the handle stays open: the folder is this process's until it ends)
        if (GetLastError() != ERROR_SHARING_VIOLATION) return false;
    }
    return false;
#else
    for (int busy = 0, aside = 0; busy < kTries && aside < 2;) {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const std::string lock = dir + ".lock";
        const int fd = open(lock.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        if (fd < 0) return false;
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            const bool held_now = errno == EWOULDBLOCK;   // (before close, which may set errno)
            close(fd);
            if (!held_now) return false;
            if (++busy < kTries) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        struct stat held, there;
        if (fstat(fd, &held) == 0 && stat(lock.c_str(), &there) == 0 && held.st_dev == there.st_dev && held.st_ino == there.st_ino)
            return true;
        close(fd);   // (the folder it was in went aside: try the one at dir)
        aside++;
    }
    return false;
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

/// (consume) cache/'s caches made for another stamp: the program cache (its head's stamp at 8) and the driver's pipeline cache (its
/// stamp file), the two that a start without the store drops in place when the translator changed (vk_progcache.cpp disk_init,
/// vk_draw.cpp pcache_drop_stale). With the store the game reads neither from cache/, so after an update that changes the
/// translator and turns the store on together they stayed there for good, 8 GB on a Steam Deck, unsaid. They go, as without the
/// store, and the log says how much. A file whose stamp cannot be read (0) is left: nothing says it is another translator's
inline void drop_other_stamp(State& s) {
    const std::string& from = s.cache_dir;
    uintmax_t bytes = 0;
    size_t files = 0;
    const auto drop = [&](const std::string& name) {
        std::error_code ec;
        const uintmax_t n = std::filesystem::file_size(from + name, ec);
        if (!ec && std::filesystem::remove(from + name, ec)) bytes += n, files++;
    };
    for (const char* bin : {"longshot_programs.bin", "longshot_programs.zst.bin"}) {
        const uint64_t made_for = read_u64(from + bin, 8);
        if (made_for && made_for != s.stamp) {
            const std::string idx = std::string(bin, strlen(bin) - 3) + "idx";   // (its index goes with it)
            drop(bin), drop(idx);
        }
    }
    const uint64_t pipelines_for = read_u64(from + "longshot_vk_pipelines.stamp", 0);
    if (pipelines_for && pipelines_for != s.stamp) {
        drop("longshot_vk_pipelines.bin");
        std::error_code ec;
        std::vector<std::string> play;
        for (std::filesystem::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) {
            const std::string name = i->path().filename().string();
            if (name.rfind(kPlayPrefix, 0) == 0) play.push_back(name);
        }
        for (const auto& name : play) drop(name);
        drop("longshot_vk_pipelines.stamp");
    }
    if (files)
        s.said.push_back("dropped " + std::to_string(files) + " files made for another translator from " + from + " (" +
                         std::to_string(bytes >> 20) + " MB), as a start without the store does");
}

/// (consume) A game folder's cache/ files of this stamp into the store's folder, when that is this process's. The program-side
/// files (the programs, their index, the module ids, the notes and what goes with them, the prepare's record) move when the
/// cache/'s program cache was made for this stamp (its head's 8 bytes at 8, vk_progcache.cpp disk_init), and only where the store
/// has none of its own: the store's are this stamp's already. The driver's pipeline cache moves when its stamp file is this
/// stamp (pcache_stamp.h); where the store has a main file, cache/'s goes in as a play file, which the game merges into it at
/// its start (vk_draw.cpp play_files_merge), as its own play files. Notes the store has already get cache/'s records it lacks
/// (merge_records: the same stamp and record size in both heads). The precompile's record (.built: every note built into the
/// pipeline cache) goes with the notes only: notes merged in are built only when their pipeline cache comes in too, so without
/// it the store's record goes (as state_list_prepare's notes without pipelines do) and the next start builds them
inline void consume(State& s) {
    drop_other_stamp(s);
    const std::string& from = s.cache_dir;
    const std::string& to = s.stamp_dir;
    int moved = 0, pipelines_in = 0;
    bool notes_merged = false;
    const bool programs = read_u64(from + "longshot_programs.bin", 8) == s.stamp || read_u64(from + "longshot_programs.zst.bin", 8) == s.stamp;
    const bool pcache = read_u64(from + "longshot_vk_pipelines.stamp", 0) == s.stamp;
    const bool store_notes = exists(to + "longshot_pipelines.bin");
    for (const char* name : kStamped) {
        const bool pc = !strncmp(name, "longshot_vk_pipelines", 21);
        if (!(pc ? pcache : programs) || !exists(from + name)) continue;
        if (!strcmp(name, "longshot_pipelines.bin") && store_notes) {   // (head: the stamp, then the record's size)
            const int n = merge_records(to + name, from + name, 16, 0, 8);
            if (n > 0) s.said.push_back("took in " + std::to_string(n) + " pipeline notes from " + from), notes_merged = true;
            continue;
        }
        if (!strcmp(name, "longshot_pipelines.bin.built") && store_notes) {   // (cache/'s says its own notes were built, not the store's)
            if (!exists(from + "longshot_pipelines.bin")) {
                std::error_code ec;
                std::filesystem::remove(from + name, ec);   // (its notes are in the store now)
            }
            continue;
        }
        if (!exists(to + name)) {
            const bool in = move_file(from + name, to + name);
            moved += in, pipelines_in += in && !strcmp(name, "longshot_vk_pipelines.bin");
        } else if (!strcmp(name, "longshot_vk_pipelines.bin")) {
            const bool in = move_file(from + name, to + free_play_name(to));
            moved += in, pipelines_in += in;
        }
    }
    if (pcache) {
        std::error_code ec;
        for (std::filesystem::directory_iterator i(from, ec), end; !ec && i != end; i.increment(ec)) {
            const std::string name = i->path().filename().string();
            if (name.rfind(kPlayPrefix, 0) == 0 && name.size() > 4 && name.compare(name.size() - 4, 4, ".bin") == 0) {
                const bool in = move_file(from + name, to + free_play_name(to));
                moved += in, pipelines_in += in;
            }
        }
        std::filesystem::remove(from + "longshot_vk_pipelines.stamp", ec);   // (with its files gone, or kept: the store's stamp file rules)
    }
    if (notes_merged && !pipelines_in && exists(to + "longshot_pipelines.bin.built")) {
        std::error_code ec;
        std::filesystem::remove(to + "longshot_pipelines.bin.built", ec);
        s.said.push_back("the notes taken in came without their pipeline cache: they are built at the next start");
    }
    if (moved) s.said.push_back("took in " + std::to_string(moved) + " files of this stamp from " + from);
    if (programs) {   // (a second run's program cache: the store has its own, read in its place; merging the two is not done here)
        uint64_t bytes = 0;
        for (const char* name : {"longshot_programs.bin", "longshot_programs.idx", "longshot_programs.zst.bin", "longshot_programs.zst.idx"}) {
            std::error_code ec;
            if (exists(from + name)) bytes += std::filesystem::file_size(from + name, ec);
        }
        if (bytes)
            s.said.push_back("a program cache of this stamp stays in " + from + " (" + std::to_string(bytes >> 20) +
                             " MB): the store's own is read instead, and those files can be deleted");
    }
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

inline const char* kUsers = "users";   // (in a stamp's folder: a file per game folder that uses it, naming the folder)

/// The stamp a game folder's record names (its folder's name in the store), or ""
inline std::string recorded_stamp(const std::string& cache_dir) {
    std::string out;
    if (FILE* f = fopen((cache_dir + kRecord).c_str(), "rb")) {
        char line[1024];
        while (fgets(line, sizeof line, f))
            if (!strncmp(line, "stamp=", 6)) out = line + 6;
        fclose(f);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

/// A stamp's folder's name: 16 hex digits
inline bool is_stamp_name(const std::string& n) {
    return n.size() == 16 && n.find_first_not_of("0123456789abcdef") == std::string::npos;
}

/// The game folder a cache_dir is the cache/ of, with its separator
inline std::string game_of(const std::string& cache_dir) {
    std::string g = cache_dir;
    while (!g.empty() && (g.back() == '/' || g.back() == '\\')) g.pop_back();
    const size_t cut = g.find_last_of("/\\");
    return cut == std::string::npos ? std::string() : g.substr(0, cut + 1);
}

/// Where a game folder's marker goes in a stamp's users/: named by the folder's path, holding it. On Windows a path's case and
/// its separators name the same folder, so they are folded; elsewhere /games/A/ and /games/a/ (and a backslash in a name) are other
/// folders, each its own marker: folded there, one folder's move to another stamp took the other's marker, and its stamp went
inline std::string user_marker(const std::string& stamp_dir, const std::string& game) {
    uint64_t h = 0xCBF29CE484222325ull;
#ifdef _WIN32
    for (const char ch : game) h = (h ^ (uint8_t)(ch == '\\' ? '/' : tolower((unsigned char)ch))) * 1099511628211ull;
#else
    for (const char ch : game) h = (h ^ (uint8_t)ch) * 1099511628211ull;
#endif
    return stamp_dir + kUsers + "/" + hex(h);
}

/// Whether a game folder other than own still uses the stamp's folder: a marker in its users/ whose folder is there and whose
/// record still names this stamp (a folder that moved to another stamp, or was deleted, leaves a marker that no longer counts)
inline bool used_by_others(const std::string& stamp_dir, const std::string& name, const std::string& own) {
    std::error_code ec;
    for (std::filesystem::directory_iterator i(stamp_dir + kUsers, ec), end; !ec && i != end; i.increment(ec)) {
        const std::string marker = i->path().string();
        if (std::filesystem::path(marker) == std::filesystem::path(own)) continue;
        std::string game;
        if (FILE* f = fopen(marker.c_str(), "rb")) {
            char b[1024];
            const size_t n = fread(b, 1, sizeof b, f);
            game.assign(b, n);
            fclose(f);
        }
        if (!game.empty() && exists(game) && recorded_stamp(with_sep(game) + "cache/") == name) return true;
    }
    return false;
}

/// Whether another process holds dir (its .lock, as hold takes it): tried, and let go at once
inline bool held_elsewhere(const std::string& dir) {
    const std::string lock = dir + ".lock";
    if (!exists(lock)) return false;
#ifdef _WIN32
    const HANDLE h = CreateFileA(lock.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return false;
#else
    const int fd = open(lock.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return false;
    const bool held = flock(fd, LOCK_EX | LOCK_NB) != 0;
    close(fd);   // (the lock, if this took it, goes with the descriptor)
    return held;
#endif
}

enum class LetGo { Gone, Held, Open };

/// A stamp's folder out of the store, unless a running game holds it (Held): renamed aside at once (refused while a file in it is
/// open: Open, kept), then deleted on a thread of its own, so the start does not wait for several GB to go. On Windows a game that
/// takes the .lock after the check holds it open, and the rename is refused; elsewhere a rename is not refused, so the lock is taken
/// here and kept over the rename (a game starting meanwhile finds it held, one that locks it after finds it gone aside: hold). A
/// folder left aside by a run that ended first goes at a later start (sweep_aside)
inline LetGo let_go(const std::string& root, const std::string& name) {
    const std::string dir = root + name + "/";
#ifdef _WIN32
    const unsigned long pid = GetCurrentProcessId();
    if (held_elsewhere(dir)) return LetGo::Held;
#else
    const unsigned long pid = (unsigned long)getpid();
    int fd = -1;
    if (exists(dir + ".lock")) {
        fd = open((dir + ".lock").c_str(), O_RDWR | O_CLOEXEC);
        if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
            close(fd);
            return LetGo::Held;
        }
    }
#endif
    const std::string aside = root + "." + name + ".going-" + std::to_string(pid);
    std::error_code ec;
    std::filesystem::rename(root + name, aside, ec);
#ifndef _WIN32
    if (fd >= 0) close(fd);   // (the lock goes with the descriptor, on a folder that is no longer at dir)
#endif
    if (ec) return LetGo::Open;
    std::thread([aside] {
        std::error_code e;
        std::filesystem::remove_all(aside, e);
    }).detach();
    return LetGo::Gone;
}

/// The folders an earlier run set aside and did not finish deleting, deleted on a thread of their own
inline void sweep_aside(const std::string& root) {
    std::vector<std::string> left;
    std::error_code ec;
    for (std::filesystem::directory_iterator i(root, ec), end; !ec && i != end; i.increment(ec)) {
        const std::string n = i->path().filename().string();
        if (n.size() > 1 && n[0] == '.' && n.find(".going-") != std::string::npos) left.push_back(root + n);
    }
    if (!left.empty())
        std::thread([left] {
            for (const auto& d : left) {
                std::error_code e;
                std::filesystem::remove_all(d, e);
            }
        }).detach();
}

/// (an update in place, in the store) This game folder now uses s's stamp; the one it used before (its record) is let go when no
/// other game folder uses it, no running game holds it, and keep is not asked for (LONGSHOT_SHADER_CACHE_KEEP, --shader-cache-keep:
/// both kept, for an A/B of two translations). One set of caches at a time for a folder, as without the store: its files are
/// not reused under the new stamp (a toolchain's change keeps the stamp, and its records would be read with another layout)
inline void hand_over(State& s, const std::string& previous, bool keep) {
    const std::string game = game_of(s.cache_dir);
    const std::string name = hex(folder_key(s.stamp));
    const std::string own = user_marker(s.stamp_dir, game);
    std::error_code ec;
    std::filesystem::create_directories(s.stamp_dir + kUsers, ec);
    if (FILE* f = fopen(own.c_str(), "wb")) {
        fwrite(game.data(), 1, game.size(), f);
        fclose(f);
    }
    if (previous.empty() || previous == name || !is_stamp_name(previous) || !exists(s.root + previous)) return;
    const std::string prev_dir = s.root + previous + "/";
    std::filesystem::remove(user_marker(prev_dir, game), ec);
    if (keep)
        s.said.push_back("stamp " + previous + ", this folder's before, kept (LONGSHOT_SHADER_CACHE_KEEP)");
    else if (used_by_others(prev_dir, previous, std::string()))
        s.said.push_back("stamp " + previous + ", this folder's before, stays: another game folder uses it");
    else switch (let_go(s.root, previous)) {
        case LetGo::Gone:
            s.said.push_back("stamp " + previous + ", this folder's before and no other's, let go: its caches are made again for the new one");
            break;
        case LetGo::Held:
            s.said.push_back("stamp " + previous + ", this folder's before, stays: a running Longshot holds it");
            break;
        case LetGo::Open:
            s.said.push_back("stamp " + previous + ", this folder's before, stays: a file in it is open");
            break;
    }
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
inline State& open_stamped(const char* env_value, const std::string& cache_dir, uint64_t stamp, const char* keep_value = nullptr) {
    std::lock_guard<std::mutex> lk(mutex());
    State& s = state();
    if (s.cache_dir.empty()) s.cache_dir = with_sep(cache_dir), s.root = root_from_env(env_value);
    if (s.root.empty() || s.stamped != Where::Off) return s;
    const std::string previous = recorded_stamp(s.cache_dir);   // (before this run's record replaces it)
    const bool keep = keep_value && *keep_value && strcmp(keep_value, "0") != 0;
    sweep_aside(s.root);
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
        hand_over(s, previous, keep);
        consume(s);
        if (FILE* f = fopen((s.stamp_dir + kLastUsed).c_str(), "wb")) fclose(f);   // (its time: the launcher keeps the newest)
        s.said.push_back("stamp " + hex(folder_key(stamp)) + ": the shader caches are in " + s.stamp_dir);
        write_record(s);   // (Store only: after a Fallback run the record still names the stamp before, which hand_over lets go)
    }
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
