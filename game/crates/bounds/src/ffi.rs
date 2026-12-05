//! The three specification headers in kernels/, in the C ABI.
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
pub struct BoxResult {
    pub bounds: [u32; 6],
    pub fpsr: u32,
    pub meshes: u32,
    pub boxes: u32,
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
