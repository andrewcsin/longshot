// (longshot) macOS: Metal's shader cache in a folder the caller chooses (RX_VK_METAL_CACHE_DIR), apart from Vulkan so that
// tests/test_metal_cache_dir.py can run it with made-up Metal and CoreFoundation calls.
//
// MoltenVK compiles every pipeline with Metal, and Metal keeps what it compiled in a file cache of its own: by default
// confstr(_CS_DARWIN_USER_CACHE_DIR)[/<bundle id>]/com.apple.metal, under /var/folders. A sandbox that keeps the game's
// files in one folder (tools/ls-run.py) denies that folder, so every start compiled all of its pipelines again, and more
// slowly: on an M4 Max (macOS 26.7.1 25G241, MoltenVK 1.4.2) a synthetic compute pipeline took about 400 ms with the cache
// denied and 213 ms with a writable empty folder, and 2.6 ms in a second process once the folder held it.
//
// Metal.framework exports MTLSetShaderCachePath(NSString *) and MTLGetShaderCachePath() (SPI: the SDK's Metal.tbd lists
// them, WebKit's MetalSPI.h declares the first; no public header). Metal takes the folder exactly as given for its
// function, library and front-end caches, creates only one level below it, and fixes it the first time it needs it, by
// the time the device is made: a later call is silently ignored. So ask() runs before the Vulkan library is loaded, and
// check() says after the device is made whether Metal took it. Everything is looked up with dlopen/dlsym and the
// NSString is a CFString (toll-free bridged): no link to Metal or CoreFoundation, no Objective-C. Anything missing or
// refused is logged and the start goes on as without the switch; unset, nothing is loaded, called or logged.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#if defined(__APPLE__)
#include <cstdlib>
#include <dlfcn.h>
#include <sys/stat.h>
#endif

namespace metal_cache {

constexpr const char* kSwitch = "RX_VK_METAL_CACHE_DIR";
constexpr const char* kMetal = "/System/Library/Frameworks/Metal.framework/Metal";
constexpr const char* kCoreFoundation = "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation";
constexpr size_t kMaxPath = 1023;          // (Metal's own limit: a folder of 1024 bytes with its terminator)
constexpr uint32_t kUtf8 = 0x08000100u;    // (kCFStringEncodingUTF8)

using Log = void (*)(const char* fmt, ...);
// (the C signatures, with CFStringRef/CFAllocatorRef as pointers: MTLSetShaderCachePath(NSString*), MTLGetShaderCachePath(),
// CFStringCreateWithFileSystemRepresentation, CFStringGetCString (Boolean, CFIndex, CFStringEncoding), CFRelease)
using SetPath = void (*)(const void* path);
using GetPath = const void* (*)();
using MakeString = const void* (*)(const void* allocator, const char* path);
using StringText = unsigned char (*)(const void* string, char* buffer, long size, uint32_t encoding);
using Release = void (*)(const void* object);

// The process's calls, made up by the test
struct Calls {
    const char* (*env)(const char* name);
    bool (*is_dir)(const char* path);
    void* (*open)(const char* path);                    // (dlopen; never closed: Metal stays loaded for MoltenVK)
    void* (*symbol)(void* library, const char* name);   // (dlsym)
};

// What ask() did, for check()
struct Asked {
    bool asked = false;
    std::string dir;
    GetPath get = nullptr;
    StringText text = nullptr;
};

// Before the Vulkan library is loaded: asks Metal for the switch's folder
inline Asked ask(const Calls& c, Log log) {
    Asked a;
    const char* dir = c.env(kSwitch);
    if (!dir || !*dir) return a;   // (unset or empty: nothing is loaded, called or logged, as without the switch)
    const char* why = nullptr;
    if (dir[0] != '/' || std::strlen(dir) > kMaxPath) why = "is not an absolute path of at most 1023 bytes";
    else if (!c.is_dir(dir)) why = "is not an existing folder (whoever sets the switch makes it)";
    void* metal = nullptr;
    void* cf = nullptr;
    SetPath set = nullptr;
    GetPath get = nullptr;
    MakeString make = nullptr;
    StringText text = nullptr;
    Release release = nullptr;
    if (!why) {
        metal = c.open(kMetal);
        cf = metal ? c.open(kCoreFoundation) : nullptr;
        if (!metal || !cf) why = metal ? "cannot load CoreFoundation" : "cannot load Metal";
    }
    if (!why) {
        set = reinterpret_cast<SetPath>(c.symbol(metal, "MTLSetShaderCachePath"));
        get = reinterpret_cast<GetPath>(c.symbol(metal, "MTLGetShaderCachePath"));
        make = reinterpret_cast<MakeString>(c.symbol(cf, "CFStringCreateWithFileSystemRepresentation"));
        text = reinterpret_cast<StringText>(c.symbol(cf, "CFStringGetCString"));
        release = reinterpret_cast<Release>(c.symbol(cf, "CFRelease"));
        if (!set || !get) why = "this macOS's Metal has no MTLSetShaderCachePath or MTLGetShaderCachePath";
        else if (!make || !text || !release) why = "this macOS's CoreFoundation lacks a string call";
    }
    const void* path = why ? nullptr : make(nullptr, dir);
    if (!why && !path) why = "cannot be made a CFString";
    if (why) {
        log("vk: %s NOT applied: %s %s; Metal's shader cache stays where Metal puts it", kSwitch, dir, why);
        return a;
    }
    set(path);   // (Metal copies the bytes)
    release(path);
    log("vk: Metal shader cache: asked for %s (%s, before the Vulkan library is loaded)", dir, kSwitch);
    a.asked = true, a.dir = dir, a.get = get, a.text = text;
    return a;
}

// After the device is made (Metal has fixed its folder by then): says whether Metal took the switch's folder
inline bool check(const Asked& a, Log log) {
    if (!a.asked) return false;
    const void* s = a.get();   // (Metal's own string: not released)
    char used[kMaxPath + 2] = {};
    const bool got = s && a.text(s, used, (long)sizeof used, kUtf8);
    if (got && a.dir == used) {
        log("vk: Metal shader cache: %s (MTLGetShaderCachePath, as %s asked)", used, kSwitch);
        return true;
    }
    log("vk: %s NOT applied: Metal's shader cache is %s, not %s (Metal chose its folder before the switch was applied): this "
        "start compiles without it",
        kSwitch, got ? used : "(none)", a.dir.c_str());
    return false;
}

#if defined(__APPLE__)
inline Calls system() {
    return Calls{
        [](const char* name) -> const char* { return std::getenv(name); },
        [](const char* path) { struct stat st; return stat(path, &st) == 0 && S_ISDIR(st.st_mode); },
        [](const char* path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); },
        [](void* library, const char* name) { return dlsym(library, name); },
    };
}
#endif

} // namespace metal_cache
