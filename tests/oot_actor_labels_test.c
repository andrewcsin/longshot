/* tests/test_oot_actor_labels.py: the pure pieces of the bridge's `actors` and `labels` (host/oot_actor_labels.h), no game: the
   name-prefix filter (parsing, refusals, matching with case ignored), the placement hash's JSON and the label's text (a placed
   actor's hash, all ones and 0 for actors made at run time, one not read), and the nearest-first order. */
#include "oot_actor_labels.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int failed;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) failed++, printf("FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } while (0)

int main(void) {
    OotAlPrefixes f;
    char text[400];
    /* parsing: commas and spaces, lower case, none at all */
    CHECK(oot_al_prefixes_parse("Enemy_,Obj_ Npc_", &f) && f.n == 3 && !strcmp(f.p[0], "enemy_") && !strcmp(f.p[2], "npc_"));
    oot_al_prefixes_text(&f, text, sizeof text);
    CHECK(!strcmp(text, "enemy_,obj_,npc_"));
    CHECK(oot_al_prefixes_parse("", &f) && f.n == 0);
    CHECK(oot_al_prefixes_parse(NULL, &f) && f.n == 0);
    CHECK(oot_al_prefixes_parse(" , ,", &f) && f.n == 0);
    oot_al_prefixes_text(&f, text, sizeof text);
    CHECK(!strcmp(text, ""));
    /* refusals leave the filter empty */
    CHECK(!oot_al_prefixes_parse("Enemy_|x", &f) && f.n == 0);
    CHECK(!oot_al_prefixes_parse("a\"b", &f) && f.n == 0);
    CHECK(!oot_al_prefixes_parse("a,b,c,d,e,f,g,h,i", &f) && f.n == 0);
    CHECK(oot_al_prefixes_parse("a,b,c,d,e,f,g,h", &f) && f.n == 8);
    CHECK(!oot_al_prefixes_parse("abcdefghijabcdefghijabcdefghijab", &f));   /* (32 characters) */
    CHECK(oot_al_prefixes_parse("abcdefghijabcdefghijabcdefghija", &f) && f.n == 1);   /* (31) */
    /* matching: a start of the name, case ignored; empty matches all */
    oot_al_prefixes_parse("Enemy_,obj_", &f);
    CHECK(oot_al_prefix_match(&f, "Enemy_Stalfos"));
    CHECK(oot_al_prefix_match(&f, "OBJ_TimeTemple_Door_A_01"));
    CHECK(!oot_al_prefix_match(&f, "Npc_Saria"));
    CHECK(!oot_al_prefix_match(&f, "Land_Enemy_"));
    CHECK(!oot_al_prefix_match(&f, "Enemy"));
    CHECK(!oot_al_prefix_match(&f, ""));
    oot_al_prefixes_parse("", &f);
    CHECK(oot_al_prefix_match(&f, "anything"));
    /* the hash: placed, run time (all ones), 0, not read */
    char hex[24], dec[24];
    oot_al_hash_json(1, 0xd58e09336f178d5fULL, hex, dec);
    CHECK(!strcmp(hex, "\"0xd58e09336f178d5f\"") && !strcmp(dec, "\"15388247093283360095\""));
    oot_al_hash_json(1, 0x45df9e40cbbe7c1ULL, hex, dec);   /* (no leading zeros, as %#llx) */
    CHECK(!strcmp(hex, "\"0x45df9e40cbbe7c1\"") && !strcmp(dec, "\"314682306847303617\""));
    oot_al_hash_json(1, ~0ULL, hex, dec);
    CHECK(!strcmp(hex, "\"0xffffffffffffffff\"") && !strcmp(dec, "null"));
    oot_al_hash_json(1, 0, hex, dec);
    CHECK(!strcmp(hex, "\"0\"") && !strcmp(dec, "null"));
    oot_al_hash_json(0, 0x1234, hex, dec);
    CHECK(!strcmp(hex, "null") && !strcmp(dec, "null"));
    CHECK(oot_al_placed(1, 5) && !oot_al_placed(0, 5) && !oot_al_placed(1, ~0ULL) && !oot_al_placed(1, 0));
    /* the label's text */
    oot_al_label_text("Obj_TimeTemple_WarpPoint_A_01", 1, 0xd58e09336f178d5fULL, 1, text, 96);
    CHECK(!strcmp(text, "Obj_TimeTemple_WarpPoint_A_01  0xd58e09336f178d5f"));
    oot_al_label_text("Obj_TimeTemple_WarpPoint_A_01", 1, 0xd58e09336f178d5fULL, 0, text, 96);
    CHECK(!strcmp(text, "Obj_TimeTemple_WarpPoint_A_01"));
    oot_al_label_text("Enemy_Stalfos", 1, ~0ULL, 1, text, 96);
    CHECK(!strcmp(text, "Enemy_Stalfos"));
    oot_al_label_text("Enemy_Stalfos", 0, 0, 1, text, 96);
    CHECK(!strcmp(text, "Enemy_Stalfos"));
    {   /* (a 63-character name with a hash fits the renderer's 96) */
        char name[64];
        memset(name, 'A', 63), name[63] = 0;
        oot_al_label_text(name, 1, ~1ULL, 1, text, 96);
        CHECK(strlen(text) == 63 + 2 + 18);
    }
    {   /* (formats, the names table and the label's text with them) */
        char t[96];
        const uint64_t big = 18446744073709551000ULL;   /* (20 digits) */
        const uint64_t id = 2527478394367885385ULL;
        CHECK(oot_al_format_parse("hex") == OOT_AL_FMT_HEX && oot_al_format_parse("DEC") == OOT_AL_FMT_DEC && oot_al_format_parse("Both") == OOT_AL_FMT_BOTH);
        CHECK(oot_al_format_parse("octal") < 0 && oot_al_format_parse("") < 0 && oot_al_format_parse(NULL) < 0 && oot_al_format_parse("hexhexhex") < 0);
        oot_al_label_text2("Obj_Pot", 1, id, 1, OOT_AL_FMT_DEC, NULL, t, sizeof t);
        CHECK(!strcmp(t, "Obj_Pot  2527478394367885385"));
        snprintf(text, sizeof text, "Obj_Pot  %#llx", (unsigned long long)id);
        oot_al_label_text2("Obj_Pot", 1, id, 1, OOT_AL_FMT_HEX, NULL, t, sizeof t);
        CHECK(!strcmp(t, text));
        snprintf(text, sizeof text, "Obj_Pot  %#llx %llu", (unsigned long long)id, (unsigned long long)id);
        oot_al_label_text2("Obj_Pot", 1, id, 1, OOT_AL_FMT_BOTH, NULL, t, sizeof t);
        CHECK(!strcmp(t, text));
        oot_al_label_text2("Obj_Pot", 1, big, 1, OOT_AL_FMT_DEC, NULL, t, sizeof t);
        CHECK(!strcmp(t, "Obj_Pot  18446744073709551000"));
        {   /* (a 63-character name with both spellings: the name is cut with .. and the ids stay whole, the label under 96) */
            char name[64];
            memset(name, 'A', 63), name[63] = 0;
            oot_al_label_text2(name, 1, big, 1, OOT_AL_FMT_BOTH, NULL, t, sizeof t);
            snprintf(text, sizeof text, "  %#llx %llu", (unsigned long long)big, (unsigned long long)big);
            CHECK(strlen(t) == 95 && !strcmp(t + 95 - strlen(text), text) && !strncmp(t + 95 - strlen(text) - 2, "..", 2));
            oot_al_label_text2(name, 1, big, 1, OOT_AL_FMT_DEC, NULL, t, sizeof t);
            CHECK(strlen(t) == 63 + 2 + 20 && !strcmp(t + 65, "18446744073709551000"));
        }
        /* the table: both spellings of a key, the text after the id, the name left out */
        static OotAlNames names;
        char err[96];
        CHECK(oot_al_names_parse("{\"2527478394367885385\": \"Kokiri Forest chest\", \"0xDD6C787C57DF2A6B\" : \"Spirit \\\"stone\\\" \\u0041\", \"7\":\"x\"}", &names, err));
        CHECK(names.n == 3 && !strcmp(oot_al_names_find(&names, id), "Kokiri Forest chest"));
        CHECK(!strcmp(oot_al_names_find(&names, 0xdd6c787c57df2a6bULL), "Spirit \"stone\" A") && !strcmp(oot_al_names_find(&names, 15955260055312345707ULL), "Spirit \"stone\" A"));
        CHECK(!oot_al_names_find(&names, 8) && !oot_al_names_find(&names, 0));
        oot_al_label_text2("Chest_Normal", 1, id, 1, OOT_AL_FMT_DEC, &names, t, sizeof t);
        CHECK(!strcmp(t, "2527478394367885385 Kokiri Forest chest"));
        oot_al_label_text2("Chest_Normal", 1, id, 1, OOT_AL_FMT_HEX, &names, t, sizeof t);
        snprintf(text, sizeof text, "%#llx Kokiri Forest chest", (unsigned long long)id);
        CHECK(!strcmp(t, text));
        oot_al_label_text2("Chest_Normal", 1, id, 0, OOT_AL_FMT_DEC, &names, t, sizeof t);   /* (ids off: the text alone) */
        CHECK(!strcmp(t, "Kokiri Forest chest"));
        oot_al_label_text2("Chest_Normal", 1, 99, 1, OOT_AL_FMT_DEC, &names, t, sizeof t);   /* (a hash not in the table: as usual) */
        CHECK(!strcmp(t, "Chest_Normal  99"));
        oot_al_label_text2("Enemy_Spawned", 1, ~0ULL, 1, OOT_AL_FMT_DEC, &names, t, sizeof t);   /* (run-time: the name) */
        CHECK(!strcmp(t, "Enemy_Spawned"));
        oot_al_label_text2("Enemy_Spawned", 0, 7, 1, OOT_AL_FMT_DEC, &names, t, sizeof t);   /* (hash 7 is in the table, but this one was not read) */
        CHECK(!strcmp(t, "Enemy_Spawned"));
        {   /* (long text: cut at 72 characters, ending ..; the 20-digit id kept whole) */
            static OotAlNames longer;
            char json[300];
            snprintf(json, sizeof json, "{\"%llu\": \"%0100d\"}", (unsigned long long)big, 0);
            CHECK(oot_al_names_parse(json, &longer, err) && strlen(oot_al_names_find(&longer, big)) == OOT_AL_NAME_LEN - 1);
            oot_al_label_text2("N", 1, big, 1, OOT_AL_FMT_DEC, &longer, t, sizeof t);
            CHECK(strlen(t) == OOT_AL_SHOW && !strncmp(t, "18446744073709551000 0000", 25) && !strcmp(t + OOT_AL_SHOW - 2, ".."));
        }
        {   /* (TSV: the text already starts with the id: not repeated; CRLF, comments, blank lines) */
            static OotAlNames tsv;
            CHECK(oot_al_names_load("# ids\r\n2527478394367885385\t2527478394367885385 Forest chest\r\n\r\n0xdd6c787c57df2a6b\tSpirit stone\n7\t\n", &tsv, err));
            CHECK(tsv.n == 3 && !strcmp(oot_al_names_find(&tsv, 2527478394367885385ULL), "2527478394367885385 Forest chest") && !strcmp(oot_al_names_find(&tsv, 7), ""));
            oot_al_label_text2("Chest", 1, 2527478394367885385ULL, 1, OOT_AL_FMT_DEC, &tsv, t, sizeof t);
            CHECK(!strcmp(t, "2527478394367885385 Forest chest"));
            oot_al_label_text2("Chest", 1, 99, 1, OOT_AL_FMT_DEC, &tsv, t, sizeof t);   /* (no such key: the name) */
            CHECK(!strcmp(t, "Chest  99"));
            oot_al_label_text2("Pillar", 1, 0xdd6c787c57df2a6bULL, 1, OOT_AL_FMT_DEC, &tsv, t, sizeof t);   /* (hex key, text without the id: the id added) */
            CHECK(!strcmp(t, "15955260055312345707 Spirit stone"));
            CHECK(!oot_al_names_load("12 no tab", &tsv, err) && tsv.n == 0 && strstr(err, "line 1"));
            CHECK(!oot_al_names_load("5\tok\nzz\tbad", &tsv, err) && strstr(err, "line 2"));
            CHECK(oot_al_names_load("", &tsv, err) && tsv.n == 0 && oot_al_names_load("{}", &tsv, err));
        }
        /* refused tables: left empty, a reason given */
        const char *bad[] = {"[]", "{\"abc\": \"x\"}", "{\"5\": 3}", "{\"0\": \"x\"}", "{\"18446744073709551616\": \"x\"}", "{\"5\": \"x\"} trailing",
                             "{\"5\": \"x\",}", "{\"5\": \"unclosed}", "{\"5\" \"x\"}", "{\"0x\": \"x\"}", "{\"18446744073709551615\": \"x\"}", ""};
        for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) CHECK(!oot_al_names_parse(bad[k], &names, err) && names.n == 0 && err[0]);
        CHECK(oot_al_names_parse("{}", &names, err) && names.n == 0);
        CHECK(oot_al_names_parse("\xEF\xBB\xBF {\"5\": \"b\", \"5\": \"c\"}\n", &names, err) && names.n == 1 && !strcmp(oot_al_names_find(&names, 5), "c"));
        for (int count = OOT_AL_NAMES_MAX; count <= OOT_AL_NAMES_MAX + 1; count++) {   /* (the most entries, then one more refused) */
            static char big_json[OOT_AL_NAMES_MAX * 40 + 100];
            size_t o = 0;
            big_json[o++] = '{';
            for (int k = 1; k <= count; k++) o += (size_t)snprintf(big_json + o, sizeof big_json - o, "%s\"%d\":\"n%d\"", k > 1 ? "," : "", k * 7, k);
            big_json[o++] = '}', big_json[o] = 0;
            if (count == OOT_AL_NAMES_MAX) {
                CHECK(oot_al_names_parse(big_json, &names, err) && names.n == OOT_AL_NAMES_MAX);
                int all = 1;
                for (int k = 1; k <= OOT_AL_NAMES_MAX; k++) all = all && oot_al_names_find(&names, (uint64_t)k * 7) != NULL;
                CHECK(all && !oot_al_names_find(&names, 3));
            } else CHECK(!oot_al_names_parse(big_json, &names, err) && names.n == 0);
        }
    }
    /* nearest first, ties by index */
    OotAlNear v[6] = {{9.0f, 0}, {1.0f, 1}, {4.0f, 2}, {1.0f, 3}, {0.0f, 4}, {1e30f, 5}};
    oot_al_sort(v, 6);
    CHECK(v[0].i == 4 && v[1].i == 1 && v[2].i == 3 && v[3].i == 2 && v[4].i == 0 && v[5].i == 5);
    oot_al_sort(v, 0);
    oot_al_sort(v, 1);
    CHECK(v[0].i == 4);
    {   /* the picture's place: the camera at 0 looking down -z, 50 degrees vertically, 16:9 */
        const float view[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, fov = 0.872665f, aspect = 16.0f / 9.0f;
        float u, w, depth, dist, lift;
        CHECK(oot_al_project(view, fov, aspect, 0, 0, -10, &u, &w, &depth, &dist) && fabsf(u - 0.5f) < 1e-5f && fabsf(w - 0.5f) < 1e-5f &&
              fabsf(depth - 10) < 1e-4f);
        CHECK(oot_al_project(view, fov, aspect, 0, 1, -10, &u, &w, &depth, &dist) && w < 0.5f);   /* (up is up the picture) */
        CHECK(oot_al_project(view, fov, aspect, 1, 0, -10, &u, &w, &depth, &dist) && u > 0.5f);   /* (right is right) */
        CHECK(!oot_al_project(view, fov, aspect, 0, 0, 10, &u, &w, &depth, &dist));   /* (behind the eye) */
        CHECK(!oot_al_project(view, 0, aspect, 0, 0, -10, &u, &w, &depth, &dist));
        /* the label's point: the preferred lift when it is in the picture */
        CHECK(oot_al_anchor(view, fov, aspect, 0, -1, -10, 60, &u, &w, &lift) == OOT_AL_IN && lift == OOT_AL_LIFT);
        /* feet below the picture, the body in it: a higher point (1.5 m here) */
        CHECK(oot_al_anchor(view, fov, aspect, 0, -6.0f, -10, 60, &u, &w, &lift) == OOT_AL_IN && lift == 1.5f && w <= 1.0f);
        /* nothing in the picture but near it: clamped to the edge */
        CHECK(oot_al_anchor(view, fov, aspect, 0, -10, -10, 60, &u, &w, &lift) == OOT_AL_EDGE && w == 0.98f);
        CHECK(oot_al_anchor(view, fov, aspect, -12, 0, -5, 60, &u, &w, &lift) == OOT_AL_OFF);   /* (far off to the side) */
        CHECK(oot_al_anchor(view, fov, aspect, 0, 0, 10, 60, &u, &w, &lift) == OOT_AL_OFF);   /* (behind) */
        CHECK(oot_al_anchor(view, fov, aspect, 0, 0, -70, 60, &u, &w, &lift) == OOT_AL_OFF);   /* (beyond the range from the eye) */
        /* a turned camera: yaw 90 degrees (looking down -x) sees a point at -x in the middle */
        const float turned[12] = {0, 0, -1, 0, 0, 1, 0, 0, 1, 0, 0, 0};
        CHECK(oot_al_project(turned, fov, aspect, -10, 0, 0, &u, &w, &depth, &dist) && fabsf(u - 0.5f) < 1e-5f && fabsf(depth - 10) < 1e-4f);
    }
    {   /* (label colours: the kind from real names, the palette, #rrggbb and kind names, the table's colour per hash, named only) */
        static const struct { const char *name; int kind; } k[] = {
            {"Obj_TBox_A_01", OOT_AL_K_CHEST}, {"Obj_TBox_A_02_NoBake", OOT_AL_K_CHEST}, {"Obj_TBox_GlassTruth_A_01", OOT_AL_K_CHEST},
            {"Obj_Pot_A_01", OOT_AL_K_POT}, {"Obj_Pot_A_06_Dream", OOT_AL_K_POT}, {"Obj_Plant_Grass_A_01", OOT_AL_K_GRASS},
            {"Obj_Plant_Grass_A_01_Respawn", OOT_AL_K_GRASS}, {"Enemy_Skulltula_Gold", OOT_AL_K_GS}, {"Enemy_Skulltula_Gold_e916", OOT_AL_K_GS},
            {"Enemy_Skulltula_Gold_AppearPopOut", OOT_AL_K_GS}, {"Item_Token_Gold", OOT_AL_K_GS}, {"Item_Token_Gerudo", OOT_AL_K_ITEM},
            {"Enemy_Skulltula", OOT_AL_K_ENEMY}, {"Enemy_Skulltula_Truth", OOT_AL_K_ENEMY}, {"Enemy_Stalfos", OOT_AL_K_ENEMY},
            {"Obj_Heart", OOT_AL_K_HEART}, {"Obj_Heart_Piece", OOT_AL_K_HEART}, {"Obj_Heart_Container", OOT_AL_K_HEART},
            {"Obj_Rupee_Green", OOT_AL_K_ITEM}, {"Obj_RupeeToken_Silver", OOT_AL_K_ITEM}, {"Item_Bomb", OOT_AL_K_ITEM},
            {"Item_Arrow_Fire", OOT_AL_K_ITEM}, {"Npc_Navi", OOT_AL_K_NPC}, {"Npc_Kokiri_Saria_Child", OOT_AL_K_NPC},
            {"Obj_LiftRock_A_01", OOT_AL_K_OBJECT}, {"Obj_silverRupeeCounter", OOT_AL_K_OBJECT}, {"Obj_MovableBox_A_01", OOT_AL_K_OBJECT},
            {"Land_Kokiri_DekuTree_A_04", OOT_AL_K_SCENERY}, {"Land_SkulltulaGold_SpiderWeb_A_01", OOT_AL_K_SCENERY}, {"AreaWater_A_01", OOT_AL_K_SCENERY},
            {"obj_tbox_a_01", OOT_AL_K_CHEST}, {"Spotlight_Foo", OOT_AL_K_OBJECT}, {"", OOT_AL_K_OBJECT}};
        for (size_t i = 0; i < sizeof k / sizeof *k; i++)
            if (oot_al_kind(k[i].name) != k[i].kind) failed++, printf("FAIL: kind of %s is %s, not %s\n", k[i].name, oot_al_kind_name(oot_al_kind(k[i].name)), oot_al_kind_name(k[i].kind));
        CHECK(oot_al_kind(NULL) == OOT_AL_K_OBJECT);
        CHECK(oot_al_kind_color(OOT_AL_K_CHEST) == (OOT_AL_COLOR_SET | 0xf5c542) && oot_al_kind_color(OOT_AL_K_SCENERY) == (OOT_AL_COLOR_SET | 0x78909c));
        CHECK(oot_al_kind_color(OOT_AL_K_GS) == (OOT_AL_COLOR_SET | 0xe0463c) && oot_al_kind_color(OOT_AL_K_NPC) == (OOT_AL_COLOR_SET | 0xb48cf2));
        unsigned c = 0;
        CHECK(oot_al_color_parse("#f5C542", &c) && c == (OOT_AL_COLOR_SET | 0xf5c542));
        CHECK(oot_al_color_parse("00ff00", &c) && c == (OOT_AL_COLOR_SET | 0x00ff00));
        CHECK(oot_al_color_parse(" Pot ", &c) && c == oot_al_kind_color(OOT_AL_K_POT));
        CHECK(oot_al_color_parse("GS", &c) && c == oot_al_kind_color(OOT_AL_K_GS));
        CHECK(!oot_al_color_parse("#12345", &c) && !oot_al_color_parse("#12345g", &c) && !oot_al_color_parse("red", &c) && !oot_al_color_parse("", &c) && !oot_al_color_parse(NULL, &c));
        CHECK(oot_al_colors_parse("kind") == OOT_AL_COLORS_KIND && oot_al_colors_parse("OFF") == OOT_AL_COLORS_OFF && oot_al_colors_parse("on") < 0 && oot_al_colors_parse(NULL) < 0);
        static OotAlNames t;
        char err[96];
        CHECK(oot_al_names_load("# c\r\n5\tChest A\t#f5c542\r\n6\tA pot\tpot\n7\tno colour\n8\tempty\t\n9\tx\tgs\ty\n", &t, err) && t.n == 5);
        CHECK(!strcmp(oot_al_names_find(&t, 5), "Chest A") && oot_al_names_color(&t, 5) == (OOT_AL_COLOR_SET | 0xf5c542));
        CHECK(!strcmp(oot_al_names_find(&t, 6), "A pot") && oot_al_names_color(&t, 6) == oot_al_kind_color(OOT_AL_K_POT));
        CHECK(!strcmp(oot_al_names_find(&t, 7), "no colour") && oot_al_names_color(&t, 7) == 0 && oot_al_names_color(&t, 8) == 0 && oot_al_names_color(&t, 99) == 0);
        CHECK(oot_al_names_color(&t, 9) == oot_al_kind_color(OOT_AL_K_GS) && !strcmp(oot_al_names_find(&t, 9), "x"));
        CHECK(!oot_al_names_load("5\tx\tred\n", &t, err) && strstr(err, "line 1") && strstr(err, "color") && t.n == 0);
        CHECK(!oot_al_names_load("5\tx\t#12345\n", &t, err));
        CHECK(oot_al_names_load("{\"5\": {\"text\": \"Chest A\", \"color\": \"#F5C542\"}, \"0x6\": {\"color\": \"pot\", \"text\": \"A pot\"}, \"7\": \"plain\", \"8\": {\"text\": \"t only\"}, \"10\": {}}", &t, err) && t.n == 5);
        CHECK(!strcmp(oot_al_names_find(&t, 5), "Chest A") && oot_al_names_color(&t, 5) == (OOT_AL_COLOR_SET | 0xf5c542));
        CHECK(oot_al_names_color(&t, 6) == oot_al_kind_color(OOT_AL_K_POT) && !strcmp(oot_al_names_find(&t, 6), "A pot"));
        CHECK(oot_al_names_color(&t, 7) == 0 && oot_al_names_color(&t, 8) == 0 && !strcmp(oot_al_names_find(&t, 8), "t only") && !strcmp(oot_al_names_find(&t, 10), ""));
        CHECK(oot_al_names_load("{\"5\": {\"text\": \"a\", \"color\": \"red\"}}", &t, err) == 0 && strstr(err, "color") && t.n == 0);
        CHECK(!oot_al_names_load("{\"5\": {\"text\": \"a\", \"colour\": \"#ffffff\"}}", &t, err) && strstr(err, "only text and color"));
        CHECK(!oot_al_names_load("{\"5\": {\"text\": 3}}", &t, err) && !oot_al_names_load("{\"5\": {\"text\": \"a\"", &t, err));
        CHECK(oot_al_names_load("5\tChest\t#112233\n6\tPot\n", &t, err));
        CHECK(oot_al_names_set(&t, 5, "again") && oot_al_names_color(&t, 5) == 0);   /* (a replaced entry loses its colour) */
        CHECK(oot_al_names_set_color(&t, 5, "again", OOT_AL_COLOR_SET | 0xabcdef) && oot_al_names_color(&t, 5) == (OOT_AL_COLOR_SET | 0xabcdef));
        /* the label's colour: the table wins for a placed hash; else the kind; off: none; a run-time actor never takes a table colour */
        CHECK(oot_al_label_color("Obj_Pot_A_01", 1, 5, OOT_AL_COLORS_KIND, &t) == (OOT_AL_COLOR_SET | 0xabcdef));
        CHECK(oot_al_label_color("Obj_Pot_A_01", 1, 6, OOT_AL_COLORS_KIND, &t) == oot_al_kind_color(OOT_AL_K_POT));
        CHECK(oot_al_label_color("Obj_TBox_A_01", 1, 77, OOT_AL_COLORS_KIND, &t) == oot_al_kind_color(OOT_AL_K_CHEST));
        CHECK(oot_al_label_color("Obj_TBox_A_01", 1, 5, OOT_AL_COLORS_OFF, &t) == 0);
        CHECK(oot_al_label_color("Enemy_Stalfos", 1, ~0ULL, OOT_AL_COLORS_KIND, &t) == oot_al_kind_color(OOT_AL_K_ENEMY));
        CHECK(oot_al_label_color("Enemy_Stalfos", 1, 5, OOT_AL_COLORS_KIND, NULL) == oot_al_kind_color(OOT_AL_K_ENEMY));
        CHECK(oot_al_is_named(&t, 1, 5) && oot_al_is_named(&t, 1, 6) && !oot_al_is_named(&t, 1, 77) && !oot_al_is_named(&t, 0, 5) && !oot_al_is_named(&t, 1, ~0ULL) && !oot_al_is_named(NULL, 1, 5));
    }
    if (failed) {
        printf("%d check(s) failed\n", failed);
        return 1;
    }
    printf("PASS: oot_actor_labels (prefixes, hashes, label text, formats, names table, colours, nearest first, the picture's place)\n");
    return 0;
}
