// (longshot) The prepared-texture cache's store: its folder, the index of its files and the thread that writes them
// (tex_cache.h says what is kept and why). No Vulkan: the renderer (vk_texture.cpp) hands it payloads to write and memory to read
// into, so tests/test_tex_cache.py runs it on a folder of its own.
//
// <dir>/<stamp>/<kk>/<key>.ltc, one file a texture: written as <key>.ltc.tmp-<process>-<n> and renamed, so a file is whole or
// not there; a file cut short by a crash or a full disk is refused by its size, and one whose bytes went bad by its checksum.
#include "tex_cache.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace mkwvk::tex_cache {
namespace {
namespace fs = std::filesystem;

struct Task {
    enum Kind { write, touch, remove } kind = write;
    Job job;
    uint64_t key = 0;
};

std::mutex mu;                 // (everything below to the counters)
std::condition_variable work;  // (the writer's queue, and the threads' ends)
Settings cfg;
bool opened = false, stopping = false, index_done = true, writer_done = true;
std::atomic<bool> stop_now{false};   // (close asked: the writer leaves the file it writes at its next piece)
std::atomic<bool> listed{false};
std::unordered_map<uint64_t, uint64_t> index_;   // key -> the file's bytes
std::unordered_set<uint64_t> pending;            // (queued to be written)
uint64_t index_bytes = 0, pending_bytes = 0, cap = 0, others_bytes = 0;   // (others: the other stamps' files the start left)
std::deque<Task> queue;
std::vector<uint64_t> done;
std::thread indexer, writer;
Counters n;

void say(const char* fmt, ...) {
    if (!cfg.log) return;
    char line[700];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    cfg.log(line);
}
/// A path for the log, as UTF-8
std::string shown(const fs::path& p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}
/// A file or folder's name when it is ASCII (every name the cache makes is), else ""
std::string ascii_name(const fs::path& p) {
    std::string out;
    const fs::path name = p.filename();   // (held: a range over the temporary's native() would outlive it)
    for (const auto c : name.native()) {
        if ((uint32_t)c > 127) return "";
        out += (char)c;
    }
    return out;
}
fs::path file_path(uint64_t key) { return cfg.dir / hex16(cfg.stamp) / sub_dir(key) / file_name(key); }

std::FILE* open_file(const fs::path& p, bool for_write) {
#ifdef _WIN32
    return _wfopen(p.c_str(), for_write ? L"wb" : L"rb");
#else
    return std::fopen(p.c_str(), for_write ? "wb" : "rb");
#endif
}
uint32_t process_id() {
#ifdef _WIN32
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}
/// The calling thread's CPU and disk priority lowered, so that the files are listed and written behind the game's own reads
/// (Windows: background mode, which lowers both; Linux: the best-effort I/O class's lowest level and nice 10. Not the idle class:
/// under another program's steady I/O an idle-class writer can wait without end, and a game closing waits for a thread in a write)
void background_priority() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
#elif defined(__linux__)
#ifdef SYS_ioprio_set
    syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS: with 0, this thread */, 0, 2 << 13 | 7 /* IOPRIO_CLASS_BE, level 7 */);
#endif
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);
#endif
}
/// Each entry of a folder, by error codes (a folder another program changes as it is read ends the walk, it does not throw)
template <class F>
void each_entry(const fs::path& dir, F&& f) {
    std::error_code ec;
    fs::directory_iterator it(dir, ec), end;
    for (; !ec && it != end; it.increment(ec)) f(*it);
}

