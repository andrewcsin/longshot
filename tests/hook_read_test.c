/* A hook reading guest pages through the production first-touch handler, without the game. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "hos.h"
#include "game_host.h"

uint8_t *a64_dirty_at, *a64_gpu_pages_at; /* Unused by reads. */

#ifdef _WIN32
#include <windows.h>
void hos_log(const char *fmt, ...) { (void)fmt; }
void hos_out_of_memory(int wait) { (void)wait; abort(); }
#include "commit_on_touch.inc"

static DWORD state(void *p) {
    MEMORY_BASIC_INFORMATION info;
    assert(VirtualQuery(p, &info, sizeof info));
    return info.State;
}
#else
#include <sys/mman.h>
#endif

int main(void) {
    const size_t chunk = 65536;
    const uint64_t start = HOS_SPACE_END - 2 * chunk;
    uint8_t *p = GP(start);
    uint8_t out[4] = {1, 2, 3, 4};
    const uint8_t initial[] = {1, 2, 3, 4}, zeros[4] = {0};
#ifdef _WIN32
    void *veh = AddVectoredExceptionHandler(1, commit_on_touch);
    assert(veh);
    assert(VirtualAlloc(p, 2 * chunk, MEM_RESERVE, PAGE_READWRITE) == p);
#else
    assert(mmap(p, 2 * chunk, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == p);
#endif
    assert(!hos_hook_read(0xfffff, out, sizeof out));
    assert(!hos_hook_read(HOS_SPACE_END - 3, out, sizeof out));
    assert(!hos_hook_read(UINT64_MAX, out, sizeof out));
    assert(!hos_hook_read(start, out, UINT64_MAX));
    assert(!hos_hook_read(HOS_SPACE_END, out, 0));
    assert(!hos_hook_read(0, out, 0));
    assert(!memcmp(out, initial, sizeof out));
    assert(hos_hook_read(start, out, 0));
#ifdef _WIN32
    assert(!hos_mem_copy_out(start + 13, out, sizeof out));
    assert(state(p) == MEM_RESERVE);
#endif
    assert(hos_hook_read(start + 13, out, sizeof out));
    assert(!memcmp(out, zeros, sizeof out));
#ifdef _WIN32
    assert(state(p) == MEM_COMMIT && state(p + chunk - 1) == MEM_COMMIT);
    assert(state(p + chunk) == MEM_RESERVE);
#endif
    p[chunk - 1] = 7;
    assert(hos_hook_read(start + chunk - 1, out, sizeof out));
    assert(out[0] == 7 && !memcmp(out + 1, zeros, 3));
    memcpy(p + 4096, initial, sizeof out);
#ifdef _WIN32
    DWORD old;
    assert(VirtualProtect(p + 4096, 4096, PAGE_READONLY, &old));
#endif
    assert(hos_hook_read(start + 4096, out, sizeof out));
    assert(!memcmp(out, initial, sizeof out));
#ifdef _WIN32
    assert(VirtualProtect(p + 4096, 4096, old, &old));
    assert(old == PAGE_READONLY);
    assert(VirtualFree(p + 4096, 4096, MEM_DECOMMIT));
    assert(state(p + 4096) == MEM_RESERVE);
#else
    assert(!madvise(p + 4096, 4096, MADV_DONTNEED));
#endif
    assert(hos_hook_read(start + 4096, out, sizeof out));
    assert(!memcmp(out, zeros, sizeof out) && p[chunk - 1] == 7);
    memcpy(p + 2 * chunk - sizeof out, initial, sizeof out);
    assert(hos_hook_read(HOS_SPACE_END - sizeof out, out, sizeof out));
    assert(!memcmp(out, initial, sizeof out));
#ifdef _WIN32
    assert(state(p + 4096) == MEM_COMMIT);
    assert(VirtualFree(p, 0, MEM_RELEASE));
    assert(RemoveVectoredExceptionHandler(veh));
#else
    assert(!munmap(p, 2 * chunk));
#endif
    return 0;
}
