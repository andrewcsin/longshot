/* (longshot) The developer console's core, plain C and header only: the tokenizer, the argument checks, usage and help text,
   completion, the status names, and the room gate. It knows the command table (console_schema.h) and nothing of the game, a
   socket or a window, so the host (host/console.c) and the renderer (the console's UI) include the same code and a test
   (tests/console_registry_test.c) runs it alone. Compiles as C and as C++.

   A line:   line := ws* [ "!" ] name { ws arg } [ ws "#" anything ]      name := [a-z][a-z0-9_-]*   (case does not matter)
             arg  := word | '"' text '"'                                   (a word has no blank, quote or #)
   At most CON_MAX_LINE bytes and CON_MAX_ARGS arguments. A tab, CR or LF is a blank; any other control character and every byte
   past 0x7e is dropped. A leading "!" is the live file's marker and means nothing else: "!pos 1 2 3" and "pos 1 2 3" are one line.
   Numbers are decimal with an optional sign and exponent: nan, inf, hex and a number that overflows are refused. A name that is
   matched (maps, items, choices) ignores case and counts "-" as "_".

   What a command answers is a ConReply: a status, a text (lines separated by \n) and, for tools, a typed object (json). */
#ifndef LONGSHOT_CONSOLE_CORE_H
#define LONGSHOT_CONSOLE_CORE_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "console_schema.h"

/* ---- what a door is, what a command answers ---- */

typedef enum { CON_DOOR_UI, CON_DOOR_LIVE, CON_DOOR_BRIDGE } ConDoor;

typedef enum { CS_OK, CS_PENDING, CS_USAGE, CS_UNKNOWN, CS_REFUSED, CS_UNAVAILABLE, CS_FAILED, CS_TIMEOUT, CS_CANCELLED } ConStatus;

typedef struct ConReply {
    ConStatus status;
    char text[CON_TEXT_MAX];   /* lines separated by \n; the first is the headline (what the log line carries) */
    char json[CON_JSON_MAX];   /* an object, or "" */
} ConReply;

/* the status as the console and the log name it, and the control bridge's error code for it (docs/control.md "Errors") */
static inline const char *con_status_name(ConStatus s) {
    static const char *const names[] = {"ok", "pending", "usage", "unknown", "refused", "unavailable", "failed", "timeout", "cancelled"};
    return (unsigned)s < sizeof names / sizeof names[0] ? names[s] : "failed";
}
static inline const char *con_status_bridge_error(ConStatus s) {
    switch (s) {
    case CS_OK: case CS_PENDING: return NULL;   /* (the bridge answers ok:true) */
    case CS_USAGE: return "bad_request";
    case CS_UNKNOWN: return "unknown_cmd";
    case CS_REFUSED: return "refused";
    case CS_UNAVAILABLE: return "unavailable";
    case CS_TIMEOUT: return "timeout";
    case CS_CANCELLED: return "cancelled";
    default: return "failed";
    }
}

/* ---- a bounded text buffer ---- */

typedef struct ConBuf { char *p; size_t cap, len; int cut; } ConBuf;
static inline void con_buf_init(ConBuf *b, char *p, size_t cap) { b->p = p, b->cap = cap, b->len = 0, b->cut = 0; if (cap) p[0] = 0; }
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static inline void con_buf_addf(ConBuf *b, const char *fmt, ...) {
    va_list args;
    int n;
    if (!b->cap) { b->cut = 1; return; }
    va_start(args, fmt);
    n = vsnprintf(b->p + b->len, b->cap - b->len, fmt, args);
    va_end(args);
    if (n < 0) { b->cut = 1; return; }
    if ((size_t)n >= b->cap - b->len) { b->len = b->cap - 1; b->cut = 1; }
    else b->len += (size_t)n;
}

/* ---- names ---- */

