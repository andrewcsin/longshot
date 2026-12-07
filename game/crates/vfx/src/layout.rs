/// Whole gravity routine for the translated comparison: build e0f3ccfa's, where the site table places `vfx.gravity`.
pub const GRAVITY: u64 = 0x8128_1850;
/// The four words of gravity output.
pub const FORCE: u64 = 0x98;
/// Emitter matrix address expected at a rotation site.
pub const MATRIX: u64 = 0xac0;
/// First computed rotation matrix.
pub const ROWS: u64 = 0xa80;
/// Second published matrix.
pub const MATRIX_COPY: u64 = 0xb00;
/// Module mask cleared by the clock pass.
pub const MASK: u64 = 0x28;
/// Primary elapsed clock.
pub const PRIMARY: u64 = 0xe4;
/// Secondary elapsed clock.
pub const SECONDARY: u64 = 0xdc;
/// Emitter mode selecting the secondary clock and optional buffer work.
pub const MODE: u64 = 0x20;
/// First live particle cursor.
pub const FIRST: u64 = 0xcc;
/// End cursor of the particle ring.
pub const LAST: u64 = 0xc8;
/// Published particle count.
pub const COUNT: u64 = 0xd0;
/// Number of slots in the ring.
pub const CAPACITY: u64 = 0x7c;
/// Pointer to published particle records.
pub const LIST: u64 = 0x2c8;
/// Number of old records to clear.
pub const CLEAR_COUNT: u64 = 0x2d0;
/// Pointer to pairs of birth time and lifetime.
pub const TIME_TABLE: u64 = 0x970;
/// Emitter time used by the live-list predicate.
pub const PARTICLE_TIME: u64 = 0xe8;

/// Number of items in a creation input list.
pub const ITEMS: u64 = 8;
/// Distance between item slots.
pub const STRIDE: u64 = 12;
/// Size of a placement or entry record.
pub const RECORD_BYTES: u64 = 48;
/// Pointer to the entry records.
pub const ENTRY_TABLE: u64 = 88;
/// Number of allocated entry records.
pub const ENTRY_CAPACITY: u64 = 96;
/// Published ready word.
pub const ENTRY_READY: u64 = 104;
/// Number of retained entries.
pub const ENTRY_KEPT: u64 = 112;
/// Busy byte cleared on completion.
pub const ENTRY_BUSY: u64 = 116;

/// Three low dirty-index bounds followed by three high bounds.
pub const MARKS: u64 = 0x110;
/// First high dirty-index bound.
pub const HIGH_MARKS: u64 = 0x11c;
/// Number of mark slots in the system.
pub const MARK_COUNT: u64 = 0x568;
/// New low mark.
pub const NEW_LOW: u64 = 0x218;
/// New high mark.
pub const NEW_HIGH: u64 = 0x21c;
/// Whether the second buffer copies its full or marked extent.
pub const COPY_MODE: u64 = 0x220;
/// Optional pointer to the published word.
pub const WORD_AT: u64 = 0x108;
/// First byte in the first buffer's dirty interval.
pub const DIRTY_START: u64 = 0x140;
/// Exclusive end of that dirty interval.
pub const DIRTY_END: u64 = 0x144;
/// Per-buffer dirty or publication flag.
pub const FLAG: [u64; 4] = [0x1b8, 0x288, 0x2e0, 0x4f0];
/// Base pointers for the three copy destinations and draw constants.
pub const BUFFER: [u64; 4] = [0x1d8, 0x2a8, 0x300, 0x508];
/// Per-slot strides for those buffers.
pub const SLOT_BYTES: [u64; 4] = [0x1c0, 0x290, 0x2e8, 0x520];
/// Length of the second buffer for a full copy.
pub const ARRAY_BYTES: u64 = 0x200;
/// Size of an element in a marked copy.
pub const ELEMENT_BYTES: u64 = 0x208;
/// Size of the published draw constants.
pub const DRAW_BYTES: usize = 0x1d0;

/// Current emission interval.
pub const INTERVAL: u64 = 0x5c;
/// Accumulated emission credit.
pub const CREDIT: u64 = 0x60;
/// Elapsed emission time.
pub const TIME: u64 = 0x64;
/// Emission-started flag.
pub const STARTED: u64 = 0x68;
/// Submission packet in the established frame.
pub const PACKET: u64 = 0x70;
/// Emitter pointer within the packet prefix.
pub const PREFIX_EMITTER: usize = 16;
/// Four basis rows in the packet.
pub const BASIS: u64 = 48;
/// Three rotation rows in the packet.
pub const ROTATION: u64 = 112;
/// Translation row in the packet.
pub const TRANSLATION: u64 = 160;

