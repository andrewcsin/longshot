/* The effect resource's set-up arrays: the interface of their host kernel, vfx_create.c.
   What it computes: SPEC.md. What each argument and result means, and when a call is declined: INTERFACE.md.

   Two entry points, one per routine. Each answers the routine's work from the moment its scratch table has been
   allocated and cleared up to the point where the routine releases it (index) or reports success (entries): the
   collection of distinct keys, their sort, and (index) the placement indices. It reads guest memory through `range`,
   writes it through `store`, and writes nothing at all when it declines; the caller then runs the game's own code. */
#ifndef VFX_CREATE_H
#define VFX_CREATE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [a, a + n), or NULL when they are not all mapped (store: or when any of them lies
   in the game image). Asking reads and writes nothing and may be repeated. Guest memory is one flat mapping: within a
   range a resolver returned, host and guest addresses differ by the same amount. */
typedef void *(*CreateRange)(uint64_t a, uint64_t n);

/* Layout (SPEC.md 1): byte offsets */
#define CREATE_RECORD_SIZE 48u      /* one record of the scratch or entry table */
#define CREATE_REC_KEY 0u           /*   8 bytes: the key */
#define CREATE_REC_ITEM 40u         /*   8 bytes: the address of the item the key came from */
#define CREATE_LIST_ITEMS 0u        /* the item list: 8 bytes, the address of its first slot */
#define CREATE_LIST_COUNT 8u        /*   signed 32-bit count */
#define CREATE_LIST_STRIDE 12u      /*   signed 32-bit stride, in bytes */
#define CREATE_HEADER_DATA 0u       /* the placement array header: 8 bytes, the address of its 16-bit index array */
#define CREATE_OBJ_TABLE 88u        /* the entry owner: 8 bytes, the address of its entry table */
#define CREATE_OBJ_CAPACITY 96u     /*   unsigned 32-bit: the table's capacity in records */
#define CREATE_OBJ_READY 104u       /*   16-bit word set to 1 */
#define CREATE_OBJ_KEPT 112u        /*   signed 32-bit: the number of records kept so far */
#define CREATE_OBJ_BUSY 116u        /*   byte: 1 while the table is being built, 0 after */

/* Why a call was declined */
enum {
    CREATE_DONE = 0,   /* (not declined) */
    CREATE_RANGE,      /* a range the routine reads is not mapped */
    CREATE_STORE,      /* a range the routine writes is refused by `store` */
    CREATE_ALIAS,      /* bytes the routine writes overlap bytes it reads (SPEC.md 4) */
    CREATE_SHAPE,      /* a list or count the kernel does not answer (SPEC.md 4) */
    CREATE_NREASONS
};
#define CREATE_REASON_NAMES {"done", "range", "store", "alias", "shape"}

/* The placement index (SPEC.md 2) */
typedef struct CreateIndexCall {
    uint64_t header;      /* the placement array header */
    uint64_t list;        /* the item list */
    uint64_t table;       /* the scratch table: `count` records, just cleared to zero */
    int32_t count;        /* the item count the arrays were sized for (the list's count as the routine began) */
    CreateRange range;    /* ranges the call reads */
    CreateRange store;    /* ranges the call writes */
} CreateIndexCall;

/* The entry table (SPEC.md 3) */
typedef struct CreateEntriesCall {
    uint64_t owner;       /* the entry owner object */
    uint64_t list;        /* the item list */
    CreateRange range;    /* ranges the call reads */
    CreateRange store;    /* ranges the call writes */
} CreateEntriesCall;

/* Each returns 1 with every write of SPEC.md made and *why = CREATE_DONE, or 0 with *why set and no guest byte
   written. Neither changes the host's float environment (no float arithmetic is involved). */
int vfx_create_index(const CreateIndexCall *call, int *why);
int vfx_create_entries(const CreateEntriesCall *call, int *why);

#ifdef __cplusplus
}
#endif
#endif