static inline int con_lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static inline int con_norm(int c) { c = con_lower(c); return c == '-' ? '_' : c; }
static inline int con_is_digit(int c) { return c >= '0' && c <= '9'; }
static inline int con_is_blank(int c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
/* two names are the same when they differ only in case and "-" against "_" */
static inline int con_name_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (con_norm((unsigned char)*a) != con_norm((unsigned char)*b)) return 0;
    return !*a && !*b;
}
/* whether prefix starts name (the same rule) */
static inline int con_name_prefix(const char *prefix, const char *name) {
    for (; *prefix; prefix++, name++)
        if (!*name || con_norm((unsigned char)*prefix) != con_norm((unsigned char)*name)) return 0;
    return 1;
}
/* the index of word among the "|"-separated choices, or -1 */
static inline int con_choice_index(const char *choices, const char *word) {
    int index = 0;
    while (choices && *choices) {
        const char *end = strchr(choices, '|');
        size_t n = end ? (size_t)(end - choices) : strlen(choices);
        size_t i = 0;
        while (i < n && word[i] && con_norm((unsigned char)choices[i]) == con_norm((unsigned char)word[i])) i++;
        if (i == n && !word[i]) return index;
        index++;
        choices = end ? end + 1 : NULL;
    }
    return -1;
}

/* ---- the tokenizer ---- */

typedef struct ConLine {
    int bang, argc;
    char name[CON_NAME_MAX];
    const char *argv[CON_MAX_ARGS];   /* point into buf: do not copy the struct after tokenizing */
    char buf[CON_MAX_LINE + 2];
} ConLine;

enum { CT_OK, CT_EMPTY, CT_TOO_LONG, CT_TOO_MANY, CT_BAD_QUOTE, CT_BAD_NAME };

/* CT_OK with the name and arguments in o, or why not. A blank line, a lone "!" and a comment are CT_EMPTY */
static inline int con_tokenize(const char *line, ConLine *o) {
    size_t len = strlen(line), n = 0, i, k = 0;
    char *s;
    memset(o, 0, sizeof *o);
    while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) len--;
    if (len > CON_MAX_LINE) return CT_TOO_LONG;
    for (i = 0; i < len; i++) {
        int c = (unsigned char)line[i];
        if (c == '\t' || c == '\r' || c == '\n') c = ' ';
        else if (c < 0x20 || c > 0x7e) continue;
        o->buf[n++] = (char)c;
    }
    o->buf[n] = 0;
    s = o->buf;
    while (*s == ' ') s++;
    if (*s == '!') o->bang = 1, s++;
    if (!*s || *s == '#') return CT_EMPTY;
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z'))) return CT_BAD_NAME;
    while ((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || con_is_digit(*s) || *s == '_' || *s == '-') {
        if (k + 1 >= CON_NAME_MAX) return CT_BAD_NAME;
        o->name[k++] = (char)con_lower((unsigned char)*s++);
    }
    if (*s && *s != ' ' && *s != '#') return CT_BAD_NAME;
    for (;;) {
        while (*s == ' ') s++;
        if (!*s || *s == '#') break;
        if (o->argc == CON_MAX_ARGS) return CT_TOO_MANY;
        if (*s == '"') {
            char *end = strchr(s + 1, '"');
            if (!end) return CT_BAD_QUOTE;
            *end = 0;
            o->argv[o->argc++] = s + 1;
            s = end + 1;
            if (*s && *s != ' ' && *s != '#') return CT_BAD_QUOTE;
        } else {
            o->argv[o->argc++] = s;
            while (*s && *s != ' ' && *s != '"' && *s != '#') s++;
            if (*s == '"') return CT_BAD_QUOTE;
            if (*s == ' ') *s++ = 0;
            else if (*s == '#') { *s = 0; break; }
        }
    }
    return CT_OK;
}

static inline const char *con_tokenize_error(int t) {
    switch (t) {
    case CT_EMPTY: return "empty line";
    case CT_TOO_LONG: return "the line is longer than 255 bytes";
    case CT_TOO_MANY: return "more than 16 arguments";
    case CT_BAD_QUOTE: return "a quote is not closed (or a quote sits inside a word)";
    default: return "not a command name (a letter, then letters, digits, - and _)";
    }
}

/* ---- numbers ---- */

