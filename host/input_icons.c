/* (longshot) The input icons' state (gpu/vk/input_icons.h has the rules): the face the button prompts show now, the overrides in
   force, a number that moves when what an icon shows may have changed, and the prompt font's OpenType for the Insert menu. The
   game's texts (host/prompts.c) and the menu (MkwVkHost's icon_* functions: gpu/vk/vk_menu.cpp, gpu/vk/vk_ui.h) ask here, so
   a face, a binding or an override changed shows in both. */
#include "hos.h"
#include "hos_paths.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../gpu/vk/input_icons.h"

int hos_prompts_face_now(void);   /* prompts.c: the face the game's prompts show now, -1 none yet */
int hos_binding(int set, int button, int slot);   /* nn_hid.c */

static HosIconOverrides overrides;
static SRWLOCK overrides_lock = SRWLOCK_INIT;
static volatile LONG overrides_made, overrides_changes;

/* the overrides in force (none: each face its own controller's icons). Read without the lock: a change is a few words, made
   rarely, and the generation moves after it */
const HosIconOverrides *hos_icons_overrides(void) {
    if (InterlockedCompareExchange(&overrides_made, 1, 0) == 0) hos_icon_overrides_clear(&overrides), InterlockedExchange(&overrides_made, 2);
    while (overrides_made == 1) Sleep(0);
    return &overrides;
}

/* a face shown with another's icons (as: -1 its own again) */
void hos_icon_face_as(int face, int as) {
    if (face < 0 || face >= HOS_PROMPT_N) return;
    hos_icons_overrides();
    AcquireSRWLockExclusive(&overrides_lock);
    overrides.face_as[face] = as >= 0 && as < HOS_PROMPT_N ? as : -1;
    ReleaseSRWLockExclusive(&overrides_lock);
    InterlockedIncrement(&overrides_changes);
}

/* one icon pointed at another glyph of the prompt font (code 0: its own again): a face's pad input or d-pad icon (HOS_ICON_PAD,
   HOS_ICON_DPAD), or a key's (HOS_ICON_KEY, face unused) */
void hos_icon_override(int face, int kind, int input, uint32_t code) {
    hos_icons_overrides();
    AcquireSRWLockExclusive(&overrides_lock);
    if (kind == HOS_ICON_KEY && input > 0 && input <= 0xFF) overrides.key[input] = code;
    else if (face >= 0 && face < HOS_PROMPT_N) {
        if (kind == HOS_ICON_PAD && input >= 0 && input < HOS_PAD_N) overrides.pad[face][input] = code;
        if (kind == HOS_ICON_DPAD && input >= 0 && input < HOS_ICON_DPAD_N) overrides.dpad[face][input] = code;
    }
    ReleaseSRWLockExclusive(&overrides_lock);
    InterlockedIncrement(&overrides_changes);
}

/* the face whose icons the prompts show now (an override's face_as applied), -1 none yet */
int hos_icons_face(void) { return hos_icon_face_shown(hos_icons_overrides(), hos_prompts_face_now()); }

static int first_key(int b) {   /* (host/prompts.c's: the first slot's key, else the second's) */
    int k = hos_binding(HOS_BIND_KEY, b, 0);
    if (k <= 0 || k > 0xFF) k = hos_binding(HOS_BIND_KEY, b, 1);
    return k > 0 && k <= 0xFF ? k : 0;
}