// The builder generates the C address macros from this block.
/// Pointer cell for the origin.
pub const ORIGIN_CELL: u64 = 0x84ca_d728;
/// Pointer cell for sine coefficients.
pub const SINE_CELL: u64 = 0x84ca_2be8;
/// Pointer cell for cosine coefficients.
pub const COSINE_CELL: u64 = 0x84ca_2bf0;
/// Cycle low coefficient row.
pub const CYCLE_LOW: u64 = 0x83ca_3040;
/// Cycle high coefficient row.
pub const CYCLE_HIGH: u64 = 0x83ca_3180;
/// Reverse low coefficient row.
pub const REVERSE_LOW: u64 = 0x83ca_30f8;
/// Reverse high coefficient row.
pub const REVERSE_HIGH: u64 = 0x83ca_35d8;
/// Rotation p coefficient row.
pub const ROTATION_P: u64 = 0x83ca_33e0;
/// Rotation q coefficient row.
pub const ROTATION_Q: u64 = 0x83ca_3138;
/// Rotation c coefficient row.
pub const ROTATION_C: u64 = 0x83e3_ff70;
/// Rotation d coefficient row.
pub const ROTATION_D: u64 = 0x83e4_12b0;
/// Power logarithm table.
pub const POWER_LOG: u64 = 0x85c7_f808;
/// Power exponential table.
pub const POWER_EXP: u64 = 0x85c8_0a10;
/// Power overflow threshold.
pub const POWER_LIMIT: u64 = 0x85b5_8070;
/// Image inputs in the emission packet ABI order.
pub const NUMERIC: [u64; 6] = [SINE_CELL, COSINE_CELL, ROTATION_P, ROTATION_Q, ROTATION_C, ROTATION_D];
/// Names exported to the approved C headers by the build script.
#[allow(dead_code)]
pub const IMAGE_LAYOUT: &[(&str, u64)] = &[
    ("VELOCITY_GENERATOR_TABLE", VELOCITY_GENERATOR_TABLE),
    ("VELOCITY_UNIT_METHOD", VELOCITY_UNIT_METHOD),
    ("VELOCITY_SIGNED_METHOD", VELOCITY_SIGNED_METHOD),
    ("ORIGIN_CELL", ORIGIN_CELL),
    ("SINE_CELL", SINE_CELL),
    ("COSINE_CELL", COSINE_CELL),
    ("CYCLE_LOW", CYCLE_LOW),
    ("CYCLE_HIGH", CYCLE_HIGH),
    ("REVERSE_LOW", REVERSE_LOW),
    ("REVERSE_HIGH", REVERSE_HIGH),
    ("ROTATION_P", ROTATION_P),
    ("ROTATION_Q", ROTATION_Q),
    ("ROTATION_C", ROTATION_C),
    ("ROTATION_D", ROTATION_D),
    ("POWER_LOG", POWER_LOG),
    ("POWER_EXP", POWER_EXP),
    ("POWER_LIMIT", POWER_LIMIT),
];
/// Runtime table for the stock velocity generator.
pub const VELOCITY_GENERATOR_TABLE: u64 = 0x8489a3d8;
/// Unit-interval generator method.
pub const VELOCITY_UNIT_METHOD: u64 = 0x814e6a70;
/// Signed generator method.
pub const VELOCITY_SIGNED_METHOD: u64 = 0x814e6ac0;
/// Read-only axes, signs and rotation rows required by the world and cone paths.
pub const VELOCITY_BASIS: [(u64, u64); 22] = [
    (0x83ca2fe0, 8),
    (CYCLE_LOW, 8),
    (0x83ca3048, 8),
    (0x83ca30b8, 8),
    (REVERSE_LOW, 8),
    (0x83ca3100, 8),
    (ROTATION_Q, 8),
    (CYCLE_HIGH, 8),
    (0x83ca3210, 8),
    (0x83ca3320, 8),
    (ROTATION_P, 8),
    (0x83ca3448, 8),
    (REVERSE_HIGH, 8),
    (0x83ca3618, 8),
    (0x83ca3620, 8),
    (0x83ca3700, 8),
    (0x83ca37c8, 8),
    (ROTATION_C, 16),
    (0x83e40760, 16),
    (ROTATION_D, 16),
    (0x83e414a0, 16),
    (0x83e416e0, 16),
];
/// Distance from the established frame to the caller stack top.
pub const VELOCITY_FRAME: u64 = 0x120;
/// Generator pointer in emission arguments.
pub const VELOCITY_GENERATOR: u64 = 0x18;
/// Generator state offset.
pub const VELOCITY_STATE: u64 = 0x8;
/// Inline attribute binding type in the module.
pub const VELOCITY_TYPE: u64 = 0x84;
/// Particle record pointer in its context.
pub const VELOCITY_RECORD: u64 = 0x28;
/// Stream descriptor pointer in the context.
pub const VELOCITY_STREAM: u64 = 0x8;
/// Particle stride in a stream descriptor.
pub const VELOCITY_STRIDE: u64 = 0x10;
/// Attribute displacement in the module.
pub const VELOCITY_DISPLACEMENT: u64 = 0x78;
/// First dirty-index bound in the descriptor.
pub const VELOCITY_BOUNDS: u64 = 0x20;
/// Offsets for the three direct particle attributes in binding order.
pub const VELOCITY_DIRECT: [u64; 3] = [0, 0xc, 0x28];

