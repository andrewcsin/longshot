/* (longshot) New Game+: the game side's interface (host/oot_ngplus.c; docs/dev/reference/new-game-plus.md).

   The module reaches the game only through NgOps, which host/hos_main.c fills from Link's update under cheats_lock: the
   pouch through the game's own item event, the flags read through GameDataMgr, the file through hos_atomic_write. NgOps has
   no writer of any flag, Bool or Int: everything New Game+ gives is got through the item event, as a pickup is.
   tests/test_ngplus.py compiles the module with stub ops. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct NgOps {
    void *u;
    int (*pouch_count)(void *u, const char *name);              /* -1: no file loaded, or not known */
    int (*pouch_add)(void *u, const char *name, int delta);     /* the game's item event; < 0 when it was not sent */
    int (*get_int)(void *u, uint32_t hash, int *value);         /* 1 when read */
    int (*get_bool)(void *u, uint32_t hash, int *value);        /* 1 when read (read only: no setter exists here) */
    int (*map)(void *u, char *buf, size_t cap);                 /* the map Link is in (Sequence_CurrentBanc); 1 when read */
    long (*load)(void *u, char *buf, size_t cap);               /* user/ngplus.json's bytes; -1 when there is none */
    int (*save)(void *u, const char *data, size_t n);           /* written whole or not at all; 1 when written */
    int (*backup)(void *u);                                     /* the saves copied aside (user/ngplus-backup/<when>); 1 done */
    void (*log)(void *u, const char *line);
} NgOps;

/* Link's update (under cheats_lock): records, grants, watches and times. now in nanoseconds. */
void hos_ngplus_tick(const NgOps *ops, int64_t now);
/* The life write's damage step while the Debug tab's Damage taken is Normal (host/oot_damage.c): 1 Normal, 2 Double,
   3 Quadruple, as HOS_OPT_DAMAGE_TAKEN counts them. Any thread. */
int hos_ngplus_damage_step(void);
