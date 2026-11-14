// (longshot) macOS: MoltenVK's pipelines kept in Metal binary archives in a folder the caller chooses (RX_VK_METAL_ARCHIVE_DIR),
// so that a warm start compiles no pipeline an earlier start compiled. Apart from Vulkan, so that tests/test_metal_archive.py
// can run it with made-up Metal calls.
//
// Why: Metal's own shader cache (RX_VK_METAL_CACHE_DIR, metal_cache.h) is two files of at most 1 GiB each, functions.data and
// libraries.data. MTL_SHADER_CACHE_SIZE and FS_CACHE_SIZE can only lower that, and libCoreFSCache evicts only entries that the
// running process has neither looked up nor added: once a start has touched 1 GiB, every pipeline compiled after that is
// dropped (its insert fails with 0xd3, which Metal ignores). The game needs more than that, so on an M4 Max (macOS 26.7.1
// 25G241, MoltenVK 1.4.2) both files stopped growing in the first minute of runs #17 and #18, and the large compute programs,
// compiled last, were compiled again on every start (reports/2026-11-14-metal-cache2.md).
//
// A binary archive (MTLBinaryArchive, public since macOS 11) is a file of compiled pipelines that the app owns, with no size
// limit (WWDC20 10615), looked up through a descriptor's binaryArchives and written with serializeToURL:. MoltenVK 1.4.2 makes
// none, so this file adds them beneath it: on the class of Metal's device it replaces the two calls with which MoltenVK makes
// every pipeline, newComputePipelineStateWithDescriptor:options:completionHandler: and
// newRenderPipelineStateWithDescriptor:completionHandler: (MVKPipeline.mm). MoltenVK makes them inside @synchronized(device),
// so the replacement only copies the descriptor and returns; on a thread of its own it then:
//   1. looks the pipeline up in the archives earlier starts saved, with MTLPipelineOptionFailOnBinaryArchiveMiss (no compile),
//      and hands what it finds to MoltenVK's completion handler;
//   2. otherwise adds it to a run archive that only this thread uses meanwhile (the one compile), makes it from there, and
//      saves that archive now and then (serializeToURL: to a .tmp, then renamed);
//   3. if any of that fails, makes the call MoltenVK made, unchanged: the pipeline is compiled as without the switch.
// MoltenVK's handler is called exactly once either way, so no pipeline is left out. An archive serves one GPU and one macOS
// build: they live in <folder>/<macOS build>-<GPU name>/, so another machine or a system update starts with none. Not kept
// here: the libraries (MSL to AIR, which MoltenVK compiles before the pipeline call) stay in Metal's library cache.
// Unset, nothing is loaded, replaced or logged. Every refusal is logged and the start goes on as without the switch.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include "thread_stack.h"
#endif

