/* anim_palette.h: host kernel for the two loops of a model's skinning matrix palette (NintendoWare g3d's layout): each
   smooth-skinned matrix is a bone's world matrix times its inverse bind matrix, each rigid one the bone's world matrix as
   three rows. What it computes: SPEC.md; the contract: INTERFACE.md. */
#ifndef ANIM_PALETTE_H
#define ANIM_PALETTE_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef ANIM_MEM_DEFINED
#define ANIM_MEM_DEFINED
/* guest memory: a guest address and a byte count to a host pointer to all of those bytes, or NULL (not readable) */
typedef void *(*AnimMem)(uint64_t addr, uint64_t n);
#endif

/* The palette of the model object at guest address obj, for the palette buffer at guest address out: the matrices
   (48 bytes each, smooth ones first, then rigid ones) written to scratch (room bytes), their total size to *bytes, for
   the caller to copy to out. Reads guest memory only through mem; writes nothing in guest memory.
   1: done (*bytes = 48 x the matrix count, possibly 0); 0: declined (*bytes may be anything, out untouched). */
int anim_skin_palette(AnimMem mem, uint64_t obj, uint64_t out, uint8_t *scratch, size_t room, uint32_t *bytes);

#ifdef __cplusplus
}
#endif
#endif
