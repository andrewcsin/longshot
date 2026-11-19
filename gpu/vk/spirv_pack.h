// (longshot) The shader store: every program's SPIR-V kept once, by its content, for every game folder of the player.
//
// A game folder's longshot_programs.bin held each stage's SPIR-V itself: 7.5 GB a build, half of it the same SPIR-V again
// (programs sharing a vertex or a fragment stage), and the same again in every other build. Two builds a player kept, stable
// v3.0.0 and nightly-486, with different translator stamps: 47,592 of their 47,798 programs translated to byte-identical
// SPIR-V, 14.7 GB stored for 3.5 GB distinct (Longshot #1649, #1759). So the SPIR-V goes here, once, and a record says where.
//
// Where: %LOCALAPPDATA%\Longshot\shaders\ (Windows), $XDG_CACHE_HOME/longshot/shaders/ else ~/.cache/longshot/shaders/
// (Linux); LONGSHOT_SHADER_STORE names another folder, or 0 for none (each record keeps its SPIR-V, as before the store).
//
//   spirv.pack  a 16-byte head ('LSPK', version, the store's id), then blobs: [hash a u64][hash b u64][words u64][words]
//   spirv.idx   a 16-byte head ('LSPI', version, the same id), then 32 bytes a blob: [hash a][hash b][at i64][words u64]
//
// Only ever appended to. Several Longshots may write at once (a build preparing while another plays): an append takes the
// store's lock (a named mutex on Windows, flock on spirv.lock elsewhere), first reads what the others added to the index since,
// and writes the blob, then its index entry, each flushed. A record of a game folder names a blob only after both are on the
// disk, so what it names is always there. A run cut short leaves at most bytes past the last entry, which nothing names.
// A blob is read by its place (the words' offset in spirv.pack), checked against the head before it.
//
// The id: a store made again (deleted, by the player or the launcher's Free up space) has another, and a game folder's cache
// written for the old one starts over (vk_progcache.cpp disk_init) rather than name blobs that are gone.
#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace spirv_pack {

constexpr uint32_t kPackMagic = 0x4B50534C;   // ("LSPK")
constexpr uint32_t kIdxMagic = 0x4950534C;    // ("LSPI")
constexpr uint32_t kVersion = 1;
constexpr size_t kHead = 16;
constexpr size_t kBlobHead = 24;
constexpr size_t kEntry = 32;
constexpr uint64_t kMostWords = 1ull << 28;   // (1 GB of SPIR-V: no stage comes near it; a larger count is a damaged entry)

struct Hash {
    uint64_t a = 0, b = 0;
    bool operator==(const Hash& o) const { return a == o.a && b == o.b; }
};
struct HashHash {
    size_t operator()(const Hash& h) const { return (size_t)(h.a ^ (h.b * 0x9E3779B97F4A7C15ull)); }
};

/// 128 bits of a stage's words: two independent 64-bit hashes (FNV-1a over the words, and a multiply-rotate mix with
/// murmur's finaliser). The words are the key: two stages with one hash are one blob, so the hash is wide
inline Hash hash_words(const uint32_t* w, size_t n) {
    uint64_t a = 0xCBF29CE484222325ull, b = 0x9E3779B97F4A7C15ull ^ ((uint64_t)n * 0xC2B2AE3D27D4EB4Full);
    for (size_t i = 0; i < n; i++) {
        a = (a ^ w[i]) * 0x100000001B3ull;
        b ^= (uint64_t)w[i] * 0xFF51AFD7ED558CCDull;
        b = ((b << 31) | (b >> 33)) * 0xC4CEB9FE1A85EC53ull;
    }
    b ^= b >> 33, b *= 0xFF51AFD7ED558CCDull, b ^= b >> 33, b *= 0xC4CEB9FE1A85EC53ull, b ^= b >> 33;
    return {a, b};
}

/// The store's folder: LONGSHOT_SHADER_STORE (0: none), else the player's local cache folder. "" for none
inline std::string default_dir() {
    if (const char* s = std::getenv("LONGSHOT_SHADER_STORE"); s && *s) return std::strcmp(s, "0") == 0 ? std::string() : std::string(s);
#ifdef _WIN32
    if (const char* l = std::getenv("LOCALAPPDATA"); l && *l) return std::string(l) + "\\Longshot\\shaders";
    return {};
#else
    if (const char* x = std::getenv("XDG_CACHE_HOME"); x && *x == '/') return std::string(x) + "/longshot/shaders";
    if (const char* h = std::getenv("HOME"); h && *h) return std::string(h) + "/.cache/longshot/shaders";
    return {};
#endif
}

class Store {
public:
    Store() = default;
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    ~Store() { close(); }

