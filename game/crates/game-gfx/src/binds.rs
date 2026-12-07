//! Ported constant/storage buffer and texture binds (`f_80296c30`, `f_801a2d70`, `f_801a6a40`, `f_802a67c0`) on the
//! engine API (`crate::engine::Backend`).
//!
//! Each entry checks the same fields, stage orders, address widths, fallbacks and guest stores as the original game
//! functions (`crate::layout::binds`):
//! - Unknown alignment getter, unknown block bind, held/dirty lock word, or unreadable guest memory returns
//!   [`Outcome::Lifted`], writing nothing to guest memory and calling nothing on `b`.
//! - Otherwise returns [`Outcome::Done`] after recording the binds on `l` and performing the original's guest stores
//!   (the command buffer's `+0x10` flag on uniform binds; the texture's `+0xec` state word cleared via CAS when it asks
//!   for no work).

use guest::{GuestCtx, GuestPtr};
use host_sys::gfx_engine::{MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MkwVkEngRange};

use crate::Locations;
use crate::engine::{Backend, ListId};
use crate::layout::binds as layout;
use crate::mem;

/// Result of running a ported bind helper.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Outcome {
    /// Handled natively; `x0` is `Some(val)` for functions that return a value in `x0`, or `None` for `void` functions.
    Done {
        /// Value written to `x0` and returned by the original function, if non-`void`.
        x0: Option<u64>,
    },
    /// Declined (unknown vtable method, lock held, dirty work requested, or unreadable memory); wrote and called nothing.
    Lifted,
}

/// The `(stage, binding_index)` pairs a location word binds, in the helpers' order.
pub(crate) fn slots(location: u32) -> impl Iterator<Item = (u8, i8)> {
    let stages = layout::STAGES.iter().find(|(kind, _)| u32::from(*kind) == location >> 24).map_or(&[][..], |(_, s)| s);
    stages.iter().filter_map(move |&(stage, byte)| {
        let b = (location >> (8 * u32::from(byte))) as u8;
        (b != 0xff).then(|| (stage, b.cast_signed()))
    })
}

/// Validated parameters for one uniform/storage block bind, produced without side effects.
pub(crate) struct BlockBindPlan {
    pub(crate) bound: bool,
    kind: u32,
    location: u32,
    cmd: u64,
    addr: u64,
    size: u32,
    has_work: bool,
}

/// Validates and computes a block bind without performing any backend calls or guest memory stores.
pub(crate) fn prepare_block_binds(
    locs: &dyn Locations,
    block: u64,
    context: u64,
    location: u32,
    index: u32,
) -> Option<BlockBindPlan> {
    let vtable = layout::BLOCK_VTABLE.read(block)?;
    let getter = layout::VTABLE_ALIGNMENT.read(vtable)?;
    let align = if Some(getter) == locs.func("render.blockAlignFixed") {
        layout::FIXED_ALIGNMENT
    } else if Some(getter) == locs.func("render.blockAlignField") {
        layout::BLOCK_ALIGNMENT.read(block)?
    } else {
        return None;
    };
    if location == u32::MAX {
        return Some(BlockBindPlan { bound: false, kind: 0, location, cmd: 0, addr: 0, size: 0, has_work: false });
    }
    let size = layout::BLOCK_SIZE.read(block)?;
    let ranges = layout::BLOCK_RANGES.read(block)?;
    let buffering = layout::BLOCK_BUFFERING.read(block)?;
    let base = layout::BLOCK_BASE.read(block)?;
    let cmd = layout::CONTEXT_CMD.read(context)?;

    let stride = size.wrapping_add(align).wrapping_sub(1) & align.wrapping_neg();
    let k = u32::from(ranges).wrapping_mul(u32::from(buffering >> 4)).wrapping_add(index).cast_signed();
    let addr = u64::from(stride).wrapping_mul(i64::from(k).cast_unsigned()).wrapping_add(base);

    let mut slots = slots(location).peekable();
    if slots.peek().is_none() {
        return Some(BlockBindPlan { bound: true, kind: 0, location, cmd, addr, size, has_work: false });
    }
    let bind = layout::VTABLE_BIND.read(vtable)?;
    let kind = if Some(bind) == locs.func("render.uniformBlockBind") {
        MKWVK_ENG_UNIFORM
    } else if Some(bind) == locs.func("render.storageBlockBind") {
        MKWVK_ENG_STORAGE
    } else {
        return None;
    };
    if kind == MKWVK_ENG_UNIFORM {
        mem::at(cmd, layout::CMD_GUEST_FLAG.offset(), 1)?;
    }

    Some(BlockBindPlan { bound: true, kind, location, cmd, addr, size, has_work: true })
}

