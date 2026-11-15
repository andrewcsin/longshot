// Co-op's dense pose trace (coop_pose_trace.h): the bounded binary file the coop-play runner's jank detector reads.
#include "coop_pose_trace.h"

#include <ctype.h>
#include <string.h>
#include <time.h>

enum {
    STAT_SIZE = 1 + 32,
    TRUNC_SIZE = 1 + 8,
    CLOSE_RESERVE = STAT_SIZE + TRUNC_SIZE,   // room kept for the records that end a trace that reaches its bound
    MIN_BOUND = 256,
    REC_MAX = 128,
};

static int word_is(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return !*a && !*b;
}

void coop_pose_trace_arm(CoopPoseTrace *t, const char *value, uint64_t max_bytes) {
    __atomic_store_n(&t->armed, 0, __ATOMIC_RELAXED);
    if (!value || !*value) return;
    static const char *const off[] = {"0", "off", "false", "no"}, *const on[] = {"1", "on", "true", "yes"};
    for (unsigned i = 0; i < sizeof off / sizeof off[0]; i++)
        if (word_is(value, off[i])) return;
    for (unsigned i = 0; i < sizeof on / sizeof on[0]; i++)
        if (word_is(value, on[i])) {
            value = COOP_POSE_TRACE_DEFAULT_FILE;
            break;
        }
    if (strlen(value) >= sizeof t->path) return;
    memcpy(t->path, value, strlen(value) + 1);
    t->max_bytes = !max_bytes ? COOP_POSE_TRACE_MAX_BYTES : max_bytes < MIN_BOUND ? MIN_BOUND : max_bytes;
    __atomic_store_n(&t->armed, 1, __ATOMIC_RELAXED);
}

/* ---- little-endian fields */

static uint8_t *u8(uint8_t *p, unsigned v) { return *p++ = (uint8_t)v, p; }
static uint8_t *u16(uint8_t *p, unsigned v) { return u8(u8(p, v & 0xffu), v >> 8 & 0xffu); }
static uint8_t *u32(uint8_t *p, uint32_t v) { return u16(u16(p, v & 0xffffu), v >> 16); }
static uint8_t *u64(uint8_t *p, uint64_t v) { return u32(u32(p, (uint32_t)v), (uint32_t)(v >> 32)); }
static uint8_t *f32(uint8_t *p, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    return u32(p, bits);
}

/* ---- the file */

static void stop(CoopPoseTrace *t, int why) {
    if (t->f) fclose(t->f);
    t->f = NULL, t->state = 2, t->stop = why;
    __atomic_store_n(&t->armed, 0, __ATOMIC_RELAXED);
}

static int write_out(CoopPoseTrace *t) {
    if (t->used && fwrite(t->buf, 1, t->used, t->f) != t->used) return stop(t, COOP_POSE_TRACE_WRITE_FAILED), 0;
    t->written += t->used, t->used = 0;
    return 1;
}

/* n bytes of record into the buffer. The records that end the file are always kept room for. */
static int emit(CoopPoseTrace *t, const uint8_t *rec, size_t n, int data) {
    if (t->state != 1) return 0;
    if (t->written + t->used + n + CLOSE_RESERVE > t->max_bytes) return 0;
    if (t->used + n > sizeof t->buf && !write_out(t)) return 0;
    memcpy(t->buf + t->used, rec, n), t->used += n;
    t->records += data;
    return 1;
}

static void stat_record(CoopPoseTrace *t, uint64_t now_ms) {
    uint8_t rec[STAT_SIZE], *p = u8(rec, CPT_STAT);
    p = u64(p, now_ms), p = u64(p, t->records), p = u64(p, t->dropped), p = u64(p, t->written + t->used + STAT_SIZE);
    if (t->used + STAT_SIZE > sizeof t->buf && !write_out(t)) return;
    memcpy(t->buf + t->used, rec, STAT_SIZE), t->used += STAT_SIZE;
}

// The records that end the file (a STAT, and for a trace that reached its bound a TRUNC: their bytes were kept room for), then the
// file is closed and the trace is off.
static void finish(CoopPoseTrace *t, uint64_t now_ms, int why) {
    if (t->state != 1) return;
    stat_record(t, now_ms);
    if (why == COOP_POSE_TRACE_FULL && t->state == 1) {
        uint8_t rec[TRUNC_SIZE];
        u64(u8(rec, CPT_TRUNC), now_ms);
        if (t->used + TRUNC_SIZE > sizeof t->buf && !write_out(t)) return;
        memcpy(t->buf + t->used, rec, TRUNC_SIZE), t->used += TRUNC_SIZE;
    }
    if (t->state == 1 && write_out(t)) fflush(t->f);
    if (t->state == 1) stop(t, why);
}

