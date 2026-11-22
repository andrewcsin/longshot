/* tests/test_audio_renderer_start.py: host/nn_audio.c OpenAudioRenderer, cut out of the source by the check and built
   with `cut.c` beside it. CreateThread returns NULL (the thread limit or no memory): the HLE must answer a failure, clear
   renderer_event and the handle, leave renderer_thread NULL for a later retry, and start nothing. No audio device, no game.
   C only; the fixture's CreateThread is a stub. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t LONG;   /* (Windows' 32 bits) */
typedef void *HANDLE;
typedef uint32_t DWORD;
#define WINAPI
typedef struct { uint64_t x[8]; } Ctx;   /* (the HLE's arguments: x[0] the handle pointer, x[1] the event) */
#define ARG(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(v))
#define G64(a) (*(uint64_t *)(uintptr_t)(a))
#define HLE(sym) static void hle_##sym(Ctx *c)

static int starts, event_inits;
static uint64_t event_seen;
static DWORD WINAPI renderer_main(void *p) { (void)p; return 0; }
static HANDLE CreateThread(void *attr, size_t stack, DWORD(WINAPI *fn)(void *), void *arg, DWORD flags, DWORD *id) {
    (void)attr, (void)stack, (void)fn, (void)arg, (void)flags, (void)id;
    starts++;
    return NULL;   /* (the thread limit, or no memory for a thread stack) */
}
static void au_lock(void) {}
static void au_unlock(void) {}
static void hos_system_event_init(uint64_t key, int autoclear) {
    (void)autoclear;
    event_inits++, event_seen = key;
}
static void hos_log(const char *fmt, ...) { (void)fmt; }

#include "cut.c"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL:%d %s\n", __LINE__, #x); exit(1); } } while (0)

/* the HLE as the guest calls it: x[0] a handle pointer, x[1] the SystemEvent key; x[0] out, its Result */
static uint64_t open_audio(uint64_t *handle, uint64_t event) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)handle;
    c.x[1] = event;
    hle__ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm(&c);
    return c.x[0];
}

int main(void) {
    uint64_t handle = ~0ull;
    const uint64_t result = open_audio(&handle, 0x5000);
    printf("a renderer thread that cannot start: result %#llx, handle %#llx, event %#llx, thread %p, attempts %d\n",
           (unsigned long long)result, (unsigned long long)handle, (unsigned long long)renderer_event,
           (void *)renderer_thread, starts);
    CHECK(result == 0x2C01);   /* (main: 0, and the event stayed registered with no renderer) */
    CHECK(handle == 0);
    CHECK(renderer_event == 0);
    CHECK(renderer_thread == NULL);
    CHECK(renderer_running == 0);
    CHECK(starts == 1);
    CHECK(event_inits == 1 && event_seen == 0x5000);
    puts("PASS");
    return 0;
}
