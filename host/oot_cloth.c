/* (longshot) HOS_NATIVE_CLOTH: fourteen pieces of the game's Havok cloth on host code, bit for bit. Off by default.

   The passes (each a loop over records that move the cloth's particles; the kernels are host/cloth_*.cpp):
     bend       f_81c7f880  the bending pass (four particles a record), a leaf: a hook first in the function
     link       f_81c86720  the standard link constraints' loop (two particles a link)
     bend link  f_81c7d2e0  the bend link constraints' loop (a min / max distance a link)
     anchor     f_81c7bd00  the skinned-anchor distance pass (a particle back towards a skinned vertex), a leaf
     tether     f_81c88940  the tethers' loop (one particle pulled towards another)
   and two loops over the particles that move nothing:
     aabb       f_81b38800  hclSimClothInstance::updateAabbs: the instance's three boxes over its particles
     cull       f_81b5a3c0  the capsule collidable's cull: the list of the particles inside its box
   and two more (step 8):
     pm         f_81cdff40  "Prepare Matrices" of the object-space skinning: three 4x4 products an entry, a leaf (a hook
                            first in it; the routine whole, its frame below the stack pointer included)
     verlet     f_81c66a60  _integrateTask's Verlet loop: the particles' new positions (a label pass, as aabb)
   and (steps 9, 10)
     capsule    f_81b8c000  the capsule collidable's batch kernel, mode 0: its records of 16 particles (the last one with
     capsule tail           the registers and frame words it leaves, by host/cloth_lastrec.cpp's tables) and its tail of
                            up to 15, one at a time (two label passes)
     sphere     f_81c1a240  the sphere collidable's batch kernel, mode 0: its records, every one by the tables (its tail
                            runs lifted)
   and (step 12) the skinning after the solve
     skin       f_81db9a40  hclObjectSpaceSkinPOperator's Object Space Deform: its block loop, 16 vertices a block by 4, 3,
                            2 or 1 bones (a label pass at the block's head: blocks of the other kinds run lifted)
     bones      f_81ce6500  Mesh Bone Deform: its bone loop, a bone's frame from a triangle of particles (a label pass)
   (both take every particle whatever its values: what IEEE cannot be shown to give the Arm's bits they do lane by lane
   with the Arm's own operations; their hooks sit at the loop's entry label and the loop's exit label, as the label
   passes' do, and decline only whole calls: the float-mode gate, memory, the cull's list over what it reads)
   link, bend link and tether are Havok timer scopes around their loop: their hook sits at the loop's entry label in the
   lifted function, so the scope (its calls, its thread-local stream) stays lifted. nx2/oot_patches.py (patch_cloth_native)
   makes the splices; this file answers them.

     HOS_NATIVE_CLOTH unset / 0  every call runs as lifted (each splice asks the switch and returns at once)
     HOS_NATIVE_CLOTH=1          each record on the host while the kernel can prove the game's bits; the first record it
                                 cannot prove, and every one after it, runs lifted (the lifted loop resumes there with the
                                 state the game would have)
     HOS_NATIVE_CLOTH=check      the kernel into a copy of the particles and a copy of the registers, then the lifted code
                                 for real, then both compared: every byte the call could write, every x and v register,
                                 FPSR and NZCV. The lifted result is the one kept. A call the kernel did only in part, or
                                 whose copy would not see what the game sees (its records or particle data among the
                                 particles written), is not compared (counted). Slow: for a look in the game

   What a kernel takes (host/cloth_*.cpp): the lift's own gate for native float (RECOMP_FPX_OPEN: FPCR at its default but
   FZ, FPSR.IXC already set), and records whose every float operation provably gives the same bits on IEEE as on Arm
   (operands zero or within a range where nothing can be tiny, infinite or NaN). Then the Arm code raises no FPSR flag
   but IXC (set already) and the few the kernel reports (IDC under FZ, the bending pass's division by zero), which the
   hook ORs into FPSR. Every page a kernel wrote is marked for the GPU mirror (HOS_WRITTEN), as the lifted stores mark
   theirs. Memory: the u16 particle indices reach 1 MB from each base, so that whole reach must be guest memory.

   The log: an "oot: cloth" line at most every 10 s while calls come (per pass: calls all native, partly native, lifted
   and why, records native and lifted; in check mode also calls compared, not compared, lift-only flag differences and
   MISMATCHES), and the first mismatch's detail.

   HOS_CLOTH_DECLINES=1 and HOS_CLOTH_CAPTURE=<folder> say why records run lifted (diagnostics: what runs natively is the
   same with them as without): see "HOS_CLOTH_DECLINES" below.

   HOS_CLOTH_COUNTS=1 (diagnostics, a build made with A64_CLOTH_COUNTS=1 only: nx2/oot_patches.py puts its counting lines
   into the capsule and sphere batch kernels and Object Space Deform only then, so that no other build has those functions
   in the slower context form) counts what step 8 asked of the next pieces: the batch kernels' calls by mode, their records
   of 16 particles, the records with a contact, the contact sets per group of four, the tail's particles; Object Space
   Deform's float loops by iterations. A table every 10 s (after the "oot: cloth" line) and at the end: see "HOS_CLOTH_COUNTS"
   below. */
#include "hos.h"
#ifndef LONGSHOT_ENV_H   /* (env_on: the switches' one rule) */
#include "../gpu/vk/compat/longshot_env.h"
#endif
#include "cloth_aabb.h"
#include "cloth_anchor.h"
#include "cloth_bend.h"
#include "cloth_bend_link.h"
#include "cloth_bones.h"
#include "cloth_capsule.h"
#include "cloth_lastrec.h"
#include "cloth/cloth_gen.h"   /* (what the build made from the game's image: nx2/cloth_gen.py) */
#include "cloth_cull.h"
#include "cloth_link.h"
#include "cloth_matrices.h"
#include "cloth_skin.h"
#include "cloth_tether.h"
#include "cloth_verlet.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
static int cloth_wpath(const char *p, wchar_t *w, int n) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, -1, w, n) != 0;
}
static void cloth_mkdir(const char *p) {
    wchar_t w[560];
    if (cloth_wpath(p, w, 560)) _wmkdir(w);
}
static FILE *cloth_fopen(const char *p) {
    wchar_t w[560];
    return cloth_wpath(p, w, 560) ? _wfopen(w, L"wb") : NULL;
}
#else
#include <pthread.h>
#include <sys/stat.h>
#define cloth_mkdir(p) mkdir((p), 0777)
static FILE *cloth_fopen(const char *p) { return fopen(p, "wb"); }
#endif

enum { CLOTH_OFF, CLOTH_ON, CLOTH_CHECK };
static int cloth_mode_now = -1;

static int cloth_mode(void) {
    int m = __atomic_load_n(&cloth_mode_now, __ATOMIC_RELAXED);
    if (m < 0) {
        const char *v = getenv("HOS_NATIVE_CLOTH");
        int unset = -1;
        m = !env_on("HOS_NATIVE_CLOTH") ? CLOTH_OFF : (v && (v[0] | 0x20) == 'c') ? CLOTH_CHECK : CLOTH_ON;
        if (__atomic_compare_exchange_n(&cloth_mode_now, &unset, m, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED) && m)
            hos_log("oot: cloth: fourteen pieces of the cloth on the host (HOS_NATIVE_CLOTH%s)%s%s",
                    m == CLOTH_CHECK ? "=check: each call compared with the lifted code, which is kept" : "=1",
                    CLOTH_GEN_LASTREC && CLOTH_GEN_PM ? "" : "; the build made no tables for these, which run lifted: ",
                    CLOTH_GEN_LASTREC && CLOTH_GEN_PM ? "" : CLOTH_GEN_WHY);
        m = __atomic_load_n(&cloth_mode_now, __ATOMIC_RELAXED);
    }
    return m;
}

/* ---- counts and the log ------------------------------------------------------------------------------------------- */
enum { K_BEND, K_LINK, K_BEND_LINK, K_ANCHOR, K_TETHER, K_AABB, K_CULL, K_PM, K_VERLET, K_CAPREC, K_CAPTAIL, K_SPHREC,
       K_SKIN, K_BONES, K_COUNT };
static const char *const cloth_name[K_COUNT] = {"bend f_81c7f880", "link f_81c86720", "bend link f_81c7d2e0",
                                                "anchor f_81c7bd00", "tether f_81c88940", "aabb f_81b38800",
                                                "cull f_81b5a3c0", "pm f_81cdff40", "verlet f_81c66a60",
                                                "capsule f_81b8c000", "capsule tail f_81b8c000",
                                                "sphere f_81c1a240", "skin f_81db9a40", "bones f_81ce6500"};
enum { S_CALLS, S_ALL, S_PART, S_DECLINED, S_GATE, S_REC_NATIVE, S_REC_LIFTED, S_CHECKED, S_UNCHECKED, S_FLAGS, S_MISMATCH,
       S_SLOW, S_COUNT };   /* (S_SLOW: records the step 8 kernels did lane by lane with the Arm's operations, native too) */
static long cloth_total[K_COUNT][S_COUNT];
static _Thread_local long cloth_local[K_COUNT][S_COUNT];
static _Thread_local unsigned cloth_local_calls;
static int64_t cloth_last_log;
#define CLOTH_LOG_NS 10000000000LL
#define CLOTH_FLUSH_CALLS 256

/* (one line, or more when the passes would pass the logger's 1023 characters: each line starts "oot: cloth
   (HOS_NATIVE_CLOTH=...)" and holds whole passes; the total ends the last) */
static void cloth_log_line(void) {
    char line[1100], part[400];
    const int check = cloth_mode() == CLOTH_CHECK;
    long mism = 0;
    const int head = snprintf(line, sizeof line, "oot: cloth (HOS_NATIVE_CLOTH=%s)", check ? "check" : "1");
    int at = head;
    for (int k = 0; k < K_COUNT; k++) {
        long s[S_COUNT];
        for (int i = 0; i < S_COUNT; i++) s[i] = __atomic_load_n(&cloth_total[k][i], __ATOMIC_RELAXED);
        mism += s[S_MISMATCH];
        int m = snprintf(part, sizeof part,
                         "%s %s: calls %ld (native %ld, partly %ld, lifted %ld of which FPCR/FPSR %ld), records %ld native %ld lifted",
                         at > head ? ";" : "", cloth_name[k], s[S_CALLS], s[S_ALL], s[S_PART], s[S_DECLINED], s[S_GATE],
                         s[S_REC_NATIVE], s[S_REC_LIFTED]);
        if (s[S_SLOW] && m < (int)sizeof part)
            m += snprintf(part + m, sizeof part - (size_t)m, " (%ld of them lane by lane)", s[S_SLOW]);
        if (check && m < (int)sizeof part)
            m += snprintf(part + m, sizeof part - (size_t)m, ", compared %ld, not compared %ld, lift's flags %ld, MISMATCHES %ld",
                          s[S_CHECKED], s[S_UNCHECKED], s[S_FLAGS], s[S_MISMATCH]);
        if (m >= (int)sizeof part) m = (int)sizeof part - 1;
        if (at > head && at + m > 990) {   /* (this pass on a line of its own) */
            hos_log("%s", line);
            at = head;
            memmove(part, part + 1, (size_t)m), m--;   /* (its leading ";") */
        }
        memcpy(line + at, part, (size_t)m + 1), at += m;
    }
    if (check) snprintf(line + at, sizeof line - (size_t)at, "; MISMATCHES in all %ld", mism);
    hos_log("%s", line);
}

static void cloth_dx_log(void);
static int cloth_dx_now = -1;
static void cloth_cnt_log(void);
static int cloth_cnt_on = -1;   /* HOS_CLOTH_COUNTS: 1 on, 0 off, -1 not read yet */   /* HOS_CLOTH_DECLINES / HOS_CLOTH_CAPTURE: 1 on, 0 off, -1 not read yet */

