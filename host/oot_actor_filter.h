/* (longshot) The actor filter: which of an area's placed actors are left out when its layout loads (host/oot_actors.c), and what the
   Debug tab's Actors page shows. Plain C with no operating-system call, so tests/test_actor_filter.py compiles this very file.

   A rule is (area, pattern, on or off): the area (a map's name, "Town_Child") and the pattern (a kind's name, or a family's,
   "Animal_Test_*") are globs, case does not matter, and the last rule that matches decides, so a family can be put back inside an area
   that is all off. A rule made in the menu applies only while the Debug tools are on; one from the live command or the environment
   (explicit) always does. Two things keep the tool from breaking the game, whatever a rule says:
   - a kind that is not a person, an animal, an enemy, a breakable or an effect, and any that names a door, a gate, a lock, a chest,
     a switch, an event, a warp, an entrance, an anchor, an area, a shop, a boss, the owl or the player, is never offered (oaf_refusal);
   - an entry the layout ties to an event or a door (host/oot_actor_ties.h) stays unless the rule says force; the leader of a behaviour group
     (the first reference of an AiGroup that has other people or animals) and the people and animals of a group that names an event actor
     stay whatever the rule says.
   The layout's counts are kept per area, as the Actors page and the list command show them. */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define OAF_NAME 64     /* the longest area, pattern or kind name, with its end */
#define OAF_RULES 128
#define OAF_KINDS 256   /* kinds counted for one area (the kinds never offered are only counted, not kept) */
#define OAF_MAPS 8      /* areas whose counts are kept: the oldest goes first */
enum { OAF_TIE_EVENT = 1, OAF_TIE_DOOR = 2, OAF_TIE_LEADER = 4, OAF_TIE_ASKED = 8 };
#define OAF_TIE_NEVER_FORCED (OAF_TIE_LEADER | OAF_TIE_ASKED)   /* (leaving these out stalled the game: no rule overrides them) */
typedef enum { OAF_CMD_NONE, OAF_CMD_DONE, OAF_CMD_LIST, OAF_CMD_RELOAD, OAF_CMD_ERROR } OafCmd;

typedef struct { char map[OAF_NAME], pattern[OAF_NAME]; uint8_t off, force, explicit_; } OafRule;
typedef struct { char name[OAF_NAME]; uint32_t hash, placed, tied, left_out; } OafKind;
typedef struct {
    char map[OAF_NAME];
    uint32_t loads, layouts_seen, stamp, never, overflow, placed;   /* layouts_seen: bit 0 the Static layout, bit 1 the Dynamic one */
    int nkinds;
    OafKind kinds[OAF_KINDS];
} OafMap;
typedef struct {
    int nrules, nmaps;
    uint32_t clock;
    OafRule rules[OAF_RULES];
    OafMap maps[OAF_MAPS];
} Oaf;
/* a family of the Actors page (MkwVkActorRow's) */
typedef struct { char name[OAF_NAME]; uint32_t total, tied, gone; int state; } OafFamily;

static inline int oaf_lc(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* src into dst (cap bytes), cut where it does not fit, always ended; at most n characters of src are taken */
static inline void oaf_copy(char *dst, size_t cap, const char *src, size_t n) {
    if (!cap) return;
    size_t i = 0;
    for (; i + 1 < cap && i < n && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
}

static inline int oaf_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++)
        if (oaf_lc((unsigned char)*a) != oaf_lc((unsigned char)*b)) return 0;
    return *a == *b;
}

static inline int oaf_iprefix(const char *s, const char *prefix) {   /* s begins with prefix */
    for (; *prefix; s++, prefix++)
        if (!*s || oaf_lc((unsigned char)*s) != oaf_lc((unsigned char)*prefix)) return 0;
    return 1;
}

static inline int oaf_has(const char *s, const char *needle) {   /* s contains needle */
    for (; *s; s++)
        if (oaf_iprefix(s, needle)) return 1;
    return 0;
}

/* pattern (with * for any run, ? for one character) matches s, case apart */
static inline int oaf_glob(const char *p, const char *s) {
    const char *star = NULL, *back = NULL;
    while (*s) {
        if (*p == '*') {
            star = p++;
            back = s;
        } else if (*p == '?' || (*p && oaf_lc((unsigned char)*p) == oaf_lc((unsigned char)*s))) {
            p++, s++;
        } else if (star) {
            p = star + 1;
            s = ++back;
        } else {
            return 0;
        }
    }
    while (*p == '*') p++;
    return *p == 0;
}