namespace metal_archive {

constexpr const char* kSwitch = "RX_VK_METAL_ARCHIVE_DIR";
constexpr size_t kMaxPath = 1023;
constexpr uint64_t kFailOnMiss = uint64_t{1} << 2;   // (MTLPipelineOptionFailOnBinaryArchiveMiss)
constexpr int kSaveEvery = 64;                       // (pipelines added to a run archive between two saves of it)
constexpr double kSaveSlow = 2.0;                    // (s: a pipeline that took this long to add is saved at once)
constexpr double kSaveAge = 30.0;                    // (s: a run archive unsaved for this long is saved with its next add)
constexpr uint64_t kRunBytes = uint64_t{64} << 20;   // (a run archive saved this large is let go, its memory with it)
constexpr int kReasons = 3;                          // (pipelines compiled without the archives, logged as they happen)
constexpr int kGiveUp = 4;                           // (add-path failures, with none added yet, after which a start stops adding)

enum Kind { kCompute = 0, kRender = 1 };
using Log = void (*)(const char* fmt, ...);

// The process's and Metal's calls, made up by the test. Metal's objects are opaque; a call that makes one returns it retained.
struct Calls {
    const char* (*env)(const char* name);
    bool (*is_dir)(const char* path);
    bool (*make_dir)(const char* path);                    // (one level)
    std::vector<std::string> (*list)(const char* dir);     // (the names in a folder)
    uint64_t (*size)(const char* path);                    // (a file's bytes; 0: none)
    bool (*rename)(const char* from, const char* to);
    bool (*remove)(const char* path);
    double (*now)();                                       // (seconds, steady)
    std::string (*stamp)();                                // (unique to this start: the run archives' names)
    void (*spawn)(void (*fn)(void*), void* arg);           // (fn(arg) on a thread of its own, not waited for)
    std::string (*key)(void* device);                      // ("<macOS build>-<GPU name>", made fit for a folder name)
    void* (*open)(void* device, const char* path, std::string* why);   // (a binary archive from the file; null path: empty)
    bool (*add)(Kind kind, void* archive, void* desc, std::string* why);
    bool (*save)(void* archive, const char* path, std::string* why);
    void* (*make)(Kind kind, void* device, void* desc, uint64_t options, std::string* why);   // (the pipeline, synchronously)
    void (*original)(Kind kind, void* device, void* desc, uint64_t options, void* handler);  // (MoltenVK's call, as Metal makes it)
    void (*finish)(Kind kind, void* handler, void* pipeline);   // (MoltenVK's completion handler, with the pipeline, no error)
    void* (*copy)(Kind kind, void* desc);
    bool (*plain)(Kind kind, void* desc);                  // (no binary archives of its own)
    void (*attach)(Kind kind, void* desc, void* const* archives, size_t count);   // (count 0: none)
    void* (*keep)(void* handler);                          // (Block_copy)
    void (*drop)(void* handler);                           // (Block_release)
    void (*release)(void* object);
    bool (*install)(std::string* why);                     // (the two calls replaced on the device's class)
};

inline const char* kind_name(Kind k) { return k == kCompute ? "compute" : "render"; }

class Archives {
public:
    // After the device is made, before any pipeline: false (and nothing is replaced) when unset, refused or failing
    bool start(const Calls& c, void* device, Log log) {
        const char* dir = c.env(kSwitch);
        if (!dir || !*dir) return false;   // (unset or empty: nothing is looked at, replaced or logged)
        c_ = c, log_ = log;
        std::string why;
        if (dir[0] != '/' || std::strlen(dir) > kMaxPath) why = "is not an absolute path of at most 1023 bytes";
        else if (!c.is_dir(dir)) why = "is not an existing folder (whoever sets the switch makes it)";
        else if (!device) why = "has no Metal device to keep pipelines for";
        std::string key;
        if (why.empty() && (key = c.key(device)).empty()) why = "cannot name this macOS build and GPU";
        if (why.empty()) {
            dir_ = std::string(dir) + "/" + key;
            if (!c.is_dir(dir_.c_str()) && !c.make_dir(dir_.c_str())) why = "cannot have its folder " + key + " made";
        }
        if (why.empty()) {
            std::vector<std::string> names = c.list(dir_.c_str());
            std::sort(names.begin(), names.end());
            for (const std::string& n : names) {
                const std::string path = dir_ + "/" + n;
                if (ends(n, ".metallib.tmp")) {   // (a save cut short: the archive it was replacing is still there)
                    c.remove(path.c_str());
                    continue;
                }
                if (!ends(n, ".metallib")) continue;
                std::string w;
                if (void* a = c.open(device, path.c_str(), &w)) {
                    kept_.push_back(a);
                    kept_bytes_ += c.size(path.c_str());
                } else if (unused_++ < kReasons) {
                    log("vk: Metal binary archives: %s is not used: %s", path.c_str(), w.c_str());
                }
            }
            const std::string stamp = "run-" + c.stamp();
            run_ = stamp;
            for (int n = 2; std::any_of(names.begin(), names.end(), [&](const std::string& f) { return f.rfind(run_ + "-", 0) == 0; });
                 n++)
                run_ = stamp + "." + std::to_string(n);   // (never a name an earlier start's archive has)
            if (!c.install(&why) && why.empty()) why = "could not replace Metal's pipeline calls";
        }
        if (!why.empty()) {
            log("vk: %s NOT applied: %s %s; MoltenVK's pipelines are compiled as without it", kSwitch, dir, why.c_str());
            for (void* a : kept_) c.release(a);
            kept_.clear();
            return false;
        }
        on_ = true;
        log("vk: Metal binary archives: %zu from earlier starts (%llu MB%s) in %s (%s): MoltenVK's pipelines are looked up there "
            "first, and each one compiled now is added to this start's archives",
            kept_.size(), (unsigned long long)(kept_bytes_ >> 20), unused_ ? ", some not used: see above" : "", dir_.c_str(),
            kSwitch);
        return true;
    }

