/* The game's flags (OoT's GameDataMgr): the one reader and writer of them in host code (host/game/flags.c).

   A flag is named by the MurmurHash3 (x86, 32 bits, seed 0) of its name ("PlayerStatus.Life" is 0x31ab5580) and kept in
   one typed container of GameDataMgr: its entry count at +8, its entries at +16, and a {u32 hash, u32 entry} table at
   +24 probed from hash % size (+36) and walked on, a hash of 0 ending it. Every read is bounded (an address outside the
   guest window, a pointer whose field's address wraps past 2^64, a table larger than 1 << 22 slots or an entry past the
   count reads as no flag, and is never written; by name, on Windows, a page the game gave back too: flags.c's flag_get),
   never a fault, so any thread may read; the values are as the game left them at that moment (the game's own writes are not locked against). */
#ifndef LONGSHOT_GAME_FLAGS_H
#define LONGSHOT_GAME_FLAGS_H
#include <stddef.h>
#include <stdint.h>

#define GAME_FLAGS_SLOT 0x84c9e180ULL   /* GameDataMgr's holder, as ReserveBancChange's readers load it */

typedef enum { GAME_FLAG_BOOL, GAME_FLAG_INT, GAME_FLAG_FLOAT, GAME_FLAG_ENUM, GAME_FLAG_TEXT, GAME_FLAG_UINT, GAME_FLAG_KINDS } GameFlagKind;
/* each container's place in GameDataMgr, the size of its entries and where an entry keeps its value (a String64's: a
   pointer to the text) */
typedef struct { uint32_t at, stride, value; } GameFlagLayout;
extern const GameFlagLayout game_flag_layout[GAME_FLAG_KINDS];

/* n guest bytes at a into dst, copied at once: 0 (dst untouched) for a null pointer's page (below 1 MB) or anything
   outside the guest window. The bounded read every game service reads guest memory with (flags.c, state.c, player.c)
   and the control bridge's samples too (host/oot_state_tap.c) */
int game_peek(uint64_t a, void *dst, size_t n);
/* The same for the n bytes at base + off, a pointer read from the game and a field's offset: 0 when the sum would wrap
   past 2^64 (a half-built or torn record's pointer, such as 0xFFFFFFFFFFFFFFFF, whose field would wrap to a low address),
   never read. Every pointer a walk of the game's records takes from guest memory is offset with this */
int game_peek_at(uint64_t base, uint64_t off, void *dst, size_t n);
/* The host pointer of the n guest bytes at base + off, for a write there (host/game/actors.c's): NULL when the sum would
   wrap, lies in the null pointer's page (below 1 MB) or leaves the guest window, as game_peek_at refuses them. The one
   check every pointer-plus-offset of the game services goes through (game_peek_at copies from it) */
void *game_guest_at(uint64_t base, uint64_t off, size_t n);

/* the hash a flag is named by, of the n bytes at name */
uint32_t game_flag_hash(const char *name, size_t n);
/* the game's GameDataMgr, 0 before it is made */
uint64_t game_flags_mgr(void);

/* the guest address of the entry of flag hash in container kind of mgr, 0 when it has none */
uint64_t game_flag_entry(uint64_t mgr, int kind, uint32_t hash);
/* a Bool, Int, Enum or UInt flag into *v (an Int signed, the others unsigned; a Bool's byte as it is): 0 when none */
int game_flag_number(uint64_t mgr, int kind, uint32_t hash, int64_t *v);
/* a Bool flag into *value (its low bit): 0 when none */
int game_flag_bool(uint64_t mgr, uint32_t hash, int *value);
/* a Float flag into *f, 0 when none or not a finite number */
int game_flag_float(uint64_t mgr, uint32_t hash, float *f);
/* a String64 flag's text into buf (size bytes, at most 64 read, always ended): 0 when none or unreadable ("" in buf) */
int game_flag_text(uint64_t mgr, uint32_t hash, char *buf, size_t size);
/* a Bool flag's live byte written (the game's own setter also queues the save's copy: this does not): 0 when none */
int game_flag_set_bool(uint64_t mgr, uint32_t hash, int value);
/* a Bool flag set through the game's own Bool setter (mgr, value, hash), which queues the change for the live value and the
   save's copy and applies it at the game's next update (host/game/flag_set.c; host/hos_main.c's teleport calls it for the
   minimap flag). Called from a guest thread only (game_call's rule: the acquire phase's main thread is one): 0 when the
   build has no such function, mgr is 0, or the call was refused */
#define GAME_FLAG_SETTER_BOOL 0x806a2b20ULL
int game_flag_set_bool_queued(uint64_t mgr, uint32_t hash, int value);
/* an Int flag's live value written in place (32 bits; the host knows no setter of the game's for Int flags): 0 when none */
int game_flag_set_int(uint64_t mgr, uint32_t hash, int32_t value);
/* a Bool64bitKey flag (named by an actor's 64-bit placement id, at GameDataMgr + 0xc58: the count at +0, the entries at +8,
   16 bytes each, the id at +0 and the value at +12): 1 set, 0 not, -1 not known. *at keeps where id was found, so a read
   after the first is one entry, not a search (-1: not found yet) */
int game_flag_bool64(uint64_t mgr, uint64_t id, int *at);

/* A container's header, read whole and checked: its table and entries mapped, size at most 1 << 22, count at most size.
   1 when it is; a scan reads it again after a pass to know the pass saw one table */
typedef struct { uint64_t entries, table; uint32_t count, size; } GameFlagTable;
int game_flag_table(uint64_t mgr, int kind, GameFlagTable *h);
/* one slot of a checked table: 1 a flag (*key its hash, *value its value: a Bool's byte or the 32 bits of the others),
   0 an empty slot (both 0), -1 unreadable or torn (the slot changed while it was read, or names an entry past the count) */
int game_flag_slot(const GameFlagTable *h, int kind, uint32_t slot, uint32_t *key, uint32_t *value);

#endif
