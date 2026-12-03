/* The renderer process split: the renderer role's contract between the builder (builder/crates/build-core/src/
   render_proc.rs), longshot_render (gpu/proc/rp_main.c: the role's entry, its sandbox and the import self-test) and
   what serves the game's calls behind it (rp_render_serve: the stub, phase 3). The design: the renderer-process
   plan, sections 3, 8.1, 8.2 and 8.5.

   The start, as the builder runs it (LONGSHOT_RENDER_PROCESS=1):
   1. The builder makes the guest memfd (512 GB, sealed against shrinking), the render arena's memfd
      (RENDER_ARENA_SIZE), the control arena's memfd (rp_shared.h, its header written), a control channel (a
      SOCK_SEQPACKET pair) and a crash block for the renderer.
   2. It starts its own executable as `<builder> renderer-role` on a thread that then waits for it (PR_SET_PDEATHSIG),
      confined by the renderer's Landlock profile (build_core::sandbox_linux::Profile::Renderer). The handles are in
      the environment (names below; all in build_core::env_own::OWN, so no file of switches sets them).
   3. The role, at the very top of the builder's main, maps the guest window at A64_HOST_BASE and the render arena at
      RENDER_ARENA_BASE (read-only) with MAP_FIXED_NOREPLACE, the control arena anywhere, then loads RP_ENV_LIB and
      calls longshot_render_main.
   4. longshot_render_main installs the seccomp filter (host/sandbox_plan.h), says `hello`, takes `start`, runs the
      import self-test and answers `ready` (import host or dmabuf) or `refuse`.
   5. On `ready` the builder starts the game with the split's handles (RP_ENV_GUEST, RP_ENV_ARENA read-write,
      RP_ENV_CONTROL) and sends the renderer `game` with a pidfd of the game. longshot_render then calls
      rp_render_serve. On `refuse`, a timeout or the role's death it ends the role and starts the game in-process
      (none of the split's handles), logging why.

   Windows: the same names carry handle values in hexadecimal (inherited), the channel a pair of pipes
   ("<read>,<write>"); not built yet (phase 6). */
#ifndef RP_ROLE_H
#define RP_ROLE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RP_ROLE_VERSION 1u

/* The builder's argument that starts the role (argv[1]). */
#define RP_ROLE_ARG "renderer-role"

/* ---- the environment: handles, before the channel's hello ---- */
#define RP_ENV_CHANNEL "LONGSHOT_RP_CHANNEL" /* renderer: its end of the control channel */
#define RP_ENV_GUEST "LONGSHOT_RP_GUEST"     /* both: the guest window's memfd (host/hos_main.c reserve_guest maps it) */
#define RP_ENV_ARENA "LONGSHOT_RP_ARENA"     /* both: the render arena's memfd (game: read-write; renderer: read-only) */
#define RP_ENV_CONTROL "LONGSHOT_RP_CONTROL" /* both: the control arena's memfd */
#define RP_ENV_LIB "LONGSHOT_RP_LIB"         /* renderer: the path of longshot_render.so / .dll */
/* (and LONGSHOT_CRASH_BLOCK, each child its own block) */
/* The switch (gpu/vk/switches.def; the builder's): 1 asks for the split. The game is never told by it: it is split
   when it has RP_ENV_CONTROL. */
#define RP_ENV_SWITCH "LONGSHOT_RENDER_PROCESS"

/* ---- the control channel: one message a SOCK_SEQPACKET datagram, text, at most RP_MSG_MAX bytes ----
   The first line is the kind, then `key=value` lines (a value has no newline). Unknown keys are ignored.

   renderer -> builder
     hello    pid, role (RP_ROLE_VERSION), layout (rp_layout_hash, hex)
     ready    import (host | dmabuf), device (the GPU's name)
     refuse   why (a sentence: the log's)
     fatal    why: the death notice, sent before the renderer ends itself (replay_fatal, device lost)
   builder -> renderer
     start    game_dir, cache_dir, log_dir, version, clock_base (CLOCK_MONOTONIC ns at the builder's start),
              cpus (the reserved CPUs, "0-3,8"), language
     game     pid; a pidfd of the game passed with it (SCM_RIGHTS): the game started, serve it
     gone     the game ended (also set in the control arena's header, gone[RP_SIDE_GAME])
     quit     end now (exit 0) */
#define RP_MSG_MAX 4096
#define RP_READY_TIMEOUT_MS 10000 /* the builder's wait for ready, from the role's start */

enum { RP_IMPORT_NONE = 0, RP_IMPORT_HOST = 1, RP_IMPORT_DMABUF = 2 };

/* What the role hands longshot_render: the handles and the mappings it made before loading it. */
typedef struct rp_role_handles {
    uint32_t size;      /* sizeof(rp_role_handles) */
    uint32_t version;   /* RP_ROLE_VERSION */
    intptr_t channel;   /* fd (Windows: "read,write" handles packed: read in the low 32 bits, write in the high) */
    intptr_t guest_fd;
    intptr_t arena_fd;
    intptr_t control_fd;
    void *guest;        /* at A64_HOST_BASE */
    uint64_t guest_size;
    const void *arena;  /* at RENDER_ARENA_BASE, read-only */
    uint64_t arena_size;
    void *control;      /* anywhere */
    uint64_t control_size;
} rp_role_handles;

/* The start message, parsed. Strings are NUL-terminated, owned by longshot_render for the run. */
typedef struct rp_role_start {
    const char *game_dir, *cache_dir, *log_dir, *version, *cpus, *language;
    uint64_t clock_base;
} rp_role_start;

/* What rp_render_serve gets once the game has started. */
typedef struct rp_render_ctx {
    const rp_role_handles *h;
    const rp_role_start *start;
    int import_kind;        /* RP_IMPORT_HOST or RP_IMPORT_DMABUF: what the self-test found */
    int64_t game_pid;
    intptr_t game;          /* a pidfd of the game (Windows: a SYNCHRONIZE handle), for rp_config.peer */
    /* The death notice to the builder (`fatal`), then the process ends with `code`. Never returns. */
    void (*fatal)(const char *why, int code);
    /* Nonzero once the builder said `gone` or `quit`, or the channel closed. */
    int (*builder_said_end)(void);
} rp_render_ctx;

/* longshot_render's entry, called by the role: returns the process's exit code. */
typedef int (*longshot_render_main_fn)(const rp_role_handles *h);
#define RP_MAIN_SYMBOL "longshot_render_main"

/* The stub's (phase 3, gpu/proc/rp_stub.c): open the transport on ctx->h->control as RP_SIDE_RENDER with
   ctx->game as the peer, load longshot_vk and serve the game's calls until it is gone. Returns the exit code.
   rp_main.c has a weak stand-in that serves nothing and waits for the builder's `gone` or `quit`. */
int rp_render_serve(const rp_render_ctx *ctx);

#ifdef __cplusplus
}
#endif

#endif