/* the thread's counts into the totals, and the line when 10 s have passed since the last */
static void cloth_flush(void) {
    for (int k = 0; k < K_COUNT; k++)
        for (int i = 0; i < S_COUNT; i++)
            if (cloth_local[k][i]) __atomic_fetch_add(&cloth_total[k][i], cloth_local[k][i], __ATOMIC_RELAXED), cloth_local[k][i] = 0;
    cloth_local_calls = 0;
    const int64_t now = hos_now_ns();
    int64_t last = __atomic_load_n(&cloth_last_log, __ATOMIC_RELAXED);
    if (!last) {   /* (the first flush starts the clock) */
        __atomic_compare_exchange_n(&cloth_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
        return;
    }
    if (now - last >= CLOTH_LOG_NS && __atomic_compare_exchange_n(&cloth_last_log, &last, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
        cloth_log_line();
        if (__atomic_load_n(&cloth_dx_now, __ATOMIC_ACQUIRE) > 0) cloth_dx_log();
        if (__atomic_load_n(&cloth_cnt_on, __ATOMIC_ACQUIRE) > 0) cloth_cnt_log();
    }
}

static inline void cloth_count(int k, int s, long v) { cloth_local[k][s] += v; }
static inline void cloth_call_done(void) {
    if (++cloth_local_calls >= CLOTH_FLUSH_CALLS) cloth_flush();
}

/* ---- HOS_CLOTH_DECLINES, HOS_CLOTH_CAPTURE: why records run lifted ---------------------------------------------------
   Diagnostics for HOS_NATIVE_CLOTH=1 (or check): what runs natively and every value the game sees are the same with
   them as without.
     HOS_CLOTH_DECLINES=1      every call a kernel does not finish is put down to one reason, counted per pass with the
                               records it leaves to the lifted code: the first value of its first declined record that
                               fails the kernel's rule (host/cloth_why.h: which operand or intermediate, its lane, how it
                               fails), or the whole call's (the float-mode gate, memory, an overlap, the count, an entry
                               value). A line per pass every 10 s (after the "oot: cloth" line) and at the end of the run
                               (hos_cloth_end, from hos_close_finish):
       oot: cloth declines link f_81c86720: calls C (declined D), records R, lifted L (P %); <what> [lane] <how>: calls c,
            records r (p % of the pass's records), |v| lo..hi; ...       (by records, as many as the line holds)
     HOS_CLOTH_CAPTURE=<folder> (counts the declines too): up to HOS_CLOTH_CAPTURE_N (2000) declined calls a pass, at most a
                               quarter of them for one reason, into <folder>/cloth_<addr>.bin as they stood when the lifted
                               code took over (the declined record first): the registers and the memory the rest of the
                               call reads, for replay against the game's routine (layout at cloth_cap_write). Calls
                               declined whole before the kernel ran (gate, memory, entry values the hook checks) are
                               counted, not written.
   Off (neither set): one predictable branch a call, and a store on the hooks' decline paths. */
#define CLOTH_DX_KEYS 96
typedef struct ClothDxKey {
    ClothWhy why;            /* the reason (its bits: the first seen) */
    long calls, records;     /* calls put down to it, and the records they left to the lifted code */
    long captured;
    uint32_t lo, hi;         /* the smallest and largest magnitude (bits) of the failing values */
} ClothDxKey;
static struct {
    long calls, declined, records, lifted, captured, cap_skipped;
    int nkeys, cap_failed;
    FILE *cap;
    ClothDxKey key[CLOTH_DX_KEYS];
} cloth_dx_tab[K_COUNT];
static const char *const cloth_addr[K_COUNT] = {"81c7f880", "81c86720", "81c7d2e0", "81c7bd00", "81c88940", "81b38800",
                                                "81b5a3c0", "81cdff40", "81c66a60", "81b8c000", "81b8c000t",
                                                "81c1a240", "81db9a40", "81ce6500"};
static char cloth_cap_dir[480];    /* HOS_CLOTH_CAPTURE ("": no capture) */
static long cloth_cap_max = 2000;  /* HOS_CLOTH_CAPTURE_N */
static char cloth_dx_busy;         /* (the tables' and the capture files' lock; taken only with the switches on, once a call) */
static void cloth_dx_lock(void) {
    while (__atomic_test_and_set(&cloth_dx_busy, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&cloth_dx_busy, __ATOMIC_RELAXED)) {}
}
static void cloth_dx_unlock(void) { __atomic_clear(&cloth_dx_busy, __ATOMIC_RELEASE); }

static int cloth_dx_read(void) {
    cloth_dx_lock();
    int d = __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED);
    if (d < 0) {
        const char *cap = getenv("HOS_CLOTH_CAPTURE"), *nmax = getenv("HOS_CLOTH_CAPTURE_N");
        if (cap && *cap && strlen(cap) < sizeof cloth_cap_dir) {
            strcpy(cloth_cap_dir, cap);
            cloth_mkdir(cloth_cap_dir);   /* (the folder itself; its parent must exist) */
        }
        if (nmax && atol(nmax) >= 0) cloth_cap_max = atol(nmax);
        d = env_on("HOS_CLOTH_DECLINES") || cloth_cap_dir[0];
        if (d)
            hos_log("oot: cloth declines: each call a cloth kernel does not finish is put down to a reason (HOS_CLOTH_DECLINES)%s%s%s",
                    cloth_cap_dir[0] ? "; up to " : "", cloth_cap_dir[0] ? (nmax ? nmax : "2000") : "",
                    cloth_cap_dir[0] ? " declined calls a pass captured (HOS_CLOTH_CAPTURE)" : "");
        __atomic_store_n(&cloth_dx_now, d, __ATOMIC_RELEASE);
    }
    cloth_dx_unlock();
    return d;
}
/* 1 when the declines are counted (read once) */
static inline int cloth_dx(void) {
    const int d = __atomic_load_n(&cloth_dx_now, __ATOMIC_ACQUIRE);
    return __builtin_expect(d < 0, 0) ? cloth_dx_read() : d;
}

/* the reason the current call's answer gave (has: 1 noted, 2 noted and counted by the answer) */
static _Thread_local struct { int has; ClothWhy why; } cloth_dn;
/* a whole call declined (`what`: why): the answers' `return decline("...")` */
static inline int decline(const char *what) {
    if (__builtin_expect(__atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0, 0))
        cloth_dn.has = 1, cloth_dn.why.what = what, cloth_dn.why.lane = -1, cloth_dn.why.cls = CW_CALL, cloth_dn.why.bits = 0;
    return 0;
}
/* a whole call declined for a value the hook checks itself (rule: cloth_why.h's CR_*) */
static int decline_value(const char *what, int lane, uint32_t bits, int rule) {
    if (__atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0)
        cloth_dn.has = 1, cloth_dn.why.what = what, cloth_dn.why.lane = lane, cloth_dn.why.cls = cloth_why_class(bits, rule),
        cloth_dn.why.bits = bits;
    return 0;
}

static int cloth_dx_has_value(int cls) { return cls >= CW_POS_SUB && cls <= CW_RSQRTS && cls != CW_INF && cls != CW_NAN; }
/* (locked) the pass's row for a reason; the last row takes what does not fit */
static ClothDxKey *cloth_dx_key(int k, const ClothWhy *w) {
    int i = 0;
    for (; i < cloth_dx_tab[k].nkeys; i++) {
        ClothDxKey *e = &cloth_dx_tab[k].key[i];
        if (e->why.cls == w->cls && e->why.lane == w->lane && (e->why.what == w->what || !strcmp(e->why.what, w->what))) return e;
    }
    if (i == CLOTH_DX_KEYS) return &cloth_dx_tab[k].key[CLOTH_DX_KEYS - 1];
    ClothDxKey *e = &cloth_dx_tab[k].key[i];
    memset(e, 0, sizeof *e);
    e->why = *w, e->lo = 0xffffffffu;
    if (i == CLOTH_DX_KEYS - 1) e->why.what = "(other reasons)", e->why.lane = -1, e->why.cls = CW_ORDER;
    cloth_dx_tab[k].nkeys = i + 1;
    return e;
}
static void cloth_dx_add(ClothDxKey *e, const ClothWhy *w, uint64_t records) {
    e->calls++, e->records += (long)records;
    const uint32_t a = w->bits & 0x7fffffffu;
    if (cloth_dx_has_value(w->cls)) e->lo = a < e->lo ? a : e->lo, e->hi = a > e->hi ? a : e->hi;
}

/* the hooks, after an answer: the call's records, those done natively, and whether the call was declined (whole or in
   part); a declined call the answer did not count is put down to the reason it noted (or to none: a fault) */
static void cloth_dx_call(int k, uint64_t records, uint64_t native, int declined) {
    cloth_dx_lock();
    cloth_dx_tab[k].calls++, cloth_dx_tab[k].records += (long)records, cloth_dx_tab[k].lifted += (long)(records - native);
    if (declined) {
        cloth_dx_tab[k].declined++;
        if (cloth_dn.has != 2) {
            ClothWhy w = cloth_dn.why;
            if (!cloth_dn.has) w.what = "(no reason noted)", w.lane = -1, w.cls = CW_UNEXPLAINED, w.bits = 0;
            cloth_dx_add(cloth_dx_key(k, &w), &w, records - native);
        }
    }
    cloth_dx_unlock();
    cloth_dn.has = 0;
}

/* an answer whose kernel stopped at record `done` of `n`, `found` its why function's answer (in cloth_dn.why): counted;
   the row to capture the call for, or NULL */
static ClothDxKey *cloth_dx_record(int k, int found, uint64_t n, uint32_t done) {
    if (!found) cloth_dn.why.what = "(the kernel stopped, its why found nothing)", cloth_dn.why.lane = -1,
                cloth_dn.why.cls = CW_UNEXPLAINED, cloth_dn.why.bits = 0;
    cloth_dx_lock();
    ClothDxKey *e = cloth_dx_key(k, &cloth_dn.why);
    cloth_dx_add(e, &cloth_dn.why, n - done);
    const int cap = cloth_cap_dir[0] && cloth_dx_tab[k].captured < cloth_cap_max && e->captured < (cloth_cap_max + 3) / 4;
    cloth_dx_unlock();
    cloth_dn.has = 2;
    return cap ? e : NULL;
}

/* ---- the capture: <folder>/cloth_<addr>.bin, little-endian ----
   file:  char magic[8] "OOTCLCAP"; u32 version 1; u32 pass (0 bend, 1 link, 2 bend link, 3 anchor, 4 tether);
          char name[24] (as the log names the pass)
   a call: char magic[4] "CASE"; u32 regions; u32 n (the call's records); u32 done (records the host did before the
          lifted code took over); u64 meta[4]; char why[96] (the reason, as the log writes it);
          u64 x[32]; u64 v[32][2]; u32 nzcv (N<<3 | Z<<2 | C<<1 | V); u32 fpcr; u32 fpsr; u32 0;
          then per region: u64 guest address; u32 bytes; u32 role; the bytes.
   The registers are the hook's at its entry (the label passes: at the loop's label), with what the lifted code is given
   to do the rest: bend x0 = the records left and x3 their first; the label passes x9 = the records left; FPSR with the
   flags of the records the host did. meta[0] = the guest address of the declined record (the label passes' and the
   anchor pass's object still names the call's first record: a replay points it here), meta[1] = the records left,
   meta[2] = the anchor pass's record size (16 or 20). Roles: 1 particle slots (the lowest to the highest slot the
   records left name), 2 particle data (the same slots), 3 the records left, 4 the constraint object (link, bend link,
   tether: its +0x28, 8 bytes; anchor: +0x28 .. +0x70), 5 [x4], 6 [x5], 7 the constants' pointer [0x84ca4680], 8 the
   constants +0x50, 9 the constants +0x270 (eps), 10 the skin (x3 + 0x18 .. + 0xd0), 11 the anchor vertices the records
   left name, 12 the scale (x5 + 0x18, 12 bytes). Slots and data are read where the kernel read them (check mode: its
   copy). A call over 4 MB in one region or 8 MB in all is skipped (counted). */
typedef struct ClothCapRegion {
    uint64_t a;          /* guest address */
    const void *p;       /* the bytes (host) */
    uint64_t n;
    uint32_t role;
} ClothCapRegion;

/* "<what> [lane] <how>", as the log and the capture write a reason */
static void cloth_why_text(char *out, size_t cap, const ClothWhy *w) {
    char lane[8] = "";
    if (w->lane >= 0 && w->lane < 4) snprintf(lane, sizeof lane, " [%c]", "xyzw"[w->lane]);
    snprintf(out, cap, "%s%s %s", w->what ? w->what : "?", lane, cloth_why_class_name(w->cls));
}

static void cloth_cap_write(int k, ClothDxKey *e, const Ctx *c, uint64_t n, uint32_t done, const uint64_t meta[4],
                            const ClothCapRegion *r, int nr) {
    uint64_t all = 0;
    int big = 0;
    for (int i = 0; i < nr; i++) all += r[i].n, big |= r[i].n > (4u << 20);
    char why[96];
    memset(why, 0, sizeof why);
    cloth_why_text(why, sizeof why, &cloth_dn.why);
    cloth_dx_lock();
    if (big || all > (8u << 20)) {
        cloth_dx_tab[k].cap_skipped++;
    } else if (cloth_dx_tab[k].captured < cloth_cap_max && e->captured < (cloth_cap_max + 3) / 4 && !cloth_dx_tab[k].cap_failed) {
        if (!cloth_dx_tab[k].cap) {
            char path[560];
            snprintf(path, sizeof path, "%s/cloth_%s.bin", cloth_cap_dir, cloth_addr[k]);
            cloth_dx_tab[k].cap = cloth_fopen(path);
            if (cloth_dx_tab[k].cap) {
                char head[40];
                const uint32_t ver = 1, pass = (uint32_t)k;
                memset(head, 0, sizeof head);
                memcpy(head, "OOTCLCAP", 8), memcpy(head + 8, &ver, 4), memcpy(head + 12, &pass, 4);
                snprintf(head + 16, 24, "%s", cloth_name[k]);
                fwrite(head, 1, sizeof head, cloth_dx_tab[k].cap);
            } else {
                cloth_dx_tab[k].cap_failed = 1;
                hos_log("oot: cloth capture: %s could not be written: no capture for %s", path, cloth_name[k]);
            }
        }
        FILE *f = cloth_dx_tab[k].cap;
        if (f) {
            const uint32_t h[4] = {0, (uint32_t)nr, (uint32_t)n, done};
            const uint32_t fl[4] = {(uint32_t)c->n << 3 | (uint32_t)c->z << 2 | (uint32_t)c->c << 1 | c->v, (uint32_t)c->fpcr,
                                    (uint32_t)c->fpsr, 0};
            fwrite("CASE", 1, 4, f), fwrite(h + 1, 4, 3, f), fwrite(meta, 8, 4, f), fwrite(why, 1, sizeof why, f);
            fwrite(c->x, 8, 32, f), fwrite(c->vreg, 16, 32, f), fwrite(fl, 4, 4, f);
            for (int i = 0; i < nr; i++) {
                const uint32_t ln[2] = {(uint32_t)r[i].n, r[i].role};
                fwrite(&r[i].a, 8, 1, f), fwrite(ln, 4, 2, f), fwrite(r[i].p, 1, (size_t)r[i].n, f);
            }
            fflush(f);
            cloth_dx_tab[k].captured++, e->captured++;
        }
    }
    cloth_dx_unlock();
}

/* the lowest and highest u16 at the given offsets of records [from, n) */
static void cloth_u16_span(const uint8_t *rec, uint64_t from, uint64_t n, size_t size, const int *at, int nat, uint32_t *lo,
                           uint32_t *hi) {
    *lo = 0xffffu, *hi = 0;
    for (uint64_t i = from; i < n; i++)
        for (int j = 0; j < nat; j++) {
            uint16_t v;
            memcpy(&v, rec + i * size + at[j], 2);
            if (v < *lo) *lo = v;
            if (v > *hi) *hi = v;
        }
}

/* floor(log2) of a nonzero finite magnitude given as bits */
static int cloth_exp2(uint32_t a) {
    if (a >= 0x00800000u) return (int)(a >> 23) - 127;
    int e = -150;
    while (a) a >>= 1, e++;
    return e;
}

/* the log's lines for the declines (one or two a pass) and the capture's */
static void cloth_dx_log_pass(int k) {
    __typeof__(cloth_dx_tab[0]) t;   /* (a snapshot: the lines are made from it unlocked) */
    cloth_dx_lock();
    t = cloth_dx_tab[k];
    cloth_dx_unlock();
    int order[CLOTH_DX_KEYS];
    for (int i = 0; i < t.nkeys; i++) order[i] = i;
    for (int i = 1; i < t.nkeys; i++)   /* (by records, then calls) */
        for (int j = i; j > 0; j--) {
            const ClothDxKey *a = &t.key[order[j - 1]], *b = &t.key[order[j]];
            if (a->records > b->records || (a->records == b->records && a->calls >= b->calls)) break;
            const int s = order[j - 1];
            order[j - 1] = order[j], order[j] = s;
        }
    char line[1000];
    const double all = t.records > 0 ? (double)t.records : 1.0;
    int at = snprintf(line, sizeof line, "oot: cloth declines %s: calls %ld (declined %ld), records %ld, lifted %ld (%.1f %%)",
                      cloth_name[k], t.calls, t.declined, t.records, t.lifted, 100.0 * (double)t.lifted / all);
    int lines = 1, shown = 0;
    for (int i = 0; i < t.nkeys; i++) {
        const ClothDxKey *e = &t.key[order[i]];
        char why[96], item[260], range[64] = "";
        cloth_why_text(why, sizeof why, &e->why);
        if (cloth_dx_has_value(e->why.cls) && e->lo <= e->hi)   /* (the failing magnitudes' binary exponents, floor(log2)) */
            snprintf(range, sizeof range, ", %s 2^%d..2^%d", e->why.cls == CW_RSQRTS ? "L" : "|v|", cloth_exp2(e->lo), cloth_exp2(e->hi));
        const int m = snprintf(item, sizeof item, "; %s: calls %ld, records %ld (%.1f %%)%s", why, e->calls, e->records,
                               100.0 * (double)e->records / all, range);
        if (at + m >= (int)sizeof line - 40) {
            if (lines == 2) break;
            hos_log("%s", line);
            lines++;
            at = snprintf(line, sizeof line, "oot: cloth declines %s (more)", cloth_name[k]);
        }
        memcpy(line + at, item, (size_t)m + 1), at += m, shown++;
    }
    if (shown < t.nkeys) snprintf(line + at, sizeof line - (size_t)at, "; +%d more reasons", t.nkeys - shown);
    hos_log("%s", line);
}
static void cloth_dx_log(void) {
    for (int k = 0; k < K_COUNT; k++) cloth_dx_log_pass(k);
    if (!cloth_cap_dir[0]) return;
    char line[800];
    int at = snprintf(line, sizeof line, "oot: cloth capture: %s:", cloth_cap_dir);
    cloth_dx_lock();
    for (int k = 0; k < K_COUNT && at < (int)sizeof line; k++)
        at += snprintf(line + at, sizeof line - (size_t)at, "%s %s %ld (skipped %ld)", k ? "," : "", cloth_name[k],
                       cloth_dx_tab[k].captured, cloth_dx_tab[k].cap_skipped);
    cloth_dx_unlock();
    hos_log("%s calls written", line);
}

/* hos_close_finish (host/hos_relaunch.c): the run's last counts and declines, when HOS_CLOTH_DECLINES or a capture is on */
void hos_cloth_end(void) {
    if (__atomic_load_n(&cloth_cnt_on, __ATOMIC_ACQUIRE) > 0) {
        hos_log("oot: cloth: the run's last counts (HOS_CLOTH_COUNTS):");
        cloth_cnt_log();
    }
    if (__atomic_load_n(&cloth_dx_now, __ATOMIC_ACQUIRE) <= 0 || __atomic_load_n(&cloth_mode_now, __ATOMIC_RELAXED) <= 0) return;
    hos_log("oot: cloth: the run's last counts (HOS_CLOTH_DECLINES):");
    cloth_log_line();
    cloth_dx_log();
    cloth_dx_lock();
    for (int k = 0; k < K_COUNT; k++)
        if (cloth_dx_tab[k].cap) fflush(cloth_dx_tab[k].cap);
    cloth_dx_unlock();
}

/* ---- check mode: the copy, the registers wanted, the compare ------------------------------------------------------- */
#define CLOTH_SPAN (0x10000ull * 16)   /* any u16 slot of a particle base */
static _Thread_local uint8_t *cloth_scratch;   /* (CLOTH_SPAN bytes: the thread's copy of the particles a call writes) */
#ifdef _WIN32
static DWORD cloth_scratch_key = FLS_OUT_OF_INDEXES;
static INIT_ONCE cloth_scratch_once = INIT_ONCE_STATIC_INIT;
static VOID CALLBACK cloth_scratch_free(void *p) { free(p); }
static BOOL CALLBACK cloth_scratch_init(PINIT_ONCE once, PVOID arg, PVOID *context) {
    (void)once, (void)arg, (void)context;
    cloth_scratch_key = FlsAlloc(cloth_scratch_free);
    return TRUE;
}
static int cloth_scratch_set(void *p) {
    if (!InitOnceExecuteOnce(&cloth_scratch_once, cloth_scratch_init, NULL, NULL) || cloth_scratch_key == FLS_OUT_OF_INDEXES) return 0;
    return FlsSetValue(cloth_scratch_key, p) != 0;
}
#else
static pthread_key_t cloth_scratch_key;
static pthread_once_t cloth_scratch_once = PTHREAD_ONCE_INIT;
static int cloth_scratch_key_ok;
static void cloth_scratch_init(void) { cloth_scratch_key_ok = pthread_key_create(&cloth_scratch_key, free) == 0; }
static int cloth_scratch_set(void *p) {
    return pthread_once(&cloth_scratch_once, cloth_scratch_init) == 0 && cloth_scratch_key_ok && pthread_setspecific(cloth_scratch_key, p) == 0;
}
#endif
static int cloth_scratch_get(void) {
#ifdef _WIN32
    if (!InitOnceExecuteOnce(&cloth_scratch_once, cloth_scratch_init, NULL, NULL) || cloth_scratch_key == FLS_OUT_OF_INDEXES) return 0;
    cloth_scratch = (uint8_t *)FlsGetValue(cloth_scratch_key);
#endif
    if (cloth_scratch) return 1;
    uint8_t *p = (uint8_t *)malloc((size_t)CLOTH_SPAN);
    if (!p) return 0;
    if (!cloth_scratch_set(p)) { free(p); return 0; }
    cloth_scratch = p;
    return 1;
}

/* A guest range is only reserved, not necessarily readable throughout. Check the spans copied for comparisons. */
static int cloth_readable(const void *p, size_t n) {
    uintptr_t cur = (uintptr_t)p, end = cur + n;
    if (end < cur) return 0;
#ifdef _WIN32
    while (cur < end) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((const void *)cur, &m, sizeof m) || m.State != MEM_COMMIT ||
            (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(m.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
            PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return 0;
        uintptr_t next = (uintptr_t)m.BaseAddress + m.RegionSize;
        if (next <= cur) return 0;
        cur = next;
    }
    return 1;
#else
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512], perm[5];
    uintptr_t lo, hi;
    while (cur < end && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%" SCNxPTR "-%" SCNxPTR " %4s", &lo, &hi, perm) != 3 || hi <= cur) continue;
        if (lo > cur || perm[0] != 'r') break;
        cur = hi;
    }
    fclose(f);
    return cur >= end;
#endif
}

typedef struct ClothCopy {   /* in: the particles' base and how many slots the call reaches; out: the copy */
    uint8_t *real;            /* host pointer of the slots (guest memory) */
    size_t n;                 /* bytes copied (16 a slot, up to the highest index the records name) */
    uint8_t *buf;             /* the thread's scratch, holding the copy */
    const char *what;         /* (a mismatch's words) NULL: particle slots; else what the bytes are */
    uint8_t *real2, *buf2;    /* (step 8) a second region the call writes, its copy after the first's in the scratch */
    size_t n2;
    const char *what2;
    uint8_t *real3, *buf3;    /* (step 10) a third: the capsule's frame */
    size_t n3;
    const char *what3;
    uint8_t slots[0x10000 / 8]; /* particle slots named by the records, for sparse copies */
    int sparse;
} ClothCopy;

/* the named slots through top, or 0 (not compared) when a region the call reads again every record lies in the span: there the
   kernel would read what the game had, not what the call wrote. regions: pairs of (host pointer, bytes) */
static int cloth_copy(ClothCopy *cp, uint8_t *real, uint32_t top, const uint8_t *const *reg, const size_t *reg_n, int nreg,
                      const uint8_t *rec, uint64_t count, size_t size, const int *at, int nat) {
    if (!cloth_scratch_get()) return 0;
    const size_t n = 16 * ((size_t)top + 1);
    for (int i = 0; i < nreg; i++)
        if (reg[i] < real + n && real < reg[i] + reg_n[i]) return 0;
    memset(cloth_scratch, 0, n); /* unnamed slots may appear in a diagnostic capture */
    for (uint64_t i = 0; i < count; i++)
        for (int j = 0; j < nat; j++) {
            uint16_t slot;
            memcpy(&slot, rec + i * size + at[j], 2);
            if (!(cp->slots[slot / 8] & (1u << (slot % 8)))) {
                cp->slots[slot / 8] |= (uint8_t)(1u << (slot % 8));
                memcpy(cloth_scratch + 16 * (size_t)slot, real + 16 * (size_t)slot, 16);
            }
        }
    cp->real = real, cp->n = n, cp->buf = cloth_scratch;
    cp->sparse = 1;
    return 1;
}

static uint32_t top_u16(const uint8_t *rec, uint64_t n, size_t size, const int *at, int nat) {
    uint32_t top = 0;
    for (uint64_t i = 0; i < n; i++)
        for (int j = 0; j < nat; j++) {
            uint16_t v;
            memcpy(&v, rec + i * size + at[j], 2);
            if (v > top) top = v;
        }
    return top;
}

/* the registers wanted against the lifted code's: 0 equal, 1 equal but NZCV, 2 different (what: the first) */
static int cloth_ctx_diff(const Ctx *want, const Ctx *got, char *what, size_t what_n) {
    for (int r = 0; r < 32; r++)
        if (want->x[r] != got->x[r]) {
            snprintf(what, what_n, "x%d host %#" PRIx64 " lifted %#" PRIx64, r, want->x[r], got->x[r]);
            return 2;
        }
    for (int r = 0; r < 32; r++)
        if (want->vreg[r][0] != got->vreg[r][0] || want->vreg[r][1] != got->vreg[r][1]) {
            snprintf(what, what_n, "v%d host %016" PRIx64 "%016" PRIx64 " lifted %016" PRIx64 "%016" PRIx64, r, want->vreg[r][1],
                     want->vreg[r][0], got->vreg[r][1], got->vreg[r][0]);
            return 2;
        }
    if (want->fpsr != got->fpsr) {
        snprintf(what, what_n, "FPSR host %#" PRIx64 " lifted %#" PRIx64, want->fpsr, got->fpsr);
        return 2;
    }
    if (want->n != got->n || want->z != got->z || want->c != got->c || want->v != got->v) {
        snprintf(what, what_n, "NZCV host %d%d%d%d lifted %d%d%d%d", want->n, want->z, want->c, want->v, got->n, got->z, got->c, got->v);
        return 1;
    }
    return 0;
}

static int cloth_reported;   /* (the first mismatch's detail is logged; the count says the rest) */

/* check mode: the host's registers and copy against the lifted code's. flags_dead: the lift keeps only the NZCV bits a later
   instruction reads in this routine, so an NZCV difference alone is the lift's, not the kernel's (counted apart) */
static void cloth_compare(int k, const Ctx *want, const Ctx *got, const ClothCopy *cp, int flags_dead, uint64_t records) {
    char what[160] = "";
    int d = cloth_ctx_diff(want, got, what, sizeof what);
    if (d < 2 && cp && cp->sparse) {
        for (size_t slot = 0; slot < cp->n / 16; slot++) {
            if (!(cp->slots[slot / 8] & (1u << (slot % 8)))) continue;
            size_t i = 16 * slot;
            if (!memcmp(cp->buf + i, cp->real + i, 16)) continue;
            while (cp->buf[i] == cp->real[i]) i++;
            snprintf(what, sizeof what, "particle %zu byte %zu: host %02x lifted %02x", i / 16, i % 16, cp->buf[i], cp->real[i]);
            d = 2;
            break;
        }
    }
    if (d < 2 && cp && !cp->sparse && cp->n && memcmp(cp->buf, cp->real, cp->n)) {
        size_t i = 0;
        while (cp->buf[i] == cp->real[i]) i++;
        if (cp->what) snprintf(what, sizeof what, "%s byte %zu: host %02x lifted %02x", cp->what, i, cp->buf[i], cp->real[i]);
        else snprintf(what, sizeof what, "particle %zu byte %zu: host %02x lifted %02x", i / 16, i % 16, cp->buf[i], cp->real[i]);
        d = 2;
    }
    if (d < 2 && cp && cp->n2 && memcmp(cp->buf2, cp->real2, cp->n2)) {
        size_t i = 0;
        while (cp->buf2[i] == cp->real2[i]) i++;
        snprintf(what, sizeof what, "%s byte %zu: host %02x lifted %02x", cp->what2, i, cp->buf2[i], cp->real2[i]);
        d = 2;
    }
    if (d < 2 && cp && cp->n3 && cp->real3 && memcmp(cp->buf3, cp->real3, cp->n3)) {
        size_t i = 0;
        while (cp->buf3[i] == cp->real3[i]) i++;
        snprintf(what, sizeof what, "%s byte %#zx: host %02x lifted %02x", cp->what3, i, cp->buf3[i], cp->real3[i]);
        d = 2;
    }
    cloth_count(k, S_CHECKED, 1);
    if (d == 1 && flags_dead) {
        cloth_count(k, S_FLAGS, 1);
        return;
    }
    if (d) {
        __atomic_fetch_add(&cloth_total[k][S_MISMATCH], 1, __ATOMIC_RELAXED);
        int no = 0;
        if (__atomic_compare_exchange_n(&cloth_reported, &no, 1, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            hos_log("oot: cloth: MISMATCH (the first) in %s, a call of %" PRIu64 " records: %s", cloth_name[k], records, what);
    }
}

/* check mode, a call the host did not do whole: declined (h 0: the lifted code alone is the game's), partly (h >= 2) or
   one whose copy could not see what the game sees (h -1): those two are not compared */
static void cloth_check_other(int k, int h) {
    if (h == 0) cloth_count(k, S_DECLINED, 1);
    else if (h > 0) cloth_count(k, S_PART, 1), cloth_count(k, S_UNCHECKED, 1);
    else cloth_count(k, S_UNCHECKED, 1);
}

/* the label passes (link, bend link, tether): the host's answer waits at the loop's exit for the lifted loop */
static _Thread_local struct {
    int k;   /* the pass, -1: none */
    int flags_dead;   /* (cloth_compare's: the lifted loop's exit keeps only some NZCV bits) */
    int regs;         /* (the capsule's records: want holds the registers the lifted loop must leave) */
    uint64_t records;
    ClothCopy cp;
    Ctx want;
} cloth_pending = {.k = -1};

static inline int cloth_checking(void) { return __atomic_load_n(&cloth_mode_now, __ATOMIC_RELAXED) == CLOTH_CHECK; }

static void cloth_exit(Ctx *c, int k) {
    if (cloth_pending.k != k) return;
    cloth_pending.k = -1;
    cloth_compare(k, &cloth_pending.want, c, &cloth_pending.cp, cloth_pending.flags_dead, cloth_pending.records);
    cloth_call_done();
}

static inline int overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a < b + bn && b < a + an; }
static inline uint64_t lo64(uint32_t a, uint32_t b) { return (uint64_t)a | (uint64_t)b << 32; }
static inline void setq(Ctx *c, int r, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { c->vreg[r][0] = lo64(a, b), c->vreg[r][1] = lo64(d, e); }
#define CLOTH_TABLE_PTR 0x84ca4680ull   /* the solver's constants (adrp + ldr; [+0x50], [+0x60], [+0x270] ... read at run time) */

/* The answers return -1 when check mode cannot compare the call (cp given: the copy refused), 0 declined, otherwise the
   splice's code. With cp the kernel writes the copy and nothing is marked. */
#define WRITTEN(cp, p, n) do { if (!(cp)) HOS_WRITTEN((p), (n)); } while (0)

/* ---- f_81c7f880: the bending pass --------------------------------------------------------------------------------- */
/* w0 = count, x1 = particle slots, x2 = particle data, x3 = records (32 bytes: six floats, then slots a, d, b, c as u16),
   x4 = a threshold pair (read once), x5 = a scalar (read every record); two pairs of the constants table (read once). It
   writes only the slots, and leaves x8-x15, v0-v7, v16-v26 and NZCV. 1: every record done (the registers written), 2:
   the first `done` records done, the lifted routine does the rest (bend_rest: w0 = the records left, x3 at the first) */
static _Thread_local int bend_inside;   /* (the lifted routine called from the hook: its splice must not answer again) */

/* HOS_CLOTH_DECLINES: the kernel stopped at record b->done: its reason counted, and the call captured from there */
static void bend_declined(const Ctx *c, const ClothBend *b, uint64_t p, const uint8_t *tp, const uint8_t *t, const uint8_t *th) {
    ClothDxKey *e = cloth_dx_record(K_BEND, cloth_bend_81c7f880_why(b, b->done, &cloth_dn.why), b->n, b->done);
    if (!e) return;
    static const int at[4] = {0x18, 0x1a, 0x1c, 0x1e};
    const uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], n = b->n, d = b->done;
    uint32_t lo, hi;
    cloth_u16_span(b->rec, d, n, 32, at, 4, &lo, &hi);
    const uint64_t span = 16 * (uint64_t)(hi - lo + 1);
    const ClothCapRegion r[7] = {
        {x1 + 16 * (uint64_t)lo, b->pos + 16 * (size_t)lo, span, 1}, {x2 + 16 * (uint64_t)lo, b->pdata + 16 * (size_t)lo, span, 2},
        {x3 + 32 * d, b->rec + 32 * d, 32 * (n - d), 3}, {c->x[4], th, 8, 5}, {c->x[5], b->k, 4, 6}, {CLOTH_TABLE_PTR, tp, 8, 7},
        {p + 0x50, t, 0x18, 8}};
    Ctx s = *c;
    s.x[0] = n - d, s.x[3] = x3 + 32 * d, s.fpsr = c->fpsr | (d ? b->fpsr : 0);
    const uint64_t meta[4] = {x3 + 32 * d, n - d, 0, 0};
    cloth_cap_write(K_BEND, e, &s, n, (uint32_t)d, meta, r, 7);
}

static int bend_answer(Ctx *c, ClothCopy *cp, uint32_t *done) {
    const uint32_t w0 = (uint32_t)c->x[0];
    if ((int32_t)w0 < 1) {   /* cmp w0, #1; b.lt -> ret */
        const uint32_t r = w0 - 1u;
        c->n = (uint8_t)(r >> 31), c->z = (uint8_t)(r == 0), c->c = (uint8_t)(w0 >= 1u);
        c->v = (uint8_t)(((w0 ^ 1u) & (w0 ^ r)) >> 31);
        return 1;
    }
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_BEND, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], n = w0;
    const uint8_t *tp = (const uint8_t *)hos_guest_range(CLOTH_TABLE_PTR, 8);
    if (!tp) return decline("memory: the constants' pointer");
    uint64_t p;
    memcpy(&p, tp, 8);
    const uint8_t *t = (const uint8_t *)hos_guest_range(p + 0x50, 0x18), *th = (const uint8_t *)hos_guest_range(x4, 8);
    uint8_t *pos = (uint8_t *)hos_guest_range(x1, CLOTH_SPAN);
    const uint8_t *pd = (const uint8_t *)hos_guest_range(x2, CLOTH_SPAN);
    const uint8_t *rec = (const uint8_t *)hos_guest_range(x3, 32 * n), *kp = (const uint8_t *)hos_guest_range(x5, 4);
    if (!t || !th || !pos || !pd || !rec || !kp)
        return decline(!t ? "memory: the constants" : !th ? "memory: [x4]" : !pos ? "memory: particle slots (1 MB)" :
                       !pd ? "memory: particle data (1 MB)" : !rec ? "memory: records" : "memory: [x5]");
    /* (what the game reads once at entry must not be reachable by a slot store: the lifted rest would read it again) */
    if (overlaps(x1, CLOTH_SPAN, x4, 8) || overlaps(x1, CLOTH_SPAN, CLOTH_TABLE_PTR, 8) || overlaps(x1, CLOTH_SPAN, p + 0x50, 0x18))
        return decline("overlap: the slots reach [x4] or the constants");
    if (cp) {
        static const int at[4] = {0x18, 0x1a, 0x1c, 0x1e};
        const uint32_t top = top_u16(rec, n, 32, at, 4);
        const uint8_t *reg[3] = {rec, pd, kp};
        const size_t reg_n[3] = {(size_t)(32 * n), 16 * ((size_t)top + 1), 4};
        if (!cloth_copy(cp, pos, top, reg, reg_n, 3, rec, n, 32, at, 4)) return -1;
        pos = cp->buf;
    }
    ClothBend b;
    b.pos = pos, b.pdata = pd, b.rec = rec, b.k = kp, b.n = (uint32_t)n, b.fz = (int)((c->fpcr >> 24) & 1);
    b.fpsr_in = (uint32_t)c->fpsr;
    memcpy(b.v0, th, 8), memcpy(b.v2, t, 8), memcpy(b.v1, t + 0x10, 8);
    cloth_bend_81c7f880(&b);
    *done = b.done;
    if (__builtin_expect(b.done < n, 0) && __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0) bend_declined(c, &b, p, tp, t, th);
    if (b.done == 0) return 0;
    c->fpsr |= b.fpsr;
    if (b.slot_lo <= b.slot_hi) WRITTEN(cp, pos + 16 * (size_t)b.slot_lo, 16 * (size_t)(b.slot_hi - b.slot_lo + 1));
    if (b.done < n) return 2;
    const ClothBendLast *z = &b.last;
    c->x[8] = 0, c->x[9] = x3 + 0x10 + 32 * n, c->x[10] = 0x7fffff;
    c->x[11] = (uint64_t)z->ic << 4, c->x[12] = (uint64_t)z->ib << 4, c->x[13] = (uint64_t)z->ia << 4;
    c->x[14] = (uint64_t)z->id << 4, c->x[15] = x2 + ((uint64_t)z->ic << 4);
    c->vreg[0][0] = lo64(b.v0[0], b.v0[1]), c->vreg[0][1] = 0;
    c->vreg[1][0] = lo64(b.v1[0], b.v1[1]), c->vreg[1][1] = 0;
    c->vreg[2][0] = lo64(b.v2[0], b.v2[1]), c->vreg[2][1] = 0;
    c->vreg[3][0] = 0, c->vreg[3][1] = 0;
    const uint32_t *const q4[6] = {z->v4, z->v5, z->v6, z->v7, z->v16, z->v25};
    static const int r4[6] = {4, 5, 6, 7, 16, 25};
    for (int k = 0; k < 6; k++) c->vreg[r4[k]][0] = lo64(q4[k][0], q4[k][1]), c->vreg[r4[k]][1] = lo64(q4[k][2], q4[k][3]);
    c->vreg[17][0] = z->imc, c->vreg[17][1] = 0;
    c->vreg[18][0] = z->ima, c->vreg[18][1] = 0;
    c->vreg[19][0] = z->rec[5], c->vreg[19][1] = 0;
    c->vreg[20][0] = lo64(z->v20[0], z->v20[1]), c->vreg[20][1] = 0;
    c->vreg[21][0] = lo64(z->v21[0], z->v21[1]), c->vreg[21][1] = 0;
    c->vreg[22][0] = z->rec[2], c->vreg[22][1] = 0;
    c->vreg[23][0] = c->vreg[23][1] = lo64(z->rec[0], z->rec[0]);
    c->vreg[24][0] = z->rec[1], c->vreg[24][1] = 0;
    c->vreg[26][0] = z->rec[3], c->vreg[26][1] = 0;
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* subs x8, x8, #1 reaching 0 */
    return 1;
}

/* "if (hos_cloth_81c7f880(c, f_81c7f880)) return;" first in the lifted routine */
int hos_cloth_81c7f880(Ctx *c, A64Fn lifted) {
    if (bend_inside) return 0;
    const int mode = cloth_mode();
    if (!mode) return 0;
    const uint64_t n = (uint32_t)c->x[0], rn = (int32_t)n > 0 ? n : 0;
    const int dx = cloth_dx();
    cloth_count(K_BEND, S_CALLS, 1);
    if (mode == CLOTH_CHECK) {
        Ctx want = *c;
        ClothCopy cp = {0};
        uint32_t done = 0;
        const int h = bend_answer(&want, &cp, &done);
        if (__builtin_expect(dx, 0) && h >= 0) cloth_dx_call(K_BEND, rn, h == 1 ? rn : h >= 2 ? done : 0, h != 1);
        bend_inside = 1;
        lifted(c);
        bend_inside = 0;
        if (h == 1) {
            cloth_count(K_BEND, S_ALL, 1), cloth_count(K_BEND, S_REC_NATIVE, (long)rn);
            cloth_compare(K_BEND, &want, c, &cp, 1, n);
        } else {
            cloth_check_other(K_BEND, h);
        }
        cloth_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    uint32_t done = 0;
    const int h = bend_answer(c, NULL, &done);
    if (__builtin_expect(dx, 0)) cloth_dx_call(K_BEND, rn, h == 1 ? rn : h == 2 ? done : 0, h != 1);
    if (h == 1) {
        cloth_count(K_BEND, S_ALL, 1), cloth_count(K_BEND, S_REC_NATIVE, (long)rn), cloth_call_done();
        return 1;
    }
    if (h == 0) {
        cloth_count(K_BEND, S_DECLINED, 1), cloth_count(K_BEND, S_REC_LIFTED, (long)rn), cloth_call_done();
        return 0;
    }
    /* the first `done` records were the host's: the lifted routine does the rest from there (w0 = the records left, x3 at
       the first of them: the same routine state; it leaves the same registers), then x0 and x3 are given back */
    cloth_count(K_BEND, S_PART, 1), cloth_count(K_BEND, S_REC_NATIVE, done), cloth_count(K_BEND, S_REC_LIFTED, (long)(n - done));
    const uint64_t s0 = c->x[0], s3 = c->x[3];
    c->x[0] = n - done, c->x[3] = s3 + 32ull * done;
    bend_inside = 1;
    lifted(c);
    bend_inside = 0;
    c->x[0] = s0, c->x[3] = s3;
    cloth_call_done();
    return 1;
}

/* ---- f_81c86720's loop: the standard link constraints ------------------------------------------------------------- */
/* At L_81c868a8: x9 = the count (>= 1), x20 the constraint set (+0x28: the links, 12 bytes: u16 a, u16 b, rest length,
   stiffness), x23 the particle slots, x24 the particle data, v0 lane 0 the solve's scalar. 1: every link done, the
   registers as the loop leaves them (-> L_81c86978); 2: the first `done` links done, x9-x11 as the loop's head has them
   for the next (-> L_81c868c0, the lifted loop does the rest) */
/* HOS_CLOTH_DECLINES, the three label passes: the kernel stopped at record `done` of `n` (its reason in cloth_dn.why, `found`
   the why function's answer): counted, and the call captured from there (x9 = the records left) */
static void label_declined(int k, int found, const Ctx *c, uint64_t n, uint32_t d, uint32_t fpsr, uint64_t recs, size_t size,
                           const uint8_t *rec, const uint8_t *pos, const uint8_t *pd, const uint8_t *op, uint64_t p,
                           const uint8_t *tp, const uint8_t *t) {
    ClothDxKey *e = cloth_dx_record(k, found, n, d);
    if (!e) return;
    static const int at[2] = {0, 2};
    uint32_t lo, hi;
    cloth_u16_span(rec, d, n, size, at, 2, &lo, &hi);
    const uint64_t span = 16 * (uint64_t)(hi - lo + 1);
    ClothCapRegion r[7];
    int nr = 0;
    r[nr++] = (ClothCapRegion){c->x[23] + 16 * (uint64_t)lo, pos + 16 * (size_t)lo, span, 1};
    if (pd) r[nr++] = (ClothCapRegion){c->x[24] + 16 * (uint64_t)lo, pd + 16 * (size_t)lo, span, 2};
    r[nr++] = (ClothCapRegion){recs + size * d, rec + size * d, size * (n - d), 3};
    r[nr++] = (ClothCapRegion){c->x[20] + 0x28, op, 8, 4};
    if (tp) r[nr++] = (ClothCapRegion){CLOTH_TABLE_PTR, tp, 8, 7}, r[nr++] = (ClothCapRegion){p + 0x50, t, 8, 8};
    Ctx s = *c;
    s.x[9] = n - d, s.fpsr = c->fpsr | (d ? fpsr : 0);
    const uint64_t meta[4] = {recs + size * d, n - d, 0, 0};
    cloth_cap_write(k, e, &s, n, d, meta, r, nr);
}

static int link_answer(Ctx *c, ClothCopy *cp, uint32_t *done) {
    const uint64_t n = c->x[9];
    if (n - 1 >= 0x7fffffffull) return decline("count");   /* (not reachable from the label) */
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_LINK, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint8_t *op = (const uint8_t *)hos_guest_range(c->x[20] + 0x28, 8);
    if (!op) return decline("memory: the object's +0x28");
    uint64_t r0;
    memcpy(&r0, op, 8);
    const uint8_t *rec = (const uint8_t *)hos_guest_range(r0, 12 * n);
    uint8_t *pos = (uint8_t *)hos_guest_range(c->x[23], CLOTH_SPAN);
    const uint8_t *pd = (const uint8_t *)hos_guest_range(c->x[24], CLOTH_SPAN);
    if (!rec || !pos || !pd)
        return decline(!rec ? "memory: records" : !pos ? "memory: particle slots (1 MB)" : "memory: particle data (1 MB)");
    if (cp) {
        static const int at[2] = {0, 2};
        const uint32_t top = top_u16(rec, n, 12, at, 2);
        const uint8_t *reg[2] = {rec, pd};
        const size_t reg_n[2] = {(size_t)(12 * n), 16 * ((size_t)top + 1)};
        if (!cloth_copy(cp, pos, top, reg, reg_n, 2, rec, n, 12, at, 2)) return -1;
        pos = cp->buf;
    }
    ClothLink b;
    b.pos = pos, b.pdata = pd, b.rec = rec, b.n = (uint32_t)n, b.fz = (int)((c->fpcr >> 24) & 1);
    b.fpsr_in = (uint32_t)c->fpsr;
    b.s0 = (uint32_t)c->vreg[0][0];
    cloth_link_81c86720(&b);
    *done = b.done;
    if (__builtin_expect(b.done < n, 0) && __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0)
        label_declined(K_LINK, cloth_link_81c86720_why(&b, b.done, &cloth_dn.why), c, n, b.done, b.fpsr, r0, 12, rec, b.pos, pd, op,
                       0, NULL, NULL);
    if (b.done == 0) return 0;
    c->fpsr |= b.fpsr;
    WRITTEN(cp, pos + 16 * (size_t)b.slot_lo, 16 * (size_t)(b.slot_hi - b.slot_lo + 1));
    c->x[11] = 0x7fffff;
    if (b.done == n) {
        const ClothLinkLast *z = &b.last;
        c->x[9] = 0, c->x[10] = r0 + 4 + 12 * n;
        c->x[12] = (uint64_t)z->ib << 4, c->x[13] = (uint64_t)z->ia << 4, c->x[14] = r0 + 12 * n - 4;
        c->vreg[1][0] = lo64(z->b2[0], z->b2[1]), c->vreg[1][1] = lo64(z->b2[2], z->b2[3]);
        c->vreg[2][0] = lo64(z->br[0], z->br[1]), c->vreg[2][1] = lo64(z->br[2], z->br[3]);
        c->vreg[3][0] = c->vreg[3][1] = lo64(z->r, z->r);
        c->vreg[4][0] = z->ima, c->vreg[4][1] = 0;
        c->vreg[5][0] = z->imb, c->vreg[5][1] = 0;
        c->vreg[6][0] = z->k, c->vreg[6][1] = 0;
        c->vreg[7][0] = lo64(z->a[0], z->a[1]), c->vreg[7][1] = lo64(z->a[2], z->a[3]);
        c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* subs x9, x9, #1 reaching 0 */
        return 1;
    }
    c->x[9] = n - b.done, c->x[10] = r0 + 4 + 12ull * b.done;
    return 2;
}

/* ---- f_81c7d2e0's loop: the bend link constraints ------------------------------------------------------------------ */
/* At L_81c7d468: x9 = the count (>= 1), x20 the constraint set (+0x28: the links, 20 bytes: u16 p1, u16 p2, lo, hi, k_lo,
   k_hi), x23 the particle slots, x24 the particle data, v0 the scale; the entry block reads the table's +0x50 pair into
   d16. 1: every link done (-> L_81c7d55c); 2: the first `done` links done, x9-x11 and v16 as the loop's head has them for
   the next (-> L_81c7d480) */
static int bend_link_answer(Ctx *c, ClothCopy *cp, uint32_t *done) {
    const uint64_t n = c->x[9];
    if (n < 1 || n >= 0x80000000ull) return decline("count");   /* (cannot happen at this label) */
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_BEND_LINK, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint64_t x20 = c->x[20], x23 = c->x[23], x24 = c->x[24];
    const uint8_t *tp = (const uint8_t *)hos_guest_range(CLOTH_TABLE_PTR, 8);
    const uint8_t *op = (const uint8_t *)hos_guest_range(x20 + 0x28, 8);
    if (!tp || !op) return decline(!tp ? "memory: the constants' pointer" : "memory: the object's +0x28");
    uint64_t p, x10;
    memcpy(&p, tp, 8), memcpy(&x10, op, 8);
    const uint8_t *t = (const uint8_t *)hos_guest_range(p + 0x50, 8);
    uint8_t *pos = (uint8_t *)hos_guest_range(x23, CLOTH_SPAN);
    const uint8_t *pd = (const uint8_t *)hos_guest_range(x24, CLOTH_SPAN);
    const uint8_t *rec = (const uint8_t *)hos_guest_range(x10, 20 * n);
    if (!t || !pos || !pd || !rec)
        return decline(!t ? "memory: the constants" : !pos ? "memory: particle slots (1 MB)" : !pd ? "memory: particle data (1 MB)" :
                       "memory: records");
    if (cp) {
        static const int at[2] = {0, 2};
        const uint32_t top = top_u16(rec, n, 20, at, 2);
        const uint8_t *reg[2] = {rec, pd};
        const size_t reg_n[2] = {(size_t)(20 * n), 16 * ((size_t)top + 1)};
        if (!cloth_copy(cp, pos, top, reg, reg_n, 2, rec, n, 20, at, 2)) return -1;
        pos = cp->buf;
    }
    ClothBendLink b;
    b.pos = pos, b.pdata = pd, b.rec = rec, b.n = (uint32_t)n, b.fz = (int)((c->fpcr >> 24) & 1);
    b.fpsr_in = (uint32_t)c->fpsr;
    memcpy(b.c, t, 8);
    b.s0 = (uint32_t)c->vreg[0][0];
    cloth_link_81c7d2e0(&b);
    *done = b.done;
    if (__builtin_expect(b.done < n, 0) && __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0)
        label_declined(K_BEND_LINK, cloth_link_81c7d2e0_why(&b, b.done, &cloth_dn.why), c, n, b.done, b.fpsr, x10, 20, rec, b.pos,
                       pd, op, p, tp, t);
    if (b.done == 0) return 0;
    c->fpsr |= b.fpsr;
    WRITTEN(cp, pos + 16 * (size_t)b.slot_lo, 16 * (size_t)(b.slot_hi - b.slot_lo + 1));
    c->x[11] = 0x7fffff;
    c->vreg[16][0] = lo64(b.c[0], b.c[1]), c->vreg[16][1] = 0;
    if (b.done == n) {
        const ClothBendLinkLast *z = &b.last;
        c->x[9] = 0, c->x[10] = x10 + 20 * n;
        c->x[12] = (uint64_t)z->p2 << 4, c->x[13] = (uint64_t)z->p1 << 4, c->x[14] = x24 + ((uint64_t)z->p2 << 4);
        c->vreg[1][0] = lo64(z->v1[0], z->v1[1]), c->vreg[1][1] = lo64(z->v1[2], z->v1[3]);
        c->vreg[2][0] = lo64(z->v2[0], z->v2[1]), c->vreg[2][1] = lo64(z->v2[2], z->v2[3]);
        c->vreg[3][0] = z->m2, c->vreg[3][1] = 0;
        c->vreg[4][0] = c->vreg[4][1] = lo64(z->r, z->r);
        c->vreg[5][0] = lo64(z->v5[0], z->v5[1]), c->vreg[5][1] = 0;
        c->vreg[6][0] = z->k_hi, c->vreg[6][1] = 0;
        c->vreg[7][0] = z->k_lo, c->vreg[7][1] = 0;
        c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* subs x9, x9, #1 reaching 0 */
        return 1;
    }
    c->x[9] = n - b.done, c->x[10] = x10 + 20ull * b.done;
    return 2;
}

/* ---- f_81c88940's loop: the tethers --------------------------------------------------------------------------------- */
/* At L_81c88ac0: x9 = the count (>= 1), x20 the constraint (+0x28: the records, 12 bytes: u16 i, u16 j, rest, stiffness),
   x23 the particle slots (the only memory written), v0 lane 0 the scalar. 1: every record done (-> L_81c88b68); 2: the
   first `done` done, x9-x11 and v7 as the loop's head has them (-> L_81c88ae0) */
static int tether_answer(Ctx *c, ClothCopy *cp, uint32_t *done) {
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_TETHER, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint64_t n = c->x[9], x23 = c->x[23];
    if (n == 0 || n >= 0x80000000ull) return decline("count");
    const uint8_t *o = (const uint8_t *)hos_guest_range(c->x[20] + 0x28, 8);
    if (!o) return decline("memory: the object's +0x28");
    uint64_t recs;
    memcpy(&recs, o, 8);
    uint8_t *pos = (uint8_t *)hos_guest_range(x23, CLOTH_SPAN);
    const uint8_t *rec = (const uint8_t *)hos_guest_range(recs, 12 * n);
    if (!pos || !rec) return decline(!pos ? "memory: particle slots (1 MB)" : "memory: records");
    if (cp) {
        static const int at[2] = {0, 2};
        const uint32_t top = top_u16(rec, n, 12, at, 2);
        const uint8_t *reg[1] = {rec};
        const size_t reg_n[1] = {(size_t)(12 * n)};
        if (!cloth_copy(cp, pos, top, reg, reg_n, 1, rec, n, 12, at, 2)) return -1;
        pos = cp->buf;
    }
    ClothTether t;
    t.pos = pos, t.rec = rec, t.n = (uint32_t)n, t.s0 = (uint32_t)c->vreg[0][0], t.fz = (int)((c->fpcr >> 24) & 1);
    t.fpsr_in = (uint32_t)c->fpsr;
    cloth_tether_81c88940(&t);
    *done = t.done;
    if (__builtin_expect(t.done < n, 0) && __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0)
        label_declined(K_TETHER, cloth_tether_81c88940_why(&t, t.done, &cloth_dn.why), c, n, t.done, t.fpsr, recs, 12, rec, t.pos,
                       NULL, o, 0, NULL, NULL);
    if (t.done == 0) return 0;
    c->fpsr |= t.fpsr;
    if (t.slot_lo <= t.slot_hi) WRITTEN(cp, pos + 16 * (size_t)t.slot_lo, 16 * (size_t)(t.slot_hi - t.slot_lo + 1));
    c->x[11] = 0x7fffff;
    setq(c, 7, 0, 0, 0, 0);
    if (t.done < n) {
        c->x[9] = n - t.done, c->x[10] = recs + 4 + 12ull * t.done;
        return 2;
    }
    const ClothTetherLast *z = &t.last;
    c->x[9] = 0, c->x[10] = recs + 4 + 12 * n, c->x[12] = z->j, c->x[13] = recs + 12 * (n - 1) + 8, c->x[14] = z->i;
    setq(c, 1, z->P2[0], z->P2[1], z->P2[2], z->P2[3]);
    setq(c, 2, z->delta[0], z->delta[1], z->delta[2], z->delta[3]);
    setq(c, 3, z->g, z->g, z->g, z->g);
    setq(c, 4, z->len, z->len, 0, 0);
    setq(c, 5, z->r, z->r, z->r, z->r);
    setq(c, 6, z->stiff, z->stiff, 0, 0);
    c->n = 0, c->z = 1, c->c = 1, c->v = 0;   /* subs x9, x9, #1 reaching 0 */
    return 1;
}

/* the three label hooks: the answer (on), or the answer into copies and the lifted loop for real, compared at the exit */
static int label_hook(Ctx *c, int k, int (*answer)(Ctx *, ClothCopy *, uint32_t *)) {
    const int mode = cloth_mode();
    if (!mode) return 0;
    const uint64_t n = c->x[9], rn = n < 0x80000000ull ? n : 0;
    const int dx = cloth_dx();
    cloth_count(k, S_CALLS, 1);
    uint32_t done = 0;
    if (mode == CLOTH_CHECK) {
        cloth_pending.k = -1;   /* (a pending answer left by a loop that did not reach its exit: dropped) */
        cloth_pending.want = *c;
        ClothCopy cp = {0};
        const int h = answer(&cloth_pending.want, &cp, &done);
        if (__builtin_expect(dx, 0) && h >= 0) cloth_dx_call(k, rn, h == 1 ? rn : h >= 2 ? done : 0, h != 1);
        if (h == 1) {
            cloth_count(k, S_ALL, 1), cloth_count(k, S_REC_NATIVE, (long)n);
            cloth_pending.k = k, cloth_pending.cp = cp, cloth_pending.records = n, cloth_pending.flags_dead = 0;
            return 0;   /* (the lifted loop runs; its exit compares) */
        }
        cloth_check_other(k, h);
        cloth_call_done();
        return 0;
    }
    const int h = answer(c, NULL, &done);
    if (__builtin_expect(dx, 0)) cloth_dx_call(k, rn, h == 1 ? rn : h == 2 ? done : 0, h != 1);
    if (h == 1) cloth_count(k, S_ALL, 1), cloth_count(k, S_REC_NATIVE, (long)n);
    else if (h == 2) cloth_count(k, S_PART, 1), cloth_count(k, S_REC_NATIVE, done), cloth_count(k, S_REC_LIFTED, (long)(n - done));
    else cloth_count(k, S_DECLINED, 1), cloth_count(k, S_REC_LIFTED, (long)n);
    cloth_call_done();
    return h > 0 ? h : 0;
}

/* "L_81c868a8:;" then "switch (hos_cloth_81c86720(c)) { case 1: goto L_81c86978; case 2: goto L_81c868c0; ... }";
   "L_81c86978:;" then "hos_cloth_81c86720_exit(c);" */
int hos_cloth_81c86720(Ctx *c) { return label_hook(c, K_LINK, link_answer); }
void hos_cloth_81c86720_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_LINK); }
/* "L_81c7d468:;" then "{ const int _h = hos_cloth_81c7d2e0(c); if (_h == 1) goto L_81c7d55c; if (_h == 2) goto L_81c7d480; }";
   "L_81c7d55c:;" then "hos_cloth_81c7d2e0_exit(c);" */
