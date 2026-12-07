//! Build e0f3ccfa's addresses and the guest fields the hooks read (docs/dev/reference/hooks.md: a callback naming an
//! address belongs to the build whose table names its site; a second build's table brings its own values for these).
//! The field offsets are the kernels' interfaces' (`kernels/reverb_kernel.h`; SPEC.md of each piece), held to the C
//! compiler's layout by `ffi`'s test.

// ---- the reverb (fx.reverb): the buffer processor, whole ----

/// The reverb's buffer processor: `fx.reverb`'s function, run whole from its callback in check mode.
pub(crate) const REVERB_FN: u64 = 0x8372_a5a0;
/// Its length: 610 instructions (the lift's function table, `functions.txt`; the span the offline proof ran).
pub(crate) const REVERB_FN_BYTES: u64 = 610 * 4;
/// The sample helper it calls for two and four channels, which the kernel stands in for too (it calls nothing back
/// through the game), and its length: 480 instructions (the lift's function table, as above).
pub(crate) const REVERB_HELPER_FN: u64 = 0x8372_af30;
pub(crate) const REVERB_HELPER_BYTES: u64 = 480 * 4;
/// The code the reverb's kernel stands in for: the routine and its helper (`native_hook::Stock`).
pub(crate) const REVERB_CODE: [(u64, u64); 2] = [(REVERB_FN, REVERB_FN_BYTES), (REVERB_HELPER_FN, REVERB_HELPER_BYTES)];

/// Its arguments at entry: the effect object, the channel count (low 32 bits), the block of six sample-buffer
/// addresses, the sample count (low 32 bits, signed).
pub(crate) const REVERB_EFFECT_X: usize = 0;
pub(crate) const REVERB_CHANNELS_X: usize = 1;
pub(crate) const REVERB_BLOCK_X: usize = 2;
pub(crate) const REVERB_COUNT_X: usize = 3;

/// The block of sample-buffer addresses: six 64-bit addresses (front left, front right, centre, LFE, rear left, rear
/// right).
pub(crate) const BLOCK_BYTES: u64 = 48;

/// The routine's own frame below the stack pointer at its entry (its saved registers and temporaries: none of the
/// call's inputs or outputs may lie there).
pub(crate) const REVERB_FRAME: u64 = 0x50;

/// The effect object as the kernel's interface has it (`ReverbEffect`): its size, and the part the reverb reads and
/// writes (the bytes before it belong to the rest of the game).
pub(crate) const EFFECT_BYTES: u64 = 0x610;
pub(crate) const EFFECT_FROM: u64 = 0x2a0;
pub(crate) const PART_BYTES: u64 = EFFECT_BYTES - EFFECT_FROM;

/// Its fields the hook reads to check the call (`reverb_kernel.h`'s names).
pub(crate) const ON: u64 = 0x2a0;
pub(crate) const MUTE: u64 = 0x2a1;
pub(crate) const STAGE1_ON: u64 = 0x300;
pub(crate) const S1_LINE: u64 = 0x350;
pub(crate) const S1_LEN: u64 = 0x370;
pub(crate) const S1_POS: u64 = 0x388;
pub(crate) const S1_CELLS: u64 = 0x3a0;
pub(crate) const S1_FILTER: u64 = 0x3f0;
pub(crate) const S1_CELLS_LEN: u64 = 0x3d0;
pub(crate) const S1_CELLS_WRITE: u64 = 0x3d4;
pub(crate) const S1_CELLS_READ: u64 = 0x3d8;
pub(crate) const STAGE2_ON: u64 = 0x450;
pub(crate) const S2_CELLS: u64 = 0x490;
pub(crate) const S2_CELLS_LEN: u64 = 0x49c;
pub(crate) const S2_CELLS_POS: u64 = 0x4a0;
pub(crate) const S2_A_LINE: u64 = 0x4a8;
pub(crate) const S2_A_LEN: u64 = 0x4c8;
pub(crate) const S2_A_POS: u64 = 0x4d8;
pub(crate) const S2_FILTER: u64 = 0x500;
pub(crate) const S2_B_LINE: u64 = 0x520;
pub(crate) const S2_B_POS: u64 = 0x540;
pub(crate) const S2_B_LEN: u64 = 0x550;

/// The state fields a call that runs a stage writes (SPEC.md section 9), each `(offset, bytes)`: stage 1's write place
/// and four delays, its cell line's write and read places, its filter; stage 2's cell place, its first lines' places,
/// its filter, its second lines' places.
pub(crate) const S1_STATE: [(u64, u64); 3] = [(S1_POS, 20), (S1_CELLS_WRITE, 8), (S1_FILTER, 16)];
pub(crate) const S2_STATE: [(u64, u64); 4] = [(S2_CELLS_POS, 4), (S2_A_POS, 16), (S2_FILTER, 16), (S2_B_POS, 16)];

