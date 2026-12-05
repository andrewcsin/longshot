//! Guest layout used by the three entry hooks, build e0f3ccfa.
pub const WINDOW: u64 = 1 << 39;
pub const BOX: u64 = 0x80ba_37a0;
pub const BOUNDING_SPHERE: u64 = 0x800a_8400;
pub const MERGE: u64 = 0x800a_8000;
pub const SHAPE_FN: u64 = 0x835b_a2e0;
pub const MESH_BOX_FN: u64 = 0x835b_6f90;

pub const DESCRIPTOR: usize = 0;
pub const RECORD: usize = 56;
pub const PALETTE: usize = 32;
pub const INDICES: usize = 32;
pub const SPHERES: usize = 64;
pub const SINGLE_INDEX: usize = 84;
pub const COUNT: usize = 88;
pub const SEVERAL: usize = 90;
pub const FRAME: u64 = 144;
pub const STACK_RESIDUE: u64 = 28;
pub const RECORD_SIZE: usize = 32;
pub const MATRIX_SIZE: usize = 64;
pub const SPHERE_SIZE: usize = 16;
pub const BOX_SIZE: usize = 24;
