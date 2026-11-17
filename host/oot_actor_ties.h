/* (longshot) What a map's layout ties together, for the actor filter (host/oot_actor_filter.h): read from the layout's own file as the game
   holds it in memory (host/oot_byml.h), before its entries are registered. Every entry has a kind (Gyaml), an instance hash (Hash)
   and links (Links: Dst, the target's hash, and Gyaml, the link's type). An entry is tied when

   - an actor of an event kind, or a link whose type names an event, links to it (OAF_TIE_EVENT): an event asks for it by link;
   - or a door kind links to it, or it links to a door kind (OAF_TIE_DOOR): a person at a door, a guard, a house's owner.

   - or it leads a behaviour group (OAF_TIE_LEADER): the first reference of an AiGroup (a logic module and the actors it works with, in the
     Static layout) whose other references include a person or an animal that the tool offers. Castle Town's street vendor is one (its
     customers are the others); leaving it out stopped the whole load in the game, while leaving out its customers did not;
   - or a behaviour group names an event actor among its references (OAF_TIE_ASKED): the people and animals of that group are asked for by
     the event, when Link steps on the group's area. Castle Town's guards are such groups (a guard, two EventRequestActors, an area);
     leaving a guard out froze the game's logic a minute into play, while leaving out the groups without an event did not.

   The filter keeps a tied entry unless the rule is forced, and a leader or an asked-for person whatever the rule says. A layout that cannot be read whole (not a BYML file, an entry without a
   kind or a hash, an offset outside the file) is refused: the filter then leaves that layout alone, so nothing is ever left out on a
   guess. The kinds in an OalEntry point into the file: they hold until the game frees it, so use them only while the layout is being read.
   Plain C but for malloc: tests/test_actor_ties.py compiles this file. */
#pragma once
#include "oot_actor_filter.h"
#include "oot_byml.h"
#include <stdlib.h>

typedef struct { uint64_t hash; const char *kind; uint8_t ties; } OalEntry;
typedef struct {
    OalEntry *e;          /* the layout's entries, by hash */
    size_t n;
    int ok, is_static;    /* read whole; the Static layout (it has the groups, the rails...) rather than the Dynamic one */
    char map[OAF_NAME];   /* the area: the layout's FilePath without its folders and ".bcett.json" ("" when it has none) */
    uint32_t links;       /* the links read */
    const char *why;      /* when not ok */
} OalScan;

static inline int oal_cmp(const void *a, const void *b) {
    const uint64_t x = ((const OalEntry *)a)->hash, y = ((const OalEntry *)b)->hash;
    return x < y ? -1 : x > y;
}

static inline OalEntry *oal_find(const OalScan *s, uint64_t hash) {
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (s->e[mid].hash < hash) lo = mid + 1;
        else hi = mid;
    }
    return lo < s->n && s->e[lo].hash == hash ? &s->e[lo] : NULL;
}

static inline void oal_free(OalScan *s) {
    free(s->e);
    s->e = NULL, s->n = 0;
}

static inline int oal_fail(OalScan *s, const char *why) {
    oal_free(s);
    s->ok = 0, s->why = why;
    return 0;
}

