/* (longshot, Windows) Decide which Steam Shader Pre-Caching environment overrides should be
   dropped before Vulkan loads (host/hos_main.c win_steam_driver_env_choose).

   On Windows with Shader Pre-Caching enabled, Steam injects:
    - ENABLE_VK_LAYER_VALVE_steam_fossilize_1=1 (loads VK_LAYER_VALVE_steam_fossilize, whose
      ApplicationInfoFilter fails for non-Steam apps and serializes all ~42k pipelines to disk);
    - __GL_SHADER_DISK_CACHE_PATH (.../steamapps/shadercache/<appid>/nvidiav1) and
      __GL_SHADER_DISK_CACHE_APP_NAME / _READ_ONLY_APP_NAME (steamapp_*), both honored by
      NVIDIA's Windows Vulkan driver, bypassing the prepared GLCache and causing a ~15 minute
      cold recompile.

   Each NVIDIA override is classified individually, so player-chosen non-Steam settings (e.g. a
   custom __GL_SHADER_DISK_CACHE_PATH alongside Steam's steamapp_ app name) are preserved.
   Standard C/C++ library only: tests/test_win_steam_shader_env.py tests this header directly. */
#pragma once
#include <ctype.h>
#include <stddef.h>
#include <string.h>

static inline int steam_env_nonempty_on(const char *v) {
    return v && *v && strcmp(v, "0") != 0;
}

static inline int steam_ci_contains(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    const size_t nlen = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < nlen && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nlen) return 1;
    }
    return 0;
}

static inline int steam_ci_starts_with(const char *s, const char *prefix) {
    if (!s || !prefix) return 0;
    for (; *prefix; s++, prefix++)
        if (!*s || tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
    return 1;
}

typedef struct {
    int drop_fossilize;
    int drop_nv_path;
    int drop_nv_app_name;
    int drop_nv_ro_app_name;
    int drop_nv_ro_app_name_2;
} SteamShaderEnvPlan;

static inline int steam_shader_env_has_nv_drops(const SteamShaderEnvPlan *p) {
    return p->drop_nv_path || p->drop_nv_app_name || p->drop_nv_ro_app_name || p->drop_nv_ro_app_name_2;
}

static inline SteamShaderEnvPlan steam_shader_env_classify(
    const char *steam_app_id,
    const char *steam_game_id,
    const char *enable_fossilize,
    const char *nv_cache_path,
    const char *nv_app_name,
    const char *nv_ro_app_name,
    const char *nv_ro_app_name_2) {
    SteamShaderEnvPlan p = {0, 0, 0, 0, 0};
    const int from_steam = (steam_app_id && *steam_app_id) || (steam_game_id && *steam_game_id);
    if (steam_env_nonempty_on(enable_fossilize)) p.drop_fossilize = 1;
    if (from_steam && steam_ci_contains(nv_cache_path, "shadercache")) p.drop_nv_path = 1;
    if (steam_ci_starts_with(nv_app_name, "steamapp_")) p.drop_nv_app_name = 1;
    if (steam_ci_starts_with(nv_ro_app_name, "steamapp_")) p.drop_nv_ro_app_name = 1;
    if (steam_ci_starts_with(nv_ro_app_name_2, "steamapp_")) p.drop_nv_ro_app_name_2 = 1;
    return p;
}