int coop_pose_trace_begin(CoopPoseTrace *t, uint64_t now_ms) {
    if (t->state == 1) return 1;
    if (!t->armed || t->state) return 0;
    t->f = fopen(t->path, "wb");
    if (!t->f) return stop(t, COOP_POSE_TRACE_OPEN_FAILED), 0;
    uint8_t head[COOP_POSE_TRACE_HEADER], *p = head;
    memcpy(p, "CPTR", 4), p += 4;
    p = u16(p, COOP_POSE_TRACE_VERSION), p = u16(p, COOP_POSE_TRACE_HEADER);
    p = u64(p, now_ms), p = u64(p, (uint64_t)time(NULL)), p = u64(p, t->max_bytes);
    if (fwrite(head, 1, sizeof head, t->f) != sizeof head) return stop(t, COOP_POSE_TRACE_WRITE_FAILED), 0;
    t->state = 1, t->written = sizeof head, t->flushed_ms = now_ms;
    return 1;
}

void coop_pose_trace_flush(CoopPoseTrace *t, uint64_t now_ms) {
    if (t->state != 1) return;
    if (t->written + t->used + STAT_SIZE + CLOSE_RESERVE > t->max_bytes) {
        finish(t, now_ms, COOP_POSE_TRACE_FULL);
        return;
    }
    stat_record(t, now_ms);
    if (t->state == 1 && write_out(t)) fflush(t->f);
    t->flushed_ms = now_ms;
}

void coop_pose_trace_close(CoopPoseTrace *t) {
    if (t->state == 1) finish(t, t->flushed_ms, COOP_POSE_TRACE_RUNNING);
    __atomic_store_n(&t->armed, 0, __ATOMIC_RELAXED);
}

/* Every record starts here: the periodic flush, and the bound (a trace that cannot take another record ends). */
static int begin_record(CoopPoseTrace *t, uint64_t now_ms) {
    if (t->state != 1) return 0;
    if ((int64_t)(now_ms - t->flushed_ms) >= COOP_POSE_TRACE_FLUSH_MS) coop_pose_trace_flush(t, now_ms);   /* (signed: a received pose's time is before the update's) */
    return t->state == 1;
}

static void put_record(CoopPoseTrace *t, uint64_t now_ms, const uint8_t *rec, size_t n) {
    if (!emit(t, rec, n, 1) && t->state == 1) finish(t, now_ms, COOP_POSE_TRACE_FULL);
}

/* The number of a map or node name, its STR record written the first time. 0: no name. */
static unsigned name_id(CoopPoseTrace *t, uint64_t now_ms, unsigned kind, const char *text) {
    if (!text[0]) return 0;
    for (unsigned i = 0; i < t->nnames; i++)
        if (t->names[i].kind == kind && !strcmp(t->names[i].text, text)) return i + 1;
    if (t->nnames >= COOP_POSE_TRACE_NAMES) return COOP_POSE_TRACE_OTHER;
    const size_t len = strnlen(text, COOP_POS_TEXT);
    uint8_t rec[REC_MAX], *p = u8(rec, CPT_STR);
    p = u8(p, kind), p = u16(p, t->nnames + 1u), p = u8(p, (unsigned)len);
    memcpy(p, text, len), p += len;
    if (!emit(t, rec, (size_t)(p - rec), 0)) {
        if (t->state == 1) finish(t, now_ms, COOP_POSE_TRACE_FULL);
        return 0;
    }
    t->names[t->nnames].kind = (uint8_t)kind;
    memcpy(t->names[t->nnames].text, text, len), t->names[t->nnames].text[len] = 0;
    return ++t->nnames;
}

enum { KIND_MAP = 0, KIND_NODE = 1 };

void coop_pose_trace_self(CoopPoseTrace *t, uint64_t now_ms, int member, int members) {
    if (!begin_record(t, now_ms)) return;
    uint8_t rec[REC_MAX], *p = u8(rec, CPT_SELF);
    p = u64(p, now_ms), p = u8(p, (unsigned)member), p = u8(p, (unsigned)members);
    put_record(t, now_ms, rec, (size_t)(p - rec));
}