    // The replaced call: returns at once; MoltenVK's handler is called exactly once, here or on the job's thread
    void request(Kind k, void* device, void* desc, uint64_t options, void* handler) {
        void* work = nullptr;
        void* pristine = nullptr;
        if (on_ && !closed_.load() && !(options & kFailOnMiss) && c_.plain(k, desc)) {
            work = c_.copy(k, desc);
            pristine = work ? c_.copy(k, desc) : nullptr;
        }
        if (!pristine) {   // (as MoltenVK asked: the switch is off or closed, the descriptor has archives of its own, or no copy)
            if (work) c_.release(work);
            passed_++;
            c_.original(k, device, desc, options, handler);
            return;
        }
        c_.spawn(run_job, new Job{this, k, device, work, pristine, options, c_.keep(handler)});
    }

    // The close: saves the run archives not in use; one still compiling is saved when it ends, if the process lasts
    void close() {
        std::vector<Shard*> idle;
        {
            std::lock_guard<std::mutex> lock(m_);
            if (!on_ || closed_.exchange(true)) return;
            idle.swap(free_);
        }
        for (Shard* s : idle) retire(s);
        int still, made;
        {
            std::lock_guard<std::mutex> lock(m_);
            still = busy_, made = made_;
        }
        log_("vk: Metal binary archives: %llu pipelines from the archives, %llu compiled and added, %llu compiled without them, "
             "%llu as MoltenVK asked; %llu saves of %d run archives (%llu failed) in %s; %d still compiling at the close",
             (unsigned long long)found_.load(), (unsigned long long)added_.load(), (unsigned long long)fallback_.load(),
             (unsigned long long)passed_.load(), (unsigned long long)saves_.load(), made, (unsigned long long)save_failed_.load(),
             dir_.c_str(), still);
    }

    bool on() const { return on_; }

private:
    struct Shard {
        void* archive = nullptr;
        std::string path;
        int unsaved = 0;
        double since = 0;
    };
    struct Job {
        Archives* self;
        Kind kind;
        void* device;
        void* work;       // (the copy that is looked up and added)
        void* pristine;   // (the copy as MoltenVK made it, for the call as without the switch)
        uint64_t options;
        void* handler;
    };

    static bool ends(const std::string& s, const char* tail) {
        const size_t n = std::strlen(tail);
        return s.size() > n && s.compare(s.size() - n, n, tail) == 0;
    }

    static void run_job(void* p) {
        Job* j = static_cast<Job*>(p);
        j->self->run(*j);
        delete j;
    }

    void run(Job& j) {
        std::string why;
        bool done = false;
        if (!kept_.empty()) {   // 1. an earlier start's archive
            c_.attach(j.kind, j.work, kept_.data(), kept_.size());
            if (void* p = c_.make(j.kind, j.device, j.work, j.options | kFailOnMiss, &why)) {
                c_.finish(j.kind, j.handler, p);
                c_.release(p);
                found_++;
                done = true;
            }
        }
        if (!done && adding_.load()) {   // 2. added to a run archive, made from there
            why.clear();
            Shard* s = take(j.device, &why);
            if (s) {
                c_.attach(j.kind, j.work, nullptr, 0);
                const double t0 = c_.now();
                if (c_.add(j.kind, s->archive, j.work, &why)) {
                    const double took = c_.now() - t0;
                    s->unsaved++;
                    c_.attach(j.kind, j.work, &s->archive, 1);
                    if (void* p = c_.make(j.kind, j.device, j.work, j.options | kFailOnMiss, &why)) {
                        c_.finish(j.kind, j.handler, p);   // (MoltenVK first, the save after)
                        c_.release(p);
                        added_++;
                        done = true;
                    } else {
                        why = "not found in its run archive after it was added: " + why;
                        stop_adding(misses_after_add_, "a pipeline just added to a run archive is not found there");
                    }
                    give(s, s->unsaved >= kSaveEvery || took >= kSaveSlow || c_.now() - s->since >= kSaveAge);
                } else {
                    why = "not added: " + why;
                    stop_adding(not_added_, "pipelines are not added to a run archive");
                    give(s, false);
                }
            } else {
                why = "no run archive: " + why;
            }
        } else if (!done) {
            why = "this start adds no more pipelines to its archives";
        }
        if (!done) {   // 3. as without the switch
            fallback_++;
            if (reasons_++ < kReasons)
                log_("vk: Metal binary archives: a %s pipeline is compiled without them (%s)", kind_name(j.kind), why.c_str());
            c_.original(j.kind, j.device, j.pristine, j.options, j.handler);
        }
        c_.release(j.work);
        c_.release(j.pristine);
        c_.drop(j.handler);
    }