/* The one place this tool names the game's kinds: the words below and the prefixes after them. The kinds the page and the commands show are
   not listed anywhere: their names are read from the player's own layout files at run time. */
/* what a kind's name says it is, as the tool reads it: (word in the name, what it makes it) */
static const struct { const char *needle, *why; } oaf_never_words[] = {
    {"Player", "Link or the player"}, {"Door", "a door or gate"}, {"Gate", "a door or gate"}, {"Shutter", "a door or gate"},
    {"Barrier", "a door or gate"}, {"Lock", "a lock"}, {"TBox", "a chest"}, {"Chest", "a chest"}, {"Switch", "a switch"},
    {"Event", "an event actor"}, {"Demo", "a cutscene actor"}, {"Warp", "a warp"}, {"Entrance", "an entrance"},
    {"Anchor", "an anchor"}, {"Area", "an area"}, {"Shop", "a shop"}, {"Boss", "a boss"}, {"Kaepora", "the owl"}};
/* the kinds the tool offers, by their beginning: people, animals, enemies, breakables, plants, effects */
static const char *const oaf_offered_prefixes[] = {"Npc_", "Animal_", "EnvironmentalAnimal_", "Enemy_", "Obj_Pot", "Obj_BrokenBox",
                                                   "Obj_Plant_", "EftLoc_"};
#define OAF_NOT_OFFERED "not a person, animal, enemy, breakable or effect"

static inline int oaf_is_door(const char *kind) {   /* the tie rule's door words */
    return oaf_has(kind, "Door") || oaf_has(kind, "Gate") || oaf_has(kind, "Shutter") || oaf_has(kind, "Lock") || oaf_has(kind, "Barrier");
}
static inline int oaf_is_event(const char *s) { return oaf_has(s, "Event"); }

/* NULL when the kind may be turned off, else why it never is */
static inline const char *oaf_refusal(const char *kind) {
    for (size_t i = 0; i < sizeof oaf_never_words / sizeof oaf_never_words[0]; i++)
        if (oaf_has(kind, oaf_never_words[i].needle)) return oaf_never_words[i].why;
    for (size_t i = 0; i < sizeof oaf_offered_prefixes / sizeof oaf_offered_prefixes[0]; i++)
        if (oaf_iprefix(kind, oaf_offered_prefixes[i])) return NULL;
    return OAF_NOT_OFFERED;
}

/* NULL when the pattern can match a kind that is offered, else why not (it would only match kinds that are never offered) */
static inline const char *oaf_pattern_refusal(const char *pattern) {
    for (size_t i = 0; i < sizeof oaf_never_words / sizeof oaf_never_words[0]; i++)
        if (oaf_has(pattern, oaf_never_words[i].needle)) return oaf_never_words[i].why;
    char head[OAF_NAME];
    size_t n = 0;
    while (pattern[n] && pattern[n] != '*' && pattern[n] != '?' && n + 1 < sizeof head) head[n] = pattern[n], n++;
    head[n] = 0;
    if (!n) return NULL;
    for (size_t i = 0; i < sizeof oaf_offered_prefixes / sizeof oaf_offered_prefixes[0]; i++)
        if (oaf_iprefix(head, oaf_offered_prefixes[i]) || oaf_iprefix(oaf_offered_prefixes[i], head)) return NULL;
    return OAF_NOT_OFFERED;
}

/* "Npc_Town_002_Child" -> "Npc_Town_*": the kind's first two words and a *; a kind of fewer than three words is its own */
static inline void oaf_family(const char *kind, char *out, size_t cap) {
    if (!cap) return;
    size_t second = 0;
    int seen = 0;
    for (size_t i = 0; kind[i]; i++)
        if (kind[i] == '_' && ++seen == 2) {
            second = i;
            break;
        }
    if (!second) {
        oaf_copy(out, cap, kind, (size_t)-1);
        return;
    }
    oaf_copy(out, cap, kind, second);
    const size_t len = strlen(out);
    if (len == second) oaf_copy(out + len, cap - len, "_*", 2);   /* (cut short, no room for the star either) */
}

