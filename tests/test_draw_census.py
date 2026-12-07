"""The draw-tuple census (gpu/vk/census.{h,cpp}, RX_VK_CENSUS) and the recording sites it keys on (host/nvn_native.c,
HOS_NVN_SITES), game-free.

- The census: tests/draw_census_test.cpp, compiled with gpu/vk/census.cpp, draw_tuple.cpp (the merged encoder: the census
  writes tuple::op_hash, never a hash of its own) and vk_direct_ctx.cpp, one case a process:
  - paths_nest_and_pop: site ops at depth 0, 1, 2 and past 4 with their returns: each note on its path;
  - queues_keep_their_paths: two states' sites and notes interleaved on one thread: each on its own path;
  - windows_every_300: 601 presents write 2 windows, counts per window, a context whose thread ended included;
  - off_costs_no_note (RX_VK_CENSUS unset, and "off"): nothing allocated, no context, no file.
- The sites (Review Focus 1, site_op_absent_when_off): nvnCommandBufferBeginRecording, EndRecording's head (to its copy)
  and inline_recording (CallCommands / CopyCommands) cut out of host/nvn_native.c with tests/srccut.py, with the command
  buffer allocator they use, record a callee and a caller that calls it twice. Main's text of those three is held below
  (main 7a014436, which has no census) and compiled into the same fixture:
  - HOS_NVN_SITES unset: every recorded byte and every GetCommandMemoryUsed answer is main's;
  - HOS_NVN_SITES=1: each recording's first record after BEGIN is NOP_CENSUS_SITE holding its BeginRecording x30 and its
    last before END one holding 0, the callee's pair nested in the caller at each call; with those records taken out the
    bytes are main's, and GetCommandMemoryUsed answers as main's (the game sizes heaps from it).

python -I -B tests/test_draw_census.py [--cc clang] [--cxx clang++]
"""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))   # (python -I leaves the check's own folder off the path)
from srccut import between, block  # noqa: E402

RUN_ALL_ARGS = ["--cc", "{cc}", "--cxx", "{cxx}"]

ROOT = Path(__file__).resolve().parents[1]
VK = ROOT / "gpu" / "vk"
WINDOWS = os.name == "nt"
CREATION = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if WINDOWS else 0
CENSUS_CASES = ("paths_nest_and_pop", "queues_keep_their_paths", "windows_every_300", "off_costs_no_note")

# (main 7a014436's text of what the fixture cuts: the recording before the census)
MAIN_BEGIN = r'''NV(nvnCommandBufferBeginRecording) {
    nvn_cmd *o = CB(P(0));
    if (o->recording) hos_log("nvn: BeginRecording while recording");
    o->recording = 1;
    cmd_rec *r = cmd_host(o);
    r->cur = r->seg;
    o->rec_start = o->cmd_used;
    uint8_t *p = cmd_alloc(o, 8);
    put_hdr(p, NOP_BEGIN, 8);
    o->hw_used -= 8;   /* BEGIN / END have no hardware equivalent */
    o->hw_start = o->hw_used;
}'''
MAIN_END = r'''NV(nvnCommandBufferEndRecording) {
#ifdef TRACY_ENABLE
    HT_ZONE(tz, "nvnCommandBufferEndRecording");   /* (the recorded commands' copy) */
    HT_ZONE_TEXTF(tz, "lr %#llx", (unsigned long long)c->x[30]);
#endif
    nvn_cmd *o = CB(P(0));
    uint8_t *p = cmd_alloc(o, 8);
    put_hdr(p, NOP_END, 8);
    o->hw_used -= 8;
    o->recording = 0;
'''
MAIN_INLINE = r'''static void inline_recording(nvn_cmd *o, uint64_t h) {
    check_handle(h);
    const copy_prefix *pre = (const copy_prefix *)(uintptr_t)h - 1;
    const size_t total = (size_t)pre->bytes - sizeof *pre;   /* BEGIN, the records, END: the records in one copy */
    if (total <= 16) return;
    const size_t n = total - 16;
    cmd_rec *r = cmd_host(o);
    cmd_reserve_rec(r, n);
    memcpy(r->cur, (const uint8_t *)(uintptr_t)h + 8, n);
    r->cur += n;
    o->cmd_used += n;
    o->hw_used += n;
    o->last_rec = 0;
}'''

