/* (longshot) The hook sites' host side (nx2/hooks.py, docs/dev/reference/hooks.md).

   Callback sites: for each site of host/game/sites.def a flag byte and a callback slot, which the hook the lift emits at
   the site reads:

       if (hos_site_on_<ident>) hos_site_fn_<ident>(c);

   A dormant site (its flag 0) costs one byte load and a predicted branch. The callback gets the guest context at the site and
   may read and write the registers the site's table entry names (its args). It returns an int, which only some forms read:
   an entry site with can_return returns from the function when it is not 0, a branch site takes the branch.

   Several things a site (one chain, below): handlers (hos_site_add) around its core, and in the core the site's owner (the
   engine's feature, HOS_SITE_ENGINE, or the service that hos_site_set gave it) and any number of subscribers
   (hos_site_subscribe), called in a defined order: by their order number (the engine first, then the services, then the
   mods by their load order: HOS_SITE_ORDER_*), then by when they subscribed. Only one answers: the first in that order
   that asks to (HOS_SITE_ANSWER); its answer is the core's, and only it may write the site's arguments. Another that asks
   is outranked: it is not called, or, with HOS_SITE_READ_IF_OUTRANKED, called to read (told it does not answer); the clash
   is told to hos_site_clash_handler's handler, which names both in the log and the Mods tab (host/modapi/native.c). A site
   with its owner alone keeps the owner's callback in its slot, as before: one indirect call; a dispatcher is in the slot
   only while a site has handlers, several in its core, or a subscriber that only listens.

   A vslot site (HOS_VSLOT) has the same flag and slot; while its chain has anything, the host's thunk for it is in the
   game's vtable slot (nx2/hooks.py place_vslots wrote where, in a64_table.c), and virtual calls through that slot run the
   callback before or after the method. With nothing, the slot holds the game's method: a dormant vslot site costs nothing.

   Data rules: the lift inlines the rule's C at the site, reading a host value (HOS_VALUE: a word the C reads with one load)
   or, later, a table (HOS_TABLE: a pointer to a table nobody writes again). The host fills them without a lock on the game's
   side: a value with one atomic store (hos_value_set), a table by publishing a new one in place of the old with one atomic
   exchange of the pointer (hos_table_publish).

   A hook that loaded the old pointer finishes with the old table, so the old one is retired, not freed, and freed only once
   no hook can still hold it. There is no point in the game's frame where no game thread can be inside a hook: the frame
   phase GAME_PHASE_ACQUIRE (host/game/phases.h) is the main thread's alone, and the game's background threads (actor
   create/delete, loading, placement) run through it, the job workers perhaps too (not proven). So a table counts its readers
   instead: a rule that reads a table enters and leaves it (hos_table_enter / hos_table_leave below, inlined: two atomic
   adds on the table's own counter), and a retired table is freed once its counter has been seen at 0 after it was replaced
   (hos_tables_reclaim): every reader that could have loaded it has left by then, and every later one loads the new
   pointer. docs/dev/reference/hooks.md#inline-data-rules has the argument. */
#ifndef HOS_GAME_SITES_H
#define HOS_GAME_SITES_H

#include <stddef.h>
#include <stdint.h>
#include "a64.h"   /* (Ctx, A64_NOESC) */

typedef int (*HosSiteFn)(Ctx *A64_NOESC c);

/* A replace site on a bl: its hook stores the function the lift calls there (past any PLT stub) here, on the thread, before
   the callback, which calls the game's function with a64_lookup(hos_site_callee): by what this build's code calls, not by an
   address written into the host (nx2/hooks.py call_replaced). Read it before anything that could replace another call. */
extern _Thread_local uint64_t hos_site_callee;

#define HOS_SITE(id, name) extern volatile uint8_t hos_site_on_##id; extern HosSiteFn volatile hos_site_fn_##id;
#define HOS_SITE_ENGINE(id, name, fn) HOS_SITE(id, name) int fn(Ctx *A64_NOESC c);
#define HOS_VALUE(id, name, type, symbol) extern volatile type symbol;
#define HOS_TABLE(id, name, symbol) extern const void *volatile symbol; extern volatile uint32_t hos_table_readers_##id;
#define HOS_VSLOT(id, name) HOS_SITE(id, name)
#include "sites.def"
#undef HOS_SITE
#undef HOS_SITE_ENGINE
#undef HOS_VALUE
#undef HOS_TABLE
#undef HOS_VSLOT

