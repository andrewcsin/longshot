/* (longshot) A confined game Windows could not load: what the first process makes of it, as plain C with no system call
   (host/sandbox_diag_windows.c watches the process and fills this; host/sandbox_windows.c decides with it; the page
   docs/dev/reference/sandbox.md#windows). tests/test_sandbox_windows.py builds this header alone on the host.

   The confined game that ended with one of the loader's statuses before any client of it reached the broker never ran: a
   DLL it starts with did not load. The first process then starts it again twice at most as a probe, which ends at main's
   first line, watched as its debugger: once as it was, and, if that fails too, with Windows' legacy extension points
   off (AppInit_DLLs, window hooks, Winsock providers, old input methods: other programs' DLLs put into every process).
   A start that loaded as a probe is made for real, still confined; none that fails is followed by an unconfined one. */
#pragma once
#include <stdarg.h>
#include "sandbox_win_plan.h"

/* what a probe ends with at main's first line (hos_sandbox_probe): every DLL it starts with initialised */
#define SBXW_PROBE_EXIT 71u

/* the loader's failures, in words: NULL for any other ending */
static inline const char *sbxw_loader_status(uint32_t code) {
    switch (code) {
    case 0xC0000142u: return "a DLL's initialisation failed";
    case 0xC0000135u: return "a DLL was not found";
    case 0xC0000139u: return "a DLL lacks a function the game needs";
    case 0xC0000022u: return "access was denied";
    case 0xC000007Bu: return "a DLL is not of this PC's kind";
    case 0xC0000428u: return "Windows refused a DLL's signature";
    default: return NULL;
    }
}
/* Whether the confined game never ran: it ended with one of those and no client of it reached the broker (its first
   instructions connect) */
static inline int sbxw_never_ran(uint32_t exit_code, int reached_broker) {
    return !reached_broker && sbxw_loader_status(exit_code) != NULL;
}
enum { SBXW_RETRY_NONE = 0, SBXW_RETRY_AS_WAS = 1, SBXW_RETRY_NO_EXTENSIONS = 2 };
/* What is started for real after the probes: whether the one as it was reached main, and the one without extension
   points (not run when the first did) */
static inline int sbxw_retry(int as_was_reached, int no_extensions_reached) {
    return as_was_reached ? SBXW_RETRY_AS_WAS : no_extensions_reached ? SBXW_RETRY_NO_EXTENSIONS : SBXW_RETRY_NONE;
}

enum { SBXW_FROM_WINDOWS = 0, SBXW_FROM_GAME = 1, SBXW_FROM_OTHER = 2 };
static inline int sbxw_origin(const char *path, const char *windows_dir, const char *game_dir) {
    char p[SBXW_PATH_MAX], d[SBXW_PATH_MAX];
    if (!sbxw_path_norm(path, p, sizeof p)) return SBXW_FROM_OTHER;
    if (windows_dir && sbxw_path_norm(windows_dir, d, sizeof d) && sbxw_under(p, d)) return SBXW_FROM_WINDOWS;
    if (game_dir && sbxw_path_norm(game_dir, d, sizeof d) && sbxw_under(p, d)) return SBXW_FROM_GAME;
    return SBXW_FROM_OTHER;
}

/* ---- what a watched start did ---- */
#define SBXW_DIAG_MODULES 256
#define SBXW_DIAG_OPEN 32          /* (initialisations one inside another) */
#define SBXW_DIAG_EXCEPTIONS 16
#define SBXW_DIAG_LINE 320
#define SBXW_DIAG_ERRORS 32        /* (the loader's lines that say what failed: the first ones) */
#define SBXW_DIAG_LAST 48          /* (its newest lines of any kind) */
#define SBXW_DIAG_REPORT (128u << 10)
typedef struct {
    struct { uint64_t base, entry; uint32_t size; char path[SBXW_PATH_MAX]; } m[SBXW_DIAG_MODULES];
    int n;
    int open[SBXW_DIAG_OPEN], nopen;   /* (modules whose initialisation was entered and has not returned) */
    int failed;                        /* the first module whose initialisation returned FALSE, -1 none */
    struct { uint32_t code; uint64_t at; int module, first_chance; } ex[SBXW_DIAG_EXCEPTIONS];
    int nex;
    char errors[SBXW_DIAG_ERRORS][SBXW_DIAG_LINE], last[SBXW_DIAG_LAST][SBXW_DIAG_LINE];
    int nerrors;
    unsigned long nlast;
    uint32_t exit_code;
    int exited, timed_out;
} SbxwDiag;

