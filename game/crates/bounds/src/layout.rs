//! Guest layout used by the bounds hooks, build e0f3ccfa.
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
pub const MODEL_MESH_COUNT: usize = 36;
pub const BOX_SAVED: u64 = 96;
pub const SPHERE_SAVED: u64 = 16;
pub const LAST_PROJECTION: u64 = 48;
pub const BOX_SIZE: usize = 24;

#[cfg(feature = "rotation")]
pub mod rotation {
    pub const THRESHOLDS: [(usize, u32); 2] = [(8, 0.005f32.to_bits()), (9, 0.03f32.to_bits())];
    pub const ROT_EPSILON: u64 = 0x83ca_3340;
    pub const ROT_EPSILON_PAGE: u64 = ROT_EPSILON & !0xfff;
    pub const ROT_PREVIOUS: usize = 0x80;
    pub const ROT_LATEST: usize = 0xb0;
    pub const ROT_MATRIX_BYTES: u64 = 44;
    pub const ROT_OBJECT_WORD: usize = 0xdc;
    pub const ROT_FRAME_WORD: usize = 0x10c;
    /// Frame offsets and source lanes of the three words saved by the rotation step.
    pub const ROT_SPILLS: [(usize, usize); 3] = [(0x104, 8), (0xe8, 11), (0xec, 10)];
}