void index_run() {
    background_priority();
    const auto t0 = std::chrono::steady_clock::now();
    std::error_code ec;
    fs::create_directories(cfg.dir / hex16(cfg.stamp), ec);
    if (ec && !fs::is_directory(cfg.dir / hex16(cfg.stamp))) {
        say("vk: texture cache: the folder %s could not be made (%s): nothing is read or written", shown(cfg.dir).c_str(),
            ec.message().c_str());
        std::lock_guard lk(mu);
        index_done = true;
        work.notify_all();
        return;
    }
    std::vector<File> files;
    std::vector<fs::path> paths;
    std::vector<uint64_t> keys;
    std::vector<fs::path> stamp_dirs;
    uint64_t stale = 0;
    const auto now = fs::file_time_type::clock::now();
    each_entry(cfg.dir, [&](const fs::directory_entry& d) {
        uint64_t stamp = 0;
        std::error_code e;
        if (!d.is_directory(e) || !parse_stamp_dir(ascii_name(d.path()), &stamp)) return;
        const bool current = stamp == cfg.stamp;
        stamp_dirs.push_back(d.path());
        each_entry(d.path(), [&](const fs::directory_entry& sub) {
            std::error_code e2;
            if (!sub.is_directory(e2)) return;
            each_entry(sub.path(), [&](const fs::directory_entry& f) {
                const std::string name = ascii_name(f.path());
                std::error_code e3;
                uint64_t key = 0;
                if (parse_name(name, &key)) {
                    File x;
                    x.bytes = f.file_size(e3);
                    if (e3) return;
                    x.mtime = (int64_t)f.last_write_time(e3).time_since_epoch().count();
                    x.current = current;
                    files.push_back(x), paths.push_back(f.path()), keys.push_back(key);
                } else if (name.find(".ltc.tmp-") != std::string::npos) {
                    // (a write another run left: not one of a run writing now, which renames its own within seconds)
                    const auto t = f.last_write_time(e3);
                    if (!e3 && now - t > std::chrono::hours(1) && fs::remove(f.path(), e3)) stale++;
                }
            });
        });
    });
    uint64_t total = 0, other = 0;
    for (const File& f : files) total += f.bytes, other += f.current ? 0 : f.bytes;
    const fs::space_info sp = fs::space(cfg.dir, ec);
    const uint64_t the_cap = cfg.cap_bytes_exact ? cfg.cap_bytes_exact : cap_bytes(cfg.cap_mb, ec ? 0 : sp.available, total);
    uint64_t left = 0;
    const std::vector<size_t> go = evict(files, the_cap, &left);
    std::vector<bool> gone(files.size(), false);
    uint64_t evicted_files = 0, evicted_bytes = 0;
    for (size_t i : go) {
        std::error_code e;
        if (fs::remove(paths[i], e) || !fs::exists(paths[i], e)) gone[i] = true, evicted_files++, evicted_bytes += files[i].bytes;
    }
    if (!go.empty())   // (the folders emptied: removed, the current stamp's own kept)
        for (const fs::path& d : stamp_dirs) {
            each_entry(d, [&](const fs::directory_entry& sub) {
                std::error_code e;
                fs::remove(sub.path(), e);   // (only an empty one goes)
            });
            std::error_code e;
            if (ascii_name(d) != hex16(cfg.stamp)) fs::remove(d, e);
        }
    std::unordered_map<uint64_t, uint64_t> ix;
    uint64_t ix_bytes = 0, others_left = 0;
    for (size_t i = 0; i < files.size(); i++) {
        if (gone[i]) continue;
        if (!files[i].current) others_left += files[i].bytes;
        else if (ix.emplace(keys[i], files[i].bytes).second) ix_bytes += files[i].bytes;
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    {
        std::lock_guard lk(mu);
        index_.swap(ix);
        index_bytes = ix_bytes;
        others_bytes = others_left;
        cap = the_cap;
        n.indexed_files = index_.size(), n.indexed_bytes = ix_bytes, n.other_bytes = other;
        n.evicted_files = evicted_files, n.evicted_bytes = evicted_bytes, n.cap = the_cap;
        listed = !stopping;
        index_done = true;
        work.notify_all();
    }
    say("vk: texture cache: %s: %llu MB of this build's stamp %s and %llu MB of other stamps' found; at most %llu MB, %llu files "
        "(%llu MB) deleted (other stamps', then the least recently used over the cap)%s; %llu files (%llu MB) listed in %.0f ms",
        shown(cfg.dir).c_str(), (unsigned long long)((total - other) >> 20), hex16(cfg.stamp).c_str(), (unsigned long long)(other >> 20),
        (unsigned long long)(the_cap >> 20), (unsigned long long)evicted_files, (unsigned long long)(evicted_bytes >> 20),
        stale ? "; stale temporary files deleted" : "", (unsigned long long)n.indexed_files, (unsigned long long)(ix_bytes >> 20), ms);
}

void take_out(uint64_t key) {   // (mu held)
    const auto it = index_.find(key);
    if (it == index_.end()) return;
    index_bytes -= std::min(index_bytes, it->second);
    index_.erase(it);
}

void write_one(const Job& job) {
    const uint64_t key = job.header.key, bytes = job.header.payload_bytes;
    bool ok = false, refused = false;
    std::error_code ec;
    if (cfg.disk_floor) {
        const fs::space_info sp = fs::space(cfg.dir, ec);
        if (ec || !may_write(sp.available, sp.capacity)) {
            refused = true;
            std::lock_guard lk(mu);
            n.refused_disk++;
        }
    }
    if (!refused) {
        const auto t0 = std::chrono::steady_clock::now();
        Header h = job.header;
        h.payload_check = payload_check(job.data, bytes);
        uint8_t head[kHeaderBytes];
        encode(h, head);
        const fs::path to = file_path(key);
        fs::create_directories(to.parent_path(), ec);
        static std::atomic<uint64_t> seq{0};
        fs::path tmp = to;
        tmp += ".tmp-" + std::to_string(process_id()) + "-" + std::to_string(seq++);
        if (std::FILE* f = open_file(tmp, true)) {
            // (a piece at a time, so that a close waits for one piece at most: the rest is left, the temporary file deleted)
            ok = std::fwrite(head, 1, kHeaderBytes, f) == kHeaderBytes;
            for (uint64_t at = 0; ok && at < bytes; at += kCheckPiece) {
                if (stop_now.load(std::memory_order_relaxed)) ok = false;
                const uint64_t k = std::min(kCheckPiece, bytes - at);
                ok = ok && std::fwrite(job.data + at, 1, (size_t)k, f) == k;
            }
            ok = std::fclose(f) == 0 && ok;
        }
        if (ok) {
            fs::rename(tmp, to, ec);   // (replaces a file there: MoveFileExW's REPLACE_EXISTING on Windows, rename(2) elsewhere)
            ok = !ec;
        }
        if (!ok) {
            std::error_code e;
            fs::remove(tmp, e);
        }
        const uint64_t ns = (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
        std::lock_guard lk(mu);
        if (ok) {
            n.writes++, n.write_bytes += bytes, n.write_ns += ns;
            if (index_.emplace(key, bytes + kHeaderBytes).second) index_bytes += bytes + kHeaderBytes;
        } else {
            n.write_failed++;
        }
    }
    if (!ok && !refused) {
        static std::atomic<int> told{0};
        if (told++ < 4) say("vk: texture cache: %s could not be written", shown(file_path(key)).c_str());
    }
    std::lock_guard lk(mu);
    pending.erase(key);
    pending_bytes -= std::min(pending_bytes, bytes);
    done.push_back(job.cookie);
}

void writer_run() {
    background_priority();
    for (;;) {
        Task t;
        {
            std::unique_lock lk(mu);
            work.wait(lk, [] { return stopping || !queue.empty(); });
            if (stopping) {
                for (const Task& q : queue)
                    if (q.kind == Task::write) done.push_back(q.job.cookie);
                queue.clear(), pending.clear(), pending_bytes = 0;
                writer_done = true;
                work.notify_all();
                return;
            }
            t = queue.front();
            queue.pop_front();
        }
        std::error_code ec;
        switch (t.kind) {
        case Task::write: write_one(t.job); break;
        case Task::touch: fs::last_write_time(file_path(t.key), fs::file_time_type::clock::now(), ec); break;
        case Task::remove: fs::remove(file_path(t.key), ec); break;
        }
    }
}

}  // namespace

bool open(const Settings& s) {
    std::lock_guard lk(mu);
    if (opened || !index_done || !writer_done || s.dir.empty() || !s.stamp) return false;
    cfg = s;
    opened = true, stopping = false, index_done = false, writer_done = false;
    stop_now = false;
    listed = false;
    index_.clear(), pending.clear(), queue.clear(), done.clear();
    index_bytes = pending_bytes = cap = others_bytes = 0;
    n = {};
    indexer = std::thread(index_run);
    writer = std::thread(writer_run);
    return true;
}

bool ready() { return listed.load(std::memory_order_acquire); }

bool find(uint64_t key, uint64_t* file_bytes) {
    if (!ready()) return false;
    std::lock_guard lk(mu);
    const auto it = index_.find(key);
    if (it == index_.end()) return false;
    if (file_bytes) *file_bytes = it->second;
    return true;
}

bool known(uint64_t key) {
    std::lock_guard lk(mu);
    return index_.count(key) || pending.count(key);
}

const char* read_name(ReadResult r) {
    static const char* const names[] = {"ok", "not in the index", "could not be opened", "its header refused", "cut short",
                                        "its checksum wrong"};
    return names[(int)r];
}

ReadResult read(const Header& want, uint8_t* dest, Check* why) {
    if (why) *why = Check::ok;
    if (!find(want.key)) return ReadResult::missing;
    const uint64_t bytes = payload_bytes(want.shape);
    const fs::path p = file_path(want.key);
    const auto bad = [&](ReadResult r, bool remove) {
        std::lock_guard lk(mu);
        take_out(want.key);
        n.read_failed++;
        if (remove) {
            n.deleted_bad++;
            Task t;
            t.kind = Task::remove, t.key = want.key;
            queue.push_back(t);
            work.notify_one();
        }
        return r;
    };
    std::error_code ec;
    const uint64_t file_bytes = fs::file_size(p, ec);
    std::FILE* f = ec ? nullptr : open_file(p, false);
    if (!f) return bad(ReadResult::open_failed, false);   // (gone since the listing: out of the index only)
    uint8_t head[kHeaderBytes];
    Header got;
    const Check c = std::fread(head, 1, kHeaderBytes, f) == kHeaderBytes ? decode(head, file_bytes, want, &got) : Check::short_file;
    if (c != Check::ok) {
        std::fclose(f);
        if (why) *why = c;
        return bad(ReadResult::header, true);
    }
    // (through a buffer of this thread's: the destination may be write-combined staging memory, which the checksum must not read)
    static thread_local std::vector<uint8_t> bounce;
    bounce.resize((size_t)kCheckPiece);
    astc_reuse::Hasher h;
    for (uint64_t at = 0; at < bytes; at += kCheckPiece) {
        const uint64_t k = std::min(kCheckPiece, bytes - at);
        if (std::fread(bounce.data(), 1, (size_t)k, f) != k) {
            std::fclose(f);
            return bad(ReadResult::short_read, true);
        }
        if (cfg.verify) h.add(bounce.data(), k);
        std::memcpy(dest + at, bounce.data(), (size_t)k);
    }
    std::fclose(f);
    if (cfg.verify && h.h != got.payload_check) return bad(ReadResult::checksum, true);
    std::lock_guard lk(mu);
    n.reads++, n.read_bytes += bytes;
    return ReadResult::ok;
}

const char* write_name(WriteResult r) {
    static const char* const names[] = {"queued", "the index is not listed yet", "in the cache or queued already", "the cache is full",
                                        "the disk is nearly full", "closed"};
    return names[(int)r];
}

WriteResult write(const Job& job) {
    std::lock_guard lk(mu);
    if (!opened || stopping) return WriteResult::closed;
    if (!listed) return WriteResult::not_ready;
    const uint64_t key = job.header.key, bytes = job.header.payload_bytes + kHeaderBytes;
    if (index_.count(key) || pending.count(key)) return WriteResult::known;
    if (index_bytes + others_bytes + pending_bytes + bytes > cap) {
        n.refused_full++;
        return WriteResult::full;
    }
    pending.insert(key);
    pending_bytes += job.header.payload_bytes;
    Task t;
    t.kind = Task::write, t.job = job;
    queue.push_back(t);
    work.notify_one();
    return WriteResult::queued;
}

std::vector<uint64_t> written() {
    std::lock_guard lk(mu);
    std::vector<uint64_t> out;
    out.swap(done);
    return out;
}

void touch(uint64_t key) {
    std::lock_guard lk(mu);
    if (!opened || stopping || !listed) return;
    Task t;
    t.kind = Task::touch, t.key = key;
    queue.push_back(t);
    work.notify_one();
}

Counters counters() {
    std::lock_guard lk(mu);
    Counters c = n;
    c.files = index_.size(), c.bytes = index_bytes;
    return c;
}

void close(int wait_ms) {
    std::unique_lock lk(mu);
    if (!opened) return;
    stopping = true;
    stop_now = true;
    listed = false;
    work.notify_all();
    const bool ended = work.wait_for(lk, std::chrono::milliseconds(wait_ms), [] { return index_done && writer_done; });
    lk.unlock();
    // (a thread still at its file is left to end alone: the process is closing, or a test waits for it with open's refusal)
    if (ended) indexer.join(), writer.join();
    else indexer.detach(), writer.detach();
    lk.lock();
    opened = false;
}

}  // namespace mkwvk::tex_cache