int hos_cloth_81c7d2e0(Ctx *c) { return label_hook(c, K_BEND_LINK, bend_link_answer); }
void hos_cloth_81c7d2e0_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_BEND_LINK); }
/* "L_81c88ac0:;" then "{ const int _h = hos_cloth_81c88940(c); if (_h == 1) goto L_81c88b68; if (_h == 2) goto L_81c88ae0; }";
   "L_81c88b68:;" then "hos_cloth_81c88940_exit(c);" */
int hos_cloth_81c88940(Ctx *c) { return label_hook(c, K_TETHER, tether_answer); }
void hos_cloth_81c88940_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_TETHER); }

/* ---- f_81c7bd00: the skinned-anchor distance pass ----------------------------------------------------------------- */
/* s0 = [x0+0x6c] * [x4]; x5 (if not null) points at a scale (+0x18, +0x1c, +0x20) compared with 1.0; records [x0+0x28]
   (16 bytes: u16 particle, u16 vertex, radius; count [x0+0x30]) or, when that count is 0, [x0+0x38] (20 bytes, + a
   stiffness; count [x0+0x40]); x3 the skin: vertices [x3+0x18], stride u8 [x3+0x24], the matrix [x3+0x90..+0xd0); x1 the
   particle slots, the only memory written; the table's +0x270 (eps) and +0x50 (the FMIN pair).
     1   every record done: the registers, NZCV, FPSR and memory are the routine's at its RET
     2-5 the first `done` records done; the registers set to what the routine holds at that loop's head for the next record
         (V1 0x81c7bd60 16-byte scaled, V2 0x81c7be4c 16-byte, V3 0x81c7bf2c 20-byte, V4 0x81c7c020 20-byte scaled): x8 the
         record, x9 the end (or the bytes left), x10 = 0x7fffff, v0 s0, v1 eps, v2 the pair, v3 = 0 (scaled). Every other
         register the loop reads it writes first, and what was read once at entry is not read again, so the lifted rest
         gives the same registers and memory */
