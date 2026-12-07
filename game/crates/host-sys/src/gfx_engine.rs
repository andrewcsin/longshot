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
pub const MKWVK_ENGINE_VERSION: u32 = 1;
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
    /// `sizeof(MkwVkEngine)`.
    pub const SIZE_ENGINE: usize = 48;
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
    assert!(size_of::<MkwVkEngine>() == SIZE_ENGINE);
    assert!(offset_of!(MkwVkEngine, version) == OFF_ENGINE_VERSION);
    assert!(offset_of!(MkwVkEngine, size) == OFF_ENGINE_SIZE);
    assert!(offset_of!(MkwVkEngine, list_begin) == OFF_ENGINE_LIST_BEGIN);
    assert!(offset_of!(MkwVkEngine, list_end) == OFF_ENGINE_LIST_END);
    assert!(offset_of!(MkwVkEngine, list_discard) == OFF_ENGINE_LIST_DISCARD);
    assert!(offset_of!(MkwVkEngine, bind_buffers) == OFF_ENGINE_BIND_BUFFERS);
    assert!(offset_of!(MkwVkEngine, bind_handles) == OFF_ENGINE_BIND_HANDLES);
};