    /// Opens (or makes) the store in dir. false: none this run (the records keep their SPIR-V)
    bool open(const std::string& folder) {
        close();
        if (folder.empty()) return false;
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(folder), ec);
        dir = folder;
        if (dir.back() != '/' && dir.back() != '\\') dir += '/';
        pack_path = dir + "spirv.pack", idx_path = dir + "spirv.idx";
        if (!lock_init()) return false;
        Held held(*this);
        uint32_t pid = read_id(pack_path, kPackMagic), iid = read_id(idx_path, kIdxMagic);
        if (!pid || pid != iid) {   // (none yet, or one of the two damaged or of another store: a new store)
            pid = new_id();
            if (!write_head(pack_path, kPackMagic, pid) || !write_head(idx_path, kIdxMagic, pid)) return fail();
        }
        pack_out = std::fopen(pack_path.c_str(), "ab");
        idx_out = std::fopen(idx_path.c_str(), "ab");
        idx_in = std::fopen(idx_path.c_str(), "rb");
        if (!pack_out || !idx_out || !idx_in) return fail();
        store_id = pid;
        my_gen = ++generations();
        idx_read = kHead;
        catch_up();
        return true;
    }
    void close() {
        for (FILE** f : {&pack_out, &idx_out, &idx_in})
            if (*f) std::fclose(*f), *f = nullptr;
        blobs.clear();
        store_id = 0;
        // (this thread's read handle let go: the files can then be deleted. Another thread's goes at its next read, or its end)
        if (Handle& h = thread_handle(); h.f && h.gen == my_gen) std::fclose(h.f), h.f = nullptr;
        my_gen = 0;
        lock_close();
    }
    bool on() const { return store_id != 0; }
    uint32_t id() const { return store_id; }
    const std::string& folder() const { return dir; }

    /// The place of these words in the store (the offset of the words in spirv.pack), put there unless they are already;
    /// -1 when they could not be written (a full disk): the caller keeps them in its record
    int64_t put(const uint32_t* w, size_t n) {
        if (!on() || !n || n >= kMostWords) return -1;
        const Hash h = hash_words(w, n);
        Held held(*this);
        if (!held.ok) return -1;
        catch_up();
        if (const auto it = blobs.find(h); it != blobs.end() && it->second.words == n) return it->second.at;
        if (std::fseek(pack_out, 0, SEEK_END) != 0) return -1;
        const int64_t end = tell(pack_out);
        if (end < (int64_t)kHead) return -1;
        const uint64_t head[3] = {h.a, h.b, (uint64_t)n};
        bool ok = std::fwrite(head, 8, 3, pack_out) == 3 && std::fwrite(w, 4, n, pack_out) == n && std::fflush(pack_out) == 0;
        if (!ok) return -1;
        const int64_t at = end + (int64_t)kBlobHead;
        const uint64_t e[4] = {h.a, h.b, (uint64_t)at, (uint64_t)n};
        ok = std::fwrite(e, 8, 4, idx_out) == 4 && std::fflush(idx_out) == 0;
        if (!ok) return -1;   // (the blob is there, named by nothing: written again by the next put of these words)
        idx_read += kEntry;
        blobs[h] = {at, n};
        written_bytes += n * 4;
        return at;
    }

    /// The words at at (put's answer), n of them, into out: false when the store does not have them there
    bool read(int64_t at, uint64_t n, uint32_t* out) const {
        if (!on() || at < (int64_t)(kHead + kBlobHead) || !n || n >= kMostWords) return false;
        Handle& h = thread_handle();
        if (h.gen != my_gen || !h.f) {   // (a handle of each thread on spirv.pack, of the store opened last)
            if (h.f) std::fclose(h.f);
            h.f = std::fopen(pack_path.c_str(), "rb"), h.gen = my_gen;
            if (!h.f) return false;
        }
        uint64_t head[3];
        if (seek(h.f, at - (int64_t)kBlobHead) || std::fread(head, 8, 3, h.f) != 3 || head[2] != n) return false;
        return std::fread(out, 4, (size_t)n, h.f) == n;
    }

    size_t blob_count() const {
        std::lock_guard lk(mu);
        return blobs.size();
    }
    uint64_t written() const { return written_bytes; }

private:
    struct Blob {
        int64_t at;
        uint64_t words;
    };
    std::string dir, pack_path, idx_path;
    FILE* pack_out = nullptr;
    FILE* idx_out = nullptr;
    FILE* idx_in = nullptr;
    int64_t idx_read = kHead;   // (how far into spirv.idx this process has read: entries past it are other processes')
    uint32_t store_id = 0;
    std::atomic<uint64_t> written_bytes{0};
    uint64_t my_gen = 0;   // (this opening's number among every Store's: a thread's read handle is of one opening)
    struct Handle {
        FILE* f = nullptr;
        uint64_t gen = 0;
        ~Handle() {
            if (f) std::fclose(f);
        }
    };
    static Handle& thread_handle() {
        thread_local Handle h;
        return h;
    }
    static std::atomic<uint64_t>& generations() {
        static std::atomic<uint64_t> g{0};
        return g;
    }
    std::unordered_map<Hash, Blob, HashHash> blobs;
    mutable std::mutex mu;   // (this process's threads; the OS lock is for the other processes)
