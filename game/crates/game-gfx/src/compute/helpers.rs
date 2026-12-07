//! List-gated compute helper site callbacks (`entry`, `can_return = true`) and generic Wave 4B `jump` call
//! dispatchers (`pub mod call`).
//!
//! Every entry checks [`objects::list_of`] on the command buffer first:
//! - Non-engine (NVN) command lists return `0` immediately with zero backend calls and zero guest stores.
//! - Engine command lists run the ported helper and return `1` on [`Outcome::Done`], or `0` on [`Outcome::Lifted`].

use game_sites::SiteCx;
use guest::GuestCtx;
use host_sys::gfx_engine::{MKWVK_ENG_STORAGE, MKWVK_ENG_UNIFORM, MkwVkEngRange};

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::engine::{Backend, ListId, Port};
use crate::layout::binds as binds_layout;
use crate::layout::helpers as layout;
use crate::{binds19, events, mem, objects, program};

static PROGRAM_BIND_PORT: Port = Port::new("compute.programBind");
static BINDS19_PORT: Port = Port::new("compute.binds19");
static EVENT_SIGNAL_PORT: Port = Port::new("compute.eventSignal");
static EVENT_WAIT_PORT: Port = Port::new("compute.eventWait");
static BARRIER_HELPER_PORT: Port = Port::new("compute.barrierHelper");
static UBO_BIND_FAST_PORT: Port = Port::new("compute.uboBindFast");
static SSBO_BIND_FAST_PORT: Port = Port::new("compute.ssboBindFast");
static BIND_BLOCK_PORT: Port = Port::new("compute.bindBlock");
static BIND_BLOCK_LISTED_PORT: Port = Port::new("compute.bindBlockListed");
static BIND_BLOCK_SHADER_PORT: Port = Port::new("compute.bindBlockShader");
static BIND_TEXTURE_PORT: Port = Port::new("compute.bindTexture");

// ---- ported barrier & fast UBO helpers ----

/// Port of `0x809ebc00` (`compute.barrierHelper`: `x0` obj, `x1` context, `x2` flags_ptr).
pub fn barrier_helper(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let obj = g.x(layout::BARRIER_OBJ_REG);
    let context = g.x(layout::BARRIER_CONTEXT_REG);
    let flags_ptr = g.x(layout::BARRIER_FLAGS_PTR_REG);

    let Some(enabled) = layout::BARRIER_OBJ_ENABLED.read(obj) else { return Outcome::Lifted };
    if enabled == 0 {
        return Outcome::Done { x0: None };
    }
    if binds_layout::CONTEXT_CMD.read_ptr(context).is_none() {
        return Outcome::Lifted;
    }
    let Some(u1) = mem::read::<u32>(flags_ptr, 0) else { return Outcome::Lifted };
    let u2 = u1 & 3;
    let flags = if ((u1 >> 2) & 1) == 0 && u2 == 0 {
        0
    } else {
        let renderer_slot = locs.data("compute.renderer").unwrap_or(layout::RENDERER_DATA);
        let Some(g_ptr) = mem::read_ptr(renderer_slot, 0) else { return Outcome::Lifted };
        let Some(b_9cc) = layout::RENDERER_BARRIER_FLAGS.read(g_ptr) else { return Outcome::Lifted };
        let base: u32 = if (b_9cc & 2) != 0 { 0x110 } else { 0x10 };
        u2 | (((u1 >> 2) & 1) << 2) | (((u1 >> 3) & 1) << 7) | base
    };
    b.barrier(l, flags);
    Outcome::Done { x0: None }
}

/// Port of `0x8353e5d0` (`compute.uboBindFast`: `x0` block, `x1` cmd, `w2` stage, `w3` slot, `x4` addr, `x5` size).
pub fn ubo_bind_fast(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let cmd = g.x(layout::UBO_FAST_CMD_REG);
    if mem::at(cmd, binds_layout::CMD_GUEST_FLAG.offset(), 1).is_none() {
        return Outcome::Lifted;
    }
    let stage = g.w(layout::UBO_FAST_STAGE_REG);
    let slot = g.w(layout::UBO_FAST_SLOT_REG);
    let range = [MkwVkEngRange { address: g.x(layout::UBO_FAST_ADDR_REG), size: g.x(layout::UBO_FAST_SIZE_REG) }];
    let _ = binds_layout::CMD_GUEST_FLAG.write(cmd, 1);
    b.bind_buffers(l, MKWVK_ENG_UNIFORM, stage, slot, &range);
    Outcome::Done { x0: None }
}

/// Port of `0x834bc160` (`compute.ssboBindFast`: `x0` block, `x1` cmd, `w2` stage, `w3` slot, `x4` addr, `x5` size).
pub fn ssbo_bind_fast(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let cmd = g.x(layout::UBO_FAST_CMD_REG);
    if mem::at(cmd, 0, 1).is_none() {
        return Outcome::Lifted;
    }
    let stage = g.w(layout::UBO_FAST_STAGE_REG);
    let slot = g.w(layout::UBO_FAST_SLOT_REG);
    let range = [MkwVkEngRange { address: g.x(layout::UBO_FAST_ADDR_REG), size: g.x(layout::UBO_FAST_SIZE_REG) }];
    b.bind_buffers(l, MKWVK_ENG_STORAGE, stage, slot, &range);
    Outcome::Done { x0: None }
}