/* A callback that does nothing and answers 0: an unsubscribed site's slot, so a hook that read the flag just before it was
   cleared calls this, never a null pointer */
int hos_site_none(Ctx *A64_NOESC c);

/* The site named name (its table name, "text.letterStep") calls fn from now on, its flag set; fn NULL turns the site off.
   Returns 0 when the host has no such site */
int hos_site_set(const char *name, HosSiteFn fn);

/* The callback of the site named name (hos_site_none when off), or NULL when the host has no such site */
HosSiteFn hos_site_get(const char *name);

/* ---- a site's chain: handlers, its own callback, subscribers ----

   Everything that runs at a site is one chain (host/game/sites.c, docs/dev/reference/hooks.md#several-handlers-on-one-site):
   its handlers (hos_site_add) outermost, then its core: its own callback (its HOS_SITE_ENGINE fn, or hos_site_set's) and
   its subscribers (hos_site_subscribe), in order, with one answerer.

   Handlers, as MixinExtras' wrap handlers chain where a replacement would conflict: hos_site_add puts fn on the site named
   name; the site's handlers run lowest priority first, the earlier added first among equal priorities, and the core last,
   innermost. Each handler runs the rest with hos_site_next(c), which returns their answer, and returns the site's answer
   itself: the rest's, or its own. A handler that does not call hos_site_next stops the chain there (the call a replace site
   wraps is then not made, unless it makes it itself).

       int my_wrap(Ctx *c) { before(c); int r = hos_site_next(c); after(c); return r; }   (a call, a return value)
       int my_cond(Ctx *c) { return ok(c) && hos_site_next(c); }                           (an allow site's condition)

   A site with no handler and no subscriber calls its own callback directly, as before: the dormant cost is still the flag's
   load and a predicted branch, and a site's own callback costs nothing more. Otherwise the hook calls the site's
   dispatcher, one more call. Any thread, at any time: a chain is published whole (a hook that loaded the old one runs the
   old one), and a replaced chain is freed once the site's reader count has been seen at 0.

   hos_site_add returns a handle (> 0) for hos_site_remove, or 0 when the host has no such site, fn is NULL, the site has
   HOS_SITE_HANDLERS handlers already, or (a vslot site) its slot cannot be taken. hos_site_remove returns 1 when it removed
   one. */
#define HOS_SITE_HANDLERS 8
int hos_site_add(const char *name, HosSiteFn fn, int priority);
int hos_site_remove(int handle);
/* (in a handler added with hos_site_add: the rest of the site's chain, then its core; 0 past the end, and in the core.
   Anywhere else: 0) */
int hos_site_next(Ctx *A64_NOESC c);

/* The core's subscribers. A subscriber: called with the context, its own user pointer, the site's index (hos_site_index)
   and whether it is the site's answerer this time (answers: 1 for the one whose answer is the core's; 0 for the others,
   which only read). Its return value is the core's answer when it answers, and is not looked at otherwise */
typedef int (*HosSiteSubFn)(Ctx *A64_NOESC c, void *user, int site, int answers);

/* The order: lower first. The engine's own callback (HOS_SITE_ENGINE, and the owner hos_site_set gives) is order 0; the
   game services (host/game/: one number each, by the service) come next; the mods after them, by their load order */
enum { HOS_SITE_ORDER_ENGINE = 0, HOS_SITE_ORDER_SERVICE = 0x1000, HOS_SITE_ORDER_MOD = 0x10000 };
#define HOS_SITE_ANSWER 1             /* asks to be the site's one answerer (its answer the site's, its writes allowed) */
#define HOS_SITE_READ_IF_OUTRANKED 2  /* with HOS_SITE_ANSWER: while another answers, called anyway, with answers 0 */
#define HOS_SITE_SUBS 12              /* subscribers of one site, its owner among them */

/* fn subscribed to the site at index site (who: a name for the log and the Mods tab, a mod's id or a service's; copied):
   a handle above 0, or 0 when the site is out of range, it has HOS_SITE_SUBS already, or (a vslot site) its slot cannot
   be taken (not built with it, or it does not hold the method the build found: told to the clash handler). Any thread;
   the site's dispatch changes in one atomic step, a hook running sees the subscribers before or after */
