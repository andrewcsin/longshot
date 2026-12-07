//! The kernels' C interfaces (`kernels/anim_*.h`), field for field, by meaning. Each struct is checked against the C
//! compiler's layout of it (`kernels/layout.c`) by the test below, and so are the guest fields both sides name
//! (`kernels/anim_layout.h`, [`crate::layout`]).

use core::ffi::{c_int, c_void};

/// A guest range resolver: the host pointer of `[a, a + n)`, or null (`AnimMem`, `AnimWorldRange`).
pub type Range = unsafe extern "C" fn(a: u64, n: u64) -> *mut c_void;
/// The bone matrices' read resolver (`AnimBonesRange`): as [`Range`], a read-only pointer.
pub type ConstRange = unsafe extern "C" fn(a: u64, n: u64) -> *const c_void;
/// The bone matrices' store check (`AnimBonesStore`): 1 when `[a, a + n)` may be stored.
pub type StoreOk = unsafe extern "C" fn(a: u64, n: u64) -> c_int;

// ---- anim_rotations.h: the two blends and the rotation rows ----

/// One bone's animation result (bytes).
pub const BLEND_RESULT: usize = 0x30;
/// The bytes of a blended record the blends read and write (of its 0x50).
pub const RECORD_WRITTEN: usize = 0x48;
/// The library's sine table (bytes).
pub const SINCOS_BYTES: usize = 0x1000;
/// The rotation rows' output (bytes), and each coefficient table's.
pub const ROWS_BYTES: usize = 48;
pub const COEF_BYTES: usize = 20;

// ---- anim_curves.h ----

/// `AnimCurveLib`: the library's evaluator dispatch (guest addresses of four table words, and the twelve function
/// words of the evaluators the kernel knows).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CurveLib {
    pub search_table: u64,
    pub cubic_table: u64,
    pub linear_table: u64,
    pub step_table: u64,
    pub search_f32: u64,
    pub search_s16: u64,
    pub search_u8: u64,
    pub cubic_f32: u64,
    pub cubic_u16: u64,
    pub cubic_u8: u64,
    pub linear_f32: u64,
    pub linear_u16: u64,
    pub linear_u8: u64,
    pub step_f32: u64,
    pub step_u16: u64,
    pub step_u8: u64,
}

/// `ANIM_MAX_CURVES`.
pub const MAX_CURVES: usize = 255;
/// A curve's cache record (bytes), and the bytes of it a call may write (the last three are never touched).
pub const CACHE_RECORD: usize = 32;
pub const CACHE_TOUCHED: usize = 0x1d;

/// `AnimCurvesPlan`: every write of a done call, for the hook to store in order.
#[repr(C)]
pub struct CurvesPlan {
    /// The curves.
    pub n: u32,
    /// Each curve's cache record after the call.
    pub rec: [[u8; CACHE_RECORD]; MAX_CURVES],
    /// 1 where the record's bytes changed.
    pub changed: [u8; MAX_CURVES],
    /// Where each value goes: the result + this.
    pub off: [u32; MAX_CURVES],
    /// Each curve's value.
    pub val: [f32; MAX_CURVES],
}

// ---- anim_world.h ----

/// `AnimWorldCall`: the world matrices routine's arguments.
#[repr(C)]
pub struct WorldCall {
    pub pose: u64,
    pub first: i32,
    pub end: i32,
    pub fz: c_int,
    /// Ranges the routine reads.
    pub range: Range,
    /// The range it writes: null when not all mapped or when any byte lies in the game's image.
    pub store: Range,
}

/// `ANIM_WORLD_MAX`, and one matrix's bytes.
pub const WORLD_MAX: usize = 256;
pub const WORLD_MATRIX: usize = 64;

/// `AnimWorldOut`: what a done call leaves.
#[repr(C)]
pub struct WorldOut {
    pub written: c_int,
    pub at: u64,
    pub bytes: u32,
    pub data: [u8; WORLD_MAX * WORLD_MATRIX],
}

