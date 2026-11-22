/* (longshot) The input icons: what the button prompts in the game's texts (host/prompts.c) and the Insert menu's (gpu/vk/vk_ui.h)
   show for an input, so a face or a binding changed in one place shows in both. The rules alone, on the inputs given (no
   state, nothing read): a C header for the host and the renderer alike, tests/test_prompt_font_bind.py runs them. The state (the
   face shown now, the overrides, the prompt font) is the host's, host/input_icons.c, through MkwVkHost's icon_* functions.

   An icon is a glyph of the prompt font the build draws (nx2/prompt_assets.py, served as the game's Font2/Scalable/External.bfotf
   by host/prompts.c, read by the menu from the game folder's prompts/External.bfotf): each face's pad inputs at
   HOS_ICON_PAD_BASE + HOS_ICON_FACE_CODES x face + the input, that face's d-pad icons from HOS_ICON_DPAD_AT, the keyboard
   face's keys at HOS_ICON_KEY_BASE + the key's Windows code. Each face shows its own controller's icons, unless an override
   says otherwise: one icon pointed at another glyph, or a face shown with another face's icons (HosIconOverrides). */
#ifndef LONGSHOT_INPUT_ICONS_H
#define LONGSHOT_INPUT_ICONS_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "vk_api.h"   /* (HOS_SW_*, HOS_PAD_*, HOS_PROMPT_*) */

#define HOS_ICON_PAD_BASE 0xF700u
#define HOS_ICON_FACE_CODES 32u
#define HOS_ICON_DPAD_AT 24u
#define HOS_ICON_KEY_BASE (HOS_ICON_PAD_BASE + HOS_ICON_FACE_CODES * HOS_PROMPT_N)

/* what an icon shows: a pad input (input: HOS_PAD_*), a key (input: its Windows code), the d-pad (input: HOS_ICON_DPAD_*) */
enum { HOS_ICON_NONE, HOS_ICON_PAD, HOS_ICON_KEY, HOS_ICON_DPAD };
enum { HOS_ICON_DPAD_ALL, HOS_ICON_DPAD_UP_DOWN, HOS_ICON_DPAD_LEFT_RIGHT, HOS_ICON_DPAD_N };
typedef struct HosIcon {
    int kind;           /* HOS_ICON_* */
    int face;           /* HOS_PROMPT_*: whose artwork */
    int input;          /* by kind */
    uint32_t code;      /* the prompt font's code point; 0 none (a paddle, a key the keyboard face has no icon for) */
    const char *name;   /* the input's name on that face ("Cross", "RB", "Space"): a literal, or the caller's own buffer's */
} HosIcon;

/* the pad input whose icon an unbound Switch button shows: host/nn_hid.c's default controls (nx2/prompt_assets.py DEFAULT) */
static const unsigned char hos_icon_default_pad[HOS_SW_N] = {
    HOS_PAD_EAST, HOS_PAD_SOUTH, HOS_PAD_NORTH, HOS_PAD_WEST, HOS_PAD_LSTICK, HOS_PAD_RSTICK, HOS_PAD_LSHOULDER,
    HOS_PAD_RSHOULDER, HOS_PAD_LTRIGGER, HOS_PAD_RTRIGGER, HOS_PAD_START, HOS_PAD_BACK, HOS_PAD_LEFT, HOS_PAD_UP,
    HOS_PAD_RIGHT, HOS_PAD_DOWN};

/* where each Switch button is on the Switch's own controller, as a pad input (HOS_SW_* order): its icon on the Switch face is
   the button itself (hos_icon_switch) */
static const unsigned char hos_icon_switch_place[HOS_SW_N] = {
    HOS_PAD_EAST, HOS_PAD_SOUTH, HOS_PAD_NORTH, HOS_PAD_WEST, HOS_PAD_LSTICK, HOS_PAD_RSTICK, HOS_PAD_LSHOULDER,
    HOS_PAD_RSHOULDER, HOS_PAD_LTRIGGER, HOS_PAD_RTRIGGER, HOS_PAD_START, HOS_PAD_BACK, HOS_PAD_LEFT, HOS_PAD_UP,
    HOS_PAD_RIGHT, HOS_PAD_DOWN};