static _Thread_local int anchor_resumed;   /* (the lifted loop does the rest: its exit gives NZCV the Arm value) */
static _Thread_local int anchor_inside;    /* (check mode: the lifted routine called from the hook) */

static inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint64_t ld64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline int in_r(uint32_t u) { const uint32_t a = u & 0x7fffffffu; return a == 0 || a - 0x20000000u < 0x3f000000u; }
static inline int plain(uint32_t u) { const uint32_t a = u & 0x7fffffffu; return a <= 0x7f800000u && (a == 0 || a >= 0x00800000u); }
static inline float fbits(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static inline uint32_t bitsf(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline void setq4(Ctx *c, int r, const uint32_t *v) { setq(c, r, v[0], v[1], v[2], v[3]); }
/* FCMP a, b of two non-NaN values as NZCV (equal 0110, less 1000, greater 0010) */
static inline uint32_t fcmp_nzcv(uint32_t a, uint32_t b) {
    const float x = fbits(a), y = fbits(b);
    return x == y ? 6u : x < y ? 8u : 2u;
}
static inline void set_nzcv(Ctx *c, uint32_t f) { c->n = (f >> 3) & 1, c->z = (f >> 2) & 1, c->c = (f >> 1) & 1, c->v = f & 1; }

/* HOS_CLOTH_DECLINES: the kernel stopped at record a->done: its reason counted, and the call captured from there */
static void anchor_declined(const Ctx *c, const ClothAnchor *a, uint64_t recs, const uint8_t *o, const uint8_t *x4p,
                            const uint8_t *s, const uint8_t *skin, uint64_t base, const uint8_t *tp, uint64_t tab,
                            const uint8_t *eps, const uint8_t *pair) {
    ClothDxKey *e = cloth_dx_record(K_ANCHOR, cloth_anchor_81c7bd00_why(a, a->done, &cloth_dn.why), a->n, a->done);
    if (!e) return;
    static const int at_p[1] = {0}, at_a[1] = {2};
    const uint64_t n = a->n, d = a->done, size = a->size;
    uint32_t lo, hi, alo, ahi;
    cloth_u16_span(a->rec, d, n, (size_t)size, at_p, 1, &lo, &hi);
    cloth_u16_span(a->rec, d, n, (size_t)size, at_a, 1, &alo, &ahi);
    ClothCapRegion r[10];
    int nr = 0;
    r[nr++] = (ClothCapRegion){c->x[0] + 0x28, o, 0x48, 4};
    r[nr++] = (ClothCapRegion){c->x[4], x4p, 8, 5};
    if (s) r[nr++] = (ClothCapRegion){c->x[5] + 0x18, s, 12, 12};
    r[nr++] = (ClothCapRegion){c->x[3] + 0x18, skin, 0xb8, 10};
    r[nr++] = (ClothCapRegion){base + (uint64_t)a->stride * alo, a->anchor + (size_t)a->stride * alo,
                               (uint64_t)a->stride * (ahi - alo) + 16, 11};
    r[nr++] = (ClothCapRegion){recs + size * d, a->rec + size * d, size * (n - d), 3};
    r[nr++] = (ClothCapRegion){c->x[1] + 16 * (uint64_t)lo, a->pos + 16 * (size_t)lo, 16 * (uint64_t)(hi - lo + 1), 1};
    r[nr++] = (ClothCapRegion){CLOTH_TABLE_PTR, tp, 8, 7};
    r[nr++] = (ClothCapRegion){tab + 0x270, eps, 16, 9};
    r[nr++] = (ClothCapRegion){tab + 0x50, pair, 8, 8};
    Ctx sc = *c;
    sc.fpsr = c->fpsr | (d ? a->fpsr : 0);
    const uint64_t meta[4] = {recs + size * d, n - d, size, 0};
    cloth_cap_write(K_ANCHOR, e, &sc, n, (uint32_t)d, meta, r, nr);
}

static int anchor_answer(Ctx *c, ClothCopy *cp, uint32_t *done, uint64_t *count) {
    *count = 0;
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_ANCHOR, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint64_t x0 = c->x[0], x1 = c->x[1], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5];
    const uint8_t *o = (const uint8_t *)hos_guest_range(x0 + 0x28, 0x48), *x4p = (const uint8_t *)hos_guest_range(x4, 8);
    if (!o || !x4p) return decline(!o ? "memory: the object" : "memory: [x4]");
    /* fmul s0, s0, s1: [x0+0x6c] * [x4] (both in the class: the product is exact IEEE, no flag but IXC) */
    const uint32_t fa = ld32(o + 0x44), fbx = ld32(x4p);
    if (!in_r(fa) || !in_r(fbx))
        return !in_r(fa) ? decline_value("s0 factor [x0+0x6c]", -1, fa, CR_R) : decline_value("s0 factor [x4]", -1, fbx, CR_R);
    const uint32_t s0 = bitsf(fbits(fa) * fbits(fbx));
    int scaled = 0;
    uint32_t sc[3] = {0, 0, 0}, nzcv0 = 0;
    const uint8_t *s = NULL;
    if (x5) {   /* the scale: compared with 1.0 (fcmp, fccmp, fccmp); no NaN, no subnormal: no flag */
        s = (const uint8_t *)hos_guest_range(x5 + 0x18, 12);
        if (!s) return decline("memory: the scale [x5+0x18]");
        for (int k = 0; k < 3; k++) {
            sc[k] = ld32(s + 4 * k);
            if (!plain(sc[k])) return decline_value("the scale [x5+0x18]", k, sc[k], CR_PLAIN);
        }
        nzcv0 = fcmp_nzcv(sc[0], 0x3f800000u);
        if (nzcv0 == 6u) nzcv0 = fcmp_nzcv(sc[1], 0x3f800000u);
        else nzcv0 = 0;
        if (nzcv0 == 6u) nzcv0 = fcmp_nzcv(sc[2], 0x3f800000u);
        else nzcv0 = 0;
        scaled = nzcv0 != 6u;
    }
    const int32_t n16 = (int32_t)ld32(o + 0x30 - 0x28), n20 = (int32_t)ld32(o + 0x40 - 0x28);
    const int s20 = n16 == 0;
    const int32_t ns = s20 ? n20 : n16;
    if (ns < 0) return decline("count");
    if (ns == 0) {   /* both lists empty: the prologue's registers, x9 = 0, and RET */
        c->vreg[0][0] = s0, c->vreg[0][1] = 0;
        if (x5) {
            setq(c, 1, sc[0], 0, 0, 0), setq(c, 2, sc[1], 0, 0, 0), setq(c, 3, sc[2], 0, 0, 0), setq(c, 4, 0x3f800000u, 0, 0, 0);
            set_nzcv(c, nzcv0);
        } else {
            c->vreg[1][0] = ld64(x4p), c->vreg[1][1] = 0;
        }
        c->x[9] = 0;
        return 1;
    }
    const uint64_t n = (uint32_t)ns, size = s20 ? 20 : 16;
    *count = n;
    const uint64_t recs = ld64(o + (s20 ? 0x38 : 0x28) - 0x28);
    const uint8_t *tp = (const uint8_t *)hos_guest_range(CLOTH_TABLE_PTR, 8);
    if (!tp) return decline("memory: the constants' pointer");
    const uint64_t tab = ld64(tp);
    const uint8_t *eps = (const uint8_t *)hos_guest_range(tab + 0x270, 16), *pair = (const uint8_t *)hos_guest_range(tab + 0x50, 8);
    const uint8_t *skin = (const uint8_t *)hos_guest_range(x3 + 0x18, 0xb8);
    uint8_t *pos = (uint8_t *)hos_guest_range(x1, CLOTH_SPAN);
    const uint8_t *rec = (const uint8_t *)hos_guest_range(recs, size * n);
    if (!eps || !pair || !skin || !pos || !rec)
        return decline(!eps || !pair ? "memory: the constants" : !skin ? "memory: the skin" : !pos ? "memory: particle slots (1 MB)" :
                       "memory: records");
    const uint64_t base = ld64(skin), stride = skin[0x24 - 0x18];
    const uint8_t *anchor = (const uint8_t *)hos_guest_range(base, stride * 0xffff + 16);
    if (!anchor) return decline("memory: anchor vertices (stride * 0xffff)");
    /* (what the kernel reads once but the routine reads every record must be out of the slot stores' reach: the skin's
       vertex base, stride and matrix [x3+0x18, x3+0xd0), and the scaled loops' [x5+0x18]. The stores go to the slots the
       records name, 16 bytes each; when the slots' whole u16 reach (1 MB) meets those, the records' own slot range
       [lo, hi] decides, provided no store can reach the records themselves (else a store could change a later record's
       slot): the routine then writes only within x1 + 16 * [lo, hi + 1), as the records name them at entry) */
    if (overlaps(x1, CLOTH_SPAN, x3 + 0x18, 0xb8) || (scaled && overlaps(x1, CLOTH_SPAN, x5 + 0x18, 4))) {
        static const int at_p[1] = {0};
        uint32_t lo, hi;
        cloth_u16_span(rec, 0, n, (size_t)size, at_p, 1, &lo, &hi);
        const uint64_t wa = x1 + 16 * (uint64_t)lo, wn = 16 * (uint64_t)(hi - lo + 1);
        if (overlaps(wa, wn, recs, size * n) || overlaps(wa, wn, x3 + 0x18, 0xb8) || (scaled && overlaps(wa, wn, x5 + 0x18, 4)))
            return decline("overlap: the slots reach the skin or the scale");
    }
    if (cp) {
        static const int at_p[1] = {0}, at_a[1] = {2};
        const uint32_t top = top_u16(rec, n, (size_t)size, at_p, 1), atop = top_u16(rec, n, (size_t)size, at_a, 1);
        const uint8_t *reg[2] = {rec, anchor};
        const size_t reg_n[2] = {(size_t)(size * n), (size_t)(stride * atop + 16)};
        if (!cloth_copy(cp, pos, top, reg, reg_n, 2, rec, n, (size_t)size, at_p, 1)) return -1;
        pos = cp->buf;
    }
    ClothAnchor a;
    a.pos = pos, a.rec = rec, a.anchor = anchor, a.stride = (uint32_t)stride, a.n = (uint32_t)n, a.size = (uint32_t)size;
    a.scaled = scaled;
    memcpy(a.m, skin + 0x90 - 0x18, 64), memcpy(a.eps, eps, 16), memcpy(a.v2, pair, 8);
    a.s0 = s0;
    a.sel = scaled ? (fbits(sc[0]) < 0.0f ? 0u : sc[0]) : 0u;   /* fcmp s16, #0.0; fcsel s16, s3 (= +0), s16, mi */
    a.fz = (int)((c->fpcr >> 24) & 1);
    a.fpsr_in = (uint32_t)c->fpsr;
    cloth_anchor_81c7bd00(&a);
    *done = a.done;
    if (__builtin_expect(a.done < n, 0) && __atomic_load_n(&cloth_dx_now, __ATOMIC_RELAXED) > 0)
        anchor_declined(c, &a, recs, o, x4p, s, skin, base, tp, tab, eps, pair);
    if (a.done == 0) return 0;
    c->fpsr |= a.fpsr;
    if (a.slot_lo <= a.slot_hi) WRITTEN(cp, pos + 16 * (size_t)a.slot_lo, 16 * (size_t)(a.slot_hi - a.slot_lo + 1));
    const int v = s20 ? (scaled ? 4 : 3) : (scaled ? 1 : 2);
    c->x[10] = 0x7fffff;
    c->vreg[0][0] = s0, c->vreg[0][1] = 0;
    setq(c, 1, a.eps[0], a.eps[1], a.eps[2], a.eps[3]);   /* (the entry values: a slot store may have changed the table) */
    setq(c, 2, a.v2[0], a.v2[1], 0, 0);
    if (a.done < n) {   /* the loop head of record `done`; the lifted loop does the rest */
        c->x[8] = recs + size * a.done;
        c->x[9] = s20 ? size * (n - a.done) : recs + size * n;
        if (scaled) setq(c, 3, 0, 0, 0, 0);
        if (!cp) anchor_resumed = 1;
        return v == 1 ? 2 : v == 2 ? 3 : v == 3 ? 4 : 5;
    }
    const ClothAnchorLast *z = &a.last;
    c->x[8] = recs + size * n, c->x[9] = s20 ? 0 : recs + size * n;
    c->x[11] = z->p, c->x[12] = base, c->x[13] = stride;
    const uint32_t r4[4] = {z->r, z->r, z->r, z->r};
    if (scaled) {   /* V1, V4: v3 = 0, v4 = P', v5 = delta, v6 = cc, v7 = r, v16 = (rad', rad'), v17 = rad (V1) or k (V4) */
        setq(c, 3, 0, 0, 0, 0), setq4(c, 4, z->P2), setq4(c, 5, z->delta), setq4(c, 6, z->cc), setq4(c, 7, r4);
        setq(c, 16, z->radp, z->radp, 0, 0), setq(c, 17, s20 ? z->k : z->rad, 0, 0, 0);
    } else {        /* V2, V3: v3 = P', v4 = delta, v5 = cc, v6 = r, v7 = (rad, rad), v16 = k (V3) */
        setq4(c, 3, z->P2), setq4(c, 4, z->delta), setq4(c, 5, z->cc), setq4(c, 6, r4), setq(c, 7, z->rad, z->rad, 0, 0);
        if (s20) setq(c, 16, z->k, 0, 0, 0);
    }
    set_nzcv(c, 6u);   /* cmp x8, x9 equal / subs x9 reaching 0 */
    return 1;
}

/* "switch (hos_cloth_81c7bd00(c, f_81c7bd00)) { case 1: return; case 2: goto L_81c7bd60; case 3: goto L_81c7be4c;
   case 4: goto L_81c7bf2c; case 5: goto L_81c7c020; default: break; }" first in the lifted routine */
int hos_cloth_81c7bd00(Ctx *c, A64Fn lifted) {
    if (anchor_inside) return 0;
    const int mode = cloth_mode();
    if (!mode) return 0;
    const int dx = cloth_dx();
    cloth_count(K_ANCHOR, S_CALLS, 1);
    uint32_t done = 0;
    uint64_t n = 0;
    if (mode == CLOTH_CHECK) {
        Ctx want = *c;
        ClothCopy cp = {0};
        const int h = anchor_answer(&want, &cp, &done, &n);
        if (__builtin_expect(dx, 0) && h >= 0) cloth_dx_call(K_ANCHOR, n, h == 1 ? n : h >= 2 ? done : 0, h != 1);
        anchor_inside = 1;
        lifted(c);
        anchor_inside = 0;
        if (h == 1) {
            cloth_count(K_ANCHOR, S_ALL, 1), cloth_count(K_ANCHOR, S_REC_NATIVE, (long)n);
            cloth_compare(K_ANCHOR, &want, c, &cp, 1, n);
        } else {
            cloth_check_other(K_ANCHOR, h);
        }
        cloth_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    const int h = anchor_answer(c, NULL, &done, &n);
    if (__builtin_expect(dx, 0)) cloth_dx_call(K_ANCHOR, n, h == 1 ? n : h >= 2 ? done : 0, h != 1);
    if (h == 1) cloth_count(K_ANCHOR, S_ALL, 1), cloth_count(K_ANCHOR, S_REC_NATIVE, (long)n);
    else if (h >= 2) cloth_count(K_ANCHOR, S_PART, 1), cloth_count(K_ANCHOR, S_REC_NATIVE, done), cloth_count(K_ANCHOR, S_REC_LIFTED, (long)(n - done));
    else cloth_count(K_ANCHOR, S_DECLINED, 1), cloth_count(K_ANCHOR, S_REC_LIFTED, (long)n);
    cloth_call_done();
    return h > 0 ? h : 0;
}

/* "L_81c7c0f0:;" (the routine's RET) then "hos_cloth_81c7bd00_exit(c);". After a resumed loop the lift's own flags are
   those it tracks (it keeps only the bits a later instruction reads); the Arm routine ends every loop with cmp x8, x9
   (equal) or subs x9 reaching 0: N0 Z1 C1 V0. Nothing otherwise */
void hos_cloth_81c7bd00_exit(Ctx *c) {
    if (anchor_resumed) anchor_resumed = 0, set_nzcv(c, 6u);
}

/* ---- the two loops whose count is in memory: f_81b38800's (updateAabbs) and f_81b5a3c0's cull ------------------------ */
/* The hook at the loop's entry label: the answer (on: 1, the loop done, the lifted code goes on at the exit label), or in
   check mode the answer into a copy of the registers (and of what the loop writes), the lifted loop for real, and the two
   compared at the exit label. A call is answered whole or declined whole. Both loops' lifted exits keep only the NZCV
   bits a later instruction reads (the lift's), so an NZCV-only difference is counted as "lift's flags". `count`: the
   particles (records) of the call. */
static int count_hook(Ctx *c, int k, int (*answer)(Ctx *, ClothCopy *, uint64_t *)) {
    const int mode = cloth_mode();
    if (!mode) return 0;
    const int dx = cloth_dx();
    cloth_count(k, S_CALLS, 1);
    uint64_t n = 0;
    if (mode == CLOTH_CHECK) {
        cloth_pending.k = -1;   /* (a pending answer left by a loop that did not reach its exit: dropped) */
        cloth_pending.want = *c;
        ClothCopy cp = {0};
        const int h = answer(&cloth_pending.want, &cp, &n);
        if (__builtin_expect(dx, 0) && h >= 0) cloth_dx_call(k, n, h == 1 ? n : 0, h != 1);
        if (h == 1) {
            cloth_count(k, S_ALL, 1), cloth_count(k, S_REC_NATIVE, (long)n);
            cloth_pending.k = k, cloth_pending.cp = cp, cloth_pending.records = n, cloth_pending.flags_dead = 1;
            return 0;   /* (the lifted loop runs; its exit compares) */
        }
        if (h == 0) cloth_count(k, S_REC_LIFTED, (long)n);
        cloth_check_other(k, h);
        cloth_call_done();
        return 0;
    }
    const int h = answer(c, NULL, &n);
    if (__builtin_expect(dx, 0)) cloth_dx_call(k, n, h == 1 ? n : 0, h != 1);
    if (h == 1) cloth_count(k, S_ALL, 1), cloth_count(k, S_REC_NATIVE, (long)n);
    else cloth_count(k, S_DECLINED, 1), cloth_count(k, S_REC_LIFTED, (long)n);
    cloth_call_done();
    return h == 1;
}

static inline uint32_t cmp32_nzcv(uint32_t a, uint32_t b) {   /* cmp wA, wB (subs wzr) as N<<3 | Z<<2 | C<<1 | V */
    const uint32_t r = a - b;
    return (r >> 31) << 3 | (uint32_t)(r == 0) << 2 | (uint32_t)(a >= b) << 1 | (((a ^ b) & (a ^ r)) >> 31);
}

/* ---- f_81b38800's loop: hclSimClothInstance::updateAabbs ---------------------------------------------------------------- */
/* At L_81b3893c (the block after the timer scope's begin; x20 the instance): the loop's setup and its particles, to the
   state at L_81b38a14 (the loop's exit; the empty case through 0x81b38a04 too): x9 = [x20+0x18], x10 = 0 (the empty case:
   the count), x11-x14 past the last particle, x15 its mask, v0-v5 the boxes, v6 = 0.5, v7 = 1.5, v16-v19 as the last
   particle leaves them, NZCV of the last subs (the empty case: cmp w10, #1), FPSR with the loop's flags. Nothing is
   written to memory. */
static int aabb_answer(Ctx *c, ClothCopy *cp, uint64_t *count) {
    (void)cp;
    *count = 0;
    const uint64_t x20 = c->x[20];
    const uint8_t *tp = (const uint8_t *)hos_guest_range(CLOTH_TABLE_PTR, 8);
    const uint8_t *o = (const uint8_t *)hos_guest_range(x20 + 0x18, 0x20);   /* +0x18 data, +0x20 cur, +0x28 n, +0x30 prev */
    if (!tp || !o) return decline(!tp ? "memory: the constants' pointer" : "memory: the instance +0x18..+0x38");
    const uint8_t *init = (const uint8_t *)hos_guest_range(ld64(tp) + 0x250, 16);
    if (!init) return decline("memory: the constants");
    const uint64_t x9 = ld64(o);
    const uint32_t w10 = ld32(o + 0x10);
    uint32_t v1[4];
    memcpy(v1, init, 16);
    if ((int32_t)w10 < 1) {   /* cmp w10, #1; b.lt 0x81b38a04: v2 = v4 = v1, v3 = v5 = v0 = -v1 (FNEG raises nothing) */
        setq4(c, 1, v1), setq4(c, 2, v1), setq4(c, 4, v1);
        setq(c, 0, v1[0] ^ 0x80000000u, v1[1] ^ 0x80000000u, v1[2] ^ 0x80000000u, v1[3] ^ 0x80000000u);
        c->vreg[3][0] = c->vreg[5][0] = c->vreg[0][0], c->vreg[3][1] = c->vreg[5][1] = c->vreg[0][1];
        c->x[9] = x9, c->x[10] = w10;
        set_nzcv(c, cmp32_nzcv(w10, 1));
        return 1;
    }
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_AABB, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint64_t n = w10;
    *count = n;
    const uint8_t *pd = (const uint8_t *)hos_guest_range(x9 + 0x40, 0xb0);   /* +0x40 the inverse masses, +0xe8 the masks */
    if (!pd) return decline("memory: the particle data +0x40..+0xf0");
    const uint64_t cur = ld64(o + 8), prev = ld64(o + 0x18), im = ld64(pd) + 4, mk = ld64(pd + 0xa8);
    ClothAabb a;
    a.cur = (const uint8_t *)hos_guest_range(cur, 16 * n);
    a.prev = (const uint8_t *)hos_guest_range(prev, 16 * n);
    a.mask = (const uint8_t *)hos_guest_range(mk, 4 * n);
    a.imass = (const uint8_t *)hos_guest_range(im, 16 * (n - 1) + 4);
    if (!a.cur || !a.prev || !a.mask || !a.imass)
        return decline(!a.cur ? "memory: positions" : !a.prev ? "memory: previous positions" : !a.mask ? "memory: masks" :
                       "memory: inverse masses");
    a.n = (uint32_t)n;
    memcpy(a.init, v1, 16);
    memcpy(a.v17, c->vreg[17], 16), memcpy(a.v18, c->vreg[18], 16), memcpy(a.v19, c->vreg[19], 16);
    a.fz = (int)((c->fpcr >> 24) & 1);
    a.fpsr_in = (uint32_t)c->fpsr;
    cloth_aabb_81b38800(&a);
    for (int r = 0; r < 6; r++) setq4(c, r, a.box[r]);
    setq(c, 6, 0x3f000000u, 0x3f000000u, 0x3f000000u, 0x3f000000u), setq(c, 7, 0x3fc00000u, 0x3fc00000u, 0x3fc00000u, 0x3fc00000u);
    setq4(c, 16, a.v16), setq4(c, 17, a.v17), setq4(c, 18, a.v18), setq4(c, 19, a.v19);
    c->x[9] = x9, c->x[10] = 0, c->x[11] = mk + 4 * n, c->x[12] = prev + 16 * n, c->x[13] = cur + 16 * n, c->x[14] = im + 16 * n;
    c->x[15] = a.x15;
    c->fpsr |= a.fpsr;
    set_nzcv(c, 6u);   /* subs w10, w10, #1 reaching 0 */
    return 1;
}

/* "L_81b3893c:;" then "if (hos_cloth_81b38800(c)) goto L_81b38a14;"; "L_81b38a14:;" then "hos_cloth_81b38800_exit(c);" */
int hos_cloth_81b38800(Ctx *c) { return count_hook(c, K_AABB, aabb_answer); }
void hos_cloth_81b38800_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_AABB); }

