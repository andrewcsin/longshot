//! Remaining list-gated compute helper callbacks (`entry`, `can_return = true`): 4 `nn::gfx` compute wrappers
//! (`0x812bd7f0`, `0x812bd9d0`, `0x8002d440`, `0x812be080`), the `nn::gfx` texture wrapper (`0x80104de0`), and 7 shared
//! engine bind helpers (`0x80583170`, `0x8029f590`, `0x80298a70`, `0x800662e0`, `0x80100210`, `0x80101060`,
//! `0x801060f0`).
//!
//! Every entry checks [`objects::list_of`] on the NVN command buffer first:
//! - Non-engine (NVN) command lists return `0` immediately with zero backend calls and zero guest stores.
//! - Engine command lists run the ported helper and return `1` on [`Outcome::Done`], or `0` on [`Outcome::Lifted`].

use game_sites::SiteCx;
use guest::GuestCtx;
use host_sys::gfx_engine::{MKWVK_ENG_IMAGE, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngRange};

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::engine::{Backend, ListId, Port};
use crate::layout::binds as binds_layout;
use crate::layout::helpers2 as layout;
use crate::{mem, objects};

static NNGFX_DISPATCH_PORT: Port = Port::new("compute.nngfxDispatch");
static NNGFX_BIND_PROGRAM_PORT: Port = Port::new("compute.nngfxBindProgram");
static NNGFX_BIND_UBO_PORT: Port = Port::new("compute.nngfxBindUbo");
static NNGFX_BIND_SSBO_PORT: Port = Port::new("compute.nngfxBindSsbo");
static NNGFX_BIND_TEXTURE_PORT: Port = Port::new("compute.nngfxBindTexture");
static BIND_UBO_583170_PORT: Port = Port::new("compute.bindUbo583170");
static BIND_UBO_29F590_PORT: Port = Port::new("compute.bindUbo29f590");
static BIND_TEX_298A70_PORT: Port = Port::new("compute.bindTex298a70");
static BIND_IMG_0662E0_PORT: Port = Port::new("compute.bindImg0662e0");
static BIND_SSBO_100210_PORT: Port = Port::new("compute.bindSsbo100210");
static BIND_UBO_101060_PORT: Port = Port::new("compute.bindUbo101060");
static BIND_SSBO_1060F0_PORT: Port = Port::new("compute.bindSsbo1060f0");

// ---- shared helpers ----

fn mask_to_nvn(mask: u32) -> u32 {
    let mut out = 0u32;
    for (bit, &nvn_bit) in layout::NNGFX_STAGE_TABLE.iter().enumerate() {
        if (mask >> bit) & 1 != 0 {
            out |= 1u32 << nvn_bit;
        }
    }
    out
}

fn texture_handle(tex_id: i32, samp_id: i64) -> u64 {
    if tex_id == 0 {
        0
    } else {
        (i64::from(tex_id) | (samp_id << 20)).cast_unsigned()
    }
}

fn run_block_bind(
    b: &dyn Backend,
    l: ListId,
    locs: &dyn Locations,
    block: u64,
    context: u64,
    location: u32,
    index: u32,
) -> Outcome {
    let Some(plan) = binds::prepare_block_binds(locs, block, context, location, index) else {
        return Outcome::Lifted;
    };
    binds::apply_block_binds(b, l, &plan);
    Outcome::Done { x0: None }
}

fn outcome_to_ret(out: Outcome) -> i32 {
    match out {
        Outcome::Done { .. } => 1,
        Outcome::Lifted => 0,
    }
}

fn list_from_nngfx(g: &GuestCtx<'_>) -> Option<ListId> {
    let cb = layout::NNGFX_CMD_CB.read(g.x(layout::NNGFX_CMD_REG))?;
    objects::list_of(g, cb)
}

fn list_from_context(g: &GuestCtx<'_>, context_reg: usize) -> Option<ListId> {
    let context = g.x(context_reg);
    let cmd = binds_layout::CONTEXT_CMD.read(context)?;
    objects::list_of(g, cmd)
}

fn list_from_f8(g: &GuestCtx<'_>) -> Option<ListId> {
    let context = layout::F8_OWNER_CONTEXT.read(g.x(layout::F8_OWNER_REG))?;
    let cmd = binds_layout::CONTEXT_CMD.read(context)?;
    objects::list_of(g, cmd)
}

// ---- ported helpers ----

/// Port of `0x812bd7f0` (`compute.nngfxDispatch`: `x0` gfx_cmd, `w1` x, `w2` y, `w3` z).
pub fn nngfx_dispatch(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    if layout::NNGFX_CMD_CB.read_ptr(g.x(layout::NNGFX_CMD_REG)).is_none() {
        return Outcome::Lifted;
    }
    b.dispatch(l, g.w(1), g.w(2), g.w(3));
    Outcome::Done { x0: None }
}