    // The add path given up when it keeps failing before it ever worked: each failure there costs a compile of its own
    void stop_adding(std::atomic<int>& failures, const char* what) {
        if (++failures >= kGiveUp && added_.load() == 0 && adding_.exchange(false))
            log_("vk: Metal binary archives: %s (%d times, none added yet): this start adds no more, and compiles the rest as "
                 "without them",
                 what, kGiveUp);
    }

    Shard* take(void* device, std::string* why) {
        std::lock_guard<std::mutex> lock(m_);
        Shard* s = nullptr;
        if (!free_.empty()) {
            s = free_.back();
            free_.pop_back();
        } else if (void* a = c_.open(device, nullptr, why)) {
            s = new Shard{a, dir_ + "/" + run_ + "-" + std::to_string(made_++) + ".metallib", 0, c_.now()};
        }
        if (s) busy_++;
        return s;
    }

    // A run archive back from a job: saved when due, let go when saved this large; after the close, saved and let go
    void give(Shard* s, bool due) {
        if (due && save(*s) && c_.size(s->path.c_str()) >= kRunBytes) {
            std::lock_guard<std::mutex> lock(m_);
            busy_--;
            c_.release(s->archive);
            delete s;
            return;
        }
        bool closed;
        {
            std::lock_guard<std::mutex> lock(m_);
            busy_--;
            closed = closed_.load();
            if (!closed) free_.push_back(s);
        }
        if (closed) retire(s);
    }

    void retire(Shard* s) {
        if (s->unsaved) save(*s);
        c_.release(s->archive);
        delete s;
    }

    bool save(Shard& s) {
        if (!s.unsaved) return true;
        const std::string tmp = s.path + ".tmp";
        std::string why;
        bool ok = c_.save(s.archive, tmp.c_str(), &why);
        if (ok && !c_.rename(tmp.c_str(), s.path.c_str())) ok = false, why = "cannot be renamed to " + s.path;
        if (!ok) {
            c_.remove(tmp.c_str());
            if (save_failed_++ < kReasons) log_("vk: Metal binary archives: %s NOT saved: %s", s.path.c_str(), why.c_str());
            return false;
        }
        s.unsaved = 0;
        s.since = c_.now();
        saves_++;
        return true;
    }