FIXTURE = r'''#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>   /* (Linux: host/posix's) */
#include "rx_nvn.h"
#include "longshot_env.h"

typedef struct { uint64_t x[32]; } Ctx;
#define WINDOW 0x10000ull
static uint8_t *A64_MEM;
#define GP(a) ((void *)(A64_MEM + (a)))
#define HOS_SPACE_END WINDOW
@RANGE@
#define RET(v) (c->x[0] = (uint64_t)(v))
static void die(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "FAIL: stopped: ");
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    exit(3);
}
static void hos_log(const char *fmt, ...) { (void)fmt; }

/* ---- the allocator's lower level: malloc'd blocks ---- */
#define POOL_MAX 26
static volatile LONG64 seg_bytes, seg_count;
static int pool_off(void) { return 0; }
static unsigned pool_class(size_t n) { (void)n; return 0; }
static void *pool_get(size_t n, unsigned *cls, const char *what) {
    (void)what;
    *cls = 0;
    void *b = calloc(1, n);
    if (!b) exit(4);
    return b;
}
static void pool_put(void *b, unsigned cls) { (void)cls; free(b); }
@TYPES@
#define CMD_CALLEE 0x1000ull   /* (the command buffer objects, in the window as the game's are) */
#define CMD_CALLER 0x2000ull
static cmd_rec recs[2];
static cmd_rec *cmd_host(nvn_cmd *o) { return o == (nvn_cmd *)GP(CMD_CALLEE) ? &recs[0] : &recs[1]; }
static void check_handle(uint64_t h) { (void)h; }
@NVN@
}

/* one call of an entry, x0 the command buffer, x30 its return address; x0 after it */
static uint64_t call(void (*fn)(Ctx *, void *), uint64_t cb, uint64_t lr) {
    Ctx c;
    memset(&c, 0, sizeof c);
    c.x[0] = cb, c.x[30] = lr;
    fn(&c, NULL);
    return c.x[0];
}
/* a draw's record, its hardware size hw as the real encoding's */
static void draw_rec(uint64_t cb, uint8_t fill, uint64_t hw) {
    nvn_cmd *o = (nvn_cmd *)GP(cb);
    uint8_t *p = cmd_alloc(o, 32);
    put_hdr(p, NOP_DRAW, 32);
    memset(p + 8, fill, 24);
    hw_fix(o, hw);
}
static void used(const char *when, uint64_t cb) {
    printf("used %s %llu\n", when, (unsigned long long)call(n_nvnCommandBufferGetCommandMemoryUsed, cb, 0));
}
static void dump(const char *what, const cmd_rec *r) {
    printf("bytes %s ", what);
    for (const uint8_t *p = r->seg; p < r->cur; p++) printf("%02x", *p);
    printf("\n");
}
int main(void) {
    printf("op begin %d\nop end %d\nop draw %d\nop site %d\n", NOP_BEGIN, NOP_END, NOP_DRAW, NOP_CENSUS_SITE);
    A64_MEM = (uint8_t *)calloc(1, WINDOW);
    nvn_cmd *a = (nvn_cmd *)GP(CMD_CALLEE), *b = (nvn_cmd *)GP(CMD_CALLER);
    a->game_size = b->game_size = 1u << 20;
    call(n_nvnCommandBufferBeginRecording, CMD_CALLEE, 0x80293b14);
    used("callee-begun", CMD_CALLEE);
    draw_rec(CMD_CALLEE, 0x11, 12);
    draw_rec(CMD_CALLEE, 0x22, 20);
    call(n_nvnCommandBufferEndRecording, CMD_CALLEE, 0x80293b40);
    used("callee-ended", CMD_CALLEE);
    dump("callee", &recs[0]);
    /* the handle, as EndRecording's flatten makes it: a prefix, then BEGIN to END */
    const size_t n = (size_t)(recs[0].cur - recs[0].seg);
    copy_prefix *pre = (copy_prefix *)calloc(1, sizeof *pre + n);
    pre->bytes = sizeof *pre + n;
    memcpy(pre + 1, recs[0].seg, n);
    const uint64_t h = (uint64_t)(uintptr_t)(pre + 1);
    call(n_nvnCommandBufferBeginRecording, CMD_CALLER, 0x8007b0c8);
    used("caller-begun", CMD_CALLER);
    draw_rec(CMD_CALLER, 0x33, 16);
    inline_recording(b, h);
    used("caller-called", CMD_CALLER);
    inline_recording(b, h);
    draw_rec(CMD_CALLER, 0x44, 8);
    used("caller-called-twice", CMD_CALLER);
    call(n_nvnCommandBufferEndRecording, CMD_CALLER, 0x8007b0f0);
    used("caller-ended", CMD_CALLER);
    dump("caller", &recs[1]);
    return 0;
}
'''

