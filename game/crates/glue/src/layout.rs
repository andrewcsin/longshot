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
