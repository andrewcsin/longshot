/* host/coop_scenes.c without a game: the list of "this scene was played" flags made from a made-up RomFS (a container file the
   driver tests/test_coop_scenes.py writes: paths, how they are stored and bytes), through the callbacks the host gives the module.
   The "zstd" here is a marker the fixture strips and bytes it obscures: the real decoder has its own test (tests/test_native_zstd.py).

   usage: coop_scenes_test <container> <expected> [hostile table files]
   expected: lines "<what> <number>" and "scene <hash>" the driver worked out with its own hash and from its own spec of the files.
   container: u32 count, then per file: u16 path length, path, u8 how (0 readable, 1 the host cannot read it), u32 size, bytes. */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coop_scenes.h"

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

typedef struct { char path[320]; uint8_t how; uint32_t size; uint8_t *data; } Entry;
static Entry *entries;
static unsigned nentries;
static int reverse_listing, list_fails;
static unsigned read_cap_hit;
static uint64_t read_cap = 1ull << 30;   /* a file larger than this is one the host does not read */
static const char *table_path = "RSDB/EventSetting.Product.999.rstbl.byml.zs";

static uint32_t le32(const uint8_t *b) { return (uint32_t)(b[0] | b[1] << 8 | b[2] << 16 | (unsigned)b[3] << 24); }

static void load_container(const char *path) {
    FILE *f = fopen(path, "rb");
    uint8_t b4[4];
    if (!f || fread(b4, 1, 4, f) != 4) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    nentries = le32(b4);
    entries = calloc(nentries, sizeof *entries);
    for (unsigned i = 0; i < nentries; i++) {
        uint8_t h[2], sz[4];
        if (fread(h, 1, 2, f) != 2) exit(2);
        const unsigned len = (unsigned)(h[0] | h[1] << 8);
        if (len >= sizeof entries[i].path || fread(entries[i].path, 1, len, f) != len) exit(2);
        if (fread(&entries[i].how, 1, 1, f) != 1 || fread(sz, 1, 4, f) != 4) exit(2);
        entries[i].size = le32(sz);
        entries[i].data = malloc(entries[i].size ? entries[i].size : 1);
        if (fread(entries[i].data, 1, entries[i].size, f) != entries[i].size) exit(2);
    }
    fclose(f);
}

static Entry *find(const char *rel) {
    for (unsigned i = 0; i < nentries; i++)
        if (!strcmp(entries[i].path, rel)) return &entries[i];
    return NULL;
}

/* the immediate children of a folder: names, a folder once; 0 when nothing is under it (no such folder) */
static int fx_list(void *user, const char *rel, int (*each)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx) {
    (void)user;
    if (list_fails) return 0;
    const size_t rn = strlen(rel);
    static char seen[512][64];
    unsigned nseen = 0;
    int found = !rn;
    for (unsigned k = 0; k < nentries; k++) {
        const unsigned i = reverse_listing ? nentries - 1 - k : k;
        const char *p = entries[i].path;
        if (rn && (strncmp(p, rel, rn) || p[rn] != '/')) continue;
        const char *rest = p + (rn ? rn + 1 : 0), *slash = strchr(rest, '/');
        const size_t len = slash ? (size_t)(slash - rest) : strlen(rest);
        char name[64];
        if (len >= sizeof name) continue;
        memcpy(name, rest, len), name[len] = 0;
        found = 1;
        if (slash) {
            unsigned s = 0;
            while (s < nseen && strcmp(seen[s], name)) s++;
            if (s < nseen || nseen == 512) continue;
            strcpy(seen[nseen++], name);
            if (!each(ctx, name, 1, 0)) return 1;
        } else if (!each(ctx, name, 0, entries[i].size)) return 1;
    }
    return found;
}

static int fx_read(void *user, const char *rel, uint8_t **data, size_t *size) {
    (void)user;
    Entry *e = find(rel);
    if (!e || e->how == 1) return 0;
    if (e->size > read_cap) { read_cap_hit++; return 0; }
    *data = malloc(e->size ? e->size : 1);
    memcpy(*data, e->data, e->size);
    *size = e->size;
    return 1;
}