// ---- list-gated inner dispatchers (testable on Trace without SiteCx) ----

fn list_from_context(g: &GuestCtx<'_>, context_reg: usize) -> Option<ListId> {
    let context = g.x(context_reg);
    let cmd = binds_layout::CONTEXT_CMD.read(context)?;
    objects::list_of(g, cmd)
}

fn outcome_to_ret(out: Outcome) -> i32 {
    match out {
        Outcome::Done { .. } => 1,
        Outcome::Lifted => 0,
    }
}

/// Inner implementation of `compute.programBind` (`0x802a1760`).
pub fn gate_program_bind(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::PROG_CONTEXT_REG) else { return 0 };
    outcome_to_ret(program::bind_with_locs(g, b, l, locs))
}

/// Inner implementation of `compute.binds19` (`0x8067e350`).
pub fn gate_binds19(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::BINDS19_CONTEXT_REG) else { return 0 };
    outcome_to_ret(binds19::apply(g, b, l, locs))
}

/// Inner implementation of `compute.eventSignal` (`0x834bbd40`).
pub fn gate_event_signal(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::EVENT_DL_REG) else { return 0 };
    outcome_to_ret(events::signal_with_locs(g, b, l, locs))
}

/// Inner implementation of `compute.eventWait` (`0x834bbe40`).
pub fn gate_event_wait(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::EVENT_DL_REG) else { return 0 };
    outcome_to_ret(events::wait_with_locs(g, b, l, locs))
}

/// Inner implementation of `compute.barrierHelper` (`0x809ebc00`).
pub fn gate_barrier_helper(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::BARRIER_CONTEXT_REG) else { return 0 };
    outcome_to_ret(barrier_helper(g, b, l, locs))
}

/// Inner implementation of `compute.uboBindFast` (`0x8353e5d0`).
pub fn gate_ubo_bind_fast(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = objects::list_of(g, g.x(layout::UBO_FAST_CMD_REG)) else { return 0 };
    outcome_to_ret(ubo_bind_fast(g, b, l))
}

/// Inner implementation of `compute.ssboBindFast` (`0x834bc160`).
pub fn gate_ssbo_bind_fast(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = objects::list_of(g, g.x(layout::UBO_FAST_CMD_REG)) else { return 0 };
    outcome_to_ret(ssbo_bind_fast(g, b, l))
}

/// Inner implementation of `compute.bindBlock` (`0x80296c30`).
pub fn gate_bind_block(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, binds_layout::CONTEXT_REG) else { return 0 };
    outcome_to_ret(binds::bind_block(g, b, l, locs))
}

/// Inner implementation of `compute.bindBlockListed` (`0x801a2d70`).
pub fn gate_bind_block_listed(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, binds_layout::COPY_CONTEXT_REG) else { return 0 };
    outcome_to_ret(binds::bind_block_listed(g, b, l, locs))
}

/// Inner implementation of `compute.bindBlockShader` (`0x801a6a40`).
pub fn gate_bind_block_shader(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, binds_layout::COPY_CONTEXT_REG) else { return 0 };
    outcome_to_ret(binds::bind_block_shader(g, b, l, locs))
}

/// Inner implementation of `compute.bindTexture` (`0x802a67c0`).
pub fn gate_bind_texture(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_context(g, binds_layout::TEX_CONTEXT_REG) else { return 0 };
    outcome_to_ret(binds::bind_texture(g, b, l))
}

// ---- SiteCx entry callbacks (compute::SITES) ----

/// `compute.programBind` (`0x802a1760`, `at = "entry"`, `can_return = true`).
pub fn on_program_bind(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (PROGRAM_BIND_PORT.backend(), crate::locations()) else { return 0 };
    gate_program_bind(cx.guest(), b, locs)
}

/// `compute.binds19` (`0x8067e350`, `at = "entry"`, `can_return = true`).
pub fn on_binds19(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BINDS19_PORT.backend(), crate::locations()) else { return 0 };
    gate_binds19(cx.guest(), b, locs)
}

/// `compute.eventSignal` (`0x834bbd40`, `at = "entry"`, `can_return = true`).
pub fn on_event_signal(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (EVENT_SIGNAL_PORT.backend(), crate::locations()) else { return 0 };
    gate_event_signal(cx.guest(), b, locs)
}

/// `compute.eventWait` (`0x834bbe40`, `at = "entry"`, `can_return = true`).
pub fn on_event_wait(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (EVENT_WAIT_PORT.backend(), crate::locations()) else { return 0 };
    gate_event_wait(cx.guest(), b, locs)
}

