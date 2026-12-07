//! Entry addresses, arguments and physics layouts for build e0f3ccfa.

/// Box transform entry.
pub const BOX_TRANSFORM: u64 = 0x8082_5860;
/// First matrix-to-quaternion entry.
pub const MATRIX_QUAT: u64 = 0x801c_0d7c;
/// Second matrix-to-quaternion entry, with the same ABI.
pub const MATRIX_QUAT_COPY: u64 = 0x804f_8990;
/// QsTransform point entry.
pub const QS_POINT: u64 = 0x8017_1890;

// The routines' code, in bytes: the lift's function table (its gen/functions.txt, `<entry> <instructions> <unit>`)
// gives each entry's instruction count, four bytes each. Each routine is a leaf that calls nothing (the leaves' SPEC),
// so a piece's code is its routine alone.
/// The box transform's code (143 instructions).
pub const BOX_TRANSFORM_CODE: u64 = 143 * 4;
/// The first matrix-to-quaternion entry's code (67 instructions).
pub const MATRIX_QUAT_CODE: u64 = 67 * 4;
/// The second matrix-to-quaternion entry's code (67 instructions).
pub const MATRIX_QUAT_COPY_CODE: u64 = 67 * 4;
/// The QsTransform point entry's code (36 instructions).
pub const QS_POINT_CODE: u64 = 36 * 4;

pub const ARG_0: usize = 0;
pub const ARG_1: usize = 1;
pub const ARG_2: usize = 2;

/// Slot pointing to the game's vector constants.
pub const CONSTANTS_PTR: u64 = 0x84ca_4680;
/// Bias pair in the vector constants.
pub const BIAS: u64 = 0x50;
/// Half pair in the vector constants.
pub const HALF: u64 = 0x150;
/// Two binary32 values.
pub const PAIR_BYTES: u64 = 8;
/// A four-lane point or quaternion.
pub const VECTOR_BYTES: usize = 16;
/// A rotation matrix with three padded columns.
pub const MATRIX_BYTES: u64 = 48;
/// Translation, quaternion, and scale.
pub const QS_TRANSFORM_BYTES: u64 = 48;
/// Three columns, translation, and offset in the box transform.
pub const BOX_TRANSFORM_BYTES: u64 = 0x4c;
/// The minimum and maximum corners.
pub const BOX_BYTES: usize = 32;

pub mod damping {
    // Live registers at the site reached after the two power calls.
    pub const VELOCITY: usize = 19;
    pub const SETTINGS: usize = 20;
    pub const BLEND_MODE: usize = 21;
    pub const WEIGHT: usize = 22;
    pub const POSITION: usize = 23;
    pub const PREVIOUS: usize = 24;
    pub const COUNT: usize = 25;
    pub const FRAME_POINTER: usize = 29;
    pub const STACK: usize = 31;
    pub const POWER_A: usize = 8;
    pub const POWER_B: usize = 0;
    pub const TIME_EXPONENT: usize = 9;
    pub const RESTORED_ANCHOR_X: usize = 12;
    pub const ANCHOR_X: usize = 13;
    pub const ONE: usize = 15;
    pub const UNIT_BITS: u32 = 1.0_f32.to_bits();

    /// Mode bits selecting the blended damping computation.
    pub const BLEND: u32 = 0x60;
    /// The stride of all four particle arrays.
    pub const RECORD: u64 = 16;
    /// Reserved scratch for calls below the current frame.
    pub const SCRATCH_BELOW_FRAME: u64 = 4096;
    /// Current frame size, including the saved caller registers.
    pub const FRAME: usize = 400;
    /// The initial frame bytes containing the inputs to the damping kernel.
    pub const FRAME_VALUES: u64 = 32;
    pub const RADIUS_FLOOR: usize = 12;
    pub const INV_STEP: usize = 16;
    pub const NEG_STRENGTH: usize = 20;
    pub const ANCHOR_Z: usize = 24;
    pub const ANCHOR_Y: usize = 28;
    /// The range of settings read by the kernel begins here.
    pub const SETTINGS_FIRST: u64 = 28;
    /// The length of the settings range read by the kernel.
    pub const SETTINGS_BYTES: u64 = 52;
}