/// Port of `0x812bd9d0` (`compute.nngfxBindProgram`: `x0` gfx_cmd, `x1` gfx_shader, `w2` stage_bits).
pub fn nngfx_bind_program(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    if layout::NNGFX_CMD_CB.read_ptr(g.x(layout::NNGFX_CMD_REG)).is_none() {
        return Outcome::Lifted;
    }
    let shader = g.x(layout::NNGFX_PROG_REG);
    let stage_bits = g.w(layout::NNGFX_PROG_STAGES_REG);
    let (program_object, stages) = if shader == 0 {
        (0, mask_to_nvn(stage_bits))
    } else {
        let Some(prog) = layout::NNGFX_SHADER_NVN_PROG.read(shader) else { return Outcome::Lifted };
        let Some(flags) = layout::NNGFX_SHADER_FLAGS.read(shader) else { return Outcome::Lifted };
        let stages = if (flags & 1) == 0 {
            let Some(precomputed) = layout::NNGFX_SHADER_STAGES.read(shader) else { return Outcome::Lifted };
            precomputed
        } else {
            mask_to_nvn(stage_bits)
        };
        (prog, stages)
    };
    b.bind_program(l, program_object, stages);
    Outcome::Done { x0: None }
}

fn nngfx_bind_buffer(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, kind: u32) -> Outcome {
    if layout::NNGFX_CMD_CB.read_ptr(g.x(layout::NNGFX_CMD_REG)).is_none() {
        return Outcome::Lifted;
    }
    let Some(&stage) = layout::NNGFX_STAGE_TABLE.get(g.w(layout::NNGFX_BIND_STAGE_REG) as usize) else {
        return Outcome::Lifted;
    };
    let gpu_addr_ptr = g.x(layout::NNGFX_BIND_GPU_ADDR_PTR_REG);
    let Some(address) = mem::read::<u64>(gpu_addr_ptr, 0) else { return Outcome::Lifted };
    // `ldp x0, x1, [x20]` reads 16 bytes from `nn::gfx::GpuAddress` even though only the base address goes to NVN.
    if mem::read::<u64>(gpu_addr_ptr, 8).is_none() {
        return Outcome::Lifted;
    }
    let slot = g.w(layout::NNGFX_BIND_SLOT_REG);
    let size = g.x(layout::NNGFX_BIND_SIZE_REG);
    b.bind_buffers(l, kind, stage, slot, &[MkwVkEngRange { address, size }]);
    Outcome::Done { x0: None }
}

/// Port of `0x8002d440` (`compute.nngfxBindUbo`: `x0` gfx_cmd, `w1` slot, `w2` gfx_stage, `x3` gpu_addr_ptr, `x4` size).
pub fn nngfx_bind_ubo(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    nngfx_bind_buffer(g, b, l, MKWVK_ENG_UNIFORM)
}

/// Port of `0x812be080` (`compute.nngfxBindSsbo`: `x0` gfx_cmd, `w1` slot, `w2` gfx_stage, `x3` gpu_addr_ptr, `x4` size).
pub fn nngfx_bind_ssbo(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    nngfx_bind_buffer(g, b, l, MKWVK_ENG_STORAGE)
}

/// Port of `0x80104de0` (`compute.nngfxBindTexture`: `x0` gfx_cmd, `w1` slot, `w2` gfx_stage, `x3` tex_ptr, `x4` samp_ptr).
pub fn nngfx_bind_texture(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let gfx_cmd = g.x(layout::NNGFX_CMD_REG);
    let Some(dev_slot) = layout::NNGFX_CMD_DEVICE_SLOT.read_ptr(gfx_cmd) else { return Outcome::Lifted };
    if mem::read::<u64>(dev_slot, 0).is_none() {
        return Outcome::Lifted;
    }
    if layout::NNGFX_CMD_CB.read_ptr(gfx_cmd).is_none() {
        return Outcome::Lifted;
    }
    let Some(&stage) = layout::NNGFX_STAGE_TABLE.get(g.w(layout::NNGFX_BIND_STAGE_REG) as usize) else {
        return Outcome::Lifted;
    };
    let Some(tex_id) = mem::read::<i32>(g.x(layout::NNGFX_TEX_ID_PTR_REG), 0) else { return Outcome::Lifted };
    let Some(samp_id) = mem::read::<i32>(g.x(layout::NNGFX_SAMP_ID_PTR_REG), 0) else { return Outcome::Lifted };
    let handle = texture_handle(tex_id, i64::from(samp_id));
    b.bind_handles(l, MKWVK_ENG_TEXTURE, stage, g.w(layout::NNGFX_BIND_SLOT_REG), &[handle]);
    Outcome::Done { x0: None }
}

