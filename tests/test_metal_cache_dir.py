"""macOS: Metal's shader cache in the folder RX_VK_METAL_CACHE_DIR names (gpu/vk/metal_cache.h), without a GPU, Metal or game.

The renderer's own load_global() (gpu/vk/vk_main.cpp, its macOS branch) and the real metal_cache.h are compiled against
made-up Metal and CoreFoundation calls and a made-up host library loader, on any OS. Checked:
- the folder is handed to MTLSetShaderCachePath before the Vulkan library is loaded (Metal fixes its folder on first use),
  with a CFString that is released, and the check after the device says whether Metal took it;
- unset or empty: nothing is looked at, loaded, called or logged, and the library is loaded as before;
- a relative or too long path, a folder that does not exist, Metal or CoreFoundation not loading, each missing symbol, and a
  folder Metal had already chosen are each logged as NOT applied, and the library is loaded as before;
- the source: the header is included and both calls are made on macOS only (the other platforms' text has none of it),
  the check comes after create_device, and docs/development.md has the switch's row.

    python -I -B tests/test_metal_cache_dir.py --cxx clang++ --headers <Vulkan-Headers/include> [--source <tree>]

--source <tree> runs it on another checkout: on one from before the switch it fails.
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys
import tempfile

RUN_ALL_ARGS = ["--cxx", "{cxx}", "--headers", "{vulkan_headers}"]
ROOT = Path(__file__).resolve().parents[1]
CALL = "metal_cache_asked = metal_cache::ask(metal_cache::system(), mkwvk::logf);"
CHECK = "metal_cache::check(vkx::metal_cache_asked, mkwvk::logf);"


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
    main = (root / "gpu/vk/vk_main.cpp").read_text(encoding="utf-8")
    failures = []
    if not (root / "gpu/vk/metal_cache.h").is_file():
        failures.append("gpu/vk/metal_cache.h is missing")
    apple = select(main, True)
    if '#include "metal_cache.h"' not in apple:
        failures.append("vk_main.cpp does not include metal_cache.h on macOS")
    if any("metal_cache" in select(main, False, windows) for windows in (False, True)):
        failures.append("the Windows or Linux text of vk_main.cpp mentions metal_cache: it must be macOS only")
    load = select(block(main, "bool load_global()"), True)
    if CALL not in load:
        failures.append("load_global's macOS branch does not call: " + CALL)
    elif load.index(CALL) > load.index("mkwvk::host->vulkan_library()"):
        failures.append("load_global asks Metal after the Vulkan library is loaded")
    init = block(main, "const MkwVkRenderer* mkwvk_init(")
    init_apple = select(init, True)
    if CHECK not in init_apple:
        failures.append("mkwvk_init does not call on macOS: " + CHECK)
    elif not init_apple.index("if (!create_device())") < init_apple.index(CHECK):
        failures.append("mkwvk_init checks Metal's folder before the device is made")
    if "metal_cache" in select(init, False):
        failures.append("mkwvk_init's non-macOS text mentions metal_cache")
    docs = (root / "docs/development.md").read_text(encoding="utf-8")
    if not re.search(r"^\| `RX_VK_METAL_CACHE_DIR=<folder>` \| macOS only", docs, re.M):
        failures.append("docs/development.md has no RX_VK_METAL_CACHE_DIR row")
    return failures, main


FIXTURE = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "metal_cache.h"

static int failures;
static void expect(bool ok, const char* why) { if (!ok) { std::printf("FAIL: %s\n", why); failures++; } }

// ---- the made-up process ----
static std::vector<std::string> events, logs;
static std::map<std::string, std::string> env;
static std::set<std::string> dirs, missing;
static bool metal_loads = true, cf_loads = true, metal_locked = false;
static std::string metal_folder;   // (what Metal uses; empty: none)
static int strings_made, strings_released;
struct FakeString { std::string text; };
static FakeString metal_string;

static void fake_set(const void* s) {
    const std::string text = static_cast<const FakeString*>(s)->text;
    events.push_back("set:" + text);
    if (!metal_locked) metal_folder = text;   // (Metal ignores a call once it has chosen its folder)
}
static const void* fake_get() {
    events.emplace_back("get");
    if (metal_folder.empty()) return nullptr;
    metal_string.text = metal_folder;
    return &metal_string;
}
static const void* fake_make(const void* allocator, const char* path) {
    events.emplace_back("make");
    expect(allocator == nullptr, "the string is made with the default allocator");
    strings_made++;
    return new FakeString{path};
}
static unsigned char fake_text(const void* s, char* buffer, long size, uint32_t encoding) {
    const std::string& text = static_cast<const FakeString*>(s)->text;
    if (encoding != 0x08000100u || (long)text.size() + 1 > size) return 0;
    std::memcpy(buffer, text.c_str(), text.size() + 1);
    return 1;
}
static void fake_release(const void* s) {
    events.emplace_back("release");
    strings_released++;
    delete static_cast<const FakeString*>(s);
}
static int metal_token, cf_token;
static const char* fake_env(const char* name) {
    auto it = env.find(name);
    return it == env.end() ? nullptr : it->second.c_str();
}
static bool fake_is_dir(const char* path) { events.push_back(std::string("is_dir:") + path); return dirs.count(path) != 0; }
static void* fake_open(const char* path) {
    events.push_back(std::string("open:") + path);
    if (!std::strcmp(path, metal_cache::kMetal)) return metal_loads ? &metal_token : nullptr;
    if (!std::strcmp(path, metal_cache::kCoreFoundation)) return cf_loads ? &cf_token : nullptr;
    return nullptr;
}
static void* fake_symbol(void* library, const char* name) {
    events.push_back(std::string("symbol:") + name);
    if (missing.count(name)) return nullptr;
    struct S { const char* name; void* library; void* fn; };
    const S known[] = {{"MTLSetShaderCachePath", &metal_token, (void*)fake_set}, {"MTLGetShaderCachePath", &metal_token, (void*)fake_get},
                       {"CFStringCreateWithFileSystemRepresentation", &cf_token, (void*)fake_make},
                       {"CFStringGetCString", &cf_token, (void*)fake_text}, {"CFRelease", &cf_token, (void*)fake_release}};
    for (const S& s : known)
        if (!std::strcmp(s.name, name)) return s.library == library ? s.fn : nullptr;
    return nullptr;
}
static metal_cache::Calls fake_calls() { return metal_cache::Calls{fake_env, fake_is_dir, fake_open, fake_symbol}; }

// ---- what load_global uses besides ----
using HMODULE = void*;
namespace mkwvk {
static void logf(const char* fmt, ...) {
    char b[2048]; va_list a; va_start(a, fmt); std::vsnprintf(b, sizeof b, fmt, a); va_end(a); logs.emplace_back(b);
}
static bool library_loads = true;
static int library_token;
static void* vulkan_library() { events.emplace_back("load"); return library_loads ? &library_token : nullptr; }
static struct { void* (*vulkan_library)(); } host_data{vulkan_library}, *host = &host_data;
}  // namespace mkwvk
static VkResult VKAPI_PTR fake_create(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance*) { return VK_SUCCESS; }
static VkResult VKAPI_PTR fake_enumerate(const char*, uint32_t* n, VkExtensionProperties*) { *n = 0; return VK_SUCCESS; }
static VkResult VKAPI_PTR fake_version(uint32_t* v) { *v = VK_API_VERSION_1_3; return VK_SUCCESS; }
static PFN_vkVoidFunction VKAPI_PTR fake_gipa(VkInstance, const char* name) {
    if (!std::strcmp(name, "vkCreateInstance")) return (PFN_vkVoidFunction)fake_create;
    if (!std::strcmp(name, "vkEnumerateInstanceExtensionProperties")) return (PFN_vkVoidFunction)fake_enumerate;
    if (!std::strcmp(name, "vkEnumerateInstanceVersion")) return (PFN_vkVoidFunction)fake_version;
    return nullptr;
}
static void* GetProcAddress(HMODULE, const char* name) {
    events.push_back(std::string("proc:") + name);
    return !std::strcmp(name, "vkGetInstanceProcAddr") ? (void*)fake_gipa : nullptr;
}
#define VKX_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceVersion)
namespace vkx {
#define VKX_DEFINE(f) static PFN_##f f;
VKX_GLOBAL(VKX_DEFINE)
#undef VKX_DEFINE
static PFN_vkGetInstanceProcAddr get_instance_proc;
static metal_cache::Asked metal_cache_asked;
@@LOAD_GLOBAL@@
}  // namespace vkx

// ---- the cases ----
static const std::string kDir = "/runs/r1/cache/metal";
static void reset() {
    events.clear(), logs.clear(), env.clear(), dirs.clear(), missing.clear();
    metal_loads = cf_loads = mkwvk::library_loads = true, metal_locked = false, metal_folder.clear();
    strings_made = strings_released = 0;
    vkx::metal_cache_asked = metal_cache::Asked{};
}
static long at(const std::string& event) {
    auto it = std::find(events.begin(), events.end(), event);
    return it == events.end() ? -1 : (long)(it - events.begin());
}
static bool any(const char* prefix) {
    return std::any_of(events.begin(), events.end(), [&](const std::string& e) { return e.rfind(prefix, 0) == 0; });
}
static bool logged(const std::string& text) { return std::find(logs.begin(), logs.end(), text) != logs.end(); }
static bool logged_prefix(const std::string& text) {
    return std::any_of(logs.begin(), logs.end(), [&](const std::string& l) { return l.rfind(text, 0) == 0; });
}
static const std::string kNot = "vk: RX_VK_METAL_CACHE_DIR NOT applied: ";
static const std::string kStays = "; Metal's shader cache stays where Metal puts it";

static void untouched(const char* what) {   // (as without the switch: the library loaded, nothing of Metal's touched)
    char why[256];
    std::snprintf(why, sizeof why, "%s: the Vulkan library is loaded as before", what);
    expect(vkx::vkCreateInstance != nullptr && at("load") >= 0, why);
    std::snprintf(why, sizeof why, "%s: MTLSetShaderCachePath is not called", what);
    expect(!any("set:"), why);
    std::snprintf(why, sizeof why, "%s: every string made is released", what);
    expect(strings_made == strings_released, why);
    std::snprintf(why, sizeof why, "%s: the check after the device does nothing", what);
    const size_t before = logs.size();
    expect(!metal_cache::check(vkx::metal_cache_asked, mkwvk::logf) && logs.size() == before && !any("get"), why);
}

static void refused(const char* what, const std::string& reason, bool loaded) {
    char why[256];
    std::snprintf(why, sizeof why, "%s: logged as NOT applied, once", what);
    const bool ok = logs.size() == 1 && logs[0] == kNot + reason + kStays;
    if (!ok) for (const std::string& l : logs) std::printf("  log: %s\n", l.c_str());
    expect(ok, why);
    std::snprintf(why, sizeof why, "%s: load_global's result is as without the switch", what);
    expect(loaded, why);
}

int main() {
    // unset, then empty: nothing at all
    for (const char* value : {static_cast<const char*>(nullptr), ""}) {
        reset();
        if (value) env["RX_VK_METAL_CACHE_DIR"] = value;
        const bool loaded = vkx::load_global();
        expect(loaded, value ? "empty: load_global succeeds" : "unset: load_global succeeds");
        expect(!any("is_dir:") && !any("open:") && !any("symbol:") && !any("make") && logs.empty(),
               value ? "empty: nothing is looked at, loaded or logged" : "unset: nothing is looked at, loaded or logged");
        expect(events.size() >= 2 && events[0] == "load" && events[1] == "proc:vkGetInstanceProcAddr",
               "unset/empty: the events are the library's alone, as before");
        untouched(value ? "empty" : "unset");
    }

    // set, an existing folder, Metal takes it
    reset();
    env["RX_VK_METAL_CACHE_DIR"] = kDir;
    dirs.insert(kDir);
    expect(vkx::load_global(), "set: load_global succeeds");
    expect(at("set:" + kDir) >= 0, "set: MTLSetShaderCachePath gets the folder");
    expect(at("set:" + kDir) < at("load"), "set: MTLSetShaderCachePath is called before the Vulkan library is loaded");
    expect(at("open:" + std::string(metal_cache::kMetal)) >= 0 && at("open:" + std::string(metal_cache::kMetal)) < at("load"),
           "set: Metal is opened before the library");
    expect(at("make") < at("set:" + kDir) && at("set:" + kDir) < at("release") && at("release") < at("load"),
           "set: the CFString is made, handed over, released, then the library is loaded");
    expect(strings_made == 1 && strings_released == 1, "set: one string, released");
    expect(logs.size() == 1 && logs[0] == "vk: Metal shader cache: asked for " + kDir +
                                              " (RX_VK_METAL_CACHE_DIR, before the Vulkan library is loaded)",
           "set: the ask is logged");
    expect(metal_cache::check(vkx::metal_cache_asked, mkwvk::logf), "set: the check after the device finds Metal took it");
    expect(logged("vk: Metal shader cache: " + kDir + " (MTLGetShaderCachePath, as RX_VK_METAL_CACHE_DIR asked)"),
           "set: the check logs the folder in use");
    expect(strings_released == 1, "set: Metal's own string is not released");

    // refused before Metal is touched
    struct Before { const char* what; std::string value; bool exists; std::string reason; };
    const std::string long_dir = "/" + std::string(1023, 'd');
    const Before before[] = {
        {"relative", "cache/metal", true, "cache/metal is not an absolute path of at most 1023 bytes"},
        {"too long", long_dir, true, long_dir + " is not an absolute path of at most 1023 bytes"},
        {"no folder", kDir, false, kDir + " is not an existing folder (whoever sets the switch makes it)"},
    };
    for (const Before& b : before) {
        reset();
        env["RX_VK_METAL_CACHE_DIR"] = b.value;
        if (b.exists) dirs.insert(b.value);
        const bool loaded = vkx::load_global();
        refused(b.what, b.reason, loaded);
        expect(!any("open:") && !any("symbol:"), "refused before Metal: nothing is loaded");
        untouched(b.what);
    }
    reset();   // (1023 bytes is Metal's limit, and allowed)
    const std::string longest = "/" + std::string(1022, 'd');
    env["RX_VK_METAL_CACHE_DIR"] = longest;
    dirs.insert(longest);
    vkx::load_global();
    expect(at("set:" + longest) >= 0 && at("set:" + longest) < at("load"), "1023 bytes: asked before the library");

    // Metal or CoreFoundation not loading, a symbol missing
    struct Lib { const char* what; bool metal, cf; const char* gone; std::string reason; };
    const Lib libs[] = {
        {"Metal does not load", false, true, nullptr, kDir + " cannot load Metal"},
        {"CoreFoundation does not load", true, false, nullptr, kDir + " cannot load CoreFoundation"},
        {"no MTLSetShaderCachePath", true, true, "MTLSetShaderCachePath", kDir + " this macOS's Metal has no MTLSetShaderCachePath or MTLGetShaderCachePath"},
        {"no MTLGetShaderCachePath", true, true, "MTLGetShaderCachePath", kDir + " this macOS's Metal has no MTLSetShaderCachePath or MTLGetShaderCachePath"},
        {"no CFStringCreateWithFileSystemRepresentation", true, true, "CFStringCreateWithFileSystemRepresentation", kDir + " this macOS's CoreFoundation lacks a string call"},
        {"no CFStringGetCString", true, true, "CFStringGetCString", kDir + " this macOS's CoreFoundation lacks a string call"},
        {"no CFRelease", true, true, "CFRelease", kDir + " this macOS's CoreFoundation lacks a string call"},
    };
    for (const Lib& l : libs) {
        reset();
        env["RX_VK_METAL_CACHE_DIR"] = kDir;
        dirs.insert(kDir);
        metal_loads = l.metal, cf_loads = l.cf;
        if (l.gone) missing.insert(l.gone);
        const bool loaded = vkx::load_global();
        refused(l.what, l.reason, loaded);
        untouched(l.what);
    }

    // Metal had chosen its folder already: the call is ignored, and the check after the device says so
    for (const char* chosen : {"/var/folders/xx/yy/C/com.apple.metal", ""}) {
        reset();
        env["RX_VK_METAL_CACHE_DIR"] = kDir;
        dirs.insert(kDir);
        metal_locked = true, metal_folder = chosen;
        expect(vkx::load_global(), "already chosen: load_global succeeds");
        expect(at("set:" + kDir) >= 0 && at("set:" + kDir) < at("load"), "already chosen: still asked before the library");
        logs.clear();
        expect(!metal_cache::check(vkx::metal_cache_asked, mkwvk::logf), "already chosen: the check reports the mismatch");
        const std::string used = *chosen ? chosen : "(none)";
        const std::string want = kNot + "Metal's shader cache is " + used + ", not " + kDir +
                                 " (Metal chose its folder before the switch was applied): this start compiles without it";
        if (!(logs.size() == 1 && logs[0] == want)) for (const std::string& l : logs) std::printf("  log: %s\n", l.c_str());
        expect(logs.size() == 1 && logs[0] == want, "already chosen: logged as NOT applied with the folder Metal uses");
        expect(strings_made == strings_released, "already chosen: every string made is released");
    }

    // the library itself failing is as before: asked first, then load_global fails
    reset();
    env["RX_VK_METAL_CACHE_DIR"] = kDir;
    dirs.insert(kDir);
    mkwvk::library_loads = false;
    expect(!vkx::load_global(), "no Vulkan library: load_global fails as before");
    expect(at("set:" + kDir) >= 0 && at("set:" + kDir) < at("load"), "no Vulkan library: Metal was asked before the attempt");

    if (!failures) std::puts("PASS: RX_VK_METAL_CACHE_DIR: asked before the Vulkan library, checked after the device; unset, "
                             "refused, missing and mismatched cases each leave the start as without it");
    return failures != 0;
}
'''


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--source", type=Path, default=ROOT)
    ap.add_argument("--cxx", default="clang++")
    ap.add_argument("--headers", type=Path, required=True)
    args = ap.parse_args()
    root = args.source.resolve()
    failures, main_text = check_source(root)
    if failures:
        raise SystemExit("FAIL:\n  " + "\n  ".join(failures))
    load = select(block(main_text, "bool load_global()"), True).replace("metal_cache::system()", "fake_calls()")
    with tempfile.TemporaryDirectory(prefix="metal-cache-dir-") as folder:
        tmp = Path(folder)
        src, exe = tmp / "fixture.cpp", tmp / "fixture"
        src.write_text(FIXTURE.replace("@@LOAD_GLOBAL@@", load), encoding="utf-8")
        command = [args.cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
                   "-Wno-missing-field-initializers", "-I" + str(args.headers), "-I" + str(root / "gpu/vk"), str(src), "-o", str(exe)]
        if sys.platform == "darwin":
            command.append("-mmacosx-version-min=14.4")
        r = subprocess.run(command, capture_output=True, text=True, timeout=300)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit("FAIL: the fixture did not build")
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        print(r.stdout, end="")
        if r.returncode:
            raise SystemExit("FAIL: the fixture reported failures")
    print("ok: source: macOS only, the check after create_device, the docs row")


if __name__ == "__main__":
    main()
