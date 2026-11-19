/* (version 38, longshot) What the Debug tools' Progress editor and the host say to each other: the types of MkwVkHost's
   progress_read and progress_apply (gpu/vk/vk_api.h). Plain C with no other include, so the host's and the editor's tests can
   take it alone (vk_api.h pulls in the NVN headers). */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A flag is named by its type and key: type 0 a Bool, 1 an Int and 3 an Enum (key: the 32-bit hash of the flag's full name,
   as the game names it), 2 a 64-bit key of the game's key container (the placement a taken pickup was). Values: a Bool 0 or
   1, an Int its value, a key 0 or 1, an Enum the 32-bit hash of its enumerator's name (as an int32). */
enum { MKWVK_FLAG_BOOL, MKWVK_FLAG_INT, MKWVK_FLAG_KEY64, MKWVK_FLAG_ENUM };
#define MKWVK_FLAG_NONE INT32_MIN   /* (progress_read: a flag the game has no such value of) */
typedef struct MkwVkFlag {
    uint8_t type;
    uint64_t key;
} MkwVkFlag;
/* one change for progress_apply: op 0 set flag to value, 1 add value (negative takes) to the pouch content named text, 2 travel
   to a named start (text: the area's map name, then 0, then the start's name; the game's own map change and autosave put Link
   there) */
enum { MKWVK_PROGRESS_SET, MKWVK_PROGRESS_POUCH, MKWVK_PROGRESS_TRAVEL };
typedef struct MkwVkProgressOp {
    uint8_t op;
    MkwVkFlag flag;
    int32_t value;
    char text[96];
} MkwVkProgressOp;
enum { MKWVK_PROGRESS_MAX_OPS = 1024 };

#ifdef __cplusplus
}
#endif
