//! Build e0f3ccfa's addresses and the guest fields the hooks read (docs/dev/reference/hooks.md: a callback naming an
//! address belongs to the build whose table names its site; a second build's table brings its own values for these).
//! Each routine takes its arguments in the AArch64 calling convention's registers (x0 up, s0, the stack); the fields
//! are those the kits' interfaces name by meaning (docs/dev/reference/native-physics/).

/// The game build these addresses and fields are of: the hooks are installed only in it.
pub(crate) const BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

// ---- the routines, run whole from their callbacks in check mode ----

/// The convex vertex set's box: `physics.vertexBox`'s function.
pub(crate) const VBOX_FN: u64 = 0x8174_6440;
/// The oriented box's world box (with the transform composition `f_8170341c` it calls): `physics.worldBox`'s.
pub(crate) const WORLDBOX_FN: u64 = 0x81a0_40bc;
/// The body box update of the solver's last substep: `physics.bodyBox`'s.
pub(crate) const BODYBOX_FN: u64 = 0x817d_9d80;
/// The contact set-up: `physics.contact`'s.
pub(crate) const CONTACT_FN: u64 = 0x8177_9980;
/// The EPA points' box: `physics.epaBox`'s.
pub(crate) const EPABOX_FN: u64 = 0x8170_a4e0;
/// The small convex shape's support point: `physics.support`'s.
pub(crate) const SUPPORT_FN: u64 = 0x8174_72e0;
/// The relative placement of two transforms: `physics.relXf`'s.
pub(crate) const RELXF_FN: u64 = 0x8170_36a0;
/// The triangle set-up of the narrow phase: `physics.triangle`'s.
pub(crate) const TRIANGLE_FN: u64 = 0x8017_1a90;

// ---- the code each wired piece stands in for (address, bytes): its routine and every routine its kernel absorbs (none
// of them calls back through the game). A hook answers only while no ExeFS patch of the build writes a byte of them
// (native-hook's `Stock`). The lengths are the lift's function table's (`scripts/re.py fn`: each routine one run,
// its instructions times 4) ----

/// The vertex box: `f_81746440`, 124 instructions, a leaf.
pub(crate) const VBOX_CODE: [(u64, u64); 1] = [(VBOX_FN, 124 * 4)];
/// The world box: `f_81a040bc`, 128 instructions, and the transform composition `f_8170341c` it calls, 44.
pub(crate) const WORLDBOX_CODE: [(u64, u64); 2] = [(WORLDBOX_FN, 128 * 4), (0x8170_341c, 44 * 4)];
/// The EPA box: `f_8170a4e0`, 119 instructions, a leaf.
pub(crate) const EPABOX_CODE: [(u64, u64); 1] = [(EPABOX_FN, 119 * 4)];
/// The relative placement: `f_817036a0`, 111 instructions, a leaf.
pub(crate) const RELXF_CODE: [(u64, u64); 1] = [(RELXF_FN, 111 * 4)];

// ---- the module's data the kernels are given (read at each call, never pinned) ----

/// The shared initial bound (four singles): the vertex box's and the EPA box's initial corners, the body box's
/// convex vertex bound (its first three).
pub(crate) const INITIAL_BOUND: u64 = 0x83eb_0c20;
/// The cell holding the physics constants block's address (the world box's, the body box's, the support point's
/// padding block).
pub(crate) const CONSTANTS_CELL: u64 = 0x84ca_4680;
/// The cell holding the shape registry's table's address (the body box's shape routine by type).
pub(crate) const SHAPE_TABLE_CELL: u64 = 0x84ca_78c8;
/// The support point's grouping policy (four bytes, by the count's low two bits), its initial labels (16 bytes), its
/// triangle choices (8 signed bytes) and the cell holding its round block's address.
pub(crate) const SUPPORT_GROUPING: u64 = 0x83eb_4560;
pub(crate) const SUPPORT_LABELS: u64 = 0x83eb_0910;
pub(crate) const SUPPORT_THREE_WAY: u64 = 0x83eb_09b0;
pub(crate) const SUPPORT_ROUND_CELL: u64 = 0x84cb_8120;
/// The triangle set-up's unit pair (two singles, read-only data).
pub(crate) const TRIANGLE_UNIT: u64 = 0x83eb_0a30;

