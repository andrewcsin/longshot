/* (longshot) The game's code that runs in play moved to anonymous huge pages at the start (Linux, HOS_CODE_HUGE):
   host/code_huge.c */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
/* Moves that code on a thread of its own (hos_code_huge_move), or says in the log why not. Once, at the start. */
void hos_code_huge_start(void);
/* The move itself, on the calling thread: the checks, the copy, the collapse to 2 MB pages and the mremap, and its
   log line. */
void hos_code_huge_move(void);
/* Whether pc is in the moved code, and then its offset from the executable's load address (as a file mapping's would
   be): 1 or 0. Safe in a signal handler (the crash record names a crash's module with it). */
int hos_code_huge_at(uintptr_t pc, uint64_t *offset);
#if defined(__linux__)
/* The 2 MB pages wholly inside the code that ran [begin, end), when it is a sensible span (at most 1 GB) of the text
   [text_lo, text_hi): 1 and *lo, *hi; else 0. */
int hos_code_huge_span(uint64_t begin, uint64_t end, uint64_t text_lo, uint64_t text_hi, uint64_t *lo, uint64_t *hi);
#endif
#ifdef __cplusplus
}
#endif
