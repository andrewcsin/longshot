/* (longshot) The game's message files (MSBT) read and written, and the typed patches of kind "texts" (mod_patch.h) applied
   to a text archive (host/mod_text.c). Longshot's own; the bytes may come from a mod (a whole archive it serves), so nothing
   in them is trusted, and everything is bounded.

   A message file: "MsgStdBn", a byte-order mark (FF FE: little-endian; the game's are, and only those are read), u16 0,
   u8 encoding (0 UTF-8, 1 UTF-16), u8 version (3), u16 sections, u16 0, u32 file size, 10 bytes of 0. Then sections, each
   4 bytes of magic, u32 size, 8 bytes of 0, the data, padded with 0xAB to 16 bytes. The game's have two (docs/dev/reference/
   content.md): LBL1, the labels (u32 slots; slots of u32 labels and u32 offset into the section; each label u8 length, its
   bytes, u32 index of its text; a label is in slot hash % slots, hash = hash * 0x492 + byte over its bytes, 32-bit) and
   TXT2 (u32 texts, u32 offset of each into the section, the texts: in the encoding, each with its terminator, the game's
   control tags inside). A file with any other section is read (and the patch fails with why), not written: what such a
   section means for its texts is not known here.

   The text archive is a SARC of message files (Mals/<language>.Product.<n>.sarc.zs, decompressed); a texts patch names
   its message file ("file"), and its set and remove ops change labels in it. A text a set gives is plain text: its UTF-8 in
   the file's encoding with a terminator, no control tag (a line break is a line break). */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "mod_patch.h"

enum { MSBT_MAX = 16u << 20, MSBT_LABELS = 65536, MSBT_SLOTS_MAX = 4096 };

typedef struct {
    char *label;            /* NULL: a text no label names (kept as it is) */
    uint8_t *text;          /* its bytes in the file's encoding, the terminator included */
    size_t len;
} MsbtEntry;

typedef struct {
    int encoding, version;  /* 0 UTF-8, 1 UTF-16 (little-endian) */
    uint32_t slots;         /* LBL1's */
    int other;              /* a section that is not LBL1 or TXT2: the file is not written */
    MsbtEntry *v;           /* in the texts' order */
    int n, cap;
} Msbt;

/* data[0..n) read into m: 1, or 0 with *why (a constant) */
int msbt_read(const uint8_t *data, size_t n, Msbt *m, const char **why);
/* m as a message file (malloc'd), NULL when it has another section, is too large or memory ran out */
uint8_t *msbt_write(const Msbt *m, size_t *n);
void msbt_free(Msbt *m);
/* the entry of label, -1 none */
int msbt_find(const Msbt *m, const char *label);
/* label given the plain UTF-8 text (added at the end when it has none): 1, or 0 with *why */
int msbt_set(Msbt *m, const char *label, const char *text, size_t len, const char **why);
/* the hash slot of a label (LBL1's rule) */
uint32_t msbt_slot(const char *label, uint32_t slots);

/* The text archive sarc[0..n) (a decompressed SARC) with uses[0..nuses)'s texts patches applied in order, each to its own
   "file": the archive written again (malloc'd, *out_n), NULL when nothing applied. An op that does not apply is failed(use,
   op, why, ctx); *applied counts those that did */
uint8_t *mod_text_apply(const uint8_t *sarc, size_t n, const ModPatchUse *uses, int nuses, ModPatchFailed *failed, void *ctx,
                        int *applied, size_t *out_n);