/// `compute.barrierHelper` (`0x809ebc00`, `at = "entry"`, `can_return = true`).
pub fn on_barrier_helper(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BARRIER_HELPER_PORT.backend(), crate::locations()) else { return 0 };
    gate_barrier_helper(cx.guest(), b, locs)
}

/// `compute.uboBindFast` (`0x8353e5d0`, `at = "entry"`, `can_return = true`).
pub fn on_ubo_bind_fast(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = UBO_BIND_FAST_PORT.backend() else { return 0 };
    gate_ubo_bind_fast(cx.guest(), b)
}

/// `compute.ssboBindFast` (`0x834bc160`, `at = "entry"`, `can_return = true`).
pub fn on_ssbo_bind_fast(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = SSBO_BIND_FAST_PORT.backend() else { return 0 };
    gate_ssbo_bind_fast(cx.guest(), b)
}

/// `compute.bindBlock` (`0x80296c30`, `at = "entry"`, `can_return = true`).
pub fn on_bind_block(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_BLOCK_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_block(cx.guest(), b, locs)
}

/// `compute.bindBlockListed` (`0x801a2d70`, `at = "entry"`, `can_return = true`).
pub fn on_bind_block_listed(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_BLOCK_LISTED_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_block_listed(cx.guest(), b, locs)
}

/// `compute.bindBlockShader` (`0x801a6a40`, `at = "entry"`, `can_return = true`).
pub fn on_bind_block_shader(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_BLOCK_SHADER_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_block_shader(cx.guest(), b, locs)
}

/// `compute.bindTexture` (`0x802a67c0`, `at = "entry"`, `can_return = true`).
pub fn on_bind_texture(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = BIND_TEXTURE_PORT.backend() else { return 0 };
    gate_bind_texture(cx.guest(), b)
}

/// Generic single-call list-gated `jump` dispatchers for Wave 4B ported compute regions.
///
/// Each function inspects `objects::list_of(g, g.x(0))` (the NVNcommandBuffer in `x0`). When `None` (NVN-owned list),
/// it returns `0` so the guest's `blr` executes normally; when `Some(l)`, it runs the corresponding [`Backend`]
/// call on `l` and returns `1` to jump past the `blr`.
pub mod call {
    use game_sites::SiteCx;
    use guest::GuestCtx;
    use host_sys::gfx_engine::{
        MKWVK_ENG_IMAGE, MKWVK_ENG_SAMPLER, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngEvent,
        MkwVkEngRange,
    };

    use crate::engine::{Backend, ListId, Port};
    use crate::{mem, objects};

    const MAX_RANGES: usize = 16;
    const MAX_HANDLES: usize = 32;

    static CALL_PORT: Port = Port::new("compute.helpers.call");

    fn list_of_cmd(g: &GuestCtx<'_>) -> Option<ListId> {
        objects::list_of(g, g.x(0))
    }

    fn bind_single_buffer(g: &GuestCtx<'_>, b: &dyn Backend, kind: u32) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.bind_buffers(l, kind, g.w(1), g.w(2), &[MkwVkEngRange { address: g.x(3), size: g.x(4) }]);
        1
    }

    fn bind_many_buffers(g: &GuestCtx<'_>, b: &dyn Backend, kind: u32) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        let count = g.w(3).cast_signed();
        if count < 0 || (count as usize) > MAX_RANGES {
            return 0;
        }
        let n = count as usize;
        let ptr = g.x(4);
        let mut ranges = Vec::with_capacity(n);
        for i in 0..n {
            let off = (i as u64) * 16;
            let Some(address) = mem::read::<u64>(ptr, off) else { return 0 };
            let Some(size) = mem::read::<u64>(ptr, off + 8) else { return 0 };
            ranges.push(MkwVkEngRange { address, size });
        }
        b.bind_buffers(l, kind, g.w(1), g.w(2), &ranges);
        1
    }

    fn bind_single_handle(g: &GuestCtx<'_>, b: &dyn Backend, kind: u32) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.bind_handles(l, kind, g.w(1), g.w(2), &[g.x(3)]);
        1
    }

    fn bind_many_handles(g: &GuestCtx<'_>, b: &dyn Backend, kind: u32) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        let count = g.w(3).cast_signed();
        if count < 0 || (count as usize) > MAX_HANDLES {
            return 0;
        }
        let n = count as usize;
        let ptr = g.x(4);
        let mut handles = Vec::with_capacity(n);
        for i in 0..n {
            let Some(h) = mem::read::<u64>(ptr, (i as u64) * 8) else { return 0 };
            handles.push(h);
        }
        b.bind_handles(l, kind, g.w(1), g.w(2), &handles);
        1
    }

    fn read_bytes<const N: usize>(addr: u64) -> Option<[u8; N]> {
        let mut out = [0u8; N];
        for (i, dst) in out.iter_mut().enumerate() {
            *dst = mem::read::<u8>(addr, i as u64)?;
        }
        Some(out)
    }