/// The body box's three shape box routines, by what the registry's row names for the shape's type.
pub(crate) const CONVEX_BOX_FN: u64 = 0x8173_e2ac;
pub(crate) const SEGMENT_BOX_FN: u64 = 0x8174_bb00;

// ---- the box results (the vertex box, the world box, the EPA box): two corners of four singles ----

pub(crate) const BOX_BYTES: usize = 32;

// ---- the vertex box's arguments ----

pub(crate) const VBOX_DESCRIPTOR_X: usize = 0;
pub(crate) const VBOX_TRANSFORM_X: usize = 1;
pub(crate) const VBOX_BOX_X: usize = 2;

// ---- the world box's ----

pub(crate) const WORLDBOX_SHAPE_X: usize = 0;
pub(crate) const WORLDBOX_TRANSFORM_X: usize = 1;
pub(crate) const WORLDBOX_BOX_X: usize = 2;

// ---- the body box update's ----

pub(crate) const BODY_CONTEXT_X: usize = 0;
pub(crate) const BODY_MOTION_X: usize = 1;
pub(crate) const BODY_RECORD_X: usize = 2;
pub(crate) const BODY_PREVIOUS_X: usize = 3;
pub(crate) const BODY_BODY_X: usize = 4;
pub(crate) const BODY_STATE_X: usize = 5;
/// The body's bytes (all of them the routine may write).
pub(crate) const BODY_BYTES: usize = 192;
/// The body's flag byte (bit 3: the box inline) and its shape's address.
pub(crate) const BODY_INLINE: u64 = 140;
pub(crate) const INLINE_BIT: u8 = 1 << 3;
pub(crate) const BODY_SHAPE: u64 = 120;
/// The shape's type byte; the registry's row of a type (bytes) and its box routine's word in the row.
pub(crate) const SHAPE_TYPE: u64 = 24;
pub(crate) const SHAPE_ROW: u64 = 512;
pub(crate) const ROW_BOX_FN: u64 = 24;
/// The thread context's first stream block, the second stream's holder (its signed index byte) and entries (80 bytes
/// each; an entry's writer, whose first word is the block).
pub(crate) const CTX_FIRST_BLOCK: u64 = 1568;
pub(crate) const CTX_HOLDER: u64 = 1888;
pub(crate) const CTX_ENTRIES: u64 = 1896;
pub(crate) const HOLDER_INDEX: u64 = 677;
pub(crate) const ENTRY_BYTES: u64 = 80;
pub(crate) const ENTRY_WRITER: u64 = 32;
/// A stream block's header (32 bits: the bytes used in its low 16) and where its records start; an append's slot
/// (a call appends at most two to one block).
pub(crate) const BLOCK_HEADER: usize = 4;
pub(crate) const BLOCK_RECORDS: u64 = 32;
pub(crate) const APPEND_SLOT: usize = 16;

// ---- the contact set-up's ----

