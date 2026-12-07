//! Build e0f3ccfa's addresses and the guest fields the hooks read (docs/dev/reference/hooks.md: a callback naming an
//! address belongs to the build whose table names its site; a second build's table brings its own values for these).
//! The registers each routine takes its arguments in are the AArch64 calling convention's; the stretch's are the ones
//! `f_81500200` keeps them in (the site's signature holds them to it).

/// The game build these addresses and fields are of: the hooks are installed only in it.
pub(crate) const BUILD: &str = "e0f3ccfaf50065ae4ea01eb5aeb13b1a45da3348";

// ---- the routines, run whole from their callbacks in check mode ----

/// The additive blend, rotation as three angles: `animation.blend`'s function.
pub(crate) const BLEND_FN: u64 = 0x814f_6c60;
/// The blend whose rotation may be a quaternion: `animation.blendQuat`'s.
pub(crate) const BLEND_QUAT_FN: u64 = 0x814f_7080;
/// A bone's rotation as three rows: `animation.rotRows`'.
pub(crate) const ROT_ROWS_FN: u64 = 0x814f_5430;
/// One bone's curves at a frame: `animation.curves`'.
pub(crate) const CURVES_FN: u64 = 0x814f_0620;
/// The world matrices: `animation.world`'s.
pub(crate) const WORLD_FN: u64 = 0x8150_1180;
/// The bone matrices: `animation.bones`'.
pub(crate) const BONES_FN: u64 = 0x814f_9460;
/// The world matrices' only caller, which ends in a tail branch to them.
pub(crate) const WORLD_CALLER_FN: u64 = 0x8150_0960;
/// The bone matrices' thunk, which tail-branches to them.
pub(crate) const BONES_THUNK_FN: u64 = 0x802c_8380;
/// Main's import stub for `sqrtf`, which the bone matrices call.
pub(crate) const SQRTF_STUB: u64 = 0x83c6_1d40;
/// The routine the palette's loops are in (`animation.palette` at its +0x30, the loops' way out at +0x330).
pub(crate) const PALETTE_FN: u64 = 0x8150_0200;

// ---- the code each wired piece stands in for (`native_hook::Stock`: a patched byte runs the piece lifted) ----
//
// Each span runs from a routine's entry to the next function's entry in the lift's function table of this build
// (`functions.txt` of the lift's `gen/`, a line a function: entry, instructions, unit), so it holds every instruction
// the table gives the routine (the count in each comment, times 4 bytes) and the padding after them. The routines
// are the piece's own, the ones its kernel computes itself instead of calling (the curves' key searches and
// evaluators, the bone matrices' `sqrtf` stub) and the callers the kits' port notes name (the world matrices' caller,
// the bone matrices' thunk); the code before and after the palette's loops is in its span too, as the hook's answer
// rests on what that code leaves and reads (the loops are 0x81500230 to 0x81500530 of it).

/// `f_814f5430` (195 instructions).
pub(crate) static ROT_ROWS_CODE: native_hook::Stock = native_hook::Stock::new(&[(ROT_ROWS_FN, 0x310)]);
/// `f_814f0620` (51 instructions), then the twelve functions of [`CURVE_LIB`] it calls through the library's tables,
/// which the kernel evaluates itself: the key searches (91, 95, 95 instructions), the cubic (44, 56, 56), linear (26,
/// 33, 33) and step (11, 14, 14) evaluators.
pub(crate) static CURVES_CODE: native_hook::Stock = native_hook::Stock::new(&[
    (CURVES_FN, 0xe0),
    (0x814e_f080, 0x180),
    (0x814e_f200, 0x180),
    (0x814e_f380, 0x180),
    (0x814e_f870, 0xb0),
    (0x814e_f920, 0xe0),
    (0x814e_fa00, 0xe0),
    (0x814e_fae0, 0x70),
    (0x814e_fb50, 0x90),
    (0x814e_fbe0, 0x90),
    (0x814e_fc70, 0x30),
    (0x814e_fca0, 0x40),
    (0x814e_fce0, 0x40),
]);
/// `f_81500200` (215 instructions), the palette's loops and the code around them.
pub(crate) static PALETTE_CODE: native_hook::Stock = native_hook::Stock::new(&[(PALETTE_FN, 0x360)]);
/// `f_81501180` (156 instructions; a leaf), then its only caller `f_81500960` (65 instructions), which ends in the tail
/// branch to it and calls it only with `first` 1 and `end` above it: the kit's port notes (world PORT.md, "A code mod
/// that patches f_81501180 (or f_81500960, which ends in it) makes the site stand aside").
pub(crate) static WORLD_CODE: native_hook::Stock =
    native_hook::Stock::new(&[(WORLD_FN, 0x280), (WORLD_CALLER_FN, 0x120)]);