/// Port of `0x80583170` (`compute.bindUbo583170`: `x0` context, `x1` program, `x2` name, `w3` index, `x4` block).
pub fn bind_ubo_583170(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let program = g.x(layout::B583170_PROG_REG);
    let Some(prog_lock) = layout::B583170_PROG_LOCK.read(program) else { return Outcome::Lifted };
    if prog_lock != 0 {
        return Outcome::Lifted;
    }
    let Some(count) = layout::B583170_PROG_COUNT.read(program) else { return Outcome::Lifted };
    let Some(table) = layout::B583170_PROG_TABLE.read(program) else { return Outcome::Lifted };
    let index = g.w(layout::B583170_INDEX_REG);
    let k = if index < count { index } else { 0 };
    let entry = table.wrapping_add(i64::from(k.cast_signed()).cast_unsigned().wrapping_mul(layout::B583170_ENTRY_STRIDE));
    let Some(loc) = mem::read::<u32>(entry, 0) else { return Outcome::Lifted };
    // `loc == u32::MAX` falls back to `FUN_80655ea0` + `0x8029f590` (which is itself hooked).
    if loc == u32::MAX {
        return Outcome::Lifted;
    }
    run_block_bind(
        b,
        l,
        locs,
        g.x(layout::B583170_BLOCK_REG),
        g.x(layout::B583170_CONTEXT_REG),
        loc,
        0,
    )
}

/// Port of `0x8029f590` (`compute.bindUbo29f590`: `x0` block, `x1` context, `x2` loc_ptr, `w3` index).
pub fn bind_ubo_29f590(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let Some(loc) = mem::read::<u32>(g.x(layout::B29F590_LOC_PTR_REG), 0) else { return Outcome::Lifted };
    let Some(plan) = binds::prepare_block_binds(
        locs,
        g.x(layout::B29F590_BLOCK_REG),
        g.x(layout::B29F590_CONTEXT_REG),
        loc,
        g.w(layout::B29F590_INDEX_REG),
    ) else {
        return Outcome::Lifted;
    };
    let bound = binds::apply_block_binds(b, l, &plan);
    let ret = u64::from(bound);
    g.set_x(0, ret);
    Outcome::Done { x0: Some(ret) }
}

/// Port of `0x80298a70` (`compute.bindTex298a70`: `x0` context, `w1` location, `x2` tid_ptr, `x3` sid_ptr).
pub fn bind_tex_298a70(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let Some(tid) = mem::read::<i32>(g.x(layout::B298A70_TID_PTR_REG), 0) else { return Outcome::Lifted };
    if tid == -1 {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }
    let Some(sid) = mem::read::<i16>(g.x(layout::B298A70_SID_PTR_REG), 0) else { return Outcome::Lifted };
    if sid == -1 {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }
    if binds_layout::CONTEXT_CMD.read_ptr(g.x(layout::B298A70_CONTEXT_REG)).is_none() {
        return Outcome::Lifted;
    }
    let handle = texture_handle(tid, i64::from(sid));
    for (stage, slot) in binds::slots(g.w(layout::B298A70_LOC_REG)) {
        b.bind_handles(l, MKWVK_ENG_TEXTURE, u32::from(stage), i32::from(slot).cast_unsigned(), &[handle]);
    }
    g.set_x(0, 1);
    Outcome::Done { x0: Some(1) }
}

/// Port of `0x800662e0` (`compute.bindImg0662e0`: `x0` tex_obj, `x1` context, `w2` location, `w3` base_slot).
pub fn bind_img_0662e0(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let loc = g.w(layout::B0662E0_LOC_REG);
    if loc == u32::MAX {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }
    let obj = g.x(layout::B0662E0_OBJ_REG);
    let Some(lock) = layout::IMG_LOCK.read(obj) else { return Outcome::Lifted };
    if lock != 0 {
        return Outcome::Lifted;
    }
    let Some(tex_id) = layout::IMG_TEX_ID.read(obj) else { return Outcome::Lifted };
    if tex_id == -1 {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }
    let Some(img_id) = layout::IMG_ID.read(obj) else { return Outcome::Lifted };
    if binds_layout::CONTEXT_CMD.read_ptr(g.x(layout::B0662E0_CONTEXT_REG)).is_none() {
        return Outcome::Lifted;
    }
    let handle = i64::from(img_id).cast_unsigned();
    let base_slot = g.w(layout::B0662E0_BASE_SLOT_REG).cast_signed();
    for (stage, off) in binds::slots(loc) {
        let slot = base_slot.wrapping_add(i32::from(off)).cast_unsigned();
        b.bind_handles(l, MKWVK_ENG_IMAGE, u32::from(stage), slot, &[handle]);
    }
    g.set_x(0, 1);
    Outcome::Done { x0: Some(1) }
}