/// x0 bit 0: only body A moves.
pub(crate) const CONTACT_ONE_BODY_X: usize = 0;
pub(crate) const CONTACT_STEP_X: usize = 1;
pub(crate) const CONTACT_MANIFOLD_X: usize = 2;
pub(crate) const CONTACT_PAIR_X: usize = 3;
pub(crate) const CONTACT_MASSES_X: usize = 4;
/// w5 bits 0 and 1.
pub(crate) const CONTACT_SOLVER_BITS_X: usize = 5;
pub(crate) const CONTACT_BODY_A_X: usize = 6;
pub(crate) const CONTACT_BODY_B_X: usize = 7;
/// The impulse sum (s0).
pub(crate) const CONTACT_IMPULSE_V: usize = 0;
/// The stack arguments at entry: four bytes (8 apart), the record's size (32 bits), the record's address; their span.
pub(crate) const STACK_RECORD_FLAG: usize = 0x00;
pub(crate) const STACK_EXTRAS: usize = 0x08;
pub(crate) const STACK_FRICTION: usize = 0x10;
pub(crate) const STACK_FLAG_12: usize = 0x18;
pub(crate) const STACK_BLOCK_SIZE: usize = 0x20;
pub(crate) const STACK_OUT: usize = 0x28;
pub(crate) const STACK_ARGS: u64 = 0x30;
/// The manifold's point count (signed 32 bits) and its property record's address.
pub(crate) const MANIFOLD_COUNT: u64 = 0x58;
pub(crate) const MANIFOLD_REF: u64 = 0xa0;
/// The masses block's cache address; the cache rows the call writes (from +0x10: C0, C1, C2).
pub(crate) const MASSES_CACHE: u64 = 0x20;
pub(crate) const CACHE_ROWS: u64 = 0x10;
pub(crate) const CACHE_ROWS_BYTES: usize = 0x30;
/// One cache row's bytes (C2, written only with friction, is the last).
pub(crate) const CACHE_ROW: usize = 0x10;
/// The property record's flag byte.
pub(crate) const REF_FLAG: u64 = 0x2c;
/// The record: its header, a row per point, the friction rows, the extras block's head and its records by bit
/// (bits 0 to 4), the 8-byte tail when the extras byte is 0x20 or more.
pub(crate) const RECORD_HEADER: usize = 0x40;
pub(crate) const RECORD_ROW: usize = 0x20;
pub(crate) const RECORD_FRICTION: usize = 0x80;
pub(crate) const EXTRAS_HEAD: usize = 16;
pub(crate) const EXTRAS_RECORD: [usize; 5] = [16, 16, 32, 32, 32];
pub(crate) const EXTRAS_TAIL: usize = 8;

// ---- the EPA box's ----

pub(crate) const EPA_POINTS_X: usize = 0;
/// The point count (w1, signed).
pub(crate) const EPA_COUNT_X: usize = 1;
pub(crate) const EPA_TRANSFORM_X: usize = 2;
pub(crate) const EPA_BOX_X: usize = 3;

// ---- the support point's ----

pub(crate) const SUPPORT_DESCRIPTOR_X: usize = 0;
pub(crate) const SUPPORT_DIRECTION_X: usize = 1;
pub(crate) const SUPPORT_RESULT_X: usize = 2;
pub(crate) const SUPPORT_RESULT_BYTES: usize = 16;

// ---- the relative placement's ----

pub(crate) const RELXF_RESULT_X: usize = 0;
pub(crate) const RELXF_REFERENCE_X: usize = 1;
pub(crate) const RELXF_SUBJECT_X: usize = 2;
pub(crate) const RELXF_RESULT_BYTES: usize = 80;

// ---- the triangle set-up's ----

pub(crate) const TRIANGLE_WORK_X: usize = 0;
pub(crate) const TRIANGLE_SHAPE_X: usize = 1;
/// The shape's array displacement fields (signed 32 bits, from the field's own address): vertices, planes, marks.
pub(crate) const SHAPE_VERTICES: u64 = 56;
pub(crate) const SHAPE_PLANES: u64 = 64;
pub(crate) const SHAPE_MARKS: u64 = 80;
/// The arrays' bytes the call writes: four vertices, four planes, the marks from mark array +3 (bytes 3 and 7).
pub(crate) const VERTICES_BYTES: usize = 48;
pub(crate) const PLANES_BYTES: usize = 64;
pub(crate) const MARKS_FROM: u64 = 3;
pub(crate) const MARKS_BYTES: usize = 5;
/// The shape's fields the call writes: the flags, the tag, the count, the extra word (offset, bytes).
pub(crate) const SHAPE_WRITTEN: [(u64, u64); 4] = [(26, 2), (48, 8), (60, 4), (104, 4)];
/// The mark bytes the call writes (from the mark array).
pub(crate) const MARK_BYTES_WRITTEN: [u64; 2] = [3, 7];
/// The shape's fields span the call reads and writes (flags at +26 to the extra word's end at +108).
pub(crate) const SHAPE_FIELDS: u64 = 26;
pub(crate) const SHAPE_FIELDS_BYTES: usize = 82;

// ---- the stack below the stack pointer at entry the routines and their callees use (their frames, written before
// their inputs are read) ----

/// The body box update's own frame (304 bytes) and the deepest it absorbs below it, the world box's (112 bytes).
pub(crate) const BODYBOX_FRAME: u64 = 304 + 112;
