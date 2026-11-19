/* (longshot) The names of the lights the map-lights feed puts in a scene's placement file, ONE definition for the feed (host/map_lights_build.c) and for the
   editor's side (the live writes find a light's object through the game's second search table by the hash of its SearchHash name). Header only, plain C,
   no other include than <stdint.h>, <stdio.h> and <string.h>: the editor's C++ includes it as it is.

     a light the user made, id "u3" in scene "KokiriForest_Child"   ML_KokiriForest_Child_u3
     the spares: 16 spots, 16 points a scene, nn from 00             ML_KokiriForest_Child_SpareSpot00 ... SpareSpot15, ML_..._SparePoint00 ... 15

   The hash is MurmurHash3 (x86, 32 bit, seed 0) of the name's bytes: what the game's manager keeps in its second search table for a light's
   SearchHash (docs/development.md, "Feeding the editor's lights to the game"). A scene's name is what the game calls the map (its settings file's name). */
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define ML_SPARES 16           /* spares of each kind in every scene's placement file */
#define ML_NAME_MAX 160        /* the longest name (a buffer of this size always holds one) */
#define ML_ID_MAX 24           /* the longest editor id the feed takes (its names must fit the size reserved for the placement file) */

/* MurmurHash3 x86_32, seed 0, of a text */
static inline uint32_t ml_name_hash(const char *s) {
    const uint8_t *p = (const uint8_t *)s;
    const size_t n = strlen(s);
    uint32_t h = 0;
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t k = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24;
        k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u;
        h ^= k, h = h << 13 | h >> 19, h = h * 5 + 0xe6546b64u;
    }
    uint32_t k = 0;
    switch (n & 3) {
    case 3: k ^= (uint32_t)p[i + 2] << 16; /* fall through */
    case 2: k ^= (uint32_t)p[i + 1] << 8; /* fall through */
    case 1:
        k ^= p[i];
        k *= 0xcc9e2d51u, k = k << 15 | k >> 17, k *= 0x1b873593u;
        h ^= k;
    }
    h ^= (uint32_t)n;
    h ^= h >> 16, h *= 0x85ebca6bu, h ^= h >> 13, h *= 0xc2b2ae35u, h ^= h >> 16;
    return h;
}

/* The SearchHash name of the light the editor calls `id` in `scene`; its hash when hash is not NULL. 1, or 0 when it does not fit out */
static inline int ml_name_user(const char *scene, const char *id, char *out, size_t cap, uint32_t *hash) {
    if ((size_t)snprintf(out, cap, "ML_%s_%s", scene, id) >= cap) return 0;
    if (hash) *hash = ml_name_hash(out);
    return 1;
}

/* The name of spare number n (0 to ML_SPARES - 1) of a kind (spot 1, point 0) in `scene` */
static inline int ml_name_spare(const char *scene, int spot, int n, char *out, size_t cap, uint32_t *hash) {
    if (n < 0 || n >= ML_SPARES || (size_t)snprintf(out, cap, "ML_%s_Spare%s%02d", scene, spot ? "Spot" : "Point", n) >= cap) return 0;
    if (hash) *hash = ml_name_hash(out);
    return 1;
}
