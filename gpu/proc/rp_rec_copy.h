/* The renderer process split's rule 0 for recordings (the plan's section 9): a submit names its recordings as offsets into
   the render arena, never as pointers; the renderer range-checks each offset, copies the recording (host/nvn_native.c's
   copy_prefix and the ops after it) into its own memory once, and hands the replay only that copy. The game can write the
   arena at any moment, so nothing read from it is read twice: the prefix is read once, the copy's prefix is written from
   what was read, and stream_check (gpu/vk/stream_check.h) then walks the copy alone.

   In one process none of this runs: the replay takes the host's copies as they are. Shared by gpu/proc/rp_custom.c and
   its tests (tests/rp_rec_copy_test.c). */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define RP_REC_MAGIC 0x59504f43444d43ull   /* host/nvn_native.c COPY_MAGIC ("CMDCOPY") */
#define RP_REC_PREFIX 24u                  /* copy_prefix: magic, bytes (prefix included), cls */
#define RP_REC_MAX (1ull << 32)            /* stream_check.h kRecCopyMax */
#define RP_REC_NONE UINT64_MAX             /* (on the wire: a handle outside the arena, refused by the renderer) */

/* the game's side: a handle (a host address in the arena, or 0) as its offset from the arena's base */
static inline uint64_t rp_rec_offset(uint64_t handle, uint64_t base, uint64_t size) {
    if (!handle) return 0;
    return handle > base && handle - base < size ? handle - base : RP_REC_NONE;
}

/* The renderer's side: the recording at offset off of an arena whose first top bytes are handed out (head bytes of them
   the arena's head, never a recording), copied into a block of its own (*block, malloc'd, the prefix first). Returns the
   copy's first op (block + RP_REC_PREFIX), or NULL when the offset or the prefix there is not a recording's: misaligned,
   in the head, past top, a wrong magic, a length under a header's or past top. 0 is none (NULL, *block NULL). */
static inline const uint8_t *rp_rec_copy(const uint8_t *base, uint64_t head, uint64_t top, uint64_t off, uint8_t **block) {
    *block = NULL;
    if (!off || (off & 7) || off < head + RP_REC_PREFIX || off > top) return NULL;
    uint64_t pre[3];
    memcpy(pre, base + off - RP_REC_PREFIX, sizeof pre);   /* (read once: magic, bytes, cls) */
    const uint64_t bytes = pre[1];
    if (pre[0] != RP_REC_MAGIC || bytes < RP_REC_PREFIX + 8 || bytes > RP_REC_MAX) return NULL;
    if (bytes - RP_REC_PREFIX > top - off) return NULL;
    uint8_t *b = (uint8_t *)malloc((size_t)bytes);
    if (!b) return NULL;
    memcpy(b + RP_REC_PREFIX, base + off, (size_t)(bytes - RP_REC_PREFIX));
    memcpy(b, pre, sizeof pre);   /* (the prefix as checked, whatever the arena holds now) */
    *block = b;
    return b + RP_REC_PREFIX;
}