/* [+-]digits[.digits][e[+-]digits] or [+-].digits...: a finite number, else 0 (hex, nan, inf, text stuck to it, overflow) */
static inline int con_parse_num(const char *s, double *out) {
    const char *p = s;
    int digits = 0;
    double v;
    if (*p == '+' || *p == '-') p++;
    while (con_is_digit(*p)) p++, digits++;
    if (*p == '.') {
        p++;
        while (con_is_digit(*p)) p++, digits++;
    }
    if (!digits) return 0;
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!con_is_digit(*p)) return 0;
        while (con_is_digit(*p)) p++;
    }
    if (*p) return 0;
    v = strtod(s, NULL);
    if (v - v != 0) return 0;   /* (an overflow is infinite) */
    *out = v;
    return 1;
}
/* [+-]digits, at most 18 of them */
static inline int con_parse_int(const char *s, long long *out) {
    const char *p = s;
    int digits = 0;
    if (*p == '+' || *p == '-') p++;
    while (con_is_digit(*p)) p++, digits++;
    if (!digits || digits > 18 || *p) return 0;
    *out = strtoll(s, NULL, 10);
    return 1;
}

/* ---- usage, matching and the argument checks ---- */

static inline void con_usage(const ConCommand *r, char *out, size_t cap) {
    ConBuf b;
    int i;
    con_buf_init(&b, out, cap);
    con_buf_addf(&b, "%s", r->name);
    for (i = 0; i < r->nargs; i++) {
        const ConArg *a = &r->args[i];
        con_buf_addf(&b, a->optional ? " [%s%s]" : " %s%s", a->name, a->repeat || a->kind == CA_TEXT_REST ? "..." : "");
    }
}

/* what a line's words came to, per word: the argument each is, its number or whole number, and the choice's index */
typedef struct ConParsed {
    int row, argc;
    int arg[CON_MAX_ARGS];
    double num[CON_MAX_ARGS];
    long long ival[CON_MAX_ARGS];
    int choice[CON_MAX_ARGS];
} ConParsed;

static inline void con_clip(char *dst, size_t cap, const char *word) {   /* a word as an error shows it: at most 24 bytes */
    size_t n = strlen(word);
    if (n > 24) n = 24;
    if (n >= cap) n = cap - 1;
    memcpy(dst, word, n);
    dst[n] = 0;
}

/* -1 when the line's words satisfy the row (p filled), else the index of the word at fault (argc: one is missing) and, in why,
   what is wrong with it */
static inline int con_check(const ConCommand *r, const ConLine *l, ConParsed *p, char *why, size_t cap) {
    int ai = 0, used = 0, k, j;
    char shown[32];
    memset(p, 0, sizeof *p);
    p->argc = l->argc;
    for (k = 0; k < l->argc; k++) {
        const ConArg *a;
        const char *w = l->argv[k];
        if (ai >= r->nargs) {
            snprintf(why, cap, "too many arguments");
            return k;
        }
        a = &r->args[ai];
        p->arg[k] = ai;
        con_clip(shown, sizeof shown, w);
        if (!*w && a->kind != CA_TEXT_REST) {
            snprintf(why, cap, "%s: empty", a->name);
            return k;
        }
        if (a->kind == CA_NUM) {
            if (!con_parse_num(w, &p->num[k])) {
                snprintf(why, cap, "%s: not a finite number: %s", a->name, shown);
                return k;
            }
            if (a->lo < a->hi && (p->num[k] < a->lo || p->num[k] > a->hi)) {
                snprintf(why, cap, "%s: out of range: %s", a->name, shown);
                return k;
            }
        } else if (a->kind == CA_INT) {
            if (!con_parse_int(w, &p->ival[k])) {
                snprintf(why, cap, "%s: not a whole number: %s", a->name, shown);
                return k;
            }
            p->num[k] = (double)p->ival[k];
            if (a->lo < a->hi && (p->num[k] < a->lo || p->num[k] > a->hi)) {
                snprintf(why, cap, "%s: out of range (%.0f to %.0f): %s", a->name, a->lo, a->hi, shown);
                return k;
            }
        } else if (a->kind == CA_CHOICE) {
            p->choice[k] = con_choice_index(a->choices, w);
            if (p->choice[k] < 0) {
                snprintf(why, cap, "expected %s, not %s", a->choices, shown);
                return k;
            }
        }
        used++;
        if (a->kind != CA_TEXT_REST && !a->repeat) ai++, used = 0;
    }
    j = ai;
    if (j < r->nargs && (r->args[j].repeat || r->args[j].kind == CA_TEXT_REST) && used > 0) j++;
    for (; j < r->nargs; j++)
        if (!r->args[j].optional) {
            snprintf(why, cap, "missing argument %s", r->args[j].name);
            return l->argc;
        }
    return -1;
}