/// The world kernel's reasons (`ANIM_WORLD_*`, by code).
pub const WORLD_WHY: [&str; 8] = [
    "(none)",
    "a range it reads not mapped, or a negative first bone",
    "the matrices it writes not mapped, or in the game's image",
    "the matrices it writes over something else it reads",
    "more than 256 bones",
    "a value outside the class it answers",
    "no fused multiply-add in this build",
    "flush-to-zero's boundary, where the lift and the Arm store different values",
];

// ---- anim_bones.h ----

/// `AnimBonesCall`: the bone matrices routine's arguments.
#[repr(C)]
pub struct BonesCall {
    pub pose: u64,
    pub out: u64,
    pub fz: c_int,
    pub range: ConstRange,
    pub store: StoreOk,
    /// A host buffer of `room` bytes for the new output records.
    pub scratch: *mut u8,
    pub room: usize,
}

/// `AnimBonesResult`.
#[repr(C)]
#[derive(Default)]
pub struct BonesResult {
    pub at: u64,
    pub bytes: u64,
}

/// One output record (bytes), and the most records the hook's buffer holds.
pub const BONES_RECORD: usize = 96;
pub const BONES_MAX: usize = 256;

/// The bone kernel's reasons (`ANIM_BONES_*`, by code).
pub const BONES_WHY: [&str; 7] = [
    "(none)",
    "a range it reads not mapped",
    "the records it writes not mapped, or in the game's image",
    "the records it writes over the header or the input records",
    "more records than the buffer holds",
    "a value outside the class it answers",
    "no fused multiply-add in this build",
];

// ---- anim_pass.h: a model's whole animation pass ----

/// `AnimPassLibrary`: the library the pass is told of: the curves' dispatch, the guest cells it reads (each holds one
/// current 64-bit value: an address or a method entry) and the method entries it recognises (compared, never called).
#[repr(C)]
pub struct PassLibrary {
    pub curves: CurveLib,
    pub ready_cell: u64,
    pub primary_class_cell: u64,
    pub sample_table_cell: u64,
    pub rotation_cells: [u64; 3],
    pub blend_table_cell: u64,
    pub sine_table_cell: u64,
    pub sine_polynomial_cell: u64,
    pub cosine_polynomial_cell: u64,
    pub sample_if_changed: u64,
    pub sample_cached: u64,
    pub rotation_rows: u64,
    pub blend_angles: u64,
    pub blend_quaternions: u64,
}

/// `AnimPassView`: the guest bytes `[a, a + n)` as they were when the call began, to read, or null.
pub type PassView = extern "C" fn(a: u64, n: u64) -> *const c_void;

/// `AnimPassRun`: one run of bytes an answer writes: guest bytes `[at, at + n)` receive `bytes[0, n)` (in the call's
/// store).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct PassRun {
    pub at: u64,
    pub bytes: *const u8,
    pub n: u32,
}

/// `ANIM_PASS_STORE_BYTES`: the private storage a call lends its kernel.
pub const PASS_STORE_BYTES: usize = 1 << 20;
/// `ANIM_PASS_MAX_RUNS`: the room of a call's run list.
pub const PASS_MAX_RUNS: usize = 8192;

/// `AnimPassCall`: the pass's arguments; the hook's one service, `view` (a guest range's entry bytes to read, in
/// place); the game's image, readable in place; the private storage and the run list the kernel fills (the bytes the
/// answer writes, which the hook checks and publishes after the return).
#[repr(C)]
pub struct PassCall {
    pub model: u64,
    pub bindings: u64,
    pub passes: u32,
    pub fz: c_int,
    pub library: *const PassLibrary,
    pub view: PassView,
    pub image: *const u8,
    pub image_base: u64,
    pub image_bytes: u64,
    pub store: *mut u8,
    pub runs: *mut PassRun,
}

/// The pass kernel's reasons (`ANIM_PASS_*`, by code).
pub const PASS_WHY: [&str; 10] = [
    "(none)",
    "a range it reads not available, or in the stack",
    "two ranges of the model over each other in different roles",
    "more than the kernel holds (bones, layers, groups, its storage, its run list)",
    "a class guard not yet initialised",
    "game code to call (an observer, a method other than the known ones, pending work, a target)",
    "a value outside the class it answers",
    "an operation this build cannot do",
    "a layer to bind again",
    "a mode it leaves to the game (rotation selector, paired layers, pose conversion, float control)",
];