    /// Dispatches `nvnCommandBufferDispatchCompute(cmd, x, y, z)` (`x0..w3`) on an engine list.
    pub fn dispatch_compute(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        dispatch_compute_on(cx.guest(), b)
    }

    /// Inner handler for [`dispatch_compute`].
    pub fn dispatch_compute_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.dispatch(l, g.w(1), g.w(2), g.w(3));
        1
    }

    /// Dispatches `nvnCommandBufferDispatchComputeIndirect(cmd, addr)` (`x0, x1`) on an engine list.
    pub fn dispatch_compute_indirect(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        dispatch_compute_indirect_on(cx.guest(), b)
    }

    /// Inner handler for [`dispatch_compute_indirect`].
    pub fn dispatch_compute_indirect_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.dispatch_indirect(l, g.x(1));
        1
    }

    /// Dispatches `nvnCommandBufferBindProgram(cmd, program_object, stages)` (`x0, x1, w2`) on an engine list.
    pub fn bind_program(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_program_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_program`].
    pub fn bind_program_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.bind_program(l, g.x(1), g.w(2));
        1
    }

    /// Dispatches `nvnCommandBufferBindUniformBuffer(cmd, stage, slot, addr, size)` (`x0, w1, w2, x3, x4`).
    pub fn bind_uniform_buffer(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_uniform_buffer_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_uniform_buffer`].
    pub fn bind_uniform_buffer_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_single_buffer(g, b, MKWVK_ENG_UNIFORM)
    }

    /// Dispatches `nvnCommandBufferBindStorageBuffer(cmd, stage, slot, addr, size)` (`x0, w1, w2, x3, x4`).
    pub fn bind_storage_buffer(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_storage_buffer_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_storage_buffer`].
    pub fn bind_storage_buffer_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_single_buffer(g, b, MKWVK_ENG_STORAGE)
    }

    /// Dispatches `nvnCommandBufferBindUniformBuffers` / `*Deferred(cmd, stage, first, count, ranges_ptr)`.
    pub fn bind_uniform_buffers(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_uniform_buffers_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_uniform_buffers`].
    pub fn bind_uniform_buffers_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_many_buffers(g, b, MKWVK_ENG_UNIFORM)
    }

    /// Alias of [`bind_uniform_buffers`] for `*Deferred` call sites.
    pub fn bind_uniform_buffers_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_uniform_buffers(cx)
    }

    /// Dispatches `nvnCommandBufferBindStorageBuffers` / `*Deferred(cmd, stage, first, count, ranges_ptr)`.
    pub fn bind_storage_buffers(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_storage_buffers_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_storage_buffers`].
    pub fn bind_storage_buffers_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_many_buffers(g, b, MKWVK_ENG_STORAGE)
    }

    /// Alias of [`bind_storage_buffers`] for `*Deferred` call sites.
    pub fn bind_storage_buffers_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_storage_buffers(cx)
    }

    /// Dispatches `nvnCommandBufferBindTexture` / `BindSeparateTexture(cmd, stage, slot, handle)`.
    pub fn bind_texture(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_texture_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_texture`].
    pub fn bind_texture_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_single_handle(g, b, MKWVK_ENG_TEXTURE)
    }

    /// Alias of [`bind_texture`] for `nvnCommandBufferBindSeparateTexture`.
    pub fn bind_separate_texture(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_texture(cx)
    }

    /// Dispatches `nvnCommandBufferBindImage(cmd, stage, slot, handle)`.
    pub fn bind_image(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_image_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_image`].
    pub fn bind_image_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_single_handle(g, b, MKWVK_ENG_IMAGE)
    }

    /// Dispatches `nvnCommandBufferBindSeparateSampler(cmd, stage, slot, handle)`.
    pub fn bind_separate_sampler(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_separate_sampler_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_separate_sampler`].
    pub fn bind_separate_sampler_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_single_handle(g, b, MKWVK_ENG_SAMPLER)
    }

    /// Dispatches `nvnCommandBufferBindTextures` / `*SeparateTextures` / `*Deferred(cmd, stage, first, count, ptr)`.
    pub fn bind_textures(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_textures_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_textures`].
    pub fn bind_textures_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_many_handles(g, b, MKWVK_ENG_TEXTURE)
    }

    /// Alias of [`bind_textures`] for `*Deferred` / `*SeparateTextures*` call sites.
    pub fn bind_textures_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_textures(cx)
    }

    /// Alias of [`bind_textures`] for `nvnCommandBufferBindSeparateTextures`.
    pub fn bind_separate_textures(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_textures(cx)
    }

    /// Dispatches `nvnCommandBufferBindImages` / `*Deferred(cmd, stage, first, count, ptr)`.
    pub fn bind_images(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_images_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_images`].
    pub fn bind_images_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_many_handles(g, b, MKWVK_ENG_IMAGE)
    }

    /// Alias of [`bind_images`] for `nvnCommandBufferBindImagesDeferred`.
    pub fn bind_images_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_images(cx)
    }

    /// Dispatches `nvnCommandBufferBindSeparateSamplers` / `*Deferred(cmd, stage, first, count, ptr)`.
    pub fn bind_separate_samplers(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        bind_separate_samplers_on(cx.guest(), b)
    }

    /// Inner handler for [`bind_separate_samplers`].
    pub fn bind_separate_samplers_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        bind_many_handles(g, b, MKWVK_ENG_SAMPLER)
    }

    /// Alias of [`bind_separate_samplers`] for `nvnCommandBufferBindSeparateSamplersDeferred`.
    pub fn bind_separate_samplers_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
        bind_separate_samplers(cx)
    }

    /// Dispatches `nvnCommandBufferBarrier(cmd, flags)` (`x0, w1`).
    pub fn barrier(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        barrier_on(cx.guest(), b)
    }

    /// Inner handler for [`barrier`].
    pub fn barrier_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.barrier(l, g.w(1));
        1
    }

    /// Dispatches `nvnCommandBufferSignalEvent(cmd, event, mode, flags, fences, value)` (`x0, x1, w2, ..., w5`).
    pub fn event_signal(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        event_signal_on(cx.guest(), b)
    }

    /// Inner handler for [`event_signal`].
    pub fn event_signal_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.event_signal(l, &MkwVkEngEvent { address: g.x(1), value: g.w(5), mode: g.w(2) });
        1
    }

    /// Dispatches `nvnCommandBufferWaitEvent(cmd, event, mode, value)` (`x0, x1, w2, w3`).
    pub fn event_wait(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        event_wait_on(cx.guest(), b)
    }

    /// Inner handler for [`event_wait`].
    pub fn event_wait_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.event_wait(l, &MkwVkEngEvent { address: g.x(1), value: g.w(3), mode: g.w(2) });
        1
    }

    /// Dispatches `nvnCommandBufferReportCounter(cmd, kind, address)` (`x0, w1, x2`).
    pub fn report_counter(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        report_counter_on(cx.guest(), b)
    }

    /// Inner handler for [`report_counter`].
    pub fn report_counter_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        b.report_counter(l, g.w(1), g.x(2));
        1
    }

    /// Dispatches `nvnCommandBufferCopyTextureToTexture(cmd, src, sv, sr, dst, dv, dr, flags)` (`x0..w7`).
    pub fn copy_texture_to_texture(cx: &mut SiteCx<'_, '_>) -> i32 {
        let Some(b) = CALL_PORT.backend() else { return 0 };
        copy_texture_to_texture_on(cx.guest(), b)
    }

    /// Inner handler for [`copy_texture_to_texture`].
    pub fn copy_texture_to_texture_on(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
        let Some(l) = list_of_cmd(g) else { return 0 };
        let src = g.x(1);
        let dst = g.x(4);
        let sr_ptr = g.x(3);
        let dr_ptr = g.x(6);
        if src == 0 || dst == 0 || sr_ptr == 0 || dr_ptr == 0 {
            return 0;
        }
        let sv_ptr = g.x(2);
        let dv_ptr = g.x(5);
        let (has_sv, sv) = if sv_ptr != 0 {
            let Some(bytes) = read_bytes::<16>(sv_ptr) else { return 0 };
            (1u8, bytes)
        } else {
            (0u8, [0u8; 16])
        };
        let (has_dv, dv) = if dv_ptr != 0 {
            let Some(bytes) = read_bytes::<16>(dv_ptr) else { return 0 };
            (1u8, bytes)
        } else {
            (0u8, [0u8; 16])
        };
        let Some(sr) = read_bytes::<24>(sr_ptr) else { return 0 };
        let Some(dr) = read_bytes::<24>(dr_ptr) else { return 0 };

        let mut payload = [0u8; 88];
        payload[0..16].copy_from_slice(&sv);
        payload[16..32].copy_from_slice(&dv);
        payload[32] = has_sv;
        payload[33] = has_dv;
        payload[36..60].copy_from_slice(&sr);
        payload[60..84].copy_from_slice(&dr);
        payload[84..88].copy_from_slice(&g.w(7).to_le_bytes());

        b.copy_texture(l, src, dst, &payload);
        1
    }

    /// Skips `nvnCommandBufferSetRecordingMode(cmd, mode)` (`x0`) on an engine list.
    pub fn set_recording_mode(cx: &mut SiteCx<'_, '_>) -> i32 {
        set_recording_mode_on(cx.guest())
    }

    /// Inner handler for [`set_recording_mode`].
    pub fn set_recording_mode_on(g: &GuestCtx<'_>) -> i32 {
        i32::from(list_of_cmd(g).is_some())
    }
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{
        MKWVK_ENG_IMAGE, MKWVK_ENG_SAMPLER, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngEvent,
        MkwVkEngListDesc, MkwVkEngRange,
    };

    use super::*;
    use crate::trace::{Call, Trace};

    const GETTER_FIXED: u64 = 0x8000_1000;
    const GETTER_FIELD: u64 = 0x8000_2000;
    const UNIFORM_BIND: u64 = 0x8000_3000;
    const STORAGE_BIND: u64 = 0x8000_4000;

    const DATA: u64 = 0x8c00_0000;
    const CONTEXT: u64 = DATA;
    const CMD: u64 = DATA + 0x200;
    const PROGRAM: u64 = DATA + 0x400;
    const BLOCK: u64 = DATA + 0x600;
    const VTABLE: u64 = DATA + 0x800;
    const SHADER: u64 = DATA + 0x900;
    const LIST: u64 = DATA + 0xa00;
    const TEXTURE: u64 = DATA + 0xc00;
    const OBJ: u64 = DATA + 0x1000;
    const EVENT: u64 = DATA + 0x4000;
    const RENDERER_SLOT: u64 = DATA + 0x4200;
    const RENDERER: u64 = DATA + 0x4300;
    const COUNTER_SLOT: u64 = DATA + 0x5000;
    const COUNTER_OBJ: u64 = DATA + 0x5100;
    const EVENTS_ARR: u64 = DATA + 0x5200;
    const UBO_SLOT: u64 = DATA + 0x5500;
    const UBO_OBJ: u64 = DATA + 0x5600;
    const FLAGS_PTR: u64 = DATA + 0x5800;
    const SCRATCH: u64 = DATA + 0x6000;

    struct TestLocs;
    impl Locations for TestLocs {
        fn func(&self, name: &str) -> Option<u64> {
            match name {
                "render.blockAlignFixed" => Some(GETTER_FIXED),
                "render.blockAlignField" => Some(GETTER_FIELD),
                "render.uniformBlockBind" => Some(UNIFORM_BIND),
                "render.storageBlockBind" => Some(STORAGE_BIND),
                _ => None,
            }
        }

        fn data(&self, name: &str) -> Option<u64> {
            match name {
                "compute.renderer" => Some(RENDERER_SLOT),
                "program.uniformData" => Some(UBO_SLOT),
                "events.counter" => Some(COUNTER_SLOT),
                _ => None,
            }
        }
    }

    fn setup_world() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(DATA, 0x8000);
        objects::clear_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD);
        assert!(mem::write(CONTEXT, 0xd8, CMD));
        assert!(mem::write(CONTEXT, 0x182, 5u8));
        assert!(mem::write(CONTEXT, 0x183, 1u8));

        assert!(mem::write(RENDERER_SLOT, 0, RENDERER));
        assert!(mem::write(RENDERER, 0x272, 0u16));
        assert!(mem::write(RENDERER, 0x2d0, 1u32));
        assert!(mem::write(RENDERER, 0x2d8, 8u32));
        assert!(mem::write(RENDERER, 0x2e0, EVENTS_ARR));
        assert!(mem::write(RENDERER, 0x9cc, 2u8));
        let q_slot = RENDERER + 5 * 0x60;
        assert!(mem::write(q_slot, 0x30, 0x5555_0000u64));
        assert!(mem::write(q_slot, 0x88, (1u16 << 7) | (1u16 << 8)));

        assert!(mem::write(COUNTER_SLOT, 0, COUNTER_OBJ));
        assert!(mem::write(COUNTER_OBJ, 0x10, 77u32));

        assert!(mem::write(UBO_SLOT, 0, UBO_OBJ));
        assert!(mem::write(UBO_OBJ, 0x38, 0x100u64));
        assert!(mem::write(UBO_OBJ, 0x78, 0x1_0000_2000u64));

        assert!(mem::write(VTABLE, 0x28, GETTER_FIXED));
        assert!(mem::write(VTABLE, 0x50, UNIFORM_BIND));

        let init_blk = |addr: u64, base: u64| {
            assert!(mem::write(addr, 0, VTABLE));
            assert!(mem::write(addr, 0x40, 0x40u32));
            assert!(mem::write(addr, 0x48, 1u16));
            assert!(mem::write(addr, 0x4a, 0u8));
            assert!(mem::write(addr, 0x80, base));
        };
        init_blk(BLOCK, 0x2_0000_0000);
        init_blk(OBJ + 0x2a98, 0x3_0000_0000);
        init_blk(OBJ + 0x2b20, 0x4_0000_0000);
        init_blk(OBJ + 0x2bb0, 0x5_0000_0000);

        let loc_tbl1 = SCRATCH;
        let loc_tbl2 = SCRATCH + 0x20;
        let loc_tbl3 = SCRATCH + 0x40;
        assert!(mem::write(SHADER, 0x10, loc_tbl1));
        assert!(mem::write(loc_tbl1, 8, loc_tbl2));
        assert!(mem::write(loc_tbl2, 8, loc_tbl3));
        assert!(mem::write(loc_tbl3, 4, 0xfd00_0001u32));

        assert!(mem::write(LIST, 0x10, 0u32));
        assert!(mem::write(LIST, 0x18, 1u32));
        assert!(mem::write(LIST, 0x20, BLOCK));

        assert!(mem::write(PROGRAM, 0x10, 0u32));
        assert!(mem::write(PROGRAM, 0x14, 0u32));
        assert!(mem::write(PROGRAM, 0x18, 1u32));
        assert!(mem::write(PROGRAM, 0x1c, 0xfd00_0002u32));
        assert!(mem::write(PROGRAM, 0x20, 1u8));
        assert!(mem::write(PROGRAM, 0x50, SCRATCH + 0x80));
        assert!(mem::write(PROGRAM, 0x58, 0u32));
        assert!(mem::write(PROGRAM, 0x60, SCRATCH + 0x90));
        assert!(mem::write(PROGRAM, 0x68, 1u32));
        assert!(mem::write(PROGRAM, 0x70, SCRATCH + 0xa0));
        assert!(mem::write(SCRATCH + 0x80, 0, 0xfd00_0000u32));
        assert!(mem::write(SCRATCH + 0x90, 0, 0xfd00_0001u32));
        assert!(mem::write(SCRATCH + 0xa0, 0, 0xfd00_0003u32));

        assert!(mem::write(TEXTURE, 0x68, 12u32));
        assert!(mem::write(TEXTURE, 0xec, 0u32));
        assert!(mem::write(TEXTURE, 0xf2, 4i16));

        assert!(mem::write(EVENT, 0x0c, 99u32));
        assert!(mem::write(EVENT, 0x10, 2i16));

        assert!(mem::write(OBJ, 0x10, 1u64));
        assert!(mem::write(FLAGS_PTR, 0, 0x0fu32));

        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        (guard, t, l)
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup_world();
        // CMD is NOT marked via objects::mark_list -> all 10 sites + call::* must return 0 with zero backend calls
        // and zero guest memory mutations.
        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = PROGRAM;
        raw.x[1] = CONTEXT;
        raw.x[2] = FLAGS_PTR;
        raw.x[3] = 0;
        assert_eq!(gate_program_bind(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = PROGRAM;
        raw.x[3] = 0;
        assert_eq!(gate_binds19(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = EVENT;
        raw.x[1] = CONTEXT;
        assert_eq!(gate_event_signal(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);
        assert_eq!(gate_event_wait(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = FLAGS_PTR;
        assert_eq!(gate_barrier_helper(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = BLOCK;
        raw.x[1] = CMD;
        raw.x[2] = 5;
        raw.x[3] = 0;
        raw.x[4] = 0x1000;
        raw.x[5] = 0x40;
        assert_eq!(gate_ubo_bind_fast(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(gate_ssbo_bind_fast(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[0] = BLOCK;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0000;
        raw.x[3] = 0;
        assert_eq!(gate_bind_block(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = CONTEXT;
        raw.x[1] = SHADER;
        raw.x[2] = 0;
        raw.x[3] = LIST;
        raw.x[4] = 0;
        assert_eq!(gate_bind_block_listed(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[3] = BLOCK;
        assert_eq!(gate_bind_block_shader(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = PROGRAM;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0;
        raw.x[3] = TEXTURE;
        assert_eq!(gate_bind_texture(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[0] = CMD;
        raw.x[1] = 1;
        raw.x[2] = 2;
        raw.x[3] = 3;
        assert_eq!(call::dispatch_compute_on(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(call::barrier_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));
        assert_eq!(t.calls().len(), 1);
    }

    #[test]
    fn gate_routes_engine_lists_for_all_ten_sites() {
        let (_g, t, l) = setup_world();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = PROGRAM;
        raw.x[1] = CONTEXT;
        assert_eq!(gate_program_bind(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = PROGRAM;
        raw.x[3] = 0;
        assert_eq!(gate_binds19(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = EVENT;
        raw.x[1] = CONTEXT;
        assert_eq!(gate_event_signal(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);
        assert_eq!(gate_event_wait(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = FLAGS_PTR;
        assert_eq!(gate_barrier_helper(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = BLOCK;
        raw.x[1] = CMD;
        raw.x[2] = 5;
        raw.x[3] = 6;
        raw.x[4] = 0x9000;
        raw.x[5] = 0x80;
        assert_eq!(gate_ubo_bind_fast(&mut GuestCtx::new(&mut raw), &t), 1);
        raw.x[3] = 7;
        assert_eq!(gate_ssbo_bind_fast(&mut GuestCtx::new(&mut raw), &t), 1);
        assert!(t.calls().contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_STORAGE,
            stage: 5,
            first: 7,
            ranges: vec![MkwVkEngRange { address: 0x9000, size: 0x80 }],
        }));

        raw.x[0] = BLOCK;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0007;
        raw.x[3] = 0;
        assert_eq!(gate_bind_block(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = CONTEXT;
        raw.x[1] = SHADER;
        raw.x[2] = 0;
        raw.x[3] = LIST;
        raw.x[4] = 0;
        assert_eq!(gate_bind_block_listed(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[3] = BLOCK;
        assert_eq!(gate_bind_block_shader(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = PROGRAM;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0;
        raw.x[3] = TEXTURE;
        assert_eq!(gate_bind_texture(&mut GuestCtx::new(&mut raw), &t), 1);

        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(1));
        assert!(t.calls().contains(&Call::Barrier { list: l, flags: 0x197 }));
        assert!(t.calls().contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENTS_ARR + 2 * 0x48, value: 99, mode: 0 },
        }));
    }

    #[test]
    fn signatures_match_compute_sites() {
        for (name, sig) in layout::SIGNATURES {
            assert!(sig.fn_addr >= 0x8000_0000, "{name}");
            assert!(!sig.pattern.is_empty(), "{name}");
            assert!(crate::compute::SITES.iter().any(|&(s, _)| s == *name), "missing site {name}");
        }
    }

    #[test]
    fn call_dispatchers_forward_engine_lists() {
        let (_g, t, l) = setup_world();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let ranges = SCRATCH + 0x200;
        assert!(mem::write(ranges, 0, 0x1111_0000u64));
        assert!(mem::write(ranges, 8, 0x40u64));
        let handles = SCRATCH + 0x240;
        assert!(mem::write(handles, 0, 0xaa01u64));
        assert!(mem::write(handles, 8, 0xaa02u64));

        let sv = SCRATCH + 0x300;
        let sr = SCRATCH + 0x320;
        let dr = SCRATCH + 0x340;
        assert!(mem::write(sv, 0, 0x5a5a_5a5a_5a5a_5a5au64));
        assert!(mem::write(sr, 0, 12i32));
        assert!(mem::write(sr, 12, 64i32));
        assert!(mem::write(dr, 0, 24i32));
        assert!(mem::write(dr, 16, 32i32));

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = CMD;

        raw.x[1] = 8;
        raw.x[2] = 4;
        raw.x[3] = 2;
        assert_eq!(call::dispatch_compute_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x7777_0000;
        assert_eq!(call::dispatch_compute_indirect_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = PROGRAM + 0xc0;
        raw.x[2] = 0x20;
        assert_eq!(call::bind_program_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 0;
        raw.x[3] = 1;
        raw.x[4] = ranges;
        assert_eq!(call::bind_uniform_buffers_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 1;
        raw.x[3] = 1;
        raw.x[4] = ranges;
        assert_eq!(call::bind_storage_buffers_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 3;
        raw.x[3] = 2;
        raw.x[4] = handles;
        assert_eq!(call::bind_images_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 4;
        raw.x[3] = 0xbb01;
        assert_eq!(call::bind_separate_sampler_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 5;
        raw.x[2] = 0;
        raw.x[3] = 0xcc01;
        assert_eq!(call::bind_texture_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x101;
        assert_eq!(call::barrier_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT;
        raw.x[2] = 0;
        raw.x[5] = 123;
        assert_eq!(call::event_signal_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = EVENT;
        raw.x[2] = 0;
        raw.x[3] = 124;
        assert_eq!(call::event_wait_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 0x10;
        raw.x[2] = 0x9999_0000;
        assert_eq!(call::report_counter_on(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = TEXTURE;
        raw.x[2] = sv;
        raw.x[3] = sr;
        raw.x[4] = TEXTURE + 0x80;
        raw.x[5] = 0;
        raw.x[6] = dr;
        raw.x[7] = 3;
        assert_eq!(call::copy_texture_to_texture_on(&mut GuestCtx::new(&mut raw), &t), 1);

        let calls = t.calls();
        assert!(calls.contains(&Call::Dispatch { list: l, x: 8, y: 4, z: 2 }));
        assert!(calls.contains(&Call::DispatchIndirect { list: l, address: 0x7777_0000 }));
        assert!(calls.contains(&Call::BindProgram { list: l, program_object: PROGRAM + 0xc0, stages: 0x20 }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 0,
            ranges: vec![MkwVkEngRange { address: 0x1111_0000, size: 0x40 }],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_STORAGE,
            stage: 5,
            first: 1,
            ranges: vec![MkwVkEngRange { address: 0x1111_0000, size: 0x40 }],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_IMAGE,
            stage: 5,
            first: 3,
            handles: vec![0xaa01, 0xaa02],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_SAMPLER,
            stage: 5,
            first: 4,
            handles: vec![0xbb01],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_TEXTURE,
            stage: 5,
            first: 0,
            handles: vec![0xcc01],
        }));
        assert!(calls.contains(&Call::Barrier { list: l, flags: 0x101 }));
        assert!(calls.contains(&Call::EventSignal {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 123, mode: 0 },
        }));
        assert!(calls.contains(&Call::EventWait {
            list: l,
            event: MkwVkEngEvent { address: EVENT, value: 124, mode: 0 },
        }));
        assert!(calls.contains(&Call::ReportCounter { list: l, kind: 0x10, address: 0x9999_0000 }));
        assert!(calls.iter().any(|c| matches!(
            c,
            Call::CopyTexture { list, src_object, dst_object, regions }
                if *list == l && *src_object == TEXTURE && *dst_object == TEXTURE + 0x80 && regions.len() == 88 && regions[32] == 1 && regions[33] == 0
        )));
    }
}