/// Port of `0x80100210` (`compute.bindSsbo100210`: `x0` owner, `x1` context, `w2` location).
pub fn bind_ssbo_100210(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let block = g.x(layout::B100210_OWNER_REG).wrapping_add(layout::B100210_BLOCK_OFF);
    run_block_bind(
        b,
        l,
        locs,
        block,
        g.x(layout::B100210_CONTEXT_REG),
        g.w(layout::B100210_LOC_REG),
        0,
    )
}

fn bind_f8_block(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let owner = g.x(layout::F8_OWNER_REG);
    let Some(mode) = layout::F8_OWNER_STAGE_MODE.read(owner) else { return Outcome::Lifted };
    let Some(context) = layout::F8_OWNER_CONTEXT.read_ptr(owner) else { return Outcome::Lifted };
    let raw_loc = g.w(layout::F8_LOC_REG);
    let loc = if mode == layout::F8_STAGE_MODE_COMPUTE {
        let top = raw_loc >> 24;
        if top == 0xfb || top == 0xfd {
            ((raw_loc & 0xff).wrapping_mul(0x0001_0101)) | 0xfd00_0000
        } else {
            0xfdff_ffff
        }
    } else {
        raw_loc
    };
    run_block_bind(b, l, locs, g.x(layout::F8_BLOCK_REG), context, loc, 0)
}

/// Port of `0x80101060` (`compute.bindUbo101060`: `x0` owner, `x1` block, `w2` location).
pub fn bind_ubo_101060(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    bind_f8_block(g, b, l, locs)
}

/// Port of `0x801060f0` (`compute.bindSsbo1060f0`: `x0` owner, `x1` block, `w2` location).
pub fn bind_ssbo_1060f0(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    bind_f8_block(g, b, l, locs)
}

// ---- list-gated inner dispatchers (testable on Trace without SiteCx) ----

/// Inner implementation of `compute.nngfxDispatch` (`0x812bd7f0`).
pub fn gate_nngfx_dispatch(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_nngfx(g) else { return 0 };
    outcome_to_ret(nngfx_dispatch(g, b, l))
}

/// Inner implementation of `compute.nngfxBindProgram` (`0x812bd9d0`).
pub fn gate_nngfx_bind_program(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_nngfx(g) else { return 0 };
    outcome_to_ret(nngfx_bind_program(g, b, l))
}

/// Inner implementation of `compute.nngfxBindUbo` (`0x8002d440`).
pub fn gate_nngfx_bind_ubo(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_nngfx(g) else { return 0 };
    outcome_to_ret(nngfx_bind_ubo(g, b, l))
}

/// Inner implementation of `compute.nngfxBindSsbo` (`0x812be080`).
pub fn gate_nngfx_bind_ssbo(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_nngfx(g) else { return 0 };
    outcome_to_ret(nngfx_bind_ssbo(g, b, l))
}

/// Inner implementation of `compute.nngfxBindTexture` (`0x80104de0`).
pub fn gate_nngfx_bind_texture(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_nngfx(g) else { return 0 };
    outcome_to_ret(nngfx_bind_texture(g, b, l))
}

/// Inner implementation of `compute.bindUbo583170` (`0x80583170`).
pub fn gate_bind_ubo_583170(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::B583170_CONTEXT_REG) else { return 0 };
    outcome_to_ret(bind_ubo_583170(g, b, l, locs))
}

/// Inner implementation of `compute.bindUbo29f590` (`0x8029f590`).
pub fn gate_bind_ubo_29f590(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::B29F590_CONTEXT_REG) else { return 0 };
    outcome_to_ret(bind_ubo_29f590(g, b, l, locs))
}

/// Inner implementation of `compute.bindTex298a70` (`0x80298a70`).
pub fn gate_bind_tex_298a70(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_context(g, layout::B298A70_CONTEXT_REG) else { return 0 };
    outcome_to_ret(bind_tex_298a70(g, b, l))
}

/// Inner implementation of `compute.bindImg0662e0` (`0x800662e0`).
pub fn gate_bind_img_0662e0(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let Some(l) = list_from_context(g, layout::B0662E0_CONTEXT_REG) else { return 0 };
    outcome_to_ret(bind_img_0662e0(g, b, l))
}

/// Inner implementation of `compute.bindSsbo100210` (`0x80100210`).
pub fn gate_bind_ssbo_100210(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_context(g, layout::B100210_CONTEXT_REG) else { return 0 };
    outcome_to_ret(bind_ssbo_100210(g, b, l, locs))
}