/* ---- f_81b5a3c0's cull loop: the capsule collidable's particles inside its box ---------------------------------------- */
/* At L_81b5a638 (x19 the cloth instance, x20 its particle data, w22 the particles, w24 bit 0 the form, w21 != 0: no box
   test, w23 the collidable's mask bit, x0 the list, sp + 0x90 the box): the loop to the state at L_81b5a75c: x8 = the
   count, x9 / x10 past the last particle, x11 as the last particle leaves it, x26 = [x29-8], x28 the particles listed,
   v0-v2 as the last particle leaves them, NZCV of the last cmp (the empty case: cmp w22, #1), FPSR with the compares'
   flags; the list written. Declined: the gate (FPCR's alone: compares do not round), memory, over 0xffff particles (the
   loop's index is compared as a u16), or a list that would reach what the loop reads (positions, masses or masks, the
   box). */
static int cull_answer(Ctx *c, ClothCopy *cp, uint64_t *count) {
    *count = 0;
    const uint32_t w22 = (uint32_t)c->x[22];
    const uint8_t *fp = (const uint8_t *)hos_guest_range(c->x[29] - 8, 8);
    if (!fp) return decline("memory: [x29-8]");
    const uint64_t x26 = ld64(fp);   /* (read before the loop, as the Arm does: a list store may reach it) */
    if ((int32_t)w22 < 1) {   /* cmp w22, #1; b.lt 0x81b5a754: x26 = [x29-8], w28 = 0 */
        c->x[26] = x26, c->x[28] = 0;
        set_nzcv(c, cmp32_nzcv(w22, 1));
        return 1;
    }
    if (w22 > 0xffffu) return decline("count over 0xffff");
    if (c->fpcr & RECOMP_FPX_FPCR_MASK) return cloth_count(K_CULL, S_GATE, 1), decline("gate: FPCR");
    const uint64_t n = w22, x0 = c->x[0], sp = c->x[31];
    *count = n;
    const int form_a = (int)(c->x[24] & 1), test = (uint32_t)c->x[21] == 0;
    const uint8_t *pp = (const uint8_t *)hos_guest_range(c->x[19] + 0x20, 8);
    const uint8_t *dp = (const uint8_t *)hos_guest_range(c->x[20] + (form_a ? 0x40 : 0xe8), 8);
    if (!pp || !dp) return decline(!pp ? "memory: the instance +0x20" : "memory: the particle data");
    const uint64_t pos = ld64(pp), arr = ld64(dp) + (form_a ? 4 : 0), arr_n = form_a ? 16 * (n - 1) + 4 : 4 * n;
    ClothCull k;
    k.pos = (const uint8_t *)hos_guest_range(pos, 16 * n);
    k.imass = form_a ? (const uint8_t *)hos_guest_range(arr, arr_n) : NULL;
    k.mask = form_a ? NULL : (const uint8_t *)hos_guest_range(arr, arr_n);
    k.box = test ? (const uint8_t *)hos_guest_range(sp + 0x90, 32) : NULL;
    uint8_t *out = (uint8_t *)hos_guest_range(x0, 2 * n);
    if (!k.pos || !(form_a ? k.imass : k.mask) || (test && !k.box) || !out)
        return decline(!k.pos ? "memory: positions" : !(form_a ? k.imass : k.mask) ? "memory: masses or masks" :
                       !out ? "memory: the list" : "memory: the box [sp+0x90]");
    /* (the loop reads the positions, the masses or masks and the box again for every particle: no list store may reach
       them. What it reads once before the loop, it has read before any store) */
    if (overlaps(x0, 2 * n, pos, 16 * n) || overlaps(x0, 2 * n, arr, arr_n) || (test && overlaps(x0, 2 * n, sp + 0x90, 32)))
        return decline("overlap: the list reaches what the loop reads");
    if (cp) {   /* (check mode: the kernel writes a copy of the list) */
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, out, (size_t)(2 * n));
        cp->real = out, cp->n = (size_t)(2 * n), cp->buf = cloth_scratch, cp->what = "the list";
        out = cloth_scratch;
    }
    k.out = out, k.n = (uint32_t)n, k.form_a = form_a, k.test = test, k.bit = (uint32_t)c->x[23];
    k.fz = (int)((c->fpcr >> 24) & 1);
    memcpy(k.v0, c->vreg[0], 16), memcpy(k.v1, c->vreg[1], 16), memcpy(k.v2, c->vreg[2], 16);
    cloth_cull_81b5a3c0(&k);
    if (k.count) WRITTEN(cp, out, 2 * (size_t)k.count);
    setq4(c, 0, k.v0), setq4(c, 1, k.v1), setq4(c, 2, k.v2);
    c->x[8] = n;
    if (form_a) c->x[9] = pos + 16 * n, c->x[10] = arr + 16 * n;
    else c->x[9] = arr + 4 * n, c->x[10] = pos + 16 * n;
    if (k.w11_set) c->x[11] = k.w11;
    c->x[26] = x26, c->x[28] = k.count;
    c->fpsr |= k.fpsr;
    set_nzcv(c, 6u);   /* cmp w22, w8, uxth: equal at the last particle */
    return 1;
}

/* "L_81b5a638:;" then "if (hos_cloth_81b5a3c0(c)) goto L_81b5a75c;"; "L_81b5a75c:;" then "hos_cloth_81b5a3c0_exit(c);" */
int hos_cloth_81b5a3c0(Ctx *c) { return count_hook(c, K_CULL, cull_answer); }
void hos_cloth_81b5a3c0_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_CULL); }

/* ---- f_81c66a60's Verlet loop: hclSimulateOperator::_integrateTask (step 8) ------------------------------------------- */
/* At L_81c66ec8 (x22 the cloth instance, [sp+8] its particle data, w25 the particle count for the four-wide part, w28 for
   the rest (the routine's copy of it), x21 the forces, x23 the gravity vector, v22 lane 0 dt^2, v23 the damping): the loop
   to the state at L_81c670b0 (cloth_verlet.cpp has the instructions): x8 / x9 / x10 / x11 past the four-wide part (64
   bytes a pass), x12 = w28 & 3, v0-v7, v16-v21 as the last particles leave them, NZCV of the last flag-setting instruction
   (ands w12 or cmp w12, #1 / #2), FPSR with the loop's flags; the positions and previous positions written. Declined: the
   gate, memory, or written arrays that meet each other or what the loop reads. */
static int verlet_answer(Ctx *c, ClothCopy *cp, uint64_t *count) {
    *count = 0;
    const uint64_t x22 = c->x[22], sp = c->x[31];
    const uint8_t *pp = (const uint8_t *)hos_guest_range(sp + 8, 8), *o = (const uint8_t *)hos_guest_range(x22 + 0x20, 0x18);
    if (!pp || !o) return decline(!pp ? "memory: [sp+8]" : "memory: the instance +0x20..+0x38");
    const uint8_t *pdp = (const uint8_t *)hos_guest_range(ld64(pp) + 0x40, 8);
    if (!pdp) return decline("memory: the particle data +0x40");
    const uint64_t cur = ld64(o), prev = ld64(o + 0x10), sab = ld64(pdp), acc = c->x[21], g = c->x[23];
    const uint32_t w25 = (uint32_t)c->x[25], w28 = (uint32_t)c->x[28];
    const uint32_t n4 = (int32_t)w25 >= 4 ? w25 >> 2 : 0, rest = w28 & 3u;   /* (asr w12, w11, #2 of a w25 >= 4) */
    const uint64_t n = 4ull * n4 + rest;
    *count = n;
    ClothVerlet a;
    a.set = 0, a.fpsr = 0, a.slow = 0, a.wway = 0;
    if (n) {
        if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_VERLET, S_GATE, 1), decline("gate: FPCR/FPSR");
        uint8_t *hc = (uint8_t *)hos_guest_range(cur, 16 * n), *hp = (uint8_t *)hos_guest_range(prev, 16 * n);
        a.acc = (const uint8_t *)hos_guest_range(acc, 16 * n);
        a.sab = (const uint8_t *)hos_guest_range(sab, 16 * (n - 1) + 8);
        a.g = (const uint8_t *)hos_guest_range(g, 16);
        if (!hc || !hp || !a.acc || !a.sab || !a.g)
            return decline(!hc ? "memory: positions" : !hp ? "memory: previous positions" : !a.acc ? "memory: forces" :
                           !a.sab ? "memory: the particle data's pairs" : "memory: [x23]");
        /* (every load sees what the Arm's would whatever the order: the written arrays meet nothing the loop reads) */
        if (overlaps(cur, 16 * n, prev, 16 * n) || overlaps(cur, 16 * n, acc, 16 * n) || overlaps(prev, 16 * n, acc, 16 * n) ||
            overlaps(cur, 16 * n, sab, 16 * (n - 1) + 8) || overlaps(prev, 16 * n, sab, 16 * (n - 1) + 8) ||
            overlaps(cur, 16 * n, g, 16) || overlaps(prev, 16 * n, g, 16))
            return decline("overlap: the positions meet each other or what the loop reads");
        if (cp) {   /* (check mode: the kernel writes copies of both arrays) */
            if (32 * n > CLOTH_SPAN) return -1;
            if (!cloth_scratch_get()) return -1;
            memcpy(cloth_scratch, hc, (size_t)(16 * n)), memcpy(cloth_scratch + 16 * n, hp, (size_t)(16 * n));
            cp->real = hc, cp->n = (size_t)(16 * n), cp->buf = cloth_scratch, cp->what = "the positions";
            cp->real2 = hp, cp->n2 = (size_t)(16 * n), cp->buf2 = cloth_scratch + 16 * n, cp->what2 = "the previous positions";
            hc = cp->buf, hp = cp->buf2;
        }
        a.cur = hc, a.prev = hp, a.n4 = n4, a.rest = rest;
        a.dt2 = (uint32_t)c->vreg[22][0];
        memcpy(a.damp, c->vreg[23], 16);
        a.fz = (int)((c->fpcr >> 24) & 1);
        a.fpsr_in = (uint32_t)c->fpsr;
        cloth_verlet_81c66a60(&a);
        WRITTEN(cp, hc, 16 * n);
        WRITTEN(cp, hp, 16 * n);
        if (a.slow) cloth_count(K_VERLET, S_SLOW, a.slow);
    }
    static const int vr[14] = CLOTH_VERLET_REGS;
    for (int k = 0; k < 14; k++)
        if (a.set >> k & 1) setq4(c, vr[k], a.v[k]);
    c->x[8] = cur + 64ull * n4, c->x[9] = prev + 64ull * n4, c->x[10] = sab + 64ull * n4, c->x[11] = acc + 64ull * n4;
    c->x[12] = rest;
    set_nzcv(c, rest == 0 ? 4u : rest == 3 ? 2u : 6u);   /* ands w12 (zero); cmp w12, #1 or #2 equal; 3 - 2 */
    c->fpsr |= a.fpsr;
    return 1;
}

/* "L_81c66ec8:;" then "if (hos_cloth_81c66a60(c)) goto L_81c670b0;"; "L_81c670b0:;" then "hos_cloth_81c66a60_exit(c);" */
int hos_cloth_81c66a60(Ctx *c) { return count_hook(c, K_VERLET, verlet_answer); }
void hos_cloth_81c66a60_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_VERLET); }

/* ---- f_81cdff40: Prepare Matrices (step 8) ---------------------------------------------------------------------------- */
/* The whole routine (a leaf; cloth_matrices.h): x0 M, x1 the bones, x2 the indices, x3 the entries, w4 the count (bits 4..19
   blocks of 16, bits 0..3 the rest), x5 the output. Its RET's state: the output written; below sp its saves (d15/d14 at
   sp-0x50, d13/d12 at sp-0x40, d11/d10 at sp-0x30, d9/d8 at sp-0x20, x29 at sp-0x10) and, when a block ran, the block's
   0xbe0-byte frame under them as the last block leaves it; v0-v7, v16-v31 as the block and the rest leave them, q8-q15 =
   d8-d15 with the upper halves zero (its epilogue's ldp d); x2 / x3 / x5 advanced, x8 = 0, x9-x12 as the loops leave them
   (the block's x9 = blocks << 10, x10 = x2's next, x11 its last entries, x12 its last bone; the rest's x9 past its last
   entry, x10 its last bone), NZCV of ands w8, w4, #0xf (no rest) or of the rest's last subs. Declined: the gate, memory, an
   output that meets what the routine reads or its frame, a frame that meets what it reads. */
static _Thread_local int pm_inside;   /* (check mode: the lifted routine called from the hook) */

static int pm_answer(Ctx *c, ClothCopy *cp, uint64_t *count) {
    const uint32_t w4 = (uint32_t)c->x[4], blocks = (w4 >> 4) & 0xffffu, rest = w4 & 0xfu;
    const uint64_t n = 16ull * blocks + rest, x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x5 = c->x[5];
    const uint64_t sp = c->x[31], frame = sp - 0x50 - CLOTH_PM_FRAME, frame_n = 0x50 + CLOTH_PM_FRAME;
    *count = n;
    if (!CLOTH_GEN_PM) return decline("no tables: the build made none (nx2/cloth_gen.py)");
    if (n && !RECOMP_FPX_OPEN(c)) return cloth_count(K_PM, S_GATE, 1), decline("gate: FPCR/FPSR");
    uint8_t *stk = (uint8_t *)hos_guest_range(frame, frame_n);
    if (!stk) return decline("memory: the frame below sp");
    static ClothPm zero_pm;
    ClothPm a = zero_pm;
    if (n) {
        a.m = (const uint8_t *)hos_guest_range(x0, 64);
        a.idx = (const uint8_t *)hos_guest_range(x2, 2 * n);
        a.in = (const uint8_t *)hos_guest_range(x3, 64 * n);
        uint8_t *out = (uint8_t *)hos_guest_range(x5, 64 * n);
        if (!a.m || !a.idx || !a.in || !out)
            return decline(!a.m ? "memory: M [x0]" : !a.idx ? "memory: the indices" : !a.in ? "memory: the entries" : "memory: the output");
        uint32_t top = 0;
        for (uint64_t i = 0; i < n; i++) {
            uint16_t k;
            memcpy(&k, a.idx + 2 * i, 2);
            top = k > top ? k : top;
        }
        const uint64_t bn = 64ull * (top + 1);
        a.bones = (const uint8_t *)hos_guest_range(x1, bn);
        if (!a.bones) return decline("memory: the bones");
        /* (no store may reach a later load: the output and the frame meet nothing the routine reads, nor each other) */
        if (overlaps(x5, 64 * n, x0, 64) || overlaps(x5, 64 * n, x1, bn) || overlaps(x5, 64 * n, x2, 2 * n) ||
            overlaps(x5, 64 * n, x3, 64 * n) || overlaps(x5, 64 * n, frame, frame_n) || overlaps(frame, frame_n, x0, 64) ||
            overlaps(frame, frame_n, x1, bn) || overlaps(frame, frame_n, x2, 2 * n) || overlaps(frame, frame_n, x3, 64 * n))
            return decline("overlap: the output or the frame meets what the routine reads");
        if (cp) {   /* (check mode: copies of the output and of the frame) */
            if (64 * n + frame_n > CLOTH_SPAN) return -1;
            if (!cloth_scratch_get()) return -1;
            memcpy(cloth_scratch, out, (size_t)(64 * n)), memcpy(cloth_scratch + 64 * n, stk, (size_t)frame_n);
            cp->real = out, cp->n = (size_t)(64 * n), cp->buf = cloth_scratch, cp->what = "the output";
            cp->real2 = stk, cp->n2 = (size_t)frame_n, cp->buf2 = cloth_scratch + 64 * n, cp->what2 = "the frame below sp";
            out = cp->buf, stk = cp->buf2;
        }
        a.out = out, a.blocks = blocks, a.rest = rest;
        a.fz = (int)((c->fpcr >> 24) & 1);
        a.fpsr_in = (uint32_t)c->fpsr;
        cloth_pm_81cdff40(&a);
        WRITTEN(cp, out, 64 * n);
        if (a.slow) cloth_count(K_PM, S_SLOW, a.slow);
        if (blocks) memcpy(stk, a.frame, CLOTH_PM_FRAME);
    } else if (cp) {
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, stk, (size_t)frame_n);
        cp->real2 = stk, cp->n2 = (size_t)frame_n, cp->buf2 = cloth_scratch, cp->what2 = "the frame below sp";
        stk = cp->buf2;
    }
    /* the prologue's saves (the epilogue reloads them: the registers keep their low halves, the upper ones zeroed) */
    uint8_t *sv = stk + CLOTH_PM_FRAME;
    memcpy(sv + 0x00, &c->vreg[15][0], 8), memcpy(sv + 0x08, &c->vreg[14][0], 8), memcpy(sv + 0x10, &c->vreg[13][0], 8);
    memcpy(sv + 0x18, &c->vreg[12][0], 8), memcpy(sv + 0x20, &c->vreg[11][0], 8), memcpy(sv + 0x28, &c->vreg[10][0], 8);
    memcpy(sv + 0x30, &c->vreg[9][0], 8), memcpy(sv + 0x38, &c->vreg[8][0], 8), memcpy(sv + 0x40, &c->x[29], 8);
    WRITTEN(cp, stk + (blocks ? 0 : CLOTH_PM_FRAME), blocks ? frame_n : 0x48);
    for (int r = 8; r < 16; r++) c->vreg[r][1] = 0;
    for (int r = 0; r < 32; r++)
        if (a.set >> r & 1) setq4(c, r, a.reg[r]);
    const uint64_t x3b = x3 + 0x400ull * blocks;
    if (blocks) {
        uint16_t k;
        memcpy(&k, a.idx + 2 * (16ull * blocks - 1), 2);
        c->x[9] = (uint64_t)blocks << 10, c->x[10] = x2 + 0x20ull * blocks, c->x[11] = x3 + 0x400ull * (blocks - 1);
        c->x[12] = x1 + 64ull * k;
    }
    if (rest) {
        uint16_t k;
        memcpy(&k, a.idx + 2 * (n - 1), 2);
        c->x[9] = x3b + 0x40ull * (rest + 1), c->x[10] = x1 + 64ull * k;
    }
    c->x[2] = x2 + 0x20ull * blocks + 2ull * rest, c->x[3] = x3b, c->x[5] = x5 + 64 * n, c->x[8] = 0;
    set_nzcv(c, rest ? 6u : 4u);   /* subs w8 reaching 0; ands w8, w4, #0xf giving 0 */
    c->fpsr |= a.fpsr;
    return 1;
}

