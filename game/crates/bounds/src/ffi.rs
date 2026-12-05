//! The specification headers in kernels/, in the C ABI.
#[repr(C)]
pub struct BoxCall {
    pub mem: *mut u8,
    pub end: u64,
    pub model: u64,
    pub out: u64,
    pub flags: u32,
    pub stack: u64,
    pub shape_fn: u64,
    pub mesh_box_fn: u64,
    pub fz: i32,
    pub fpsr: u32,
}
#[derive(Default)]
#[repr(C)]
pub struct BoxLeft {
    pub parts: u32,
    pub key: u32,
    pub holder: u64,
    pub entry: u64,
    pub local_box: u64,
    pub mesh_box: [u32; 6],
    pub lo: [u32; 4],
    pub hi: [u32; 4],
}
#[derive(Default)]
#[repr(C)]
pub struct BoxResult {
    pub bounds: [u32; 6],
    pub fpsr: u32,
    pub meshes: u32,
    pub boxes: u32,
    pub left: BoxLeft,
    pub why: i32,
}
#[repr(C)]
pub struct BoundingSphere {
    pub mem: *mut u8,
    pub bounds: u64,
    pub owner: u64,
    pub stack: u64,
    pub fz: i32,
    pub why: i32,
    pub spheres: i32,
    pub merged: i32,
    pub replaced: i32,
    pub left: u32,
    pub last: [u32; 5],
}
#[repr(C)]
pub struct Merge {
    pub mem: *mut u8,
    pub out: u64,
    pub a: u64,
    pub b: u64,
    pub fz: i32,
    pub why: i32,
    pub path: i32,
}
unsafe extern "C" {
    pub fn bounds_model_box_80ba37a0(c: &BoxCall, r: &mut BoxResult) -> i32;
    pub fn bounds_bsphere_800a8400(c: &mut BoundingSphere) -> i32;
    pub fn bounds_sphere_800a8000(c: &mut Merge) -> i32;
}

#[repr(C)]
#[cfg(any(test, feature = "rotation"))]
pub struct RotationArgs {
    pub previous: [u32; 9],
    pub latest: [u32; 9],
    pub epsilon: u64,
    pub fz: i32,
}
#[derive(Default)]
#[repr(C)]
#[cfg(any(test, feature = "rotation"))]
pub struct RotationResult {
    pub w: u64,
    pub x: u64,
    pub y: u64,
    pub z: u64,
    pub axis: [u64; 3],
    pub axis_len: u64,
    pub axis_inv: u64,
    pub q_scaled: u32,
    pub axis_scaled: u32,
    pub negative: u32,
    pub ends: u32,
}

#[cfg(test)]
mod tests {
    use super::*;
    use core::mem::{align_of, offset_of, size_of};

    macro_rules! check_layout {
        ($ty:ty, $table:ident, $($field:ident),+) => {{
            const RUST: &[usize] = &[size_of::<$ty>(), align_of::<$ty>(), $(offset_of!($ty, $field)),+];
            unsafe extern "C" { static $table: [usize; RUST.len()]; }
            // SAFETY: the read-only size_t table is compiled from this structure's specification header.
            assert_eq!(unsafe { &$table[..] }, RUST, stringify!($ty));
        }};
    }

    #[test]
    fn c_and_rust_agree_on_every_kernel_layout() {
        check_layout!(
            BoxCall,
            bounds_layout_BoxCall,
            mem,
            end,
            model,
            out,
            flags,
            stack,
            shape_fn,
            mesh_box_fn,
            fz,
            fpsr
        );
        check_layout!(BoxLeft, bounds_layout_BoxLeft, parts, key, holder, entry, local_box, mesh_box, lo, hi);
        check_layout!(BoxResult, bounds_layout_BoxResult, bounds, fpsr, meshes, boxes, left, why);
        check_layout!(
            BoundingSphere,
            bounds_layout_BoundingSphere,
            mem,
            bounds,
            owner,
            stack,
            fz,
            why,
            spheres,
            merged,
            replaced,
            left,
            last
        );
        check_layout!(Merge, bounds_layout_Merge, mem, out, a, b, fz, why, path);
        check_layout!(RotationArgs, bounds_layout_RotationArgs, previous, latest, epsilon, fz);
        check_layout!(
            RotationResult,
            bounds_layout_RotationResult,
            w,
            x,
            y,
            z,
            axis,
            axis_len,
            axis_inv,
            q_scaled,
            axis_scaled,
            negative,
            ends
        );
    }
}
