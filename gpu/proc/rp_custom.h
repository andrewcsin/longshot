/* The renderer process split, phase 3: what the generated marshalling (rp_calls_gen.c) leaves to hand-written code
   (rp_custom.c), and each side's way in. One translation unit a side includes rp_transport.c, rp_marshal.c,
   rp_calls_gen.c and rp_custom.c, with RP_GEN_GAME (host/rp_game.c, the game executable), RP_GEN_RENDER
   (gpu/proc/rp_stub.c, longshot_render) or both (the checks' one program). */
#ifndef RP_CUSTOM_H
#define RP_CUSTOM_H

#ifndef RP_GEN_DECLS
#define RP_GEN_DECLS
#endif
#include "rp_calls_gen.h"

#ifdef __cplusplus
extern "C" {
#endif

/* where a failed call is said, once a member (the game: hos_log; the renderer: its stderr, which the builder tees) */
extern void (*rpx_log_fn)(const char *line);
void rpx_failed(const char *what, int status);

/* ---- the game's side ---- */
extern rp_endpoint *rp_g_ep;
extern const MkwVkHost *rp_g_host;   /* the real host, whose callbacks the game serves */
void rp_game_before_call(void);      /* (each call) the game's shared state published: the maps generation */
/* (the copy of texels from a buffer outside the guest window: their bytes, the host's layout maths) */
extern uint64_t (*rp_game_texels_size)(const nvn_tex *t, const NVNcopyRegion *r, uint64_t row, uint64_t img);

typedef struct rp_game_start {
    int ab_planned;   /* an A/B of a switch is planned (HOS_AB): ab_value crosses; else the renderer answers `normal` */
    uint64_t tick_hz; /* MkwVkHost.ticks' rate (HOS_TICK_HZ) */
    const rp_wake *wake;   /* (Windows) the wake-up events; NULL on Linux */
    intptr_t peer;         /* (Windows) a SYNCHRONIZE handle of the renderer's process, 0 none; Linux: unused (-1) */
} rp_game_start;
/* The split's renderer for the game: the transport opened on the control arena, mkwvk_init run in the renderer's
   process (RP_OP_INIT) with the host's start information; the proxy table, or NULL (the caller then loads the renderer
   in-process). guest: the guest window [guest, guest + guest_size) both map */
const MkwVkRenderer *rp_game_open(void *arena, size_t size, const MkwVkHost *host, const rp_game_start *st);
void rp_game_close_asked(void);   /* mkwvk_close_asked, in the renderer's process */
/* mkwvk_texture_decode in the renderer's process (its answers; -3 when the renderer has none or is gone) */
int rp_game_texture_decode(uint32_t format, uint32_t width, uint32_t height, uint32_t block_height_log2,
                           const void *data, uint64_t size, uint8_t *rgba);

int rpc_shot_done(void *user, const rp_msg *in, rp_msg *out);
int rpc_shot_done_check(const rp_msg *in);
int rpc_trial_apply(void *user, const rp_msg *in, rp_msg *out);
int rpc_trial_apply_check(const rp_msg *in);
void rp_gen_game_renderer(MkwVkRenderer *t);
/* (generated A members) a one-way call queued, in order, for the next flush */
void rpx_post(uint32_t op, const rp_wr *payload);
/* the queue sent now (RP_OP_BATCH): before every call the game makes, and when it grows large */
void rp_game_flush(void);
/* the game notes a key press for MkwVkHost.take_key_press (host/rx_backend.c): into the state page */
void rp_game_note_key(unsigned key, int bits);
void rp_game_note_text(void);   /* (a character or composition reached the game: the renderer's take_text asks again) */
extern const rp_op rp_gen_game_ops[RP_CBS];

/* ---- the renderer's side ---- */
extern rp_endpoint *rp_r_ep;
extern const MkwVkRenderer *rp_r_vk;   /* the real renderer, whose calls the renderer's process serves */

typedef struct rp_render_start {
    void *guest;              /* the guest window as this process mapped it (must be where the game has it) */
    uint64_t guest_size;
    int guest_fd;             /* MkwVkHost.guest_memfd */
    mkwvk_init_fn init;       /* longshot_vk's */
    void (*close_asked)(void);/* its mkwvk_close_asked, or NULL */
    mkwvk_texture_decode_fn texture_decode;   /* its mkwvk_texture_decode, or NULL */
    const char *spool_dir;    /* a folder this process writes: shots are written there, then sent to the game */
    int (*should_end)(void);  /* nonzero: stop serving (the builder said gone or quit) */
    int exit_when_gone;       /* the process ends (_exit 0) once the game is gone, its threads with it */
    void (*trust_copies)(const void *lo, size_t n);   /* longshot_vk's mkwvk_trust_copies, or NULL */
    /* longshot_vk's mkwvk_marks_mirror, or NULL: invalidate_quick's marks copied into the control arena */
    int (*marks_mirror)(void *written_back, void *followed, void *texture_written, uint64_t bytes);
    const rp_wake *wake;      /* (Windows) the wake-up events; NULL on Linux */
    /* the menu's fonts from the builder (rp_role_start.fonts; rp_font_pack.h), which romfs_read answers from: NULL none */
    const uint8_t *fonts;
    uint64_t fonts_size;
    /* longshot_vk's mkwvk_inval_share and mkwvk_inval_tick, or NULL: the slow invalidate answered in the game (rp_inval.h) */
    int (*inval_share)(void *region, uint64_t bytes);
    void (*inval_tick)(void);
} rp_render_start;
/* Serve the game's calls on the control arena until the game is gone (or should_end). The exit code */
int rp_render_run(void *arena, size_t size, intptr_t peer, const rp_render_start *st);

int rps_init(void *user, const rp_msg *in, rp_msg *out);
int rpk_init(const rp_msg *in);
int rps_close_asked(void *user, const rp_msg *in, rp_msg *out);
int rpk_close_asked(const rp_msg *in);
int rps_texture_decode(void *user, const rp_msg *in, rp_msg *out);
int rps_batch(void *user, const rp_msg *in, rp_msg *out);
int rpd_pages(void *user, rp_rd *in, rp_wr *out, int run);   /* (RP_OP_PAGES, one-way: rp_custom.c) */
int rpd_event_signal_a(void *user, rp_rd *in, rp_wr *out, int run);   /* (RP_OP_EVENT_SIGNAL_A, one-way) */
int rpk_batch(const rp_msg *in);
extern const rpx_fn rp_gen_async[RP_OPS];
int rpk_texture_decode(const rp_msg *in);
void rp_gen_render_host(MkwVkHost *t);
extern const rp_op rp_gen_render_ops[RP_OPS];

#ifdef __cplusplus
}
#endif

#endif
