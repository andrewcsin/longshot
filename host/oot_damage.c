/* Damage taken at the player's life write (nx2/oot_patches.py patch_life).
   Life is in quarter hearts. Normal preserves the game's result; Half rounds
   damage up so even a one-quarter hit still hurts. Healing is never scaled.
   The damage site supplies the full hit before the game clamps next to zero.
   The shared world's difficulty (rule 52, host/oot_coop_world.c) multiplies the result of the
   player's own choice: Double in a fight of three is 2 x 140%. */
#include "../gpu/vk/vk_api.h"

int rx_option(int id, int otherwise);
int hos_oot_hearts_enabled(void);
uint32_t hos_oot_coop_world_damage(uint32_t hit);

uint32_t hos_oot_damage(uint32_t old, uint32_t next, uint32_t hit) {
    if (next >= old) return next;
    if (hos_oot_hearts_enabled()) return old;
    const int setting = rx_option(HOS_OPT_DAMAGE_TAKEN, 1);
    uint64_t damage = hit;
    switch (setting) {
    case 0: damage = (damage + 1) / 2; break;
    case 2: damage *= 2; break;
    case 3: damage *= 4; break;
    default: break;
    }
    /* The shared world's percentage, with its carry, on the player's own result. Normal and no scaling keep the game's own result. */
    const uint64_t shared = hos_oot_coop_world_damage(damage > UINT32_MAX ? UINT32_MAX : (uint32_t)damage);
    if (setting != 0 && setting != 2 && setting != 3 && shared == damage) return next;
    damage = shared;
    /* Widen before multiplying, then saturate: no underflow on lethal hits. */
    return damage >= old ? 0 : old - (uint32_t)damage;
}
