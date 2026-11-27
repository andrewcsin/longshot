/* Generic local achievements runtime (game/achievements.h): thread-safe state, toast ring buffer, and atomic JSON
   persistence. Compiled with -DACHIEVEMENTS_STANDALONE by tests/test_achievements.py. */
#if defined(ACHIEVEMENTS_STANDALONE) && !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif
#include "achievements.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef ACHIEVEMENTS_STANDALONE
#define ach_log(...) ((void)0)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#else
#include "game_host.h"
#include <windows.h>
#define ach_log(...) hos_log(__VA_ARGS__)
#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif
#endif

#if defined(_WIN32) || !defined(ACHIEVEMENTS_STANDALONE)
static SRWLOCK ach_lock = SRWLOCK_INIT;
#define ACH_LOCK_W() AcquireSRWLockExclusive(&ach_lock)
#define ACH_UNLOCK_W() ReleaseSRWLockExclusive(&ach_lock)
#define ACH_LOCK_R() AcquireSRWLockShared(&ach_lock)
#define ACH_UNLOCK_R() ReleaseSRWLockShared(&ach_lock)
#else
static pthread_rwlock_t ach_lock = PTHREAD_RWLOCK_INITIALIZER;
#define ACH_LOCK_W() pthread_rwlock_wrlock(&ach_lock)
#define ACH_UNLOCK_W() pthread_rwlock_unlock(&ach_lock)
#define ACH_LOCK_R() pthread_rwlock_rdlock(&ach_lock)
#define ACH_UNLOCK_R() pthread_rwlock_unlock(&ach_lock)
#endif

enum { ACH_MAX = 128, ACH_TOAST_CAP = 16, ACH_PATH_CAP = 1024 };

typedef struct {
    int unlocked;
    int64_t unlocked_at;
    int progress;
} AchState;

static const AchievementDef *ach_defs;
static int ach_count;
static AchState ach_state[ACH_MAX];
static int ach_paused_reason;
static char ach_path[ACH_PATH_CAP];

static GameAchievementToast ach_toasts[ACH_TOAST_CAP];
static int ach_toast_head, ach_toast_tail, ach_toast_count;

static int find_idx(const char *id) {
    if (!id) return -1;
    for (int i = 0; i < ach_count; i++)
        if (!strcmp(ach_defs[i].id, id)) return i;
    return -1;
}

static void enqueue_toast(const AchievementDef *d) {
    if (ach_toast_count == ACH_TOAST_CAP) {
        ach_toast_head = (ach_toast_head + 1) % ACH_TOAST_CAP;
        ach_toast_count--;
    }
    GameAchievementToast *t = &ach_toasts[ach_toast_tail];
    memset(t, 0, sizeof *t);
    snprintf(t->id, sizeof t->id, "%s", d->id);
    snprintf(t->title, sizeof t->title, "%s", d->title);
    snprintf(t->description, sizeof t->description, "%s", d->description);
    t->points = d->points;
    t->category = d->category;
    ach_toast_tail = (ach_toast_tail + 1) % ACH_TOAST_CAP;
    ach_toast_count++;
}

static int atomic_write_file(const char *path, const char *data, size_t len) {
    if (!path || !path[0]) return 0;
    char tmp[ACH_PATH_CAP + 16];
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) return 0;
    {   /* ensure parent directory exists */
        char dir[ACH_PATH_CAP];
        if (snprintf(dir, sizeof dir, "%s", path) < (int)sizeof dir) {
            for (char *s = dir + strlen(dir); s > dir; s--) {
                if (s[-1] == '/' || s[-1] == '\\') {
                    s[-1] = 0;
#if defined(_WIN32) || !defined(ACHIEVEMENTS_STANDALONE)
                    CreateDirectoryA(dir, NULL);
#else
                    mkdir(dir, 0755);
#endif
                    break;
                }
            }
        }
    }
    FILE *f = fopen(tmp, "wb");
    if (!f) return 0;
    const int wrote = (len == 0 || fwrite(data, 1, len, f) == len) && fflush(f) == 0;
    if (fclose(f) != 0 || !wrote) {
        remove(tmp);
        return 0;
    }
#if defined(_WIN32) || !defined(ACHIEVEMENTS_STANDALONE)
    if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp);
        return 0;
    }
