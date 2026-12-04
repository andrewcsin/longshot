/* The renderer's fonts from the builder, not the game (the plan's section 9, fonts): the few files of the game's RomFS the
   renderer reads at its start (the menu's fonts: Font2/Scalable's .bfotf.zs, Pack/ZsDic.pack.zs) are read by the builder
   from its own index of the .nup and handed to the renderer's process as a sealed, read-only memfd with the start message.
   The game's process is never asked for them, so a hijacked game cannot hand the renderer's font parsers its bytes.

   The pack (little-endian; builder/crates/build-core/src/render_proc.rs font_pack writes it):
       "LSFONTS1", u64 count, then count entries: u64 name length, u64 data length, the name, the data, each of the two
       padded with zeros to 8 bytes.
   Read here with every length bounded by the pack's size: a pack the builder wrote is trusted, but the reader is no less
   careful for it. C, for the role and the stub; tests/rp_font_pack_test.c. */
#pragma once
#include <stdint.h>
#include <string.h>

#define RP_FONT_PACK_MAGIC "LSFONTS1"
#define RP_FONT_PACK_MAX_FILES 256u
#define RP_FONT_PACK_MAX_NAME 512u
#define RP_FONT_PACK_MAX (64ull << 20)   /* (the builder packs at most this much) */

/* The bytes of the file named rel in the pack (n bytes at pack), or NULL (*size 0) when it holds none or is malformed */
static inline const uint8_t *rp_font_pack_find(const uint8_t *pack, uint64_t n, const char *rel, uint64_t *size) {
    *size = 0;
    if (!pack || !rel || n < 16 || n > RP_FONT_PACK_MAX || memcmp(pack, RP_FONT_PACK_MAGIC, 8)) return NULL;
    uint64_t count;
    memcpy(&count, pack + 8, 8);
    if (count > RP_FONT_PACK_MAX_FILES) return NULL;
    const size_t want = strlen(rel);
    uint64_t at = 16;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t len[2];
        if (n - at < 16) return NULL;
        memcpy(len, pack + at, 16);
        at += 16;
        if (len[0] > RP_FONT_PACK_MAX_NAME || len[1] > n) return NULL;
        const uint64_t name_room = (len[0] + 7) & ~7ull, data_room = (len[1] + 7) & ~7ull;
        if (n - at < name_room || n - at - name_room < data_room) return NULL;
        const uint8_t *name = pack + at, *data = pack + at + name_room;
        if (len[0] == want && !memcmp(name, rel, want)) {
            *size = len[1];
            return data;
        }
        at += name_room + data_room;
    }
    return NULL;
}