static inline int con_row_named(const ConCommand *r, const char *name) {
    return con_name_eq(r->name, name) || (r->alias && con_name_eq(r->alias, name));
}

/* how far a failed row got, for choosing which form's reason to show: a failure at a later word beats an earlier one, and a failure
   of a word beats "too many arguments" at the same place (the form that took the words and wanted none more is the less likely one) */
static inline int con_fit(int at, const char *reason) { return at * 2 + (strncmp(reason, "too many", 8) ? 1 : 0); }

/* The row a line is: its index (p filled), -1 when no row has the name, -2 when a row has but the words do not fit (why: the
   reason, then "usage: ..." for each form of the name) */
static inline int con_find(const ConCommand *rows, int n, const ConLine *l, ConParsed *p, char *why, size_t cap) {
    int i, best = -1, best_fit = -1;
    char reason[160], first[160] = "";
    ConParsed tmp;
    ConBuf b;
    for (i = 0; i < n; i++) {
        int at;
        if (!con_row_named(&rows[i], l->name)) continue;
        at = con_check(&rows[i], l, &tmp, reason, sizeof reason);
        if (at < 0) {
            *p = tmp;
            p->row = i;
            return i;
        }
        if (con_fit(at, reason) > best_fit) best = i, best_fit = con_fit(at, reason), memcpy(first, reason, sizeof first);
    }
    if (best < 0) return -1;
    con_buf_init(&b, why, cap);
    con_buf_addf(&b, "%s", first);
    for (i = 0; i < n; i++) {
        char usage[160];
        if (!con_row_named(&rows[i], l->name)) continue;
        con_usage(&rows[i], usage, sizeof usage);
        con_buf_addf(&b, "\nusage: %s", usage);
    }
    return -2;
}

/* ---- the gate: who may run what, where ---- */

enum { CON_ROOM_IN = 1, CON_ROOM_JOURNEY = 2 };   /* a co-op room; a Go to friend journey is running */

typedef struct ConEnv {
    ConDoor door;
    int debug_tools;      /* the Debug tools switch: the console door needs it, the live file and the bridge do not */
    unsigned room;        /* CON_ROOM_* */
    int room_override;    /* HOS_CONSOLE_ROOM=allow: the live file and the bridge may run world commands in a room (never the console) */
} ConEnv;

/* CS_OK, or CS_REFUSED with the reason in *why (a string that stays valid) */
static inline ConStatus con_gate(const ConCommand *c, const ConEnv *e, const char **why) {
    *why = "";
    if (e->door == CON_DOOR_UI && !e->debug_tools) {
        *why = "the console needs Debug tools: turn it on in the Insert menu's Debug tab";
        return CS_REFUSED;
    }
    if (c->cls == CON_WORLD && (e->room & CON_ROOM_IN) && !(e->room_override && e->door != CON_DOOR_UI)) {
        *why = c->room_why && *c->room_why ? c->room_why : "this changes what a co-op room shares. Leave the room (Co-op tab) first.";
        return CS_REFUSED;
    }
    if (c->journey && (e->room & CON_ROOM_JOURNEY)) {
        *why = "a Go to friend journey is running and would fight it: wait until it ends";
        return CS_REFUSED;
    }
    return CS_OK;
}

/* ---- help, the table as JSON, the hint ---- */

static inline const char *con_class_name(int cls) { return cls == CON_READ ? "read" : cls == CON_LOCAL ? "local" : "world"; }

static inline void con_json_str(ConBuf *b, const char *s) {
    con_buf_addf(b, "\"");
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') con_buf_addf(b, "\\%c", *s);
        else if ((unsigned char)*s < 0x20) con_buf_addf(b, "\\u%04x", (unsigned)*s);
        else con_buf_addf(b, "%c", *s);
    }
    con_buf_addf(b, "\"");
}

static inline const char *con_kind_name(int kind) {
    static const char *const names[] = {"num", "int", "word", "text", "choice", "map", "item", "flag", "slot"};
    return (unsigned)kind < sizeof names / sizeof names[0] ? names[kind] : "word";
}