#else
    if (rename(tmp, path) != 0) {
        remove(tmp);
        return 0;
    }
#endif
    return 1;
}

static int save_locked(const char *path) {
    if (!path || !path[0]) return 0;
    /* Format into memory first so atomic_write_file writes whole buffer cleanly. */
    char *buf = (char *)malloc(32768);
    if (!buf) return 0;
    size_t cap = 32768, o = 0;
    int ok = 1;
    o += (size_t)snprintf(buf + o, cap - o, "{\n  \"version\": 1,\n  \"unlocked\": {\n");
    int first = 1;
    for (int i = 0; i < ach_count && o + 256 < cap; i++) {
        if (!ach_state[i].unlocked) continue;
        o += (size_t)snprintf(buf + o, cap - o, "%s    \"%s\": { \"at\": %lld }", first ? "" : ",\n", ach_defs[i].id,
                              (long long)ach_state[i].unlocked_at);
        first = 0;
    }
    o += (size_t)snprintf(buf + o, cap - o, "\n  },\n  \"progress\": {\n");
    first = 1;
    for (int i = 0; i < ach_count && o + 256 < cap; i++) {
        if (ach_state[i].unlocked || ach_state[i].progress <= 0) continue;
        o += (size_t)snprintf(buf + o, cap - o, "%s    \"%s\": %d", first ? "" : ",\n", ach_defs[i].id, ach_state[i].progress);
        first = 0;
    }
    o += (size_t)snprintf(buf + o, cap - o, "\n  }\n}\n");
    ok = o < cap - 1 && atomic_write_file(path, buf, o);
    free(buf);
    return ok;
}

/* ---- minimal bounds-checked JSON reader ---- */
typedef struct { const char *p, *end; } JCursor;

static void j_ws(JCursor *c) {
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) c->p++;
}
static int j_ch(JCursor *c, char ch) {
    j_ws(c);
    if (c->p < c->end && *c->p == ch) { c->p++; return 1; }
    return 0;
}
static int j_str(JCursor *c, char *out, size_t cap) {
    j_ws(c);
    if (c->p >= c->end || *c->p != '"') return 0;
    c->p++;
    size_t n = 0;
    while (c->p < c->end && *c->p != '"') {
        unsigned char ch = (unsigned char)*c->p++;
        if (ch == '\\' && c->p < c->end) ch = (unsigned char)*c->p++;
        if (n + 1 < cap) out[n++] = (char)ch;
    }
    if (c->p >= c->end || *c->p != '"') return 0;
    c->p++;
    if (cap) out[n] = 0;
    return 1;
}
static int j_i64(JCursor *c, int64_t *out) {
    j_ws(c);
    if (c->p >= c->end || (!isdigit((unsigned char)*c->p) && *c->p != '-')) return 0;
    char *endp = NULL;
    const long long v = strtoll(c->p, &endp, 10);
    if (endp == c->p || endp > c->end) return 0;
    c->p = endp;
    *out = (int64_t)v;
    return 1;
}
static int j_skip(JCursor *c) {
    j_ws(c);
    if (c->p >= c->end) return 0;
    if (*c->p == '"') { char tmp[8]; return j_str(c, tmp, sizeof tmp); }
    if (*c->p == '{' || *c->p == '[') {
        const char close = *c->p == '{' ? '}' : ']';
        c->p++;
        if (j_ch(c, close)) return 1;
        for (;;) {
            if (close == '}') {
                char k[8];
                if (!j_str(c, k, sizeof k) || !j_ch(c, ':')) return 0;
            }
            if (!j_skip(c)) return 0;
            if (j_ch(c, ',')) continue;
            return j_ch(c, close);
        }
    }
    while (c->p < c->end && *c->p != ',' && *c->p != '}' && *c->p != ']' && !isspace((unsigned char)*c->p)) c->p++;
    return 1;
}