static inline int oaf_valid(const char *s) {   /* an area's or a pattern's text: letters, digits and _ * ? . - */
    size_t n = strlen(s);
    if (!n || n >= OAF_NAME) return 0;
    for (; *s; s++)
        if (!((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_' || *s == '*' || *s == '?' ||
              *s == '.' || *s == '-'))
            return 0;
    return 1;
}

static inline void oaf_init(Oaf *o) { memset(o, 0, sizeof *o); }

/* off 1 turns the pattern off in the area, 0 back on; the same area and pattern again replaces the rule (and makes it the last).
   0 made; -1 no room; -2 the text is not usable */
static inline int oaf_rule_set(Oaf *o, const char *map, const char *pattern, int off, int force, int explicit_) {
    if (!oaf_valid(map) || !oaf_valid(pattern)) return -2;
    for (int i = 0; i < o->nrules; i++)
        if (oaf_ieq(o->rules[i].map, map) && oaf_ieq(o->rules[i].pattern, pattern)) {
            memmove(&o->rules[i], &o->rules[i + 1], (size_t)(o->nrules - i - 1) * sizeof o->rules[0]);
            o->nrules--;
            break;
        }
    if (o->nrules >= OAF_RULES) return -1;
    OafRule *r = &o->rules[o->nrules++];
    memset(r, 0, sizeof *r);
    oaf_copy(r->map, sizeof r->map, map, (size_t)-1);
    oaf_copy(r->pattern, sizeof r->pattern, pattern, (size_t)-1);
    r->off = off != 0, r->force = force != 0, r->explicit_ = explicit_ != 0;
    return 0;
}

/* the rules whose area the glob matches go (every rule for NULL); how many went */
static inline int oaf_clear(Oaf *o, const char *map_glob) {
    int kept = 0;
    for (int i = 0; i < o->nrules; i++)
        if (map_glob && !oaf_glob(map_glob, o->rules[i].map)) o->rules[kept++] = o->rules[i];
    const int gone = o->nrules - kept;
    o->nrules = kept;
    return gone;
}

/* whether the entry (kind, in the area, with the ties the layout shows for it) is left out of the area's load */
static inline int oaf_wants_skip(const Oaf *o, const char *map, const char *kind, unsigned ties, int debug_on) {
    if (oaf_refusal(kind)) return 0;
    for (int i = o->nrules - 1; i >= 0; i--) {
        const OafRule *r = &o->rules[i];
        if (!r->explicit_ && !debug_on) continue;   /* the menu's, while the Debug tools are off */
        if (!oaf_glob(r->map, map) || !oaf_glob(r->pattern, kind)) continue;
        return r->off && (!ties || (r->force && !(ties & OAF_TIE_NEVER_FORCED)));   /* (a leader, an event group's person: never forced out) */
    }
    return 0;
}

static inline uint32_t oaf_hash(const char *s) {   /* FNV-1a over the lower-cased name */
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint32_t)oaf_lc((unsigned char)*s)) * 16777619u;
    return h;
}

static inline OafMap *oaf_map_find(Oaf *o, const char *map) {
    for (int i = 0; i < o->nmaps; i++)
        if (oaf_ieq(o->maps[i].map, map)) return &o->maps[i];
    return NULL;
}

/* a layout of the area begins to be read (is_static: the Static one, else the Dynamic): a layout seen a second time is the area
   loading again, and its counts start afresh. The one after it (the area's other layout) adds to them */
static inline void oaf_layout(Oaf *o, const char *map, int is_static) {
    OafMap *m = oaf_map_find(o, map);
    const uint32_t bit = is_static ? 1u : 2u;
    if (!m) {
        if (o->nmaps < OAF_MAPS) {
            m = &o->maps[o->nmaps++];
        } else {   /* the oldest area's slot */
            m = &o->maps[0];
            for (int i = 1; i < o->nmaps; i++)
                if ((int32_t)(o->maps[i].stamp - m->stamp) < 0) m = &o->maps[i];
        }
        memset(m, 0, sizeof *m);
        oaf_copy(m->map, sizeof m->map, map, (size_t)-1);
        m->loads = 1;
    } else if (m->layouts_seen & bit) {
        const uint32_t loads = m->loads + 1;
        memset(m, 0, sizeof *m);
        oaf_copy(m->map, sizeof m->map, map, (size_t)-1);
        m->loads = loads;
    }
    m->layouts_seen |= bit;
    m->stamp = ++o->clock;
}

