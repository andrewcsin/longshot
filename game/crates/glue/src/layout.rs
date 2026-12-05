//! Entry arguments and guest layouts of the physics glue.

pub const BOX_TRANSFORM: u64 = 0x8082_5860;
pub const MATRIX_QUAT: u64 = 0x801c_0d7c;
pub const MATRIX_QUAT_COPY: u64 = 0x804f_8990;
pub const QS_POINT: u64 = 0x8017_1890;

pub const ARG_0: usize = 0;
pub const ARG_1: usize = 1;
pub const ARG_2: usize = 2;

pub const CONSTANTS_PTR: u64 = 0x84ca_4680;
pub const BIAS: u64 = 0x50;
pub const HALF: u64 = 0x150;
pub const PAIR_BYTES: u64 = 8;
pub const VECTOR_BYTES: usize = 16;
pub const MATRIX_BYTES: u64 = 48;
pub const QS_TRANSFORM_BYTES: u64 = 48;
pub const BOX_TRANSFORM_BYTES: u64 = 0x4c;
pub const BOX_BYTES: usize = 32;

pub mod damping {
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

    pub const BLEND: u32 = 0x60;
    pub const RECORD: u64 = 16;
    pub const SCRATCH_BELOW_FRAME: u64 = 4096;
    pub const FRAME: usize = 400;
    pub const FRAME_VALUES: u64 = 32;
    pub const RADIUS_FLOOR: usize = 12;
    pub const INV_STEP: usize = 16;
    pub const NEG_STRENGTH: usize = 20;
    pub const ANCHOR_Z: usize = 24;
    pub const ANCHOR_Y: usize = 28;
    pub const SETTINGS_FIRST: u64 = 28;
    pub const SETTINGS_BYTES: u64 = 52;
}