/* the table as one JSON object: {"commands":[{"id","name","alias","summary","class","needs","journey","hidden","legacy","room_why","usage","args"}]} */
static inline size_t con_help_json(const ConCommand *rows, int n, char *out, size_t cap) {
    ConBuf b;
    int i, j;
    con_buf_init(&b, out, cap);
    con_buf_addf(&b, "{\"commands\":[");
    for (i = 0; i < n; i++) {
        const ConCommand *r = &rows[i];
        char usage[160];
        con_usage(r, usage, sizeof usage);
        con_buf_addf(&b, "%s{\"id\":", i ? "," : "");
        con_json_str(&b, r->id);
        con_buf_addf(&b, ",\"name\":");
        con_json_str(&b, r->name);
        con_buf_addf(&b, ",\"alias\":");
        if (r->alias) con_json_str(&b, r->alias); else con_buf_addf(&b, "null");
        con_buf_addf(&b, ",\"summary\":");
        con_json_str(&b, r->summary);
        con_buf_addf(&b, ",\"class\":\"%s\",\"needs\":[%s%s%s],\"journey\":%s,\"hidden\":%s,\"legacy\":", con_class_name(r->cls),
                     r->needs & CON_NEEDS_PLAY ? "\"play\"" : "", (r->needs & CON_NEEDS_PLAY) && (r->needs & CON_NEEDS_SAVE) ? "," : "",
                     r->needs & CON_NEEDS_SAVE ? "\"save\"" : "", r->journey ? "true" : "false", r->hidden ? "true" : "false");
        if (r->legacy) con_json_str(&b, r->legacy); else con_buf_addf(&b, "null");
        con_buf_addf(&b, ",\"room_why\":");
        if (r->room_why) con_json_str(&b, r->room_why); else con_buf_addf(&b, "null");
        con_buf_addf(&b, ",\"usage\":");
        con_json_str(&b, usage);
        con_buf_addf(&b, ",\"args\":[");
        for (j = 0; j < r->nargs; j++) {
            const ConArg *a = &r->args[j];
            con_buf_addf(&b, "%s{\"name\":", j ? "," : "");
            con_json_str(&b, a->name);
            con_buf_addf(&b, ",\"kind\":\"%s\",\"optional\":%s,\"repeat\":%s", con_kind_name(a->kind), a->optional ? "true" : "false",
                         a->repeat ? "true" : "false");
            if (a->kind == CA_CHOICE) { con_buf_addf(&b, ",\"choices\":"); con_json_str(&b, a->choices); }
            if ((a->kind == CA_NUM || a->kind == CA_INT) && a->lo < a->hi) con_buf_addf(&b, ",\"lo\":%.17g,\"hi\":%.17g", a->lo, a->hi);
            con_buf_addf(&b, "}");
        }
        con_buf_addf(&b, "]}");
    }
    con_buf_addf(&b, "]}");
    return b.len;
}

static inline void con_needs_text(unsigned needs, ConBuf *b) {
    con_buf_addf(b, "%s%s%s", needs & CON_NEEDS_PLAY ? "Link in control" : "", (needs & CON_NEEDS_PLAY) && (needs & CON_NEEDS_SAVE) ? ", " : "",
                 needs & CON_NEEDS_SAVE ? "a save loaded" : "");
}

/* help: topic NULL lists the commands (hidden ones when topic is "--all"), "--json" is the table, a name describes its forms.
   The text is cut at cap; ConBuf.cut says so through the return value's sign: the length written, negative when it was cut */