/// A delay line's longest length the interface takes (cells).
pub(crate) const LINE_MAX: i32 = 1 << 24;
/// A line's cell: a float, or (the two cell lines) four.
pub(crate) const CELL: u64 = 4;
pub(crate) const CELL4: u64 = 16;

/// The longest buffer the kernel takes (samples); a longer one runs lifted.
pub(crate) const COUNT_MAX: i32 = 4096;

/// The routine's constants in the game's image (SPEC.md section 10, `ReverbConstants`): the four mixing vectors, the two
/// fold vectors, the interpolation table (128 rows of four floats), the mono scale.
pub(crate) const MIX_AT: [u64; 4] = [0x83e4_1600, 0x83e4_0740, 0x83e4_0cf0, 0x83e4_0990];
pub(crate) const FOLD_AT: [u64; 2] = [0x83e4_1820, 0x83e4_0750];
pub(crate) const TABLE_AT: u64 = 0x83f8_3f20;
pub(crate) const MONO_AT: u64 = 0x83e6_07fc;

// ---- the emitter axes (fx.emitterAxes): the effect link's "set the emitter's matrix", whole ----

/// The routine: `fx.emitterAxes`'s function (check mode).
pub(crate) const EMITTER_FN: u64 = 0x8012_ba70;
/// Its length: 88 instructions (the lift's function table, `functions.txt`; the span the offline proof ran). It calls
/// nothing, so it is the whole of the code the kernel stands in for (`native_hook::Stock`).
pub(crate) const EMITTER_FN_BYTES: u64 = 88 * 4;
pub(crate) const EMITTER_CODE: [(u64, u64); 1] = [(EMITTER_FN, EMITTER_FN_BYTES)];
/// Its arguments: the object, the matrix (64 bytes: three axes and a position row).
pub(crate) const EMITTER_OBJECT_X: usize = 0;
pub(crate) const EMITTER_MATRIX_X: usize = 1;
pub(crate) const MATRIX_BYTES: u64 = 64;
/// Where in the object the routine stores the matrix's plain copy, and the 80 bytes of the kernel's answer.
pub(crate) const EMITTER_COPY: u64 = 0x70;
pub(crate) const EMITTER_OUT: u64 = 0x270;
pub(crate) const EMITTER_OUT_BYTES: u64 = 80;
/// The copy's word the routine stores before it has read the whole matrix: a matrix over it (other than at the copy's
/// own place) is read changed, so the call is declined.
pub(crate) const EMITTER_EARLY: u64 = 0x78;
pub(crate) const EMITTER_EARLY_BYTES: u64 = 8;

// ---- the angle fraction (fx.angle): a sound's angle against an axis as a fraction between two limits, whole ----

/// The routine: `fx.angle`'s function (check mode).
pub(crate) const ANGLE_FN: u64 = 0x806f_e5f0;
/// Its length: 338 instructions (the lift's function table, `functions.txt`; the span the offline proof ran). It calls
/// nothing, so it is the whole of the code the kernel stands in for (`native_hook::Stock`).
pub(crate) const ANGLE_FN_BYTES: u64 = 338 * 4;
pub(crate) const ANGLE_CODE: [(u64, u64); 1] = [(ANGLE_FN, ANGLE_FN_BYTES)];
/// Its arguments: the point (three floats), the listener's 3x4 matrix, the two angle limits, the two axis numbers (low
/// 32 bits each), and the spread (the low float of v0).
pub(crate) const ANGLE_POSITION_X: usize = 0;
pub(crate) const ANGLE_MATRIX_X: usize = 1;
pub(crate) const ANGLE_LO_X: usize = 2;
pub(crate) const ANGLE_HI_X: usize = 3;
pub(crate) const ANGLE_AXIS_X: usize = 4;
pub(crate) const ANGLE_SIDE_X: usize = 5;
pub(crate) const ANGLE_SPREAD_V: usize = 0;
/// Its result: the fraction, the low float of v0 (the rest of the register zero).
pub(crate) const ANGLE_RESULT_V: usize = 0;
pub(crate) const POSITION_BYTES: u64 = 12;
pub(crate) const LISTENER_BYTES: u64 = 48;
/// The routine's own frame below the stack pointer (no input may lie there: it writes the frame while it reads them).
pub(crate) const ANGLE_FRAME: u64 = 0x60;
/// The image's cell holding the engine's arctangent table's address, and the table's bytes (129 rows of an angle and a
/// slope).
pub(crate) const ATAN_TABLE_CELL: u64 = 0x84cb_4a78;
pub(crate) const ATAN_TABLE_BYTES: u64 = 129 * 8;
/// The image's float the spread's ratio counts as zero at or below (the kernel's `near_limit`).
pub(crate) const NEAR_LIMIT_AT: u64 = 0x83e6_04ac;

/// The stack pointer.
pub(crate) const SP: usize = 31;

/// The game build these addresses and fields are of: the hooks are installed for it alone ([`crate::callbacks`]).
pub(crate) const BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";