/// `f_814f9460` (267 instructions), then its thunk `f_802c8380` (2 instructions; the kit's port notes, bones PORT.md:
/// "A code mod that patches `f_814f9460` (or its thunk) makes the site stand aside"), then `f_83c61d40` (4
/// instructions), main's import stub the routine calls for `sqrtf`: the stubs of main's PLT follow its `.rela.plt`
/// entries in order, and this one is the 14th, `sqrtf` (the 11th's stub, `f_83c61d10`, is `powf`, the blends' power
/// function). `sqrtf` itself is the SDK's, which no patch can write: `game_files::patches` makes a file that writes
/// outside main unsupported, and `game_files::modules::REPLACED` never loads a mod's sdk; nor can a patch write the
/// stub's slot, a pointer the dynamic linker binds (unsupported too).
pub(crate) static BONES_CODE: native_hook::Stock =
    native_hook::Stock::new(&[(BONES_FN, 0x430), (BONES_THUNK_FN, 0x10), (SQRTF_STUB, 0x10)]);

/// Every wired piece's code (the tests forget each answer between cases).
#[cfg(test)]
pub(crate) static CODE: [&native_hook::Stock; 6] =
    [&ROT_ROWS_CODE, &CURVES_CODE, &PALETTE_CODE, &WORLD_CODE, &BONES_CODE, &PASS_CODE];

// ---- the library's data cells (each holds the guest address of a table the game owns) ----

/// The cell holding the sine table's address (the blends' angle path).
pub(crate) const SINCOS_CELL: u64 = 0x84cb_4dc8;
/// The cells holding the sine and cosine polynomials' coefficients' addresses (the rotation rows' angle path).
pub(crate) const SIN_COEF_CELL: u64 = 0x84ca_2be8;
pub(crate) const COS_COEF_CELL: u64 = 0x84ca_2bf0;

/// The curves' evaluator dispatch: the four table words, and the twelve evaluators' entries (the kernel compares the
/// function words it reads with them).
pub(crate) static CURVE_LIB: crate::ffi::CurveLib = CURVE_DISPATCH;

/// [`CURVE_LIB`]'s value (the pass's library holds it too).
const CURVE_DISPATCH: crate::ffi::CurveLib = crate::ffi::CurveLib {
    search_table: 0x84cb_4db0,
    cubic_table: 0x84cb_4da8,
    linear_table: 0x84cb_4d98,
    step_table: 0x84cb_4da0,
    search_f32: 0x814e_f080,
    search_s16: 0x814e_f200,
    search_u8: 0x814e_f380,
    cubic_f32: 0x814e_f870,
    cubic_u16: 0x814e_f920,
    cubic_u8: 0x814e_fa00,
    linear_f32: 0x814e_fae0,
    linear_u16: 0x814e_fb50,
    linear_u8: 0x814e_fbe0,
    step_f32: 0x814e_fc70,
    step_u16: 0x814e_fca0,
    step_u8: 0x814e_fce0,
};

// ---- the blends' arguments (both routines) ----

/// The blender, the blended records, the bone's animation result, the bone's index (32-bit, signed).
pub(crate) const BLENDER_X: usize = 0;
pub(crate) const RECORDS_X: usize = 1;
pub(crate) const RESULT_X: usize = 2;
pub(crate) const BONE_X: usize = 3;
/// The weight (s0).
pub(crate) const WEIGHT_V: usize = 0;
/// The blender's mode byte, and its bit for the multiplicative scale mode (which the kernels leave to the game).
pub(crate) const BLENDER_MODE: u64 = 0xc;
pub(crate) const MODE_MULTIPLY: u8 = 1;
/// One blended record's bytes (the stride of the records).
pub(crate) const RECORD_STRIDE: u64 = 0x50;

// ---- the rotation rows' ----

