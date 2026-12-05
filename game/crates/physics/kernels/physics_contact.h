/* The contact set-up of the physics solver answered on the host with the game's exact bits: the interface of its kernel,
   physics_contact.c. What it computes: SPEC.md. What each argument and result means, and when a call is declined:
   INTERFACE.md.

   A kernel reads guest memory only through the call's resolver, and never writes guest memory: it returns the stores
   to make, and the caller makes them. A declined call returns nothing to store; the caller then runs the game's own
   code. */
#ifndef PHYSICS_CONTACT_H
#define PHYSICS_CONTACT_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* The host pointer of guest bytes [a, a + n), or NULL when they are not all mapped. Asking reads nothing. Guest memory
   is one flat mapping: within a range it returned, host and guest addresses differ by the same amount. */
typedef void *(*ContactRange)(uint64_t a, uint64_t n);

/* Why a call was declined (when several reasons apply, any one of them) */
enum {
    CONTACT_DONE = 0,   /* (not declined) */
    CONTACT_RANGE,      /* a range the call reads is not mapped */
    CONTACT_STORE,      /* a range the call writes is not mapped, or lies (in part) in the game image */
    CONTACT_ALIAS,      /* two ranges overlap where SPEC.md 1.4 forbids it */
    CONTACT_COUNT,      /* the manifold's point count is not 1, 2, 3 or 4 */
    CONTACT_MODIFIER,   /* the world's contact modifiers apply to this pair (SPEC.md 1.5) */
    CONTACT_VALUE,      /* a value outside the class SPEC.md 1.3 allows */
    CONTACT_NREASONS
};
#define CONTACT_REASON_NAMES {"done", "range", "store", "alias", "count", "modifier", "value"}

/* The call's arguments (SPEC.md section 1). Every address is a guest address. */
typedef struct ContactCall {
    uint64_t step;          /* the solver step's constants S */
    uint64_t manifold;      /* the contact manifold M */
    uint64_t pair;          /* the body pair P */
    uint64_t masses;        /* the masses block T (it holds the address of the pair's cache) */
    uint64_t body_a;        /* body A's pointer pair: the body's address, then its motion's (2 x 8 bytes) */
    uint64_t body_b;        /* body B's pointer pair */
    uint64_t out;           /* the solver record to build */
    uint64_t stack;         /* the stack address at entry; the routine's own frame is the 0x1e0 bytes below it */
    uint32_t one_body;      /* 1 when only body A moves (no body B terms), else 0 */
    uint32_t solver_bits;   /* two bits for the record's byte 6 (0 to 3) */
    uint32_t impulse_sum;   /* the float s (its binary32 bits): the caller's sum of the pair's last impulses */
    /* The six stack arguments, as values (the kernel does not read them from the stack): */
    uint32_t record_flag;   /* a byte: bit 0 is the record's flag bit 0 */
    uint32_t extras;        /* a byte: the extras mask */
    uint32_t friction;      /* a byte: the friction kind; 0 = no friction rows */
    uint32_t flag_12;       /* a byte: bit 0 is the record's flag bit 12 */
    uint32_t block_size;    /* a 32-bit word: the record's size in bytes */
    int fz;                 /* 1 when the call runs with flush-to-zero on, else 0 */
    ContactRange range;     /* ranges the call reads */
    ContactRange store;     /* ranges the call writes: NULL when not all mapped or when any byte lies in the game image */
} ContactCall;

/* One store: len bytes from bytes[off] to guest address at. */
typedef struct ContactStore {
    uint64_t at;
    uint32_t len, off;
} ContactStore;

#define CONTACT_MAX_STORES 16
#define CONTACT_STORE_BYTES 1024

/* What a done call leaves: the memory it writes, as a list of stores the caller makes in order. Together the stores
   cover exactly the bytes the routine writes, each byte once (SPEC.md 9). The routine returns no value. */
typedef struct ContactOut {
    int nstores;
    ContactStore store[CONTACT_MAX_STORES];
    uint8_t bytes[CONTACT_STORE_BYTES];
} ContactOut;

/* Returns 1 when the call is done (*o filled), 0 when it is declined (*why set; nothing to store). */
int physics_contact(const ContactCall *call, ContactOut *o, int *why);

#ifdef __cplusplus
}
#endif
#endif