    Calls c_{};
    Log log_ = nullptr;
    bool on_ = false;
    std::string dir_, run_;
    std::vector<void*> kept_;   // (earlier starts' archives: only looked up, for the whole process)
    uint64_t kept_bytes_ = 0;
    int unused_ = 0;
    std::mutex m_;
    std::vector<Shard*> free_;   // (run archives no job holds)
    int made_ = 0, busy_ = 0;
    std::atomic<bool> closed_{false};
    std::atomic<int> reasons_{0};
    std::atomic<bool> adding_{true};
    std::atomic<int> misses_after_add_{0}, not_added_{0};
    std::atomic<uint64_t> found_{0}, added_{0}, fallback_{0}, passed_{0}, saves_{0}, save_failed_{0};
};

#if defined(__APPLE__)
// The calls as macOS makes them: Objective-C through libobjc's C functions (objc_msgSend cast to each method's own type),
// NSURL and NSArray as their toll-free bridged CoreFoundation types, MoltenVK's completion handlers through the blocks ABI.
// Everything is looked up with dlopen/dlsym: no link to Metal, CoreFoundation or libobjc, no Objective-C source.
namespace mac {
struct Runtime {
    void* msg = nullptr;   // (objc_msgSend)
    void* (*sel)(const char*) = nullptr;
    void* (*cls)(const char*) = nullptr;
    void* (*class_of)(void*) = nullptr;
    void* (*method)(void*, void*) = nullptr;
    void* (*imp_of)(void*) = nullptr;
    void* (*set_imp)(void*, void*) = nullptr;
    const char* (*types)(void*) = nullptr;
    unsigned char (*add_method)(void*, void*, void*, const char*) = nullptr;
    int (*sync_enter)(void*) = nullptr;
    int (*sync_exit)(void*) = nullptr;
    void* (*pool_push)() = nullptr;
    void (*pool_pop)(void*) = nullptr;
    void* (*block_copy)(const void*) = nullptr;
    void (*block_release)(const void*) = nullptr;
    const void* (*url)(const void*, const unsigned char*, long, unsigned char) = nullptr;   // (CFURLCreateFromFileSystemRepresentation)
    const void* (*array)(const void*, const void**, long, const void*) = nullptr;           // (CFArrayCreate)
    const void* array_callbacks = nullptr;                                                   // (&kCFTypeArrayCallBacks)
    void (*cf_release)(const void*) = nullptr;
    void* device = nullptr;
    void* archive_descriptor = nullptr;   // (the class MTLBinaryArchiveDescriptor)
    // the selectors
    void *s_compute_async, *s_render_async, *s_compute_sync, *s_render_sync, *s_new_archive, *s_add_compute, *s_add_render,
        *s_serialize, *s_copy, *s_archives, *s_set_archives, *s_count, *s_name, *s_utf8, *s_describe, *s_alloc, *s_init,
        *s_set_url, *s_release;
    // the methods as Metal had them (IMPs: void (*)(id, SEL, desc, NSUInteger, handler) and void (*)(id, SEL, desc, handler))
    void* compute_async = nullptr;
    void* render_async = nullptr;
};
inline Runtime rt;
inline Archives* live = nullptr;

template <class R, class... A> R send(void* object, void* selector, A... a) {
    return reinterpret_cast<R (*)(void*, void*, A...)>(rt.msg)(object, selector, a...);
}

inline std::string text(void* string) {
    const char* t = string ? send<const char*>(string, rt.s_utf8) : nullptr;
    return t ? t : "";
}

inline std::string describe(void* error) {
    return error ? text(send<void*>(error, rt.s_describe)) : "no error given";
}

inline const void* file_url(const char* path) {
    return rt.url(nullptr, reinterpret_cast<const unsigned char*>(path), (long)std::strlen(path), 0);
}

// (MoltenVK's completion handlers: ^(id<MTLComputePipelineState>, MTLComputePipelineReflection*, NSError*) and
// ^(id<MTLRenderPipelineState>, NSError*), called through the block's invoke pointer)
struct BlockLayout {
    void* isa;
    int flags;
    int reserved;
    void* invoke;
};

inline void hook_compute(void* self, void*, void* desc, unsigned long options, void* handler) {
    live->request(kCompute, self, desc, options, handler);
}
inline void hook_render(void* self, void*, void* desc, void* handler) {
    live->request(kRender, self, desc, 0, handler);
}

// One method of the device's class replaced: its own (method_setImplementation) or, inherited, added to the class itself
inline bool replace(void* klass, void* selector, void* hook, void** original, const char* name, std::string* why) {
    void* m = rt.method(klass, selector);
    if (!m) {
        *why = std::string("Metal's device has no ") + name;
        return false;
    }
    void* now = rt.imp_of(m);
    if (now == hook) return true;   // (replaced already by an earlier start in this process: its original stays)
    *original = now;                // (stored before the hook can be reached)
    if (!rt.add_method(klass, selector, hook, rt.types(m))) rt.set_imp(m, hook);
    return true;
}

inline bool install(std::string* why) {
    void* klass = rt.class_of(rt.device);
    for (void* s : {rt.s_compute_sync, rt.s_render_sync, rt.s_new_archive})
        if (!rt.method(klass, s)) return *why = "Metal's device lacks a binary archive call", false;
    void* probe = nullptr;
    {
        void* d = send<void*>(send<void*>(rt.archive_descriptor, rt.s_alloc), rt.s_init);
        void* error = nullptr;
        probe = d ? send<void*>(rt.device, rt.s_new_archive, d, &error) : nullptr;
        if (d) send<void>(d, rt.s_release);
        if (!probe) return *why = "Metal makes no binary archive (" + describe(error) + ")", false;
    }
    void* archive_class = rt.class_of(probe);
    const bool calls = rt.method(archive_class, rt.s_add_compute) && rt.method(archive_class, rt.s_add_render) &&
                       rt.method(archive_class, rt.s_serialize);
    send<void>(probe, rt.s_release);
    if (!calls) return *why = "Metal's binary archive lacks an add or save call", false;
    if (!replace(klass, rt.s_compute_async, reinterpret_cast<void*>(&hook_compute), &rt.compute_async,
                 "newComputePipelineStateWithDescriptor:options:completionHandler:", why))
        return false;
    return replace(klass, rt.s_render_async, reinterpret_cast<void*>(&hook_render), &rt.render_async,
                   "newRenderPipelineStateWithDescriptor:completionHandler:", why);   // (failing, the compute one stays: it works alone)
}

inline Calls calls() {
    Calls c{};
    c.env = [](const char* name) -> const char* { return std::getenv(name); };
    c.is_dir = [](const char* path) { struct stat st; return stat(path, &st) == 0 && S_ISDIR(st.st_mode); };
    c.make_dir = [](const char* path) { return mkdir(path, 0700) == 0 || errno == EEXIST; };
    c.list = [](const char* dir) {
        std::vector<std::string> names;
        if (DIR* d = opendir(dir)) {
            while (dirent* e = readdir(d))
                if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) names.emplace_back(e->d_name);
            closedir(d);
        }
        return names;
    };
    c.size = [](const char* path) -> uint64_t { struct stat st; return stat(path, &st) == 0 ? (uint64_t)st.st_size : 0; };
    c.rename = [](const char* from, const char* to) { return ::rename(from, to) == 0; };
    c.remove = [](const char* path) { return ::unlink(path) == 0; };
    c.now = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    c.stamp = [] { return std::to_string((long long)std::time(nullptr)) + "-" + std::to_string((long long)getpid()); };
    c.spawn = [](void (*fn)(void*), void* arg) {
        thread_stack::thread([fn, arg] {
            void* pool = rt.pool_push();   // (the errors' descriptions and other autoreleased objects go with the job)
            fn(arg);
            rt.pool_pop(pool);
        }).detach();
    };
    c.key = [](void* device) {
        char build[64] = {};
        size_t n = sizeof build - 1;
        if (sysctlbyname("kern.osversion", build, &n, nullptr, 0) != 0 || !*build) return std::string();
        std::string key = std::string(build) + "-" + text(send<void*>(device, rt.s_name));
        for (char& ch : key)
            if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '.' || ch == '-')) ch = '_';
        return key;
    };
    c.open = [](void* device, const char* path, std::string* why) -> void* {
        void* d = send<void*>(send<void*>(rt.archive_descriptor, rt.s_alloc), rt.s_init);
        if (!d) return *why = "no archive descriptor", nullptr;
        if (path) {
            const void* u = file_url(path);
            send<void>(d, rt.s_set_url, u);
            if (u) rt.cf_release(u);
        }
        void* error = nullptr;
        void* a = send<void*>(device, rt.s_new_archive, d, &error);
        send<void>(d, rt.s_release);
        if (!a) *why = describe(error);
        return a;
    };
    c.add = [](Kind k, void* archive, void* desc, std::string* why) {
        void* error = nullptr;
        const bool ok = send<unsigned char>(archive, k == kCompute ? rt.s_add_compute : rt.s_add_render, desc, &error) != 0;
        if (!ok) *why = describe(error);
        return ok;
    };
    c.save = [](void* archive, const char* path, std::string* why) {
        const void* u = file_url(path);
        void* error = nullptr;
        const bool ok = u && send<unsigned char>(archive, rt.s_serialize, u, &error) != 0;
        if (u) rt.cf_release(u);
        if (!ok) *why = describe(error);
        return ok;
    };
    c.make = [](Kind k, void* device, void* desc, uint64_t options, std::string* why) -> void* {
        void* error = nullptr;
        void* p = send<void*>(device, k == kCompute ? rt.s_compute_sync : rt.s_render_sync, desc, (unsigned long)options,
                              (void**)nullptr, &error);
        if (!p) *why = describe(error);
        return p;
    };
    c.original = [](Kind k, void* device, void* desc, uint64_t options, void* handler) {
        rt.sync_enter(device);   // (as MoltenVK makes the call: inside @synchronized(device))
        if (k == kCompute)
            reinterpret_cast<void (*)(void*, void*, void*, unsigned long, void*)>(rt.compute_async)(
                device, rt.s_compute_async, desc, (unsigned long)options, handler);
        else
            reinterpret_cast<void (*)(void*, void*, void*, void*)>(rt.render_async)(device, rt.s_render_async, desc, handler);
        rt.sync_exit(device);
    };
    c.finish = [](Kind k, void* handler, void* pipeline) {
        void* invoke = static_cast<BlockLayout*>(handler)->invoke;
        if (k == kCompute) reinterpret_cast<void (*)(void*, void*, void*, void*)>(invoke)(handler, pipeline, nullptr, nullptr);
        else reinterpret_cast<void (*)(void*, void*, void*)>(invoke)(handler, pipeline, nullptr);
    };
    c.copy = [](Kind, void* desc) { return send<void*>(desc, rt.s_copy); };
    c.plain = [](Kind, void* desc) {
        void* a = send<void*>(desc, rt.s_archives);
        return !a || send<unsigned long>(a, rt.s_count) == 0;
    };
    c.attach = [](Kind, void* desc, void* const* archives, size_t count) {
        const void* array = count ? rt.array(nullptr, const_cast<const void**>(archives), (long)count, rt.array_callbacks) : nullptr;
        send<void>(desc, rt.s_set_archives, array);   // (a copy property: the array is ours to release)
        if (array) rt.cf_release(array);
    };
    c.keep = [](void* handler) { return rt.block_copy(handler); };
    c.drop = [](void* handler) { rt.block_release(handler); };
    c.release = [](void* object) { send<void>(object, rt.s_release); };
    c.install = install;
    return c;
}