static void parse_json(const char *txt, size_t n) {
    JCursor cur = {txt, txt + n}, *c = &cur;
    if (!j_ch(c, '{')) return;
    while (!j_ch(c, '}')) {
        char sec[32];
        if (!j_str(c, sec, sizeof sec) || !j_ch(c, ':')) return;
        if (!strcmp(sec, "unlocked") && j_ch(c, '{')) {
            while (!j_ch(c, '}')) {
                char id[64];
                if (!j_str(c, id, sizeof id) || !j_ch(c, ':') || !j_ch(c, '{')) return;
                int64_t at = 0;
                while (!j_ch(c, '}')) {
                    char field[32];
                    if (!j_str(c, field, sizeof field) || !j_ch(c, ':')) return;
                    if (!strcmp(field, "at")) { if (!j_i64(c, &at)) return; }
                    else if (!j_skip(c)) return;
                    if (!j_ch(c, ',') && (j_ws(c), c->p >= c->end || *c->p != '}')) return;
                }
                const int idx = find_idx(id);
                if (idx >= 0) {
                    ach_state[idx].unlocked = 1;
                    ach_state[idx].unlocked_at = at;
                    ach_state[idx].progress = ach_defs[idx].target > 0 ? ach_defs[idx].target : 1;
                }
                if (!j_ch(c, ',') && (j_ws(c), c->p >= c->end || *c->p != '}')) return;
            }
        } else if (!strcmp(sec, "progress") && j_ch(c, '{')) {
            while (!j_ch(c, '}')) {
                char id[64];
                int64_t val = 0;
                if (!j_str(c, id, sizeof id) || !j_ch(c, ':') || !j_i64(c, &val)) return;
                const int idx = find_idx(id);
                if (idx >= 0 && !ach_state[idx].unlocked && val > 0) {
                    const int tgt = ach_defs[idx].target > 0 ? ach_defs[idx].target : 1;
                    const int clamped = val >= tgt ? tgt - 1 : (int)val;
                    if (clamped > ach_state[idx].progress) ach_state[idx].progress = clamped;
                }
                if (!j_ch(c, ',') && (j_ws(c), c->p >= c->end || *c->p != '}')) return;
            }
        } else {
            if (!j_skip(c)) return;
        }
        if (!j_ch(c, ',') && (j_ws(c), c->p >= c->end || *c->p != '}')) return;
    }
}

void achievements_register(const AchievementDef *defs, int count) {
    ACH_LOCK_W();
    ach_defs = defs;
    ach_count = count > ACH_MAX ? ACH_MAX : (count < 0 ? 0 : count);
    memset(ach_state, 0, sizeof ach_state);
    ACH_UNLOCK_W();
}

void achievements_set_path(const char *path) {
    ACH_LOCK_W();
    snprintf(ach_path, sizeof ach_path, "%s", path ? path : "");
    ACH_UNLOCK_W();
}

void achievements_load(const char *path) {
    ACH_LOCK_W();
    snprintf(ach_path, sizeof ach_path, "%s", path ? path : "");
    if (!ach_path[0]) { ACH_UNLOCK_W(); return; }
    FILE *f = fopen(ach_path, "rb");
    if (!f) { ACH_UNLOCK_W(); return; }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz > 0 && sz < (1 << 20)) {
        char *buf = (char *)malloc((size_t)sz + 1);
        if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz) {
            buf[sz] = 0;
            parse_json(buf, (size_t)sz);
        }
        free(buf);
    }
    fclose(f);
    ACH_UNLOCK_W();
}

int achievements_save(const char *path) {
    ACH_LOCK_R();
    const char *target = path && path[0] ? path : ach_path;
    const int ok = save_locked(target);
    ACH_UNLOCK_R();
    return ok;
}

void achievements_set_paused(int reason) {
    ACH_LOCK_W();
    ach_paused_reason = reason;
    ACH_UNLOCK_W();
}

int achievements_paused_reason(void) {
    ACH_LOCK_R();
    const int r = ach_paused_reason;
    ACH_UNLOCK_R();
    return r;
}

int achievements_is_unlocked(const char *id) {
    ACH_LOCK_R();
    const int i = find_idx(id);
    const int u = i >= 0 ? ach_state[i].unlocked : 0;
    ACH_UNLOCK_R();
    return u;
}