/* one entry of the area's layout was registered (skipped: left out). The kind's count of entries left out so far, 0 when it is not
   kept (never offered, no room, an area not begun) */
static inline uint32_t oaf_note(Oaf *o, const char *map, const char *kind, unsigned ties, int skipped) {
    OafMap *m = oaf_map_find(o, map);
    if (!m) return 0;
    m->placed++;
    if (oaf_refusal(kind)) {
        m->never++;
        return 0;
    }
    const uint32_t h = oaf_hash(kind);
    OafKind *k = NULL;
    for (int i = 0; i < m->nkinds && !k; i++)
        if (m->kinds[i].hash == h && oaf_ieq(m->kinds[i].name, kind)) k = &m->kinds[i];
    if (!k) {
        if (m->nkinds >= OAF_KINDS) {
            m->overflow++;
            return 0;
        }
        k = &m->kinds[m->nkinds++];
        memset(k, 0, sizeof *k);
        oaf_copy(k->name, sizeof k->name, kind, (size_t)-1);
        k->hash = h;
    }
    k->placed++;
    if (ties) k->tied++;
    if (skipped) k->left_out++;
    return k->left_out;
}

/* the area's families, the most placed first (then by name): how many there are; at most max filled. *never: the placed
   entries of kinds that are never offered. A family is off when the rules say so for every kind of it */
static inline int oaf_families(const Oaf *o, const char *map, int debug_on, OafFamily *rows, int max, uint32_t *never) {
    OafFamily fam[OAF_KINDS];
    int allowed[OAF_KINDS];   /* per family: the kinds of it that the rules leave on */
    int n = 0;
    if (never) *never = 0;
    const OafMap *m = NULL;
    for (int i = 0; i < o->nmaps && !m; i++)
        if (oaf_ieq(o->maps[i].map, map)) m = &o->maps[i];
    if (!m) return 0;
    if (never) *never = m->never;
    for (int i = 0; i < m->nkinds; i++) {
        char name[OAF_NAME];
        oaf_family(m->kinds[i].name, name, sizeof name);
        int f = 0;
        while (f < n && !oaf_ieq(fam[f].name, name)) f++;
        if (f == n) {
            memset(&fam[n], 0, sizeof fam[n]);
            oaf_copy(fam[n].name, sizeof fam[n].name, name, (size_t)-1);
            allowed[n++] = 0;
        }
        fam[f].total += m->kinds[i].placed, fam[f].tied += m->kinds[i].tied, fam[f].gone += m->kinds[i].left_out;
        if (!oaf_wants_skip(o, map, m->kinds[i].name, 0, debug_on)) allowed[f]++;
    }
    for (int f = 0; f < n; f++) fam[f].state = allowed[f] == 0;
    for (int a = 1; a < n; a++) {   /* an insertion sort: the most placed first */
        OafFamily x = fam[a];
        int b = a;
        for (; b > 0 && (fam[b - 1].total < x.total || (fam[b - 1].total == x.total && strcmp(fam[b - 1].name, x.name) > 0)); b--)
            fam[b] = fam[b - 1];
        fam[b] = x;
    }
    for (int i = 0; i < n && i < max; i++) rows[i] = fam[i];
    return n;
}