// The code each wired piece stands in for (native-hook's README, "Patched code runs translated"): its routine and every
// routine its kernel absorbs rather than calls through the game, (start, bytes) each. Which routines: the piece's kit
// (its port notes). Each length is the routine's instruction count in the lift's function table (`functions.txt`: start,
// instructions), times 4. The build's patches write only main (`exefs_ranges.txt` holds offsets in main), so the spans in
// the SDK never meet one today; they are listed all the same, so each list is the whole code its kernel replaces.
/// Gravity: the routine (342 instructions), its scale and angle getters (4, 13), the SDK power import's veneer (4), the
/// power routine (228) and the helpers it reaches (2, 2, 2, 5, 2, 3), and the rounding import's veneer (4).
pub const GRAVITY_CODE: [(u64, u64); 12] = [
    (GRAVITY, 0x558),
    (0x8003_d210, 0x10),
    (0x8003_d240, 0x34),
    (0x83c6_1d10, 0x10),
    (0x8575_1000, 0x390),
    (0x8575_4d40, 0x8),
    (0x8571_f880, 0x8),
    (0x8575_0a60, 0x8),
    (0x8575_0a70, 0x14),
    (0x8575_0a90, 0x8),
    (0x8575_0ac0, 0xc),
    (0x8581_d6f0, 0x10),
];
/// The library sort both creation stretches call and their kernels replace whole (1261 instructions).
const CREATE_SORT: (u64, u64) = (0x812f_2f40, 0x13b4);
/// Creation's index: f_812eed00 (256 instructions) and the sort. The zero-fill before the stretch and the release
/// after it run translated.
pub const INDEX_CODE: [(u64, u64); 2] = [(0x812e_ed00, 0x400), CREATE_SORT];
/// Creation's entries: f_812ef8c0 (167 instructions) and the sort.
pub const ENTRIES_CODE: [(u64, u64); 2] = [(0x812e_f8c0, 0x29c), CREATE_SORT];
/// Velocity: f_8127a980 (681 instructions), the two set getters (2, 2), the scale and angle getters (4, 13), the
/// attribute store (35), the stream writer (23), the two random methods (9, 11), the SDK generator import's veneer (4),
/// its binding cell (one 8-byte word) and the SDK generator (28).
pub const VELOCITY_CODE: [(u64, u64); 12] = [
    (0x8127_a980, 0xaa4),
    (0x8127_1010, 0x8),
    (0x8127_1020, 0x8),
    (0x8003_d210, 0x10),
    (0x8003_d240, 0x34),
    (0x8003_d280, 0x8c),
    (0x812f_0f60, 0x5c),
    (VELOCITY_UNIT_METHOD, 0x24),
    (VELOCITY_SIGNED_METHOD, 0x2c),
    (0x83c6_26e0, 0x10),
    (0x84cd_f538, 0x8),
    (0x8504_38b0, 0x70),
];