/* a pad input's name on a face (HOS_PROMPT_*, the keyboard's: the inputs by their place), else by its place */
static inline const char *hos_icon_pad_name(int face, int pad) {
    static const char *const paddles[] = {"R4", "L4", "R5", "L5"};
    static const char *const t[HOS_PROMPT_KEYBOARD + 1][HOS_PAD_RPADDLE1] = {   /* (by place, then HOS_PROMPT_*) */
        {"Bottom button", "Right button", "Left button", "Top button", "Select / Back", "Home", "Start", "L3", "R3",
         "L1 / LB", "R1 / RB", "D-pad up", "D-pad down", "D-pad left", "D-pad right", "L2 / LT", "R2 / RT"},
        {"B", "A", "Y", "X", "Minus", "Home", "Plus", "L3", "R3", "L", "R", "D-pad up", "D-pad down", "D-pad left",
         "D-pad right", "ZL", "ZR"},
        {"A", "B", "X", "Y", "View", "Xbox", "Menu", "L3", "R3", "LB", "RB", "D-pad up", "D-pad down", "D-pad left",
         "D-pad right", "LT", "RT"},
        {"Cross", "Circle", "Square", "Triangle", "Share", "PS", "Options", "L3", "R3", "L1", "R1", "D-pad up", "D-pad down",
         "D-pad left", "D-pad right", "L2", "R2"},
        {"Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1", "D-pad up", "D-pad down",
         "D-pad left", "D-pad right", "L2", "R2"},
        {"A", "B", "X", "Y", "View", "Steam", "Menu", "L3", "R3", "L1", "R1", "D-pad up", "D-pad down", "D-pad left",
         "D-pad right", "L2", "R2"}};
    if (pad < 0 || pad >= HOS_PAD_N) return "None";
    if (pad >= HOS_PAD_RPADDLE1) return paddles[pad - HOS_PAD_RPADDLE1];
    return t[face >= 0 && face < HOS_PROMPT_KEYBOARD ? face + 1 : 0][pad];
}

/* a key's name (a Windows key code); buf: where a name made up is written ("F5", "Key 200") */
static inline const char *hos_icon_key_name(int vk, char *buf, size_t cap) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return snprintf(buf, cap, "%c", (char)vk), buf;
    if (vk >= 0x70 && vk <= 0x7B) return snprintf(buf, cap, "F%d", vk - 0x70 + 1), buf;   /* (VK_F1..VK_F12) */
    if (vk >= 0x60 && vk <= 0x69) return snprintf(buf, cap, "Num %d", vk - 0x60), buf;    /* (VK_NUMPAD0..9) */
    switch (vk) {
    case 0x20: return "Space";
    case 0x10: return "Shift";
    case 0x11: return "Ctrl";
    case 0x12: return "Alt";
    case 0x09: return "Tab";
    case 0x0D: return "Enter";
    case 0x08: return "Backspace";
    case 0x14: return "Caps Lock";
    case 0x1B: return "Esc";
    case 0x26: return "Up";
    case 0x28: return "Down";
    case 0x25: return "Left";
    case 0x27: return "Right";
    case 0x24: return "Home";
    case 0x23: return "End";
    case 0x21: return "Page Up";
    case 0x22: return "Page Down";
    case 0x2D: return "Ins";
    case 0x2E: return "Del";
    case 0x6B: return "Num +";
    case 0x6D: return "Num -";
    case 0x6A: return "Num *";
    case 0x6F: return "Num /";
    case 0x6E: return "Num .";
    case 0xA0: return "LShift";
    case 0xA1: return "RShift";
    case 0xA2: return "LCtrl";
    case 0xA3: return "RCtrl";
    case 0xBA: return ";";
    case 0xBB: return "=";
    case 0xBC: return ",";
    case 0xBD: return "-";
    case 0xBE: return ".";
    case 0xBF: return "/";
    case 0xC0: return "`";
    case 0xDB: return "[";
    case 0xDC: return "\\";
    case 0xDD: return "]";
    case 0xDE: return "'";
    case 0x01: return "Left click";
    case 0x02: return "Right click";
    case 0x04: return "Middle click";
    case 0x05: return "Mouse 4";
    case 0x06: return "Mouse 5";
    }
    return snprintf(buf, cap, "Key %d", vk), buf;
}

/* the overrides (host/input_icons.c keeps the one in force): a face shown with another face's icons (face_as, -1 its own), and
   single icons pointed at another glyph of the prompt font (code: 0 none). By what the icon shows: a face's pad input, its
   d-pad icons, a key */
