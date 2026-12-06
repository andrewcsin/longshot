//! A blocked hit, as the game hands it to the defender's life component (build e0f3ccfa;
//! docs/dev/reference/actors.md, "A blocked hit", has how each was found).

use crate::mem::Field;

/// `actors.guard`'s registers at the entry of the game's guard function (`f_80addb90(record, hit)`): the defender's guard
/// record, inside its life component.
pub const RECORD_REG: usize = 0;
/// The blocked hit's data.
pub const HIT_REG: usize = 1;

/// The guard record's place in the life component: the record is the life component plus this.
pub const RECORD_IN_LIFE: u64 = 0x88;

/// The hit's guard type: the reaction the block gives the defender, by the game's list of reactions ([`GUARD_TYPES`]).
/// The guard function turns a 9 into 0 before it keeps the record, so it is read at the function's entry.
pub const HIT_GUARD_TYPE: Field<u32> = Field::new(0x58);
/// Whether the hit was blocked: non-zero for a block (2 in the runs, 0xc once for a block that knocked Link back), 0
/// for a hit that landed. The guard function runs for both (a landed hit with guard type 0), so only a hit with this set
/// is a block. Kept in the record at life component `+0xd8`.
pub const HIT_GUARDED: Field<u32> = Field::new(0x64);
/// A byte of the hit's guard flags, kept in the record at life component `+0xdf`.
pub const HIT_GUARD_FLAGS: Field<u8> = Field::new(0x8a);
/// In [`HIT_GUARD_FLAGS`]: the defender's Nayru's Love took the hit (a run: set for each Nayru's Love block, clear for a
/// shield's).
pub const NAYRUS_LOVE: u8 = 0x20;

/// The game's list of hit reactions, by value (the names a function of the game looks each up by, in this order): the
/// guard type's names. A run saw 0 (a blow the shield took with no reaction), 3 (a shot on a shield, or taken by Nayru's
/// Love; an enemy blocking a sword) and 5 (a block that knocks Link back).
pub const GUARD_TYPES: [&str; 28] = [
    "None",
    "PreAbyss",
    "PreEvent",
    "Guard",
    "SmallHit",
    "MediumHit",
    "HugeHit",
    "GuardBreak",
    "LandDamage",
    "Frozen",
    "Paralyze",
    "RestraintRideOnPlayer",
    "RestraintRideOnEnemy",
    "RestraintRideOnSword",
    "GuardJustRepelled",
    "SleepParalysis",
    "Burning",
    "NayruLoveGuard",
    "NayruLoveGuardBreak",
    "GuardBeam",
    "CrouchGuard",
    "PreDie",
    "AttackCollide",
    "GuardFaile",
    "AbsorbShoot",
    "GustKnockBack",
    "StrongGustKnockBack",
    "WeakGustKnockBack",
];