int hos_site_subscribe(int site, uint32_t order, const char *who, int flags, HosSiteSubFn fn, void *user);
/* The subscription gone (no more calls once this returns, but a hook already in its call may finish it): 1, 0 for none */
int hos_site_unsubscribe(int handle);

/* The site's answerer now: its who ("engine" for the owner), or NULL with none */
const char *hos_site_answerer(int site, char *who, size_t cap);

/* A clash: at the site, refused (a subscriber that asked to answer) is outranked by holder, who answers. Told once a pair,
   on the thread that subscribed; NULL: not told */
typedef void (*HosSiteClashFn)(int site, const char *holder, const char *refused);
void hos_site_clash_handler(HosSiteClashFn fn);

/* What the table says of a site (host/game/sites_forms.h, written by nx2/hooks.py from the tables): its form (HOS_FORM_*),
   whether it is serial (HOS_SITE_SERIAL: reached on the serial thread only), whether its answer is read (an entry with
   can_return, branch, allow, jump; a replace site's callback does the instruction's work, so a listener there reads only),
   and its arguments as the table writes them ("x19:ptr:anim w9:u32:letters"). 0 for a site no table has (another build's) */
enum { HOS_FORM_ENTRY, HOS_FORM_RETURN, HOS_FORM_AFTER, HOS_FORM_BEFORE, HOS_FORM_REPLACE, HOS_FORM_BRANCH, HOS_FORM_ALLOW,
       HOS_FORM_JUMP, HOS_FORM_VSLOT_ENTRY, HOS_FORM_VSLOT_RETURN };
#define HOS_SITE_SERIAL 1
#define HOS_SITE_CAN_RETURN 2
typedef struct {
    int form;
    int serial;
    int reads_answer;
    const char *args;
} HosSiteForm;
int hos_site_form(int site, HosSiteForm *out);

int hos_site_index(const char *name);

/* A vslot site's slot (its guest address) and the game's method it holds, as the lift found them: 1, 0 when the game was
   not built with the site (another build's table, or no vslot site there) */
int hos_vslot_where(int site, uint64_t *slot, uint64_t *method);

/* The sites the host knows, in host/game/sites.def's order: their count, and each one's name (NULL past the end) */
int hos_site_count(void);
const char *hos_site_name(int i);

/* A rule's value set (its low bytes, as wide as the value), one atomic store: 0 when the host has no such value */
int hos_value_set(const char *name, uint64_t v);

/* A rule's table: table (the caller's, never written again, from malloc) in place of the one before, which is retired and
   freed by hos_tables_reclaim once no reader can hold it; NULL turns the rule off. 0 when the host has no such table.
   Any thread. The first table retired adds hos_tables_reclaim to the frame phase GAME_PHASE_ACQUIRE (order 20, in the
   engine's 0..99), so a retired table goes within a frame of its last reader leaving; with no table ever replaced nothing
   is added (parity gate 5) */
int hos_table_publish(const char *name, const void *table);

/* The retired tables freed whose readers have been seen at 0 since they were replaced; the others are kept for the next
   call. Any thread, at any point: it waits for nothing and needs no quiescent point (hos_table_publish calls it, and so does
   the acquire phase once a table has been retired) */
void hos_tables_reclaim(void);

/* The read side of a table, for a rule's inlined C (ident as HOS_TABLE names it):

       const T *t = (const T *)hos_table_enter(&hos_table_readers_<ident>, &<symbol>);
       ... read t (NULL: the rule is off) ...
       hos_table_leave(&hos_table_readers_<ident>);

   The count first, then the pointer, both sequentially consistent, as the publisher's exchange and the reclaim's look at
   the count are: a reclaim that sees the count at 0 came either before this enter in that order (so the exchange did too,
   and this load sees the new table) or after this leave. Two atomic adds on a line the table's readers share: a template
   on a path many threads run at once is measured before it reads a table. */
static inline const void *hos_table_enter(volatile uint32_t *readers, const void *const volatile *symbol) {
    __atomic_add_fetch(readers, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(symbol, __ATOMIC_SEQ_CST);
}
static inline void hos_table_leave(volatile uint32_t *readers) { __atomic_sub_fetch(readers, 1, __ATOMIC_RELEASE); }

#endif
