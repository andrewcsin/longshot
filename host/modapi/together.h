/* Mods working together (Modding API spec 7.4, 9.4, 9.8): longshot/mods (together.c: exports, events, registries, claims),
   longshot/worker (worker.c) and longshot/net (net.c, over the network engine of host/broker_net.h), the host's half of
   modapi/together/runtime.js, whose native part these files make. The guides are assets/modding/docs/mods-together.md,
   workers.md and net.md; how the pieces fit, mods-together.md#for-contributors.

   Everything here runs on the game's main thread at the acquire phase, except what worker.c says runs on its pool. */
#pragma once
#include "modrt_internal.h"

/* ---- limits (the authors' guides list them) ---- */
#define MODTG_CALL_BYTES ((size_t)LSAPI_VALUE_BYTES)   /* a call's arguments, or its result, as JSON */
#define MODTG_EVENT_BYTES ((size_t)LSAPI_VALUE_BYTES)  /* an event's data */
#define MODTG_ENTRY_BYTES ((size_t)64 << 10)           /* a registry entry */
#define MODTG_PENDING 256          /* calls and loads one mod has waiting for an answer */
#define MODTG_EMITS_A_FRAME 256    /* events one mod emits in a frame */
#define MODTG_LISTENS 256          /* event names one mod listens to */
#define MODTG_REGISTRIES 4096      /* registries in all (each mod makes at most MODTG_REGS_A_MOD) */
#define MODTG_REGS_A_MOD 16        /* registries one mod makes */
#define MODTG_REG_BYTES ((size_t)1 << 20)   /* one mod's entries in all registries together, as JSON */
#define MODTG_REG_ENTRIES 256      /* entries one mod has in one registry */
#define MODTG_ROUNDS 8             /* rounds of calls and answers in one frame's step; the rest wait for the next frame */
#define MODTG_EXPORT_NS MODRT_CALLBACK_NS   /* one export's call (its synchronous part) */

/* (claims: modrt_internal.h's modrt_claim_*, host/modapi/claims.c, the same file and interface as the input branch's) */

/* ---- together.c ---- */

/* The native object of modapi/together/runtime.js for this runtime (a mod's or a worker's): its members set (together.c's,
   then modworker_define's and modnet_define's). 1, or 0 with the exception pending */
int modtogether_js_define(ModRt *m, JSValueConst native);
/* The import "mod:<id>" of m, checked (a dependency of m's manifest, required or "~"; never in a worker): 1, or 0 with the
   script's exception pending */
int modtogether_import_ok(JSContext *cx, ModRt *m, const char *id);
/* The module "mod:<id>" (name), its exports the callee's manifest's "exports", each an async function calling it */
JSModuleDef *modtogether_module(JSContext *cx, ModRt *m, const char *name);
/* The mod started (the loader calls it once the entry module ran) */
void modtogether_started(ModRt *m);
/* At the acquire phase, after update and items: the calls between mods and their answers, mods' events, registries'
   changes, then worker.c's and net.c's deliveries. Once a frame */
void modtogether_frame(void);
/* A mod's (or a worker's) runtime is being destroyed: what it made is let go (its listens, entries, pending calls, which
   reject, the calls waiting on it, its workers, its sockets). From modrt_destroy, before its context goes */
void modtogether_gone(ModRt *m);
/* The running mod of that id (not stopped), or NULL */
ModRt *modtogether_running(const char *id);

/* A promise of m's, kept until settled: a new promise value, its number in *id (never 0). JS_EXCEPTION when out of memory
   or past MODTG_PENDING (LimitError pending) */
JSValue modtogether_promise(ModRt *m, uint32_t *id);
/* Settles it: resolved with value, or rejected with it (value is taken). The callbacks run now, under m's budget. 0 when
   m has no such promise (it was settled, or m is gone) */
int modtogether_settle(ModRt *m, uint32_t id, int ok, JSValue value);
/* Rejects it from inside one of m's native calls (err is taken): its reactions are jobs, run when the mod's callback ends */
void modtogether_reject_now(ModRt *m, uint32_t id, JSValue err);
/* Calls m's deliver function (native.onDeliver) with the kind and argc values (taken): what arrived, at a serial phase.
   Nothing when m never imported the modules (nothing listens) */
void modtogether_deliver(ModRt *m, const char *kind, int argc, JSValue *argv);
/* Whether a value of `from` may reach `to` (spec 12.5: none from a mod with raw game data to one with the network) */
int modtogether_flow_ok(const ModRt *from, const ModRt *to);
/* Whether m holds a way off the PC (spec 12.5): a net permission (an origin, net:* or net.lan), ipc or discord.status */
int modtogether_has_net(const ModRt *m);

/* ---- worker.c ---- */
#define MODWORKER_MAX 2                           /* workers a mod runs at once */
#define MODWORKER_MESSAGE_BYTES ((size_t)1 << 20) /* one message, as JSON */
#define MODWORKER_QUEUE 64                        /* messages waiting each way */
#define MODWORKER_CALL_NS 10000000000LL           /* one message's handling in a worker (10 s), and its entry module's */

int modworker_define(ModRt *m, JSValueConst native);
/* The mods' side, at the together step: what each worker posted, its faults and exits, delivered */
void modworker_frame(void);
/* m (a mod) is going: its workers stopped and destroyed. One in a turn now is not waited for (it may be in one long builtin,
   which nothing interrupts): it is cancelled and left to its pool thread, which destroys it when the turn ends */
void modworker_gone(ModRt *m);
/* (modrt_destroy) 1 when m's struct must outlive it, for workers modworker_gone left running: the last one frees it
   (modrt_free_shell); 0 when it can be freed now */
int modworker_hold(ModRt *m);
/* 1 when no worker has a turn to run or is running one (the game-free tests wait for it between frames) */
int modworker_idle(void);

/* ---- net.c ---- */
int modnet_define(ModRt *m, JSValueConst native);
/* The engine's events since the last frame: connections opened, messages, bodies, closes; settled and delivered */
void modnet_frame(void);
/* m is going: its connections closed, its grant withdrawn */
void modnet_gone(ModRt *m);
/* At the game's close (host/hos_relaunch.c hos_close_finish): the link closed and the engine's threads ended, at most 2 s
   (host/broker_net.h bnet_shutdown). Nothing when no mod used the network */
void modnet_shutdown(void);
/* Whether longshot/net can work here (has("net")) */
int modnet_available(void);
/* Whether longshot/ipc can work here (has("ipc")): the engine's local connections, which need no TLS library */
int modnet_ipc_available(void);
/* m's granted origins changed while it runs (host/modapi/perms.c: the prompt, the Mods tab): the engine is sent its grant
   again before its next connection, at once when the link is open (a grant replaces the last). Its workers' too */
void modnet_regrant(ModRt *m);
