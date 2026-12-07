//! The engine API (`gpu/vk/engine_api.h`, `MkwVkEngine`) in Rust: the renderer's table of generic Vulkan entries the
//! ported engine code calls, which [`crate::ffi::hos_gfx_engine`] gives (null unless the renderer runs with
//! `RX_VK_ENGINE`, and before the renderer has started).
//!
//! Each type is `#[repr(C)]` as the header lays it out. The `layout` constants are the C compiler's own sizes and
//! offsets, as `tests/engine_abi_test.c` prints them (`tests/test_engine_abi.py` compares the two, name for name), and
//! the checks below hold the Rust types to them at compile time. A table's `size` says how many entries it has: one
//! made for an older `MKWVK_ENGINE_VERSION` ends before the newer entries.

use core::mem::{offset_of, size_of};

/// The started renderer's table ([`crate::ffi::hos_gfx_engine`]; the stand-in host's under the feature `fake`): null
/// unless the renderer runs with `RX_VK_ENGINE`, and null before it has started.
#[must_use]
pub fn table() -> *const MkwVkEngine {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: no arguments; the host returns null or its table.
        unsafe { crate::ffi::hos_gfx_engine() }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::gfx_engine()
    }
}

/// The entries the table has (`MKWVK_ENGINE_VERSION`): each step of the port that appends entries bumps it.
pub const MKWVK_ENGINE_VERSION: u32 = 2;
/// The shader stages a bind names: vertex 0, fragment 1, geometry 2, tessellation control 3, tessellation evaluation
/// 4, compute 5, task 6, mesh 7.
pub const MKWVK_ENG_STAGES: u32 = 8;
/// `bind_buffers`' kind: uniform buffers.
pub const MKWVK_ENG_UNIFORM: u32 = 0;
/// `bind_buffers`' kind: storage buffers.
pub const MKWVK_ENG_STORAGE: u32 = 1;
/// `bind_handles`' kind: textures.
pub const MKWVK_ENG_TEXTURE: u32 = 0;
/// `bind_handles`' kind: images.
pub const MKWVK_ENG_IMAGE: u32 = 1;
/// `bind_handles`' kind: samplers.
pub const MKWVK_ENG_SAMPLER: u32 = 2;

/// The C layout, as `tests/engine_abi_test.c` prints it: `SIZE_*` a struct's size, `OFF_*` a member's offset.
pub mod layout {
    /// `sizeof(MkwVkEngRange)`.
    pub const SIZE_RANGE: usize = 16;
    /// `offsetof(MkwVkEngRange, address)`.
    pub const OFF_RANGE_ADDRESS: usize = 0;
    /// `offsetof(MkwVkEngRange, size)`.
    pub const OFF_RANGE_SIZE: usize = 8;
    /// `sizeof(MkwVkEngListDesc)`.
    pub const SIZE_LIST_DESC: usize = 16;
    /// `offsetof(MkwVkEngListDesc, census_site)`.
    pub const OFF_LIST_DESC_CENSUS_SITE: usize = 0;
    /// `offsetof(MkwVkEngListDesc, secondary)`.
    pub const OFF_LIST_DESC_SECONDARY: usize = 8;
    /// `offsetof(MkwVkEngListDesc, reserved)`.
    pub const OFF_LIST_DESC_RESERVED: usize = 12;
    /// `sizeof(MkwVkEngEvent)`.
    pub const SIZE_EVENT: usize = 16;
    /// `offsetof(MkwVkEngEvent, address)`.
    pub const OFF_EVENT_ADDRESS: usize = 0;
    /// `offsetof(MkwVkEngEvent, value)`.
    pub const OFF_EVENT_VALUE: usize = 8;
    /// `offsetof(MkwVkEngEvent, mode)`.
    pub const OFF_EVENT_MODE: usize = 12;
    /// `sizeof(MkwVkEngine)`.
    pub const SIZE_ENGINE: usize = 128;
    /// `offsetof(MkwVkEngine, version)`.
    pub const OFF_ENGINE_VERSION: usize = 0;
    /// `offsetof(MkwVkEngine, size)`.
    pub const OFF_ENGINE_SIZE: usize = 4;
    /// `offsetof(MkwVkEngine, list_begin)`.
    pub const OFF_ENGINE_LIST_BEGIN: usize = 8;
    /// `offsetof(MkwVkEngine, list_end)`.
    pub const OFF_ENGINE_LIST_END: usize = 16;
    /// `offsetof(MkwVkEngine, list_discard)`.
    pub const OFF_ENGINE_LIST_DISCARD: usize = 24;
    /// `offsetof(MkwVkEngine, bind_buffers)`.
    pub const OFF_ENGINE_BIND_BUFFERS: usize = 32;
    /// `offsetof(MkwVkEngine, bind_handles)`.
    pub const OFF_ENGINE_BIND_HANDLES: usize = 40;
    /// `offsetof(MkwVkEngine, bind_program)`.
    pub const OFF_ENGINE_BIND_PROGRAM: usize = 48;
    /// `offsetof(MkwVkEngine, dispatch)`.
    pub const OFF_ENGINE_DISPATCH: usize = 56;
    /// `offsetof(MkwVkEngine, dispatch_indirect)`.
    pub const OFF_ENGINE_DISPATCH_INDIRECT: usize = 64;
    /// `offsetof(MkwVkEngine, barrier)`.
    pub const OFF_ENGINE_BARRIER: usize = 72;
    /// `offsetof(MkwVkEngine, event_signal)`.
    pub const OFF_ENGINE_EVENT_SIGNAL: usize = 80;
    /// `offsetof(MkwVkEngine, event_wait)`.
    pub const OFF_ENGINE_EVENT_WAIT: usize = 88;
    /// `offsetof(MkwVkEngine, report_counter)`.
    pub const OFF_ENGINE_REPORT_COUNTER: usize = 96;
    /// `offsetof(MkwVkEngine, copy_texture)`.
    pub const OFF_ENGINE_COPY_TEXTURE: usize = 104;
    /// `offsetof(MkwVkEngine, list_submit)`.
    pub const OFF_ENGINE_LIST_SUBMIT: usize = 112;
    /// `offsetof(MkwVkEngine, wait)`.
    pub const OFF_ENGINE_WAIT: usize = 120;
}