static inline long con_help(const ConCommand *rows, int n, const ConEnv *env, const char *topic, char *out, size_t cap) {
    ConBuf b;
    int i, found = 0;
    con_buf_init(&b, out, cap);
    if (topic && !strcmp(topic, "--json")) return (long)con_help_json(rows, n, out, cap);
    if (!topic || !strcmp(topic, "--all")) {
        const int all = topic != NULL;
        int width = 0;
        for (i = 0; i < n; i++) {
            char usage[160];
            if (rows[i].hidden && !all) continue;
            con_usage(&rows[i], usage, sizeof usage);
            if ((int)strlen(usage) > width) width = (int)strlen(usage);
        }
        if (width > 34) width = 34;
        con_buf_addf(&b, "commands (help NAME describes one%s):", all ? "" : ", help --all adds the legacy forms");
        for (i = 0; i < n; i++) {
            char usage[160];
            const ConCommand *r = &rows[i];
            if (r->hidden && !all) continue;
            con_usage(r, usage, sizeof usage);
            con_buf_addf(&b, "\n  %-*s  %s", width, usage, r->summary);
            if (r->cls == CON_WORLD)
                con_buf_addf(&b, "  %s", (env->room & CON_ROOM_IN) && !(env->room_override && env->door != CON_DOOR_UI) ? "[world: refused in a co-op room]" : "[world]");
            if (r->hidden) con_buf_addf(&b, "  (legacy)");
        }
        return b.cut ? -(long)b.len : (long)b.len;
    }
    for (i = 0; i < n; i++) {
        char usage[160];
        const ConCommand *r = &rows[i];
        if (!con_row_named(r, topic)) continue;
        con_usage(r, usage, sizeof usage);
        con_buf_addf(&b, "%s%s\n  %s\n  class: %s", found ? "\n" : "", usage, r->summary, con_class_name(r->cls));
        if (r->needs) { con_buf_addf(&b, "; needs: "); con_needs_text(r->needs, &b); }
        if (r->journey) con_buf_addf(&b, "; refused while a Go to friend journey runs");
        if (r->cls == CON_WORLD) con_buf_addf(&b, "; refused in a co-op room");
        if (r->alias) con_buf_addf(&b, "\n  alias: %s", r->alias);
        if (r->legacy) con_buf_addf(&b, "\n  the live file's line: %s", r->legacy);
        found++;
    }
    if (!found) con_buf_addf(&b, "no command %s: help lists them", topic);
    return b.cut ? -(long)b.len : (long)b.len;
}

/* what the console shows while a line is typed: the usage of the form being typed (the first whose words fit so far, else the one
   that got furthest), the word the caret is in, and what class the command is. found 0: no command of that name (yet) */
typedef struct ConHint {
    int found, arg, cls, hidden;
    unsigned needs;
    char usage[160];
} ConHint;

static inline void con_hint(const ConCommand *rows, int n, const char *line, ConHint *h) {
    ConLine l;
    ConParsed p;
    char why[400];
    size_t len = strlen(line);
    int i, best = -1, best_fit = -1, at;
    memset(h, 0, sizeof *h);
    if (con_tokenize(line, &l) != CT_OK) return;
    h->arg = l.argc - (len && con_is_blank((unsigned char)line[len - 1]) ? 0 : 1);
    if (h->arg < 0) h->arg = 0;
    for (i = 0; i < n; i++) {
        if (!con_row_named(&rows[i], l.name)) continue;
        at = con_check(&rows[i], &l, &p, why, sizeof why);
        if (at < 0) { best = i; break; }
        if (con_fit(at, why) > best_fit) best = i, best_fit = con_fit(at, why);
    }
    if (best < 0) return;
    h->found = 1, h->cls = rows[best].cls, h->hidden = rows[best].hidden, h->needs = rows[best].needs;
    con_usage(&rows[best], h->usage, sizeof h->usage);
}

/* ---- completion ---- */

#define CON_CAND_MAX 64
#define CON_CAND_LEN 64

/* names the host (or a stand-in) knows: name(ctx, kind, i, out, cap) writes the i-th name of a CA_MAP, CA_ITEM, CA_FLAG or CA_SLOT
   argument and returns 1, or 0 past the last */
typedef struct ConData {
    void *ctx;
    int (*name)(void *ctx, int kind, int index, char *out, size_t cap);
} ConData;

typedef struct ConCompletion {
    int n, more;                         /* candidates, and how many more there were than fit */
    size_t start;                        /* where the word being completed begins in the line */
    char common[CON_CAND_LEN];           /* the longest prefix every match shares, the ones past the cap too (a lone match: itself) */
    int matches;                         /* (how many matches there were: those kept and those past the cap) */
    char cand[CON_CAND_MAX][CON_CAND_LEN];
} ConCompletion;

static inline void con_cand_add(ConCompletion *c, const char *prefix, const char *name) {
    int i;
    size_t m;
    if (!con_name_prefix(prefix, name) || strlen(name) >= CON_CAND_LEN) return;
    for (i = 0; i < c->n; i++)
        if (!strcmp(c->cand[i], name)) return;
    if (c->n == CON_CAND_MAX) {   /* (one that does not fit is counted, and still shortens the common prefix) */
        c->more++;
    } else {
        strcpy(c->cand[c->n++], name);
    }
    if (!c->matches++) {
        strcpy(c->common, name);
    } else {
        for (m = 0; c->common[m] && name[m] && con_norm((unsigned char)c->common[m]) == con_norm((unsigned char)name[m]); m++) {}
        c->common[m] = 0;
    }
}