/* "if (hos_cloth_81cdff40(c, f_81cdff40)) return;" first in the lifted routine */
int hos_cloth_81cdff40(Ctx *c, A64Fn lifted) {
    if (pm_inside) return 0;
    const int mode = cloth_mode();
    if (!mode) return 0;
    const int dx = cloth_dx();
    cloth_count(K_PM, S_CALLS, 1);
    uint64_t n = 0;
    if (mode == CLOTH_CHECK) {
        Ctx want = *c;
        ClothCopy cp = {0};
        const int h = pm_answer(&want, &cp, &n);
        if (__builtin_expect(dx, 0) && h >= 0) cloth_dx_call(K_PM, n, h == 1 ? n : 0, h != 1);
        pm_inside = 1;
        lifted(c);
        pm_inside = 0;
        if (h == 1) {
            cloth_count(K_PM, S_ALL, 1), cloth_count(K_PM, S_REC_NATIVE, (long)n);
            cloth_compare(K_PM, &want, c, &cp, 1, n);
        } else {
            if (h == 0) cloth_count(K_PM, S_REC_LIFTED, (long)n);
            cloth_check_other(K_PM, h);
        }
        cloth_call_done();
        return 1;   /* (the lifted routine ran: its result stays) */
    }
    const int h = pm_answer(c, NULL, &n);
    if (__builtin_expect(dx, 0)) cloth_dx_call(K_PM, n, h == 1 ? n : 0, h != 1);
    if (h == 1) cloth_count(K_PM, S_ALL, 1), cloth_count(K_PM, S_REC_NATIVE, (long)n);
    else cloth_count(K_PM, S_DECLINED, 1), cloth_count(K_PM, S_REC_LIFTED, (long)n);
    cloth_call_done();
    return h == 1;
}

/* ---- f_81b8c000 mode 0: the capsule collidable's batch kernel (step 9) --------------------------------------------------
   cloth_capsule.h has what the routine computes. Three places in the lifted function (nx2/oot_patches.py):
     "L_81b8c39c:;" (the record loop's head) then "if (c->x[9] == 0) hos_cloth_81b8c000(c);": on the first record (x9, the
       record offset, is 0 there and nowhere else) every record but the last natively; the lifted loop goes on at its head
       with x8 / x9 at the record left (the last, or the first the kernel did not prove). The last record runs lifted: its
       header and contact blocks leave values in registers and in the frame no native code here makes, and every register
       and frame word a record writes is written again by the next record's header (step 9, read: the contact blocks write
       nothing the header does not), so the lifted last record leaves exactly the game's state, whatever the records
       before it did. Nothing but memory is written here (and x8, x9 for the resume).
     "L_81b918bc:;" (the tail's head: w9 the list's count, x8 its next index, x15 the cloth instance) then
       "switch (hos_cloth_81b8c000_tail(c)) { case 1: goto L_81b9d068; case 2: goto L_81b918e8; default: break; }": the
       count & 15 particles one at a time; 1: all done, the state at the routine's way out L_81b9d068 (x8 past the tail,
       x9 = 0, v0 = 1.0, v1 = 0, x10 = 0x7fffff, x11-x14 and v2-v7, v16 as the last particle leaves them, v17 as the last
       one with a contact left it, NZCV of the last subs, or of the ands when there is no tail); 2: the first `done` done,
       the state at the tail loop's head L_81b918e8 for the next one (the lifted loop does the rest); 0: declined whole.
     "L_81b9d068:;" then "hos_cloth_81b8c000_exit(c);": check mode's compare of the tail.
   Both decline whole calls for the gate (RECOMP_FPX_OPEN, and the FPSR already holding IOC, DZC, OFC, UFC, IXC and IDC: no
   flag can change, cloth_capsule.h), memory, and slots that would reach what the routine reads (the records' indices,
   radii and frictions, the frame's capsule and pointers, the collidable, the instance's pointers and particle data, the
   jump tables and the mask constant in the image). */
#define CAP_MASK_CONST 0x83e40bc0ull   /* (the image: the contact dispatch's 16-byte lane mask, read at run time) */
#define CAP_TABLES 0x83eb8814ull       /* (the image: mode 0's four 15-entry u16 jump tables, 0x78 bytes) */
void hos_cloth_cnt(uint32_t fn, uint32_t site, uint32_t addr);

/* the call's constants (the frame from sp+0x70 to sp+0x310 and the collidable's 0x50..0x90) */
static int cap_consts(const Ctx *c, ClothCapsule *k) {
    const uint8_t *f = (const uint8_t *)hos_guest_range(c->x[31] + 0x70, 0x2a0);
    const uint8_t *col = (const uint8_t *)hos_guest_range(c->x[20] + 0x50, 0x40);
    if (!f || !col) return 0;
    memcpy(k->eps, f, 16), memcpy(k->one, f + 0x10, 16);
    memcpy(k->a, f + 0x260, 16), memcpy(k->b, f + 0x270, 16);
    k->dt = ld32(f + 0x230), k->rad = ld32(f + 0x290), k->k = ld32(f + 0x294);
    memcpy(k->c, col, 16), memcpy(k->v, col + 0x20, 16), memcpy(k->w, col + 0x30, 16);
    k->fz = (int)((c->fpcr >> 24) & 1);
    return 1;
}
static inline int cap_gate(const Ctx *c) { return RECOMP_FPX_OPEN(c) && (c->fpsr & 0x9fu) == 0x9fu; }
static int cloth_cnt_read(void);
static inline int cnt_on(void) {   /* (HOS_CLOTH_COUNTS, read once) */
    const int on = __atomic_load_n(&cloth_cnt_on, __ATOMIC_RELAXED);
    return __builtin_expect(on < 0, 0) ? cloth_cnt_read() > 0 : on > 0;
}

/* the records natively (check mode: into copies): records 0..n-2 by the kernel (memory only), the last by the tables
   (cloth_lastrec.h: its stores, its frame words and the registers it leaves). count: the records; *native: done natively.
   Returns 1 (every record done, the last with its exit state: in c, or in want and the copies in check mode), 2 (some
   done: x8 / x9 at the first not done, the lifted loop goes on), 0 declined, 4 nothing to do, -1 (check mode: not
   compared) */
static _Thread_local uint16_t cap_masks[4096];
static void *cap_mem(uint64_t a, uint64_t n) { return hos_guest_range(a, n); }
#define CAP_FRAME 0x310   /* (the frame the record reads and writes: sp .. sp+0x310) */
static int caprec_answer(Ctx *c, ClothCopy *cp, uint64_t *count, uint64_t *native, Ctx *want) {
    const uint64_t n = c->x[12] >> 6, x8 = c->x[8], sp = c->x[31];
    *count = n, *native = 0;
    if (!n) return 4;
    if (c->x[12] & 63) return decline("the record loop's bound is not a whole record");
    if (!cap_gate(c)) return cloth_count(K_CAPREC, S_GATE, 1), decline("gate: FPCR/FPSR");
    ClothCapsule k;
    const uint8_t *pp = (const uint8_t *)hos_guest_range(sp + 0x228, 0x68);   /* sp+0x228 (x3), sp+0x288 (x2) */
    uint8_t *fh = (uint8_t *)hos_guest_range(sp, CAP_FRAME);
    if (!cap_consts(c, &k) || !pp || !fh) return decline("memory: the frame or the collidable");
    const uint64_t fcell = ld64(pp), rcell = ld64(pp + 0x60);
    const uint8_t *fc = (const uint8_t *)hos_guest_range(fcell, 8), *rc = (const uint8_t *)hos_guest_range(rcell, 8);
    if (!fc || !rc) return decline("memory: the radii's or frictions' pointer");
    const uint64_t fric = ld64(fc), rad = ld64(rc), pos = c->x[11], prev = c->x[10];
    ClothCapRecords r;
    r.recs = (const uint8_t *)hos_guest_range(x8, 32 * n);
    r.rad = (const uint8_t *)hos_guest_range(rad, 64 * n);
    r.fric = (const uint8_t *)hos_guest_range(fric, 64 * n);
    if (!r.recs || !r.rad || !r.fric) return decline(!r.recs ? "memory: the records" : "memory: the radii or frictions");
    static const int at[16] = {0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30};
    const uint64_t span = 16ull * (top_u16(r.recs, n, 32, at, 16) + 1);
    uint8_t *hp = (uint8_t *)hos_guest_range(pos, span), *hq = (uint8_t *)hos_guest_range(prev, span);
    if (!hp || !hq) return decline("memory: the particles' slots");
    /* (the slots and the frame written meet nothing read: the kernels read each record's inputs before its stores, and
       the routine reads the frame's inputs, the pointers, the collidable and the image's tables and mask every record) */
    if (overlaps(pos, span, prev, span) || overlaps(pos, span, x8, 32 * n) || overlaps(prev, span, x8, 32 * n) ||
        overlaps(pos, span, rad, 64 * n) || overlaps(prev, span, rad, 64 * n) || overlaps(pos, span, fric, 64 * n) ||
        overlaps(prev, span, fric, 64 * n) || overlaps(pos, span, sp, CAP_FRAME) || overlaps(prev, span, sp, CAP_FRAME) ||
        overlaps(pos, span, c->x[20] + 0x50, 0x40) || overlaps(prev, span, c->x[20] + 0x50, 0x40) ||
        overlaps(pos, span, fcell, 8) || overlaps(prev, span, fcell, 8) || overlaps(pos, span, rcell, 8) ||
        overlaps(prev, span, rcell, 8) || overlaps(pos, span, CAP_MASK_CONST, 16) || overlaps(prev, span, CAP_MASK_CONST, 16) ||
        overlaps(pos, span, CAP_TABLES, 0x78) || overlaps(prev, span, CAP_TABLES, 0x78) ||
        overlaps(sp, CAP_FRAME, x8, 32 * n) || overlaps(sp, CAP_FRAME, rad, 64 * n) || overlaps(sp, CAP_FRAME, fric, 64 * n) ||
        overlaps(sp, CAP_FRAME, c->x[20] + 0x50, 0x40) || overlaps(sp, CAP_FRAME, fcell, 8) ||
        overlaps(sp, CAP_FRAME, rcell, 8))
        return decline("overlap: the slots or the frame reach what the routine reads");
    if (cp) {   /* (check mode: the kernels write copies of both bases' slots and of the frame) */
        if (2 * span + CAP_FRAME > CLOTH_SPAN || !cloth_readable(hp, (size_t)span) || !cloth_readable(hq, (size_t)span)) return -1;
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, hp, (size_t)span), memcpy(cloth_scratch + span, hq, (size_t)span);
        memcpy(cloth_scratch + 2 * span, fh, CAP_FRAME);
        cp->real = hp, cp->n = (size_t)span, cp->buf = cloth_scratch, cp->what = "the positions";
        cp->real2 = hq, cp->n2 = (size_t)span, cp->buf2 = cloth_scratch + span, cp->what2 = "the previous positions";
        hp = cp->buf, hq = cp->buf2, fh = cloth_scratch + 2 * span;
    }
    r.k = &k, r.pos = hp, r.prev = hq, r.n = (uint32_t)(n - 1);
    const int cnt = cnt_on() && !cp && n <= 4096;
    r.masks = cnt ? cap_masks : NULL;
    cloth_capsule_records(&r);
    uint64_t done = r.done;
    int last = 0;
    ClothLr L;
    L.why = CLOTH_LR_OK;
    uint64_t xr[32];   /* (the registers the last record starts with: the loop's invariants, x8 / x9 at that record) */
    memcpy(xr, c->x, sizeof xr);
    xr[8] = x8 + 32 * (n - 1), xr[9] = 64 * (n - 1);
    if (done == n - 1) {   /* the last record by the tables (a build that made none: it declines) */
        L.p = &cloth_lr_81b8c000, L.fz = k.fz, L.x = xr, L.frame = fh, L.idx = r.recs + 32 * (n - 1);
        L.rad = r.rad + 64 * (n - 1), L.fric = r.fric + 64 * (n - 1), L.pos = hp, L.prev = hq;
        L.gpos = pos, L.gprev = prev, L.span = span, L.mem = cap_mem, L.regs = 1;
        last = cloth_lastrec(&L);
        if (last) {
            done = n;
            if (cnt) cap_masks[n - 1] = L.contact;
        } else if (cp) {   /* (check mode: the kernel's last record into the copies, compared as memory only) */
            ClothCapRecords r1 = r;
            r1.recs += 32 * (n - 1), r1.rad += 64 * (n - 1), r1.fric += 64 * (n - 1), r1.n = 1, r1.masks = NULL;
            cloth_capsule_records(&r1);
            if (r1.done) done = n;
        }
    }
    *native = cp ? done : last ? n : r.done;
    if (done) { WRITTEN(cp, hp, span); WRITTEN(cp, hq, span); }
    if (last) WRITTEN(cp, fh + 0x90, 0x210);
    if (cnt)
        for (uint64_t i = 0; i < (last ? n : r.done); i++) {   /* (HOS_CLOTH_COUNTS: what the lifted lines would have counted) */
            hos_cloth_cnt(0, 0, 0);
            if (cap_masks[i]) {
                hos_cloth_cnt(0, 1, 0);
                for (int g = 0; g < 4; g++)
                    if (cap_masks[i] >> (4 * g) & 15)
                        hos_cloth_cnt(0, 64u + 16u * (uint32_t)g + ((cap_masks[i] >> (4 * g) & 15u) - 1u), 0);
            }
        }
    if (cp) {
        if (done != n) return -1;
        cp->real3 = (uint8_t *)hos_guest_range(sp, CAP_FRAME);
        cp->buf3 = fh, cp->n3 = last ? CAP_FRAME : 0, cp->what3 = "the frame";
    }
    if (last) {   /* the state at the loop's way out L_81b918b4: the record's registers, the next-record block's */
        Ctx *o = cp ? want : c;
        if (cp) *want = *c;
        for (int q = 0; q < 31; q++)
            if (L.xset >> q & 1) o->x[q] = L.xo[q];
        for (int q = 0; q < 32; q++)
            if (L.vset >> q & 1) setq4(o, q, L.vo[q]);
        o->x[8] = x8 + 32ull * n, o->x[9] = 64ull * n;
        set_nzcv(o, 6u);   /* (cmp x12, x9: equal) */
        if (cp) {   /* (and the block there, ldp x9, x15, [sp, #0x38]; ldr w9, [x9, #8]: the compare is at the tail's head) */
            const uint8_t *lst = (const uint8_t *)hos_guest_range(ld64(fh + 0x38) + 8, 4);
            if (!lst) return -1;
            o->x[15] = ld64(fh + 0x40), o->x[9] = ld32(lst);
        }
        return 1;
    }
    if (cp) return 2;
    c->x[8] = x8 + 32ull * r.done, c->x[9] = 64ull * r.done;
    if (r.done < n - 1)
        decline(r.why == CLOTH_CAP_INDEX ? "a record's indices repeat" : "values: a record outside the class");
    else
        decline(!CLOTH_GEN_LASTREC ? "the last record: no tables (the build made none)" : L.why == CLOTH_LR_INDEX ?
                "the last record's indices repeat" : L.why == CLOTH_LR_VALUES ? "values: the last record outside the class" :
                "the last record: memory or its branches");
    return r.done ? 2 : 0;
}

/* "if (c->x[9] == 0 && hos_cloth_81b8c000(c)) goto L_81b918b4;" after L_81b8c39c: 1 when every record is done and the
   state is the loop's at its way out */
int hos_cloth_81b8c000(Ctx *c) {
    const int mode = cloth_mode();
    if (!mode) return 0;
    cloth_count(K_CAPREC, S_CALLS, 1);
    uint64_t n = 0, native = 0;
    if (mode == CLOTH_CHECK) {
        cloth_pending.k = -1;
        ClothCopy cp = {0};
        const int h = caprec_answer(c, &cp, &n, &native, &cloth_pending.want);
        if (h == 1 || h == 2) {   /* (compared at the tail's head, after the lifted loop) */
            cloth_count(K_CAPREC, S_ALL, 1), cloth_count(K_CAPREC, S_REC_NATIVE, (long)n);
            cloth_pending.k = K_CAPREC, cloth_pending.cp = cp, cloth_pending.records = n, cloth_pending.flags_dead = 1;
            cloth_pending.regs = h == 1;
            return 0;
        }
        if (h == 0) cloth_count(K_CAPREC, S_REC_LIFTED, (long)n);
        if (h != 4) cloth_check_other(K_CAPREC, h);
        cloth_call_done();
        return 0;
    }
    const int h = caprec_answer(c, NULL, &n, &native, NULL);
    if (h == 4) return cloth_call_done(), 0;
    if (h == 0) cloth_count(K_CAPREC, S_DECLINED, 1);
    else if (h == 1) cloth_count(K_CAPREC, S_ALL, 1);
    else cloth_count(K_CAPREC, S_PART, 1);
    cloth_count(K_CAPREC, S_REC_NATIVE, (long)native), cloth_count(K_CAPREC, S_REC_LIFTED, (long)(n - native));
    cloth_dn.has = 0;   /* (HOS_CLOTH_DECLINES does not take these two passes: a reason noted here is not another's) */
    cloth_call_done();
    return h == 1;
}

/* the tail's registers after particle t->done - 1 (the tail's head's when none), at L_81b918e8 or the way out */
static void captail_regs(Ctx *c, const ClothCapTail *t, uint64_t x8, uint64_t pos, uint64_t prev, uint64_t pd) {
    setq(c, 0, 0x3f800000u, 0, 0, 0), setq(c, 1, 0, 0, 0, 0);   /* fmov s0, #1.0; movi d1, #0 */
    c->x[10] = 0x7fffff;
    if (!t->done) return;
    c->x[8] = x8 + 2ull * t->done;
    c->x[11] = pos, c->x[12] = t->last_off;
    c->x[13] = pd + (t->last_contact ? t->last_off : 0);
    c->x[14] = t->last_contact ? prev : pd + t->last_off + 8;
    setq4(c, 2, t->v2), setq4(c, 3, t->v3), setq4(c, 4, t->v4), setq4(c, 5, t->v5), setq4(c, 6, t->v6), setq4(c, 7, t->v7);
    setq4(c, 16, t->v16);
    if (t->v17_set) setq4(c, 17, t->v17);
}

static int captail_answer(Ctx *c, ClothCopy *cp, uint64_t *count, uint64_t *native) {
    const uint32_t cnt = (uint32_t)c->x[9] & 15u;
    const uint64_t x8 = c->x[8], x15 = c->x[15], sp = c->x[31];
    *count = cnt, *native = 0;
    if (!cnt) {   /* ands w9, w9, #0xf; b.eq: the way out */
        c->x[9] = 0;
        set_nzcv(c, 4u);
        return 1;
    }
    if (!cap_gate(c)) return cloth_count(K_CAPTAIL, S_GATE, 1), decline("gate: FPCR/FPSR");
    ClothCapsule k;
    const uint8_t *in = (const uint8_t *)hos_guest_range(x15 + 0x18, 0x20);
    if (!cap_consts(c, &k) || !in) return decline("memory: the frame, the collidable or the instance");
    const uint64_t pdc = ld64(in) + 0x40, pos = ld64(in + 8), prev = ld64(in + 0x18);
    const uint8_t *pdp = (const uint8_t *)hos_guest_range(pdc, 8);
    const uint8_t *ix = (const uint8_t *)hos_guest_range(x8, 2ull * cnt);
    if (!pdp || !ix) return decline("memory: the particle data's pointer or the indices");
    const uint64_t pd = ld64(pdp);
    static const int at0[1] = {0};
    const uint64_t span = 16ull * (top_u16(ix, cnt, 2, at0, 1) + 1);
    uint8_t *hp = (uint8_t *)hos_guest_range(pos, span), *hq = (uint8_t *)hos_guest_range(prev, span);
    const uint8_t *hd = (const uint8_t *)hos_guest_range(pd, span);
    if (!hp || !hq || !hd) return decline("memory: the particles' slots or data");
    /* (the routine reads the instance's pointers, the data's pointer, the indices, the data, the frame and the collidable
       again for every particle: the slots written must meet none of them) */
    if (overlaps(pos, span, prev, span) || overlaps(pos, span, x15 + 0x18, 0x20) || overlaps(prev, span, x15 + 0x18, 0x20) ||
        overlaps(pos, span, pdc, 8) || overlaps(prev, span, pdc, 8) || overlaps(pos, span, x8, 2ull * cnt) ||
        overlaps(prev, span, x8, 2ull * cnt) || overlaps(pos, span, pd, span) || overlaps(prev, span, pd, span) ||
        overlaps(pos, span, sp + 0x70, 0x2a0) || overlaps(prev, span, sp + 0x70, 0x2a0) ||
        overlaps(pos, span, c->x[20] + 0x50, 0x40) || overlaps(prev, span, c->x[20] + 0x50, 0x40))
        return decline("overlap: the slots reach what the routine reads");
    if (cp) {
        if (2 * span > CLOTH_SPAN || !cloth_readable(hp, (size_t)span) || !cloth_readable(hq, (size_t)span)) return -1;
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, hp, (size_t)span), memcpy(cloth_scratch + span, hq, (size_t)span);
        cp->real = hp, cp->n = (size_t)span, cp->buf = cloth_scratch, cp->what = "the positions";
        cp->real2 = hq, cp->n2 = (size_t)span, cp->buf2 = cloth_scratch + span, cp->what2 = "the previous positions";
        hp = cp->buf, hq = cp->buf2;
    }
    ClothCapTail t;
    t.k = &k, t.idx = ix, t.pos = hp, t.prev = hq, t.pd = hd, t.n = cnt;
    cloth_capsule_tail(&t);
    *native = t.done;
    if (!t.done) return decline("values: the tail's first particle outside the class");
    if (t.contacts) { WRITTEN(cp, hp, span); WRITTEN(cp, hq, span); }
    if (cnt_on() && !cp)
        for (uint32_t i = 0; i < t.done; i++) hos_cloth_cnt(0, 2, 0);
    captail_regs(c, &t, x8, pos, prev, pd);
    if (t.done == cnt) {   /* subs w9, w9, #1 reaching 0; b.eq: the way out */
        c->x[9] = 0;
        set_nzcv(c, 6u);
        return 1;
    }
    c->x[9] = cnt - t.done;   /* (the loop's head for particle `done`: after a subs that left a nonzero count) */
    set_nzcv(c, 2u);
    decline("values: a tail particle outside the class");
    return 2;
}

