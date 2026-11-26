/* The game's settings as the host reads them (#2434 step d): the game owns every setting and keeps the latest snapshot
   (game/settings_abi.h LsSettings, game.h game_settings). A field is read per use, never kept: the snapshot behind the
   pointer is replaced at each change.

   Until the game owns them (api::settings::AREA_SETTINGS_LIVE) game_settings() is NULL and HOS_SETTING reads the
   renderer's row by its HOS_OPT_* number, as before; #2434 step f deletes that path with the rows. */
#pragma once
#include "../game/game.h"   /* (LsSettings, game/settings_abi.h, through the game's one header) */

int rx_option(int id, int otherwise);        /* host/rx_backend.c: the renderer's rows, until step f */
const LsSettings *game_settings(void);       /* game/crates/longshot-game settings_now.rs: NULL until the game owns them */

/* The setting `field` (its .ini key), else the renderer's row `id`, else `otherwise` */
static inline int hos_setting_or(const LsSettings *s, int field_value, int id, int otherwise) {
    return s ? field_value : rx_option(id, otherwise);
}
#define HOS_SETTING(field, id, otherwise)                                                                           \
    __extension__({                                                                                                 \
        const LsSettings *hos_s_ = game_settings();                                                                 \
        hos_setting_or(hos_s_, hos_s_ ? hos_s_->field : 0, (id), (otherwise));                                      \
    })

/* A value held to [lo, hi], as the renderer's row answer held it (the HDR rows' brightnesses) */
static inline int hos_setting_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