def tool(name):
    path = shutil.which(name)
    if not path:
        sys.exit("compiler not found: " + name)
    return path


def run(cmd, env, what):
    r = subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=180, creationflags=CREATION)
    if r.returncode:
        print(r.stdout + r.stderr, end="")
        sys.exit("FAIL: " + what)
    return r.stdout


def check_census(cxx, env, folder):
    exe = folder / ("draw_census.exe" if WINDOWS else "draw_census")
    run([cxx, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + str(VK), "-I" + str(VK / "compat"),
         str(ROOT / "tests" / "draw_census_test.cpp"), str(VK / "census.cpp"), str(VK / "draw_tuple.cpp"),
         str(VK / "vk_direct_ctx.cpp"), "-o", str(exe)], env, "draw_census_test.cpp does not compile")
    runs = [(case, "file") for case in CENSUS_CASES if case != "off_costs_no_note"]
    runs += [("off_costs_no_note", None), ("off_costs_no_note", "off")]
    failed = 0
    for i, (case, switch) in enumerate(runs):
        out_file = folder / ("census-%d.txt" % i)
        case_env = {k: v for k, v in env.items() if k != "RX_VK_CENSUS"}
        if switch == "file":
            case_env["RX_VK_CENSUS"] = str(out_file)
        elif switch:
            case_env["RX_VK_CENSUS"] = switch
        r = subprocess.run([str(exe), case, str(out_file)], capture_output=True, text=True, env=case_env, timeout=60,
                           creationflags=CREATION)
        out = (r.stdout + r.stderr).strip()
        print(out or "FAIL: %s: no output (exit %d)" % (case, r.returncode))
        failed += r.returncode != 0 or not out.endswith("PASS: " + case)
    if failed:
        sys.exit("FAIL: %d of %d census runs" % (failed, len(runs)))


def fixture_source(main):
    nvn = (ROOT / "host" / "nvn_native.c").read_text(encoding="utf-8")
    hos = (ROOT / "host" / "hos.h").read_text(encoding="utf-8")
    types = "\n".join((between(nvn, "#define OP_RESERVE", "\n"), between(nvn, "typedef struct { uint64_t owner;", "\n"),
                       between(nvn, "typedef struct { uint64_t magic, bytes, cls; } copy_prefix;", "\n")))
    parts = [
        between(nvn, "#define NV(name)", "\n"),
        between(nvn, "#define NVN_OBJ_MIN", "\n"),
        block(nvn, "static void *gw(uint64_t a, uint64_t n) {"),
        between(nvn, "#define P(i) ", "#define BOOL(i)"),
        between(nvn, "#define CB(p) ", "\n"),
        block(nvn, "static void put_hdr("),
        block(nvn, "static void cmd_reserve_rec("),
        block(nvn, "static uint8_t *cmd_alloc("),
        block(nvn, "static void hw_fix("),
        between(nvn, "NV(nvnCommandBufferGetCommandMemoryUsed)", "\n"),
    ]
    if main:
        parts += [MAIN_BEGIN, MAIN_INLINE, MAIN_END]
    else:
        parts += [
            between(nvn, "static int nvn_sites_on(void)", "\n"),
            block(nvn, "static void census_site_rec("),
            block(nvn, "NV(nvnCommandBufferBeginRecording) {"),
            block(nvn, "static void inline_recording("),
            between(nvn, "NV(nvnCommandBufferEndRecording) {", "    const cmd_rec *r = cmd_host(o);"),
        ]
    # (EndRecording's head is the last part: the fixture closes it)
    return (FIXTURE.replace("@RANGE@", block(hos, "static inline void *hos_guest_range(uint64_t a, uint64_t n) {"))
            .replace("@TYPES@", types).replace("@NVN@", "\n".join(parts)))


def records(hex_bytes):
    """A recording's records: (op, payload bytes)"""
    raw, out, at = bytes.fromhex(hex_bytes), [], 0
    while at < len(raw):
        op, size = struct.unpack_from("<II", raw, at)
        if size < 8 or size & 7 or at + size > len(raw):
            sys.exit("FAIL: a corrupt record at %d (op %d size %d)" % (at, op, size))
        out.append((op, raw[at + 8:at + size]))
        at += size
    return out