/// The reason of a kernel that gives none (the blends, the rotation rows, the curves, the palette).
pub const DECLINED: &str = "declined by its spec (a value, a range or an overlap)";

/// The row of a code outside a kernel's list.
pub const NO_REASON: &str = "(an unknown reason)";

unsafe extern "C" {
    /// The additive blend, rotation as three angles (anim-a SPEC.md section 2).
    pub fn anim_blend_euler(res: *const u8, rec: *mut u8, sincos: *const u8, w: f32) -> c_int;
    /// The additive blend, rotation as a quaternion or three angles (section 3).
    pub fn anim_blend_quat(res: *const u8, rec: *mut u8, sincos: *const u8, w: f32) -> c_int;
    /// A bone's rotation as three rows of its local matrix (section 4).
    pub fn anim_rot_rows(res: *const u8, out: *mut u8, sin_coef: *const u8, cos_coef: *const u8) -> c_int;
    /// One bone's curves at a frame (anim-b SPEC.md).
    pub fn anim_bone_curves(
        mem: Range,
        lib: *const CurveLib,
        anim: u64,
        result: u64,
        cache: u64,
        frame: f32,
        plan: *mut CurvesPlan,
    ) -> c_int;
    /// The skinning palette's two loops (anim-c SPEC.md).
    pub fn anim_skin_palette(mem: Range, obj: u64, out: u64, scratch: *mut u8, room: usize, bytes: *mut u32) -> c_int;
    /// The bones' world matrices from their parents (world SPEC.md).
    pub fn anim_world(call: *const WorldCall, o: *mut WorldOut, why: *mut c_int) -> c_int;
    /// Bone records to matrices (bones SPEC.md).
    pub fn anim_bone_matrices(call: *const BonesCall, res: *mut BonesResult, why: *mut c_int) -> c_int;
    /// A model's whole animation pass (pass SPEC.md).
    pub fn anim_model_pass(call: *const PassCall, run_count: *mut u32, reason: *mut c_int) -> c_int;
}

#[cfg(test)]
unsafe extern "C" {
    /// `kernels/layout.c`: [`rust_layout`]'s values as the C compiler has them.
    static animation_layout: [u64; LAYOUT_N];
    /// `kernels/layout.c`: 1 when the kernels were built with SSE4.1 and FMA.
    static animation_kernels_fma: c_int;
}

/// Whether the rotations, curves and palette kernels can answer in this build (SSE4.1 and FMA); the world and bone
/// kernels answer in any.
#[cfg(test)]
pub fn kernels_fma() -> bool {
    // SAFETY: a constant the kernels' object defines.
    unsafe { animation_kernels_fma != 0 }
}

#[cfg(test)]
const LAYOUT_N: usize = 63;