int achievements_unlock(const char *id) {
    ACH_LOCK_W();
    if (ach_paused_reason != GAME_ACH_ACTIVE) { ACH_UNLOCK_W(); return 0; }
    const int i = find_idx(id);
    if (i < 0 || ach_state[i].unlocked) { ACH_UNLOCK_W(); return 0; }
    ach_state[i].unlocked = 1;
    ach_state[i].unlocked_at = (int64_t)time(NULL);
    ach_state[i].progress = ach_defs[i].target > 0 ? ach_defs[i].target : 1;
    enqueue_toast(&ach_defs[i]);
    ach_log("achievements: unlocked %s (%s, %d pts)", ach_defs[i].id, ach_defs[i].title, ach_defs[i].points);
    if (ach_path[0]) save_locked(ach_path);
    ACH_UNLOCK_W();
    return 1;
}

int achievements_set_progress(const char *id, int value) {
    ACH_LOCK_W();
    if (ach_paused_reason != GAME_ACH_ACTIVE) { ACH_UNLOCK_W(); return 0; }
    const int i = find_idx(id);
    if (i < 0 || ach_state[i].unlocked || value <= 0) { ACH_UNLOCK_W(); return 0; }
    const int target = ach_defs[i].target > 0 ? ach_defs[i].target : 1;
    const int clamped = value > target ? target : value;
    if (clamped <= ach_state[i].progress) { ACH_UNLOCK_W(); return 0; }
    ach_state[i].progress = clamped;
    int unlocked_now = 0;
    if (clamped >= target) {
        ach_state[i].unlocked = 1;
        ach_state[i].unlocked_at = (int64_t)time(NULL);
        enqueue_toast(&ach_defs[i]);
        ach_log("achievements: unlocked %s (%s, %d pts)", ach_defs[i].id, ach_defs[i].title, ach_defs[i].points);
        unlocked_now = 1;
    }
    if (ach_path[0]) save_locked(ach_path);
    ACH_UNLOCK_W();
    return unlocked_now;
}

void achievements_reset_state(void) {
    ACH_LOCK_W();
    memset(ach_state, 0, sizeof ach_state);
    ach_paused_reason = GAME_ACH_ACTIVE;
    ach_toast_head = ach_toast_tail = ach_toast_count = 0;
    ACH_UNLOCK_W();
}

int achievements_clear_and_save(void) {
    ACH_LOCK_W();
    memset(ach_state, 0, sizeof ach_state);
    ach_toast_head = ach_toast_tail = ach_toast_count = 0;
    ach_log("achievements: reset all progress");
    const int ok = ach_path[0] ? save_locked(ach_path) : 1;
    ACH_UNLOCK_W();
    return ok;
}

int game_achievements_summary(int *unlocked, int *total, int *points_earned, int *points_total, int *paused_reason) {
    ACH_LOCK_R();
    int u = 0, pe = 0, pt = 0;
    for (int i = 0; i < ach_count; i++) {
        pt += ach_defs[i].points;
        if (ach_state[i].unlocked) {
            u++;
            pe += ach_defs[i].points;
        }
    }
    if (unlocked) *unlocked = u;
    if (total) *total = ach_count;
    if (points_earned) *points_earned = pe;
    if (points_total) *points_total = pt;
    if (paused_reason) *paused_reason = ach_paused_reason;
    const int ok = ach_count > 0;
    ACH_UNLOCK_R();
    return ok;
}

int game_achievements_info(int index, GameAchievementInfo *out) {
    if (!out) return 0;
    ACH_LOCK_R();
    if (index < 0 || index >= ach_count) { ACH_UNLOCK_R(); return 0; }
    const AchievementDef *d = &ach_defs[index];
    const AchState *s = &ach_state[index];
    out->id = d->id;
    out->title = d->title;
    out->description = d->description;
    out->category = d->category;
    out->points = d->points;
    out->hidden = d->hidden;
    out->unlocked = s->unlocked;
    out->unlocked_at = s->unlocked_at;
    out->progress = s->unlocked ? (d->target > 0 ? d->target : 1) : s->progress;
    out->target = d->target > 0 ? d->target : 1;
    ACH_UNLOCK_R();
    return 1;
}

int game_achievements_poll_toast(GameAchievementToast *out) {
    if (!out) return 0;
    ACH_LOCK_W();
    if (!ach_toast_count) { ACH_UNLOCK_W(); return 0; }
    *out = ach_toasts[ach_toast_head];
    ach_toast_head = (ach_toast_head + 1) % ACH_TOAST_CAP;
    ach_toast_count--;
    ACH_UNLOCK_W();
    return 1;
}
