/* (longshot) The mods' own hook sites' slots (modsites.h has what they are; nx2/mod_sites.py and assets/modding/docs/unsafe.md the
   whole). The flags and values the lifted code reads, the arguments each slot's table defines, and the one call. */
#include "a64.h"
#include "modsites.h"

#include <string.h>

volatile uint8_t hos_modsite_on[HOS_MODSITES];
volatile uint32_t hos_modsite_value[HOS_MODSITES];

typedef struct {
    int nargs;
    HosModsiteArg args[HOS_MODSITE_ARGS];
} Slot;
static Slot slots[HOS_MODSITES];   /* (written before a slot is turned on, on the main thread; read by the hooks after) */
static HosModsiteFn volatile handler;
static _Thread_local Ctx *visit_ctx;   /* (the visit's context, while the handler runs: hos_modsite_context) */

void *hos_modsite_context(void) { return visit_ctx; }

int hos_modsite_define(uint32_t slot, int nargs, const HosModsiteArg *args) {
    if (slot >= HOS_MODSITES || nargs < 0 || nargs > HOS_MODSITE_ARGS) return 0;
    for (int i = 0; i < nargs; i++) {
        const HosModsiteArg *a = &args[i];
        const int xw = a->reg == 'x' || a->reg == 'w';
        if (!(xw || a->reg == 's' || a->reg == 'd') || a->n > (xw ? 30 : 31) || a->type > HOS_MODARG_F64) return 0;
    }
    slots[slot].nargs = nargs;
    memcpy(slots[slot].args, args, sizeof *args * (size_t)nargs);
    return 1;
}

void hos_modsite_handler(HosModsiteFn fn) { __atomic_store_n(&handler, fn, __ATOMIC_RELEASE); }

void hos_modsite_enable(uint32_t slot, int on) {
    if (slot < HOS_MODSITES) __atomic_store_n(&hos_modsite_on[slot], (uint8_t)(on != 0), __ATOMIC_RELEASE);
}

void hos_modsite_value_set(uint32_t slot, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    if (slot < HOS_MODSITES) __atomic_store_n(&hos_modsite_value[slot], bits, __ATOMIC_RELAXED);
}

uint64_t hos_modsite_arg_read(uint8_t type, uint64_t reg) {
    switch (type) {
    case HOS_MODARG_U32: case HOS_MODARG_F32: return (uint32_t)reg;
    case HOS_MODARG_I32: return (uint64_t)(int64_t)(int32_t)(uint32_t)reg;
    case HOS_MODARG_U16: return (uint16_t)reg;
    case HOS_MODARG_I16: return (uint64_t)(int64_t)(int16_t)(uint16_t)reg;
    case HOS_MODARG_U8: return (uint8_t)reg;
    case HOS_MODARG_I8: return (uint64_t)(int64_t)(int8_t)(uint8_t)reg;
    case HOS_MODARG_BOOL: return (uint8_t)reg != 0;
    default: return reg;   /* (ptr, u64, i64, f64: the whole register) */
    }
}

uint64_t hos_modsite_arg_write(uint8_t type, uint64_t value) {
    switch (type) {
    case HOS_MODARG_PTR: case HOS_MODARG_U64: case HOS_MODARG_I64: case HOS_MODARG_F64: return value;
    case HOS_MODARG_U16: case HOS_MODARG_I16: return (uint16_t)value;   /* (a w register's write zeroes the upper half) */
    case HOS_MODARG_U8: case HOS_MODARG_I8: return (uint8_t)value;
    case HOS_MODARG_BOOL: return value != 0;
    default: return (uint32_t)value;   /* (u32, i32, f32) */
    }
}

int hos_modsite_call(Ctx *A64_NOESC c, uint32_t slot) {
    HosModsiteFn fn = __atomic_load_n(&handler, __ATOMIC_ACQUIRE);
    if (slot >= HOS_MODSITES || !fn) return 0;
    const Slot *s = &slots[slot];
    HosModsiteVisit v;
    v.slot = slot, v.nargs = s->nargs;
    for (int i = 0; i < s->nargs; i++) {
        const HosModsiteArg *a = &s->args[i];
        const uint64_t reg = a->reg == 'x' || a->reg == 'w' ? c->x[a->n] : c->vreg[a->n][0];
        v.v[i] = hos_modsite_arg_read(a->type, reg);
    }
    int write_back = 0;
    Ctx *const outer = visit_ctx;
    visit_ctx = c;
    const int answer = fn(&v, &write_back);
    visit_ctx = outer;
    for (int i = 0; write_back && i < s->nargs; i++) {
        const HosModsiteArg *a = &s->args[i];
        const uint64_t w = hos_modsite_arg_write(a->type, v.v[i]);
        if (a->reg == 'x' || a->reg == 'w') c->x[a->n] = w;
        else c->vreg[a->n][0] = w, c->vreg[a->n][1] = 0;   /* (an s or d write clears the rest of the vector register) */
    }
    return answer;
}