/// The structs' sizes and offsets and the headers' values, as Rust has them, in `kernels/layout.c`'s order.
#[cfg(test)]
fn rust_layout() -> [(&'static str, u64); LAYOUT_N] {
    use core::mem::{offset_of, size_of};

    use crate::layout as L;
    let o = |v: usize| v as u64;
    [
        ("ANIM_BLEND_RESULT", o(BLEND_RESULT)),
        ("ANIM_RECORD", 0x50),
        ("ANIM_SINCOS_BYTES", o(SINCOS_BYTES)),
        ("sizeof AnimCurveLib", o(size_of::<CurveLib>())),
        ("step_table", o(offset_of!(CurveLib, step_table))),
        ("search_f32", o(offset_of!(CurveLib, search_f32))),
        ("step_u8", o(offset_of!(CurveLib, step_u8))),
        ("ANIM_MAX_CURVES", o(MAX_CURVES)),
        ("sizeof AnimCurvesPlan", o(size_of::<CurvesPlan>())),
        ("plan rec", o(offset_of!(CurvesPlan, rec))),
        ("plan changed", o(offset_of!(CurvesPlan, changed))),
        ("plan off", o(offset_of!(CurvesPlan, off))),
        ("plan val", o(offset_of!(CurvesPlan, val))),
        ("sizeof AnimWorldCall", o(size_of::<WorldCall>())),
        ("world first", o(offset_of!(WorldCall, first))),
        ("world end", o(offset_of!(WorldCall, end))),
        ("world fz", o(offset_of!(WorldCall, fz))),
        ("world range", o(offset_of!(WorldCall, range))),
        ("world store", o(offset_of!(WorldCall, store))),
        ("sizeof AnimWorldOut", o(size_of::<WorldOut>())),
        ("world out at", o(offset_of!(WorldOut, at))),
        ("world out bytes", o(offset_of!(WorldOut, bytes))),
        ("world out data", o(offset_of!(WorldOut, data))),
        ("ANIM_WORLD_MAX", o(WORLD_MAX)),
        ("ANIM_WORLD_NREASONS", o(WORLD_WHY.len())),
        ("sizeof AnimBonesCall", o(size_of::<BonesCall>())),
        ("bones out", o(offset_of!(BonesCall, out))),
        ("bones fz", o(offset_of!(BonesCall, fz))),
        ("bones range", o(offset_of!(BonesCall, range))),
        ("bones store", o(offset_of!(BonesCall, store))),
        ("bones scratch", o(offset_of!(BonesCall, scratch))),
        ("bones room", o(offset_of!(BonesCall, room))),
        ("sizeof AnimBonesResult", o(size_of::<BonesResult>())),
        ("bones result bytes", o(offset_of!(BonesResult, bytes))),
        ("ANIM_BONES_NREASONS", o(BONES_WHY.len())),
        ("ANIM_PAL_OBJ_RESOURCE", L::OBJ_RESOURCE),
        ("ANIM_PAL_RES_SMOOTH", L::RES_SMOOTH),
        ("ANIM_PAL_RES_RIGID", L::RES_RIGID),
        ("ANIM_PAL_ENTRY", o(L::PALETTE_MATRIX)),
        ("ANIM_BONES_POSE_COUNT", L::BONES_COUNT),
        ("ANIM_BONES_IN_WEIGHT", o(L::IN_WEIGHT)),
        ("ANIM_BONES_OUT_SCALE", o(L::OUT_BODY)),
        ("sizeof AnimPassLibrary", o(size_of::<PassLibrary>())),
        ("ready_cell", o(offset_of!(PassLibrary, ready_cell))),
        ("rotation_cells", o(offset_of!(PassLibrary, rotation_cells))),
        ("sine_table_cell", o(offset_of!(PassLibrary, sine_table_cell))),
        ("blend_quaternions", o(offset_of!(PassLibrary, blend_quaternions))),
        ("sizeof AnimPassCall", o(size_of::<PassCall>())),
        ("pass passes", o(offset_of!(PassCall, passes))),
        ("pass fz", o(offset_of!(PassCall, fz))),
        ("pass library", o(offset_of!(PassCall, library))),
        ("pass view", o(offset_of!(PassCall, view))),
        ("pass image", o(offset_of!(PassCall, image))),
        ("pass image_base", o(offset_of!(PassCall, image_base))),
        ("pass image_bytes", o(offset_of!(PassCall, image_bytes))),
        ("pass store", o(offset_of!(PassCall, store))),
        ("pass runs", o(offset_of!(PassCall, runs))),
        ("sizeof AnimPassRun", o(size_of::<PassRun>())),
        ("run bytes", o(offset_of!(PassRun, bytes))),
        ("run n", o(offset_of!(PassRun, n))),
        ("ANIM_PASS_STORE_BYTES", o(PASS_STORE_BYTES)),
        ("ANIM_PASS_MAX_RUNS", o(PASS_MAX_RUNS)),
        ("ANIM_PASS_MODE + 1", o(PASS_WHY.len())),
    ]
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_interfaces_are_laid_out_as_the_kernels_have_them() {
        // SAFETY: a constant array the kernels' object defines.
        let c = unsafe { animation_layout };
        for (i, (name, v)) in rust_layout().into_iter().enumerate() {
            assert_eq!(v, c[i], "{name}");
        }
        assert_eq!(RECORD_WRITTEN, 0x48);
    }
}