void coop_pose_trace_local(CoopPoseTrace *t, uint64_t now_ms, const CoopPos *me) {
    if (!begin_record(t, now_ms)) return;
    const unsigned map = name_id(t, now_ms, KIND_MAP, me->area), node = me->nslots ? name_id(t, now_ms, KIND_NODE, me->slot[0].node) : 0;
    if (t->state != 1) return;
    uint8_t rec[REC_MAX], *p = u8(rec, CPT_LOCAL);
    p = u64(p, now_ms), p = u32(p, ++t->seq), p = u8(p, me->flags), p = u16(p, map);
    p = f32(p, me->pos[0]), p = f32(p, me->pos[1]), p = f32(p, me->pos[2]), p = f32(p, me->yaw);
    p = u16(p, node), p = f32(p, me->nslots ? me->slot[0].frame : 0.0f);
    put_record(t, now_ms, rec, (size_t)(p - rec));
}

void coop_pose_trace_sent(CoopPoseTrace *t, uint64_t now_ms, const CoopPos *me) {
    if (!begin_record(t, now_ms)) return;
    const unsigned map = name_id(t, now_ms, KIND_MAP, me->area), node = me->nslots ? name_id(t, now_ms, KIND_NODE, me->slot[0].node) : 0;
    if (t->state != 1) return;
    uint8_t rec[REC_MAX], *p = u8(rec, CPT_SENT);
    p = u64(p, now_ms), p = u32(p, me->pseq), p = u32(p, me->t_ms), p = u8(p, me->flags), p = u16(p, map);
    p = f32(p, me->pos[0]), p = f32(p, me->pos[1]), p = f32(p, me->pos[2]), p = f32(p, me->yaw);
    p = u16(p, node), p = f32(p, me->nslots ? me->slot[0].frame : 0.0f);
    put_record(t, now_ms, rec, (size_t)(p - rec));
}

static uint8_t *slots(CoopPoseTrace *t, uint64_t now_ms, uint8_t *p, const CoopPos *at) {
    for (int i = 0; i < COOP_POS_SLOTS; i++) {
        const int have = i < at->nslots;
        p = u16(p, have ? name_id(t, now_ms, KIND_NODE, at->slot[i].node) : 0), p = f32(p, have ? at->slot[i].frame : 0.0f);
    }
    return p;
}

void coop_pose_trace_rx(CoopPoseTrace *t, uint64_t now_ms, int from, int taken, const CoopPos *q) {
    if (!begin_record(t, now_ms)) return;
    const unsigned map = name_id(t, now_ms, KIND_MAP, q->area);
    uint8_t rec[REC_MAX], *p = rec + 1;
    p = u64(p, now_ms), p = u8(p, (unsigned)from), p = u8(p, taken != 0), p = u32(p, q->pseq), p = u32(p, q->t_ms);
    p = u8(p, q->flags), p = u16(p, map);
    p = f32(p, q->pos[0]), p = f32(p, q->pos[1]), p = f32(p, q->pos[2]), p = f32(p, q->yaw);
    p = slots(t, now_ms, p, q);
    if (t->state != 1) return;
    u8(rec, CPT_RX);
    put_record(t, now_ms, rec, (size_t)(p - rec));
}

void coop_pose_trace_drawn(CoopPoseTrace *t, uint64_t now_ms, const CoopPoseDrawn *d) {
    if (!begin_record(t, now_ms)) return;
    const unsigned map = name_id(t, now_ms, KIND_MAP, d->at.area);
    uint8_t rec[REC_MAX], *p = rec + 1;
    p = u64(p, now_ms), p = u32(p, t->seq), p = u8(p, (unsigned)d->member), p = u8(p, d->held != 0);
    p = u8(p, (d->at.flags & 0x0fu) | (d->was_valid ? COOP_POSE_TRACE_WAS_VALID : 0u)), p = u8(p, d->plays), p = u16(p, map);
    p = f32(p, d->at.pos[0]), p = f32(p, d->at.pos[1]), p = f32(p, d->at.pos[2]), p = f32(p, d->at.yaw);
    for (int i = 0; i < 3; i++) p = f32(p, d->was_valid ? d->was[i] : 0.0f);
    p = slots(t, now_ms, p, &d->at);
    p = u32(p, d->info.newest_pseq), p = u32(p, d->info.newest_t_ms), p = u32(p, d->info.a_pseq), p = u32(p, d->info.b_pseq);
    p = u32(p, d->info.target_t_ms), p = u32(p, (uint32_t)d->info.offset_ms), p = f32(p, d->info.f), p = u8(p, d->info.n), p = u8(p, d->info.at);
    if (t->state != 1) return;
    u8(rec, CPT_DRAWN);
    put_record(t, now_ms, rec, (size_t)(p - rec));
}
