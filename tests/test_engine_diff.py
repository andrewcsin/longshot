"""The engine port's differential harness, its NVN side (tests/engine_diff/FORMAT.txt): tests/engine_diff/nvn_effects.cpp
runs each case's NVN calls through host/nvn_native.c's own NV(...) functions and reduces the records they leave with the
replay's own state ops (gpu/vk/vk_state_apply.cpp op_apply) to the abstract effect (gpu/vk/draw_tuple.cpp).

The NVN code is cut out of host/nvn_native.c with tests/srccut.py, as tests/test_nvn_bind_span.py's fixture does: the real
gw, P/PN, the recorder (rec, cmd_alloc, cmd_reserve_rec, hw_fix over a stub pool of malloc'd blocks, one recording buffer
every command buffer shares), the binds and the entry points the harness covers; die is the fixture's (it ends the case,
its line kept). The guest window is the real one's size, reserved; a page becomes usable when it is first touched, so a
byte no case gives reads 0, and the pages a case touched are 0 again before the next. The cut is C, compiled as C; the
harness is C++ and calls it through the nvn_effects_* functions below.

Hand-written, game-free cases (tests/engine_diff/*.cases), each output byte for byte its .want, but for "# " lines (a
stop's text, which the format leaves out of the comparison):
  - binds: uniform, storage, texture, image and sampler binds by one call and by an array; one slot bound twice (the last
    wins); stage 5; slots no state holds; stores over the case's memory (W lines) and x0;
  - handle: DeviceGetTextureHandle, DeviceGetImageHandle and DeviceGetSeparateSamplerHandle, each call's =<hex> the value
    NVN's rule gives (written from the rule: id | sampler << 20, both ids' signs extended, texture 0 no handle), then
    the binds of those handles;
  - dispatch: each dispatch's D line, its program the bound program object's guest address, its binds compute's alone;
  - unsupported: a call the harness does not cover skips its case (exit 0, counted skipped), a call that stops the game
    ends its case with "stop <proc>", and the next case runs as any other.
Then handle_formula_broken: the same build over a copy of host/nvn_native.c whose texture handle drops the ids' signs
(each read as unsigned) must fail handle.cases with a "ret DeviceGetTextureHandle" line and exit 1: the returns are
compared.

python -I -B tests/test_engine_diff.py [--cc clang] [--cxx clang++]
python -I -B tests/test_engine_diff.py --build <exe>   (only builds nvn_effects, for a run over other case files:
    nvn_effects --cases <file> --out <file>)
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
CASES = ROOT / "tests" / "engine_diff"
WINDOWS = os.name == "nt"
CREATION = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if WINDOWS else 0
# (case file: what its summary line must say)
RUNS = {
    "binds": "2 cases, 0 skipped (unsupported), 0 stopped, 0 failed",
    "handle": "1 cases, 0 skipped (unsupported), 0 stopped, 0 failed",
    "dispatch": "1 cases, 0 skipped (unsupported), 0 stopped, 0 failed",
    "compute": "1 cases, 0 skipped (unsupported), 0 stopped, 0 failed",
    "unsupported": "3 cases, 1 skipped (unsupported), 1 stopped, 0 failed",
}
# (host/nvn_native.c's texture handle, and the same with both ids read as unsigned: the plausible slip the check plants)
HANDLE_RULE = "RET(t ? (uint64_t)t | (uint64_t)s << 20 : 0);"
HANDLE_BROKEN = "RET(t ? (uint64_t)(uint32_t)t | (uint64_t)(uint32_t)s << 20 : 0);"

# The NV(...) functions the harness covers, by the case format's names (NVN's, without "nvn" and "CommandBuffer")
PROCS = (
    ("BindUniformBuffer", "nvnCommandBufferBindUniformBuffer"),
    ("BindUniformBuffers", "nvnCommandBufferBindUniformBuffers"),
    ("BindUniformBuffersDeferred", "nvnCommandBufferBindUniformBuffersDeferred"),
    ("BindStorageBuffer", "nvnCommandBufferBindStorageBuffer"),
    ("BindStorageBuffers", "nvnCommandBufferBindStorageBuffers"),
    ("BindStorageBuffersDeferred", "nvnCommandBufferBindStorageBuffersDeferred"),
    ("BindTexture", "nvnCommandBufferBindTexture"),
    ("BindTextures", "nvnCommandBufferBindTextures"),
    ("BindTexturesDeferred", "nvnCommandBufferBindTexturesDeferred"),
    ("BindImage", "nvnCommandBufferBindImage"),
    ("BindImages", "nvnCommandBufferBindImages"),
    ("BindImagesDeferred", "nvnCommandBufferBindImagesDeferred"),
    ("BindSeparateSampler", "nvnCommandBufferBindSeparateSampler"),
    ("BindSeparateSamplers", "nvnCommandBufferBindSeparateSamplers"),
    ("BindSeparateSamplersDeferred", "nvnCommandBufferBindSeparateSamplersDeferred"),
    ("DeviceGetTextureHandle", "nvnDeviceGetTextureHandle"),
    ("DeviceGetImageHandle", "nvnDeviceGetImageHandle"),
    ("DeviceGetSeparateSamplerHandle", "nvnDeviceGetSeparateSamplerHandle"),
    ("DispatchCompute", "nvnCommandBufferDispatchCompute"),
    ("DispatchComputeIndirect", "nvnCommandBufferDispatchComputeIndirect"),
    ("BindProgram", "nvnCommandBufferBindProgram"),
    ("Barrier", "nvnCommandBufferBarrier"),
    ("SignalEvent", "nvnCommandBufferSignalEvent"),
    ("WaitEvent", "nvnCommandBufferWaitEvent"),
    ("ReportCounter", "nvnCommandBufferReportCounter"),
    ("CopyTextureToTexture", "nvnCommandBufferCopyTextureToTexture"),
    ("BeginRecording", "nvnCommandBufferBeginRecording"),
    ("EndRecording", "nvnCommandBufferEndRecording"),
    ("Finalize", "nvnCommandBufferFinalize"),
    ("Initialize", "nvnCommandBufferInitialize"),
    ("AddControlMemory", "nvnCommandBufferAddControlMemory"),
    ("AddCommandMemory", "nvnCommandBufferAddCommandMemory"),
    ("SetRecordingMode", "nvnCommandBufferSetRecordingMode"),
    ("SetMemoryCallback", "nvnCommandBufferSetMemoryCallback"),
    ("SetMemoryCallbackData", "nvnCommandBufferSetMemoryCallbackData"),
    ("SetCommandMemoryCallbackEnabled", "nvnCommandBufferSetCommandMemoryCallbackEnabled"),
    ("GetControlMemoryUsed", "nvnCommandBufferGetControlMemoryUsed"),
    ("GetCommandMemoryUsed", "nvnCommandBufferGetCommandMemoryUsed"),
    ("QueueSubmitCommands", "nvnQueueSubmitCommands"),
    ("QueueFlush", "nvnQueueFlush"),
    ("QueueFenceSync", "nvnQueueFenceSync"),
    ("SyncWait", "nvnSyncWait"),
    ("SetComputeOverlapMode", "nvnCommandBufferSetComputeOverlapMode"),
    ("MemoryPoolGetFlags", "nvnMemoryPoolGetFlags"),
    ("MemoryPoolFlushMappedRange", "nvnMemoryPoolFlushMappedRange"),
)

WINDOW = r'''/* (tests/test_engine_diff.py writes this file: host/nvn_native.c's own recorder code over a guest window) */
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (Linux: host/posix's) */
#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif
#include "rx_nvn.h"

typedef struct { uint64_t x[32]; uint8_t vreg[32][16]; } Ctx;
#define RET(v) (c->x[0] = (uint64_t)(v))

/* ---- the guest window: the real one's size, reserved; a grain made usable when first touched (so a byte no case
   gives reads 0), and the grains touched zeroed for the next case ---- */
#define HOS_SPACE_END 0x8000000000ull
#define GRAIN 0x10000ull
#define MAX_GRAINS 65536
static uint8_t *A64_MEM;
#define GP(a) ((void *)(A64_MEM + (a)))
#define G64(a) (*(uint64_t *)GP(a))
@RANGE@
static uint64_t grains[MAX_GRAINS];
static volatile int ngrains;
static int touch(uintptr_t at) {   /* (a fault's address: 1 when it lies in the window and its grain is usable now) */
    const uintptr_t m = (uintptr_t)A64_MEM;
    if (!m || at < m || at - m >= HOS_SPACE_END || ngrains == MAX_GRAINS) return 0;
    const uint64_t g = (uint64_t)(at - m) & ~(GRAIN - 1);
#ifdef _WIN32
    if (!VirtualAlloc(A64_MEM + g, GRAIN, MEM_COMMIT, PAGE_READWRITE)) return 0;
#else
    if (mprotect(A64_MEM + g, GRAIN, PROT_READ | PROT_WRITE)) return 0;
#endif
    grains[ngrains++] = g;
    return 1;
}
#ifdef _WIN32
static LONG WINAPI fault(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        touch((uintptr_t)e->ExceptionRecord->ExceptionInformation[1]))
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
static void fault(int sig, siginfo_t *si, void *u) {
    (void)u;
    if (!touch((uintptr_t)si->si_addr)) signal(sig, SIG_DFL);   /* (outside the window: the fault again, unhandled) */
}
#endif

/* ---- the stop: die's line kept, back to the call ---- */
static jmp_buf died;
static int dying;
static char died_line[512];
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(died_line, sizeof died_line, fmt, ap);
    va_end(ap);
    if (dying) longjmp(died, 1);
    fprintf(stderr, "nvn_effects: stopped outside a call: %s\n", died_line);
    exit(3);
}
static void hos_log(const char *fmt, ...) { (void)fmt; }
/* (no guest thread: HOS_NVN_WATCH_TEX's watch walks no frame) */
static void hos_ctx_stack(Ctx *c, uint64_t *a, uint64_t *n) { (void)c; *a = 0, *n = 0; }
static int hos_mem_region(uint64_t a, uint64_t n) { (void)a, (void)n; return 0; }

/* ---- the recorder's lower level: a pool of malloc'd blocks, one recording buffer for every command buffer ---- */
#define POOL_MAX 26
static volatile LONG64 seg_bytes, seg_count;
static int pool_off(void) { return 0; }
static unsigned pool_class(size_t n) { (void)n; return 0; }
static void *pool_get(size_t n, unsigned *cls, const char *what) {
    (void)what;
    *cls = 0;
    void *b = malloc(n);
    if (!b) exit(4);
    return b;
}
static void pool_put(void *b, unsigned cls) { (void)cls; free(b); }
@TYPES@
static cmd_rec host_rec;
static cmd_rec *cmd_host(nvn_cmd *o) { (void)o; return &host_rec; }
static void cmd_adopt(nvn_cmd *o) { o->slot = 1; }
static void cmd_release(nvn_cmd *o) { o->slot = 0; }
static void release_copies(uint64_t lo, uint64_t hi) { (void)lo; (void)hi; }
static int nvn_sites_on(void) { return 0; }
static void census_site_rec(nvn_cmd *o, uint64_t site) { (void)o; (void)site; }
int nvn_gpu_read(uint64_t g, void *d, uint64_t n) { (void)g; (void)d; (void)n; return 0; }
int nvn_gpu_write(uint64_t g, const void *s, uint64_t n) { (void)g; (void)s; (void)n; return 0; }
static int cond_on_cpu_timeline(void) { return 0; }
#define COND_FLAGS 1
static uint64_t cond_flags[COND_FLAGS];
static void *gw(uint64_t a, uint64_t n);
static void die(const char *fmt, ...);
static void tex_copy(const nvn_tex **dst, uint64_t t) {
    if (!t) { *dst = NULL; return; }
    const nvn_tex *o = (const nvn_tex *)gw(t, sizeof(nvn_tex));
    if (!o->serial) die("recording refers to an uninitialized texture object %#llx", (unsigned long long)t);
    *dst = o;
}
@NVN@
NV(nvnCommandBufferEndRecording) {
    nvn_cmd *o = CB(P(0));
    uint8_t *p = cmd_alloc(o, 8);
    put_hdr(p, NOP_END, 8);
    o->hw_used -= 8;
    o->recording = 0;
    o->ctl_used += 64;
    RET(1);
}
NV(nvnQueueSubmitCommands) {
    nvn_queue *q = (nvn_queue *)P(0);
    const int n = I(1);
    if (n < 0 || n > 64) die("submit of %d handles", n);
    (void)PN(2, 8 * (size_t)n);
    q->submits++;
}
NV(nvnQueueFlush) {}
NV(nvnQueueFenceSync) {
    (void)P(0);
    nvn_sync *s = (nvn_sync *)P(1);
    s->fenced = 1;
    s->fence = 1;
}
NV(nvnSyncWait) {
    const nvn_sync *s = (const nvn_sync *)P(0);
    if (!s->fenced) { RET(NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); return; }
    RET(NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
}

/* ---- what nvn_effects.cpp calls ---- */
typedef void (*Entry)(Ctx *, void *);
static const struct { const char *name; Entry fn; } PROCS[] = {
@PROCS@
};
int nvn_effects_open(void) {
#ifdef _WIN32
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    A64_MEM = (uint8_t *)VirtualAlloc(NULL, HOS_SPACE_END, MEM_RESERVE, PAGE_NOACCESS);
    return A64_MEM && AddVectoredExceptionHandler(1, fault);
#else
    void *m = mmap(NULL, HOS_SPACE_END, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (m == MAP_FAILED) return 0;
    A64_MEM = (uint8_t *)m;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    return !sigaction(SIGSEGV, &sa, NULL) && !sigaction(SIGBUS, &sa, NULL);
#endif
}
void nvn_effects_reset(void) {   /* (a case's start: every byte of the window 0, no record) */
    for (int i = 0; i < ngrains; i++) memset(A64_MEM + grains[i], 0, GRAIN);
    host_rec.cur = host_rec.seg;
}
int nvn_effects_write(uint64_t a, const uint8_t *bytes, size_t n) {   /* (0: not all in the window) */
    void *p = hos_guest_range(a, n);
    if (!p) return 0;
    memcpy(p, bytes, n);
    return 1;
}
/* one call: 0 made (*ret: x0 at its return); 1 not one the harness covers; 2 it stopped the game (line: the stop's line) */
int nvn_effects_call(const char *proc, const uint64_t *x, const uint32_t *s, uint64_t *ret, char *line, size_t cap) {
    Entry fn = NULL;
    for (size_t i = 0; i < sizeof PROCS / sizeof PROCS[0]; i++) if (!strcmp(PROCS[i].name, proc)) fn = PROCS[i].fn;
    if (!fn) return 1;
    Ctx c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 8; i++) c.x[i] = x[i], memcpy(c.vreg[i], &s[i], 4);
    volatile int stopped = 0;
    died_line[0] = 0;
    dying = 1;
    if (setjmp(died)) stopped = 1;
    else fn(&c, NULL);
    dying = 0;
    if (stopped) snprintf(line, cap, "%s", died_line);
    *ret = c.x[0];
    return stopped ? 2 : 0;
}
const uint8_t *nvn_effects_records(size_t *n) {   /* (the records since the case's start) */
    *n = host_rec.seg ? (size_t)(host_rec.cur - host_rec.seg) : 0;
    return host_rec.seg;
}
uint64_t nvn_effects_guest(const void *p) { return p ? (uint64_t)((const uint8_t *)p - A64_MEM) : 0; }
'''


def window_source(nvn=None):
    """The C file: the window around host/nvn_native.c's code cut from nvn (default: the file's text)"""
    nvn = nvn if nvn is not None else (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    hos = (ROOT / "host" / "hos.h").read_text(encoding="utf-8")
    types = "\n".join((between(nvn, "#define OP_RESERVE", "\n"), between(nvn, "typedef struct { uint64_t owner;", "\n")))
    parts = [
        between(nvn, "#define NV(name)", "\n"),
        between(nvn, "#define NVN_OBJ_MIN", "\n"),
        block(nvn, "static void *gw(uint64_t a, uint64_t n) {"),
        between(nvn, "#define P(i) ", "#define BOOL(i)"),   # (P, PN, I, U32, U64)
        between(nvn, "#define CB(p) ", "\n"),
        block(nvn, "static void put_hdr("),
        block(nvn, "static void cmd_reserve_rec("),
        block(nvn, "static uint8_t *cmd_alloc("),
        block(nvn, "static void hw_fix("),
        block(nvn, "static void *rec(nvn_cmd *o, uint32_t op, size_t payload) {"),
        between(nvn, "#define REC(o, OP, T)", "\n"),
        between(nvn, "#define RECN(", "\n"),
        block(nvn, "static const void *bind_span("),
        between(nvn, "static void bind_buf(", "static void bind_handles("),   # (bind_buf(s), deferred, their entries)
        between(nvn, "static void bind_handles(", "static void stencil("),   # (bind_handles, the watch, the entries)
        block(nvn, "static int no_pool("),
        block(nvn, "NV(nvnMemoryPoolGetFlags) {"),
        between(nvn, "NV(nvnMemoryPoolFlushMappedRange)", "\n"),
        block(nvn, "NV(nvnCommandBufferInitialize) {"),
        block(nvn, "NV(nvnCommandBufferFinalize) {"),
        between(nvn, "NV(nvnCommandBufferSetMemoryCallback)", "\n"),
        between(nvn, "NV(nvnCommandBufferSetMemoryCallbackData)", "\n"),
        between(nvn, "NV(nvnCommandBufferSetCommandMemoryCallbackEnabled)", "\n"),
        block(nvn, "NV(nvnCommandBufferAddCommandMemory) {"),
        block(nvn, "NV(nvnCommandBufferAddControlMemory) {"),
        between(nvn, "NV(nvnCommandBufferGetControlMemoryUsed)", "\n"),
        between(nvn, "NV(nvnCommandBufferGetCommandMemoryUsed)", "\n"),
        block(nvn, "NV(nvnCommandBufferBeginRecording) {"),
        block(nvn, "NV(nvnCommandBufferSignalEvent) {"),
        block(nvn, "NV(nvnCommandBufferWaitEvent) {"),
        block(nvn, "NV(nvnCommandBufferReportCounter) {"),
        block(nvn, "static void set_view("),
        block(nvn, "NV(nvnCommandBufferCopyTextureToTexture) {"),
        block(nvn, "NV(nvnDeviceGetTextureHandle) {"),
        between(nvn, "NV(nvnDeviceGetImageHandle)", "\n"),
        between(nvn, "NV(nvnDeviceGetSeparateSamplerHandle)", "\n"),
        block(nvn, "NV(nvnCommandBufferBindProgram) {"),
        block(nvn, "NV(nvnCommandBufferDispatchCompute) {"),
        between(nvn, "NV(nvnCommandBufferDispatchComputeIndirect)", "\n"),
        between(nvn, "NV(nvnCommandBufferBarrier)", "\n"),
        between(nvn, "NV(nvnCommandBufferSetRecordingMode)", "\n"),
        between(nvn, "NV(nvnCommandBufferSetComputeOverlapMode)", "\n"),
    ]
    procs = "\n".join('    {"%s", n_%s},' % p for p in PROCS)
    return (WINDOW.replace("@RANGE@", block(hos, "static inline void *hos_guest_range(uint64_t a, uint64_t n) {"))
            .replace("@TYPES@", types).replace("@NVN@", "\n".join(parts)).replace("@PROCS@", procs))


def tool(name):
    path = shutil.which(name)
    if not path:
        sys.exit("compiler not found: " + name)
    return path


def run(cmd, env, what):
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=600, creationflags=CREATION)
    if r.returncode:
        print(r.stdout + r.stderr, end="")
        sys.exit("FAIL: " + what)


def build(cc, cxx, env, folder, exes):
    """nvn_effects at each exe of {exe: host/nvn_native.c's text (None: the file's)}: the cut (C) and the harness,
    draw_tuple.cpp and vk_state_apply.cpp (C++, compiled once)"""
    c_flags = ["-std=gnu11", "-O2", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-function",
               "-Wno-unused-parameter", "-I" + str(ROOT / "gpu" / "render")]
    if not WINDOWS:
        c_flags += ["-I" + str(ROOT / "host" / "posix"), "-pthread"]
    cxx_objs = []
    for src in (CASES / "nvn_effects.cpp", VK / "draw_tuple.cpp", VK / "vk_state_apply.cpp"):
        obj = folder / (src.stem + ".o")
        run([cxx, "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-I" + str(VK), "-c", str(src), "-o", str(obj)],
            env, src.name + " does not compile")
        cxx_objs.append(str(obj))
    for k, (exe, nvn) in enumerate(exes.items()):
        window = folder / ("nvn_window%d.c" % k)
        window.write_text(window_source(nvn), encoding="utf-8")
        obj = folder / ("nvn_window%d.o" % k)
        run([cc] + c_flags + ["-c", str(window), "-o", str(obj)], env, "the cut of host/nvn_native.c does not compile")
        run([cxx] + cxx_objs + [str(obj), "-o", str(exe)] + ([] if WINDOWS else ["-pthread"]), env,
            "nvn_effects does not link")


def effects(exe, name, folder, env):
    """nvn_effects over tests/engine_diff/<name>.cases: (exit code, what it said, its output without "# " lines)"""
    out = folder / (name + ".out")
    r = subprocess.run([str(exe), "--cases", str(CASES / (name + ".cases")), "--out", str(out)],
                       capture_output=True, text=True, env=env, timeout=120, creationflags=CREATION)
    return r.returncode, (r.stdout + r.stderr).strip(), uncommented(out.read_bytes() if out.exists() else b"")


def uncommented(text):
    return b"".join(line for line in text.replace(b"\r\n", b"\n").splitlines(keepends=True) if not line.startswith(b"# "))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"), help="GCC/Clang C compiler")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    parser.add_argument("--build", metavar="EXE", help="only build nvn_effects at EXE")
    args = parser.parse_args()
    cc, cxx = tool(args.cc), tool(args.cxx)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-engine-diff-") as tmp:
        folder = Path(tmp)
        if args.build:
            build(cc, cxx, env, folder, {Path(args.build).resolve(): None})
            print("built " + args.build)
            return
        exe = folder / ("nvn_effects.exe" if WINDOWS else "nvn_effects")
        broken = folder / ("nvn_effects_broken.exe" if WINDOWS else "nvn_effects_broken")
        nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
        if nvn.count(HANDLE_RULE) != 1:
            sys.exit("FAIL: host/nvn_native.c's texture handle is not \"%s\" (once): update HANDLE_RULE and "
                     "HANDLE_BROKEN" % HANDLE_RULE)
        build(cc, cxx, env, folder, {exe: nvn, broken: nvn.replace(HANDLE_RULE, HANDLE_BROKEN)})
        failed = 0
        for name, summary in RUNS.items():
            code, said, got = effects(exe, name, folder, env)
            want = uncommented((CASES / (name + ".want")).read_bytes())
            if code or summary not in said:
                failed += 1
                print("FAIL: %s: exit %d, not \"%s\": %s" % (name, code, summary, said))
            elif got != want:
                failed += 1
                print("FAIL: %s: the output is not %s.want:\n--- got\n%s--- want\n%s" % (
                    name, name, got.decode("utf-8", "replace"), want.decode("utf-8", "replace")))
            else:
                print("PASS: %s (%s)" % (name, re.sub(r"^nvn_effects: ", "", said)))
        code, said, got = effects(broken, "handle", folder, env)
        if code == 1 and "1 failed" in said and b"\nret DeviceGetTextureHandle want=" in got:
            print("PASS: handle_formula_broken (%s)" % re.sub(r"^nvn_effects: ", "", said))
        else:
            failed += 1
            print("FAIL: handle_formula_broken: unsigned ids in the texture handle were not caught (exit %d): %s\n%s"
                  % (code, said, got.decode("utf-8", "replace")))
    if failed:
        sys.exit("FAIL: %d of %d checks" % (failed, len(RUNS) + 1))


if __name__ == "__main__":
    main()