/// A command list the engine records into (`MkwVkEngList`): the renderer's, opaque, only ever behind a pointer.
pub enum MkwVkEngList {}

/// A buffer range: its GPU address and size in bytes (`MkwVkEngRange`).
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct MkwVkEngRange {
    /// The range's GPU address.
    pub address: u64,
    /// Its size in bytes.
    pub size: u64,
}

/// What a list is begun with (`MkwVkEngListDesc`).
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct MkwVkEngListDesc {
    /// The original recording's `BeginRecording` return address: the draw-tuple census's key while the port migrates
    /// (removed once the census is).
    pub census_site: u64,
    /// 1: recorded as a Vulkan secondary command buffer, run inside its caller's rendering; 0: a primary.
    pub secondary: u32,
    /// 0.
    pub reserved: u32,
}

/// An event signal or wait (`MkwVkEngEvent`): the event object's address, value, and mode as the game passes it.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct MkwVkEngEvent {
    /// The event object's address.
    pub address: u64,
    /// The event value.
    pub value: u32,
    /// The event mode as the game passes it.
    pub mode: u32,
}

/// The renderer's engine API table (`MkwVkEngine`): `version` and `size` first, then the entries, each null in a table
/// whose `size` ends before it.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct MkwVkEngine {
    /// The `MKWVK_ENGINE_VERSION` the renderer was built with.
    pub version: u32,
    /// The table's size in bytes.
    pub size: u32,
    /// Begins a list; null when none can be had.
    pub list_begin: Option<unsafe extern "C" fn(d: *const MkwVkEngListDesc) -> *mut MkwVkEngList>,
    /// Ends a list (it is then submitted or called).
    pub list_end: Option<unsafe extern "C" fn(l: *mut MkwVkEngList)>,
    /// Drops a list unended, nothing of it run.
    pub list_discard: Option<unsafe extern "C" fn(l: *mut MkwVkEngList)>,
    /// Binds `n` buffer ranges of `kind` (`MKWVK_ENG_UNIFORM`, `MKWVK_ENG_STORAGE`) to a stage's slots from `first`.
    pub bind_buffers: Option<
        unsafe extern "C" fn(l: *mut MkwVkEngList, kind: u32, stage: u32, first: u32, n: u32, r: *const MkwVkEngRange),
    >,
    /// Binds `n` handles of `kind` (`MKWVK_ENG_TEXTURE`, `MKWVK_ENG_IMAGE`, `MKWVK_ENG_SAMPLER`) to a stage's slots
    /// from `first`.
    pub bind_handles:
        Option<unsafe extern "C" fn(l: *mut MkwVkEngList, kind: u32, stage: u32, first: u32, n: u32, h: *const u64)>,
    /// Binds `program_object` to `stages`.
    pub bind_program: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, program_object: u64, stages: u32)>,
    /// Dispatches `x` by `y` by `z` compute workgroups.
    pub dispatch: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, x: u32, y: u32, z: u32)>,
    /// Dispatches compute workgroups from indirect arguments at `address`.
    pub dispatch_indirect: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, address: u64)>,
    /// Inserts a barrier with the game's `flags`, mapped by the backend.
    pub barrier: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, flags: u32)>,
    /// Signals event `e` on the list.
    pub event_signal: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, e: *const MkwVkEngEvent)>,
    /// Waits for event `e` on the list.
    pub event_wait: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, e: *const MkwVkEngEvent)>,
    /// Reports a counter of `type_` to guest `address`.
    pub report_counter: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, type_: u32, address: u64)>,
    /// Copies texture regions (`region_bytes` at `regions`) from `src_object` to `dst_object`.
    pub copy_texture: Option<
        unsafe extern "C" fn(
            l: *mut MkwVkEngList,
            src_object: u64,
            dst_object: u64,
            regions: *const core::ffi::c_void,
            region_bytes: u32,
        ),
    >,
    /// Submits `l` on `queue_object` (ends ownership) and returns the value `wait` waits for.
    pub list_submit: Option<unsafe extern "C" fn(l: *mut MkwVkEngList, queue_object: u64) -> u64>,
    /// Waits for `value` up to `timeout_ns`; returns 1 if reached, 0 on timeout.
    pub wait: Option<unsafe extern "C" fn(value: u64, timeout_ns: u64) -> core::ffi::c_int>,
}

