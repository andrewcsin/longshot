"""A program the game releases while a recording binds it keeps its code for that recording's draws, game-free (HOS_NVN_PROG_KEEP;
BeanBot's L3 on PR 3346: the bind's copy names the program's code by address, and the game may write that memory again after the
release).

Pieces of the real source, linked into one program: host/nvn_native.c's recording (BeginRecording, nvnCommandBufferBindProgram,
the deferred texture binds, inline_recording, EndRecording's recording_copy), the programs' serials a recording binds (rec_prog,
flatten's, nvn_program_bound), nvnProgramSetShaders (set_shaders: the old serial's release, then a new one), the submit (with
submit_handle's copies) and the dead copies' list, compiled as C (--cc); gpu/vk/vk_shader.cpp's code by serial (read_stage_bytes,
lower_stage, read_live_code, codes_of, the kept code, program_released, program_keep, program_kept_drop) and gpu/vk/vk_replay.cpp's
NOP_BIND_PROGRAM case, the programs bound after their release (release_rebound, which a present calls), do_program_released and
program_released_locked (the renderer's nvn_program_released), compiled as C++ (--cxx). The fixture's own: the lowering (a stage's
code is two tags, one from its code and one from its control section), the queue the replay takes in order (submits and program
releases, replayed when a case says: the render thread behind the game), a copy's death (AddControlMemory over its block). Cases,
one child process each:

  - reuse: a recording binds the program; its command buffer records again; the game sets the program's shaders again (the old
    serial released) and writes other code and another control section where the old ones were; then it submits the recording.
    Its draw must use the old code and control section, read at the release, not what the memory holds at the replay; the kept
    code stays at a present while the recording lives, and goes at the first present after the replay passed the recording's
    last submission, the recording was let go and the queue's state binds another program. HOS_NVN_PROG_KEEP=0 (the old path)
    must fail: the draw reads the memory.
  - drawn: the recording is replayed and drawn once; the game writes the program's control section again (the console reads it
    at nvnProgramSetShaders, so the game may), then sets other shaders; the recording is submitted again: its draw uses the code
    the first draw made, not the control section read at the release.
  - copy: a recording with deferred texture binds is submitted, the program released and its memory written, another recording
    binding the new program submitted, the arrays changed and the first recording submitted again: that submission replays a
    copy (PR 3346), and another thread adds the recording's control memory again between that submit's copy and its push, so
    the recording is let go once the replay passed the first two (the queue's state then binds the new program). The copy binds
    the program too: counted before the copy is made (the program's count is the recording's and the copy's when flatten takes
    the copy's block), its draw uses the old code, and the code goes once the replay passed the copy's submission.
  - race: the replay reads the program's code for its first draw (no release yet, nothing kept), and the game's thread releases
    the program and writes its memory during that read: the draw uses the bytes read at the release.
  - torn: during the first draw's read of the program, the game writes its control section (it no longer reads as one) and
    releases it: the read at the release fails and keeps nothing, the draw keeps what its own read found, and a draw after the
    release (the recording again) uses the code the first draw made.
  - queue: a recording binds the program (no draw); the replay passes it, the queue's state has the program bound, and the
    recording is let go; then the game releases the program and writes its memory. A draw on the queue's state with no new bind
    after a present uses the old code: a program a recording bound once is kept at its release, and the kept code stays while a
    queue's state binds the program.
  - inline: a recording calls another that binds the program (CallCommands: inline_recording), and the called one is let go
    before the release, a present after it: the caller binds the program, its draw uses the old code.
  - unbound (negative control): a program no recording ever bound keeps nothing at its release, with the switch on or off.
  - abandoned (negative control): a recording binds the program and its command buffer begins again before the recording's end:
    nothing binds the program at its release, nothing kept past the next present.

Broken builds, one per change, each must fail its case on the program's own code or memory, as the build says: the bind's serial
not counted, EndRecording's copy not taking the recording's serials, a recording begun again not letting its serials go, an
inlined recording's serials not the caller's, a let-go copy's serials not let go, a submit's copy without the recording's
serials, the code kept whether a recording binds the program or not, program_released not keeping the code the draws made, the
kept code never let go, let go while a queue's state binds it, kept while a recording that bound it once is let go, the
program a recording bound once not noted, the renderer's release not keeping the code, the present not letting it go, the kept
code never taken, a live read raced by the release taken, a submit's copy counted after the copy, a release whose read failed
kept, the draws' code not kept when the release's read failed.

python -I -B tests/test_nvn_program_keep.py [--cc clang] [--cxx clang++]   (links with --cxx)
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from compiler_command import parse_compiler  # noqa: E402
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]

HOST = r'''#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (Linux: host/posix's) */
#include "rx_nvn.h"
#include "longshot_env.h"
#ifndef _WIN32   /* (host/posix/win32_posix.c's: the one function of it the cut code calls, not inline in its windows.h) */
@POSIX@
#endif

typedef struct { uint64_t x[32]; } Ctx;
#define RET(v) (c->x[0] = (uint64_t)(v))
#define WINDOW 0x100000ull
uint8_t *fx_mem;
#define A64_MEM fx_mem
static void *hos_guest_range(uint64_t a, uint64_t n) { return a < WINDOW && n <= WINDOW - a ? fx_mem + a : NULL; }
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("FAIL: stopped: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    exit(3);
}
static void hos_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    printf("log: ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}
static void *hos_xrealloc(void *p, size_t n, const char *what) { (void)what; p = realloc(p, n); if (!p) exit(4); return p; }
uint64_t fx_read_at;   /* (a case's, once: the game's thread while the replay reads that address) */
void (*fx_on_read)(void);
int nvn_gpu_read(uint64_t gpu, void *dst, uint64_t n) {   /* (the fixture's GPU addresses are its memory's offsets) */
    if (gpu >= WINDOW || n > WINDOW - gpu) return 0;
    if (fx_on_read && gpu == fx_read_at) {
        void (*f)(void) = fx_on_read;
        fx_on_read = NULL;
        f();
    }
    memcpy(dst, fx_mem + gpu, n);
    return 1;
}

/* ---- the back end: the replay's queue (replay.cpp), submits and program releases in order ---- */
void fx_push(const uint64_t *h, int n);
uint64_t fx_pushed, fx_replayed;
void rx_nvn_submit(const uint64_t *h, int n) { fx_push(h, n); }
void rx_nvn_submit_q(const uint64_t *h, int n, uint64_t queue) { (void)queue; rx_nvn_submit(h, n); }
uint64_t rx_nvn_pushed(void) { return fx_pushed; }
uint64_t rx_nvn_replayed(void) { return fx_replayed; }
void program_released_locked_c(const nvn_prog *p);   /* (the renderer's nvn_program_released: replay.cpp) */
void rx_nvn_program_released(const nvn_prog *p) { program_released_locked_c(p); }
void rx_nvn_program_created(const nvn_prog *p) { (void)p; }
static uint64_t new_serial(void) { static uint64_t n = 0x10; return ++n; }
static void dump_stage(uint64_t code, uint64_t ctl) { (void)code, (void)ctl; }
void (*fx_away)(void);   /* (a case's, once: another thread, between a submission's resolve and its push) */
static int hos_vcore_away(void) { void (*f)(void) = fx_away; fx_away = NULL; if (f) f(); return 0; }
static void hos_vcore_back(void) {}
void hos_renderer_wait(void) {}

/* ---- the pool: malloc'd blocks ---- */
#define POOL_MAX 26
static volatile LONG64 seg_bytes, seg_count;
static int pool_off(void) { return 0; }
static unsigned pool_class(size_t n) { (void)n; return 0; }
void (*fx_on_pool)(void);   /* (a case's, once: at the next pool block taken) */
static void *pool_get(size_t n, unsigned *cls, const char *what) {
    (void)what;
    if (fx_on_pool) {
        void (*f)(void) = fx_on_pool;
        fx_on_pool = NULL;
        f();
    }
    *cls = 0;
    void *b = malloc(n);
    if (!b) exit(4);
    return b;
}
static void pool_put(void *b, unsigned cls) { (void)cls; free(b); }
@TYPES@
static cmd_rec host_rec;
static cmd_rec *cmd_host(nvn_cmd *o) { (void)o; return &host_rec; }
@NVN@
static uint64_t fx_watch;
static int32_t fx_refs_at;
static void fx_note_refs(void) { fx_refs_at = prog_refs[fx_watch % PROG_SLOTS]; }
void fx_watch_copy(uint64_t serial) { fx_watch = serial, fx_refs_at = -1, fx_on_pool = fx_note_refs; }   /* (the next block) */
int32_t fx_refs_at_copy(void) { return fx_refs_at; }
static void check_handle(uint64_t h) {
    if (((const copy_prefix *)(uintptr_t)h - 1)->magic != COPY_MAGIC) die("command handle %#llx is not a live recording", (unsigned long long)h);
}

#define CMD_G 0x1000ull    /* (the command buffer object) */
#define QUEUE_G 0x2000ull  /* (the queue) */
#define LIST_G 0x3000ull   /* (the submit's handle array) */
#define TEX_G 0x4000ull    /* (the deferred binds' array) */
#define PROG_G 0x6000ull   /* (the program object) */
#define SD_G 0x6800ull     /* (nvnProgramSetShaders' stage array) */
void fx_open(void) {
    fx_mem = (uint8_t *)calloc(1, WINDOW);
    if (!fx_mem) exit(4);
    nvn_prog *p = (nvn_prog *)(fx_mem + PROG_G);
    p->magic = 0x474f5250;   /* (nvnProgramInitialize's) */
}
nvn_prog *fx_prog(void) { return (nvn_prog *)(fx_mem + PROG_G); }
void fx_stage(uint64_t code, uint64_t ctl, uint32_t code_tag, uint32_t ctl_tag) {   /* (a vertex stage: control section, code) */
    uint8_t *k = fx_mem + ctl;
    memset(k, 0, 0x100);
    const uint32_t magic = 0x98761234, len = 0x80, end = 0x100;
    memcpy(k, &magic, 4);
    memcpy(k + 0x38, &len, 4);
    memcpy(k + 0x44, &end, 4);
    memcpy(k + 0x60, &ctl_tag, 4);
    memset(fx_mem + code, 0, end);
    memcpy(fx_mem + code, &code_tag, 4);
}
uint64_t fx_set_shaders(uint64_t code, uint64_t ctl) {   /* (the game's nvnProgramSetShaders, one stage): the new serial */
    Ctx c;
    memset(&c, 0, sizeof c);
    memcpy(fx_mem + SD_G, &code, 8);
    memcpy(fx_mem + SD_G + 8, &ctl, 8);
    c.x[0] = PROG_G, c.x[1] = 1, c.x[2] = SD_G;
    n_nvnProgramSetShaders(&c, NULL);
    return fx_prog()->serial;
}
void fx_arrays(uint64_t k) {   /* (the game fills its deferred binds' array: two handles of the value k) */
    uint64_t *t = (uint64_t *)(fx_mem + TEX_G);
    t[0] = 0x100 * k + 1, t[1] = 0x100 * k + 2;
}
static void fx_begin(Ctx *c) {
    memset(c, 0, sizeof *c);
    c->x[0] = CMD_G;
    n_nvnCommandBufferBeginRecording(c, NULL);
}
static void fx_bind(Ctx *c) {
    c->x[0] = CMD_G, c->x[1] = PROG_G, c->x[2] = 0x1f;
    n_nvnCommandBufferBindProgram(c, NULL);
}
static uint64_t fx_end(void) {   /* (EndRecording's END and copy; the live set and control memory are not the case's) */
    nvn_cmd *o = (nvn_cmd *)(fx_mem + CMD_G);
    put_hdr(cmd_alloc(o, 8), NOP_END, 8);
    o->hw_used -= 8;
    o->recording = 0;
    return (uint64_t)(uintptr_t)recording_copy(cmd_host(o));
}
uint64_t fx_record(int deferred) {   /* (a program bind, and with deferred: deferred texture binds of stage 1) */
    Ctx c;
    fx_begin(&c);
    fx_bind(&c);
    if (deferred) {
        c.x[1] = 1, c.x[2] = 0, c.x[3] = 2, c.x[4] = TEX_G;
        n_nvnCommandBufferBindSeparateTexturesDeferred(&c, NULL);
    }
    return fx_end();
}
uint64_t fx_record_none(void) { Ctx c; fx_begin(&c); return fx_end(); }
uint64_t fx_record_calling(uint64_t called) {   /* (CallCommands of a recording) */
    Ctx c;
    fx_begin(&c);
    inline_recording((nvn_cmd *)(fx_mem + CMD_G), called);
    return fx_end();
}
void fx_begin_bind(void) { Ctx c; fx_begin(&c); fx_bind(&c); }   /* (a recording left before its end) */
void fx_submit(uint64_t h) {   /* (the game's nvnQueueSubmitCommands of one handle) */
    Ctx c;
    memset(&c, 0, sizeof c);
    memcpy(fx_mem + LIST_G, &h, 8);
    c.x[0] = QUEUE_G, c.x[1] = 1, c.x[2] = LIST_G;
    n_nvnQueueSubmitCommands(&c, NULL);
}
void fx_kill(uint64_t h) {   /* (AddControlMemory over the recording's block: release_copies' lines for one copy) */
    copy_prefix *p = (copy_prefix *)(uintptr_t)h - 1;
    AcquireSRWLockExclusive(&copy_lock);
    p->magic = 0;
    dead_copy_add(p, rx_nvn_pushed() + held_count(), 0);
    ReleaseSRWLockExclusive(&copy_lock);
}
void fx_free_dead(void) {
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies(0);
    ReleaseSRWLockExclusive(&copy_lock);
}
'''

REPLAY = r'''#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "rx_nvn.h"
#include "longshot_env.h"

extern "C" {
void fx_open(void);
nvn_prog *fx_prog(void);
void fx_stage(uint64_t code, uint64_t ctl, uint32_t code_tag, uint32_t ctl_tag);
uint64_t fx_set_shaders(uint64_t code, uint64_t ctl);
void fx_arrays(uint64_t k);
uint64_t fx_record(int deferred);
uint64_t fx_record_none(void);
uint64_t fx_record_calling(uint64_t called);
void fx_begin_bind(void);
void fx_submit(uint64_t h);
void fx_kill(uint64_t h);
void fx_free_dead(void);
extern void (*fx_away)(void);
extern uint64_t fx_read_at;
extern void (*fx_on_read)(void);
extern uint8_t *fx_mem;
void fx_watch_copy(uint64_t serial);
int32_t fx_refs_at_copy(void);
extern uint64_t fx_pushed, fx_replayed;
int nvn_gpu_read(uint64_t gpu, void *dst, uint64_t n);
int nvn_program_bound(uint64_t serial);
}

// ---- what the cut code reads of the renderer: the host's two calls, the device, the log ----
struct FxHost {
    int (*gpu_read)(uint64_t gpu, void *dst, uint64_t n);
    int (*nvn_program_bound)(uint64_t serial);
};
static const FxHost fx_host{nvn_gpu_read, nvn_program_bound};
static const FxHost *host = &fx_host;
static struct { bool native_mma = false; } dev;
constexpr int kNvnStages = 8;
static void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::printf("log: ");
    std::vprintf(fmt, ap);
    std::printf("\n");
    va_end(ap);
}
struct Code {   // (the fixture's: a stage's tags, from its code and its control section, for the lowering)
    int stage = -1;
    uint64_t key = 0;
    uint32_t code_tag = 0, ctl_tag = 0;
    bool ok = false;
};
@SHADER_HEAD@
Code parse_code(const uint8_t *ctl, const std::vector<uint8_t> &area, uint64_t key) {
    Code c;
    uint16_t st;
    std::memcpy(&st, ctl + 0x56, 2);
    c.stage = st, c.key = key, c.ok = true;
    std::memcpy(&c.code_tag, area.data(), 4);
    std::memcpy(&c.ctl_tag, ctl + 0x60, 4);
    return c;
}
@LOWER@
std::mutex shader_mu;
struct State {
    nvn_prog prog{};
    bool has_prog = false;
    uint64_t bind_gen = 0;
};
using NvnState = State;
static State state;   // (the replay's: the default queue's state and the others')
static std::unordered_map<uint64_t, State> qstates;
@CODES@
@RELEASED@
static std::mutex replay_mu;
@PAYLOAD@
@DO_RELEASED@
// ---- the queue: submits and program releases in order, replayed when a case says (the render thread behind the game) ----
enum JobKind { JOB_SUBMIT, JOB_PROGRAM_RELEASED };
struct Job {
    JobKind kind;
    nvn_prog prog{};
    std::vector<uint64_t> h;
};
static std::deque<Job> jobs;
static void enqueue(Job &&j) { jobs.push_back(std::move(j)); }
extern "C" void fx_push(const uint64_t *h, int n) {
    Job j{JOB_SUBMIT};
    j.h.assign(h, h + n);
    enqueue(std::move(j));
    fx_pushed++;
}
static void programs_freed(const nvn_prog *) {}
static bool async_on() { return true; }
static bool sync_waits_on() { return false; }
static std::atomic<int> blocked_n{0};
static std::mutex held_mu;
static std::vector<nvn_prog> held_prog_releases;
static std::atomic<int64_t> st_held_releases{0};
static void sync_drain(int) {}
@LOCKED@
extern "C" void program_released_locked_c(const nvn_prog *p) { program_released_locked(p); }
static void replay(const uint8_t *p, State &s) {
    for (;;) {
        nvn_op_hdr h;
        std::memcpy(&h, p, sizeof h);
        if (h.op == NOP_END) return;
        const uint8_t *a = p + 8;
        const uint32_t avail = h.size - 8;
        switch (h.op) {
        @PROGRAM@
        default: break;
        }
        p += h.size;
    }
}
static void replay_until(uint64_t submits) {   // (the render thread, up to and with the submits-th submission)
    while (!jobs.empty() && fx_replayed < submits) {
        Job j = std::move(jobs.front());
        jobs.pop_front();
        if (j.kind == JOB_PROGRAM_RELEASED) {
            do_program_released(&j.prog);
            continue;
        }
        for (uint64_t h : j.h) replay(reinterpret_cast<const uint8_t *>(h), state);
        fx_replayed++;
    }
}
static void present() {   // (do_present's: under replay_mu)
    std::lock_guard lk(replay_mu);
    release_rebound();
}
static bool keep_off() {
    const char *e = std::getenv("HOS_NVN_PROG_KEEP");
    return e && !std::strcmp(e, "0");
}
static size_t kept_n() {
    std::lock_guard lk(kept_mu);
    return kept.size();
}
static int fails;
#define CHECK(x, ...) do { if (!(x)) { std::printf(__VA_ARGS__); std::printf("\n"); fails++; } } while (0)
static void draws(uint32_t code_tag, uint32_t ctl_tag, const char *which) {   // (a draw now: the bound program's vertex stage)
    std::lock_guard lk(shader_mu);
    const auto &cs = codes_of(state);
    const Code *vs = nullptr;
    for (const auto &c : cs)
        if (c->stage == 0) vs = c.get();
    CHECK(state.has_prog && vs && vs->code_tag == code_tag && vs->ctl_tag == ctl_tag,
          "FAIL: own code: %s uses program %#llx's code %#x and control section %#x, the bind's were %#x and %#x", which,
          (unsigned long long)state.prog.serial, vs ? vs->code_tag : 0, vs ? vs->ctl_tag : 0, code_tag, ctl_tag);
}

constexpr uint64_t A_CODE = 0x10000, A_CTL = 0x11000, B_CODE = 0x12000, B_CTL = 0x13000;
constexpr uint32_t A_TAG = 0xa0a0, A_CTL_TAG = 0xac0c, JUNK = 0xdead, JUNK_CTL = 0xdec0, B_TAG = 0xb0b0, B_CTL_TAG = 0xbc0c;

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *k = argv[1];
    fx_open();
    fx_stage(A_CODE, A_CTL, A_TAG, A_CTL_TAG);
    fx_stage(B_CODE, B_CTL, B_TAG, B_CTL_TAG);
    const uint64_t a = fx_set_shaders(A_CODE, A_CTL);
    if (!std::strcmp(k, "reuse")) {
        const uint64_t r = fx_record(0);
        fx_record_none();   // (its command buffer records again)
        fx_set_shaders(B_CODE, B_CTL);   // (serial a released: kept while r binds it)
        fx_stage(A_CODE, A_CTL, JUNK, JUNK_CTL);   // (the game writes a's memory again)
        fx_submit(r);
        replay_until(1);
        draws(A_TAG, A_CTL_TAG, "the draw after the release");
        present();
        CHECK(kept_n() == 1, "FAIL: own memory: %zu programs' code kept while a live recording binds the released one, 1 wanted",
              kept_n());
        fx_kill(r);
        fx_free_dead();
        fx_submit(fx_record(0));   // (the queue's state binds the new program)
        replay_until(2);
        present();
        CHECK(kept_n() == 0, "FAIL: own memory: %zu programs' code kept at a present once the replay passed the only recording that "
              "bound them, it was let go and the queue's state binds another", kept_n());
        if (!fails) std::printf("PASS: %s: the recording draws with program %#llx as it was at its release\n", k, (unsigned long long)a);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "drawn")) {
        const uint64_t r = fx_record(0);
        fx_submit(r);
        replay_until(1);
        draws(A_TAG, A_CTL_TAG, "the first draw");
        fx_stage(A_CODE, A_CTL, A_TAG, JUNK_CTL);   // (the control section written again: the code stays)
        fx_set_shaders(B_CODE, B_CTL);
        fx_submit(r);
        replay_until(2);
        draws(A_TAG, A_CTL_TAG, "the draw after the release");
        if (!fails) std::printf("PASS: %s: the draw after the release uses the code the draws before it made\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "copy")) {
        static uint64_t r;
        fx_arrays(1);
        r = fx_record(1);
        fx_submit(r);   // (the recording itself)
        fx_set_shaders(B_CODE, B_CTL);
        fx_stage(A_CODE, A_CTL, JUNK, JUNK_CTL);
        const uint64_t rb = fx_record(0);   // (binds the new program)
        fx_submit(rb);
        fx_arrays(2);
        fx_away = [] { fx_kill(r); };   // (another thread adds its control memory again, after this submit's copy, before its push)
        fx_watch_copy(a);   // (the program's count when flatten takes the copy's block)
        fx_submit(r);   // (a copy: the first waits, the arrays changed)
        CHECK(keep_off() || fx_refs_at_copy() == 2, "FAIL: own code: the program's count was %d when the copy was made, 2 wanted (the recording's and "
              "the copy's): a let-go of the recording before the copy's count would let the kept code go", (int)fx_refs_at_copy());
        CHECK(fx_pushed == 3 && jobs.back().kind == JOB_SUBMIT && jobs.back().h.size() == 1 && jobs.back().h[0] != r,
              "FAIL: the third submission does not replay a copy (%llu pushed, %zu jobs, the last %d with %zu handles, %#llx)",
              (unsigned long long)fx_pushed, jobs.size(), jobs.empty() ? -1 : (int)jobs.back().kind,
              jobs.empty() ? (size_t)0 : jobs.back().h.size(),
              jobs.empty() || jobs.back().h.empty() ? 0ull : (unsigned long long)jobs.back().h[0]);
        if (fails) return 1;
        replay_until(1);
        draws(A_TAG, A_CTL_TAG, "the first submission's draw");
        replay_until(2);   // (the release, then the other recording: the queue's state binds the new program)
        fx_free_dead();   // (the recording goes: the replay passed the submissions before its release)
        present();
        replay_until(3);
        draws(A_TAG, A_CTL_TAG, "the copy's draw after the recording was let go");
        fx_free_dead();
        fx_submit(rb);
        replay_until(4);
        present();
        CHECK(kept_n() == 0, "FAIL: own memory: %zu programs' code kept once the replay passed the copy, it was let go and the "
              "queue's state binds another", kept_n());
        if (!fails) std::printf("PASS: %s: a submit's copy binds the program as its recording did\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "inline")) {
        const uint64_t called = fx_record(0);
        const uint64_t r = fx_record_calling(called);
        fx_kill(called);
        fx_free_dead();   // (nothing submitted: the called recording is gone at once)
        fx_set_shaders(B_CODE, B_CTL);
        fx_stage(A_CODE, A_CTL, JUNK, JUNK_CTL);
        present();   // (the called recording, let go, bound it once: the caller's own count keeps it)
        fx_submit(r);
        replay_until(1);
        draws(A_TAG, A_CTL_TAG, "the caller's draw");
        if (!fails) std::printf("PASS: %s: a recording that calls another binds the programs the called one binds\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "race")) {
        const uint64_t r = fx_record(0);
        fx_submit(r);
        replay_until(1);
        fx_read_at = A_CODE;   // (the game's thread, while the replay reads the program's code for the first draw:)
        fx_on_read = [] {
            fx_set_shaders(B_CODE, B_CTL);   // (the program released while the recording lives: kept, read now)
            fx_stage(A_CODE, A_CTL, JUNK, JUNK_CTL);   // (then its memory written again)
        };
        draws(A_TAG, A_CTL_TAG, "the first draw, its code read while the game released the program and wrote its memory");
        CHECK(!fx_on_read, "FAIL: the first draw did not read the program's code");
        fx_submit(r);
        replay_until(2);   // (the release, then the recording again)
        draws(A_TAG, A_CTL_TAG, "the draw after the release");
        if (!fails) std::printf("PASS: %s: a draw whose live read a release overtook uses the bytes read at the release\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "torn")) {
        const uint64_t r = fx_record(0);
        fx_submit(r);
        replay_until(1);
        fx_read_at = A_CODE;   // (the game's thread, while the replay reads the program's code for the first draw:)
        fx_on_read = [] {
            std::memset(fx_mem + A_CTL, 0, 4);   // (its control section written: no longer one)
            fx_set_shaders(B_CODE, B_CTL);   // (then the program released: its read at the release fails)
        };
        draws(A_TAG, A_CTL_TAG, "the first draw, the program's control section written and the program released during its read");
        CHECK(!fx_on_read, "FAIL: the first draw did not read the program's code");
        CHECK(kept_n() == 0, "FAIL: own memory: %zu programs' code kept from a read at the release that failed", kept_n());
        fx_submit(r);
        replay_until(2);   // (the release, then the recording again)
        draws(A_TAG, A_CTL_TAG, "the draw after the release whose read failed");
        if (!fails) std::printf("PASS: %s: a release whose read fails keeps the code the draws made\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "queue")) {
        const uint64_t r = fx_record(0);   // (a bind, no draw)
        fx_submit(r);
        replay_until(1);   // (the queue's state binds the program)
        fx_kill(r);
        fx_free_dead();   // (the recording goes: the replay passed its submission)
        fx_set_shaders(B_CODE, B_CTL);   // (released: no live recording binds it, the queue's state does: kept)
        fx_stage(A_CODE, A_CTL, JUNK, JUNK_CTL);
        replay_until(2);   // (the release, in order)
        present();
        draws(A_TAG, A_CTL_TAG, "a draw on the queue's state, the only recording that bound the program let go before its release");
        fx_submit(fx_record(0));   // (the queue's state binds the new program)
        replay_until(2);
        present();
        CHECK(kept_n() == 0, "FAIL: own memory: %zu programs' code kept once no recording binds them and the queue's state binds "
              "another", kept_n());
        if (!fails) std::printf("PASS: %s: the kept code stays while the queue's state binds the program\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "unbound")) {
        fx_set_shaders(B_CODE, B_CTL);   // (a released: no recording bound it)
        CHECK(kept_n() == 0, "FAIL: own memory: program %#llx's code kept at its release, no recording bound it", (unsigned long long)a);
        if (!fails) std::printf("PASS: %s: nothing kept for a program no recording bound\n", k);
        return fails ? 1 : 0;
    }
    if (!std::strcmp(k, "abandoned")) {
        fx_begin_bind();
        fx_record_none();   // (begun again: the bind's recording never ended)
        fx_set_shaders(B_CODE, B_CTL);
        present();   // (a recording bound it once: kept at the release, if at all, until here)
        CHECK(kept_n() == 0, "FAIL: own memory: program %#llx's code kept at a present after its release, only a recording never ended "
              "bound it", (unsigned long long)a);
        if (!fails) std::printf("PASS: %s: a recording begun again lets its binds go\n", k);
        return fails ? 1 : 0;
    }
    std::fprintf(stderr, "unknown case %s\n", k);
    return 2;
}
'''

# (case, environment, None: it passes, or the failure it must show: "FAIL: own code" or "FAIL: own memory")
KEEP_OFF = {"HOS_NVN_PROG_KEEP": "0"}
CASES = [
    ("reuse", {}, None), ("reuse", KEEP_OFF, "code"),
    ("drawn", {}, None), ("drawn", KEEP_OFF, "code"),
    ("copy", {}, None), ("copy", KEEP_OFF, "code"),
    ("inline", {}, None), ("inline", KEEP_OFF, "code"),
    ("race", {}, None), ("race", KEEP_OFF, "code"),
    ("queue", {}, None), ("queue", KEEP_OFF, "code"),
    ("torn", {}, None), ("torn", KEEP_OFF, "code"),
    ("unbound", {}, None), ("unbound", KEEP_OFF, None),
    ("abandoned", {}, None), ("abandoned", KEEP_OFF, None),
]
SWITCHES = ("HOS_NVN_PROG_KEEP", "HOS_NVN_PROG_COPY", "HOS_NVN_DEFER_COPY", "HOS_NVN_HOLD", "RX_VK_PROG_CHECK")
# (the broken builds, one per change: an anchor of the cut sources, the host's or the renderer's, what replaces it, the case that
# must fail on that build and the failure it must show)
BROKEN = [
    ("if (keep_on && r->prog.serial) rec_prog(cmd_host(o), r->prog.serial);", "(void)keep_on;", "reuse", "code"),
    ("flatten(r->seg, (size_t)(r->cur - r->seg), r->progs, r->nprogs);", "flatten(r->seg, (size_t)(r->cur - r->seg), NULL, 0);",
     "reuse", "memory"),
    ("    rec_progs_let_go(r);   /* (a recording begun again", "    (void)r;   /* (a recording begun again", "abandoned", "memory"),
    ("for (uint32_t i = 0; i < pre->nprogs; i++) rec_prog(r, copy_progs(pre)[i]);", "(void)0;", "inline", "code"),
    ("progs_count(copy_progs(dead[i].p), dead[i].p->nprogs, -1);", "(void)0;", "reuse", "memory"),
    ("    progs_count(copy_progs(pre), pre->nprogs, 1);", "    (void)0;", "copy", "code"),
    ("if (!p || !host->nvn_program_bound(p->serial)) return;", "if (!p) return;", "unbound", "memory"),
    ("            if (k->second.lowered.empty()) k->second.lowered = it->second;", "            (void)0;", "drawn", "code"),
    ("it = host->nvn_program_bound(it->first) == 2 || bound(it->first) ? std::next(it) : kept.erase(it);", "it = std::next(it);",
     "reuse", "memory"),
    ("host->nvn_program_bound(it->first) == 2 || bound(it->first) ?", "host->nvn_program_bound(it->first) == 2 ?", "queue", "code"),
    ("host->nvn_program_bound(it->first) == 2 ||", "host->nvn_program_bound(it->first) ||", "queue", "memory"),
    ("__atomic_store_n(&prog_seen[serial % PROG_SLOTS], serial, __ATOMIC_RELEASE);", "(void)0;", "queue", "code"),
    ("    program_keep(p);   // (its code", "    (void)0;   // (its code", "reuse", "code"),
    ("    program_kept_drop(bound_now);   // (and the released", "    (void)0;   // (and the released", "reuse", "memory"),
    ("bool kept_codes(uint64_t serial, std::vector<SharedCode>& v) {   // (shader_mu held)",
     "bool kept_codes(uint64_t serial, std::vector<SharedCode>& v) { return false;   // (shader_mu held)", "reuse", "code"),
    ("if (std::vector<SharedCode> k; kept_codes(s.prog.serial, k)) v = std::move(k);", "(void)0;", "race", "code"),
    ("        } else if (host->nvn_program_bound(p->serial)) {", "        } else if (false) {", "torn", "code"),
    ("    progs_count(copy_progs(pre), pre->nprogs, 1);\n    uint8_t *copy = flatten(p, (size_t)pre->bytes - sizeof *pre, "
     "copy_progs(pre), pre->nprogs);\n",
     "    uint8_t *copy = flatten(p, (size_t)pre->bytes - sizeof *pre, copy_progs(pre), pre->nprogs);\n"
     "    progs_count(copy_progs(pre), pre->nprogs, 1);\n", "copy", "code"),
    ("        if (!read_stage_bytes(p->sd[i], b)) return;", "        if (!read_stage_bytes(p->sd[i], b)) continue;", "torn", "code"),
]


def sources():
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    sh = (ROOT / "gpu" / "vk" / "vk_shader.cpp").read_text(encoding="utf-8")
    vk = (ROOT / "gpu" / "vk" / "vk_replay.cpp").read_text(encoding="utf-8")
    types = "\n".join((between(nvn, "#define OP_RESERVE", "\n"), between(nvn, "typedef struct { uint64_t owner;", "\n")))
    parts = [
        between(nvn, "#define NV(name)", "\n"),
        between(nvn, "#define NVN_OBJ_MIN", "\n"),
        block(nvn, "static void *gw(uint64_t a, uint64_t n) {"),
        between(nvn, "#define P(i) ", "#define BOOL(i)"),   # (P, PN, I, U32, U64)
        between(nvn, "#define CB(p) ", "\n"),
        block(nvn, "NV(nvnProgramFinalize) {"),
        block(nvn, "static int set_shaders(nvn_prog *o, int n, const uint8_t *sd, int stride) {"),
        between(nvn, "NV(nvnProgramSetShaders)", "\n"),
        # (the copies: their lock, prefix, the dead list and the programs' serials; flatten; the held submits)
        between(nvn, "static SRWLOCK copy_lock", "/* (longshot) The live handles"),
        between(nvn, "static uint64_t dead_first", "static void release_copies("),   # (free_dead_copies, dead_copy_add)
        block(nvn, "static void put_hdr("),
        block(nvn, "static void cmd_reserve_rec("),
        block(nvn, "static uint8_t *cmd_alloc("),
        block(nvn, "static void hw_fix("),
        block(nvn, "static uint8_t *flatten("),
        block(nvn, "static uint8_t *recording_copy("),
        "static void check_handle(uint64_t h);",
        between(nvn, "typedef struct { int n; uint64_t h[64]", "NV(nvnQueueFenceSync)"),   # (the held submits)
        block(nvn, "NV(nvnCommandBufferBeginRecording) {"),
        block(nvn, "static void inline_recording(nvn_cmd *o, uint64_t h) {"),
        block(nvn, "static void *rec(nvn_cmd *o, uint32_t op, size_t payload) {"),
        between(nvn, "#define REC(o, OP, T)", "\n"),
        between(nvn, "#define RECN(o, OP, T, ARR, N)", "\n"),
        block(nvn, "NV(nvnCommandBufferBindProgram) {"),
        block(nvn, "static const void *bind_span(Ctx *c, int i, int n, size_t elem) {"),
        block(nvn, "static void bind_handles("),
        block(nvn, "static const uint64_t *bind_array(Ctx *c) {"),
        between(nvn, "NV(nvnCommandBufferBindSeparateTexturesDeferred)", "\n"),
        between(nvn, "/* ---- submit ---- */", "/* ---- window ---- */"),   # (resolve_deferred to nvnQueueSubmitCommands)
    ]
    posix = (ROOT / "host" / "posix" / "win32_posix.c").read_text(encoding="utf-8")
    host = (HOST.replace("@TYPES@", types).replace("@NVN@", "\n".join(parts))
            .replace("@POSIX@", block(posix, "void InitializeCriticalSection(CRITICAL_SECTION *cs) {")))
    head = "\n".join((
        between(sh, "constexpr uint32_t kControlMagic", "/// A stage's package"),   # (the control section's constants, hash_bytes)
        block(sh, "bool control_end("),
        block(sh, "uint64_t code_key("),
        block(sh, "struct StageBytes {") + ";",
        block(sh, "bool read_stage_bytes("),
        between(sh, "using SharedCode =", "\n"),
    ))
    lower = "\n".join((block(sh, "SharedCode lower_stage("), block(sh, "SharedCode read_live_code(")))
    codes = "\n".join((between(sh, "std::unordered_map<uint64_t, std::vector<SharedCode>> codes;", "const Shader::Profile& profile()"),
                       block(sh, "const std::vector<SharedCode>& codes_of(")))
    released = "\n".join(block(sh, m) for m in ("void program_released(const nvn_prog* p) {", "void program_keep(",
                                                "void program_kept_drop("))
    replay = (REPLAY.replace("@SHADER_HEAD@", head).replace("@LOWER@", lower).replace("@CODES@", codes)
              .replace("@RELEASED@", released)
              .replace("@PAYLOAD@", between(vk, "[[gnu::noinline, gnu::cold]] void payload_short(", "int64_t st_barriers"))
              .replace("@DO_RELEASED@", block(vk, "void do_program_released(const nvn_prog* p) {"))
              .replace("@LOCKED@", block(vk, "void program_released_locked(const nvn_prog* p) {"))
              .replace("@PROGRAM@", block(vk, "case NOP_BIND_PROGRAM: {")))
    return host, replay


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--cc", default=os.environ.get("CC") or "clang")
    p.add_argument("--cxx", default=os.environ.get("CXX") or "clang++")
    a = p.parse_args()
    cc_, cxx = parse_compiler(a.cc), parse_compiler(a.cxx)
    host, replay = sources()
    inc = ["-I", str(ROOT / "gpu" / "render"), "-I", str(ROOT / "gpu" / "vk" / "compat")]
    if os.name != "nt":
        inc += ["-I", str(ROOT / "host" / "posix")]
    warn = ["-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-parameter", "-Wno-unused-variable"]
    failed = []
    with tempfile.TemporaryDirectory(prefix="nvn-program-keep-") as tmp:
        t = Path(tmp)

        def cc(name, text):   # (.c or .cpp)
            (t / name).write_text(text, encoding="utf-8")
            lang = ["-x", "c++", "-std=c++20"] if name.endswith(".cpp") else ["-x", "c", "-std=gnu11", "-fno-strict-aliasing"]
            subprocess.run((cxx if name.endswith(".cpp") else cc_) + lang + ["-O1"] + warn + inc + ["-c", str(t / name), "-o",
                           str(t / (name + ".o"))], check=True)
            return t / (name + ".o")

        def link(name, objs):
            subprocess.run(cxx + [str(o) for o in objs] + ["-o", str(t / (name + ".exe"))]
                           + ([] if os.name == "nt" else ["-pthread"]), check=True)
            return t / (name + ".exe")

        host_o, replay_o = cc("host.c", host), cc("replay.cpp", replay)
        exes = {"host": link("host", [host_o, replay_o])}
        runs = [(c, e, x, "host") for c, e, x in CASES]
        for i, (old, new, case, kind) in enumerate(BROKEN):
            if host.count(old) + replay.count(old) != 1:
                raise SystemExit("test_nvn_program_keep: a broken build's anchor is not in the cut sources once: %r" % old)
            name = "broken build %d (%s)" % (i + 1, old.strip()[:48])
            objs = ([cc("broken%d.c" % i, host.replace(old, new)), replay_o] if old in host
                    else [host_o, cc("broken%d.cpp" % i, replay.replace(old, new))])
            exes[name] = link("broken%d" % i, objs)
            runs.append((case, {}, kind, name))
        for case, env_set, expect, build in runs:
            env = {k: v for k, v in os.environ.items() if k not in SWITCHES}
            env.update(env_set)
            r = subprocess.run([str(exes[build]), case], env=env, capture_output=True, text=True, timeout=60)
            out = (r.stdout + r.stderr).strip()
            tag = case + "".join(" %s=%s" % kv for kv in env_set.items()) + ("" if build == "host" else " " + build)
            want = "FAIL: own %s" % expect if expect else None
            bad = []
            if not expect and r.returncode:
                bad.append("failed (exit %d)" % r.returncode)
            if expect and r.returncode != 1:
                bad.append("the broken path passed (exit %d): the case does not see it" % r.returncode)
            if expect and want not in out:
                bad.append("the broken path failed, but not on the program's own %s" % expect)
            if bad:
                failed.append(tag)
                print("FAIL: %s: %s\n%s" % (tag, "; ".join(bad), out))
            else:
                print("%s: %s" % (tag, "passes" if not expect else
                                  "fails as it must: " + next(line for line in out.splitlines() if want in line)))
    if failed:
        raise SystemExit("test_nvn_program_keep: FAILED %d of %d: %s" % (len(failed), len(runs), ", ".join(failed)))
    print("PASS: a released program keeps its code for the recordings that bind it, and only for them (%d runs)" % len(runs))


if __name__ == "__main__":
    main()