/* the candidates for the word that ends at caret (the line's first caret bytes): a command's name for the first word; for a
   later one the choices of the argument it is and the names the data source gives. Sorted, without repeats; hidden commands
   are not offered */
static inline void con_complete(const ConCommand *rows, int n, const char *line, size_t caret, const ConData *data, ConCompletion *c) {
    char head[CON_MAX_LINE + 2], word[CON_CAND_LEN];
    size_t start, len = caret > CON_MAX_LINE ? CON_MAX_LINE : caret, quotes = 0, i;
    ConLine before;
    int i_row, k, kind;
    memset(c, 0, sizeof *c);
    memcpy(head, line, len);
    head[len] = 0;
    for (i = 0; i < len; i++) quotes += head[i] == '"';
    if (quotes & 1) return;   /* (inside a quoted word: nothing to complete) */
    for (start = len; start > 0 && !con_is_blank((unsigned char)head[start - 1]); start--) {}
    c->start = start;
    {
        size_t wn = len - start, skip = (wn && head[start] == '!') ? 1 : 0;
        if (wn - skip >= sizeof word) return;
        memcpy(word, head + start + skip, wn - skip);
        word[wn - skip] = 0;
        c->start = start + skip;
    }
    {   /* the words before it */
        char text[CON_MAX_LINE + 2];
        memcpy(text, head, start);
        text[start] = 0;
        k = con_tokenize(text, &before);
        if (k == CT_EMPTY) {   /* the command's name */
            for (i_row = 0; i_row < n; i_row++) {
                if (rows[i_row].hidden) continue;
                con_cand_add(c, word, rows[i_row].name);
                if (rows[i_row].alias) con_cand_add(c, word, rows[i_row].alias);
            }
            goto finish;
        }
        if (k != CT_OK) return;
    }
    for (i_row = 0; i_row < n; i_row++) {   /* an argument: for each form of the name that the words before it fit so far */
        const ConCommand *r = &rows[i_row];
        int ai = 0, ok = 1, t;
        if (!con_row_named(r, before.name)) continue;
        for (t = 0; t < before.argc && ok; t++) {
            if (ai >= r->nargs) { ok = 0; break; }
            if (r->args[ai].kind == CA_CHOICE && con_choice_index(r->args[ai].choices, before.argv[t]) < 0) { ok = 0; break; }
            if (r->args[ai].kind != CA_TEXT_REST && !r->args[ai].repeat) ai++;
        }
        if (!ok || ai >= r->nargs) continue;
        kind = r->args[ai].kind;
        if (kind == CA_CHOICE) {
            const char *s = r->args[ai].choices;
            while (s && *s) {
                const char *end = strchr(s, '|');
                size_t cn = end ? (size_t)(end - s) : strlen(s);
                if (cn < sizeof word) {
                    char one[CON_CAND_LEN];
                    memcpy(one, s, cn);
                    one[cn] = 0;
                    con_cand_add(c, word, one);
                }
                s = end ? end + 1 : NULL;
            }
        } else if ((kind == CA_MAP || kind == CA_ITEM || kind == CA_FLAG || kind == CA_SLOT) && data && data->name) {
            char one[CON_CAND_LEN];
            int index;
            for (index = 0; index < 4096 && data->name(data->ctx, kind, index, one, sizeof one); index++) con_cand_add(c, word, one);
        }
    }
finish:
    for (i = 1; i < (size_t)c->n; i++) {   /* sorted without regard to case */
        char tmp[CON_CAND_LEN];
        size_t j = i;
        memcpy(tmp, c->cand[i], sizeof tmp);
        while (j > 0) {
            const char *a = c->cand[j - 1], *b = tmp;
            while (*a && *b && con_lower((unsigned char)*a) == con_lower((unsigned char)*b)) a++, b++;
            if (con_lower((unsigned char)*a) <= con_lower((unsigned char)*b)) break;
            memcpy(c->cand[j], c->cand[j - 1], sizeof tmp);
            j--;
        }
        memcpy(c->cand[j], tmp, sizeof tmp);
    }
}

#endif