/// The 48 bytes of rows out, the bone's animation result.
pub(crate) const ROWS_OUT_X: usize = 0;
pub(crate) const ROWS_RESULT_X: usize = 1;
/// The routine's return value.
pub(crate) const ROWS_RETURNS: u64 = 1;
/// The result's byte that chooses the rotation's form, and its bits: either set, a quaternion at +0x20 (16 bytes);
/// both clear, three angles there (12 bytes), turned through the coefficient tables (`anim_rotations.h`).
pub(crate) const RESULT_KIND: usize = 2;
pub(crate) const KIND_QUAT: u8 = 0x30;
pub(crate) const RESULT_ROTATION: usize = 0x20;

// ---- the curves' ----

/// The bone's animation header, its result, its curves' cache records; the frame (s0).
pub(crate) const ANIM_X: usize = 0;
pub(crate) const CURVES_RESULT_X: usize = 1;
pub(crate) const CACHE_X: usize = 2;
pub(crate) const FRAME_V: usize = 0;
/// The header's curves address and curve count (u8).
pub(crate) const HEADER_CURVES: u64 = 0x8;
pub(crate) const HEADER_COUNT: u64 = 0x2e;
/// A curve's bytes, and where its value's offset in the result is (u32).
pub(crate) const CURVE_BYTES: u64 = 0x30;
pub(crate) const CURVE_OFF: u64 = 0x14;

// ---- the palette's loops in f_81500200, at their site (after the call that gives the palette's buffer) ----

/// The palette's buffer (the call's result), the model object, the model's index (32-bit).
pub(crate) const PALETTE_OUT_X: usize = 0;
pub(crate) const OBJ_X: usize = 19;
pub(crate) const INDEX_X: usize = 20;
/// The register the rest of the routine reads of what the loops leave: the model's index, sign-extended.
pub(crate) const WAY_OUT_X: usize = 10;
/// The object's resource (its first word), and the resource's smooth and rigid matrix counts (u16s).
pub(crate) const OBJ_RESOURCE: u64 = 0;
pub(crate) const RES_SMOOTH: u64 = 0x3a;
pub(crate) const RES_RIGID: u64 = 0x3c;
/// One palette matrix's bytes, and the most the hook's buffer holds (more runs lifted).
pub(crate) const PALETTE_MATRIX: usize = 48;
pub(crate) const PALETTE_MAX: usize = 1024;
/// The integer registers the rest of the routine reads that the loops leave as they were: x19 (the object), x29 (the
/// frame), SP (the epilogue's).
pub(crate) const LIVE_THROUGH_X: [usize; 3] = [OBJ_X, 29, 31];

// ---- the world matrices' ----

/// The pose, the first bone's index and one past the last (32-bit, signed).
pub(crate) const POSE_X: usize = 0;
pub(crate) const FIRST_X: usize = 1;
pub(crate) const END_X: usize = 2;
/// The pose's world matrices' address.
pub(crate) const POSE_WORLD: u64 = 0x20;

// ---- the bone matrices' ----

/// The pose header, output record 0.
pub(crate) const BONES_POSE_X: usize = 0;
pub(crate) const BONES_OUT_X: usize = 1;
/// The header's record count (u16); its first word is the input records' address.
pub(crate) const BONES_COUNT: u64 = 0x0a;
/// The header's bytes through its mode byte at +0x0c, the last the routine reads (the kernel asks for these 13; the
/// routine skips the two before the count).
pub(crate) const BONES_HEADER: u64 = 0x0d;
/// An input record's bytes, and where its weight is (a float's bits).
pub(crate) const IN_RECORD: usize = 80;
pub(crate) const IN_WEIGHT: usize = 0x44;
/// A weight whose magnitude's bits lie below this is skipped (1e-5 as a float).
pub(crate) const SKIP_BELOW: u32 = 0x3727_c5ac;
/// An output record's header word (4 bytes), and the start of its scale, rows and translation (to its end).
pub(crate) const OUT_HEADER: usize = 4;
pub(crate) const OUT_BODY: usize = 0x10;
/// An output record's three matrix rows, and its translation (to its end). A computed record's rows end in `+0`
/// (each row's lane 3; bones SPEC.md 3.14 and 4); a record the two-row way stops at its zero tests keeps its old rows.
pub(crate) const OUT_ROWS: usize = 0x20;
pub(crate) const OUT_TRANSLATION: usize = 0x50;