#ifdef _WIN32
    HANDLE os_lock = nullptr;
#else
    int os_lock = -1;
#endif

    static int seek(FILE* f, int64_t at) {
#ifdef _WIN32
        return _fseeki64(f, at, SEEK_SET);
#else
        return fseeko(f, (off_t)at, SEEK_SET);
#endif
    }
    static int64_t tell(FILE* f) {
#ifdef _WIN32
        return _ftelli64(f);
#else
        return (int64_t)ftello(f);
#endif
    }
    static int64_t file_size(const std::string& path) {
        std::error_code ec;
        const auto n = std::filesystem::file_size(std::filesystem::path(path), ec);
        return ec ? -1 : (int64_t)n;
    }
    static uint32_t new_id() {
        std::random_device rd;
        uint64_t x = ((uint64_t)rd() << 32) ^ rd() ^ (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count();
        x ^= x >> 29, x *= 0xBF58476D1CE4E5B9ull, x ^= x >> 32;
        const uint32_t id = (uint32_t)x;
        return id ? id : 1;   // (0 is "no store")
    }
    static uint32_t read_id(const std::string& path, uint32_t magic) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) return 0;
        uint32_t h[4]{};
        const bool ok = std::fread(h, 4, 4, f) == 4;
        std::fclose(f);
        return ok && h[0] == magic && h[1] == kVersion ? h[2] : 0;
    }
    static bool write_head(const std::string& path, uint32_t magic, uint32_t id) {
        FILE* f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        const uint32_t h[4] = {magic, kVersion, id, 0};
        const bool ok = std::fwrite(h, 4, 4, f) == 4 && std::fflush(f) == 0;
        return std::fclose(f) == 0 && ok;
    }
    bool fail() {
        close();
        return false;
    }
    /// (held) the entries other processes added since this one last read, into blobs. An entry past the pack's end (a pack
    /// cut short by hand) is not taken
    void catch_up() {
        const int64_t size = file_size(idx_path), pack_size = file_size(pack_path);
        if (size < idx_read + (int64_t)kEntry || seek(idx_in, idx_read)) return;
        std::vector<uint64_t> e((size_t)((size - idx_read) / (int64_t)kEntry) * 4);
        const size_t got = std::fread(e.data(), kEntry, e.size() / 4, idx_in);
        for (size_t i = 0; i < got; i++) {
            const uint64_t* x = &e[i * 4];
            const int64_t at = (int64_t)x[2];
            if (x[3] && x[3] < kMostWords && at >= (int64_t)(kHead + kBlobHead) && at + (int64_t)x[3] * 4 <= pack_size)
                blobs[{x[0], x[1]}] = {at, x[3]};
        }
        idx_read += (int64_t)(got * kEntry);
        std::clearerr(idx_in);
    }

    struct Held {
        Store& s;
        std::unique_lock<std::mutex> lk;
        bool ok = false;
        explicit Held(Store& st) : s(st), lk(st.mu) { ok = s.lock(); }
        ~Held() {
            if (ok) s.unlock();
        }
    };
#ifdef _WIN32
    bool lock_init() {
        uint64_t h = 0xCBF29CE484222325ull;
        for (const char ch : dir) h = (h ^ (uint8_t)((ch >= 'A' && ch <= 'Z') ? ch + 32 : (ch == '/' ? '\\' : ch))) * 1099511628211ull;
        char name[64];
        std::snprintf(name, sizeof name, "Local\\LongshotShaderStore_%016llx", (unsigned long long)h);
        os_lock = CreateMutexA(nullptr, FALSE, name);
        return os_lock != nullptr;
    }
    void lock_close() {
        if (os_lock) CloseHandle(os_lock), os_lock = nullptr;
    }
    bool lock() {
        const DWORD r = WaitForSingleObject(os_lock, 60000);
        return r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;   // (abandoned: a Longshot ended while it held it; what it wrote is checked)
    }
    void unlock() { ReleaseMutex(os_lock); }
#else
    bool lock_init() {
        os_lock = ::open((dir + "spirv.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        return os_lock >= 0;
    }
    void lock_close() {
        if (os_lock >= 0) ::close(os_lock), os_lock = -1;
    }
    bool lock() { return flock(os_lock, LOCK_EX) == 0; }
    void unlock() { flock(os_lock, LOCK_UN); }
#endif
};

}   // namespace spirv_pack