/// Applies a previously validated [`BlockBindPlan`] to `b` and guest command buffer flag memory.
pub(crate) fn apply_block_binds(b: &dyn Backend, l: ListId, plan: &BlockBindPlan) -> bool {
    if !plan.has_work {
        return plan.bound;
    }
    let range = [MkwVkEngRange { address: plan.addr, size: u64::from(plan.size) }];
    for (stage, slot) in slots(plan.location) {
        b.bind_buffers(l, plan.kind, u32::from(stage), i32::from(slot).cast_unsigned(), &range);
    }
    if plan.kind == MKWVK_ENG_UNIFORM {
        let _ = layout::CMD_GUEST_FLAG.write(plan.cmd, 1);
    }
    true
}

/// Shared body of `f_80296c30`, `f_801a2d70` and `f_801a6a40`: `Some(bound_non_minus_one)` when handled, `None` when
/// declined (`Lifted`).
fn block_binds(
    b: &dyn Backend,
    l: ListId,
    locs: &dyn Locations,
    block: u64,
    context: u64,
    location: u32,
    index: u32,
) -> Option<bool> {
    let plan = prepare_block_binds(locs, block, context, location, index)?;
    Some(apply_block_binds(b, l, &plan))
}

/// `f_801a2d70` and `f_801a6a40`'s location lookup: `[[[shader + 0x10] + 8] + 8] + 4 * index + 4`.
fn copy_location(shader: u64, index: u32) -> Option<u32> {
    let table =
        layout::LOCATIONS_NEXT.read_ptr(layout::LOCATIONS_NEXT.read_ptr(layout::SHADER_LOCATIONS.read_ptr(shader)?)?)?;
    let at = i64::from(index.cast_signed()).cast_unsigned().wrapping_mul(layout::LOCATION_STRIDE);
    mem::read(table.wrapping_add(at), layout::LOCATION_SKIP)
}

/// `f_801a2d70`'s block lookup: the list's current block (first when `current >= count`).
fn listed_block(list: u64) -> Option<u64> {
    let current = layout::LIST_CURRENT.read(list)?;
    let count = layout::LIST_COUNT.read(list)?;
    let k = if current < count { current } else { 0 };
    let blocks = layout::LIST_BLOCKS.read(list)?;
    Some(blocks.wrapping_add(i64::from(k.cast_signed()).cast_unsigned().wrapping_mul(layout::LIST_STRIDE)))
}

/// Validates and clears `texture + 0xec` when it asks for no work (returns `None` when held/dirty/unreadable).
fn texture_prepare_unflag(texture: u64) -> Option<Option<(u64, u32)>> {
    let word = layout::TEXTURE_LOCK.read(texture)?;
    if word == 0 {
        return Some(None);
    }
    let view = word & layout::TEXTURE_VIEW_DIRTY != 0
        && (layout::TEXTURE_VIEW_FLAGS.read(texture)? & layout::TEXTURE_VIEW_KINDS != 0);
    if word & (layout::TEXTURE_HELD | layout::TEXTURE_SAMPLER_DIRTY) != 0 || view {
        return None;
    }
    let at = mem::at(texture, layout::TEXTURE_LOCK.offset(), 4)?;
    at.is_multiple_of(4).then_some(Some((at, word)))
}

/// Port of `f_80296c30` (`render.bindsBlock`: `x0` block, `x1` context, `w2` location, `w3` index).
pub fn bind_block(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let Some(res) = block_binds(
        b,
        l,
        locs,
        g.x(layout::BLOCK_REG),
        g.x(layout::CONTEXT_REG),
        g.w(layout::LOCATION_REG),
        g.w(layout::INDEX_REG),
    ) else {
        return Outcome::Lifted;
    };
    let x0 = u64::from(res);
    g.set_x(0, x0);
    Outcome::Done { x0: Some(x0) }
}