// Looks up what the calls need; false with the reason when this macOS lacks any of it
inline bool load(void* objc, void* cf, void* device, std::string* why) {
    auto sym = [](void* lib, const char* name) { return dlsym(lib, name); };
    rt.msg = sym(objc, "objc_msgSend");
    rt.sel = reinterpret_cast<decltype(rt.sel)>(sym(objc, "sel_registerName"));
    rt.cls = reinterpret_cast<decltype(rt.cls)>(sym(objc, "objc_getClass"));
    rt.class_of = reinterpret_cast<decltype(rt.class_of)>(sym(objc, "object_getClass"));
    rt.method = reinterpret_cast<decltype(rt.method)>(sym(objc, "class_getInstanceMethod"));
    rt.imp_of = reinterpret_cast<decltype(rt.imp_of)>(sym(objc, "method_getImplementation"));
    rt.set_imp = reinterpret_cast<decltype(rt.set_imp)>(sym(objc, "method_setImplementation"));
    rt.types = reinterpret_cast<decltype(rt.types)>(sym(objc, "method_getTypeEncoding"));
    rt.add_method = reinterpret_cast<decltype(rt.add_method)>(sym(objc, "class_addMethod"));
    rt.sync_enter = reinterpret_cast<decltype(rt.sync_enter)>(sym(objc, "objc_sync_enter"));
    rt.sync_exit = reinterpret_cast<decltype(rt.sync_exit)>(sym(objc, "objc_sync_exit"));
    rt.pool_push = reinterpret_cast<decltype(rt.pool_push)>(sym(objc, "objc_autoreleasePoolPush"));
    rt.pool_pop = reinterpret_cast<decltype(rt.pool_pop)>(sym(objc, "objc_autoreleasePoolPop"));
    rt.block_copy = reinterpret_cast<decltype(rt.block_copy)>(sym(RTLD_DEFAULT, "_Block_copy"));
    rt.block_release = reinterpret_cast<decltype(rt.block_release)>(sym(RTLD_DEFAULT, "_Block_release"));
    rt.url = reinterpret_cast<decltype(rt.url)>(sym(cf, "CFURLCreateFromFileSystemRepresentation"));
    rt.array = reinterpret_cast<decltype(rt.array)>(sym(cf, "CFArrayCreate"));
    rt.array_callbacks = sym(cf, "kCFTypeArrayCallBacks");
    rt.cf_release = reinterpret_cast<decltype(rt.cf_release)>(sym(cf, "CFRelease"));
    if (!rt.msg || !rt.sel || !rt.cls || !rt.class_of || !rt.method || !rt.imp_of || !rt.set_imp || !rt.types || !rt.add_method ||
        !rt.sync_enter || !rt.sync_exit || !rt.pool_push || !rt.pool_pop || !rt.block_copy || !rt.block_release || !rt.url ||
        !rt.array || !rt.array_callbacks || !rt.cf_release)
        return *why = "this macOS lacks an Objective-C, blocks or CoreFoundation call", false;
    rt.device = device;
    rt.archive_descriptor = rt.cls("MTLBinaryArchiveDescriptor");
    rt.s_compute_async = rt.sel("newComputePipelineStateWithDescriptor:options:completionHandler:");
    rt.s_render_async = rt.sel("newRenderPipelineStateWithDescriptor:completionHandler:");
    rt.s_compute_sync = rt.sel("newComputePipelineStateWithDescriptor:options:reflection:error:");
    rt.s_render_sync = rt.sel("newRenderPipelineStateWithDescriptor:options:reflection:error:");
    rt.s_new_archive = rt.sel("newBinaryArchiveWithDescriptor:error:");
    rt.s_add_compute = rt.sel("addComputePipelineFunctionsWithDescriptor:error:");
    rt.s_add_render = rt.sel("addRenderPipelineFunctionsWithDescriptor:error:");
    rt.s_serialize = rt.sel("serializeToURL:error:");
    rt.s_copy = rt.sel("copy");
    rt.s_archives = rt.sel("binaryArchives");
    rt.s_set_archives = rt.sel("setBinaryArchives:");
    rt.s_count = rt.sel("count");
    rt.s_name = rt.sel("name");
    rt.s_utf8 = rt.sel("UTF8String");
    rt.s_describe = rt.sel("localizedDescription");
    rt.s_alloc = rt.sel("alloc");
    rt.s_init = rt.sel("init");
    rt.s_set_url = rt.sel("setUrl:");
    rt.s_release = rt.sel("release");
    return true;
}
} // namespace mac

