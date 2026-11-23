/* Custom usable-item selection at the native shortcut's confirmation boundary.
   Registration does not grant ownership or add a row. Those belong to content. */
#ifndef LONGSHOT_GAME_EQUIPMENT_H
#define LONGSHOT_GAME_EQUIPMENT_H
#include <stdint.h>
int game_equipment_available(void);
int game_equipment_bind(uint64_t owner, const char *name);
int game_equipment_selected(uint64_t owner, const char *name);
/* -1 hides the number; 0..99 is a mod's ammo/charges display, not a grant. */
int game_equipment_count(uint64_t owner, const char *name, int count);
void game_equipment_drop(uint64_t owner);
#endif