// ---- the whole model pass (f_802c7420) ----

/// A model's whole skeletal animation pass: `animation.pass`' function.
pub(crate) const PASS_FN: u64 = 0x802c_7420;
/// The model, the source of its object bindings, the passes asked for (the low 32 bits: bit 0 the skeletal groups,
/// bit 1 the secondary bindings, bit 2 the material records).
pub(crate) const MODEL_X: usize = 0;
pub(crate) const BINDINGS_X: usize = 1;
pub(crate) const PASSES_X: usize = 2;

/// The library the pass kernel is told of (`AnimPassLibrary`): the curves' dispatch, the cells it reads (the class
/// guard's ready byte's cell, the primary class's method cell, the sampling, rotation-row and blend method tables'
/// cells, the sine table's and the two polynomials' cells) and the method entries it recognises (sample if changed,
/// the cached sampler, the rotation rows, the angle and quaternion blends).
pub(crate) static PASS_LIBRARY: crate::ffi::PassLibrary = crate::ffi::PassLibrary {
    curves: CURVE_DISPATCH,
    ready_cell: 0x84ca_3058,
    primary_class_cell: 0x84ca_3010,
    sample_table_cell: 0x84cb_4e58,
    rotation_cells: [0x84cb_4e60, 0x84cb_4e68, 0x84cb_4e70],
    blend_table_cell: 0x84cb_4e78,
    sine_table_cell: SINCOS_CELL,
    sine_polynomial_cell: SIN_COEF_CELL,
    cosine_polynomial_cell: COS_COEF_CELL,
    sample_if_changed: 0x802c_73c0,
    sample_cached: 0x814f_3500,
    rotation_rows: ROT_ROWS_FN,
    blend_angles: 0x814f_59a0,
    blend_quaternions: 0x814f_5a60,
};

/// `f_802c7420` (982 instructions), then every routine of main the kernel stands in for: the routines the game's pass
/// ran, by the lift's function table, on the cases of its kit that returned (80,000 generated models, the kit's
/// oracle with a hook on every block; 33 routines of main with the pass itself), and the eight routines of
/// [`CURVE_LIB`] those models' curves did not reach (the kernel evaluates all twelve). They are the pass's own
/// helpers, the samplers, the curves and their evaluators, the blends, the rotation rows, the bone matrices and their
/// thunk (every span of [`ROT_ROWS_CODE`], [`CURVES_CODE`] and [`BONES_CODE`] is here), the method entries
/// [`PASS_LIBRARY`] names, and four of main's import stubs (`sqrtf`'s among them). The SDK's routines they reach are
/// not main's: no patch can write them ([`BONES_CODE`]). Some of these run only on a pass the kernel declines (a
/// layer bound again): a patch there runs the pass lifted too, which is the routine's own.
pub(crate) static PASS_CODE: native_hook::Stock = native_hook::Stock::new(&[
    (PASS_FN, 0xf60),
    (0x802c_7350, 0x70),
    (0x802c_73c0, 0x60),
    (0x802c_8380, 0x10),
    (0x802c_8390, 0x30),
    (0x802c_83c0, 0xc0),
    (0x802c_8480, 0xa0),
    (0x802c_8520, 0x120),
    (0x8051_32f0, 0x110),
    (0x8075_3ee0, 0xf0),
    (0x809b_cef0, 0x430),
    (0x814e_e4a0, 0x120),
    (0x814e_f080, 0x180),
    (0x814e_f200, 0x180),
    (0x814e_f380, 0x180),
    (0x814e_f870, 0xb0),
    (0x814e_f920, 0xe0),
    (0x814e_fa00, 0xe0),
    (0x814e_fae0, 0x70),
    (0x814e_fb50, 0x90),
    (0x814e_fbe0, 0x90),
    (0x814e_fc70, 0x30),
    (0x814e_fca0, 0x40),
    (0x814e_fce0, 0x40),
    (0x814e_fd20, 0x120),
    (0x814e_fe40, 0x1b0),
    (0x814f_0620, 0xe0),
    (0x814f_3500, 0x120),
    (0x814f_5430, 0x310),
    (0x814f_59a0, 0xc0),
    (0x814f_5a60, 0xc0),
    (0x814f_6c60, 0x240),
    (0x814f_7080, 0x2c0),
    (0x814f_9460, 0x430),
    (0x814f_c680, 0x140),
    (0x814f_c7c0, 0x2a0),
    (0x83ad_d930, 0x10),
    (0x83c6_1ca0, 0x10),
    (0x83c6_1cb0, 0x10),
    (0x83c6_1d40, 0x10),
    (0x83c6_2360, 0x10),
]);