constexpr const char* kObjc = "/usr/lib/libobjc.A.dylib";
constexpr const char* kMetal = "/System/Library/Frameworks/Metal.framework/Metal";
constexpr const char* kCoreFoundation = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation";

// After the device is made, before any pipeline (vk_main.cpp): the switch read, the archives loaded, the calls replaced
inline bool begin(Archives& archives, Log log) {
    const char* dir = std::getenv(kSwitch);
    if (!dir || !*dir) return false;
    void* objc = dlopen(kObjc, RTLD_NOW | RTLD_LOCAL);
    void* metal = dlopen(kMetal, RTLD_NOW | RTLD_LOCAL);   // (never closed: Metal and libobjc stay loaded for MoltenVK)
    void* cf = dlopen(kCoreFoundation, RTLD_NOW | RTLD_LOCAL);
    std::string why;
    void* device = nullptr;
    if (!objc || !metal || !cf) {
        why = "cannot load libobjc, Metal or CoreFoundation";
    } else if (auto make_device = reinterpret_cast<void* (*)()>(dlsym(metal, "MTLCreateSystemDefaultDevice")); !make_device) {
        why = "this macOS's Metal has no MTLCreateSystemDefaultDevice";
    } else if (!(device = make_device())) {   // (MoltenVK's device on a Mac with one GPU: the same object; kept)
        why = "Metal has no device";
    } else {
        mac::load(objc, cf, device, &why);
    }
    if (!why.empty()) {
        log("vk: %s NOT applied: %s %s; MoltenVK's pipelines are compiled as without it", kSwitch, dir, why.c_str());
        return false;
    }
    mac::live = &archives;
    void* pool = mac::rt.pool_push();
    const bool on = archives.start(mac::calls(), device, log);
    mac::rt.pool_pop(pool);
    return on;
}
#endif

} // namespace metal_archive