/// Inner implementation of `compute.bindUbo101060` (`0x80101060`).
pub fn gate_bind_ubo_101060(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_f8(g) else { return 0 };
    outcome_to_ret(bind_ubo_101060(g, b, l, locs))
}

/// Inner implementation of `compute.bindSsbo1060f0` (`0x801060f0`).
pub fn gate_bind_ssbo_1060f0(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let Some(l) = list_from_f8(g) else { return 0 };
    outcome_to_ret(bind_ssbo_1060f0(g, b, l, locs))
}

// ---- SiteCx callbacks ----

/// `compute.nngfxDispatch` (`0x812bd7f0`, `at = "entry"`, `can_return = true`).
pub fn on_nngfx_dispatch(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = NNGFX_DISPATCH_PORT.backend() else { return 0 };
    gate_nngfx_dispatch(cx.guest(), b)
}

/// `compute.nngfxBindProgram` (`0x812bd9d0`, `at = "entry"`, `can_return = true`).
pub fn on_nngfx_bind_program(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = NNGFX_BIND_PROGRAM_PORT.backend() else { return 0 };
    gate_nngfx_bind_program(cx.guest(), b)
}

/// `compute.nngfxBindUbo` (`0x8002d440`, `at = "entry"`, `can_return = true`).
pub fn on_nngfx_bind_ubo(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = NNGFX_BIND_UBO_PORT.backend() else { return 0 };
    gate_nngfx_bind_ubo(cx.guest(), b)
}

/// `compute.nngfxBindSsbo` (`0x812be080`, `at = "entry"`, `can_return = true`).
pub fn on_nngfx_bind_ssbo(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = NNGFX_BIND_SSBO_PORT.backend() else { return 0 };
    gate_nngfx_bind_ssbo(cx.guest(), b)
}

/// `compute.nngfxBindTexture` (`0x80104de0`, `at = "entry"`, `can_return = true`).
pub fn on_nngfx_bind_texture(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = NNGFX_BIND_TEXTURE_PORT.backend() else { return 0 };
    gate_nngfx_bind_texture(cx.guest(), b)
}

/// `compute.bindUbo583170` (`0x80583170`, `at = "entry"`, `can_return = true`).
pub fn on_bind_ubo_583170(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_UBO_583170_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_ubo_583170(cx.guest(), b, locs)
}

/// `compute.bindUbo29f590` (`0x8029f590`, `at = "entry"`, `can_return = true`).
pub fn on_bind_ubo_29f590(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_UBO_29F590_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_ubo_29f590(cx.guest(), b, locs)
}

/// `compute.bindTex298a70` (`0x80298a70`, `at = "entry"`, `can_return = true`).
pub fn on_bind_tex_298a70(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = BIND_TEX_298A70_PORT.backend() else { return 0 };
    gate_bind_tex_298a70(cx.guest(), b)
}

/// `compute.bindImg0662e0` (`0x800662e0`, `at = "entry"`, `can_return = true`).
pub fn on_bind_img_0662e0(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = BIND_IMG_0662E0_PORT.backend() else { return 0 };
    gate_bind_img_0662e0(cx.guest(), b)
}

/// `compute.bindSsbo100210` (`0x80100210`, `at = "entry"`, `can_return = true`).
pub fn on_bind_ssbo_100210(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_SSBO_100210_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_ssbo_100210(cx.guest(), b, locs)
}

/// `compute.bindUbo101060` (`0x80101060`, `at = "entry"`, `can_return = true`).
pub fn on_bind_ubo_101060(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_UBO_101060_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_ubo_101060(cx.guest(), b, locs)
}

/// `compute.bindSsbo1060f0` (`0x801060f0`, `at = "entry"`, `can_return = true`).
pub fn on_bind_ssbo_1060f0(cx: &mut SiteCx<'_, '_>) -> i32 {
    let (Some(b), Some(locs)) = (BIND_SSBO_1060F0_PORT.backend(), crate::locations()) else { return 0 };
    gate_bind_ssbo_1060f0(cx.guest(), b, locs)
}

#[cfg(test)]
mod tests {
    use guest::GuestCtx;
    use host_sys::fake;
    use host_sys::gfx_engine::{
        MKWVK_ENG_IMAGE, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngListDesc, MkwVkEngRange,
    };

    use super::*;
    use crate::compute::helpers::call;
    use crate::engine::ListId;
    use crate::layout::helpers2 as layout;
    use crate::trace::{Call, Trace};

