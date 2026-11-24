//! The layout of camera: the few fields of the game's a mod's camera rig writes.
//!
//! The camera service ([`crate::camera`]) is handed what it records by the sites that already sit on the game's
//! camera: the free camera's view site (camera zero's view, after the game's own camera update) gives its eye, target
//! and view matrix, and the field of view's lens site gives the projection's vertical angle. It reads none of that
//! itself.
//!
//! What a rig writes: the player camera's yaw at `camera.update` (below), and the near plane of the gameplay
//! projection at the lens site. The site (`camera.lens`, in f_804e48c0 at +0xa38, build e0f3ccfa) is after `ldr s0,
//! [x19, #0x13c]`, and the next instruction stores the angle with `str s0, [x20, #0xa0]`: x20 is the camera's
//! `sead::PerspectiveProjection` there, whose angle is at +0xa0. The rest of the projection's layout is sead's own and agrees with what the repository already reads of it: +0x8 its
//! dirty byte (the same update's `strb w21, [x20, #8]` at `wide.cameraRatio`), the near plane at +0x98 and the far at
//! +0x9c just before the angle, the half-angle's sine, cosine and tangent after it, and the ratio at +0xb0
//! (`wide.projectionRatio`'s `ldp s0, s1, [x0, #0xac]`, the tangent and the ratio). Read from the code, not yet seen in
//! a run.
//!
//! The player camera (`camera.update`, f_80644c80's entry, x0) is the one host/mouse_native.c turns with the mouse:
//! its pitch limits at +0x178, its pitch at +0x18c and its yaw at +0x1a4 (degrees; the yaw falls as the view turns
//! right, wrapped at 180), its state at +0x204 (3 while it follows Link by itself, 4 while the player turns it; any
//! other, another camera draws). Found there with write watchpoints; the same fields, read the same way.

use crate::mem::Field;

/// `camera.update`: the register holding the player camera.
pub const PLAYER_CAMERA_REG: usize = 0;
/// Of the player camera: its lowest and highest pitch (two f32, degrees). (also host/mouse_native.c)
pub const PLAYER_CAMERA_LIMITS: u64 = 0x178;
/// Of the player camera: its pitch (f32, degrees). (also host/mouse_native.c)
pub const PLAYER_CAMERA_PITCH: Field<f32> = Field::new(0x18c);
/// Of the player camera: its yaw (f32, degrees). (also host/mouse_native.c)
pub const PLAYER_CAMERA_YAW: Field<f32> = Field::new(0x1a4);
/// Of the player camera: its state (u32). (also host/mouse_native.c)
pub const PLAYER_CAMERA_STATE: Field<u32> = Field::new(0x204);
/// The player camera's states while it is the view: following Link by itself, and turned by the player.
pub const PLAYER_CAMERA_FREE: [u32; 2] = [3, 4];

/// `camera.lens`: the register holding the gameplay camera's perspective projection.
pub const LENS_PROJECTION_REG: usize = 20;
/// Of a perspective projection: its dirty byte; not 0, its matrix is built again before it is used.
pub const PROJECTION_DIRTY: Field<u8> = Field::new(0x8);
/// Of a perspective projection: the near plane, in metres (f32).
pub const PROJECTION_NEAR: Field<f32> = Field::new(0x98);
/// Of a perspective projection: the vertical angle, in radians (f32): what the lens site's next instruction stores.
pub const PROJECTION_ANGLE: Field<f32> = Field::new(0xa0);

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_projection_is_seads() {
        // (near, far, then the angle; the ratio 0x10 after the angle: sine, cosine, tangent between)
        assert_eq!(PROJECTION_NEAR.offset() + 8, PROJECTION_ANGLE.offset());
        assert_eq!(PROJECTION_ANGLE.offset() + 0x10, crate::layout::sysmods::wide::PROJECTION_RATIO.offset());
    }
}
