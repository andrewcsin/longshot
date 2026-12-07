//! The kernels' C interfaces (`kernels/physics_*.h`), field for field, by meaning. Each struct is checked against the C
//! compiler's layout of it (`kernels/layout.c`) by the test below.
//!
//! Every kernel but the contact set-up's makes its own guest stores on a done call (through the resolvers it is given,
//! after it has read every input and decided), and none on a decline; the contact set-up's returns its stores for the
//! hook to make. Each reports the float status it would raise in `raised` (the contact set-up has none): the IEEE
//! flags never (it is told they are all set already, [`crate::FPSR_IN`]), the body box update QC.

use core::ffi::{c_int, c_void};

/// A guest range resolver: the host pointer of `[a, a + n)`, or null.
pub type Range = unsafe extern "C" fn(a: u64, n: u64) -> *mut c_void;

// ---- physics_vbox.h: the convex vertex-set box ----

#[repr(C)]
pub struct VBoxCall {
    pub descriptor: u64,
    pub transform: u64,
    pub box_: u64,
    /// The initial bound's four words, copied by the hook.
    pub initial: [u32; 4],
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
}

/// `PHYSICS_VBOX_*` by -code: the reasons the kernel declines.
pub const VBOX_WHY: [&str; 6] = [
    "(none)",
    "a range it reads or writes not available",
    "a negative vertex count",
    "a value outside the class it answers, or flush-to-zero's product boundary",
    "flush-to-zero's narrowing boundary, where the lift and the Arm store different corners",
    "nan: a product or sum makes a NaN, whose bits main's lift takes from x86",
];

// ---- physics_worldbox.h: the oriented box's world box ----

#[repr(C)]
pub struct WorldBoxCall {
    pub shape: u64,
    pub transform: u64,
    pub box_: u64,
    /// The physics constants block (from its cell).
    pub constants: u64,
    /// The stack pointer at entry (the routine's private frame is below it).
    pub stack_top: u64,
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
    pub writable: Range,
}

pub const WORLDBOX_WHY: [&str; 4] = [
    "(none)",
    "a range it reads or writes not available",
    "an input or the box in the routine's own frame",
    "a value outside the class it answers, or flush-to-zero's boundary",
];

// ---- physics_bodybox.h: the body box update ----

/// `PHYSICS_BODYBOX_SHAPE_*`: which box routine the shape's type names.
pub const SHAPE_OTHER: u32 = 0;
pub const SHAPE_CONVEX: u32 = 1;
pub const SHAPE_BOX: u32 = 2;
pub const SHAPE_SEGMENT: u32 = 3;

#[repr(C)]
pub struct BodyBoxCall {
    pub context: u64,
    pub motion: u64,
    pub record: u64,
    pub previous: u64,
    pub body: u64,
    pub state: u64,
    pub constants: u64,
    /// The convex vertex box's initial lower bound (three words), copied by the hook.
    pub vertex_initial: [u32; 3],
    pub shape_box: u32,
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
}

/// `PHYSICS_BODYBOX_QC`: the Arm's cumulative saturation flag (FPSR bit 27), which the lift keeps.
pub const BODYBOX_QC: u32 = 0x0800_0000;

pub const BODYBOX_WHY: [&str; 8] = [
    "(none)",
    "a range it reads or writes not available, or a vertex set it cannot read",
    "the shape's box routine is another than the three it does",
    "a stream record to append with no thread context",
    "a stream block full (the allocator)",
    "the continuous sweep",
    "an object over another it reads or writes",
    "a value outside the class it answers, or flush-to-zero's boundary",
];

// ---- physics_contact.h: the contact set-up ----

#[repr(C)]
pub struct ContactCall {
    pub step: u64,
    pub manifold: u64,
    pub pair: u64,
    pub masses: u64,
    pub body_a: u64,
    pub body_b: u64,
    pub out: u64,
    pub stack: u64,
    pub one_body: u32,
    pub solver_bits: u32,
    pub impulse_sum: u32,
    pub record_flag: u32,
    pub extras: u32,
    pub friction: u32,
    pub flag_12: u32,
    pub block_size: u32,
    pub fz: c_int,
    pub range: Range,
    pub store: Range,
}