/// The stack the pass and what it calls may use below the stack pointer at its entry: data there is declined (the
/// routine's own frames would be written over it).
pub(crate) const PASS_FRAME: u64 = 0x1_0000;

/// The guest fields check mode follows to find what the pass may write (SPEC.md, "Objects and masks"). The model's
/// animation state; the binding source's object cell array.
pub(crate) const MODEL_STATE: u64 = 64;
pub(crate) const BIND_CELLS: u64 = 40;
/// The state's group count, its embedded pose header, its layers (count, array), its secondary records
/// (count, array), its material records (count, array).
pub(crate) const STATE_GROUPS: u64 = 8;
pub(crate) const STATE_POSE: u64 = 24;
pub(crate) const STATE_LAYERS: u64 = 56;
pub(crate) const STATE_LAYER_ARRAY: u64 = 64;
pub(crate) const STATE_SECONDARY: u64 = 72;
pub(crate) const STATE_SECONDARY_ARRAY: u64 = 80;
pub(crate) const STATE_MATERIAL: u64 = 104;
pub(crate) const STATE_MATERIAL_ARRAY: u64 = 112;
/// The state's selection fields the pass sets: the selected object (8 bytes), group (2), layer (2), and the pending
/// count byte the secondary pass clears.
pub(crate) const STATE_SELECTED_OBJECT: u64 = 232;
pub(crate) const STATE_SELECTED_GROUP: u64 = 244;
pub(crate) const STATE_SELECTED_LAYER: u64 = 252;
pub(crate) const STATE_PENDING: u64 = 255;
/// The pose header's accumulator records' address, count (u16) and flags (u32); one accumulator's bytes.
pub(crate) const POSE_RECORDS: u64 = 0;
pub(crate) const POSE_COUNT: u64 = 10;
pub(crate) const POSE_FLAGS: u64 = 12;
pub(crate) const ACCUMULATOR: u64 = 80;
/// A layer's bytes, its flags (u16), its embedded clip.
pub(crate) const LAYER: u64 = 176;
pub(crate) const LAYER_FLAGS: u64 = 172;
pub(crate) const LAYER_CLIP: u64 = 24;
/// A clip's curve cache records, its last sampled clock (a float), its results (48 bytes a bone), its result count
/// (u16), its per-bone headers (56 bytes a bone; the curve count a u8 at +46 of each).
pub(crate) const CLIP_CACHE: u64 = 48;
pub(crate) const CLIP_CLOCK: u64 = 64;
pub(crate) const CLIP_RESULTS: u64 = 72;
pub(crate) const CLIP_RESULT_COUNT: u64 = 100;
pub(crate) const CLIP_HEADERS: u64 = 112;
pub(crate) const CLIP_RESULT: u64 = 48;
pub(crate) const CLIP_HEADER: u64 = 56;
pub(crate) const HEADER_CURVE_COUNT: u64 = 46;
/// A curve's cache record (bytes).
pub(crate) const CACHE_BYTES: u64 = 32;
/// An object's status (u16), its skeleton; the skeleton's output records and bone count (u16); one output record's
/// bytes, its header word and its body (+16 to its end), the only bytes of it the pass writes.
pub(crate) const OBJ_STATUS: u64 = 18;
pub(crate) const OBJ_SKELETON: u64 = 248;
pub(crate) const SKEL_OUTPUT: u64 = 24;
pub(crate) const SKEL_BONES: u64 = 72;
pub(crate) const OUTPUT: u64 = 96;
pub(crate) const OUTPUT_BODY: u64 = 16;
/// A secondary record's bytes and flags (u16); a material record's bytes and flags (u16).
pub(crate) const SECONDARY: u64 = 32;
pub(crate) const SECONDARY_FLAGS: u64 = 24;
pub(crate) const MATERIAL: u64 = 168;
pub(crate) const MATERIAL_FLAGS: u64 = 160;