    const BASE: u64 = 0x56_0000_0000;
    const CMD: u64 = BASE;
    const CONTEXT: u64 = BASE + 0x1000;
    const GFX_CMD: u64 = BASE + 0x2000;
    const GFX_SHADER: u64 = BASE + 0x3000;
    const GPU_ADDR_PTR: u64 = BASE + 0x4000;
    const TEX_ID_PTR: u64 = BASE + 0x4100;
    const SAMP_ID_PTR: u64 = BASE + 0x4200;
    const LOC_PTR: u64 = BASE + 0x4300;
    const TID_PTR: u64 = BASE + 0x4400;
    const SID_PTR: u64 = BASE + 0x4500;
    const PROGRAM: u64 = BASE + 0x5000;
    const PROG_TABLE: u64 = BASE + 0x5400;
    const UBO_BLOCK: u64 = BASE + 0x6000;
    const SSBO_BLOCK: u64 = BASE + 0x6200;
    const VTABLE_UBO: u64 = BASE + 0x6800;
    const VTABLE_SSBO: u64 = BASE + 0x6900;
    const IMG_OBJ: u64 = BASE + 0x7000;
    const OWNER_100210: u64 = BASE + 0x8000;
    const OWNER_F8: u64 = BASE + 0x9000;
    const DEV_SLOT: u64 = BASE + 0xa000;
    const HANDLES_PTR: u64 = BASE + 0xb000;

    const ALIGN_FIXED: u64 = 0x8002_a580;
    const ALIGN_FIELD: u64 = 0x8036_5940;
    const BIND_UBO: u64 = 0x8353_e5d0;
    const BIND_SSBO: u64 = 0x834b_c160;

    struct TestLocs;

    impl Locations for TestLocs {
        fn func(&self, name: &str) -> Option<u64> {
            match name {
                "render.blockAlignFixed" => Some(ALIGN_FIXED),
                "render.blockAlignField" => Some(ALIGN_FIELD),
                "render.uniformBlockBind" => Some(BIND_UBO),
                "render.storageBlockBind" => Some(BIND_SSBO),
                _ => None,
            }
        }
        fn data(&self, _name: &str) -> Option<u64> {
            None
        }
    }

    fn write_block(addr: u64, vtable: u64, size: u32, ranges: u16, buffering: u8, base: u64, align: u32) {
        assert!(mem::write(addr, 0, vtable));
        assert!(mem::write(addr, 0x40, size));
        assert!(mem::write(addr, 0x48, ranges));
        assert!(mem::write(addr, 0x4a, buffering));
        assert!(mem::write(addr, 0x80, base));
        assert!(mem::write(addr, 0x88, u64::from(align)));
    }

    fn setup_world() -> (std::sync::MutexGuard<'static, ()>, Trace, ListId) {
        let guard = objects::test_lock();
        fake::reset();
        objects::reset_for_test();
        fake::map(BASE, 0x10000);
        objects::clear_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD);

        assert!(mem::write(CMD, 0x10, 0u8));
        assert!(mem::write(CONTEXT, 0xd8, CMD));
        assert!(mem::write(DEV_SLOT, 0, BASE + 0xc000));
        assert!(mem::write(GFX_CMD, 0x08, DEV_SLOT));
        assert!(mem::write(GFX_CMD, 0xd0, CMD));

        assert!(mem::write(GFX_SHADER, 0x01, 0u8));
        assert!(mem::write(GFX_SHADER, 0x04, 0x20u32));
        assert!(mem::write(GFX_SHADER, 0x08, BASE + 0xd000));

        assert!(mem::write(GPU_ADDR_PTR, 0, 0x4444_0000u64));
        assert!(mem::write(GPU_ADDR_PTR, 8, 0x1000u64));
        assert!(mem::write(TEX_ID_PTR, 0, 42i32));
        assert!(mem::write(SAMP_ID_PTR, 0, 9i32));
        assert!(mem::write(LOC_PTR, 0, 0xfd00_0002u32));
        assert!(mem::write(TID_PTR, 0, 7i32));
        assert!(mem::write(SID_PTR, 0, 3i16));

        assert!(mem::write(VTABLE_UBO, 0x28, ALIGN_FIXED));
        assert!(mem::write(VTABLE_UBO, 0x50, BIND_UBO));
        assert!(mem::write(VTABLE_SSBO, 0x28, ALIGN_FIELD));
        assert!(mem::write(VTABLE_SSBO, 0x50, BIND_SSBO));

        write_block(UBO_BLOCK, VTABLE_UBO, 0x80, 2, 0x10, 0x1111_0000, 0);
        write_block(SSBO_BLOCK, VTABLE_SSBO, 0x40, 1, 0x20, 0x2222_0000, 64);