/// One store of a done call: `len` bytes from `bytes[off]` to guest `at`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct ContactStore {
    pub at: u64,
    pub len: u32,
    pub off: u32,
}

pub const CONTACT_MAX_STORES: usize = 16;
pub const CONTACT_STORE_BYTES: usize = 1024;

#[repr(C)]
pub struct ContactOut {
    pub nstores: c_int,
    pub store: [ContactStore; CONTACT_MAX_STORES],
    pub bytes: [u8; CONTACT_STORE_BYTES],
}

/// `CONTACT_*` by code (`CONTACT_REASON_NAMES`, in words).
pub const CONTACT_WHY: [&str; 7] = [
    "(none)",
    "a range it reads not mapped",
    "a range it writes not mapped, or in the game's image",
    "a range it writes over another, over what it reads, or in the routine's frame",
    "a point count other than 1 to 4",
    "the world's contact modifiers apply to the pair (game code through a table)",
    "a value outside the class it answers",
];

// ---- physics_epabox.h: the EPA points' box ----

#[repr(C)]
pub struct EpaBoxCall {
    pub points: u64,
    pub transform: u64,
    pub box_: u64,
    pub count: i32,
    pub initial: [u32; 4],
    pub flush_to_zero: c_int,
    pub status_already_set: u32,
    pub range: Range,
}

pub const EPABOX_WHY: [&str; 4] = [
    "(none)",
    "a range it reads or writes not available",
    "a value outside the class it answers",
    "flush-to-zero's boundary, where the lift and the Arm store different corners",
];

// ---- physics_support.h: the small convex support point ----

#[repr(C)]
pub struct SupportTables {
    pub padding_block: u64,
    pub round_block: u64,
    pub first_label: [u32; 4],
    pub three_way: [i8; 8],
    pub grouping_verified: u32,
}

#[repr(C)]
pub struct SupportCall {
    pub descriptor: u64,
    pub direction: u64,
    pub result: u64,
    pub tables: SupportTables,
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
}

pub const SUPPORT_WHY: [&str; 5] = [
    "(none)",
    "a range it reads or writes not available, or no vertex array",
    "a vertex count of 0 or below",
    "a value outside the class it answers, or flush-to-zero's product boundary",
    "the grouping policy not the one it does",
];

// ---- physics_relxf.h: the relative placement ----

#[repr(C)]
pub struct RelXfCall {
    pub result: u64,
    pub reference: u64,
    pub subject: u64,
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
}

pub const RELXF_WHY: [&str; 5] = [
    "(none)",
    "a range it reads or writes not available",
    "the result's last word over an input",
    "a value outside the class it answers, or flush-to-zero's boundary",
    "nan: a basis row makes a NaN, whose bits main's lift takes from x86",
];

// ---- physics_triangle.h: the triangle set-up ----

#[repr(C)]
pub struct TriangleCall {
    pub work: u64,
    pub shape: u64,
    pub unit: u64,
    pub flush_to_zero: u32,
    pub status_already_set: u32,
    pub range: Range,
    pub writable: Range,
}

pub const TRIANGLE_WHY: [&str; 4] = [
    "(none)",
    "a range it reads or writes not available, or no array",
    "a range it writes over another or over what it reads",
    "a value outside the class it answers, or flush-to-zero's boundary",
];

/// What a kernel's reason is said as when its code is not in its list.
pub const NO_REASON: &str = "(a code the kernel does not list)";

