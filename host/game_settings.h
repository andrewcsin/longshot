/* The game's settings as the host reads them (#2434 step d): the game owns every setting and keeps the latest snapshot
   (game/settings_abi.h LsSettings, game.h game_settings). A field is read per use, never kept: the snapshot behind the
   pointer is replaced at each change.

   Until the game owns them (api::settings::AREA_SETTINGS_LIVE) game_settings() is NULL and HOS_SETTING reads the
   renderer's row by its HOS_OPT_* number, as before; #2434 step f deletes that path with the rows. */
#pragma once
#include "../game/game.h"   /* (LsSettings, game/settings_abi.h, through the game's one header) */

int rx_option(int id, int otherwise);        /* host/rx_backend.c: the renderer's rows, until step f */
const LsSettings *game_settings(void);       /* game/crates/longshot-game settings_now.rs: NULL until the game owns them */

const LsRendererStatus *rx_status(void);     /* host/rx_backend.c: what the renderer does now, NULL with none */

/* Whether the Insert menu or the mods' UI holds the game's input (the renderer's status; its option 1 with none) */
static inline int hos_input_held(void) {
    const LsRendererStatus *s = rx_status();
    return s ? s->input_held : rx_option(1, 0);
}

/* The setting `field` (its .ini key), else the renderer's row `id`, else `otherwise` */
static inline int hos_setting_or(const LsSettings *s, int field_value, int id, int otherwise) {
    return s ? field_value : rx_option(id, otherwise);
}
#define HOS_SETTING(field, id, otherwise)                                                                           \
    __extension__({                                                                                                 \
        const LsSettings *hos_s_ = game_settings();                                                                 \
        hos_setting_or(hos_s_, hos_s_ ? hos_s_->field : 0, (id), (otherwise));                                      \
    })

/* The Controls page's Toggle column as the hold mask host/nn_hid.c reads: bit n the Switch button n (HOS_SW_*, its
   bind_names order), Plus and Minus never; the renderer's HOS_OPT_HOLD_TOGGLE until the game owns the settings */
static inline uint32_t hos_hold_toggles(const LsSettings *s) {
    if (!s) return (uint32_t)rx_option(54 /* HOS_OPT_HOLD_TOGGLE */, 0);
    const int on[16] = {s->bind_a, s->bind_b, s->bind_x, s->bind_y, s->bind_ls, s->bind_rs, s->bind_l, s->bind_r,
                        s->bind_zl, s->bind_zr, 0, 0, s->bind_left, s->bind_up, s->bind_right, s->bind_down};
    uint32_t mask = 0;
    for (int i = 0; i < 16; i++) mask |= on[i] ? 1u << i : 0u;
    return mask;
}

/* A value held to [lo, hi], as the renderer's row answer held it (the HDR rows' brightnesses) */
static inline int hos_setting_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
