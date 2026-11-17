// (longshot) The end sets of the dungeon bosses, as 32-bit MurmurHash3 hashes of the game's flag names (the game's own flag list is
// hashed the same way, so no name is in the source). A boss's end set is what the game's own death flow of that boss writes: the
// saved Bools the flow sets (the death setting played, the outro played, a defeat flag where there is one: the proof) and the rest
// of what the end leaves behind (the intro played, the arena's ground, an appear flag back to false: the members), each with the
// value the end leaves it at, and the quest's Enum raised to its end step (steps: the Enum's enumerators in the game's order). It
// is decided from the death flow, not derivable from the flag list, so the table is the co-op branch's (host/oot_coop.c's
// boss_sets of Hookshot's PR 68, where each set was read out of the player's own event flows), hashes only. The flags that table
// also holds for the fight alone (the door that shut, the arena's lighting) are left out: the editor never writes them.
// counter is the hash of the boss's kill counter, which is how a set finds its boss (progress_catalog.h takes each boss's identity
// from the game's own data); a set is used only where this game's flag list declares every hash in it (progress_catalog.h checks).
#pragma once

#include <cstdint>

namespace mkwvk::progress {

constexpr int kBossSteps = 21;   // (the most enumerators of a quest in the table)

struct BossFlagHash {
    uint32_t hash;   // (0: none)
    uint8_t end;     // the value the end of the fight leaves the Bool at
};
struct BossSetHashes {
    uint32_t counter;              // the boss's kill counter (an Int)
    uint32_t quest, end;           // the quest's step Enum, and the enumerator the end of the fight leaves it at
    unsigned end_at;               // the end step's place in steps
    uint32_t steps[kBossSteps];    // the Enum's enumerators in the game's order (0 after the last)
    BossFlagHash proof[3], members[3];
};

inline const BossSetHashes* boss_set_hashes(int* n) {
    static const BossSetHashes sets[] = {
        {0xee850ad3, 0x7d776b61, 0xd52b1014, 6,
         {0x57b849f0, 0x17bfaa46, 0xd6266e42, 0xebe0b5b7, 0xb5df43cb, 0x576277fa, 0xd52b1014,
          0x4c0a63f4, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000,
          0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
         {{0x6b093b51, 1}, {0x3419ccb3, 1}, {0x5882768c, 1}},
         {{0x00c0a2f6, 1}, {0, 0}, {0, 0}}},
        {0x1da458d0, 0x1002b466, 0x3ecd8c01, 19,
         {0x57b849f0, 0x17bfaa46, 0x4011c4aa, 0x4d329ec9, 0x1d5e4b01, 0xf05c8740, 0x4968c687,
          0x49a9bc8c, 0xe4167a6a, 0xfa1d363a, 0xdf107a36, 0xf8649356, 0x70e44053, 0xfef39213,
          0x19e79ac0, 0xc9879474, 0x1dfb4ab5, 0x22a0fc04, 0xb83d269b, 0x3ecd8c01, 0x4c0a63f4},
         {{0xc1df671e, 1}, {0x764b65d6, 1}, {0, 0}},
         {{0xa3003ce0, 1}, {0x8046b089, 1}, {0xe7922fed, 0}}},
        {0x725379e3, 0x5bca02a6, 0x84be6ff1, 18,
         {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x8b4b69e2, 0x27f660fe,
          0x5cde171f, 0xec4c4a24, 0x21d6fa38, 0xee867c27, 0xa594ed54, 0x5daeca58, 0x0be69809,
          0x02428c32, 0xc25a29d8, 0x2f0ed242, 0xa6447454, 0x84be6ff1, 0x4c0a63f4, 0x00000000},
         {{0xc930ec0e, 1}, {0x8ad33d7f, 1}, {0, 0}},
         {{0x5c3d744e, 1}, {0, 0}, {0, 0}}},
        {0xc9175b2a, 0xa9632cca, 0x5daeca58, 14,
         {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
          0x21d6fa38, 0x40794ca8, 0x277efd68, 0xe34876d6, 0xf03e3072, 0xee867c27, 0xa594ed54,
          0x5daeca58, 0x4c0a63f4, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
         {{0x7a50372a, 1}, {0xda2c0485, 1}, {0x94a743fb, 0}},
         {{0x06c2973a, 1}, {0, 0}, {0, 0}}},
        {0xf6bbb871, 0xeea87aec, 0xd52b1014, 12,
         {0x57b849f0, 0x17bfaa46, 0xa4c817b4, 0x570698a8, 0xb489ca02, 0x76464840, 0xd29ec1c0,
          0x2a0e89c3, 0x961c1579, 0x0f0f0d43, 0xebe0b5b7, 0x576277fa, 0xd52b1014, 0x4c0a63f4,
          0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
         {{0xe8a30d2a, 1}, {0x19b706f1, 1}, {0x9aed592a, 1}},
         {{0xdfe6ba57, 1}, {0x0d94327f, 1}, {0xb0d64502, 0}}},
        {0x88461890, 0x560a64af, 0xa594ed54, 13,
         {0x57b849f0, 0x17bfaa46, 0x98635bad, 0xeb62add9, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
          0x21d6fa38, 0xee867c27, 0xfb707ef9, 0x23c23c52, 0x144bdea0, 0xb6355e0c, 0xa594ed54,
          0x4c0a63f4, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
         {{0xcbcb98fc, 1}, {0x4a9f3392, 1}, {0x65f3ba2e, 1}},
         {{0xfe39c09c, 1}, {0, 0}, {0, 0}}},
        {0xb4396bb4, 0x7a91dbd5, 0xd52b1014, 9,
         {0x57b849f0, 0x17bfaa46, 0xf3b75b4a, 0x6a0e9e21, 0xc83991ec, 0xebe0b5b7, 0xe5463507,
          0x50d665b4, 0x576277fa, 0xd52b1014, 0x4c0a63f4, 0x00000000, 0x00000000, 0x00000000,
          0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000, 0x00000000},
         {{0x6f8c3f4d, 1}, {0x3dfbf016, 1}, {0, 0}},
         {{0x9789a176, 1}, {0, 0}, {0, 0}}},
        {0x76eb9d9e, 0x19189e9d, 0x0be69809, 18,
         {0x57b849f0, 0x17bfaa46, 0xeb62add9, 0x0e5afad8, 0x6f917dfe, 0x27f660fe, 0x5cde171f,
          0xec4c4a24, 0x1281a968, 0x4236a72e, 0x21d6fa38, 0xee867c27, 0x3ef71c9d, 0xfb707ef9,
          0xa594ed54, 0xd677164b, 0x5daeca58, 0xd2f8add5, 0x0be69809, 0x4c0a63f4, 0x00000000},
         {{0x0a789ead, 1}, {0x9c48fb26, 1}, {0, 0}},
         {{0xae65c8f6, 1}, {0, 0}, {0, 0}}},
    };
    *n = (int)(sizeof sets / sizeof sets[0]);
    return sets;
}

}   // namespace mkwvk::progress