/* "switch (hos_cloth_81b8c000_tail(c)) { case 1: goto L_81b9d068; case 2: goto L_81b918e8; default: break; }" after
   L_81b918bc */
int hos_cloth_81b8c000_tail(Ctx *c) {
    if (cloth_pending.k == K_CAPREC) {   /* (check mode: the records natively against the lifted loop just finished) */
        cloth_pending.k = -1;
        cloth_compare(K_CAPREC, cloth_pending.regs ? &cloth_pending.want : c, c, &cloth_pending.cp, 1, cloth_pending.records);
        cloth_call_done();
    }
    const int mode = cloth_mode();
    if (!mode) return 0;
    cloth_count(K_CAPTAIL, S_CALLS, 1);
    uint64_t n = 0, native = 0;
    if (mode == CLOTH_CHECK) {
        cloth_pending.k = -1;
        cloth_pending.want = *c;
        ClothCopy cp = {0};
        const int h = captail_answer(&cloth_pending.want, &cp, &n, &native);
        if (h == 1) {
            cloth_count(K_CAPTAIL, S_ALL, 1), cloth_count(K_CAPTAIL, S_REC_NATIVE, (long)n);
            cloth_pending.k = K_CAPTAIL, cloth_pending.cp = cp, cloth_pending.records = n, cloth_pending.flags_dead = 1;
            return 0;   /* (the lifted tail runs; the way out compares) */
        }
        if (h == 0) cloth_count(K_CAPTAIL, S_REC_LIFTED, (long)n);
        cloth_check_other(K_CAPTAIL, h);
        cloth_call_done();
        return 0;
    }
    const int h = captail_answer(c, NULL, &n, &native);
    if (h == 1) cloth_count(K_CAPTAIL, S_ALL, 1);
    else if (h == 2) cloth_count(K_CAPTAIL, S_PART, 1);
    else cloth_count(K_CAPTAIL, S_DECLINED, 1);
    cloth_count(K_CAPTAIL, S_REC_NATIVE, (long)native), cloth_count(K_CAPTAIL, S_REC_LIFTED, (long)(n - native));
    cloth_dn.has = 0;
    cloth_call_done();
    return h;
}
/* "hos_cloth_81b8c000_exit(c);" after L_81b9d068 (the routine's way out, every mode's) */
void hos_cloth_81b8c000_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_CAPTAIL); }

/* ---- f_81c1a240 mode 0: the sphere collidable's batch kernel (step 10) --------------------------------------------------
   The capsule's copy for a sphere (its centre and radius from f_80bf039c into the frame): the same record loop of 16
   particles (header, four groups of four, a case of 15 by a jump table each), its own frame. Every record by the tables
   (cloth_lastrec.h, cloth_lr_81c1a240: the stores of each, the last one's registers and frame words too); its tail stays
   lifted. Two places in the lifted function (nx2/oot_patches.py):
     "L_81c1a59c:;" (the record loop's head) then "if (c->x[9] == 0 && hos_cloth_81c1a240(c)) goto L_81c1f84c;": on the
       first record (x9 = 0 only there) the records natively; every record done: on to the loop's way out with the state
       the last record leaves there (x8 / x9 past the records, NZCV of cmp x12, x9); else x8 / x9 at the first record not
       done and the lifted loop goes on there.
     "L_81c1f854:;" then "if (hos_cloth_81c1a240_tail(c)) goto L_81c2acac;": check mode's compare (the tail's head, after
       the loop's way out); on, a call with no tail particles leaves for the way out with the ands' state (x9 = 0, NZCV 0100).
   Declines whole calls for the gate, memory, and slots or a frame that would reach what the routine reads. */
#define SPH_FRAME 0x1e0             /* (the frame a record reads and writes: sp .. sp+0x1e0) */
#define SPH_MASK_CONST 0x83e40bc0ull   /* (the image: the contact dispatch's 16-byte lane mask, read at run time) */
#define SPH_TABLES 0x83eb9624ull       /* (the image: mode 0's four 15-entry u16 jump tables, 0x78 bytes) */
static int sphrec_answer(Ctx *c, ClothCopy *cp, uint64_t *count, uint64_t *native, Ctx *want) {
    const uint64_t n = c->x[12] >> 6, x8 = c->x[8], sp = c->x[31];
    *count = n, *native = 0;
    if (!n) return 4;
    if (!CLOTH_GEN_LASTREC) return decline("no tables: the build made none (nx2/cloth_gen.py)");
    if (c->x[12] & 63) return decline("the record loop's bound is not a whole record");
    if (!cap_gate(c)) return cloth_count(K_SPHREC, S_GATE, 1), decline("gate: FPCR/FPSR");
    uint8_t *fh = (uint8_t *)hos_guest_range(sp, SPH_FRAME);
    if (!fh || !hos_guest_range(c->x[20] + 0x50, 0x40)) return decline("memory: the frame or the collidable");
    const uint64_t fcell = ld64(fh + 0x148), rcell = ld64(fh + 0x178);
    const uint8_t *fc = (const uint8_t *)hos_guest_range(fcell, 8), *rc = (const uint8_t *)hos_guest_range(rcell, 8);
    if (!fc || !rc) return decline("memory: the radii's or frictions' pointer");
    const uint64_t fric = ld64(fc), rad = ld64(rc), pos = c->x[11], prev = c->x[10];
    const uint8_t *recs = (const uint8_t *)hos_guest_range(x8, 32 * n);
    const uint8_t *hr = (const uint8_t *)hos_guest_range(rad, 64 * n), *hf = (const uint8_t *)hos_guest_range(fric, 64 * n);
    if (!recs || !hr || !hf) return decline(!recs ? "memory: the records" : "memory: the radii or frictions");
    static const int at[16] = {0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30};
    const uint64_t span = 16ull * (top_u16(recs, n, 32, at, 16) + 1);
    uint8_t *hp = (uint8_t *)hos_guest_range(pos, span), *hq = (uint8_t *)hos_guest_range(prev, span);
    if (!hp || !hq) return decline("memory: the particles' slots");
    if (overlaps(pos, span, prev, span) || overlaps(pos, span, x8, 32 * n) || overlaps(prev, span, x8, 32 * n) ||
        overlaps(pos, span, rad, 64 * n) || overlaps(prev, span, rad, 64 * n) || overlaps(pos, span, fric, 64 * n) ||
        overlaps(prev, span, fric, 64 * n) || overlaps(pos, span, sp, SPH_FRAME) || overlaps(prev, span, sp, SPH_FRAME) ||
        overlaps(pos, span, c->x[20] + 0x50, 0x40) || overlaps(prev, span, c->x[20] + 0x50, 0x40) ||
        overlaps(pos, span, fcell, 8) || overlaps(prev, span, fcell, 8) || overlaps(pos, span, rcell, 8) ||
        overlaps(prev, span, rcell, 8) || overlaps(pos, span, SPH_MASK_CONST, 16) || overlaps(prev, span, SPH_MASK_CONST, 16) ||
        overlaps(pos, span, SPH_TABLES, 0x78) || overlaps(prev, span, SPH_TABLES, 0x78) ||
        overlaps(sp, SPH_FRAME, x8, 32 * n) || overlaps(sp, SPH_FRAME, rad, 64 * n) || overlaps(sp, SPH_FRAME, fric, 64 * n) ||
        overlaps(sp, SPH_FRAME, c->x[20] + 0x50, 0x40) || overlaps(sp, SPH_FRAME, fcell, 8) ||
        overlaps(sp, SPH_FRAME, rcell, 8))
        return decline("overlap: the slots or the frame reach what the routine reads");
    if (cp) {   /* (check mode: copies of both bases' slots and of the frame) */
        if (2 * span + SPH_FRAME > CLOTH_SPAN || !cloth_readable(hp, (size_t)span) || !cloth_readable(hq, (size_t)span)) return -1;
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, hp, (size_t)span), memcpy(cloth_scratch + span, hq, (size_t)span);
        memcpy(cloth_scratch + 2 * span, fh, SPH_FRAME);
        cp->real = hp, cp->n = (size_t)span, cp->buf = cloth_scratch, cp->what = "the positions";
        cp->real2 = hq, cp->n2 = (size_t)span, cp->buf2 = cloth_scratch + span, cp->what2 = "the previous positions";
        hp = cp->buf, hq = cp->buf2, fh = cloth_scratch + 2 * span;
    }
    const int cnt = cnt_on() && !cp;
    uint64_t xr[32];
    memcpy(xr, c->x, sizeof xr);
    ClothLr L;
    L.p = &cloth_lr_81c1a240, L.fz = (int)((c->fpcr >> 24) & 1), L.x = xr, L.frame = fh, L.pos = hp, L.prev = hq;
    L.gpos = pos, L.gprev = prev, L.span = span, L.mem = cap_mem, L.why = CLOTH_LR_OK;
    uint64_t done = 0;
    for (; done < n; done++) {
        xr[8] = x8 + 32 * done, xr[9] = 64 * done;
        L.idx = recs + 32 * done, L.rad = hr + 64 * done, L.fric = hf + 64 * done, L.regs = done == n - 1;
        if (!cloth_lastrec(&L)) break;
        if (cnt) {   /* (HOS_CLOTH_COUNTS: what the lifted lines would have counted) */
            hos_cloth_cnt(1, 0, 0);
            if (L.contact) {
                hos_cloth_cnt(1, 1, 0);
                for (int g = 0; g < 4; g++)
                    if (L.contact >> (4 * g) & 15)
                        hos_cloth_cnt(1, 64u + 16u * (uint32_t)g + ((L.contact >> (4 * g) & 15u) - 1u), 0);
            }
        }
    }
    *native = done;
    if (done) { WRITTEN(cp, hp, span); WRITTEN(cp, hq, span); WRITTEN(cp, fh, SPH_FRAME); }
    if (done == n) {   /* the state at the loop's way out L_81c1f84c */
        Ctx *o = cp ? want : c;
        if (cp) *want = *c;
        for (int q = 0; q < 31; q++)
            if (L.xset >> q & 1) o->x[q] = L.xo[q];
        for (int q = 0; q < 32; q++)
            if (L.vset >> q & 1) setq4(o, q, L.vo[q]);
        o->x[8] = x8 + 32ull * n, o->x[9] = 64ull * n;
        set_nzcv(o, 6u);   /* (cmp x12, x9: equal) */
        if (cp) {   /* (and the block there, ldp x9, x15, [sp, #0x40]; ldr w9, [x9, #8]: the compare is at the tail's head) */
            const uint8_t *lst = (const uint8_t *)hos_guest_range(ld64(fh + 0x40) + 8, 4);
            if (!lst) return -1;
            o->x[15] = ld64(fh + 0x48), o->x[9] = ld32(lst);
            cp->real3 = (uint8_t *)hos_guest_range(sp, SPH_FRAME), cp->buf3 = fh, cp->n3 = SPH_FRAME, cp->what3 = "the frame";
        }
        return 1;
    }
    if (cp) return -1;
    c->x[8] = x8 + 32ull * done, c->x[9] = 64ull * done;
    decline(L.why == CLOTH_LR_INDEX ? "a record's indices repeat" : L.why == CLOTH_LR_VALUES ?
            "values: a record outside the class" : "a record: memory or its branches");
    return done ? 2 : 0;
}

/* "if (c->x[9] == 0 && hos_cloth_81c1a240(c)) goto L_81c1f84c;" after L_81c1a59c */
int hos_cloth_81c1a240(Ctx *c) {
    const int mode = cloth_mode();
    if (!mode) return 0;
    cloth_count(K_SPHREC, S_CALLS, 1);
    uint64_t n = 0, native = 0;
    if (mode == CLOTH_CHECK) {
        cloth_pending.k = -1;
        ClothCopy cp = {0};
        const int h = sphrec_answer(c, &cp, &n, &native, &cloth_pending.want);
        if (h == 1) {   /* (compared at the tail's head, after the lifted loop) */
            cloth_count(K_SPHREC, S_ALL, 1), cloth_count(K_SPHREC, S_REC_NATIVE, (long)n);
            cloth_pending.k = K_SPHREC, cloth_pending.cp = cp, cloth_pending.records = n, cloth_pending.flags_dead = 1;
            cloth_pending.regs = 1;
            return 0;
        }
        if (h == 0) cloth_count(K_SPHREC, S_REC_LIFTED, (long)n);
        if (h != 4) cloth_check_other(K_SPHREC, h);
        cloth_call_done();
        return 0;
    }
    const int h = sphrec_answer(c, NULL, &n, &native, NULL);
    if (h == 4) return cloth_call_done(), 0;
    if (h == 0) cloth_count(K_SPHREC, S_DECLINED, 1);
    else if (h == 1) cloth_count(K_SPHREC, S_ALL, 1);
    else cloth_count(K_SPHREC, S_PART, 1);
    cloth_count(K_SPHREC, S_REC_NATIVE, (long)native), cloth_count(K_SPHREC, S_REC_LIFTED, (long)(n - native));
    cloth_dn.has = 0;
    cloth_call_done();
    return h == 1;
}
/* "if (hos_cloth_81c1a240_tail(c)) goto L_81c2acac;" after L_81c1f854 (the tail's head: ands w9, w9, #0xf; b.eq the way
   out). Check mode: the records' compare. On: a call with no tail (w9 & 15 = 0) leaves here with x9 = 0 and the ands' NZCV
   (0100: the lifted ands keeps only the Z its branch reads); a tail runs lifted */
int hos_cloth_81c1a240_tail(Ctx *c) {
    if (cloth_pending.k == K_SPHREC) {
        cloth_pending.k = -1;
        cloth_compare(K_SPHREC, &cloth_pending.want, c, &cloth_pending.cp, 1, cloth_pending.records);
        cloth_call_done();
        return 0;
    }
    if (cloth_mode() != CLOTH_ON || (uint32_t)c->x[9] & 15u) return 0;
    c->x[9] = 0;
    set_nzcv(c, 4u);
    return 1;
}


/* ---- f_81db9a40's block loop: Object Space Deform (step 12) ------------------------------------------------------------ */
/* At L_81dc0638 (the loop's body: a block's type byte at x1, w10 the block, w9 the blocks; host/cloth_skin.h has the
   rest): blocks in order while each is one the host proves, to the state the Arm has after them: x1, x10, x27 advanced,
   the paths' stream pointers (x11..x14) advanced, x3 the last block's tail value (or a skipped block's type), each path's
   integer and vector registers as its last block leaves them (cloth_skin.cpp), NZCV of the last cmp w10, w9, FPSR with the
   blocks' flags; the vertices stored. 1: every block done (on to L_81dc1270, the loop's way out); 0: from the first block
   not done the lifted loop goes on (x1 / w10 / x27 at it), and the splice asks again at its next block. A block is done
   natively when its type is above 7 (skipped) or its table entry names one of the four paths (types 0..3 in the game);
   declined: the gate (the whole call), memory, a table entry naming another path (types 4..7), stores that meet anything
   the block reads or what the hook read once. In check mode a call is compared only when every block of it is native,
   into a copy of its stores (the lifted loop runs and is kept; the copy, the registers and FPSR are compared at the way out). */
#define SKIN_PATHS 4
static const uint32_t skin_target[SKIN_PATHS] = {0x81dc0664u, 0x81dc0aecu, 0x81dc07b8u, 0x81dc0c24u};   /* (4, 3, 2, 1 bones) */
static const int skin_nb[SKIN_PATHS] = {4, 3, 2, 1};
static const int skin_sreg[SKIN_PATHS] = {14, 13, 12, 11};          /* each path's stream pointer */
static const uint32_t skin_tail[SKIN_PATHS] = {0x1a0, 0x170, 0x140, 0x100};   /* x3 = the stream pointer + this, at its tail */
static const uint32_t skin_head[SKIN_PATHS] = {0x81dc0680u, 0x81dc0b04u, 0x81dc07ccu, 0x81dc0c40u};   /* (HOS_CLOTH_COUNTS) */
static const uint32_t skin_site[SKIN_PATHS] = {45, 48, 46, 49};      /* (their places in CLOTH_COUNT_SITES["81db9a40"]) */
#define SKIN_SITE_NEXT 44u                                             /* (L_81dc0620, a block's end) */
static _Thread_local int skin_quiet;   /* (check mode: a call not compared; the lifted loop's next blocks are not asked) */

typedef struct SkinRun {
    uint64_t x[32];                 /* the integer registers as the blocks leave them */
    ClothSkinKeep keep[SKIN_PATHS]; /* each path's last block's vector registers */
    long last[SKIN_PATHS];          /* the number of that block (-1: none) */
    uint32_t nzcv, fl;
    long blocks, native, skipped;   /* blocks walked (done), of them native, skipped */
    ClothSkinCall k;
    /* check mode: the bounds of what the call stores and reads */
    uint64_t olo, ohi;              /* stores: [olo, ohi) */
    uint64_t rlo[9], rhi[9];        /* reads: 0..3 each path's stream, 4 positions, 5 bones, 6 type bytes, 7 table, 8 fields */
} SkinRun;

static inline uint32_t skin_ld16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline void skin_read(SkinRun *r, int i, uint64_t a, uint64_t n) {
    if (a < r->rlo[i]) r->rlo[i] = a;
    if (a + n > r->rhi[i]) r->rhi[i] = a + n;
}

/* the blocks from the context's state on. mode 0: on (kernels, stores marked); 1: check's first walk (no kernel: what
   the call would do, its bounds); 2: check's second walk (kernels into the copy at cb, which is the guest's cbase). Stops
   at the first block not done (*why its reason) or at the loop's end (returns 1) */
static int skin_walk(const Ctx *c, SkinRun *r, int mode, uint8_t *cb, uint64_t cbase, const char **why) {
    uint64_t *x = r->x;
    const uint32_t w9 = (uint32_t)c->x[9];
    const int counting = mode == 0 && cnt_on();
    for (;;) {
        const uint8_t *tp = (const uint8_t *)hos_guest_range(x[1], 1);
        if (!tp) return *why = "memory: the block's type", 0;
        const uint32_t t = *tp;
        if (mode == 1) skin_read(r, 6, x[1], 1);   /* (every block's type byte: a skipped block's too) */
        if (t > 7) {   /* ldrb w3, [x1]; cmp w3, #7; b.hi: skipped */
            x[3] = t;
        } else {
            const uint8_t *jp = (const uint8_t *)hos_guest_range(x[0] + 2ull * t, 2);
            if (!jp) return *why = "memory: the type table", 0;
            const uint64_t target = 0x81dc0664ull + 4ull * skin_ld16(jp);
            int path = 0;
            while (path < SKIN_PATHS && target != skin_target[path]) path++;
            if (path == SKIN_PATHS) return *why = "a block of another path (types 4..7)", 0;
            const int nb = skin_nb[path], sr = skin_sreg[path];
            const uint64_t sg = x[sr], x20 = c->x[20], x21 = c->x[21], x25 = c->x[25];
            const uint8_t *st = (const uint8_t *)hos_guest_range(sg, CLOTH_SKIN_READ(nb));
            const uint8_t *pos = (const uint8_t *)hos_guest_range(x[27], 0x80);
            const uint8_t *f20 = (const uint8_t *)hos_guest_range(x20 + 0x18, 0x10);
            const uint8_t *f21 = (const uint8_t *)hos_guest_range(x21 + 0x100, 4);
            if (!st || !pos || !f20 || !f21)
                return *why = !st ? "memory: the stream block" : !pos ? "memory: the positions" : "memory: the operator's fields", 0;
            ClothSkinBlock b;
            b.nb = nb, b.st = st, b.pos = pos;
            b.base = ld32(f21), b.stride = f20[0xc];
            const uint64_t obase = ld64(f20);
            uint32_t blo, bhi, olo, ohi;
            cloth_skin_scan(&b, &blo, &bhi, &olo, &ohi);
            const uint64_t bg = x25 + 64ull * blo, bn = 64ull * (bhi - blo + 1), og = obase + olo, on = (uint64_t)(ohi - olo) + 16;
            b.bones = (const uint8_t *)hos_guest_range(bg, bn);
            uint8_t *out = (uint8_t *)hos_guest_range(og, on);
            if (!b.bones || !out) return *why = !b.bones ? "memory: the bones" : "memory: the output", 0;
            /* (what the block reads, and what the hook read once: no store of the block may reach it) */
            if (overlaps(og, on, sg, CLOTH_SKIN_READ(nb)) || overlaps(og, on, x[27], 0x80) || overlaps(og, on, bg, bn) ||
                overlaps(og, on, x20 + 0x18, 0x10) || overlaps(og, on, x21 + 0x100, 4) || overlaps(og, on, x[1], 1) ||
                overlaps(og, on, x[0] + 2ull * t, 2))
                return *why = "overlap: the block's stores reach what it reads", 0;
            b.blo = blo, b.olo = olo;
            if (mode == 1) {
                if (og < r->olo) r->olo = og;
                if (og + on > r->ohi) r->ohi = og + on;
                skin_read(r, path, sg, CLOTH_SKIN_READ(nb)), skin_read(r, 4, x[27], 0x80), skin_read(r, 5, bg, bn);
                skin_read(r, 7, x[0] + 2ull * t, 2);
                skin_read(r, 8, x20 + 0x18, 0x10), skin_read(r, 8, x21 + 0x100, 4);
            } else {
                b.out = mode == 2 ? cb + (og - cbase) : out;
                r->fl |= cloth_skin_81db9a40(&r->k, &b, &r->keep[path]);
                if (mode == 0) HOS_WRITTEN(out, (size_t)on);
                r->last[path] = r->blocks;
            }
            if (counting) {
                hos_cloth_cnt(2u, SKIN_SITE_NEXT, 0x81dc0620u);
                for (int i = 0; i < 16; i++) hos_cloth_cnt(2u, skin_site[path], skin_head[path]);
            }
            /* the path's integer registers after its last vertex (cloth_skin.cpp), then its tail */
            const uint32_t off = (uint32_t)(b.base + skin_ld16(st + 30)) * b.stride;
            switch (nb) {
            case 4: x[4] = 16, x[5] = b.base, x[6] = off, x[7] = obase, x[19] = b.stride;
                    x[23] = x25 + 64ull * skin_ld16(st + 0x20 + 2 * (4 * 15 + 2)); break;
            case 3: x[4] = 16, x[5] = b.base, x[6] = off, x[7] = obase, x[19] = b.stride; break;
            case 2: x[4] = b.base, x[5] = x[27] + 0x80, x[6] = off, x[7] = obase, x[19] = b.stride; break;
            default: x[4] = b.base, x[5] = off, x[6] = obase, x[7] = b.stride; break;
            }
            x[3] = sg + skin_tail[path], x[sr] = sg + CLOTH_SKIN_STEP(nb);
            x[27] += 0x80;   /* (0x81dc0620) */
            r->native++;
        }
        x[1] += 1, x[10] = (uint32_t)(x[10] + 1);
        r->nzcv = cmp32_nzcv((uint32_t)x[10], w9);
        if (t > 7) r->skipped++;
        r->blocks++;
        if ((uint32_t)x[10] == w9) return 1;
    }
}

