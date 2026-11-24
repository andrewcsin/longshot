//! The layout of camera: the few fields of the game's a mod's camera rig writes.
//!
//! The camera service ([`crate::camera`]) is handed what it records by the sites that already sit on the game's
//! camera: the free camera's view site (camera zero's view, after the game's own camera update) gives its eye, target
//! and view matrix, and the field of view's lens site gives the projection's vertical angle. It reads none of that
//! itself.
//!
//! What a rig writes: the near plane of the gameplay projection, at the lens site. The site (`camera.lens`, in
//! f_804e48c0 at +0xa38, build e0f3ccfa) is after `ldr s0, [x19, #0x13c]`, and the next instruction stores the angle
//! with `str s0, [x20, #0xa0]`: x20 is the camera's `sead::PerspectiveProjection` there, whose angle is at +0xa0. The
//! rest of the projection's layout is sead's own and agrees with what the repository already reads of it: +0x8 its
//! dirty byte (the same update's `strb w21, [x20, #8]` at `wide.cameraRatio`), the near plane at +0x98 and the far at
//! +0x9c just before the angle, the half-angle's sine, cosine and tangent after it, and the ratio at +0xb0
//! (`wide.projectionRatio`'s `ldp s0, s1, [x0, #0xac]`, the tangent and the ratio). Read from the code, not yet seen in
//! a run.

use crate::mem::Field;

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
