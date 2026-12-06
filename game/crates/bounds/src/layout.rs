//! Guest layout used by the bounds hooks, build e0f3ccfa.
pub const WINDOW: u64 = 1 << 39;
pub const BOX: u64 = 0x80ba_37a0;
pub const BOUNDING_SPHERE: u64 = 0x800a_8400;
pub const MERGE: u64 = 0x800a_8000;
pub const SHAPE_FN: u64 = 0x835b_a2e0;
pub const MESH_BOX_FN: u64 = 0x835b_6f90;

// Spans occupied by the replaced code and the class and matrix routines which a box can absorb.
pub const BOX_CODE: &[(u64, u64)] = &[(BOX, 0x35d4), (SHAPE_FN, 12), (MESH_BOX_FN, 0x1148), (0x80ba_6d80, 0x5c)];
pub const BOUNDING_SPHERE_CODE: &[(u64, u64)] = &[(BOUNDING_SPHERE, 0x364)];
pub const MERGE_CODE: &[(u64, u64)] = &[(MERGE, 0x104)];
#[cfg(feature = "rotation")]
pub const ROTATION_CODE: &[(u64, u64)] = &[(0x8002_1ca0 + 0x14bc, 0x1bf0 - 0x14bc)];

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
pub const BOX_MODEL_BYTES: usize = 0x300;
pub const BOX_FRAME: usize = 0x300;
pub const MODEL_SHIFT_FLAG: usize = 0x2fc;
pub const MODEL_SHIFT: usize = 0x2d0;
pub const HOLDER_BYTES: usize = 0x28;
pub const MESH_RECORD_BYTES: usize = 0x5c;
pub const MESH_FLAGS: usize = 4;
pub const MESH_SELECTED: usize = 0x5b;
pub const MESH_SELECTOR: usize = 0x18;
pub const SELECTOR_INDEX: usize = 0x34;
pub const MESH_BONES: usize = 0x20;
pub const MESH_SINGLE: usize = 0x54;
pub const MODEL_MESH_COUNT: usize = 36;
pub const CLASS_SHAPE: u64 = 0x1f8;
pub const CLASS_MESH_BOX: u64 = 0x2f8;
pub const MODEL_HOLDER: u64 = 0xf8;
pub const MESH_LOCAL_BOXES: u64 = 0x38;
pub const MODEL_INDICES: usize = 0x30;
pub const MODEL_ENTRIES: usize = 0x100;
pub const MODEL_SHAPES: usize = 0x158;
pub const SHAPE_KEY: usize = 0x18;
pub const MESH_ENTRY_SIZE: usize = 0x70;
pub const MESH_MULTI: usize = 0x5a;
pub const MESH_BONE_COUNT: usize = 0x58;
// Distances below the model-box call's incoming stack top (specification 4.1).
pub const BOX_ARGUMENTS: u64 = 0x258;
pub const BOX_LOCAL: u64 = 0x98;
pub const BOX_ENTRY: u64 = 0x1f8;
pub const BOX_FINISHED: u64 = 0x1e8;
pub const BOX_CORNERS: u64 = 0x180;
pub const BOX_MODEL_KEY: u64 = 0xb8;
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
    pub const ROT_OBJECT_WORD: usize = 0xdc;
    pub const ROT_FRAME_WORD: usize = 0x10c;
    /// Frame offsets and source lanes of the three words saved by the rotation step.
    pub const ROT_SPILLS: [(usize, usize); 3] = [(0x104, 8), (0xe8, 11), (0xec, 10)];
}
