/* The NVN layer's kernels (host/asm/nvn.S): the walk of a submitted recording that copies its deferred binds' arrays
   (host/nvn_native.c resolve_deferred). C and C++ */
#ifndef HOST_ASM_NVN_H
#define HOST_ASM_NVN_H

#include <stddef.h>
#include <stdint.h>
#include "../../gpu/asm/lsasm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the walk needs to know (offsets fixed: the kernel reads them) */
typedef struct {
    uint8_t *base;       /* the guest window's host address (GP(0)) */
    uint64_t end;        /* its size: a source a and its n bytes are in it when a < end and n <= end - a */
    uint64_t binds;      /* the bind ops, a bit each: their record's 64-bit word at +24 is a deferred bind's source */
    uint32_t bufs_op;    /* the one of them with ranges (16 bytes, int32 n at +20); the others: handles (8 bytes, n at +16) */
    uint32_t count;      /* the ops' count, at most 64 */
} lsasm_nvn_walk;

/* The records {op, size} from p (each size bytes, header included) walked up to the one it leaves to the caller,
   returned: END (op 0), a malformed one (size under 8 or not a multiple of 8, op count or above), or a deferred bind
   whose array it does not copy: one that would reach past its record (32 + the array's bytes over its size), or whose
   source is outside the window. On the way, each deferred bind (a bind op whose source is not 0) with n from 1 to 32
   handles (1 to 16 ranges) has its array copied from the source to the record at +32; another n copies nothing */
LSASM_ABI uint8_t *lsasm_nvn_resolve(uint8_t *p, const lsasm_nvn_walk *w);

#ifdef __cplusplus
}
#endif
#endif