        assert!(mem::write(PROGRAM, 0x14, 0u32));
        assert!(mem::write(PROGRAM, 0x48, 2u32));
        assert!(mem::write(PROGRAM, 0x50, PROG_TABLE));
        assert!(mem::write(PROG_TABLE, 0, 0xfd00_0001u32));
        assert!(mem::write(PROG_TABLE, 16, 0xff00_0100u32));

        assert!(mem::write(IMG_OBJ, 0xc0, 0u32));
        assert!(mem::write(IMG_OBJ, 0x68, 5i32));
        assert!(mem::write(IMG_OBJ, 0xc8, 77i32));

        write_block(OWNER_100210 + 0xc0, VTABLE_SSBO, 0x60, 1, 0x10, 0x3333_0000, 128);

        assert!(mem::write(OWNER_F8, 0xb0, CONTEXT));
        assert!(mem::write(OWNER_F8, 0xbc, 0x20u32));

        assert!(mem::write(HANDLES_PTR, 0, 0x9001u64));

        let t = Trace::new();
        let l = t.list_begin(&MkwVkEngListDesc::default());
        (guard, t, l)
    }

    #[test]
    fn gate_leaves_nvn_lists() {
        let (_g, t, _l) = setup_world();
        let mut raw = guest::Ctx::zeroed();

        raw.x[0] = GFX_CMD;
        raw.x[1] = 8;
        raw.x[2] = 4;
        raw.x[3] = 2;
        assert_eq!(gate_nngfx_dispatch(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[1] = GFX_SHADER;
        raw.x[2] = 0x20;
        assert_eq!(gate_nngfx_bind_program(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[1] = 1;
        raw.x[2] = 5;
        raw.x[3] = GPU_ADDR_PTR;
        raw.x[4] = 0x100;
        assert_eq!(gate_nngfx_bind_ubo(&mut GuestCtx::new(&mut raw), &t), 0);
        assert_eq!(gate_nngfx_bind_ssbo(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[3] = TEX_ID_PTR;
        raw.x[4] = SAMP_ID_PTR;
        assert_eq!(gate_nngfx_bind_texture(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[0] = CONTEXT;
        raw.x[1] = PROGRAM;
        raw.x[2] = 0;
        raw.x[3] = 0;
        raw.x[4] = UBO_BLOCK;
        assert_eq!(gate_bind_ubo_583170(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = UBO_BLOCK;
        raw.x[1] = CONTEXT;
        raw.x[2] = LOC_PTR;
        raw.x[3] = 0;
        assert_eq!(gate_bind_ubo_29f590(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = CONTEXT;
        raw.x[1] = 0xfd00_0003;
        raw.x[2] = TID_PTR;
        raw.x[3] = SID_PTR;
        assert_eq!(gate_bind_tex_298a70(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[0] = IMG_OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0001;
        raw.x[3] = 2;
        assert_eq!(gate_bind_img_0662e0(&mut GuestCtx::new(&mut raw), &t), 0);

        raw.x[0] = OWNER_100210;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0004;
        assert_eq!(gate_bind_ssbo_100210(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = OWNER_F8;
        raw.x[1] = UBO_BLOCK;
        raw.x[2] = 0xfd00_0005;
        assert_eq!(gate_bind_ubo_101060(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[1] = SSBO_BLOCK;
        assert_eq!(gate_bind_ssbo_1060f0(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 0);

        raw.x[0] = CMD;
        assert_eq!(call::set_recording_mode_on(&GuestCtx::new(&mut raw)), 0);
        raw.x[1] = 5;
        raw.x[2] = 20;
        raw.x[3] = 1;
        raw.x[4] = HANDLES_PTR;
        assert_eq!(call::bind_textures_on(&mut GuestCtx::new(&mut raw), &t), 0);

        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(0));
        assert_eq!(t.calls().len(), 1);
    }

    #[test]
    fn gate_routes_engine_lists_for_all_twelve_and_jumps() {
        let (_g, t, l) = setup_world();
        objects::mark_list(&mut GuestCtx::new(&mut guest::Ctx::zeroed()), CMD, l);

        let mut raw = guest::Ctx::zeroed();
        raw.x[0] = GFX_CMD;
        raw.x[1] = 16;
        raw.x[2] = 8;
        raw.x[3] = 1;
        assert_eq!(gate_nngfx_dispatch(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = GFX_SHADER;
        raw.x[2] = 0x20;
        assert_eq!(gate_nngfx_bind_program(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 1;
        raw.x[2] = 5;
        raw.x[3] = GPU_ADDR_PTR;
        raw.x[4] = 0x120;
        assert_eq!(gate_nngfx_bind_ubo(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 2;
        raw.x[2] = 5;
        raw.x[3] = GPU_ADDR_PTR;
        raw.x[4] = 0x240;
        assert_eq!(gate_nngfx_bind_ssbo(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[1] = 3;
        raw.x[2] = 5;
        raw.x[3] = TEX_ID_PTR;
        raw.x[4] = SAMP_ID_PTR;
        assert_eq!(gate_nngfx_bind_texture(&mut GuestCtx::new(&mut raw), &t), 1);

        raw.x[0] = CONTEXT;
        raw.x[1] = PROGRAM;
        raw.x[2] = 0;
        raw.x[3] = 0;
        raw.x[4] = UBO_BLOCK;
        assert_eq!(gate_bind_ubo_583170(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = UBO_BLOCK;
        raw.x[1] = CONTEXT;
        raw.x[2] = LOC_PTR;
        raw.x[3] = 1;
        assert_eq!(gate_bind_ubo_29f590(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);
        assert_eq!(raw.x[0], 1);

        raw.x[0] = CONTEXT;
        raw.x[1] = 0xfd00_0003;
        raw.x[2] = TID_PTR;
        raw.x[3] = SID_PTR;
        assert_eq!(gate_bind_tex_298a70(&mut GuestCtx::new(&mut raw), &t), 1);
        assert_eq!(raw.x[0], 1);

        raw.x[0] = IMG_OBJ;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0001;
        raw.x[3] = 2;
        assert_eq!(gate_bind_img_0662e0(&mut GuestCtx::new(&mut raw), &t), 1);
        assert_eq!(raw.x[0], 1);

        raw.x[0] = OWNER_100210;
        raw.x[1] = CONTEXT;
        raw.x[2] = 0xfd00_0004;
        assert_eq!(gate_bind_ssbo_100210(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = OWNER_F8;
        raw.x[1] = UBO_BLOCK;
        raw.x[2] = 0xfb00_0005;
        assert_eq!(gate_bind_ubo_101060(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = OWNER_F8;
        raw.x[1] = SSBO_BLOCK;
        raw.x[2] = 0xfd00_0006;
        assert_eq!(gate_bind_ssbo_1060f0(&mut GuestCtx::new(&mut raw), &t, &TestLocs), 1);

        raw.x[0] = CMD;
        assert_eq!(call::set_recording_mode_on(&GuestCtx::new(&mut raw)), 1);
        raw.x[1] = 5;
        raw.x[2] = 20;
        raw.x[3] = 1;
        raw.x[4] = HANDLES_PTR;
        assert_eq!(call::bind_textures_on(&mut GuestCtx::new(&mut raw), &t), 1);

        let calls = t.calls();
        assert!(calls.contains(&Call::Dispatch { list: l, x: 16, y: 8, z: 1 }));
        assert!(calls.contains(&Call::BindProgram { list: l, program_object: BASE + 0xd000, stages: 0x20 }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 1,
            ranges: vec![MkwVkEngRange { address: 0x4444_0000, size: 0x120 }],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_STORAGE,
            stage: 5,
            first: 2,
            ranges: vec![MkwVkEngRange { address: 0x4444_0000, size: 0x240 }],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_TEXTURE,
            stage: 5,
            first: 3,
            handles: vec![42 | (9 << 20)],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 1,
            ranges: vec![MkwVkEngRange { address: 0x1111_0200, size: 0x80 }],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 2,
            ranges: vec![MkwVkEngRange { address: 0x1111_0300, size: 0x80 }],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_TEXTURE,
            stage: 5,
            first: 3,
            handles: vec![7 | (3 << 20)],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_IMAGE,
            stage: 5,
            first: 3,
            handles: vec![77],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_STORAGE,
            stage: 5,
            first: 4,
            ranges: vec![MkwVkEngRange { address: 0x3333_0080, size: 0x60 }],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_UNIFORM,
            stage: 5,
            first: 5,
            ranges: vec![MkwVkEngRange { address: 0x1111_0200, size: 0x80 }],
        }));
        assert!(calls.contains(&Call::BindBuffers {
            list: l,
            kind: MKWVK_ENG_STORAGE,
            stage: 5,
            first: 6,
            ranges: vec![MkwVkEngRange { address: 0x2222_0080, size: 0x40 }],
        }));
        assert!(calls.contains(&Call::BindHandles {
            list: l,
            kind: MKWVK_ENG_TEXTURE,
            stage: 5,
            first: 20,
            handles: vec![0x9001],
        }));
        assert_eq!(mem::read::<u8>(CMD, 0x10), Some(1));
    }

    #[test]
    fn signatures_match_compute_sites() {
        for (name, sig) in layout::SIGNATURES {
            assert!(sig.fn_addr >= 0x8000_0000, "{name}");
            assert!(!sig.pattern.is_empty(), "{name}");
            assert!(crate::compute::SITES.iter().any(|&(s, _)| s == *name), "missing site {name}");
        }
    }
}