const _: () = {
    use layout::*;
    assert!(size_of::<MkwVkEngRange>() == SIZE_RANGE);
    assert!(offset_of!(MkwVkEngRange, address) == OFF_RANGE_ADDRESS);
    assert!(offset_of!(MkwVkEngRange, size) == OFF_RANGE_SIZE);
    assert!(size_of::<MkwVkEngListDesc>() == SIZE_LIST_DESC);
    assert!(offset_of!(MkwVkEngListDesc, census_site) == OFF_LIST_DESC_CENSUS_SITE);
    assert!(offset_of!(MkwVkEngListDesc, secondary) == OFF_LIST_DESC_SECONDARY);
    assert!(offset_of!(MkwVkEngListDesc, reserved) == OFF_LIST_DESC_RESERVED);
    assert!(size_of::<MkwVkEngEvent>() == SIZE_EVENT);
    assert!(offset_of!(MkwVkEngEvent, address) == OFF_EVENT_ADDRESS);
    assert!(offset_of!(MkwVkEngEvent, value) == OFF_EVENT_VALUE);
    assert!(offset_of!(MkwVkEngEvent, mode) == OFF_EVENT_MODE);
    assert!(size_of::<MkwVkEngine>() == SIZE_ENGINE);
    assert!(offset_of!(MkwVkEngine, version) == OFF_ENGINE_VERSION);
    assert!(offset_of!(MkwVkEngine, size) == OFF_ENGINE_SIZE);
    assert!(offset_of!(MkwVkEngine, list_begin) == OFF_ENGINE_LIST_BEGIN);
    assert!(offset_of!(MkwVkEngine, list_end) == OFF_ENGINE_LIST_END);
    assert!(offset_of!(MkwVkEngine, list_discard) == OFF_ENGINE_LIST_DISCARD);
    assert!(offset_of!(MkwVkEngine, bind_buffers) == OFF_ENGINE_BIND_BUFFERS);
    assert!(offset_of!(MkwVkEngine, bind_handles) == OFF_ENGINE_BIND_HANDLES);
    assert!(offset_of!(MkwVkEngine, bind_program) == OFF_ENGINE_BIND_PROGRAM);
    assert!(offset_of!(MkwVkEngine, dispatch) == OFF_ENGINE_DISPATCH);
    assert!(offset_of!(MkwVkEngine, dispatch_indirect) == OFF_ENGINE_DISPATCH_INDIRECT);
    assert!(offset_of!(MkwVkEngine, barrier) == OFF_ENGINE_BARRIER);
    assert!(offset_of!(MkwVkEngine, event_signal) == OFF_ENGINE_EVENT_SIGNAL);
    assert!(offset_of!(MkwVkEngine, event_wait) == OFF_ENGINE_EVENT_WAIT);
    assert!(offset_of!(MkwVkEngine, report_counter) == OFF_ENGINE_REPORT_COUNTER);
    assert!(offset_of!(MkwVkEngine, copy_texture) == OFF_ENGINE_COPY_TEXTURE);
    assert!(offset_of!(MkwVkEngine, list_submit) == OFF_ENGINE_LIST_SUBMIT);
    assert!(offset_of!(MkwVkEngine, wait) == OFF_ENGINE_WAIT);
};