/// Port of `f_801a2d70` (`render.bindsBlockListed`: `x0` context, `x1` shader, `w2` location index, `x3` list, `w4` index).
pub fn bind_block_listed(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let Some(block) = listed_block(g.x(layout::COPY_BLOCK_REG)) else { return Outcome::Lifted };
    let Some(location) = copy_location(g.x(layout::COPY_SHADER_REG), g.w(layout::COPY_LOCATION_INDEX_REG)) else {
        return Outcome::Lifted;
    };
    if block_binds(b, l, locs, block, g.x(layout::COPY_CONTEXT_REG), location, g.w(layout::COPY_INDEX_REG)).is_none() {
        return Outcome::Lifted;
    }
    Outcome::Done { x0: None }
}

/// Port of `f_801a6a40` (`render.bindsBlockShader`: `x0` context, `x1` shader, `w2` location index, `x3` block, `w4` index).
pub fn bind_block_shader(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId, locs: &dyn Locations) -> Outcome {
    let Some(location) = copy_location(g.x(layout::COPY_SHADER_REG), g.w(layout::COPY_LOCATION_INDEX_REG)) else {
        return Outcome::Lifted;
    };
    if block_binds(
        b,
        l,
        locs,
        g.x(layout::COPY_BLOCK_REG),
        g.x(layout::COPY_CONTEXT_REG),
        location,
        g.w(layout::COPY_INDEX_REG),
    )
    .is_none()
    {
        return Outcome::Lifted;
    }
    Outcome::Done { x0: None }
}

/// Port of `f_802a67c0` (`render.bindsTexture`: `x0` program, `x1` context, `w2` sampler index, `x3` texture).
pub fn bind_texture(g: &mut GuestCtx<'_>, b: &dyn Backend, l: ListId) -> Outcome {
    let program = g.x(layout::TEX_PROGRAM_REG);
    let context = g.x(layout::TEX_CONTEXT_REG);
    let index = g.w(layout::TEX_INDEX_REG);
    let texture = g.x(layout::TEX_DATA_REG);

    let Some(prog_lock) = layout::PROGRAM_LOCK.read(program) else { return Outcome::Lifted };
    if prog_lock != 0 {
        return Outcome::Lifted;
    }
    let Some(count) = layout::PROGRAM_SAMPLERS.read(program) else { return Outcome::Lifted };
    let Some(table) = layout::PROGRAM_SAMPLER_TABLE.read(program) else { return Outcome::Lifted };
    let k = if index < count { index } else { 0 };
    let entry_addr = table.wrapping_add(i64::from(k.cast_signed()).cast_unsigned().wrapping_mul(layout::SAMPLER_STRIDE));
    let Some(location) = mem::read::<u32>(entry_addr, 0) else { return Outcome::Lifted };
    if location == u32::MAX {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }

    let Some(unflag) = texture_prepare_unflag(texture) else { return Outcome::Lifted };
    let Some(id) = layout::TEXTURE_ID.read(texture) else { return Outcome::Lifted };
    let Some(sampler) = layout::TEXTURE_SAMPLER.read(texture) else { return Outcome::Lifted };
    if id != u32::MAX && sampler != -1 && layout::CONTEXT_CMD.read(context).is_none() {
        return Outcome::Lifted;
    }

    if let Some((lock_at, word)) = unflag {
        match GuestPtr::<u32>::new(lock_at).compare_exchange(word, 0) {
            Ok(Ok(_)) => {}
            _ => return Outcome::Lifted,
        }
    }

    if id == u32::MAX || sampler == -1 {
        g.set_x(0, 0);
        return Outcome::Done { x0: Some(0) };
    }

    let handle = if id == 0 {
        0
    } else {
        i64::from(id.cast_signed()).cast_unsigned() | i64::from(sampler).cast_unsigned() << 20
    };
    for (stage, slot) in slots(location) {
        b.bind_handles(l, MKWVK_ENG_TEXTURE, u32::from(stage), i32::from(slot).cast_unsigned(), &[handle]);
    }
    g.set_x(0, 1);
    Outcome::Done { x0: Some(1) }
}

#[cfg(test)]
mod tests;