/* appends to buf (cap bytes, *len used), cut where it is full */
static inline void oaf_cat(char *buf, size_t cap, size_t *len, const char *fmt, ...) {
    if (!cap || *len + 1 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(buf + *len, cap - *len, fmt, ap);
    va_end(ap);
    if (k > 0) *len = *len + (size_t)k < cap ? *len + (size_t)k : cap - 1;
}

/* the area's counts and the rules that reach it, as lines for the log (the list command): how long the text is */
static inline size_t oaf_list_text(const Oaf *o, const char *map, int debug_on, char *buf, size_t cap) {
    size_t len = 0;
    if (!cap) return 0;
    buf[0] = 0;
    OafFamily fam[OAF_KINDS];
    uint32_t never = 0;
    const int n = oaf_families(o, map, debug_on, fam, OAF_KINDS, &never);
    const OafMap *m = NULL;
    for (int i = 0; i < o->nmaps && !m; i++)
        if (oaf_ieq(o->maps[i].map, map)) m = &o->maps[i];
    if (!m) {
        oaf_cat(buf, cap, &len, "%s: nothing counted (the area has not loaded since the game started)\n", map);
    } else {
        uint32_t tied = 0, gone = 0;
        for (int i = 0; i < n && i < OAF_KINDS; i++) tied += fam[i].tied, gone += fam[i].gone;
        oaf_cat(buf, cap, &len, "%s: %d families, %u placed, %u never offered, %u tied, %u left out (load %u%s)\n", map, n,
                (unsigned)m->placed, (unsigned)never, (unsigned)tied, (unsigned)gone, (unsigned)m->loads,
                m->overflow ? ", more kinds than room" : "");
        for (int i = 0; i < n && i < OAF_KINDS; i++)
            oaf_cat(buf, cap, &len, "  %s placed %u tied %u left out %u%s\n", fam[i].name, (unsigned)fam[i].total, (unsigned)fam[i].tied,
                    (unsigned)fam[i].gone, fam[i].state ? " off" : "");
    }
    for (int i = 0; i < o->nrules; i++)
        if (oaf_glob(o->rules[i].map, map))
            oaf_cat(buf, cap, &len, "rule %s %s %s%s%s\n", o->rules[i].map, o->rules[i].pattern, o->rules[i].off ? "off" : "on",
                    o->rules[i].force ? " force" : "", o->rules[i].explicit_ ? "" : " (menu)");
    return len;
}

/* ---- the live command and the environment switch */

static inline void oaf_say(char *reply, size_t cap, const char *fmt, ...) {
    if (!reply || !cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(reply, cap, fmt, ap);
    va_end(ap);
}

#define OAF_USAGE "usage: !actors off <area|here|*> <pattern> [force] | on <area|here|*> <pattern> | clear [<area|here|*>] | list [<area|here>] | reload"

/* One line of the live input file. OAF_CMD_NONE: not this command's (the caller goes on); DONE: a rule changed, reply says which;
   LIST: list_map is the area to list; RELOAD: the caller reloads the area; ERROR: reply says what is wrong. here: the area the game
   is in, "" when it is in none */
static inline OafCmd oaf_command(Oaf *o, const char *line, const char *here, char *reply, size_t reply_cap, char *list_map, size_t list_cap) {
    while (*line == ' ' || *line == '\t') line++;
    if (!oaf_iprefix(line, "!actors") || (line[7] && line[7] != ' ' && line[7] != '\t' && line[7] != '\r' && line[7] != '\n')) return OAF_CMD_NONE;
    char words[6][OAF_NAME + 8];
    int n = 0;
    const char *p = line + 7;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '\r' || *p == '\n') break;
        size_t k = 0;
        while (p[k] && p[k] != ' ' && p[k] != '\t' && p[k] != '\r' && p[k] != '\n') k++;
        if (n == 6 || k >= sizeof words[0]) {
            oaf_say(reply, reply_cap, "too many or too long words. %s", OAF_USAGE);
            return OAF_CMD_ERROR;
        }
        memcpy(words[n], p, k);
        words[n][k] = 0;
        n++;
        p += k;
    }
    if (!n) {
        oaf_say(reply, reply_cap, "%s", OAF_USAGE);
        return OAF_CMD_ERROR;
    }
    const char *verb = words[0];
    const int off = oaf_ieq(verb, "off"), on = oaf_ieq(verb, "on"), clear = oaf_ieq(verb, "clear"), list = oaf_ieq(verb, "list");
    if (oaf_ieq(verb, "reload")) {
        if (n != 1) {
            oaf_say(reply, reply_cap, "%s", OAF_USAGE);
            return OAF_CMD_ERROR;
        }
        return OAF_CMD_RELOAD;
    }
    if (off || on || clear || list) {
        /* off <area> <pattern> [force]; on <area> <pattern>; clear [<area>]; list [<area>] */
        const int fits = off ? n == 3 || (n == 4 && oaf_ieq(words[3], "force")) : on ? n == 3 : n == 1 || n == 2;
        if (!fits) {
            oaf_say(reply, reply_cap, "%s", OAF_USAGE);
            return OAF_CMD_ERROR;
        }
        const char *area = n >= 2 ? words[1] : NULL;
        char resolved[OAF_NAME];
        if (area && (!strcmp(area, ".") || oaf_ieq(area, "here"))) {
            if (!here || !here[0]) {
                oaf_say(reply, reply_cap, "no area is loaded yet (give the area's name)");
                return OAF_CMD_ERROR;
            }
            oaf_copy(resolved, sizeof resolved, here, (size_t)-1);
            area = resolved;
        }
        if (clear) {
            const int gone = oaf_clear(o, area);
            oaf_say(reply, reply_cap, "cleared %d rule%s%s%s", gone, gone == 1 ? "" : "s", area ? " for " : "", area ? area : "");
            return OAF_CMD_DONE;
        }
        if (list) {
            const char *which = area ? area : here;
            if (!which || !which[0]) {
                oaf_say(reply, reply_cap, "no area is loaded yet (give the area's name)");
                return OAF_CMD_ERROR;
            }
            if (list_map && list_cap) oaf_copy(list_map, list_cap, which, (size_t)-1);
            return OAF_CMD_LIST;
        }
        const char *pattern = words[2];
        const int force = off && n == 4;
        const char *why = off ? oaf_pattern_refusal(pattern) : NULL;
        if (why) {
            oaf_say(reply, reply_cap, "never offered: %s is %s", pattern, why);
            return OAF_CMD_ERROR;
        }
        const int r = oaf_rule_set(o, area, pattern, off, force, 1);
        if (r == -2) oaf_say(reply, reply_cap, "the area or the pattern is not usable (letters, digits and _ * ? . - only, under %d characters)", OAF_NAME);
        else if (r == -1) oaf_say(reply, reply_cap, "no room for another rule (%d): clear some", OAF_RULES);
        else oaf_say(reply, reply_cap, "%s %s %s%s", area, pattern, off ? "off" : "on", force ? " force" : "");
        return r ? OAF_CMD_ERROR : OAF_CMD_DONE;
    }
    oaf_say(reply, reply_cap, "unknown word '%s'. %s", verb, OAF_USAGE);
    return OAF_CMD_ERROR;
}

