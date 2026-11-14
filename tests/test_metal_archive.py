"""macOS: MoltenVK's pipelines kept in Metal binary archives in the folder RX_VK_METAL_ARCHIVE_DIR names
(gpu/vk/metal_archive.h), without a GPU, Metal or game.

The real metal_archive.h runs against made-up Metal calls and a made-up folder, on any OS. Checked:
- unset or empty: nothing is looked at, replaced or logged; a relative or too long path, a missing folder, a nameless machine,
  a folder that cannot be made and calls that cannot be replaced are each logged once as NOT applied, with nothing kept;
- a first start adds every pipeline to a run archive (one compile each), hands it to MoltenVK's handler exactly once and saves
  the archive at the close; the next start finds every one in the saved archive and compiles none;
- each failure (no add, not found after the add, no run archive, a save that fails) still ends in exactly one call of the
  handler, through MoltenVK's own call with the descriptor as MoltenVK made it; the add path is given up after 4 failures
  with none added; a descriptor with archives of its own, a call that asked to fail on a miss, and every call after the close
  go to MoltenVK's call unchanged;
- saves come every 64 pipelines, at once after a slow add and after 30 s, through a .tmp renamed in place; a run archive
  saved at 64 MiB is let go; two adds at once use two run archives; a leftover .tmp is removed, an unreadable archive is
  skipped and logged; one still compiling at the close is saved when it ends; every object made is released.
On macOS the same header's Objective-C binding is also run against made-up classes registered with libobjc (no Metal): the
two calls replaced on a device class that has them itself and on one that inherits them, MoltenVK's completion blocks called
through the blocks ABI, NSURL and NSArray made as CoreFoundation types, and the original method reached for the fallback.
The source: the header is included and both calls are made on macOS only, begin() after create_device and the Metal cache
check, close() in mkwvk_close_asked after the pipeline cache's save, and docs/development.md has the switch's row.

    python -I -B tests/test_metal_archive.py --cxx clang++ [--source <tree>]

--source <tree> runs it on another checkout: on one from before the switch it fails.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}"]
ROOT = Path(__file__).resolve().parents[1]
BEGIN = "metal_archive::begin(vkx::metal_archives, mkwvk::logf);"
CLOSE = "vkx::metal_archives.close();"
CACHE_CHECK = "metal_cache::check(vkx::metal_cache_asked, mkwvk::logf);"


def block(text, marker):
    start = text.index(marker)
    at = text.index("{", start) + 1
    depth = 1
    while depth:
        depth += (text[at] == "{") - (text[at] == "}")
        at += 1
    return text[start:at]


def select(text, apple, windows=False):
    """Keeps one side of each `#if defined(__APPLE__)` and `#ifdef _WIN32` / `#ifndef _WIN32`; every other directive stays."""
    out, stack, active = [], [], True
    for line in text.splitlines(keepends=True):
        directive = line.strip().split("//", 1)[0].split("/*", 1)[0].strip()
        if re.match(r"#\s*(if|ifdef|ifndef)\b", directive):
            value = {"#if defined(__APPLE__)": apple, "#ifdef _WIN32": windows, "#ifndef _WIN32": not windows}.get(directive)
            stack.append((active, value))
            if value is None:
                if active:
                    out.append(line)
            else:
                active = active and value
        elif directive == "#else" and stack:
            outer, value = stack[-1]
            if value is None:
                if active:
                    out.append(line)
            else:
                active = outer and not value
        elif directive == "#endif" and stack:
            outer, value = stack.pop()
            if value is None and active:
                out.append(line)
            active = outer
        elif active:
            out.append(line)
    if stack:
        raise SystemExit("FAIL: unbalanced platform guards")
    return "".join(out)


def check_source(root):
    failures = []
    if not (root / "gpu/vk/metal_archive.h").is_file():
        return ["gpu/vk/metal_archive.h is missing"]
    main = (root / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    if '#include "metal_archive.h"' not in select(main, True):
        failures.append("vk_main.cpp does not include metal_archive.h on macOS")
    if any("metal_archive" in select(main, False, windows) for windows in (False, True)):
        failures.append("the Windows or Linux text of vk_main.cpp mentions metal_archive: it must be macOS only")
    init = select(block(main, "const MkwVkRenderer* mkwvk_init("), True)
    if BEGIN not in init:
        failures.append("mkwvk_init does not call on macOS: " + BEGIN)
    elif not init.index("if (!create_device())") < init.index(CACHE_CHECK) < init.index(BEGIN):
        failures.append("mkwvk_init begins the archives before the device is made or before Metal's cache folder is checked")
    close = select(block(main, "void mkwvk_close_asked(void)"), True)
    if CLOSE not in close:
        failures.append("mkwvk_close_asked does not call on macOS: " + CLOSE)
    elif close.index(CLOSE) < close.index("pipeline_cache_close();"):
        failures.append("mkwvk_close_asked closes the archives before the pipeline cache's save")
    docs = (root / "docs/development.md").read_text(encoding="utf-8")
    if not re.search(r"^\| `RX_VK_METAL_ARCHIVE_DIR=<folder>` \| macOS only", docs, re.M):
        failures.append("docs/development.md has no RX_VK_METAL_ARCHIVE_DIR row")
    return failures


FIXTURE = r'''
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include "metal_archive.h"

namespace ma = metal_archive;
static std::atomic<int> failures{0};
static void expect(bool ok, const char* why) { if (!ok) { std::printf("FAIL: %s\n", why); failures++; } }

// ---- the made-up log ----
static std::mutex log_mutex;
static std::vector<std::string> logs;
static void logf(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lock(log_mutex);
    logs.emplace_back(buf);
}
static int logged(const std::string& part) {
    std::lock_guard<std::mutex> lock(log_mutex);
    int n = 0;
    for (const std::string& l : logs) n += l.find(part) != std::string::npos;
    return n;
}
static void dump_logs() {
    std::lock_guard<std::mutex> lock(log_mutex);
    for (const std::string& l : logs) std::printf("  log: %s\n", l.c_str());
}

// ---- the made-up Metal ----
enum Type { kDesc, kArchive, kPipeline };
struct Obj { Type type; };
struct Desc : Obj { int key; bool own; std::vector<int> archives; };
struct Archive : Obj { int id; std::set<int> keys; bool from_file; };
struct Pipeline : Obj { int key; };
struct Handler { std::atomic<int> calls{0}; std::atomic<int> key{-1}; std::atomic<int> by_metal{0}; };

static std::mutex world;   // (guards everything below)
static std::map<std::string, std::string> env;
static std::set<std::string> dirs;
static std::map<std::string, std::string> files;   // (path -> content: the keys, "k1,k2,", or "bad")
static std::map<int, Archive*> archives_by_id;
static std::map<Obj*, bool> alive;
static int next_archive, made[3], released[3], kept_handlers, dropped_handlers;
static int adds, makes_lookup, originals, saves, opens_from_file, installs;
static double clock_s;
static uint64_t bytes_per_key = 1000;
static int originals_with_archives;   // (MoltenVK's calls that got a descriptor with archives on it: none should)
// knobs
static bool fail_install, fail_make_dir, nameless, fail_open_empty, fail_add, fail_save, lost_after_add, threaded;
static double add_seconds;
// threads: the jobs, and a gate that holds adds until released
static std::vector<std::thread> jobs;
static std::mutex gate_mutex;
static std::condition_variable gate_cv;
static bool gate_closed;
static int in_add;

template <class T> static T* make_obj(T* o, Type t) { o->type = t; made[t]++; alive[o] = true; return o; }

static std::string parent(const std::string& path) { return path.substr(0, path.rfind('/')); }

static ma::Calls fake_calls() {
    ma::Calls c{};
    c.env = [](const char* name) -> const char* {
        std::lock_guard<std::mutex> l(world);
        auto it = env.find(name);
        return it == env.end() ? nullptr : it->second.c_str();
    };
    c.is_dir = [](const char* p) { std::lock_guard<std::mutex> l(world); return dirs.count(p) > 0; };
    c.make_dir = [](const char* p) {
        std::lock_guard<std::mutex> l(world);
        if (fail_make_dir) return false;
        dirs.insert(p);
        return true;
    };
    c.list = [](const char* d) {
        std::lock_guard<std::mutex> l(world);
        std::vector<std::string> names;
        for (auto& f : files) if (parent(f.first) == d) names.push_back(f.first.substr(std::strlen(d) + 1));
        return names;
    };
    c.size = [](const char* p) -> uint64_t {
        std::lock_guard<std::mutex> l(world);
        auto it = files.find(p);
        if (it == files.end()) return 0;
        uint64_t keys = 0;
        for (char ch : it->second) keys += ch == ',';
        return keys * bytes_per_key;
    };
    c.rename = [](const char* from, const char* to) {
        std::lock_guard<std::mutex> l(world);
        auto it = files.find(from);
        if (it == files.end()) return false;
        files[to] = it->second;
        files.erase(from);
        return true;
    };
    c.remove = [](const char* p) { std::lock_guard<std::mutex> l(world); return files.erase(p) > 0; };
    c.now = [] { std::lock_guard<std::mutex> l(world); return clock_s; };
    c.stamp = [] { return std::string("100-7"); };
    c.spawn = [](void (*fn)(void*), void* arg) {
        if (!threaded) { fn(arg); return; }
        std::lock_guard<std::mutex> l(world);
        jobs.emplace_back(fn, arg);
    };
    c.key = [](void*) { return nameless ? std::string() : std::string("25G241-Fake_GPU"); };
    c.open = [](void*, const char* path, std::string* why) -> void* {
        std::lock_guard<std::mutex> l(world);
        if (!path && fail_open_empty) { *why = "made-up: no archive"; return nullptr; }
        Archive* a = new Archive{};
        a->id = next_archive++;
        a->from_file = path != nullptr;
        if (path) {
            opens_from_file++;
            auto it = files.find(path);
            if (it == files.end() || it->second == "bad") { delete a; *why = "made-up: not an archive"; return nullptr; }
            size_t at = 0;
            const std::string& s = it->second;
            while (at < s.size()) { size_t comma = s.find(',', at); a->keys.insert(std::stoi(s.substr(at, comma - at))); at = comma + 1; }
        }
        archives_by_id[a->id] = a;
        return make_obj(a, kArchive);
    };
    c.add = [](ma::Kind, void* archive, void* desc, std::string* why) {
        {
            std::unique_lock<std::mutex> g(gate_mutex);
            in_add++;
            gate_cv.notify_all();
            gate_cv.wait(g, [] { return !gate_closed; });
        }
        std::lock_guard<std::mutex> l(world);
        adds++;
        clock_s += add_seconds;
        Desc* d = static_cast<Desc*>(desc);
        expect(d->archives.empty(), "a pipeline is added with no archives on its descriptor");
        if (fail_add) { *why = "made-up: no add"; return false; }
        static_cast<Archive*>(archive)->keys.insert(d->key);
        return true;
    };
    c.save = [](void* archive, const char* path, std::string* why) {
        std::lock_guard<std::mutex> l(world);
        expect(std::string(path).size() > 4 && std::string(path).substr(std::strlen(path) - 4) == ".tmp", "saved through a .tmp");
        if (fail_save) { files[path] = "partial"; *why = "made-up: disk full"; return false; }
        std::string s;
        for (int k : static_cast<Archive*>(archive)->keys) s += std::to_string(k) + ",";
        files[path] = s;
        saves++;
        return true;
    };
    c.make = [](ma::Kind, void*, void* desc, uint64_t options, std::string* why) -> void* {
        std::lock_guard<std::mutex> l(world);
        expect((options & ma::kFailOnMiss) != 0, "a pipeline is made from the archives only with FailOnBinaryArchiveMiss");
        makes_lookup++;
        Desc* d = static_cast<Desc*>(desc);
        for (int id : d->archives) {
            Archive* a = archives_by_id[id];
            if (lost_after_add && !a->from_file) continue;
            if (a->keys.count(d->key)) { Pipeline* p = new Pipeline{}; p->key = d->key; return make_obj(p, kPipeline); }
        }
        *why = "made-up: not in the archives";
        return nullptr;
    };
    c.original = [](ma::Kind, void*, void* desc, uint64_t, void* handler) {
        Desc* d = static_cast<Desc*>(desc);
        {
            std::lock_guard<std::mutex> l(world);
            originals++;
            originals_with_archives += !d->archives.empty();
        }
        Handler* h = static_cast<Handler*>(handler);   // (Metal compiles it and calls the handler)
        h->by_metal++;
        h->key = d->key;
        h->calls++;
    };
    c.finish = [](ma::Kind, void* handler, void* pipeline) {
        Handler* h = static_cast<Handler*>(handler);
        h->key = static_cast<Pipeline*>(pipeline)->key;
        h->calls++;
    };
    c.copy = [](ma::Kind, void* desc) -> void* {
        std::lock_guard<std::mutex> l(world);
        Desc* d = new Desc(*static_cast<Desc*>(desc));
        return make_obj(d, kDesc);
    };
    c.plain = [](ma::Kind, void* desc) { return !static_cast<Desc*>(desc)->own; };
    c.attach = [](ma::Kind, void* desc, void* const* list, size_t count) {
        std::lock_guard<std::mutex> l(world);
        Desc* d = static_cast<Desc*>(desc);
        d->archives.clear();
        for (size_t i = 0; i < count; i++) d->archives.push_back(static_cast<Archive*>(list[i])->id);
    };
    c.keep = [](void* h) { std::lock_guard<std::mutex> l(world); kept_handlers++; return h; };
    c.drop = [](void*) { std::lock_guard<std::mutex> l(world); dropped_handlers++; };
    c.release = [](void* o) {
        std::lock_guard<std::mutex> l(world);
        Obj* obj = static_cast<Obj*>(o);
        expect(alive.count(obj) > 0, "released only what was made, once");
        if (!alive.count(obj)) return;
        alive.erase(obj);
        released[obj->type]++;
        if (obj->type == kArchive) { archives_by_id.erase(static_cast<Archive*>(obj)->id); delete static_cast<Archive*>(obj); }
        else if (obj->type == kDesc) delete static_cast<Desc*>(obj);
        else delete static_cast<Pipeline*>(obj);
    };
    c.install = [](std::string* why) {
        if (fail_install) { *why = "made-up: no method"; return false; }
        installs++;
        return true;
    };
    return c;
}

static const std::string kDir = "/runs/r/cache/metal-archive";
static const std::string kKey = kDir + "/25G241-Fake_GPU";

static void reset_counts() {
    std::lock_guard<std::mutex> l(world);
    adds = makes_lookup = originals = saves = opens_from_file = installs = originals_with_archives = 0;
    kept_handlers = dropped_handlers = 0;
    std::fill(std::begin(made), std::end(made), 0);
    std::fill(std::begin(released), std::end(released), 0);
    fail_install = fail_make_dir = nameless = fail_open_empty = fail_add = fail_save = lost_after_add = threaded = false;
    add_seconds = 0;
    bytes_per_key = 1000;
    logs.clear();
}
static void reset_world() {
    reset_counts();
    std::lock_guard<std::mutex> l(world);
    env.clear(), dirs.clear(), files.clear();
    clock_s = 1000;
    env[ma::kSwitch] = kDir;
    dirs.insert(kDir);
}
static void join_jobs() {
    for (;;) {
        std::vector<std::thread> now;
        {
            std::lock_guard<std::mutex> l(world);
            now.swap(jobs);
        }
        if (now.empty()) return;
        for (std::thread& t : now) t.join();
    }
}
static std::vector<std::string> run_files() {
    std::lock_guard<std::mutex> l(world);
    std::vector<std::string> out;
    for (auto& f : files) if (parent(f.first) == kKey) out.push_back(f.first.substr(kKey.size() + 1));
    return out;
}
static void balanced(const char* what) {
    std::lock_guard<std::mutex> l(world);
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s: every descriptor copy and pipeline made is released (desc %d/%d, pipeline %d/%d)", what,
                  made[kDesc], released[kDesc], made[kPipeline], released[kPipeline]);
    expect(made[kDesc] == released[kDesc] && made[kPipeline] == released[kPipeline], buf);
    std::snprintf(buf, sizeof buf, "%s: every handler kept is dropped (%d/%d)", what, kept_handlers, dropped_handlers);
    expect(kept_handlers == dropped_handlers, buf);
}

// MoltenVK's calls: n pipelines with keys first.., half compute, half render; returns the handlers
static std::vector<Handler*> ask(ma::Archives& a, int first, int n, uint64_t options = 0, bool own = false) {
    std::vector<Handler*> hs;
    for (int i = 0; i < n; i++) {
        Desc d{};
        d.type = kDesc;   // (MoltenVK's own descriptor: never released by the archives)
        d.key = first + i, d.own = own;
        Handler* h = new Handler;
        hs.push_back(h);
        a.request(i % 2 ? ma::kRender : ma::kCompute, (void*)0x1, &d, options, h);
    }
    return hs;
}
static void each_once(const std::vector<Handler*>& hs, int first, const char* what) {
    bool ok = true;
    for (size_t i = 0; i < hs.size(); i++) ok = ok && hs[i]->calls == 1 && hs[i]->key == first + (int)i;
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s: MoltenVK's handler is called exactly once per pipeline, with that pipeline", what);
    expect(ok, buf);
    for (Handler* h : hs) delete h;
}

static void refused(const char* what, const char* reason) {
    ma::Archives a;
    const bool on = a.start(fake_calls(), (void*)0x1, logf);
    char buf[512];
    std::snprintf(buf, sizeof buf, "%s: start() refuses", what);
    expect(!on && !a.on(), buf);
    const std::string want = std::string("vk: RX_VK_METAL_ARCHIVE_DIR NOT applied: ") + env[ma::kSwitch] + " " + reason +
                             "; MoltenVK's pipelines are compiled as without it";
    std::snprintf(buf, sizeof buf, "%s: logged once as NOT applied (%s)", what, reason);
    if (!(logs.size() == 1 && logs[0] == want)) dump_logs();
    expect(logs.size() == 1 && logs[0] == want, buf);
    std::snprintf(buf, sizeof buf, "%s: nothing kept (archives %d/%d)", what, made[kArchive], released[kArchive]);
    expect(made[kArchive] == released[kArchive], buf);
    // the calls stay MoltenVK's
    auto hs = ask(a, 1, 2);
    std::snprintf(buf, sizeof buf, "%s: pipelines go to MoltenVK's call", what);
    expect(originals == 2 && adds == 0, buf);
    each_once(hs, 1, what);
}

@@MAC_HELPERS@@
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);   // (every line out, even if a check crashes)
    // unset and empty: nothing at all
    for (const char* value : {(const char*)nullptr, ""}) {
        reset_world();
        if (value) env[ma::kSwitch] = value; else env.erase(ma::kSwitch);
        ma::Archives a;
        expect(!a.start(fake_calls(), (void*)0x1, logf), "unset/empty: start() is off");
        expect(logs.empty() && installs == 0 && made[kArchive] == 0, "unset/empty: nothing is looked at, replaced or logged");
        a.close();
        expect(logs.empty(), "unset/empty: the close logs nothing");
    }

    // refusals
    reset_world(); env[ma::kSwitch] = "runs/relative"; refused("relative", "is not an absolute path of at most 1023 bytes");
    reset_world(); env[ma::kSwitch] = "/" + std::string(1023, 'x'); refused("1024 bytes", "is not an absolute path of at most 1023 bytes");
    reset_world(); env[ma::kSwitch] = "/" + std::string(1022, 'x'); dirs.insert(env[ma::kSwitch]); fail_install = true;
    refused("1023 bytes (accepted, then the install fails)", "made-up: no method");
    reset_world(); dirs.clear(); refused("no folder", "is not an existing folder (whoever sets the switch makes it)");
    reset_world(); nameless = true; refused("nameless", "cannot name this macOS build and GPU");
    reset_world(); fail_make_dir = true; refused("no subfolder", "cannot have its folder 25G241-Fake_GPU made");
    reset_world(); files[kKey + "/old.metallib"] = "1,"; dirs.insert(kKey); fail_install = true;
    refused("install fails with an archive loaded", "made-up: no method");

    // a first start: every pipeline added to a run archive, made from it, saved at the close
    reset_world();
    {
        ma::Archives a;
        expect(a.start(fake_calls(), (void*)0x1, logf) && a.on(), "first start: on");
        expect(dirs.count(kKey) == 1, "first start: the <build>-<GPU> folder is made");
        expect(logged("vk: Metal binary archives: 0 from earlier starts (0 MB) in " + kKey + " (RX_VK_METAL_ARCHIVE_DIR)") == 1,
               "first start: the start line names the folder and no earlier archives");
        auto hs = ask(a, 1, 8);
        expect(adds == 8 && originals == 0 && makes_lookup == 8, "first start: one add and one make from the run archive each");
        each_once(hs, 1, "first start");
        expect(run_files().empty(), "first start: nothing saved before 64 pipelines, a slow one or the close");
        a.close();
        auto f = run_files();
        expect(f.size() == 1 && f[0] == "run-100-7-0.metallib" && files[kKey + "/run-100-7-0.metallib"] == "1,2,3,4,5,6,7,8,",
               "first start: the close saves the run archive with all 8");
        expect(logged("vk: Metal binary archives: 0 pipelines from the archives, 8 compiled and added, 0 compiled without them, "
                      "0 as MoltenVK asked; 1 saves of 1 run archives (0 failed) in " + kKey + "; 0 still compiling at the close") == 1,
               "first start: the close line counts them");
        a.close();
        expect(logged("pipelines from the archives") == 1, "a second close logs nothing");
        auto after = ask(a, 50, 2);
        expect(originals == 2 && adds == 8, "after the close: pipelines go to MoltenVK's call");
        each_once(after, 50, "after the close");
        balanced("first start");
    }
    // the next start: every pipeline found, none compiled
    reset_counts();
    {
        ma::Archives a;
        expect(a.start(fake_calls(), (void*)0x1, logf), "next start: on");
        expect(logged("vk: Metal binary archives: 1 from earlier starts") == 1, "next start: the saved archive is loaded");
        auto hs = ask(a, 1, 8);
        expect(adds == 0 && originals == 0, "next start: no pipeline is compiled");
        each_once(hs, 1, "next start");
        auto more = ask(a, 9, 2);   // (two new ones: added to a new run archive)
        expect(adds == 2, "next start: new pipelines are added");
        each_once(more, 9, "next start, new ones");
        a.close();
        expect(logged("8 pipelines from the archives, 2 compiled and added, 0 compiled without them") == 1, "next start: counted");
        auto names = run_files();
        expect(names.size() == 2 && names[0] == "run-100-7-0.metallib" && names[1] == "run-100-7.2-0.metallib",
               "next start: one new run archive beside the old one, never under an earlier start's name");
        expect(files[kKey + "/run-100-7-0.metallib"] == "1,2,3,4,5,6,7,8,", "next start: the earlier archive is left as it was");
        balanced("next start");
    }
    reset_counts();
    {
        ma::Archives a;   // (both archives found)
        a.start(fake_calls(), (void*)0x1, logf);
        auto hs = ask(a, 1, 10);
        expect(adds == 0 && originals == 0, "third start: all 10 from the two archives");
        each_once(hs, 1, "third start");
        a.close();
        expect(run_files().size() == 2, "third start: nothing new saved");
        balanced("third start");
    }

    // failures: each pipeline still made, through MoltenVK's call with its own descriptor
    reset_world();
    {
        ma::Archives a;
        fail_add = true;
        a.start(fake_calls(), (void*)0x1, logf);
        auto hs = ask(a, 1, 6);
        expect(originals == 6, "no add: every pipeline goes to MoltenVK's call");
        expect(originals_with_archives == 0, "no add: MoltenVK's call gets the descriptor as MoltenVK made it (no archives)");
        expect(adds == 4, "no add: given up after 4 with none added");
        expect(logged("a compute pipeline is compiled without them (not added: made-up: no add)") +
                   logged("a render pipeline is compiled without them (not added: made-up: no add)") == 3,
               "no add: the first 3 logged");
        expect(logged("pipelines are not added to a run archive (4 times, none added yet): this start adds no more") == 1,
               "no add: the give-up is logged once");
        for (Handler* h : hs) expect(h->by_metal == 1, "no add: Metal made each one");
        each_once(hs, 1, "no add");
        a.close();
        expect(run_files().empty(), "no add: nothing saved");
        balanced("no add");
    }
    reset_world();
    {
        ma::Archives a;
        lost_after_add = true;
        a.start(fake_calls(), (void*)0x1, logf);
        auto hs = ask(a, 1, 5);
        expect(originals == 5 && adds == 4, "not found after the add: MoltenVK's call for each, given up after 4");
        expect(originals_with_archives == 0, "not found after the add: MoltenVK's call gets the descriptor as MoltenVK made it");
        expect(logged("not found in its run archive after it was added: made-up: not in the archives") == 3,
               "not found after the add: the first 3 logged");
        each_once(hs, 1, "not found after the add");
        a.close();
        balanced("not found after the add");
    }
    reset_world();
    {
        ma::Archives a;
        fail_open_empty = true;
        a.start(fake_calls(), (void*)0x1, logf);
        auto hs = ask(a, 1, 2);
        expect(originals == 2 && adds == 0, "no run archive: MoltenVK's call");
        expect(logged("(no run archive: made-up: no archive)") == 2, "no run archive: logged");
        each_once(hs, 1, "no run archive");
        a.close();
        balanced("no run archive");
    }
    reset_world();
    {
        ma::Archives a;   // (archives of its own, or asked to fail on a miss: as MoltenVK asked, at once)
        a.start(fake_calls(), (void*)0x1, logf);
        threaded = true;
        auto own = ask(a, 1, 2, 0, true);
        auto fom = ask(a, 3, 2, ma::kFailOnMiss);
        expect(originals == 4 && jobs.empty() && made[kDesc] == 0, "own archives / fail on miss: MoltenVK's call at once, no copy");
        each_once(own, 1, "own archives");
        each_once(fom, 3, "fail on miss");
        a.close();
        expect(logged("4 as MoltenVK asked") == 1, "own archives / fail on miss: counted");
    }

    // saves: a failing one, then every 64, a slow add, an old archive, and 64 MiB
    reset_world();
    {
        ma::Archives a;
        a.start(fake_calls(), (void*)0x1, logf);
        fail_save = true;
        auto hs = ask(a, 1, 64);
        each_once(hs, 1, "a failing save");
        expect(logged("vk: Metal binary archives: " + kKey + "/run-100-7-0.metallib NOT saved: made-up: disk full") == 1,
               "a failing save: logged");
        expect(run_files().empty(), "a failing save: its .tmp is removed, nothing else written");
        fail_save = false;
        auto more = ask(a, 65, 1);   // (the archive still holds all 65: saved with the next add once due)
        each_once(more, 65, "after a failing save");
        expect(run_files().size() == 1, "after a failing save: the next due save writes the archive");
        a.close();
        balanced("a failing save");
    }
    reset_world();
    {
        ma::Archives a;
        a.start(fake_calls(), (void*)0x1, logf);
        auto hs = ask(a, 1, 63);
        expect(run_files().empty(), "63 added: not yet saved");
        auto h64 = ask(a, 64, 1);
        expect(run_files().size() == 1 && saves == 1, "the 64th: saved");
        add_seconds = 2.5;
        auto slow = ask(a, 65, 1);
        expect(saves == 2, "a slow add (2.5 s): saved at once");
        add_seconds = 0;
        auto quick = ask(a, 66, 1);
        expect(saves == 2, "a quick add after it: not saved");
        clock_s += 31;
        auto late = ask(a, 67, 1);
        expect(saves == 3, "an add 31 s after the last save: saved");
        bytes_per_key = uint64_t{1} << 20;   // (67 keys of 1 MiB: past 64 MiB at the next save)
        add_seconds = 3;
        auto big = ask(a, 68, 1);
        add_seconds = 0;
        auto next = ask(a, 69, 1);
        expect(released[kArchive] == 1, "a run archive saved at 64 MiB: released");
        each_once(hs, 1, "saves"), each_once(h64, 64, "saves"), each_once(slow, 65, "saves"), each_once(quick, 66, "saves");
        each_once(late, 67, "saves"), each_once(big, 68, "saves"), each_once(next, 69, "saves");
        a.close();
        auto f = run_files();
        expect(f.size() == 2 && f[0] == "run-100-7-0.metallib" && f[1] == "run-100-7-1.metallib" &&
                   files[kKey + "/run-100-7-1.metallib"] == "69,",
               "a run archive saved at 64 MiB is let go: the next add starts run-...-1");
        balanced("saves");
    }
    // the folder: a leftover .tmp removed, an unreadable archive skipped and logged, other files and folders left alone
    reset_world();
    {
        dirs.insert(kKey);
        files[kKey + "/run-1-1-0.metallib"] = "5,";
        files[kKey + "/run-1-1-1.metallib.tmp"] = "partial";
        files[kKey + "/run-1-1-2.metallib"] = "bad";
        files[kKey + "/notes.txt"] = "x";
        files[kDir + "/24A1-Other_GPU/run-9-9-0.metallib"] = "1,";
        ma::Archives a;
        expect(a.start(fake_calls(), (void*)0x1, logf), "the folder: on");
        expect(files.count(kKey + "/run-1-1-1.metallib.tmp") == 0, "the folder: a leftover .tmp is removed");
        expect(logged("vk: Metal binary archives: " + kKey + "/run-1-1-2.metallib is not used: made-up: not an archive") == 1,
               "the folder: an unreadable archive is logged");
        expect(logged("1 from earlier starts (0 MB, some not used: see above)") == 1, "the folder: the readable one is kept");
        expect(opens_from_file == 2, "the folder: only this machine's archives are opened");
        expect(files.count(kKey + "/notes.txt") && files.count(kDir + "/24A1-Other_GPU/run-9-9-0.metallib"),
               "the folder: other files and folders are left alone");
        a.close();
    }

    // two at once: two run archives; one still compiling at the close is saved when it ends
    reset_world();
    {
        ma::Archives a;
        a.start(fake_calls(), (void*)0x1, logf);
        threaded = true;
        { std::lock_guard<std::mutex> g(gate_mutex); gate_closed = true; in_add = 0; }
        auto hs = ask(a, 1, 2);
        {
            std::unique_lock<std::mutex> g(gate_mutex);
            expect(gate_cv.wait_for(g, std::chrono::seconds(10), [] { return in_add == 2; }), "two at once: both are in their add");
            gate_closed = false;
            gate_cv.notify_all();
        }
        join_jobs();
        each_once(hs, 1, "two at once");
        a.close();
        expect(run_files().size() == 2, "two at once: two run archives, each saved");
        balanced("two at once");
    }
    reset_world();
    {
        ma::Archives a;
        a.start(fake_calls(), (void*)0x1, logf);
        threaded = true;
        { std::lock_guard<std::mutex> g(gate_mutex); gate_closed = true; in_add = 0; }
        auto hs = ask(a, 1, 1);
        {
            std::unique_lock<std::mutex> g(gate_mutex);
            gate_cv.wait_for(g, std::chrono::seconds(10), [] { return in_add == 1; });
        }
        a.close();
        expect(logged("0 saves of 1 run archives (0 failed) in " + kKey + "; 1 still compiling at the close") == 1,
               "busy at the close: counted");
        { std::lock_guard<std::mutex> g(gate_mutex); gate_closed = false; gate_cv.notify_all(); }
        join_jobs();
        each_once(hs, 1, "busy at the close");
        expect(run_files().size() == 1, "busy at the close: saved when its compile ends");
        balanced("busy at the close");
    }
@@MAC@@
    if (!failures) std::puts("PASS: RX_VK_METAL_ARCHIVE_DIR: found pipelines are not compiled, new ones are added once and saved; "
                             "every refusal and failure leaves MoltenVK's call, each handler called once, nothing leaked");
    return failures != 0;
}
'''

# The Objective-C binding (macOS only): made-up classes registered with libobjc, no Metal loaded
MAC = r'''
    {
        reset_world();
        std::string dir = mac_dir();
        setenv(ma::kSwitch, dir.c_str(), 1);
        for (int inherited = 0; inherited < 2; inherited++) {
            mac_reset();
            const size_t objects_before = mac_live_objects();
            void* device = mac_device(inherited);
            std::string why;
            void* objc = dlopen(ma::kObjc, RTLD_NOW | RTLD_LOCAL);
            void* cf = dlopen(ma::kCoreFoundation, RTLD_NOW | RTLD_LOCAL);
            expect(ma::mac::load(objc, cf, device, &why), "mac: the runtime's calls are found");
            ma::mac::rt.archive_descriptor = (void*)objc_getClass("FakeArchiveDescriptor");   // (made up: no Metal here)
            ma::Archives first;
            ma::mac::live = &first;
            logs.clear();
            const bool on = first.start(ma::mac::calls(), device, logf);
            if (!on) dump_logs();
            expect(on, inherited ? "mac: on (inherited methods)" : "mac: on (the class's own methods)");
            mac_compute(device, 1);
            mac_render(device, 2);
            mac_wait(2);
            expect(mac_handled[1] == 1 && mac_handled[2] == 1, "mac: each block called once");
            expect(mac_adds == 2 && mac_originals == 0, "mac: added to a run archive, not compiled by the original method");
            first.close();
            for (int i = 0; i < 500 && mac_saved(dir) == 0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const size_t saved = mac_saved(dir);   // (one run archive, or two when both adds ran at once)
            expect(saved == 1 || saved == 2, "mac: the close saves the run archives");
            // the next start (the calls replaced already): both found
            mac_reset_counts();
            ma::Archives next;
            ma::mac::live = &next;
            expect(next.start(ma::mac::calls(), device, logf), "mac: the next start is on");
            mac_compute(device, 1);
            mac_render(device, 2);
            mac_wait(2);
            expect(mac_handled[1] == 1 && mac_handled[2] == 1 && mac_adds == 0 && mac_originals == 0,
                   "mac: the next start finds both in the saved archive");
            // a failing add: the original method makes it, its block called once
            mac_reset_counts();
            mac_fail_add = true;
            mac_compute(device, 3);
            mac_render(device, 4);
            mac_wait(2);
            expect(mac_originals == 2 && mac_handled[3] == 1 && mac_handled[4] == 1, "mac: a failing add goes to the original method");
            mac_fail_add = false;
            next.close();
            expect(mac_live_objects() == objects_before + saved,
                   "mac: every descriptor, archive and pipeline is released but the archives the next start keeps");
            remove_tree(dir);
            mkdir(dir.c_str(), 0700);
        }
        unsetenv(ma::kSwitch);
        rmdir(dir.c_str());
    }
'''

MAC_HELPERS = r'''
#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <CoreFoundation/CoreFoundation.h>
#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>

// made-up Metal classes: a device (with its own methods, or a subclass inheriting them), descriptors, archives, pipelines
static std::mutex mac_m;
static std::map<void*, int> mac_desc_key;            // (descriptor -> pipeline key)
static std::map<void*, void*> mac_desc_archives;     // (descriptor -> its NSArray, retained)
static std::map<void*, std::set<int>> mac_archive;   // (archive -> keys)
static std::map<void*, std::string> mac_url;          // (archive descriptor -> path)
static std::set<void*> mac_objects;
static std::map<int, int> mac_handled;
static int mac_adds, mac_originals;
static bool mac_fail_add;

static id mac_new(const char* cls) {
    id o = ((id (*)(id, SEL))objc_msgSend)(((id (*)(id, SEL))objc_msgSend)((id)objc_getClass(cls), sel_registerName("alloc")),
                                           sel_registerName("init"));
    std::lock_guard<std::mutex> l(mac_m);
    mac_objects.insert(o);
    return o;
}
static void mac_dealloc(id self, SEL) {
    {
        std::lock_guard<std::mutex> l(mac_m);
        mac_objects.erase(self);
        mac_desc_key.erase(self);
        mac_archive.erase(self);
        mac_url.erase(self);
        auto it = mac_desc_archives.find(self);
        if (it != mac_desc_archives.end()) { if (it->second) CFRelease(it->second); mac_desc_archives.erase(it); }
    }
    struct objc_super s = {self, class_getSuperclass(object_getClass(self))};
    ((void (*)(struct objc_super*, SEL))objc_msgSendSuper)(&s, sel_registerName("dealloc"));
}
static id desc_copy(id self, SEL) {
    id d = mac_new(object_getClassName(self));
    std::lock_guard<std::mutex> l(mac_m);
    mac_desc_key[d] = mac_desc_key[self];
    void* a = mac_desc_archives[self];
    mac_desc_archives[d] = a ? (void*)CFRetain(a) : nullptr;
    return d;
}
static id desc_archives(id self, SEL) { std::lock_guard<std::mutex> l(mac_m); return (id)mac_desc_archives[self]; }
static void desc_set_archives(id self, SEL, id array) {
    std::lock_guard<std::mutex> l(mac_m);
    void*& slot = mac_desc_archives[self];
    if (slot) CFRelease(slot);
    slot = array ? (void*)CFArrayCreateCopy(nullptr, (CFArrayRef)array) : nullptr;
}
static void archive_desc_set_url(id self, SEL, id url) {
    char path[1024] = {};
    CFURLGetFileSystemRepresentation((CFURLRef)url, true, (UInt8*)path, sizeof path);
    std::lock_guard<std::mutex> l(mac_m);
    mac_url[self] = path;
}
static id device_new_archive(id, SEL, id d, id* error) {
    std::string path;
    {
        std::lock_guard<std::mutex> l(mac_m);
        auto it = mac_url.find(d);
        if (it != mac_url.end()) path = it->second;
    }
    std::set<int> keys;
    if (!path.empty()) {
        FILE* f = std::fopen(path.c_str(), "r");
        if (!f) { if (error) *error = nil; return nil; }
        int k;
        while (std::fscanf(f, "%d,", &k) == 1) keys.insert(k);
        std::fclose(f);
    }
    id a = mac_new("FakeArchive");
    std::lock_guard<std::mutex> l(mac_m);
    mac_archive[a] = keys;
    return a;
}
static BOOL archive_add(id self, SEL, id desc, id* error) {
    if (error) *error = nil;
    std::lock_guard<std::mutex> l(mac_m);
    mac_adds++;
    if (mac_fail_add) return NO;
    mac_archive[self].insert(mac_desc_key[desc]);
    return YES;
}
static BOOL archive_serialize(id self, SEL, id url, id* error) {
    if (error) *error = nil;
    char path[1024] = {};
    CFURLGetFileSystemRepresentation((CFURLRef)url, true, (UInt8*)path, sizeof path);
    std::lock_guard<std::mutex> l(mac_m);
    FILE* f = std::fopen(path, "w");
    if (!f) return NO;
    for (int k : mac_archive[self]) std::fprintf(f, "%d,", k);
    std::fclose(f);
    return YES;
}
static id device_make(id, SEL, id desc, unsigned long options, id* reflection, id* error) {
    if (reflection) *reflection = nil;
    if (error) *error = nil;
    expect((options & 4) != 0, "mac: made from the archives only with FailOnBinaryArchiveMiss");
    int key;
    CFArrayRef list;
    {
        std::lock_guard<std::mutex> l(mac_m);
        key = mac_desc_key[desc];
        list = (CFArrayRef)mac_desc_archives[desc];
    }
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        void* a = (void*)CFArrayGetValueAtIndex(list, i);
        bool has;
        {
            std::lock_guard<std::mutex> l(mac_m);
            has = mac_archive[a].count(key) > 0;
        }
        if (has) {
            id p = mac_new("FakePipeline");
            std::lock_guard<std::mutex> l(mac_m);
            mac_desc_key[p] = key;
            return p;
        }
    }
    return nil;
}
static void device_compute_async(id, SEL, id desc, unsigned long, void (^handler)(id, id, id)) {
    id p = mac_new("FakePipeline");
    {
        std::lock_guard<std::mutex> l(mac_m);
        mac_originals++;
        mac_desc_key[p] = mac_desc_key[desc];
    }
    handler(p, nil, nil);
    ((void (*)(id, SEL))objc_msgSend)(p, sel_registerName("release"));
}
static void device_render_async(id, SEL, id desc, void (^handler)(id, id)) {
    id p = mac_new("FakePipeline");
    {
        std::lock_guard<std::mutex> l(mac_m);
        mac_originals++;
        mac_desc_key[p] = mac_desc_key[desc];
    }
    handler(p, nil);
    ((void (*)(id, SEL))objc_msgSend)(p, sel_registerName("release"));
}
static id device_name(id, SEL) { return (id)CFSTR("Fake GPU"); }

static Class mac_class(const char* name, Class super) {
    Class c = objc_allocateClassPair(super, name, 0);
    class_addMethod(c, sel_registerName("dealloc"), (IMP)mac_dealloc, "v@:");
    return c;
}
static void mac_classes() {
    static bool done = false;
    if (done) return;
    done = true;
    Class root = objc_getClass("NSObject");
    Class desc = mac_class("FakeDescriptor", root);
    class_addMethod(desc, sel_registerName("copy"), (IMP)desc_copy, "@@:");
    class_addMethod(desc, sel_registerName("binaryArchives"), (IMP)desc_archives, "@@:");
    class_addMethod(desc, sel_registerName("setBinaryArchives:"), (IMP)desc_set_archives, "v@:@");
    objc_registerClassPair(desc);
    Class ad = mac_class("FakeArchiveDescriptor", root);
    class_addMethod(ad, sel_registerName("setUrl:"), (IMP)archive_desc_set_url, "v@:@");
    objc_registerClassPair(ad);
    Class ar = mac_class("FakeArchive", root);
    class_addMethod(ar, sel_registerName("addComputePipelineFunctionsWithDescriptor:error:"), (IMP)archive_add, "B@:@^@");
    class_addMethod(ar, sel_registerName("addRenderPipelineFunctionsWithDescriptor:error:"), (IMP)archive_add, "B@:@^@");
    class_addMethod(ar, sel_registerName("serializeToURL:error:"), (IMP)archive_serialize, "B@:@^@");
    objc_registerClassPair(ar);
    objc_registerClassPair(mac_class("FakePipeline", root));
    for (int inherited = 0; inherited < 2; inherited++) {
        Class dev = mac_class(inherited ? "FakeDeviceBase" : "FakeDevice", root);
        class_addMethod(dev, sel_registerName("newComputePipelineStateWithDescriptor:options:completionHandler:"),
                        (IMP)device_compute_async, "v@:@Q@?");
        class_addMethod(dev, sel_registerName("newRenderPipelineStateWithDescriptor:completionHandler:"), (IMP)device_render_async,
                        "v@:@@?");
        class_addMethod(dev, sel_registerName("newComputePipelineStateWithDescriptor:options:reflection:error:"), (IMP)device_make,
                        "@@:@Q^@^@");
        class_addMethod(dev, sel_registerName("newRenderPipelineStateWithDescriptor:options:reflection:error:"), (IMP)device_make,
                        "@@:@Q^@^@");
        class_addMethod(dev, sel_registerName("newBinaryArchiveWithDescriptor:error:"), (IMP)device_new_archive, "@@:@^@");
        class_addMethod(dev, sel_registerName("name"), (IMP)device_name, "@@:");
        objc_registerClassPair(dev);
        if (inherited) objc_registerClassPair(mac_class("FakeDevice2", dev));
    }
}
static void* mac_device(int inherited) {
    mac_classes();
    static void* devices[2] = {};
    if (!devices[inherited]) {
        devices[inherited] = mac_new(inherited ? "FakeDevice2" : "FakeDevice");
        std::lock_guard<std::mutex> l(mac_m);
        mac_objects.erase(devices[inherited]);   // (kept, like Metal's device)
    }
    return devices[inherited];
}
static void mac_reset_counts() {
    std::lock_guard<std::mutex> l(mac_m);
    mac_handled.clear();
    mac_adds = mac_originals = 0;
}
static void mac_reset() { mac_reset_counts(); mac_fail_add = false; }
static void mac_call(void* device, int key, bool compute) {
    id d = mac_new("FakeDescriptor");
    {
        std::lock_guard<std::mutex> l(mac_m);
        mac_desc_key[d] = key;
    }
    if (compute) {
        void (^h)(id, id, id) = ^(id p, id, id err) {
            std::lock_guard<std::mutex> l(mac_m);
            expect(p && !err && mac_desc_key[p] == key, "mac: the compute block gets its pipeline and no error");
            mac_handled[key]++;
        };
        ((void (*)(id, SEL, id, unsigned long, id))objc_msgSend)((id)device,
            sel_registerName("newComputePipelineStateWithDescriptor:options:completionHandler:"), d, 0, (id)(void*)h);
    } else {
        void (^h)(id, id) = ^(id p, id err) {
            std::lock_guard<std::mutex> l(mac_m);
            expect(p && !err && mac_desc_key[p] == key, "mac: the render block gets its pipeline and no error");
            mac_handled[key]++;
        };
        ((void (*)(id, SEL, id, id))objc_msgSend)((id)device, sel_registerName("newRenderPipelineStateWithDescriptor:completionHandler:"),
                                                  d, (id)(void*)h);
    }
    ((void (*)(id, SEL))objc_msgSend)(d, sel_registerName("release"));   // (MoltenVK lets its descriptor go at once)
}
static void mac_compute(void* device, int key) { mac_call(device, key, true); }
static void mac_render(void* device, int key) { mac_call(device, key, false); }
static void mac_wait(int n) {
    for (int i = 0; i < 1000; i++) {
        {
            std::lock_guard<std::mutex> l(mac_m);
            int done = 0;
            for (auto& h : mac_handled) done += h.second;
            if (done >= n) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));   // (the jobs' releases after the blocks)
}
static size_t mac_live_objects() { std::lock_guard<std::mutex> l(mac_m); return mac_objects.size(); }
// (the run archives saved under <dir>/<build>-<GPU>/)
static size_t mac_saved(const std::string& dir) {
    size_t n = 0;
    if (DIR* top = opendir(dir.c_str())) {
        while (dirent* e = readdir(top)) {
            if (e->d_name[0] == '.') continue;
            if (DIR* sub = opendir((dir + "/" + e->d_name).c_str())) {
                while (dirent* f = readdir(sub)) {
                    const std::string name = f->d_name;
                    n += name.size() > 9 && name.compare(name.size() - 9, 9, ".metallib") == 0;
                }
                closedir(sub);
            }
        }
        closedir(top);
    }
    return n;
}
static std::string mac_dir() {
    char t[] = "/private/tmp/metal-archive-XXXXXX";
    return mkdtemp(t);
}
static void remove_tree(const std::string& dir) {
    nftw(dir.c_str(), [](const char* p, const struct stat*, int, struct FTW*) { return ::remove(p); }, 16, FTW_DEPTH | FTW_PHYS);
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, default=ROOT)
    ap.add_argument("--cxx", default="clang++")
    args = ap.parse_args()
    root = args.source.resolve()
    failures = check_source(root)
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    darwin = sys.platform == "darwin"
    fixture = FIXTURE.replace("@@MAC@@", MAC if darwin else "")
    if darwin:
        fixture = fixture.replace("@@MAC_HELPERS@@", MAC_HELPERS)
    else:
        fixture = fixture.replace("@@MAC_HELPERS@@", "")
    with tempfile.TemporaryDirectory(prefix="metal-archive-") as folder:
        tmp = Path(folder)
        src, exe = tmp / "fixture.cpp", tmp / "fixture"
        src.write_text(fixture, encoding="utf-8")
        command = [args.cxx, "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                   "-Wno-missing-field-initializers", "-I" + str(root / "gpu/vk"), str(src), "-o", str(exe)]
        if sys.platform != "win32":
            command.append("-pthread")
        if darwin:
            command += ["-mmacosx-version-min=14.4", "-fblocks", "-lobjc", "-framework", "CoreFoundation", "-framework", "Foundation"]
        r = subprocess.run(command, capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture did not build")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr, end="")
            raise SystemExit("FAIL: the fixture reported failures")
    print("ok: source: macOS only, begun after create_device and the Metal cache check, closed after the pipeline cache's save, "
          "the docs row" + ("; the Objective-C binding against made-up classes" if darwin else ""))


if __name__ == "__main__":
    main()
