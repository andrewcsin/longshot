/* (longshot) The mods' own hook sites' host side, the unsafe tier (Modding API spec 8.3, plan M11; nx2/mod_sites.py,
   assets/modding/docs/unsafe.md). The engine's sites each have a flag and a callback of their own (sites.h, sites.def); a mod's
   cannot, as the host is compiled before any mod is known. So a mod's site is a slot: the lift emits at it

       if (hos_modsite_on[k]) hos_modsite_call(c, k);          (an event or a filter: nx2/hooks.py MOD_CALLBACK)
       hos_modsite_value[k] read by mul_f32 / scale_f32       (a data rule: the compiler's own C, no call)

   with k the slot the build gave it (mod_sites.txt in the game folder says which mod's site each slot is). A dormant slot
   costs a byte load and a predicted branch, as an engine site does. hos_modsite_call reads the site's arguments from the guest
   context as its table defines them (hos_modsite_define), hands them to the one handler (the script runtime's,
   host/modapi/hooks.c), and writes back what a filter changed: registers only, never memory. The handler is called on
   whatever thread reached the site; it decides what may run there (a mod's script only on the main thread, at a serial
   site: the rule of docs/dev/reference/hooks.md#who-may-change-the-outcome). Nothing here runs with no mod's site on. */
#ifndef HOS_GAME_MODSITES_H
#define HOS_GAME_MODSITES_H

#include <stdint.h>

#define HOS_MODSITES 256      /* (nx2/hooks.py MOD_SLOTS: the lifted code declares the arrays with this size) */
#define HOS_MODSITE_ARGS 8    /* (nx2/mod_sites.py MOD_ARGS) */

/* An argument's register and type, as a site's `args` names it ("x19:ptr:anim"): reg 'x', 'w', 's' or 'd' */
enum { HOS_MODARG_PTR, HOS_MODARG_U64, HOS_MODARG_I64, HOS_MODARG_U32, HOS_MODARG_I32, HOS_MODARG_U16, HOS_MODARG_I16,
       HOS_MODARG_U8, HOS_MODARG_I8, HOS_MODARG_BOOL, HOS_MODARG_F32, HOS_MODARG_F64 };
typedef struct {
    char reg;
    uint8_t n;
    uint8_t type;   /* HOS_MODARG_* */
} HosModsiteArg;

/* One visit of a site: its slot and its arguments' values, as read (a float's bits in the low bytes) */
typedef struct {
    uint32_t slot;
    int nargs;
    uint64_t v[HOS_MODSITE_ARGS];
} HosModsiteVisit;

/* The handler of every mod site: called on the thread that reached it. Returns the site's answer (read by the forms that ask
   one: can_return, branch, allow); sets *write_back to 1 when visit->v holds values to write back into the registers */
typedef int (*HosModsiteFn)(HosModsiteVisit *visit, int *write_back);

extern volatile uint8_t hos_modsite_on[HOS_MODSITES];
extern volatile uint32_t hos_modsite_value[HOS_MODSITES];

/* The lifted hook's call (one function for every slot) */
#ifdef A64_H
int hos_modsite_call(Ctx *A64_NOESC c, uint32_t slot);
#endif
/* Slot's arguments (at most HOS_MODSITE_ARGS), before it is turned on; 0 for a slot or an argument out of range */
int hos_modsite_define(uint32_t slot, int nargs, const HosModsiteArg *args);
/* The handler (NULL: none; every slot answers 0) */
void hos_modsite_handler(HosModsiteFn fn);
/* Slot on or off (its flag: one store) */
void hos_modsite_enable(uint32_t slot, int on);
/* A data rule's factor (0 off), one atomic store of the float's bits */
void hos_modsite_value_set(uint32_t slot, float v);

/* The guest context (a Ctx *) of the visit the handler is called for, on this thread; NULL outside one. A native mod's
   listener reads its registers (host/modapi/native.c) */
void *hos_modsite_context(void);

/* The register helpers hos_modsite_call uses, for its tests: a value as the type reads it from the register's 64 bits,
   and the 64 bits a register holds after the value is written back to it (a w or s write clears the upper bits) */
uint64_t hos_modsite_arg_read(uint8_t type, uint64_t reg);
uint64_t hos_modsite_arg_write(uint8_t type, uint64_t value);

#endif