/* One item of the environment switch, "<area>:<pattern>[!]", trimmed: NULL when it was taken, else why not (item is cut up) */
static inline const char *oaf_env_item(Oaf *o, char *item) {
    char *colon = strchr(item, ':');
    if (!colon) return "no ':' between area and pattern";
    *colon = 0;
    char *area_end = colon;
    while (area_end > item && (area_end[-1] == ' ' || area_end[-1] == '\t')) *--area_end = 0;
    char *pattern = colon + 1;
    while (*pattern == ' ' || *pattern == '\t') pattern++;
    char *pattern_end = pattern + strlen(pattern);
    int force = 0;
    if (pattern_end > pattern && pattern_end[-1] == '!') *--pattern_end = 0, force = 1;
    while (pattern_end > pattern && (pattern_end[-1] == ' ' || pattern_end[-1] == '\t')) *--pattern_end = 0;
    if (!oaf_valid(item) || !oaf_valid(pattern)) return "the area or the pattern is not usable";
    if (oaf_pattern_refusal(pattern)) return oaf_pattern_refusal(pattern);
    if (oaf_rule_set(o, item, pattern, 1, force, 1)) return "no room for another rule";
    return NULL;
}

/* HOS_OOT_ACTORS_OFF=<area>:<pattern>[!],...: each item turns the pattern off in the area (a trailing ! forces it). How many items
   were bad (skipped, the first named in err); the good ones are kept */
static inline int oaf_parse_env(Oaf *o, const char *spec, char *err, size_t err_cap) {
    int bad = 0;
    if (err && err_cap) err[0] = 0;
    for (; spec && *spec;) {
        const char *end = strchr(spec, ',');
        const size_t span = end ? (size_t)(end - spec) : strlen(spec);
        char item[3 * OAF_NAME];
        const char *why = NULL;
        if (span >= sizeof item) {
            why = "item too long";
            item[0] = 0;
        } else {
            memcpy(item, spec, span);
            item[span] = 0;
        }
        spec += span + (end ? 1 : 0);
        char *s = item;
        while (*s == ' ' || *s == '\t') s++;
        char *e = s + strlen(s);
        while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
        if (!why && !*s) continue;   /* an empty item is nothing */
        char shown[3 * OAF_NAME];
        oaf_copy(shown, sizeof shown, s, (size_t)-1);
        if (!why) why = oaf_env_item(o, s);
        if (why && ++bad == 1) oaf_say(err, err_cap, "bad item '%s': %s", shown, why);
    }
    return bad;
}
