/* (longshot) The parts of the game's memory a mod's raw access sees (the unsafe tier's longshot/memory: host/modapi/memory.c),
   kept by host/hos_mem.c. One header for both, with nothing else of host/ in it. */
#ifndef HOS_MEM_PART_H
#define HOS_MEM_PART_H

#include <stdint.h>

enum {
    HOS_MEM_PART_NONE = 0,     /* not mapped, or across two parts */
    HOS_MEM_PART_CODE,         /* an image module's code (its segment r-x: gen/hos_image.c hos_region_perm 5) */
    HOS_MEM_PART_READ_ONLY,    /* its read-only data (r--: 1) */
    HOS_MEM_PART_DATA,         /* its data and zeroed data (rw-: 3) */
    HOS_MEM_PART_HEAP,         /* the heap, as far as it has grown */
    HOS_MEM_PART_REGION,       /* an address region the game mapped */
    HOS_MEM_PART_SYSTEM,       /* Longshot's own objects (the system region in use) */
};

/* The part [addr, addr + n) lies wholly in (HOS_MEM_PART_*): NONE for an empty, wrapping, unmapped or straddling range */
int hos_mem_part(uint64_t addr, uint64_t n);
/* The parts a mod may see, in address order (the image's segments, the heap, the regions; never the system region): their
   start, size and kind into the arrays, at most cap; how many there are */
int hos_mem_parts(uint64_t *start, uint64_t *size, int *kind, int cap);
/* n bytes at a copied out of guest memory, or into it (marked written: the renderer's mirror follows): 1, or 0 when a page
   of the range has no memory behind it now (Windows: reserved and never touched, or given back by the game since), and
   nothing is copied. The look itself commits nothing and never faults, a page given back while the copy runs included.
   The caller checked the range: with hos_mem_part, or in the guest window (host/game/flags.c's game_guest_at) */
int hos_mem_copy_out(uint64_t a, void *dst, uint64_t n);
int hos_mem_copy_in(uint64_t a, const void *src, uint64_t n);

#endif