static inline void sbxw_diag_init(SbxwDiag *d) {
    memset(d, 0, sizeof *d);
    d->failed = -1;
}
/* a module mapped (entry 0: it has no initialisation): its index, -1 when the list is full */
static inline int sbxw_diag_module(SbxwDiag *d, uint64_t base, uint32_t size, uint64_t entry, const char *path) {
    if (d->n >= SBXW_DIAG_MODULES) return -1;
    d->m[d->n].base = base, d->m[d->n].size = size, d->m[d->n].entry = entry;
    snprintf(d->m[d->n].path, SBXW_PATH_MAX, "%s", path);
    return d->n++;
}
/* the module an address is in, -1 none (the newest, where one was mapped where another had been) */
static inline int sbxw_diag_at(const SbxwDiag *d, uint64_t at) {
    for (int i = d->n - 1; i >= 0; i--)
        if (at >= d->m[i].base && at - d->m[i].base < d->m[i].size) return i;
    return -1;
}
static inline void sbxw_diag_entered(SbxwDiag *d, int i) {
    if (i >= 0 && d->nopen < SBXW_DIAG_OPEN) d->open[d->nopen++] = i;
}
static inline void sbxw_diag_returned(SbxwDiag *d, int i, int ok) {
    for (int k = d->nopen - 1; k >= 0; k--)
        if (d->open[k] == i) {
            for (; k + 1 < d->nopen; k++) d->open[k] = d->open[k + 1];
            d->nopen--;
            break;
        }
    if (!ok && d->failed < 0) d->failed = i;
}
/* an exception the process raised: the first ones are kept */
static inline void sbxw_diag_exception(SbxwDiag *d, uint32_t code, uint64_t at, int first_chance) {
    if (d->nex >= SBXW_DIAG_EXCEPTIONS) return;
    d->ex[d->nex].code = code, d->ex[d->nex].at = at, d->ex[d->nex].first_chance = first_chance;
    d->ex[d->nex++].module = sbxw_diag_at(d, at);
}
/* a debug string of the process's (the loader's snaps among them), kept as one line */
static inline void sbxw_diag_snap(SbxwDiag *d, const char *text) {
    char line[SBXW_DIAG_LINE];
    size_t k = 0;
    for (; *text && k + 1 < sizeof line; text++)
        if ((unsigned char)*text >= 0x20) line[k++] = *text;
    line[k] = 0;
    if (!k) return;
    if (d->nerrors < SBXW_DIAG_ERRORS && (strstr(line, "ERROR") || strstr(line, "fail") || strstr(line, "Fail")))
        memcpy(d->errors[d->nerrors++], line, k + 1);
    memcpy(d->last[d->nlast++ % SBXW_DIAG_LAST], line, k + 1);
}
static inline int sbxw_diag_reached(const SbxwDiag *d) { return d->exited && d->exit_code == SBXW_PROBE_EXIT; }

/* printf at the end of out (cap bytes, *n used), cut to fit */
static inline void sbxw_append(char *out, size_t cap, size_t *n, const char *fmt, ...) {
    if (*n + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int w = vsnprintf(out + *n, cap - *n, fmt, ap);
    va_end(ap);
    if (w > 0) *n = (size_t)w < cap - *n ? *n + (size_t)w : cap - 1;
}
static inline const char *sbxw_basename(const char *path) {
    const char *slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}
/* The watched start in words into out: its verdict first (the DLL to look at, and whose it is), then the exceptions, the
   loader's lines and every module mapped */
static inline void sbxw_diag_report(const SbxwDiag *d, const char *windows_dir, const char *game_dir, char *out, size_t cap) {
    static const char *const whose[] = {"Windows'", "the game folder's", "another program's"};
    size_t n = 0;
    if (!cap) return;
    out[0] = 0;
    const int bad = d->failed >= 0 ? d->failed : d->nopen ? d->open[d->nopen - 1] : -1;
    if (sbxw_diag_reached(d)) {
        sbxw_append(out, cap, &n, "it reached the game's main: every DLL it starts with initialised\n");
    } else if (bad >= 0) {
        sbxw_append(out, cap, &n, "%s (%s) %s\n", d->m[bad].path, whose[sbxw_origin(d->m[bad].path, windows_dir, game_dir)],
                    d->failed >= 0 ? "failed to initialise (its DllMain returned FALSE)" : "did not come back from its initialisation");
    } else {
        sbxw_append(out, cap, &n, "no DLL was seen to fail its initialisation (the last one mapped: %s)\n",
                    d->n ? d->m[d->n - 1].path : "none");
    }
    if (d->timed_out) sbxw_append(out, cap, &n, "it had not ended in time, and was stopped\n");
    else if (d->exited && !sbxw_diag_reached(d))
        sbxw_append(out, cap, &n, "it ended with 0x%08lx (%s)\n", (unsigned long)d->exit_code,
                    sbxw_loader_status(d->exit_code) ? sbxw_loader_status(d->exit_code) : "not one of the loader's");
    for (int i = 0; i < d->nex; i++) {
        const int m = d->ex[i].module;
        sbxw_append(out, cap, &n, "exception 0x%08lx at %s+0x%llx%s\n", (unsigned long)d->ex[i].code,
                    m >= 0 ? sbxw_basename(d->m[m].path) : "?",
                    (unsigned long long)(m >= 0 ? d->ex[i].at - d->m[m].base : d->ex[i].at),
                    d->ex[i].first_chance ? "" : " (not handled)");
    }
    for (int i = 0; i < d->nerrors; i++) sbxw_append(out, cap, &n, "loader: %s\n", d->errors[i]);
    for (unsigned long i = d->nlast > SBXW_DIAG_LAST ? d->nlast - SBXW_DIAG_LAST : 0; i < d->nlast; i++)
        sbxw_append(out, cap, &n, "last: %s\n", d->last[i % SBXW_DIAG_LAST]);
    for (int i = 0; i < d->n; i++)
        sbxw_append(out, cap, &n, "loaded %s%s\n", d->m[i].path,
                    sbxw_origin(d->m[i].path, windows_dir, game_dir) == SBXW_FROM_OTHER ? "  [another program's]" : "");
}
