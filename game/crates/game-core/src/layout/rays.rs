//! The layout of rays: the ray query object, as the game's own ground check (f_80e865e0) builds it on its stack.
//!
//! Offsets read from f_80e865e0 and the query's executor; nothing run yet (docs/dev/reference/world.md). The object is
//! [`QUERY_SIZE`] bytes: its vtable, the ray's start and end, a collision filter set from a preset of the game's table
//! and a layer, and outputs for the hit, its position, normal, fraction and distance. All offsets are from the
//! object's start.

/// The query object's size.
pub const QUERY_SIZE: u64 = 0x180;
/// Bytes left free between the caller's stack pointer and the object (the calls run below it).
pub const STACK_GAP: u64 = 0x40;
/// A class's vtable pointer is the vtable's address plus this (its first two words are the offset and the type info).
pub const VTABLE_PLUS: u64 = 0x10;

/// The query's vtable (`Location::rays_queryVtable` + [`VTABLE_PLUS`]).
pub const Q_VTABLE: u64 = 0x00;
/// The ray's start: three floats.
pub const Q_FROM: u64 = 0x08;
/// The ray's end: three floats.
pub const Q_TO: u64 = 0x14;
/// A byte, bit 0: it hit.
pub const Q_HIT: u64 = 0x20;
/// Where it hit: three floats.
pub const Q_POSITION: u64 = 0x24;
/// The surface's normal there: three floats.
pub const Q_NORMAL: u64 = 0x30;
/// The hit's fraction of the ray: a float, -1 before the cast.
pub const Q_FRACTION: u64 = 0x3c;
/// The distance to the hit: a float.
pub const Q_DISTANCE: u64 = 0x40;
/// The filter's address (it lies in the object, at [`Q_FILTER`]).
pub const Q_FILTER_PTR: u64 = 0x60;
/// A u32 1 (the ground check's).
pub const Q_ONE_90: u64 = 0x90;
/// A u32 1.
pub const Q_ONE_114: u64 = 0x114;
/// A byte: bit 2 set before the cast ([`Q_FLAGS_CAST`]); bit 3 set means "done", and the executor does nothing.
pub const Q_FLAGS: u64 = 0x118;
/// The collision filter: its vtable (`[Location::rays_filterVtableSlot]` + [`VTABLE_PLUS`]).
pub const Q_FILTER: u64 = 0x128;
/// The filter's u32 whose low 6 bits are the ray's layer.
pub const Q_FILTER_LAYER: u64 = 0x130;
/// The filter's u64 pair of the layers hit (from the preset), bits 14 and 15 cleared after it.
pub const Q_FILTER_MASK: u64 = 0x138;
/// The same pair again, before the preset fills them.
pub const Q_FILTER_MASK2: u64 = 0x148;
/// A u64 1.
pub const Q_ONE_158: u64 = 0x158;

/// The filter masks' two words before the preset fills them.
pub const MASK_INIT: [u64; 2] = [0x3f_ffff, 0x07ff_ffff_eeff_ffff];
/// The bits of the first mask word cleared after the preset (bits 14 and 15).
pub const MASK_CLEARED: u64 = 0xc000;
/// The layer's bits in [`Q_FILTER_LAYER`].
pub const LAYER_BITS: u32 = 0x3f;
/// The flags' bit set before the cast.
pub const Q_FLAGS_CAST: u8 = 4;

/// The game's preset for the scenery (`QueryPhysicsRayCastDistanceToGround`'s): this file's best guess from the
/// read, which a run has to confirm.
pub const PRESET_SCENERY: u32 = 48;
/// The ray's own layer, as the ground check sets it.
pub const RAY_LAYER: u32 = 3;

// ---- what a ray hits, and what it hit (read and run on the build: docs/dev/reference/world.md, "Kinds")

/// The collision group the ray passes through (an actor's, `ignore`): a u32 in the query (f_80e86ac0's field).
pub const Q_GROUP: u64 = 0x94;
/// A byte: the group's flag (the actor's bodies' `+9 & 0xf0`, set).
pub const Q_GROUP_FLAG: u64 = 0x98;
/// The hit body's handle: a u64, all ones before a hit.
pub const Q_BODY: u64 = 0x120;
/// The filter's u32 of the group passed through.
pub const Q_FILTER_GROUP: u64 = 0x134;
/// The filter's layer word's bit set with a flagged group.
pub const LAYER_GROUP_FLAG: u32 = 0x1000;
/// The sub-layers the game's own rays hit: the filter's second mask word.
pub const SUBLAYERS: u64 = 0x07ff_ffff_eeff_ffff;
/// The preset the filter is set from before its entity layers are set by kind: 48, every layer.
pub const PRESET_ALL: u32 = 48;

/// The entity layers of each kind of thing (the filter's first mask word, a bit a layer, in the binary's order: Object,
/// SmallObject, GroundObject, Player, Character, Water, GroundHighRes (+Smooth, +Rough), GroundStaticTree, ...), each
/// checked in a run against things of that kind.
pub const LAYERS_GROUND: u64 = 0x2803c0;
/// Object, SmallObject, GroundObject: doors, chests, pots, rocks.
pub const LAYERS_OBJECT: u64 = 0x7;
/// Character: enemies and people.
pub const LAYERS_CHARACTER: u64 = 1 << 4;
/// Player: Link.
pub const LAYERS_PLAYER: u64 = 1 << 3;
/// Water: its surface.
pub const LAYERS_WATER: u64 = 1 << 5;

/// A rigid body's `+0x78 -> +8`: its handle, as a hit reports it (f_8121dd00).
pub const BODY_HANDLE: u64 = 0x78;
/// A rigid body's `+0x150`: its collision info, whose `+0xc` is its group and `+9 & 0xf0` its flag (f_803f2dd0).
pub const BODY_GROUP_INFO: u64 = 0x150;
/// The group's u32 in the collision info.
pub const INFO_GROUP: u64 = 0xc;
/// The flag's byte in the collision info.
pub const INFO_FLAG: u64 = 9;
/// A character controller's own body (`+0x20`), and its driver (`+0x10`) whose `+0x108` is the body it drives.
pub const CONTROLLER_BODY: u64 = 0x20;
/// See [`CONTROLLER_BODY`].
pub const CONTROLLER_DRIVER: u64 = 0x10;
/// See [`CONTROLLER_BODY`].
pub const DRIVER_BODY: u64 = 0x108;

const _: () = assert!(Q_FILTER_PTR + 8 <= Q_ONE_90 && Q_FILTER > Q_FLAGS, "the filter's pointer and the filter apart");

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_field_is_inside_the_object() {
        for end in [Q_TO + 12, Q_NORMAL + 12, Q_DISTANCE + 4, Q_FILTER_MASK2 + 16, Q_ONE_158 + 8] {
            assert!(end <= QUERY_SIZE, "{end:#x}");
        }
    }
}
