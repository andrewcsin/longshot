// Fixture of tests/test_registration_host_copies.py: gpu/vk/vk_bank.cpp's descriptor_ok, cut from the source, over the guest
// window and a render arena mapped at their real addresses, and a process whose other memory VirtualQuery tells from a
// table. No pointer is read: the cases ask whether a registration would be copied from it.
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include "render_arena.h"

/* CONSTANTS */

// ---- the host: the guest window, and the arena (host/rx_backend.c keeps its early registrations there)
static uint8_t* guest_base() { return (uint8_t*)(uintptr_t)A64_HOST_BASE; }
static uint64_t guest_size() { return HOS_GUEST_SPACE; }
static const struct Host {
    uint8_t* (*guest_base)();
    uint64_t (*guest_size)();
} host_table{guest_base, guest_size}, *host = &host_table;
static void map_arena() {   // (its head, and one page handed out)
    void* p = mmap((void*)(uintptr_t)RENDER_ARENA_BASE, RENDER_ARENA_HEAD + 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void*)(uintptr_t)RENDER_ARENA_BASE) std::abort();
    RENDER_ARENA->top = RENDER_ARENA_HEAD + 4096;
}

// ---- the process's own memory, as VirtualQuery tells it (descriptor_ok once accepted any committed readable memory)
enum : uint32_t {
    MEM_COMMIT = 0x1000, MEM_FREE = 0x10000,
    PAGE_NOACCESS = 0x1, PAGE_READONLY = 0x2, PAGE_READWRITE = 0x4, PAGE_WRITECOPY = 0x8, PAGE_GUARD = 0x100,
};
struct MEMORY_BASIC_INFORMATION {
    void* BaseAddress;
    size_t RegionSize;
    uint32_t State, Protect;
};
static struct Region { uintptr_t lo, hi; uint32_t protect; } region;   // (one committed region, in the cases that have it)
[[maybe_unused]] static size_t VirtualQuery(const void* p, MEMORY_BASIC_INFORMATION* mi, size_t size) {
    if (size < sizeof *mi) return 0;
    const uintptr_t page = (uintptr_t)p & ~(uintptr_t)4095;
    const bool in = (uintptr_t)p >= region.lo && (uintptr_t)p < region.hi;
    *mi = {(void*)page, in ? region.hi - page : 4096, in ? MEM_COMMIT : MEM_FREE, in ? region.protect : PAGE_NOACCESS};
    return sizeof *mi;
}
static unsigned refusals;
static void logf(const char* f, ...) {
    refusals += std::strstr(f, "refused") != nullptr;
}

/* DESCRIPTOR_OK */

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s: failed: %s\n", name.c_str(), #x); return 1; } } while (0)

int main(int argc, char** argv) {
    const std::string name = argc > 1 ? argv[1] : "";
    map_arena();
    const size_t n = 24;   // (a registration's size)
    const auto at = [](uint64_t a) { return (const void*)(uintptr_t)a; };
    const auto commit = [](uint64_t lo, uint64_t size, uint32_t protect) { region = {(uintptr_t)lo, (uintptr_t)(lo + size), protect}; };
    const uint64_t arena = RENDER_ARENA_BASE + RENDER_ARENA_HEAD, top = RENDER_ARENA_BASE + RENDER_ARENA->top;
    if (name == "guest") {   // the NVN layer's pointers: a guest object's host pointer, up to the window's last bytes
        CHECK(descriptor_ok(guest_base() + 0x1040000000ull, n) == guest_base() + 0x1040000000ull);
        CHECK(descriptor_ok(guest_base() + guest_size() - n, n) == guest_base() + guest_size() - n);
        CHECK(descriptor_ok(guest_base() + guest_size() - n + 1, n) == nullptr);
    } else if (name == "arena") {   // the host's early copies: in the arena, below its top
        CHECK(descriptor_ok(at(arena + 64), n) == at(arena + 64));
        CHECK(descriptor_ok(at(top - n), n) == at(top - n));
        CHECK(descriptor_ok(at(top - n + 1), n) == nullptr);   // (past what the arena handed out)
        CHECK(descriptor_ok(at(RENDER_ARENA_BASE + 64), n) == nullptr);   // (its head: never a registration)
    } else if (name == "heap") {   // the host's own heap, committed and readable: not a place a registration comes from
        commit(0x9870000, 0x20000, PAGE_READWRITE);   // (a low Windows heap: issue 1117's address)
        CHECK(descriptor_ok(at(0x9873eec), n) == nullptr);
        commit(0x7f1234560000ull, 0x10000, PAGE_READONLY);   // (glibc's heap)
        CHECK(descriptor_ok(at(0x7f1234567000ull), n) == nullptr);
        CHECK(refusals == 2);
    } else if (name == "nothing-there") {
        CHECK(descriptor_ok(at(0x7f1234567000ull), n) == nullptr);
        CHECK(descriptor_ok(nullptr, n) == nullptr);
        CHECK(descriptor_ok(at(~(uint64_t)0 - 8), n) == nullptr);   // (no wrap around)
    } else {
        std::fprintf(stderr, "unknown case %s\n", name.c_str());
        return 2;
    }
    return 0;
}