unsafe extern "C" {
    pub fn physics_vbox(call: *const VBoxCall, raised: *mut u32) -> c_int;
    pub fn physics_worldbox(call: *const WorldBoxCall, raised: *mut u32) -> c_int;
    pub fn physics_bodybox(call: *const BodyBoxCall, raised: *mut u32) -> c_int;
    pub fn physics_contact(call: *const ContactCall, o: *mut ContactOut, why: *mut c_int) -> c_int;
    pub fn physics_epabox(call: *const EpaBoxCall, raised: *mut u32) -> c_int;
    pub fn physics_support(call: *const SupportCall, raised: *mut u32) -> c_int;
    pub fn physics_relxf(call: *const RelXfCall, raised: *mut u32) -> c_int;
    pub fn physics_triangle(call: *const TriangleCall, raised: *mut u32) -> c_int;
    #[cfg(test)]
    static physics_layout: [u64; LAYOUT_WORDS];
}

#[cfg(test)]
const LAYOUT_WORDS: usize = 52;

#[cfg(test)]
mod tests {
    use core::mem::{offset_of, size_of};

    use super::*;

    /// The Rust side's sizes and offsets, in `kernels/layout.c`'s order.
    fn rust_layout() -> [u64; LAYOUT_WORDS] {
        [
            size_of::<VBoxCall>(),
            offset_of!(VBoxCall, initial),
            offset_of!(VBoxCall, flush_to_zero),
            offset_of!(VBoxCall, range),
            size_of::<WorldBoxCall>(),
            offset_of!(WorldBoxCall, stack_top),
            offset_of!(WorldBoxCall, flush_to_zero),
            offset_of!(WorldBoxCall, range),
            offset_of!(WorldBoxCall, writable),
            size_of::<BodyBoxCall>(),
            offset_of!(BodyBoxCall, constants),
            offset_of!(BodyBoxCall, vertex_initial),
            offset_of!(BodyBoxCall, shape_box),
            offset_of!(BodyBoxCall, flush_to_zero),
            offset_of!(BodyBoxCall, status_already_set),
            offset_of!(BodyBoxCall, range),
            BODYBOX_QC as usize,
            size_of::<ContactCall>(),
            offset_of!(ContactCall, stack),
            offset_of!(ContactCall, one_body),
            offset_of!(ContactCall, impulse_sum),
            offset_of!(ContactCall, block_size),
            offset_of!(ContactCall, fz),
            offset_of!(ContactCall, range),
            offset_of!(ContactCall, store),
            size_of::<ContactStore>(),
            offset_of!(ContactStore, len),
            offset_of!(ContactStore, off),
            size_of::<ContactOut>(),
            offset_of!(ContactOut, store),
            offset_of!(ContactOut, bytes),
            CONTACT_MAX_STORES,
            CONTACT_STORE_BYTES,
            size_of::<EpaBoxCall>(),
            offset_of!(EpaBoxCall, count),
            offset_of!(EpaBoxCall, initial),
            offset_of!(EpaBoxCall, flush_to_zero),
            offset_of!(EpaBoxCall, range),
            size_of::<SupportTables>(),
            offset_of!(SupportTables, first_label),
            offset_of!(SupportTables, three_way),
            offset_of!(SupportTables, grouping_verified),
            size_of::<SupportCall>(),
            offset_of!(SupportCall, tables),
            offset_of!(SupportCall, flush_to_zero),
            offset_of!(SupportCall, range),
            size_of::<RelXfCall>(),
            offset_of!(RelXfCall, flush_to_zero),
            offset_of!(RelXfCall, range),
            size_of::<TriangleCall>(),
            offset_of!(TriangleCall, range),
            offset_of!(TriangleCall, writable),
        ]
        .map(|v| v as u64)
    }

    #[test]
    fn the_interfaces_are_laid_out_as_the_c_compiler_lays_them_out() {
        // SAFETY: a constant array of the C side's.
        let c = unsafe { physics_layout };
        let r = rust_layout();
        for (i, (c, r)) in c.iter().zip(r.iter()).enumerate() {
            assert_eq!(c, r, "layout word {i}: C {c} Rust {r}");
        }
    }
}
