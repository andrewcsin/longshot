/* The controller between the player and the game, for mods (host/game/pad.c; docs/dev/reference/mods-input.md): what the player holds each
   time the game reads the controller (host/nn_hid.c npad_states), and what the game is to read instead or as well: a
   replacement (the mods' filters, input.pad.intercept), buttons kept from it (an action's `consume`) and buttons held for
   it until a time (input.press). host/modapi/input.c sets these at the acquire phase; nn_hid.c applies them at every read,
   on whichever thread reads (the game reads the controller from its job workers too).

   With nothing watched or set (no mod uses input) the read checks the aggregate flag and the equipment guard, then returns. */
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
/* The player's controller at the game's last read since watching: 1; 0 when none was recorded yet; -1 when every copy was
   torn by reads on other threads (the caller keeps what it had) */
int game_pad_last(GamePad *out);
/* What the game reads from now on: the replacement when replace (all of it: buttons, sticks), and the consume buttons kept
   from it either way. replace 0, consume 0: the player's own. What is set lapses GAME_PAD_SET_LIVE_NS after it was set
   (the acquire phase sets it again every frame while a mod wants it: if the phase stops, the player's own is back) */
#define GAME_PAD_SET_LIVE_NS 250000000LL
void game_pad_set(int replace, const GamePad *pad, uint32_t consume);
/* A button held for the game until until_ns (hos_now_ns), added to what it reads after the replacement: the later of this
   and what it was held until. game_pad_press_set sets it to exactly until_ns (0: not held), as when a mod stops */
void game_pad_press(int button, int64_t until_ns);
void game_pad_press_set(int button, int64_t until_ns);
/* Custom equipment owns ZL/ZR. On return to native equipment, require both
   triggers released before passing them through, including injected presses. */
void game_pad_item_use(int custom);
/* 1 while the hook does any work (something watched, set or pressed): with no mod using input, 0 */
int game_pad_active(void);
/* A mod takes the mouse's movement (input.pointer.capture): the game's mouse look (host/nn_hid.c mouse_stick,
   host/mouse_native.c) leaves it while this is 1 */
void game_pointer_hold(int on);
int game_pointer_held(void);
/* (host/nn_hid.c npad_states) The player's read (buttons and sticks after the player's own settings, before the stick
   directions are added), recorded when watched, and changed as set above */
void game_pad_hook(int connected, uint64_t *buttons, int32_t stick[4]);
/* The Windows virtual key of a key's name as a Keybind gives it ("F6", "A", "Num1", "Space"), or 0 */
int game_pad_key_vk(const char *name);

#endif