/* "ZS1\0" + bytes xor 0x5a: the made-up zstd frame; anything else is a frame whose dictionary the reader has not got */
static int fx_unzs(void *user, const char *rel, const uint8_t *in, size_t n, uint8_t **out, size_t *out_n) {
    (void)user, (void)rel;
    if (n < 4 || memcmp(in, "ZS1", 4)) return 0;
    *out = malloc(n - 4 ? n - 4 : 1);
    for (size_t i = 4; i < n; i++) (*out)[i - 4] = in[i] ^ 0x5a;
    *out_n = n - 4;
    return 1;
}

static CoopSceneKind kind_hash[8];
static size_t nkind_hash;
static CoopSceneFiles files = {NULL, fx_list, fx_read, fx_unzs, NULL, 0};

typedef struct { uint32_t *hash; size_t n; } Expect;
static Expect expect, expect_named;
static void load_expected(const char *path) {
    FILE *f = fopen(path, "r");
    char line[256];
    if (!f) exit(2);
    while (fgets(line, sizeof line, f)) {
        char what[64];
        unsigned long v, len = 0, own = 0;
        if (sscanf(line, "%63s %lx %lu %lu", what, &v, &len, &own) < 2) continue;
        if (!strcmp(what, "scene")) {
            expect.hash = realloc(expect.hash, (expect.n + 1) * sizeof *expect.hash);
            expect.hash[expect.n++] = (uint32_t)v;
        } else if (!strcmp(what, "named")) {
            expect_named.hash = realloc(expect_named.hash, (expect_named.n + 1) * sizeof *expect_named.hash);
            expect_named.hash[expect_named.n++] = (uint32_t)v;
        } else if (!strcmp(what, "kind") && nkind_hash < sizeof kind_hash / sizeof *kind_hash) {
            kind_hash[nkind_hash].hash = (uint32_t)v, kind_hash[nkind_hash].length = (uint8_t)len, kind_hash[nkind_hash++].own_flow = (uint8_t)own;
        }
    }
    fclose(f);
}
static unsigned long number(const char *path, const char *what) {
    FILE *f = fopen(path, "r");
    char line[256];
    unsigned long v = (unsigned long)-1;
    while (f && fgets(line, sizeof line, f)) {
        char name[64];
        unsigned long x;
        if (sscanf(line, "%63s %lu", name, &x) == 2 && !strcmp(name, what)) v = x;
    }
    if (f) fclose(f);
    if (v == (unsigned long)-1) { fprintf(stderr, "no expectation named %s\n", what); exit(2); }
    return v;
}