typedef struct HosIconOverrides {
    int face_as[HOS_PROMPT_N];
    uint32_t pad[HOS_PROMPT_N][HOS_PAD_N];
    uint32_t dpad[HOS_PROMPT_N][HOS_ICON_DPAD_N];
    uint32_t key[256];
} HosIconOverrides;
static inline void hos_icon_overrides_clear(HosIconOverrides *o) {
    memset(o, 0, sizeof *o);
    for (int f = 0; f < HOS_PROMPT_N; f++) o->face_as[f] = -1;
}
/* the face whose icons face shows */
static inline int hos_icon_face_shown(const HosIconOverrides *o, int face) {
    if (face < 0 || face >= HOS_PROMPT_N) return face;
    return o && o->face_as[face] >= 0 && o->face_as[face] < HOS_PROMPT_N ? o->face_as[face] : face;
}

/* a pad input's icon on a face (no artwork past the triggers: code 0) */
static inline HosIcon hos_icon_pad(const HosIconOverrides *o, int face, int pad) {
    const int f = hos_icon_face_shown(o, face);
    HosIcon i = {HOS_ICON_PAD, f, pad, 0, hos_icon_pad_name(f, pad)};
    if (f >= 0 && f < HOS_PROMPT_N && pad >= 0 && pad < HOS_PAD_ART_N)
        i.code = o && o->pad[f][pad] ? o->pad[f][pad] : HOS_ICON_PAD_BASE + HOS_ICON_FACE_CODES * (unsigned)f + (unsigned)pad;
    return i;
}
/* a d-pad icon of a face's (HOS_ICON_DPAD_*): the face's, whatever the d-pad is bound to */
static inline HosIcon hos_icon_dpad(const HosIconOverrides *o, int face, int which) {
    static const char *const names[HOS_ICON_DPAD_N] = {"D-pad", "D-pad up / down", "D-pad left / right"};
    const int f = hos_icon_face_shown(o, face);
    HosIcon i = {HOS_ICON_DPAD, f, which, 0, which >= 0 && which < HOS_ICON_DPAD_N ? names[which] : "D-pad"};
    if (f >= 0 && f < HOS_PROMPT_N && which >= 0 && which < HOS_ICON_DPAD_N)
        i.code = o && o->dpad[f][which] ? o->dpad[f][which] : HOS_ICON_PAD_BASE + HOS_ICON_FACE_CODES * (unsigned)f + HOS_ICON_DPAD_AT + (unsigned)which;
    return i;
}
/* a key's icon (the keyboard face's artwork: code 0 past 0xFF; the font may still have none, nx2/prompt_keys.py); name in buf */
static inline HosIcon hos_icon_key(const HosIconOverrides *o, int vk, char *buf, size_t cap) {
    HosIcon i = {HOS_ICON_KEY, HOS_PROMPT_KEYBOARD, vk, 0, hos_icon_key_name(vk, buf, cap)};
    if (vk > 0 && vk <= 0xFF) i.code = o && o->key[vk] ? o->key[vk] : HOS_ICON_KEY_BASE + (unsigned)vk;
    return i;
}
/* Switch button sw itself: the Switch face's icon at its place (an override of the Switch face's applies), whatever the face
   shown and the bindings */
static inline HosIcon hos_icon_switch(const HosIconOverrides *o, int sw) {
    HosIcon i = hos_icon_pad(o, HOS_PROMPT_SWITCH, sw >= 0 && sw < HOS_SW_N ? hos_icon_switch_place[sw] : -1);
    i.input = sw;
    return i;
}
/* what Switch button sw shows on a face with these bindings (pad: its pad input, -1 none; key: its first key, 0 none): on the
   keyboard face its key's icon while it has one, else its pad input's icon (a paddle's or none: its default's, which has artwork) */
static inline HosIcon hos_icon_button(const HosIconOverrides *o, int face, int sw, int pad, int key, char *buf, size_t cap) {
    if (hos_icon_face_shown(o, face) == HOS_PROMPT_KEYBOARD && key > 0 && key <= 0xFF) return hos_icon_key(o, key, buf, cap);
    const int shown = pad >= 0 && pad < HOS_PAD_ART_N ? pad : sw >= 0 && sw < HOS_SW_N ? hos_icon_default_pad[sw] : -1;
    return hos_icon_pad(o, face, shown);
}
#endif