/* the walk's state into the context (the registers; FPSR) */
static void skin_regs(Ctx *c, const SkinRun *r) {
    for (int i = 0; i < 31; i++) c->x[i] = r->x[i];
    int ord[SKIN_PATHS], n = 0;
    for (int p = 0; p < SKIN_PATHS; p++)
        if (r->last[p] >= 0) ord[n++] = p;
    for (int i = 1; i < n; i++)   /* (the paths in the order of their last blocks: a later one's registers win) */
        for (int j = i; j > 0 && r->last[ord[j - 1]] > r->last[ord[j]]; j--) {
            const int t = ord[j - 1];
            ord[j - 1] = ord[j], ord[j] = t;
        }
    for (int i = 0; i < n; i++) {
        const int p = ord[i];
        for (int k = 0; k < CLOTH_SKIN_NV(skin_nb[p]); k++) setq4(c, cloth_skin_reg(k), r->keep[p].v[k]);
    }
    set_nzcv(c, r->nzcv);
    c->fpsr |= r->fl;
}

static void skin_start(const Ctx *c, SkinRun *r) {
    memcpy(r->x, c->x, sizeof r->x);
    for (int p = 0; p < SKIN_PATHS; p++) r->last[p] = -1;
    r->nzcv = 0, r->fl = 0, r->blocks = r->native = r->skipped = 0;
    for (int q = 0; q < 4; q++) r->k.v0h[q] = (uint16_t)(c->vreg[0][0] >> (16 * q));
    r->k.v1[0] = (uint32_t)c->vreg[1][0], r->k.v1[1] = (uint32_t)(c->vreg[1][0] >> 32);
    r->k.v1[2] = (uint32_t)c->vreg[1][1], r->k.v1[3] = (uint32_t)(c->vreg[1][1] >> 32);
    r->k.v2w = (uint32_t)(c->vreg[2][1] >> 32);
    r->k.fz = (int)((c->fpcr >> 24) & 1);
    r->k.fpsr_in = (uint32_t)c->fpsr;
    r->k.slow = r->k.wway = 0;
    r->olo = ~0ull, r->ohi = 0;
    for (int i = 0; i < 9; i++) r->rlo[i] = ~0ull, r->rhi[i] = 0;
}

static _Thread_local SkinRun skin_run;

/* "L_81dc0638:;" then "if (hos_cloth_81db9a40(c)) goto L_81dc1270;"; "L_81dc1270:;" then "hos_cloth_81db9a40_exit(c);" */
int hos_cloth_81db9a40(Ctx *c) {
    const int mode = cloth_mode();
    if (!mode) return 0;
    SkinRun *r = &skin_run;
    const char *why = "";
    if (mode == CLOTH_CHECK) {
        if (cloth_pending.k == K_SKIN || skin_quiet) return 0;   /* (the lifted loop's next blocks of a call being compared) */
        cloth_count(K_SKIN, S_CALLS, 1);
        if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_SKIN, S_GATE, 1), cloth_count(K_SKIN, S_DECLINED, 1), cloth_call_done(), 0;
        skin_start(c, r);
        const int whole = skin_walk(c, r, 1, NULL, 0, &why);
        int ok = whole;
        if (!whole) cloth_count(K_SKIN, r->blocks ? S_PART : S_DECLINED, 1);
        uint8_t *buf = NULL;
        memset(&cloth_pending.cp, 0, sizeof cloth_pending.cp);
        if (ok && r->native) {   /* (the copy of what the call stores: none of it read by the call) */
            for (int i = 0; i < 9; i++)
                if (r->rlo[i] < r->rhi[i] && overlaps(r->olo, r->ohi - r->olo, r->rlo[i], r->rhi[i] - r->rlo[i])) ok = 0;
            uint8_t *real = ok && r->ohi - r->olo <= CLOTH_SPAN ? (uint8_t *)hos_guest_range(r->olo, r->ohi - r->olo) : NULL;
            if (!real || !cloth_readable(real, (size_t)(r->ohi - r->olo)) || !cloth_scratch_get()) ok = 0;
            else {
                buf = cloth_scratch;
                memcpy(buf, real, (size_t)(r->ohi - r->olo));
                cloth_pending.cp.real = real, cloth_pending.cp.n = (size_t)(r->ohi - r->olo), cloth_pending.cp.buf = buf;
                cloth_pending.cp.what = "the vertices";
            }
        }
        if (!ok) {   /* (declined at its first block: the lifted code alone; else a call not compared) */
            if (r->blocks) cloth_count(K_SKIN, S_UNCHECKED, 1);
            skin_quiet = 1;
            cloth_call_done();
            return 0;
        }
        const uint64_t lo = r->olo;
        skin_start(c, r);
        skin_walk(c, r, 2, buf, lo, &why);
        cloth_pending.want = *c;
        skin_regs(&cloth_pending.want, r);
        cloth_count(K_SKIN, S_ALL, 1), cloth_count(K_SKIN, S_REC_NATIVE, r->native);
        if (r->k.slow) cloth_count(K_SKIN, S_SLOW, r->k.slow);
        cloth_pending.k = K_SKIN, cloth_pending.records = (uint64_t)r->blocks, cloth_pending.flags_dead = 1, cloth_pending.regs = 1;
        return 0;
    }
    cloth_count(K_SKIN, S_CALLS, 1);
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_SKIN, S_GATE, 1), cloth_count(K_SKIN, S_DECLINED, 1), cloth_call_done(), 0;
    skin_start(c, r);
    const int whole = skin_walk(c, r, 0, NULL, 0, &why);
    if (r->blocks) skin_regs(c, r);
    cloth_count(K_SKIN, whole ? S_ALL : r->blocks ? S_PART : S_DECLINED, 1);
    cloth_count(K_SKIN, S_REC_NATIVE, r->native);
    if (!whole) cloth_count(K_SKIN, S_REC_LIFTED, 1);
    if (r->k.slow) cloth_count(K_SKIN, S_SLOW, r->k.slow);
    cloth_dn.has = 0;   /* (HOS_CLOTH_DECLINES does not take this pass) */
    cloth_call_done();
    return whole;
}
void hos_cloth_81db9a40_exit(Ctx *c) {
    skin_quiet = 0;
    if (cloth_pending.k == K_SKIN) cloth_exit(c, K_SKIN);
}

/* ---- f_81ce6500's bone loop: Mesh Bone Deform (step 12) ------------------------------------------------------------- */
/* At L_81ce6624 (after the timer scope's begin; x19, x20, x21 the operator's objects; host/cloth_bones.h has the loop): the
   loop's setup and every bone, to the state at L_81ce685c (the loop's way out, before the timer scope's end). w8 =
   [x19+0x38] zero is the routine's own way out (0x81ce698c, not the loop's): declined. No bones ([x21+0x58] < 1): x8 the
   count, NZCV of cmp w8, #1. Else: x8 = 0, x9 the positions, x10 past the last record, x11 the output base, x12 the
   triangles, x13 = 0x7fffff, x14 = x15 past the last pair (+ 2), x16 / x17 the last triangle's third / second particle
   index, v0 / v2 the constants (tab + 0x160, tab + 0x60), v1 = 0, v3-v7 and v16-v23 as the last bone leaves them
   (cloth_bones.cpp), NZCV 0110 (the last subs w8 from 1), FPSR with the loop's flags; every bone's 64 bytes stored, in
   order. Declined: the gate, memory, stores that meet anything the loop reads (the pairs, the triangles they name, the
   positions those name, the records) or what the hook read once (the operator's fields, the table pointer and its two
   constants). */
static int bones_answer(Ctx *c, ClothCopy *cp, uint64_t *count) {
    *count = 0;
    const uint64_t x19 = c->x[19], x20 = c->x[20], x21 = c->x[21];
    const uint8_t *f38 = (const uint8_t *)hos_guest_range(x19 + 0x38, 4), *f58 = (const uint8_t *)hos_guest_range(x21 + 0x58, 4);
    if (!f38 || !f58) return decline("memory: [x19+0x38] / [x21+0x58]");
    if (!ld32(f38)) return decline("[x19+0x38] = 0: the routine's own way out");
    const uint32_t w8 = ld32(f58);
    if ((int32_t)w8 < 1) {   /* (ldr w8, [x21, #0x58]; cmp w8, #1; b.lt: no bones) */
        c->x[8] = w8;
        set_nzcv(c, cmp32_nzcv(w8, 1u));
        return 1;
    }
    const uint64_t n = w8;
    *count = n;
    if (!RECOMP_FPX_OPEN(c)) return cloth_count(K_BONES, S_GATE, 1), decline("gate: FPCR/FPSR");
    const uint8_t *f19 = (const uint8_t *)hos_guest_range(x19 + 0x18, 0x20), *f21 = (const uint8_t *)hos_guest_range(x21 + 0x50, 0x18);
    const uint8_t *f20 = (const uint8_t *)hos_guest_range(x20 + 0x18, 8), *tp = (const uint8_t *)hos_guest_range(CLOTH_TABLE_PTR, 8);
    if (!f19 || !f21 || !f20 || !tp) return decline(!tp ? "memory: the constants" : "memory: the operator's fields");
    const uint64_t tab = ld64(tp);
    const uint8_t *q0 = (const uint8_t *)hos_guest_range(tab + 0x160, 16), *q2 = (const uint8_t *)hos_guest_range(tab + 0x60, 16);
    if (!q0 || !q2) return decline("memory: the constants");
    const uint64_t x9 = ld64(f19), x12 = ld64(f19 + 0x18), x13 = ld64(f21), x10 = ld64(f21 + 0x10), x11 = ld64(f20);
    const uint8_t *pairs = (const uint8_t *)hos_guest_range(x13, 4 * n), *rec = (const uint8_t *)hos_guest_range(x10, 64 * n);
    if (!pairs || !rec) return decline(!pairs ? "memory: the pairs" : "memory: the records");
    uint32_t olo = 0xffff, ohi = 0, tlo = 0xffff, thi = 0, plo = 0xffff, phi = 0;
    for (uint64_t i = 0; i < n; i++) {
        const uint32_t o = skin_ld16(pairs + 4 * i), t = skin_ld16(pairs + 4 * i + 2);
        olo = o < olo ? o : olo, ohi = o > ohi ? o : ohi, tlo = t < tlo ? t : tlo, thi = t > thi ? t : thi;
    }
    const uint64_t tg = x12 + tlo, tn = (uint64_t)(thi - tlo) + 6;
    const uint8_t *tri = (const uint8_t *)hos_guest_range(tg, tn);
    if (!tri) return decline("memory: the triangles");
    for (uint64_t i = 0; i < n; i++) {
        const uint8_t *t = tri + (skin_ld16(pairs + 4 * i + 2) - tlo);
        for (int j = 0; j < 3; j++) {
            const uint32_t p = skin_ld16(t + 2 * j);
            plo = p < plo ? p : plo, phi = p > phi ? p : phi;
        }
    }
    const uint64_t pg = x9 + 16ull * plo, pn = 16ull * (phi - plo + 1), og = x11 + olo, on = (uint64_t)(ohi - olo) + 64;
    const uint8_t *pos = (const uint8_t *)hos_guest_range(pg, pn);
    uint8_t *out = (uint8_t *)hos_guest_range(og, on);
    if (!pos || !out) return decline(!pos ? "memory: the positions" : "memory: the output");
    /* (every load sees what the Arm's would, and the stores land as the Arm's in their order: no store meets a read) */
    if (overlaps(og, on, x13, 4 * n) || overlaps(og, on, tg, tn) || overlaps(og, on, pg, pn) || overlaps(og, on, x10, 64 * n) ||
        overlaps(og, on, x19 + 0x18, 0x24) || overlaps(og, on, x21 + 0x50, 0x18) || overlaps(og, on, x20 + 0x18, 8) ||
        overlaps(og, on, CLOTH_TABLE_PTR, 8) || overlaps(og, on, tab + 0x160, 16) || overlaps(og, on, tab + 0x60, 16))
        return decline("overlap: the bones' stores reach what the loop reads");
    if (cp) {   /* (check mode: the kernel writes a copy of the output) */
        if (!cloth_scratch_get()) return -1;
        memcpy(cloth_scratch, out, (size_t)on);
        cp->real = out, cp->n = (size_t)on, cp->buf = cloth_scratch, cp->what = "the bones' matrices";
        out = cp->buf;
    }
    ClothBones k;
    k.pos = pos, k.plo = plo, k.tri = tri, k.tlo = tlo, k.pairs = pairs, k.rec = rec, k.out = out, k.olo = olo;
    k.n = (uint32_t)n;
    memcpy(k.c, q0, 16);
    k.t = ld32(q2);
    k.fz = (int)((c->fpcr >> 24) & 1);
    k.fpsr_in = (uint32_t)c->fpsr;
    k.fpsr = 0, k.slow = 0, k.wway = 0;
    cloth_bones_81ce6500(&k);
    WRITTEN(cp, out, (size_t)on);
    if (k.slow) cloth_count(K_BONES, S_SLOW, k.slow);
    c->x[8] = 0, c->x[9] = x9, c->x[10] = x10 + 64 * n, c->x[11] = x11, c->x[12] = x12, c->x[13] = 0x7fffff;
    c->x[14] = c->x[15] = x13 + 2 + 4 * n, c->x[16] = k.x16, c->x[17] = k.x17;
    memcpy(c->vreg[0], q0, 16), memcpy(c->vreg[2], q2, 16);
    c->vreg[1][0] = c->vreg[1][1] = 0;
    for (int r = 0; r < 13; r++) setq4(c, cloth_bones_reg(r), k.v[r]);
    set_nzcv(c, 6u);   /* (subs w8, w8, #1 from 1) */
    c->fpsr |= k.fpsr;
    return 1;
}

/* "L_81ce6624:;" then "if (hos_cloth_81ce6500(c)) goto L_81ce685c;"; "L_81ce685c:;" then "hos_cloth_81ce6500_exit(c);" */
int hos_cloth_81ce6500(Ctx *c) { return count_hook(c, K_BONES, bones_answer); }
void hos_cloth_81ce6500_exit(Ctx *c) { if (cloth_checking()) cloth_exit(c, K_BONES); }

/* ---- HOS_CLOTH_COUNTS: what the next pieces do (step 8, diagnostics) ---------------------------------------------------
   Only a build made with A64_CLOTH_COUNTS=1 has the counting lines (nx2/oot_patches.py, CLOTH_COUNT_SITES): each is a call
   hos_cloth_cnt(fn, site, address) at a place of the capsule (fn 0) or sphere (fn 1) batch kernel or of Object Space
   Deform (fn 2). Sites of the batch kernels: 1000 + the mode (w5 & 0xff; 1003 any other) at the head; per mode m
   (256 m +) 0 the "next record" block (every record ends there once), 1 group 1's start (every record with a contact passes
   it once), 2 the tail loop's body (a particle of the n % 16 left), 64 + 16 g + (mask - 1) just before group g's jump on the
   set of its four lanes in contact. Object Space Deform: 1000 its calls (at the head), k < 768 the head of its float loop k
   (the address given: iterations). With HOS_CLOTH_COUNTS=1 the counts are kept per thread and added up every 4096 counts
   a thread and at the table; unset, each line is a call that returns. The table: a line or two a mode of each batch kernel
   and the loops of Object Space Deform by iterations, after the 10 s "oot: cloth" line and at the end. */
#define CLOTH_CNT_FN 3
#define CLOTH_CNT_SITES 1004
static long cloth_cnt_total[CLOTH_CNT_FN][CLOTH_CNT_SITES];
static uint32_t cloth_cnt_addr[CLOTH_CNT_FN][CLOTH_CNT_SITES];
static _Thread_local long cloth_cnt_local[CLOTH_CNT_FN][CLOTH_CNT_SITES];
static _Thread_local unsigned cloth_cnt_calls;
static const char *const cloth_cnt_name[CLOTH_CNT_FN] = {"capsule f_81b8c000", "sphere f_81c1a240", "skin f_81db9a40"};

static int cloth_cnt_read(void) {
    const int on = env_on("HOS_CLOTH_COUNTS");
    int unset = -1;
    if (__atomic_compare_exchange_n(&cloth_cnt_on, &unset, on, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) && on)
        hos_log("oot: cloth counts: the capsule and sphere batch kernels and Object Space Deform counted (HOS_CLOTH_COUNTS)");
    return __atomic_load_n(&cloth_cnt_on, __ATOMIC_ACQUIRE);
}
static void cloth_cnt_flush(void) {
    for (int f = 0; f < CLOTH_CNT_FN; f++)
        for (int s = 0; s < CLOTH_CNT_SITES; s++)
            if (cloth_cnt_local[f][s])
                __atomic_fetch_add(&cloth_cnt_total[f][s], cloth_cnt_local[f][s], __ATOMIC_RELAXED), cloth_cnt_local[f][s] = 0;
    cloth_cnt_calls = 0;
}
void hos_cloth_cnt(uint32_t fn, uint32_t site, uint32_t addr) {
    int on = __atomic_load_n(&cloth_cnt_on, __ATOMIC_RELAXED);
    if (__builtin_expect(on < 0, 0)) on = cloth_cnt_read();
    if (!on || fn >= CLOTH_CNT_FN) return;
    if (site >= 1000) site = site - 1000 < 3 ? site : 1003;
    else if (site >= 768) return;
    cloth_cnt_local[fn][site]++;
    if (addr && !__atomic_load_n(&cloth_cnt_addr[fn][site], __ATOMIC_RELAXED))
        __atomic_store_n(&cloth_cnt_addr[fn][site], addr, __ATOMIC_RELAXED);
    if (++cloth_cnt_calls >= 4096) cloth_cnt_flush();
}

/* the table's lines, each under the logger's length: "oot: cloth counts <fn>[ ...]: ..." */
static void cloth_cnt_log(void) {
    static char busy;
    if (__atomic_test_and_set(&busy, __ATOMIC_ACQUIRE)) return;   /* (one table at a time) */
    cloth_cnt_flush();   /* (this thread's own; the others' come with their next 4096) */
    static long t[CLOTH_CNT_FN][CLOTH_CNT_SITES];
    for (int f = 0; f < CLOTH_CNT_FN; f++)
        for (int s = 0; s < CLOTH_CNT_SITES; s++) t[f][s] = __atomic_load_n(&cloth_cnt_total[f][s], __ATOMIC_RELAXED);
    char line[1000];
    for (int f = 0; f < 2; f++) {
        const long *c = t[f];
        hos_log("oot: cloth counts %s: calls %ld (mode 0 %ld, mode 1 %ld, mode 2 %ld, other %ld)", cloth_cnt_name[f],
                c[1000] + c[1001] + c[1002] + c[1003], c[1000], c[1001], c[1002], c[1003]);
        for (int m = 0; m < 3; m++) {
            const long *s = c + 256 * m;
            if (!s[0] && !s[2]) continue;
            int at = snprintf(line, sizeof line, "oot: cloth counts %s mode %d: records %ld, no contact %ld (%.1f %%), a contact %ld; "
                              "tail particles %ld", cloth_cnt_name[f], m, s[0], s[0] - s[1],
                              s[0] ? 100.0 * (double)(s[0] - s[1]) / (double)s[0] : 0.0, s[1], s[2]);
            for (int g = 0; g < 4; g++) {
                long sum = 0;
                for (int k = 0; k < 16; k++) sum += s[64 + 16 * g + k];
                at += snprintf(line + at, sizeof line - (size_t)at, "; group %d: %ld with a contact, lanes", g, sum);
                for (int k = 0; k < 16 && at < (int)sizeof line - 40; k++)   /* (mask k + 1: bit i = lane i in contact) */
                    if (s[64 + 16 * g + k]) at += snprintf(line + at, sizeof line - (size_t)at, " %x:%ld", k + 1, s[64 + 16 * g + k]);
                if (g == 1) {   /* (two lines a mode) */
                    hos_log("%s", line);
                    at = snprintf(line, sizeof line, "oot: cloth counts %s mode %d (more)", cloth_cnt_name[f], m);
                }
            }
            hos_log("%s", line);
        }
    }
    /* Object Space Deform: its loops by iterations */
    const long *c = t[2];
    long all = 0;
    static int order[768];
    int no = 0;
    for (int s = 0; s < 768; s++)
        if (c[s]) order[no++] = s, all += c[s];
    for (int i = 1; i < no; i++)
        for (int j = i; j > 0 && c[order[j - 1]] < c[order[j]]; j--) {
            const int x = order[j - 1];
            order[j - 1] = order[j], order[j] = x;
        }
    int at = snprintf(line, sizeof line, "oot: cloth counts %s: calls %ld, loop iterations %ld; by loop head", cloth_cnt_name[2],
                      c[1000], all);
    for (int i = 0; i < no; i++) {
        char item[80];
        const int m = snprintf(item, sizeof item, "%s %08x %ld (%.1f %%)", i ? "," : ":", __atomic_load_n(&cloth_cnt_addr[2][order[i]], __ATOMIC_RELAXED), c[order[i]],
                               100.0 * (double)c[order[i]] / (double)(all ? all : 1));
        if (at + m >= (int)sizeof line - 2) {
            hos_log("%s", line);
            at = snprintf(line, sizeof line, "oot: cloth counts %s (more)", cloth_cnt_name[2]);
        }
        memcpy(line + at, item, (size_t)m + 1), at += m;
    }
    hos_log("%s", line);
    __atomic_clear(&busy, __ATOMIC_RELEASE);
}