/* what Switch button sw shows now: on the face shown, with its bindings now; name: where a made-up key name is written */
int hos_icon_of_button(int sw, HosIcon *out, char *name, size_t cap) {
    if (sw < 0 || sw >= HOS_SW_N || !out) return 0;
    *out = hos_icon_button(hos_icons_overrides(), hos_prompts_face_now(), sw, hos_binding(HOS_BIND_PAD, sw, 0), first_key(sw), name, cap);
    return out->code != 0;
}
/* a pad input's icon on the face shown now */
int hos_icon_of_pad(int pad, HosIcon *out) {
    if (!out) return 0;
    *out = hos_icon_pad(hos_icons_overrides(), hos_prompts_face_now(), pad);
    return out->code != 0;
}
/* a key's icon (the keyboard face's artwork, whatever the face) */
int hos_icon_of_key(int vk, HosIcon *out, char *name, size_t cap) {
    if (!out) return 0;
    *out = hos_icon_key(hos_icons_overrides(), vk, name, cap);
    return out->code != 0;
}
/* Switch button sw itself (the Switch's own icon of it) */
int hos_icon_of_switch(int sw, HosIcon *out) {
    if (!out) return 0;
    *out = hos_icon_switch(hos_icons_overrides(), sw);
    return out->code != 0;
}
/* a d-pad icon of the face shown now (HOS_ICON_DPAD_*) */
int hos_icon_of_dpad(int which, HosIcon *out) {
    if (!out) return 0;
    *out = hos_icon_dpad(hos_icons_overrides(), hos_prompts_face_now(), which);
    return out->code != 0;
}

/* a number that changes whenever what an icon shows may have: the face, a binding, an override (the menu asks it each frame;
   the prompts follow the same bindings by themselves, host/prompts.c hos_prompts_live) */
uint32_t hos_icons_generation(void) {
    uint32_t h = 2166136261u ^ (uint32_t)overrides_changes;
    const int face = hos_prompts_face_now();
    h = (h ^ (uint32_t)(face + 1)) * 16777619u;
    for (int b = 0; b < HOS_SW_N; b++) {
        h = (h ^ (uint32_t)(hos_binding(HOS_BIND_PAD, b, 0) + 1)) * 16777619u;
        h = (h ^ (uint32_t)first_key(b)) * 16777619u;
    }
    return h;
}

/* the prompt font as an OpenType (the game folder's prompts/External.bfotf, its 8-byte header gone and its words decrypted, as
   host/prompts.c font_bound reads it): every face's icons at their code points (input_icons.h). Read once; NULL without it */
const uint8_t *hos_icons_font(size_t *n) {
    static uint8_t *otf;
    static size_t otf_n;
    static volatile LONG state;   /* (0 not read, 1 reading, 2 read) */
    if (InterlockedCompareExchange(&state, 1, 0) == 0) {
        char path[MAX_PATH];
        const DWORD len = hos_game_path_a(path, MAX_PATH);
        char *slash = len ? (strrchr(path, 92) ? strrchr(path, 92) : strrchr(path, 47)) : NULL;   /* (linux: '/') */
        if (slash) {
            snprintf(slash + 1, (size_t)(path + sizeof path - slash - 1), "prompts/External.bfotf");
            FILE *f = fopen(path, "rb");
            long sz = -1;
            if (f && fseek(f, 0, SEEK_END) == 0) sz = ftell(f), fseek(f, 0, SEEK_SET);
            uint8_t *b = f && sz >= 16 && sz % 4 == 0 ? (uint8_t *)malloc((size_t)sz) : NULL;
            if (b && fread(b, 1, (size_t)sz, f) == (size_t)sz) {
                const uint32_t key = (b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) ^ 0x18029a7fu;   /* (prompts.c MAGIC) */
                for (long i = 8; i < sz; i += 4) {
                    const uint32_t w = (b[i] | b[i + 1] << 8 | b[i + 2] << 16 | (uint32_t)b[i + 3] << 24) ^ key;
                    b[i] = (uint8_t)w, b[i + 1] = (uint8_t)(w >> 8), b[i + 2] = (uint8_t)(w >> 16), b[i + 3] = (uint8_t)(w >> 24);
                }
                otf = b, otf_n = (size_t)sz;
            } else {
                free(b);
            }
            if (f) fclose(f);
            if (!otf) hos_log("input icons: no %s: the menu draws its own button shapes", path);
        }
        InterlockedExchange(&state, 2);
    }
    while (state == 1) Sleep(1);
    if (n) *n = otf ? otf_n - 8 : 0;
    return otf ? otf + 8 : NULL;
}
