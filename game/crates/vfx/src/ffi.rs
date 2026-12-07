use std::ffi::c_void;

pub type Range = extern "C" fn(u64, u64) -> *mut c_void;
pub type Read = extern "C" fn(u64, u64) -> *const c_void;
pub type Writable = extern "C" fn(u64, u64) -> i32;

#[repr(C)]
pub struct Gravity {
    pub module: u64,
    pub context: u64,
    pub stack_top: u64,
    pub time: u32,
    pub fz: u32,
    pub read: Read,
    pub writable: Writable,
}
#[repr(C)]
pub struct Clocks {
    pub pass: i32,
    pub emitter: u64,
    pub step: u32,
    pub flags: u32,
    pub fz: i32,
    pub read: Range,
    pub write: Range,
}
#[repr(C)]
pub struct Rows {
    pub emitter: u64,
    pub fz: i32,
    pub read: Range,
    pub write: Range,
}
#[repr(C)]
pub struct Index {
    pub header: u64,
    pub list: u64,
    pub table: u64,
    pub count: i32,
    pub read: Range,
    pub write: Range,
}
#[repr(C)]
pub struct Entries {
    pub owner: u64,
    pub list: u64,
    pub read: Range,
    pub write: Range,
}
#[repr(C)]
pub struct Pemit {
    pub emitter: u64,
    pub system: u64,
    pub set: u64,
    pub slot: i32,
    pub frame: u64,
    pub fz: i32,
    pub read: Range,
    pub writable: Range,
}
#[repr(C)]
#[derive(Default, Copy, Clone)]
pub struct Transfer {
    pub to: u64,
    pub from: u64,
    pub n: u64,
}
#[repr(C)]
pub struct Buffers {
    pub word_written: u32,
    pub word_at: u64,
    pub word: u32,
    pub copies: [Transfer; 3],
    pub marks_written: u32,
    pub marks: [i32; 6],
    pub block_written: u32,
    pub block_at: u64,
    pub block: [u8; 464],
}
#[repr(C)]
pub struct Emission {
    pub module: u64,
    pub context: u64,
    pub frame: u64,
    pub pass: u32,
    pub fz: u32,
    pub end_mode: u32,
    pub step: u32,
    pub clock: u32,
    pub start: u32,
    pub end: u32,
    pub carry: u32,
    pub rate: u32,
    pub rate_multiplier: u32,
    pub sample: u32,
    pub interval_base: u32,
    pub emitted: u32,
    pub angle: [u32; 3],
    pub translation: [u32; 3],
    pub numeric: *const u64,
    pub read: Read,
    pub writable: Writable,
}
#[repr(C)]
pub struct Schedule {
    pub started: u32,
    pub increment: u32,
    pub carry: u32,
    pub credit: u32,
    pub emitted: u32,
    pub interval: u32,
    pub time: u32,
    pub prefix: [u8; 44],
    pub basis: [[u32; 4]; 4],
    pub rows: [[u32; 4]; 3],
    pub translation: [u32; 4],
}
#[repr(C)]
pub struct VelocityCall {
    pub module: u64,
    pub particle_context: u64,
    pub emission: u64,
    pub stack_top: u64,
    pub flush_to_zero: u32,
    pub stock_basis: u32,
    pub read: Read,
    pub writable: Writable,
}
#[repr(C)]
#[derive(Default)]
pub struct VelocityResult {
    pub random_at: u64,
    pub velocity_at: u64,
    pub bounds_at: u64,
    pub random_state: [u32; 4],
    pub velocity: [u32; 3],
    pub lowest: i32,
    pub highest: i32,
    pub continue_emission: u32,
}
unsafe extern "C" {
    pub fn vfx_velocity(call: &VelocityCall, out: &mut VelocityResult, why: &mut i32) -> i32;
    pub fn gravity_with_environment(c: &Gravity, out: &mut [u32; 4], why: &mut i32) -> i32;
    pub fn gravity_visit_power_data(visit: extern "C" fn(u64, *const c_void, u64) -> i32) -> i32;
    pub fn vfx_live_count(rows: *const u8, capacity: i32, first: i32, last: i32, clock: u32, flush: i32) -> i32;
    pub fn vfx_host_fp_plain() -> i32;
    pub fn vfx_host_fp_game(fz: i32) -> i32;
    pub fn vfx_fast_build() -> i32;
    pub fn vfx_ecalc(c: &Clocks, why: &mut i32) -> i32;
    pub fn vfx_erows(c: &Rows, why: &mut i32) -> i32;
    pub fn vfx_create_index(c: &Index, why: &mut i32) -> i32;
    pub fn vfx_create_entries(c: &Entries, why: &mut i32) -> i32;
    pub fn vfx_pemit(c: &Pemit, out: &mut Buffers, why: &mut i32) -> i32;
    pub fn vfx_emission(c: &Emission, out: &mut Schedule, why: &mut i32) -> i32;
}
