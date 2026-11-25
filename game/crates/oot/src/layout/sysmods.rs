//! The game of the built-in mods whose code is still the core's (Field of view, Damage, Skip title screen: each moves
//! into its mod's folder with its port): the registers their sites hand over, the fields of the game's records they
//! read and write, and the fixed addresses of build e0f3ccfa (Ocarina of Time 1.1.1) the C named. The other built-in
//! mods' layouts are their own (`game/mods/<name>/src/layout.rs`).
//!
//! A callback naming an address belongs to that build (docs/dev/reference/hooks.md): the addresses here are absolute,
//! as the workspace's C has them. Where a build names one (`locations.def`), it is a [`crate::locations::Location`]
//! instead and not repeated here.

use crate::mem::Field;

/// What several features read: the game's event manager.
pub mod shared {
    use super::Field;

    /// The pointer to the event manager's pointer (`0x84c9e090`). (also layout::state)
    pub const EVENT_MGR_HOLDER: u64 = 0x84c9_e090;
    /// The event manager's active event, the field the game's `SeqQueryIsEventRunning` reads: not 0 while an event (a
    /// conversation, a cutscene) runs. (also layout::state)
    pub const EVENT_ACTIVE: Field<u64> = Field::new(0x68);
}

/// Field of view: the hook site `camera.lens` (after the camera update loads its vertical angle into s0; x19 the
/// camera), before the game builds its projection (including the cached half-angle tangent CPU culling uses).
pub mod fov {
    use super::Field;

    /// The camera, at the site.
    pub const CAMERA_REG: usize = 19;
    /// The vertical angle the game just loaded, in radians (`s0`).
    pub const ANGLE_VREG: usize = 0;
    /// A camera's views.
    pub const CAMERA_VIEWS: Field<u64> = Field::new(0x18);
    /// The views' first: the view the camera builds.
    pub const VIEWS_FIRST: Field<u64> = Field::new(8);
    /// The vtable of `sead::LookAtCamera`: only such a view is a gameplay view.
    pub const LOOK_AT_CAMERA_VTABLE: u64 = 0x84c1_8a88;
    /// The pointer to CameraMgr's pointer (`0x84ca6bc0`). (also layout::camera: the free view makes the same check)
    pub const CAMERA_MGR_HOLDER: u64 = 0x84ca_6bc0;
    /// CameraMgr's count of cameras.
    pub const CAMERA_MGR_COUNT: Field<u32> = Field::new(32);
    /// CameraMgr's cameras: the first is camera zero, the one that supplies the gameplay view.
    pub const CAMERA_MGR_CAMERAS: Field<u64> = Field::new(40);
    /// A camera's view (camera zero's is the gameplay view).
    pub const CAMERA_VIEW: Field<u64> = Field::new(120);
    /// The smallest vertical lens the scaled angle keeps: 5 degrees, in radians.
    pub const ANGLE_MIN: f32 = 0.087_266_46;
    /// The largest: 140 degrees, in radians.
    pub const ANGLE_MAX: f32 = 2.443_461;
    /// An angle at or past this (pi) is no lens.
    pub const ANGLE_PI: f32 = core::f32::consts::PI;
    /// The percentages the row takes; anything else is 100.
    pub const PERCENT_RANGE: core::ops::RangeInclusive<i32> = 50..=150;
}

/// Damage taken: the hook sites `player.lifeHit` (before the damage's cas: the hit in x9, whole, before the game
/// clamped the life at 0) and `player.lifeWrite` (before the other cas).
pub mod damage {
    use super::Field;

    /// The hit, at `player.lifeHit`.
    pub const HIT_REG: usize = 9;
    /// The life before the write (w11), quarter hearts.
    pub const OLD_REG: usize = 11;
    /// The life the game writes (w12): what the site may change.
    pub const NEW_REG: usize = 12;
    /// The life field written (x13).
    pub const FIELD_REG: usize = 13;
    /// The actor (x19).
    pub const ACTOR_REG: usize = 19;
    /// The actor's life record: its life field is this pointer plus [`LIFE_VALUE_AT`].
    pub const ACTOR_LIFE: Field<u64> = Field::new(7184);
    /// The life's place in the life record.
    pub const LIFE_VALUE_AT: u64 = 8;
    /// The vtable Link's actor has (other actors share it: [`ACTOR_RESOURCE`]'s name tells Link). (also layout::debug)
    pub const PLAYER_VTABLE: u64 = 0x84b6_c460;
    /// The actor's resource record. (also layout::debug)
    pub const ACTOR_RESOURCE: Field<u64> = Field::new(16);
    /// The resource's name, its first four bytes. (also layout::debug)
    pub const RESOURCE_NAME_HEAD: Field<u32> = Field::new(88);
    /// "Play", as the little-endian word.
    pub const PLAYER_NAME_HEAD: u32 = 0x7961_6c50;
    /// The name's next two bytes.
    pub const RESOURCE_NAME_TAIL: Field<u16> = Field::new(92);
    /// "er", as the little-endian half word.
    pub const PLAYER_NAME_TAIL: u16 = 0x7265;
    /// The byte after "Player": its NUL.
    pub const RESOURCE_NAME_END: Field<u8> = Field::new(94);
}

/// Skip title screen: the hook sites `menu.buttonWait` and `menu.buttonWaitNoDecideAnim` (entry: a sequence node
/// starts waiting for a press of a screen's button).
pub mod skip_title {
    use super::Field;

    /// The node (x0).
    pub const NODE_REG: usize = 0;
    /// The node's ScreenName input: `[[node + 0xe8] & !3]` is the name's text.
    pub const NODE_SCREEN_INPUT: Field<u64> = Field::new(0xe8);
    /// The input pointer's tag bits, cleared before it is read.
    pub const INPUT_TAG: u64 = 3;
    /// The most bytes of a screen's name read (the C's 48-byte buffer, its NUL included).
    pub const SCREEN_NAME_MAX: usize = 47;
    /// The build whose offset this is (its main build id): the two sites belong to it.
    pub const SITES_BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
}