/* whether the flag "HavePlayedEvent.<event>" is on the list */
static int listed_has(const CoopScenes *s, const char *event) {
    char flag[320];
    snprintf(flag, sizeof flag, "HavePlayedEvent.%s", event);
    return coop_scenes_has(s, coop_scene_hash(flag));
}
static int sorted_unique(const CoopScenes *s) {
    for (size_t i = 1; i < s->n; i++)
        if (s->hash[i - 1] >= s->hash[i]) return 0;
    return 1;
}
static int cmp32(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    load_container(argv[1]);
    const char *ex = argv[2];
    load_expected(ex);
    qsort(expect.hash, expect.n, sizeof *expect.hash, cmp32);
    qsort(expect_named.hash, expect_named.n, sizeof *expect_named.hash, cmp32);

    /* the hash the game names its flags by: MurmurHash3 x86 32, seed 0 (published vectors, and one name of the game's own that the
       repository's docs give), tails of every length */
    CHECK(coop_scene_hash("") == 0u);
    CHECK(coop_scene_hash("test") == 0xba6bd213u);
    CHECK(coop_scene_hash("Hello, world!") == 0xc0363e43u);
    CHECK(coop_scene_hash("The quick brown fox jumps over the lazy dog") == 0x2e4ff723u);
    CHECK(coop_scene_hash("SelectedCaptionIndex") == 0x1a49c4f6u);
    CHECK(coop_scene_hash("a") != coop_scene_hash("b") && coop_scene_hash("ab") != coop_scene_hash("ba") && coop_scene_hash("abc") != coop_scene_hash("abd"));

    CoopScenes s = {0};
    char why[200] = "";
    /* given no kinds, the second list is empty (and nothing else changes: the first list is the one the checks below read, made with the kinds) */
    {
        CoopScenes none = {0};
        CHECK(coop_scenes_make(&files, &none, why, sizeof why) == 1 && none.nnamed == 0 && !none.named && none.n == number(ex, "scenes"));
        coop_scenes_free(&none);
    }
    files.kinds = kind_hash, files.nkinds = nkind_hash;
    CHECK(nkind_hash == 3 && !kind_hash[0].own_flow && !kind_hash[1].own_flow && kind_hash[2].own_flow);
    CHECK(coop_scenes_make(&files, &s, why, sizeof why) == 1);
    CHECK(sorted_unique(&s));
    CHECK(s.events == number(ex, "events") && s.gated == number(ex, "gated") && s.n == number(ex, "scenes"));
    CHECK(s.files == number(ex, "files") && s.skipped == number(ex, "skipped"));
    CHECK(s.n == expect.n && s.n && !memcmp(s.hash, expect.hash, s.n * sizeof *s.hash));   /* exactly the driver's list, hash for hash */
    CHECK(s.stamp && s.stamp == coop_scenes_stamp(s.hash, s.n));
    CHECK(coop_scenes_stamp(NULL, 0) == 0);

    /* the markers a file of the folders names whole, "<kind>.<member>" for a kind the host gave: exactly the driver's list, hash for hash, sorted, no repeat */
    CHECK(s.nnamed == number(ex, "nnamed") && s.nnamed == expect_named.n && s.nnamed && s.named && !memcmp(s.named, expect_named.hash, s.nnamed * sizeof *s.named));
    for (size_t i = 1; i < s.nnamed; i++) CHECK(s.named[i - 1] < s.named[i]);
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Flow")) && coop_scenes_named(&s, coop_scene_hash("Zz_Hint.H001")) &&
          coop_scenes_named(&s, coop_scene_hash("Zz_Hint.H002")) && coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Banc")));      /* a flow, a logic graph, a placement */
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_End")) && coop_scenes_named(&s, coop_scene_hash("Zz_Hint.H_Dot")));   /* the file's last bytes; after other tokens */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Other.Npc_Other")));                                  /* a struct that is no kind: nothing */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Unscanned")));                             /* a folder the scan skips */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Hint.H_InBad")) && !coop_scenes_named(&s, coop_scene_hash("Zz_Hint.H_Locked")));   /* not decoded, not read */
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Long")));                                   /* other letters before the kind do not matter */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Case")) &&
          !coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_S")) && !coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Colon")) &&
          !coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Under")) && !coop_scenes_named(&s, coop_scene_hash("Zz_Hint.-Npc_Dash")));   /* no kind or no member there */
    {
        char member[300], flag[320];
        member[0] = 'L', memset(member + 1, 'x', 254), member[255] = 0;    /* the driver's members: 255 and 256 characters */
        snprintf(flag, sizeof flag, "Zz_Talked.%s", member);
        CHECK(coop_scenes_named(&s, coop_scene_hash(flag)));              /* of exactly the bound: names */
        member[0] = 'M', memset(member + 1, 'y', 255), member[256] = 0;
        snprintf(flag, sizeof flag, "Zz_Talked.%s", member);
        CHECK(!coop_scenes_named(&s, coop_scene_hash(flag)));             /* past it: no name */
    }
    CHECK(!coop_scenes_named(NULL, 1) && !coop_scenes_named(&(CoopScenes){0}, 1) && !coop_scenes_named(&s, 0));
    /* the kind whose members the one flow that names them reads for itself: free when one flow file alone names it (however often), named by anything else */
    CHECK(s.flow_only == number(ex, "own") && s.flow_only == 5);
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Own.Only_A")) && !coop_scenes_named(&s, coop_scene_hash("Zz_Own.Twice")));            /* one flow, even twice in it */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Own.Flow_And_Locked")) && !coop_scenes_named(&s, coop_scene_hash("Zz_Own.Flow_And_Bad")));   /* a file not read does not name it */
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Own.Two_Flows")));                                                                  /* two flow files (a variant too) */
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Own.Flow_And_Logic")) && coop_scenes_named(&s, coop_scene_hash("Zz_Own.Only_Logic")) &&
          coop_scenes_named(&s, coop_scene_hash("Zz_Own.Only_Banc")));                                                                  /* a flow and a graph; a graph; a placement */
    CHECK(!coop_scenes_named(&s, coop_scene_hash("Zz_Own.Flow_And_Sound")));                                                            /* (a skipped folder names nothing: that is one flow) */
    CHECK(coop_scenes_named(&s, coop_scene_hash("Zz_Talked.Npc_Own_Flow")));                                                            /* a kind without own_flow: a flow names it */

    /* a scene whose flag nothing names stays this player's own; one a flow, a placement, an AI schedule, a logic graph, an actor
       pack, the events' list or the table itself names (a read: it opens a way) is not on the list */
    CHECK(listed_has(&s, "Dm_Own_0000") && listed_has(&s, "Dm_Own_0010") && listed_has(&s, "1234567_89_0_C1_N"));
    CHECK(!listed_has(&s, "Dm_GateFlow_0000") && !listed_has(&s, "Dm_GateBanc_0000") && !listed_has(&s, "Dm_GateLogic_0000"));
    CHECK(!listed_has(&s, "Dm_GatePack_0000") && !listed_has(&s, "Dm_GateAi_0000") && !listed_has(&s, "Dm_GateEvent_0000"));
    CHECK(!listed_has(&s, "Dm_GatePlain_0000") && !listed_has(&s, "Dm_GateEnd_0000") && !listed_has(&s, "Dm_GateNul_0000"));
    CHECK(!listed_has(&s, "Dm_Table_0000"));
    /* the name must be the whole token: an event whose name is the start of a longer gated name is not gated by it; a lower case
       prefix, another separator and a prefix without a name are no gate; a token of exactly the bound gates, a name past it is no event */
    CHECK(listed_has(&s, "Dm_Prefix_0010") && !listed_has(&s, "Dm_Prefix_0010_Extra") && listed_has(&s, "Dm_Case_0000"));
    CHECK(!listed_has(&s, "Dm_NotAnEvent_0000") && !listed_has(&s, "Dm_TooLong_0000"));   /* (named by a file, but no event of the table) */
    {
        char name255[256], name256[257];
        name255[0] = 'L', memset(name255 + 1, 'x', 254), name255[255] = 0;    /* the driver's names: 255 and 256 characters */
        name256[0] = 'M', memset(name256 + 1, 'y', 255), name256[256] = 0;
        CHECK(strlen(name255) == 255 && strlen(name256) == 256);
        CHECK(!listed_has(&s, name255));                                      /* gated by a token of exactly 255 characters */
        CHECK(!listed_has(&s, name256));                                      /* past the bound: no event, never listed */
    }
    /* folders the scan does not read gate nothing (movies, sounds, UI); a file that cannot be read or decoded is counted, not guessed from */
    CHECK(listed_has(&s, "Dm_Unscanned_0000"));
    CHECK(listed_has(&s, "Dm_InBad_0000"));
    CHECK(!coop_scenes_has(&s, 0) && !coop_scenes_has(NULL, 1) && !coop_scenes_has(&(CoopScenes){0}, 1));

    /* the same tree listed the other way round: the same list and stamp (nothing depends on the order of the listing) */
    {
        CoopScenes r = {0};
        reverse_listing = 1;
        CHECK(coop_scenes_make(&files, &r, why, sizeof why) == 1 && r.n == s.n && r.stamp == s.stamp && !memcmp(r.hash, s.hash, s.n * sizeof *s.hash));
        CHECK(r.nnamed == s.nnamed && !memcmp(r.named, s.named, s.nnamed * sizeof *s.named));   /* and the same markers named */
        reverse_listing = 0;
        coop_scenes_free(&r);
        coop_scenes_free(&r);   /* (twice is safe) */
        CHECK(!r.hash && !r.n && !r.stamp && !r.named && !r.nnamed);
    }

    /* what the cached list was made from: the sizes of the files the scan reads */
    const uint32_t key = coop_scenes_key(&files);
    CHECK(key != 0 && key == coop_scenes_key(&files));
    {
        Entry *e = find("Logic/gate.ainb");
        CHECK(e != NULL);
        if (e) {
            e->size++;
            e->data = realloc(e->data, e->size);
            e->data[e->size - 1] = 0;
            CHECK(coop_scenes_key(&files) != key);   /* a patched game file is another key */
            e->size--;
        }
        e = find("Sound/ignored.bin");
        CHECK(e != NULL);
        if (e) {
            e->size++;
            e->data = realloc(e->data, e->size);
            e->data[e->size - 1] = 0;
            CHECK(coop_scenes_key(&files) == key);   /* a file of a folder the scan skips is not part of it */
            e->size--;
        }
        reverse_listing = 1;
        CHECK(coop_scenes_key(&files) == key);       /* nor is the order of the listing */
        reverse_listing = 0;
        {
            CoopSceneFiles other = files;
            other.nkinds = 1;
            CHECK(coop_scenes_key(&other) != key);   /* a list made for other kinds is another list */
            CoopSceneKind changed[3];
            memcpy(changed, kind_hash, sizeof changed);
            changed[2].own_flow = 0;
            other.kinds = changed, other.nkinds = 3;
            CHECK(coop_scenes_key(&other) != key);   /* a kind that no longer keeps its own flow's is another list */
            other.kinds = NULL, other.nkinds = 0;
            CHECK(coop_scenes_key(&other) != key && coop_scenes_key(&other) != 0);
        }
    }

    /* the cache file: written and read back; another key, damage, a short or long file, an empty list all refuse */
    {
        uint8_t *pack = NULL;
        size_t pn = 0;
        CoopScenes u = {0};
        CHECK(coop_scenes_pack(&s, key, &pack, &pn) == 1 && pn == 36 + 4 * (s.n + s.nnamed));
        CHECK(coop_scenes_unpack(pack, pn, key, &u) == 1 && u.n == s.n && u.stamp == s.stamp && u.events == s.events && u.gated == s.gated &&
              !memcmp(u.hash, s.hash, s.n * sizeof *s.hash));
        CHECK(u.nnamed == s.nnamed && u.named && !memcmp(u.named, s.named, s.nnamed * sizeof *s.named) && u.flow_only == s.flow_only);   /* the second list is kept with the first */
        coop_scenes_free(&u);
        CHECK(coop_scenes_unpack(pack, pn, key + 1, &u) == 0 && !u.hash);
        CHECK(coop_scenes_unpack(pack, pn - 1, key, &u) == 0 && coop_scenes_unpack(pack, 8, key, &u) == 0 && coop_scenes_unpack(pack, 0, key, &u) == 0);
        CHECK(coop_scenes_unpack(NULL, 40, key, &u) == 0 && coop_scenes_unpack(pack, pn, key, NULL) == 0);
        for (size_t at = 0; at < pn; at += 1 + pn / 61) {   /* a bit flipped anywhere: refused (the sum, the key, the count or the list) */
            pack[at] ^= 0x10;
            CHECK(coop_scenes_unpack(pack, pn, key, &u) == 0 && !u.hash);
            pack[at] ^= 0x10;
        }
        CHECK(coop_scenes_unpack(pack, pn, key, &u) == 1);
        coop_scenes_free(&u);
        uint8_t *big = calloc(pn + 8, 1);
        memcpy(big, pack, pn);
        CHECK(coop_scenes_unpack(big, pn + 4, key, &u) == 0);   /* a longer file than its count says */
        free(big);
        {   /* a second list that is not sorted, or holds a repeat or a zero, is not one this module made (the sum is made again so that only the order is wrong) */
            uint8_t *bad = malloc(pn);
            memcpy(bad, pack, pn);
            const size_t at = 32 + 4 * s.n;   /* the first marker, then the second */
            memcpy(bad + at, pack + at + 4, 4), memcpy(bad + at + 4, pack + at, 4);
            uint32_t sum = 2166136261u;
            for (size_t i = 0; i + 4 < pn; i++) sum = (sum ^ bad[i]) * 16777619u;
            bad[pn - 4] = (uint8_t)sum, bad[pn - 3] = (uint8_t)(sum >> 8), bad[pn - 2] = (uint8_t)(sum >> 16), bad[pn - 1] = (uint8_t)(sum >> 24);
            CHECK(s.nnamed >= 2 && coop_scenes_unpack(bad, pn, key, &u) == 0 && !u.hash && !u.named);
            free(bad);
        }
        free(pack);
        CoopScenes none = {0};
        CHECK(coop_scenes_pack(&none, key, &pack, &pn) == 0);   /* an empty list is not a result: nothing to keep */
    }

    /* the tree cannot be listed, or the table is missing or undecodable: no list, and a sentence that says why */
    {
        CoopScenes f = {0};
        list_fails = 1;
        CHECK(coop_scenes_make(&files, &f, why, sizeof why) == 0 && why[0] && !f.hash && coop_scenes_key(&files) == 0);
        list_fails = 0;
        Entry *e = find(table_path);
        CHECK(e != NULL);
        if (e) {
            const uint8_t how = e->how;
            e->how = 1;   /* the host cannot read it */
            why[0] = 0;
            CHECK(coop_scenes_make(&files, &f, why, sizeof why) == 0 && strstr(why, "EventSetting") && !f.hash);
            e->how = how;
            const uint8_t first = e->data[0];
            e->data[0] = 'X';   /* the fake frame's marker gone: it cannot be decoded */
            why[0] = 0;
            CHECK(coop_scenes_make(&files, &f, why, sizeof why) == 0 && strstr(why, "EventSetting") && !f.hash);
            e->data[0] = first;
        }
        CHECK(coop_scenes_make(&files, NULL, why, sizeof why) == 0);       /* (no output given: refused, never a crash) */
        CHECK(coop_scenes_make(&files, &f, NULL, 0) == 1 && f.n == s.n);   /* (no room for a sentence: it still works) */
        coop_scenes_free(&f);
        CHECK(coop_scenes_make(NULL, &f, why, sizeof why) == 0);
        CHECK(coop_scenes_key(NULL) == 0);
    }

    /* a file over the host's read cap is counted, not read: the scan goes on and says so */
    {
        CoopScenes c = {0};
        read_cap = 40;
        const unsigned before = read_cap_hit;
        CHECK(coop_scenes_make(&files, &c, why, sizeof why) == 0 || c.skipped > s.skipped);   /* (the table itself may be over the cap: then it is refused) */
        CHECK(read_cap_hit > before);
        read_cap = 1ull << 30;
        coop_scenes_free(&c);
    }

    /* tables the reader refuses (expected 0) or reads as far as they are sound (their events): swapped in for the table */
    for (int i = 3; i < argc; i++) {
        Entry *e = find(table_path);
        CHECK(e != NULL);
        if (!e) break;
        uint8_t *keep = e->data;
        const uint32_t keep_size = e->size;
        FILE *hf = fopen(argv[i], "rb");
        if (!hf) { fprintf(stderr, "no hostile table %s\n", argv[i]); exit(2); }
        fseek(hf, 0, SEEK_END);
        const long hn = ftell(hf);
        rewind(hf);
        e->data = malloc((size_t)hn + 4), e->size = (uint32_t)hn + 4;
        memcpy(e->data, "ZS1", 4);
        if (hn && fread(e->data + 4, 1, (size_t)hn, hf) != (size_t)hn) exit(2);
        fclose(hf);
        for (long k = 0; k < hn; k++) e->data[4 + k] ^= 0x5a;
        CoopScenes h = {0};
        const int ok = coop_scenes_make(&files, &h, why, sizeof why);
        char name[32];
        snprintf(name, sizeof name, "hostile-%d", i - 3);
        const unsigned long want = number(ex, name);   /* 0: refused, else the number of events it names */
        if (want) CHECK(ok == 1 && h.events == want && sorted_unique(&h));
        else CHECK(ok == 0 && !h.hash && why[0]);
        if (ok != (want != 0)) fprintf(stderr, "(%s: made %d, events %u, wanted %lu)\n", argv[i], ok, h.events, want);
        coop_scenes_free(&h);
        free(e->data);
        e->data = keep, e->size = keep_size;
    }

    coop_scenes_free(&s);
    free(expect.hash);
    free(expect_named.hash);
    printf("coop_scenes: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
