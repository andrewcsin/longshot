/* The write marks' walk (host/asm/collect.S): host/rx_backend.c collect_in's asm walk (HOS_COLLECT_ASM). C and C++ */
#ifndef HOST_ASM_COLLECT_H
#define HOST_ASM_COLLECT_H

#include <stddef.h>
#include <stdint.h>
#include "../../gpu/asm/lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The marked pages of marks[*p, p1), in ascending order: each mark taken with an exchange (a game thread may write it
   meanwhile: a vector store over the clear ones would lose its mark) and its page written to out, room of them at most.
   Returns how many were written; *p is then p1, or the marked page found with out full, its mark left (call again with
   more room). marks holds at least 32 bytes and p1 is at most its size: a range's last marks are read in one 32-byte load
   that reaches back below *p, or from marks' start (read only, the bytes outside masked off). After each page taken, the
   marks of the pages after it are read again unless the mask read before has the next page set: a mark published there
   during the walk is taken in this pass */
LSASM_ABI size_t lsasm_collect_marks(uint8_t *marks, uint64_t *p, uint64_t p1, uint32_t *out, size_t room);

#ifdef __cplusplus
}
#endif
#endif