/* d, n: the layout file in memory. 1 and s filled (free it with oal_free), or 0 and s->why */
static inline int oal_scan(const uint8_t *d, size_t n, OalScan *s) {
    memset(s, 0, sizeof *s);
    OByml b;
    if (!oby_open(&b, d, n)) return oal_fail(s, "not a little-endian BYML file, or damaged");
    const OVal root = oby_root(&b);
    const uint32_t k_actors = oby_key(&b, "Actors"), k_hash = oby_key(&b, "Hash"), k_kind = oby_key(&b, "Gyaml"),
                   k_links = oby_key(&b, "Links"), k_dst = oby_key(&b, "Dst"), k_path = oby_key(&b, "FilePath"),
                   k_ai = oby_key(&b, "AiGroups"), k_refs = oby_key(&b, "References"), k_ref = oby_key(&b, "Reference");
    OVal v, actors;
    uint32_t count;
    if (!oby_dict_get(&b, root, k_actors, &actors) || !oby_array_len(&b, actors, &count)) return oal_fail(s, "no Actors array");
    if (count > (1u << 22) || count > n / 8 + 1) return oal_fail(s, "more actors than the file can hold");
    static const char *const group_keys[] = {"AiGroups", "PhiveHeader", "Rails", "SimultaneousGroups", "FarDeleteGroups", "PlgGdTable"};
    for (size_t i = 0; i < sizeof group_keys / sizeof group_keys[0]; i++)
        if (oby_dict_get(&b, root, oby_key(&b, group_keys[i]), &v)) s->is_static = 1;
    if (oby_dict_get(&b, root, k_path, &v)) {
        const char *path = oby_str(&b, v);
        if (path) {
            const char *name = strrchr(path, '/');
            name = name ? name + 1 : path;
            size_t len = strlen(name);
            static const char suffix[] = ".bcett.json";
            if (len > sizeof suffix - 1 && oaf_ieq(name + len - (sizeof suffix - 1), suffix)) len -= sizeof suffix - 1;
            oaf_copy(s->map, sizeof s->map, name, len);
        }
    }
    s->e = malloc((count ? count : 1) * sizeof *s->e);
    if (!s->e) return oal_fail(s, "out of memory");
    s->n = count;
    for (uint32_t i = 0; i < count; i++) {   /* the entries: hash and kind */
        OVal a, h, g;
        const char *kind;
        if (!oby_array_at(&b, actors, i, &a) || !oby_dict_get(&b, a, k_hash, &h) || !oby_u64(&b, h, &s->e[i].hash) ||
            !oby_dict_get(&b, a, k_kind, &g) || !(kind = oby_str(&b, g)))
            return oal_fail(s, "an actor has no readable Gyaml or Hash");
        s->e[i].kind = kind, s->e[i].ties = 0;
    }
    /* (the links are read in the file's order; the entries are then sorted by hash for the lookups) */
    typedef struct { uint64_t hash; } Source;
    Source *order = malloc((count ? count : 1) * sizeof *order);
    if (!order) return oal_fail(s, "out of memory");
    for (uint32_t i = 0; i < count; i++) order[i].hash = s->e[i].hash;
    qsort(s->e, count, sizeof *s->e, oal_cmp);
    for (uint32_t i = 0; i < count; i++) {
        OVal a, l;
        uint32_t links = 0;
        if (!oby_array_at(&b, actors, i, &a)) { free(order); return oal_fail(s, "an actor cannot be read again"); }
        if (!oby_dict_get(&b, a, k_links, &l)) continue;
        if (!oby_array_len(&b, l, &links)) { free(order); return oal_fail(s, "Links is not an array"); }
        OalEntry *from = oal_find(s, order[i].hash);
        for (uint32_t j = 0; j < links; j++) {
            OVal e, dv, tv;
            uint64_t dst;
            if (!oby_array_at(&b, l, j, &e) || !oby_dict_get(&b, e, k_dst, &dv) || !oby_u64(&b, dv, &dst)) {
                free(order);
                return oal_fail(s, "a link has no readable Dst");
            }
            s->links++;
            const char *type = oby_dict_get(&b, e, k_kind, &tv) ? oby_str(&b, tv) : NULL;
            OalEntry *to = oal_find(s, dst);
            if (!to || !from) continue;
            if (oaf_is_event(from->kind) || (type && oaf_is_event(type))) to->ties |= OAF_TIE_EVENT;
            if (oaf_is_door(from->kind)) to->ties |= OAF_TIE_DOOR;
            if (oaf_is_door(to->kind)) from->ties |= OAF_TIE_DOOR;
        }
    }
    free(order);
    /* (the behaviour groups. Two ties: the first reference leads when another reference is a person or an animal the tool offers; and
       when any reference is an event actor, every person and animal the tool offers among the references is tied to the event (the event
       asks for them when Link steps on the group's area). A group without References, a reference that is not a hash, or a first
       reference the layout does not have is no leader and ties nothing; an AiGroups or a References that is not an array, or a group that
       is not a dictionary, is a layout this reader does not understand) */
    OVal groups;
    if (oby_dict_get(&b, root, k_ai, &groups)) {
        uint32_t ng;
        if (!oby_array_len(&b, groups, &ng)) return oal_fail(s, "AiGroups is not an array");
        for (uint32_t g = 0; g < ng; g++) {
            OVal grp, refs;
            uint32_t nr;
            if (!oby_array_at(&b, groups, g, &grp) || grp.type != OBY_DICT) return oal_fail(s, "an AiGroups entry is not a dictionary");
            if (!oby_dict_get(&b, grp, k_refs, &refs)) continue;
            if (!oby_array_len(&b, refs, &nr)) return oal_fail(s, "References is not an array");
            OalEntry *first = NULL;
            uint32_t peers = 0;
            int asks = 0;   /* (an event actor among the references) */
            for (int pass = 0; pass < 2 && (!pass || asks); pass++) {   /* (pass 1 only for a group that asks) */
                for (uint32_t r = 0; r < nr; r++) {
                    OVal e, hv;
                    uint64_t h;
                    if (!oby_array_at(&b, refs, r, &e) || !oby_dict_get(&b, e, k_ref, &hv) || !oby_u64(&b, hv, &h)) continue;   /* (no first reference that can be read: no leader) */
                    OalEntry *x = oal_find(s, h);
                    if (!x) continue;
                    if (pass) {
                        if (!oaf_refusal(x->kind)) x->ties |= OAF_TIE_ASKED;
                    } else if (oaf_is_event(x->kind)) {
                        asks = 1;
                    } else if (!r) {
                        first = !oaf_refusal(x->kind) ? x : NULL;
                    } else if (first && x != first && !oaf_refusal(x->kind)) {
                        peers++;
                    }
                }
            }
            if (first && peers) first->ties |= OAF_TIE_LEADER;
        }
    }
    s->ok = 1;
    return 1;
}