def fixture_run(cc, env, folder, name, main, sites):
    src = folder / (name + ".c")
    exe = folder / (name + (".exe" if WINDOWS else ""))
    if not exe.exists():
        src.write_text(fixture_source(main), encoding="utf-8")
        cmd = [cc, "-std=gnu11", "-O1", "-fno-strict-aliasing", "-Wall", "-Wextra", "-Wno-unused-function",
               "-Wno-unused-parameter", "-I" + str(ROOT / "gpu" / "render"), "-I" + str(VK / "compat")]
        if not WINDOWS:
            cmd += ["-I" + str(ROOT / "host" / "posix"), "-pthread"]
        run(cmd + [str(src), "-o", str(exe)], env, "the recording fixture (%s) does not compile" % name)
    run_env = {k: v for k, v in env.items() if k != "HOS_NVN_SITES"}
    if sites:
        run_env["HOS_NVN_SITES"] = "1"
    out = {}
    for line in run([str(exe)], run_env, "the recording fixture (%s) does not run" % name).splitlines():
        kind, what, value = line.split(" ", 2)
        out[kind + " " + what] = value
    return out


def check_sites(cc, env, folder):
    from_main = fixture_run(cc, env, folder, "rec_main", True, False)
    off = fixture_run(cc, env, folder, "rec_branch", False, False)
    on = fixture_run(cc, env, folder, "rec_branch", False, True)
    begin_op, end_op, draw_op, site_op = (int(on["op " + k]) for k in ("begin", "end", "draw", "site"))
    bad = [k for k in sorted(from_main) if off.get(k) != from_main[k]]
    if bad or set(off) != set(from_main):
        sys.exit("FAIL: site_op_absent_when_off: HOS_NVN_SITES unset, these differ from main's: %s" % (bad or "the lines"))
    print("PASS: site_op_absent_when_off: HOS_NVN_SITES unset, the recordings' bytes and GetCommandMemoryUsed are main's")

    def site(value):
        return (site_op, struct.pack("<Q", value))
    callee_lr, caller_lr = 0x80293b14, 0x8007b0c8
    callee = records(on["bytes callee"])
    want_callee = [begin_op, site(callee_lr), draw_op, draw_op, site(0), end_op]
    caller = records(on["bytes caller"])
    nested = [site(callee_lr), draw_op, draw_op, site(0)]
    want_caller = [begin_op, site(caller_lr), draw_op] + nested + nested + [draw_op, site(0), end_op]

    def shape(recs):
        return [r if r[0] == site_op else r[0] for r in recs]
    for name, got, want in (("callee", callee, want_callee), ("caller", caller, want_caller)):
        if shape(got) != want:
            sys.exit("FAIL: sites_recorded: the %s's records are %s, not %s" % (name, shape(got), want))
        plain = b"".join(struct.pack("<II", op, 8 + len(p)) + p for op, p in got if op != site_op)
        if plain.hex() != from_main["bytes " + name]:
            sys.exit("FAIL: sites_recorded: the %s's records without the site ops are not main's" % name)
    used = {k: v for k, v in on.items() if k.startswith("used ")}
    if any(from_main[k] != v for k, v in used.items()):
        sys.exit("FAIL: sites_recorded: GetCommandMemoryUsed with HOS_NVN_SITES=1 is %s, main's %s" % (
            used, {k: from_main[k] for k in used}))
    print("PASS: sites_recorded: HOS_NVN_SITES=1, each recording's site first and 0 last, a callee's pair nested at each "
          "call, the rest main's bytes, GetCommandMemoryUsed main's")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"), help="GCC/Clang C compiler")
    parser.add_argument("--cxx", default=os.environ.get("CXX", "clang++"), help="GCC/Clang C++ compiler")
    args = parser.parse_args()
    cc, cxx = tool(args.cc), tool(args.cxx)
    env = dict(os.environ)
    env["PATH"] = str(Path(cxx).parent) + os.pathsep + env.get("PATH", "")   # (llvm-mingw's runtime DLLs beside it)
    with tempfile.TemporaryDirectory(prefix="longshot-draw-census-") as tmp:
        check_census(cxx, env, Path(tmp))
        check_sites(cc, env, Path(tmp))


if __name__ == "__main__":
    main()
