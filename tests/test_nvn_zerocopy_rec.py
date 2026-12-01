"""Unit tests for HOS_NVN_ZEROCOPY_REC: zero-copy segment handoff, TLS slab magazines, and pooled rec_nodes."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from srccut import between, block  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
RUN_ALL_ARGS = ["--cc", "{cc}"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default=os.environ.get("CC", "clang"))
    args = parser.parse_args()
    cc = shutil.which(args.cc)
    if not cc:
        raise SystemExit("C compiler not found: " + args.cc)

    nvn = (ROOT / "host/nvn_native.c").read_text(encoding="utf-8")

    # Source invariants
    assert 'hos_ab_value("HOS_NVN_ZEROCOPY_REC"' in nvn, "missing HOS_AB wiring"
    assert "rec_node_put(n);" in block(nvn, "static void release_copies("), "release_copies must use rec_node_put"
    assert "rec_node_put(n);" in block(nvn, "static size_t sweep_overwritten_copies("), "sweep must use rec_node_put"
    assert "tls_pool_mag_dead" in nvn, "missing thread-exit tls_pool_mag_dead teardown guard"
    assert "POOL_MAG_MAX_BYTES" in nvn, "missing per-thread PoolMag byte cap"
    assert "REC_NODE_SLAB_MAX_BYTES" in nvn, "missing global rec_node slab byte cap"
    assert nvn.count("hos_xmalloc(") == 3, f"expected 3 hos_xmalloc sites, got {nvn.count('hos_xmalloc(')}"

    # Slice the real allocator, cmd_rec table, reservation, flatten, handle set, release, and recording handlers.
    pool_slice = between(nvn, "#define COPY_MAGIC", "/* (longshot) A command buffer's recording buffer")
    cmd_slice = between(nvn, "typedef struct { uint64_t owner; uint8_t *seg, *cur, *end; } cmd_rec;",
                        "NV(nvnCommandBufferFinalize)")
    alloc_slice = between(nvn, "static void put_hdr(", "/* the game sums GetCommandMemoryUsed")
    copy_slice = between(nvn, "#define REC_BUCKETS 65536u", "NV(nvnCommandBufferAddControlMemory)")
    flatten_slice = block(nvn, "static uint8_t *flatten(")
    begin_rec_fn = block(nvn, "NV(nvnCommandBufferBeginRecording)")
    end_rec_fn = block(nvn, "NV(nvnCommandBufferEndRecording)")
    check_handle_fn = block(nvn, "static void check_handle(")
    inline_rec_fn = block(nvn, "static void inline_recording(")

    test_c = r'''
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
typedef HANDLE ThreadHandle;
typedef DWORD (WINAPI *ThreadFn)(LPVOID);
static int thread_create(ThreadHandle *out, ThreadFn fn, void *arg) {
    *out = CreateThread(NULL, 0, fn, arg, 0, NULL);
    return *out != NULL;
}
static void thread_join(ThreadHandle th) {
    WaitForSingleObject(th, INFINITE);
    CloseHandle(th);
}
#else
#include <pthread.h>
typedef long LONG;
typedef long long LONG64;
typedef pthread_rwlock_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_RWLOCK_INITIALIZER
static inline void AcquireSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_wrlock(l); }
static inline void ReleaseSRWLockExclusive(SRWLOCK *l) { pthread_rwlock_unlock(l); }
static inline void AcquireSRWLockShared(SRWLOCK *l) { pthread_rwlock_rdlock(l); }
static inline void ReleaseSRWLockShared(SRWLOCK *l) { pthread_rwlock_unlock(l); }
static inline LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedIncrement64(volatile LONG64 *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedDecrement64(volatile LONG64 *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
static inline LONG64 InterlockedAdd64(volatile LONG64 *p, LONG64 v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
typedef pthread_t ThreadHandle;
typedef void *(*ThreadFn)(void *);
static int thread_create(ThreadHandle *out, ThreadFn fn, void *arg) {
    return pthread_create(out, NULL, fn, arg) == 0;
}
static void thread_join(ThreadHandle th) { pthread_join(th, NULL); }
#endif

#define NVN_MAGIC(a, b, c, d) ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))
#define OP_RESERVE 24
enum { NOP_END = 0, NOP_JUMP = 1, NOP_BEGIN = 2, NOP_CALL = 3, NOP_BARRIER = 28 };
typedef struct { uint32_t op, size; } nvn_op_hdr;
typedef struct {
    uint32_t magic, recording;
    uint32_t slot, slot_pad;
    uint64_t guest_flags, reserved_18;
    uint64_t inline_cur, inline_end;
    uint64_t cb, cb_data, reserved_40;
    uint64_t ctl, ctl_size;
    uint64_t game_size;
    uint64_t cmd_used, ctl_used, rec_start;
    uint64_t hw_used, last_rec, hw_start;
} nvn_cmd;
typedef struct { uint64_t x[8]; } Ctx;

#define NV(name) static void n_##name(Ctx *c, void *u_ __attribute__((unused)))
#define CB(p) ((nvn_cmd *)(p))
#define P(i) ((void *)(uintptr_t)c->x[i])
#define RET(v) do { c->x[0] = (uint64_t)(v); } while (0)

static int ab_side = 1;
static int env_on(const char *k) { (void)k; return 0; }
static int env_on_or(const char *k, int d) { (void)k; return d; }
static int hos_ab_value(const char *k, int normal) { (void)k; return __atomic_load_n(&ab_side, __ATOMIC_RELAXED) ? normal : 0; }
static volatile long long alloc_live;
static void *hos_xmalloc(size_t s, const char *w) {
    (void)w;
    void *p = malloc(s);
    if (!p) abort();
    __atomic_fetch_add(&alloc_live, 1, __ATOMIC_RELAXED);
    return p;
}
static void *hos_xcalloc(size_t n, size_t s, const char *w) {
    (void)w;
    void *p = calloc(n, s);
    if (!p) abort();
    return p;
}
static void *hos_xrealloc(void *old, size_t s, const char *w) {
    (void)w;
    void *p = realloc(old, s);
    if (!p) abort();
    return p;
}
static void die(const char *fmt, ...) { (void)fmt; abort(); }
static void hos_log(const char *fmt, ...) { (void)fmt; }
#define HOS_LOG_DEBUG 0
#define hos_log_at(lvl, ...) ((void)(lvl))
static uint64_t h2g(const void *p) { return (uint64_t)(uintptr_t)p; }
static void *gw(uint64_t a, uint64_t n) { (void)n; return (void *)(uintptr_t)a; }
static void *hos_guest_range(uint64_t a, uint64_t n) { return gw(a, n); }
static int hos_vcore_away(void) { return 0; }
static void hos_vcore_back(void) {}
static uint64_t mock_pushed = 1;
static uint64_t mock_replayed = 0;
static uint64_t rx_nvn_pushed(void) { return __atomic_load_n(&mock_pushed, __ATOMIC_ACQUIRE); }
static uint64_t rx_nvn_replayed(void) { return __atomic_load_n(&mock_replayed, __ATOMIC_ACQUIRE); }
static uint64_t held_count(void) { return 0; }
''' + pool_slice + cmd_slice + alloc_slice + copy_slice + r'''
static void *watch_draw_cmd;
static uint64_t watch_handles[16];
static int nwatch_handles;
''' + flatten_slice + begin_rec_fn + end_rec_fn + check_handle_fn + inline_rec_fn + r'''

static uint64_t call_begin(nvn_cmd *cmd) {
    Ctx c = {0};
    c.x[0] = (uint64_t)(uintptr_t)cmd;
    n_nvnCommandBufferBeginRecording(&c, NULL);
    return c.x[0];
}
static void call_init(nvn_cmd *cmd) {
    Ctx c = {0};
    c.x[0] = (uint64_t)(uintptr_t)cmd;
    n_nvnCommandBufferInitialize(&c, NULL);
}
static uint64_t call_end(nvn_cmd *cmd) {
    Ctx c = {0};
    c.x[0] = (uint64_t)(uintptr_t)cmd;
    n_nvnCommandBufferEndRecording(&c, NULL);
    return c.x[0];
}
static void emit_pattern(nvn_cmd *cmd, uint32_t n_ops, uint32_t op_size, uint8_t tag) {
    for (uint32_t i = 0; i < n_ops; i++) {
        uint8_t *p = cmd_alloc(cmd, op_size);
        put_hdr(p, NOP_BARRIER, op_size);
        if (op_size > 8) memset(p + 8, (int)((tag + i) & 0xffu), op_size - 8);
    }
}
static void verify_recording(uint64_t h, uint32_t n_ops, uint32_t op_size, uint8_t tag) {
    check_handle(h);
    const copy_prefix *pre = (const copy_prefix *)(uintptr_t)h - 1;
    if (pre->magic != COPY_MAGIC) { fprintf(stderr, "bad magic\n"); abort(); }
    const size_t expected_payload = 8u + (size_t)n_ops * op_size + 8u;
    if (pre->bytes != sizeof(copy_prefix) + expected_payload) {
        fprintf(stderr, "unexpected pre->bytes %llu != %zu\n",
                (unsigned long long)pre->bytes, sizeof(copy_prefix) + expected_payload);
        abort();
    }
    const uint8_t *cur = (const uint8_t *)(uintptr_t)h;
    nvn_op_hdr hdr;
    memcpy(&hdr, cur, sizeof hdr);
    if (hdr.op != NOP_BEGIN || hdr.size != 8) { fprintf(stderr, "missing NOP_BEGIN\n"); abort(); }
    cur += 8;
    for (uint32_t i = 0; i < n_ops; i++) {
        memcpy(&hdr, cur, sizeof hdr);
        if (hdr.op != NOP_BARRIER || hdr.size != op_size) {
            fprintf(stderr, "corrupt op %u size %u at %u\n", hdr.op, hdr.size, i);
            abort();
        }
        for (uint32_t k = 8; k < op_size; k++) {
            if (cur[k] != (uint8_t)((tag + i) & 0xffu)) {
                fprintf(stderr, "corrupt payload byte at op %u off %u\n", i, k);
                abort();
            }
        }
        cur += op_size;
    }
    memcpy(&hdr, cur, sizeof hdr);
    if (hdr.op != NOP_END || hdr.size != 8) { fprintf(stderr, "missing NOP_END\n"); abort(); }
}

static void test_handoff_lifecycle(void) {
    uint8_t ctl_mem[4096], caller_ctl_mem[1024];
    memset(ctl_mem, 0, sizeof ctl_mem);
    memset(caller_ctl_mem, 0, sizeof caller_ctl_mem);
    nvn_cmd cmd, caller;
    memset(&cmd, 0, sizeof cmd);
    memset(&caller, 0, sizeof caller);
    call_init(&cmd);
    call_init(&caller);
    cmd.ctl = (uint64_t)(uintptr_t)ctl_mem;
    cmd.ctl_size = sizeof ctl_mem;
    caller.ctl = (uint64_t)(uintptr_t)caller_ctl_mem;
    caller.ctl_size = sizeof caller_ctl_mem;

    /* A. Zero-copy ON: small initial recording -> class 10 handoff zero-copy */
    ab_side = 1;
    call_begin(&cmd);
    emit_pattern(&cmd, 4, 32, 0x11);
    cmd_rec *r = cmd_host(&cmd);
    uint8_t *seg_before_end = r->seg;
    uint64_t h1 = call_end(&cmd);
    if ((uint8_t *)(uintptr_t)h1 != seg_before_end + sizeof(copy_prefix)) {
        fprintf(stderr, "expected zero-copy handoff on class match\n");
        abort();
    }
    if (r->seg != NULL || seg_count != 0 || seg_bytes != 0) {
        fprintf(stderr, "expected segment ownership released on zero-copy handoff\n");
        abort();
    }
    verify_recording(h1, 4, 32, 0x11);
    uint64_t mark[2];
    memcpy(mark, ctl_mem, sizeof mark);
    if (mark[0] != COPY_MARK || mark[1] != h1) {
        fprintf(stderr, "expected COPY_MARK in control memory\n");
        abort();
    }
    if (cmd_pred_get(cmd.slot) != 8u + 4u * 32u + 8u) {
        fprintf(stderr, "unexpected prediction %u\n", cmd_pred_get(cmd.slot));
        abort();
    }

    /* B. Growth mid-recording: predicted ~144 B, grows to ~12 KiB -> class 14 handoff zero-copy */
    call_begin(&cmd);
    emit_pattern(&cmd, 192, 64, 0x27);
    uint8_t *grown_seg = r->seg;
    uint64_t h2 = call_end(&cmd);
    if ((uint8_t *)(uintptr_t)h2 != grown_seg + sizeof(copy_prefix)) {
        fprintf(stderr, "expected zero-copy handoff after growth\n");
        abort();
    }
    const copy_prefix *p2 = (const copy_prefix *)(uintptr_t)h2 - 1;
    if (p2->cls != 14) { fprintf(stderr, "expected class 14 after 12 KiB growth, got %llu\n", (unsigned long long)p2->cls); abort(); }
    verify_recording(h2, 192, 64, 0x27);

    /* C. Mismatched size class: predicted ~12 KiB (class 14), actual 80 B (want class 7) -> flatten + return 16 KiB seg */
    call_begin(&cmd);
    uint8_t *oversized_seg = r->seg;
    emit_pattern(&cmd, 2, 32, 0x5a);
    uint64_t h3 = call_end(&cmd);
    if ((uint8_t *)(uintptr_t)h3 == oversized_seg + sizeof(copy_prefix)) {
        fprintf(stderr, "expected flatten on oversized class mismatch\n");
        abort();
    }
    const copy_prefix *p3 = (const copy_prefix *)(uintptr_t)h3 - 1;
    if (p3->cls != 7) { fprintf(stderr, "expected right-sized class 7 copy, got %llu\n", (unsigned long long)p3->cls); abort(); }
    if (r->seg != NULL || seg_count != 0 || seg_bytes != 0) {
        fprintf(stderr, "expected oversized segment returned to pool on mismatch\n");
        abort();
    }
    verify_recording(h3, 2, 32, 0x5a);

    /* D. Inline call_commands into caller command buffer and verify combined payload */
    call_begin(&caller);
    inline_recording(&caller, h1);
    inline_recording(&caller, h3);
    uint64_t h_call = call_end(&caller);
    const copy_prefix *p_call = (const copy_prefix *)(uintptr_t)h_call - 1;
    if (p_call->bytes != sizeof(copy_prefix) + 8u + 4u * 32u + 2u * 32u + 8u) {
        fprintf(stderr, "unexpected combined CallCommands payload size %llu\n", (unsigned long long)p_call->bytes);
        abort();
    }

    /* E. Zero-copy OFF (ab_side = 0): retains 64 KiB segment and flattens copy */
    ab_side = 0;
    call_begin(&cmd);
    emit_pattern(&cmd, 5, 32, 0x71);
    uint8_t *retained_seg = r->seg;
    uint64_t h4 = call_end(&cmd);
    if ((uint8_t *)(uintptr_t)h4 == retained_seg + sizeof(copy_prefix) || r->seg != retained_seg) {
        fprintf(stderr, "expected flatten + retained segment when HOS_NVN_ZEROCOPY_REC=0\n");
        abort();
    }
    verify_recording(h4, 5, 32, 0x71);

    /* F. Flip back ON mid-session on the same command buffer */
    ab_side = 1;
    call_begin(&cmd);
    emit_pattern(&cmd, 3, 32, 0x93);
    uint64_t h5 = call_end(&cmd);
    verify_recording(h5, 3, 32, 0x93);
    if (r->seg != NULL) { fprintf(stderr, "expected segment released after flipping ON\n"); abort(); }

    /* G. Deferred release + overwrite sweep lifecycle: held until rx_nvn_replayed() reaches after */
    mock_pushed = 10;
    mock_replayed = 5;
    memset(caller_ctl_mem, 0, sizeof caller_ctl_mem); /* overwrite COPY_MARK for h_call */
    AcquireSRWLockExclusive(&copy_lock);
    size_t swept_total = 0;
    for (unsigned s = 0; s < (REC_BUCKETS + SWEEP_SLICE - 1u) / SWEEP_SLICE; s++)
        swept_total += sweep_overwritten_copies();
    ReleaseSRWLockExclusive(&copy_lock);
    if (swept_total != 1) {
        fprintf(stderr, "expected overwritten caller recording swept once, got %zu\n", swept_total);
        abort();
    }
    release_copies(cmd.ctl, cmd.ctl + cmd.ctl_size);
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    const size_t dead_before = ndead;
    ReleaseSRWLockExclusive(&copy_lock);
    if (dead_before == 0 || copy_bytes == 0) {
        fprintf(stderr, "expected released copies retained in dead[] before replay catches up\n");
        abort();
    }
    mock_replayed = 10;
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    const size_t dead_after = ndead;
    ReleaseSRWLockExclusive(&copy_lock);
    if (dead_after != 0 || copy_bytes != 0) {
        fprintf(stderr, "expected all dead copies freed after replay caught up (ndead=%zu copy_bytes=%lld)\n",
                dead_after, (long long)copy_bytes);
        abort();
    }
    cmd_release(&cmd);
    cmd_release(&caller);
    if (seg_count != 0 || seg_bytes != 0) {
        fprintf(stderr, "expected 0 live segments after cmd_release\n");
        abort();
    }
}

typedef struct {
    int tid;
    int iters;
} WorkerArgs;

#ifdef _WIN32
static DWORD WINAPI worker_fn(LPVOID arg) {
#else
static void *worker_fn(void *arg) {
#endif
    WorkerArgs *wa = (WorkerArgs *)arg;
    unsigned seed = (unsigned)(wa->tid * 2654435761u + 17u);
    uint8_t *ctl_mem = (uint8_t *)calloc(1, 65536);
    if (!ctl_mem) abort();
    nvn_cmd cmd;
    memset(&cmd, 0, sizeof cmd);
    call_init(&cmd);
    cmd.ctl = (uint64_t)(uintptr_t)ctl_mem;
    cmd.ctl_size = 65536;

    for (int i = 0; i < wa->iters; i++) {
        seed = seed * 1664525u + 1013904223u;
        const size_t sz = (size_t)64u << (seed % 11u); /* 64 B .. 64 KiB */
        unsigned cls = 0;
        void *p = pool_get(sz, &cls, "test");
        memset(p, (int)(seed & 0xff), sz < 128 ? sz : 128);
        rec_node *rn = rec_node_get(i & 1);
        rn->ctl = (uint64_t)i;
        rn->copy = (uint8_t *)p;
        rec_node_put(rn);
        pool_put(p, cls);

        PoolMag *m = pool_mag_get();
        if (m && m->bytes > POOL_MAG_MAX_BYTES + ((size_t)1 << POOL_MAG_MAX_CLS)) {
            fprintf(stderr, "magazine byte bound exceeded: %zu\n", m->bytes);
            abort();
        }

        if ((i & 7) == 0) {
            const uint32_t ops = (seed % 40u) + 1u;
            const uint32_t op_sz = 32u + ((seed >> 8) & 32u);
            const uint8_t tag = (uint8_t)((wa->tid * 31 + i) & 0xff);
            call_begin(&cmd);
            emit_pattern(&cmd, ops, op_sz, tag);
            uint64_t h = call_end(&cmd);
            verify_recording(h, ops, op_sz, tag);
            if (cmd.ctl_used >= cmd.ctl_size) {
                __atomic_fetch_add(&mock_pushed, 1, __ATOMIC_RELAXED);
                release_copies(cmd.ctl, cmd.ctl + cmd.ctl_size);
                cmd.ctl_used = 0;
                __atomic_store_n(&mock_replayed, __atomic_load_n(&mock_pushed, __ATOMIC_RELAXED), __ATOMIC_RELEASE);
            }
        }
    }
    __atomic_fetch_add(&mock_pushed, 1, __ATOMIC_RELAXED);
    release_copies(cmd.ctl, cmd.ctl + cmd.ctl_size);
    cmd_release(&cmd);
    free(ctl_mem);
    return 0;
}

int main(void) {
    /* 1. Full zero-copy + flatten + growth + mismatch + deferred release lifecycle */
    test_handoff_lifecycle();

    /* 2. Multi-threaded stress test: 4 threads x 15,000 alloc/rec cycles with FLS/pthread cleanup */
    ab_side = 1;
    ThreadHandle th[4];
    WorkerArgs args[4];
    for (int t = 0; t < 4; t++) {
        args[t].tid = t;
        args[t].iters = 15000;
        if (!thread_create(&th[t], worker_fn, &args[t])) return 2;
    }
    for (int t = 0; t < 4; t++) thread_join(th[t]);

    __atomic_store_n(&mock_replayed, __atomic_load_n(&mock_pushed, __ATOMIC_RELAXED) + 100u, __ATOMIC_RELEASE);
    AcquireSRWLockExclusive(&copy_lock);
    free_dead_copies();
    ReleaseSRWLockExclusive(&copy_lock);
    if (copy_bytes != 0 || seg_count != 0 || seg_bytes != 0) {
        fprintf(stderr, "expected clean teardown (copy_bytes=%lld seg_count=%lld seg_bytes=%lld)\n",
                (long long)copy_bytes, (long long)seg_count, (long long)seg_bytes);
        return 3;
    }

    /* After worker threads exit, FLS/pthread destructors must have drained all their blocks,
       so pool_mag_bytes[] matches only the still-alive main thread's accounted magazine bytes. */
    uint64_t total_global = 0;
    uint64_t total_mag = 0;
    uint64_t main_mag = 0;
    for (int c = POOL_MIN; c <= POOL_MAX; c++) {
        total_global += pool_bytes[c];
        total_mag += __atomic_load_n(&pool_mag_bytes[c], __ATOMIC_RELAXED);
        if (tls_pool_mag && c <= POOL_MAG_MAX_CLS)
            main_mag += (uint64_t)tls_pool_mag->acct_count[c] << c;
    }
    if (total_global == 0) {
        fprintf(stderr, "expected blocks drained back into global pool\n");
        return 4;
    }
    if (total_mag != main_mag) {
        fprintf(stderr, "expected pool_mag_bytes (%llu) == main thread acct (%llu) after worker exit\n",
                (unsigned long long)total_mag, (unsigned long long)main_mag);
        return 5;
    }
    if (rec_node_slab_bytes > REC_NODE_SLAB_MAX_BYTES) {
        fprintf(stderr, "rec_node_slab_bytes exceeded cap: %llu\n", (unsigned long long)rec_node_slab_bytes);
        return 6;
    }

    /* Flip off and ensure pool_get still reuses global blocks cleanly */
    ab_side = 0;
    for (int i = 0; i < 100; i++) {
        unsigned cls = 0;
        void *p = pool_get(512, &cls, "off");
        pool_put(p, cls);
    }
    printf("PASS nvn_zerocopy_rec: total_global=%llu bytes, rec_node_slab=%llu bytes, alloc_live=%lld\n",
           (unsigned long long)total_global, (unsigned long long)rec_node_slab_bytes, alloc_live);
    return 0;
}
'''

    flags = subprocess.CREATE_NO_WINDOW | subprocess.BELOW_NORMAL_PRIORITY_CLASS if os.name == "nt" else 0
    env = dict(os.environ)
    env["PATH"] = str(Path(cc).parent) + os.pathsep + env.get("PATH", "")

    with tempfile.TemporaryDirectory(prefix="longshot-zc-rec-") as folder:
        tmp = Path(folder)
        src = tmp / "test_zc.c"
        exe = tmp / ("test_zc.exe" if os.name == "nt" else "test_zc")
        src.write_text(test_c, encoding="utf-8")
        cmd = [cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror"]
        if os.name != "nt":
            cmd.append("-pthread")
        cmd.extend([str(src), "-o", str(exe)])
        res = subprocess.run(cmd, cwd=tmp, env=env, capture_output=True, text=True, timeout=60, creationflags=flags)
        if res.returncode:
            print(f"compile failed:\n{res.stdout}{res.stderr}")
            return res.returncode
        run = subprocess.run([str(exe)], cwd=tmp, env=env, capture_output=True, text=True, timeout=30, creationflags=flags)
        print((run.stdout + run.stderr).strip())
        return run.returncode


if __name__ == "__main__":
    raise SystemExit(main())
