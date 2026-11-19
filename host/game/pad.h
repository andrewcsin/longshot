/* The controller between the player and the game, for mods (host/game/pad.c; docs/input.md): what the player holds each
   time the game reads the controller (host/nn_hid.c npad_states), and what the game is to read instead or as well: a
   replacement (the mods' filters, input.pad.intercept), buttons kept from it (an action's `consume`) and buttons held for
   it until a time (input.press). host/modapi/input.c sets these at the acquire phase; nn_hid.c applies them at every read,
   on whichever thread reads (the game reads the controller from its job workers too).

   With nothing watched or set (no mod uses input) the read costs one relaxed load: game_pad_hook returns at once. */
#ifndef LONGSHOT_GAME_PAD_H
#define LONGSHOT_GAME_PAD_H
#include <stdint.h>

/* Buttons are host/nn_hid.c's bits (A 0, B 1, X 2, Y 3, LS 4, RS 5, L 6, R 7, ZL 8, ZR 9, Plus 10, Minus 11, Left 12, Up 13,
   Right 14, Down 15); the sticks are the game's, -32767 to 32767 a axis, y up */
#define GAME_PAD_BUTTONS 16
typedef struct {
    int connected;
    uint32_t buttons;
    int32_t stick[4];   /* left x, left y, right x, right y */
} GamePad;

/* Records (1) or stops recording (0) what the player holds at each read */
void game_pad_watch(int on);
/* The player's controller at the game's last read since watching: 1, or 0 when none was recorded yet */
int game_pad_last(GamePad *out);
/* What the game reads from now on: the replacement when replace (all of it: buttons, sticks), and the consume buttons kept
   from it either way. replace 0, consume 0: the player's own */
void game_pad_set(int replace, const GamePad *pad, uint32_t consume);
/* A button held for the game until until_ns (hos_now_ns), added to what it reads after the replacement */
void game_pad_press(int button, int64_t until_ns);
/* (host/nn_hid.c npad_states) The player's read (buttons and sticks after the player's own settings, before the stick
   directions are added), recorded when watched, and changed as set above */
void game_pad_hook(int connected, uint64_t *buttons, int32_t stick[4]);
/* The Windows virtual key of a key's name as a Keybind gives it ("F6", "A", "Num1", "Space"), or 0 */
int game_pad_key_vk(const char *name);

#endif
