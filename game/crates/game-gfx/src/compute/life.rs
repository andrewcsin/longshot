//! Ported compute recording lifecycle (`0x806650d0`, `0x806668b0`, `0x8007de00`, `0x805282f0`) on [`Backend`].

use core::sync::atomic::{AtomicU64, Ordering};
use std::sync::OnceLock;

use game_sites::SiteCx;
use guest::{GameFn, GuestCtx, GuestPtr};
use host_sys::gfx_engine::MkwVkEngListDesc;

use crate::Locations;
use crate::engine::{Backend, ListId, Port};
use crate::layout::compute as layout;
use crate::mem;
use crate::objects;

static BEGIN_PORT: Port = Port::new("compute.begin");
static END_PORT: Port = Port::new("compute.end");
static END_DEFERRED_PORT: Port = Port::new("compute.endDeferred");
static SUBMIT_DEFERRED_PORT: Port = Port::new("compute.submitDeferred");

static LISTS_SUBMITTED: AtomicU64 = AtomicU64::new(0);
static FALLBACKS: AtomicU64 = AtomicU64::new(0);
static FIRST_FALLBACK: OnceLock<&'static str> = OnceLock::new();

/// Notes an unexpected fallback on an active compute list for end-of-frame summary logging.
pub fn record_fallback(site: &'static str) {
    let _ = FIRST_FALLBACK.set(site);
    FALLBACKS.fetch_add(1, Ordering::Relaxed);
}

/// Returns `(lists_submitted, fallbacks, first_fallback_site)`.
#[must_use]
pub fn stats() -> (u64, u64, Option<&'static str>) {
    (
        LISTS_SUBMITTED.load(Ordering::Relaxed),
        FALLBACKS.load(Ordering::Relaxed),
        FIRST_FALLBACK.get().copied(),
    )
}

fn fetch_add_u32(addr: u64, delta: u32) -> Option<u32> {
    mem::at(addr, 0, 4)?;
    GuestPtr::<u32>::new(addr).fetch_add(delta).ok()
}

fn fetch_sub_u32(addr: u64, delta: u32) -> Option<u32> {
    mem::at(addr, 0, 4)?;
    GuestPtr::<u32>::new(addr).fetch_sub(delta).ok()
}

fn with_guest_mutex<R>(g: &mut GuestCtx<'_>, locs: &dyn Locations, mutex: u64, f: impl FnOnce(&mut GuestCtx<'_>) -> R) -> R {
    let lock_fn = locs
        .data("compute.lockMutexSlot")
        .and_then(|slot| mem::read_ptr(slot, 0))
        .map(GameFn)
        .filter(|func| func.exists());
    let unlock_fn = locs
        .data("compute.unlockMutexSlot")
        .and_then(|slot| mem::read_ptr(slot, 0))
        .map(GameFn)
        .filter(|func| func.exists());
    let locked = mutex != 0 && matches!((lock_fn, unlock_fn), (Some(l), Some(_)) if g.call(l, &[mutex]).is_ok());
    let out = f(g);
    if locked && let Some(u) = unlock_fn {
        let _ = g.call(u, &[mutex]);
    }
    out
}

fn with_mgr_lock<R>(g: &mut GuestCtx<'_>, locs: &dyn Locations, mgr: u64, f: impl FnOnce(&mut GuestCtx<'_>) -> R) -> R {
    with_guest_mutex(g, locs, mgr.wrapping_add(layout::MGR_MUTEX_OFFSET), f)
}

fn dl_entry_from_slot(mgr: u64, slot_off: i32) -> Option<u64> {
    let per_frame = i32::from(layout::MGR_PER_FRAME.read(mgr)?);
    let frame_idx = i32::from(layout::MGR_FRAME_IDX.read(mgr)?);
    let cap = layout::MGR_ENTRY_CAP.read(mgr)?;
    let entries = layout::MGR_ENTRIES.read_ptr(mgr)?;
    let raw_idx = slot_off.wrapping_add(per_frame.wrapping_mul(frame_idx)).cast_unsigned();
    let idx = if cap <= raw_idx { 0 } else { raw_idx };
    Some(entries.wrapping_add(u64::from(idx) * layout::DL_ENTRY_STRIDE))
}

fn pick_chunk_and_subs(mgr: u64, dst_dl: u64, frame_idx: u8, ctrl_sub_idx: u8) -> Option<(u8, u64, u64, u64)> {
    let num_chunks = layout::MGR_CHUNK_COUNT.read(mgr)?;
    let chunks = layout::MGR_CHUNKS.read_ptr(mgr)?;
    let flags_e8 = layout::MGR_FLAGS_E8.read(mgr)?;
    let raw_chunk_idx = if (flags_e8 & 1) == 0 {
        layout::DL_CHUNK_IDX.read(dst_dl)?
    } else if num_chunks == 0 {
        0xff
    } else {
        let mut best: u8 = 0xff;
        let mut best_free: u32 = 0;
        for i in 0..num_chunks {
            let chunk = chunks.wrapping_add(u64::from(i) * layout::CHUNK_STRIDE);
            let cmd_cnt = layout::CHUNK_CMD_COUNT.read(chunk)?;
            let cmd_arr = layout::CHUNK_CMD_ARR.read_ptr(chunk)?;
            let sub_i = if u32::from(frame_idx) < cmd_cnt { u64::from(frame_idx) } else { 0 };
            let free = layout::CMD_SUB_FREE.read(cmd_arr.wrapping_add(sub_i * layout::CMD_SUB_STRIDE))?;
            if best_free < free {
                best_free = free;
                best = i as u8;
            }
        }
        best
    };
    let c_idx = if u32::from(raw_chunk_idx) < num_chunks { u64::from(raw_chunk_idx) } else { 0 };
    let chunk = chunks.wrapping_add(c_idx * layout::CHUNK_STRIDE);
    let cmd_cnt = layout::CHUNK_CMD_COUNT.read(chunk)?;
    let cmd_arr = layout::CHUNK_CMD_ARR.read_ptr(chunk)?;
    let cmd_sub_i = if u32::from(frame_idx) < cmd_cnt { u64::from(frame_idx) } else { 0 };
    let cmd_sub = cmd_arr.wrapping_add(cmd_sub_i * layout::CMD_SUB_STRIDE);

    let ctrl_cnt = layout::CHUNK_CTRL_COUNT.read(chunk)?;
    let ctrl_arr = layout::CHUNK_CTRL_ARR.read_ptr(chunk)?;
    let ctrl_sub_i = if u32::from(ctrl_sub_idx) < ctrl_cnt { u64::from(ctrl_sub_idx) } else { 0 };
    let ctrl_sub = ctrl_arr.wrapping_add(ctrl_sub_i * layout::CTRL_SUB_STRIDE);
    Some((raw_chunk_idx, chunk, cmd_sub, ctrl_sub))
}

fn assign_counters(mgr: u64, dl_entry: u64) {
    let Some(counters) = layout::MGR_COUNTERS.read_ptr(mgr) else {
        let _ = layout::ENTRY_COUNTER_0.write(dl_entry, 0);
        let _ = layout::ENTRY_COUNTER_1.write(dl_entry, 0);
        let _ = layout::ENTRY_COUNTER_2.write(dl_entry, 0);
        return;
    };
    for (idx_off, count_off, arr_off, field) in [
        (0x18u64, 0x08u64, 0x10u64, layout::ENTRY_COUNTER_0),
        (0x30u64, 0x20u64, 0x28u64, layout::ENTRY_COUNTER_1),
        (0x48u64, 0x38u64, 0x40u64, layout::ENTRY_COUNTER_2),
    ] {
        let Some(seq) = fetch_add_u32(counters.wrapping_add(idx_off), 1) else {
            let _ = field.write(dl_entry, 0);
            continue;
        };
        let count = mem::read::<u32>(counters, count_off).unwrap_or(0);
        let idx = if count != 0 { seq % count } else { 0 };
        let ptr = mem::read::<u64>(counters, arr_off)
            .unwrap_or(0)
            .wrapping_add(u64::from(idx) * 0x28);
        let _ = field.write(dl_entry, ptr);
    }
}

fn report_entry_counter(b: &dyn Backend, list_id: ListId, kind: u32, counter_field: crate::mem::Field<u64>, dl_entry: u64) {
    if let Some(p) = counter_field.read_ptr(dl_entry)
        && let Some(addr) = mem::read::<u64>(p, 0)
    {
        b.report_counter(list_id, kind, addr);
    }
}

/// `compute.begin` (`0x806650d0`, `at = "body"`): begins an engine compute list on the compute path and leaves
/// fallback/graphics recordings lifted (`0`).
pub fn on_begin(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = BEGIN_PORT.backend() else { return 0 };
    let Some(locs) = crate::locations() else { return 0 };
    begin(cx.guest(), b, locs)
}

/// Inner implementation of `compute.begin` (`0x806650d0`).
pub fn begin(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let dst_dl = g.x(layout::BEGIN_DST_DL_REG);
    let src_dl = g.x(layout::BEGIN_SRC_DL_REG);
    let queue_idx = g.w(layout::BEGIN_QUEUE_REG);
    let flags = g.w(layout::BEGIN_FLAGS_REG);
    let mut sort_key = g.w(layout::BEGIN_SORT_KEY_REG).cast_signed();

    if src_dl == 0 {
        return 0;
    }
    let Some(g_ptr) = locs.data("compute.renderer").and_then(|slot| mem::read_ptr(slot, 0)) else {
        return 0;
    };
    let Some(g_flags_270) = layout::G_FLAGS_270.read(g_ptr) else { return 0 };
    if queue_idx != 3 && ((g_flags_270 & 1) == 0 || (flags & 1) != 0 || !matches!(queue_idx, 1 | 2 | 4 | 5)) {
        return 0;
    }

    let q_byte = u64::from(queue_idx & 0xff);
    let Some(mgr) = layout::G_MGR.read_ptr(g_ptr) else { return 0 };
    let Some(queue_names) = locs.data("compute.queueNames") else { return 0 };
    let Some(queue_name_ptr) = mem::read::<u64>(queue_names, q_byte * 8) else { return 0 };
    let Some(per_frame) = layout::MGR_PER_FRAME.read(mgr) else { return 0 };
    let Some(entry_cap) = layout::MGR_ENTRY_CAP.read(mgr) else { return 0 };
    let Some(entries) = layout::MGR_ENTRIES.read_ptr(mgr) else { return 0 };
    let Some(mgr_e9) = layout::MGR_FLAGS_E9.read(mgr) else { return 0 };
    let Some(g_flags_272) = layout::G_FLAGS_272.read(g_ptr) else { return 0 };
    let Some(g_overlap_default) = layout::G_OVERLAP_DEFAULT.read(g_ptr) else { return 0 };

    let cb = dst_dl.wrapping_add(layout::DL_CB_EMBEDDED_OFFSET);
    if mem::at(dst_dl, 0, layout::DL_CB_EMBEDDED_OFFSET + layout::DL_CB_EMBEDDED_SIZE).is_none()
        || mem::at(src_dl, 0, layout::DL_STATE.offset() + 1).is_none()
        || mem::at(g_ptr, layout::G_LIVE_CB_COUNT.offset(), 4).is_none()
        || mem::at(g_ptr.wrapping_add(q_byte * layout::QUEUE_STRIDE), layout::QUEUE_SEQ_OFF, 4).is_none()
        || mem::at(mgr, layout::MGR_SEQ.offset(), 4).is_none()
    {
        return 0;
    }

    // Validate chunk & sub-entries before allocating an engine list.
    let Some(frame_idx_check) = layout::MGR_FRAME_IDX.read(mgr) else { return 0 };
    let Some(ctrl_sub_idx_check) = layout::MGR_CTRL_SUB_IDX.read(mgr) else { return 0 };
    let Some((_, chunk_check, cmd_sub_check, ctrl_sub_check)) =
        pick_chunk_and_subs(mgr, dst_dl, frame_idx_check, ctrl_sub_idx_check)
    else {
        return 0;
    };
    if layout::CHUNK_CMD_TOTAL.read(chunk_check).is_none()
        || layout::CHUNK_CTRL_TOTAL.read(chunk_check).is_none()
        || layout::CMD_SUB_CURSOR.read(cmd_sub_check).is_none()
        || layout::CTRL_SUB_CURSOR.read(ctrl_sub_check).is_none()
    {
        return 0;
    }

    let abandoned = objects::discard_abandoned_on_thread(b);
    if abandoned > 0 && objects::claim_discard_log_once() {
        host_sys::log::warn(&format!("engine: compute: {abandoned} lists begun and not submitted"));
    }

    let list_id = b.list_begin(&MkwVkEngListDesc { census_site: layout::BEGIN_CENSUS_SITE, secondary: 0, reserved: 0 });
    if list_id == ListId(0) {
        return 0;
    }

    let _ = layout::DL_QUEUE.write(dst_dl, queue_idx as u8);
    if let Some(src_entry) = layout::DL_ENTRY_178.read_ptr(src_dl)
        && let Some(k) = layout::ENTRY_SORT_KEY.read(src_entry)
    {
        sort_key = k;
    }
    let _ = fetch_add_u32(g_ptr.wrapping_add(q_byte * layout::QUEUE_STRIDE + layout::QUEUE_SEQ_OFF), 1);
    let Some(mgr_seq) = fetch_add_u32(mgr.wrapping_add(layout::MGR_SEQ.offset()), 1) else {
        b.list_discard(list_id);
        return 0;
    };
    let mut slot_idx = mgr_seq.wrapping_add(u32::from(per_frame).wrapping_mul(u32::from(frame_idx_check)));
    if entry_cap <= slot_idx {
        slot_idx = 0;
    }
    let dl_entry = entries.wrapping_add(u64::from(slot_idx) * layout::DL_ENTRY_STRIDE);

    let locked_info = with_mgr_lock(g, locs, mgr, |_| {
        let frame_idx = layout::MGR_FRAME_IDX.read(mgr)?;
        let ctrl_sub_idx = layout::MGR_CTRL_SUB_IDX.read(mgr)?;
        let (raw_chunk_idx, chunk, cmd_sub, ctrl_sub) = pick_chunk_and_subs(mgr, dst_dl, frame_idx, ctrl_sub_idx)?;
        let cmd_off = layout::CMD_SUB_CURSOR.read(cmd_sub)?.cast_signed();
        let ctrl_off = layout::CTRL_SUB_CURSOR.read(ctrl_sub)?.cast_signed();
        let _ = layout::CMD_SUB_FREE.write(cmd_sub, 0);
        let _ = layout::CTRL_SUB_FREE.write(ctrl_sub, 0);
        Some((raw_chunk_idx, frame_idx, ctrl_sub_idx, chunk, cmd_sub, ctrl_sub, cmd_off, ctrl_off))
    });
    let Some((raw_chunk_idx, frame_idx, ctrl_sub_idx, chunk, cmd_sub, ctrl_sub, cmd_off, ctrl_off)) = locked_info else {
        b.list_discard(list_id);
        return 0;
    };

    let _ = layout::ENTRY_CHUNK_IDX.write(dl_entry, raw_chunk_idx);
    let _ = layout::ENTRY_FRAME_IDX.write(dl_entry, frame_idx);
    let _ = layout::ENTRY_CTRL_SUB_IDX.write(dl_entry, ctrl_sub_idx);

    let chunk_cmd_total = layout::CHUNK_CMD_TOTAL.read(chunk).unwrap_or(0);
    let (cmd_gpu, cmd_pool_off, cmd_pool, cmd_cpu) = if chunk_cmd_total == 0 {
        (0, 0, 0, 0)
    } else {
        (
            layout::CMD_SUB_GPU.read(cmd_sub).unwrap_or(0).wrapping_add(i64::from(cmd_off).cast_unsigned()),
            layout::CMD_SUB_POOL_OFF.read(cmd_sub).unwrap_or(0),
            layout::CMD_SUB_POOL.read(cmd_sub).unwrap_or(0),
            layout::CMD_SUB_CPU.read(cmd_sub).unwrap_or(0),
        )
    };
    let cmd_rem = chunk_cmd_total.wrapping_sub(cmd_off.cast_unsigned()).min(layout::MAX_CMD_CAP);
    let _ = layout::ENTRY_CMD_GPU.write(dl_entry, cmd_gpu);
    let _ = layout::ENTRY_CMD_POOL_OFF.write(dl_entry, cmd_pool_off);
    let _ = layout::ENTRY_CMD_POOL.write(dl_entry, cmd_pool);
    let _ = layout::ENTRY_CMD_CPU.write(dl_entry, cmd_cpu);
    let _ = layout::ENTRY_CMD_CAP.write(dl_entry, if cmd_pool != 0 { cmd_rem } else { 0 });
    let _ = layout::ENTRY_CMD_USED.write(dl_entry, 0);

    let mut flags58 = layout::ENTRY_FLAGS.read(dl_entry).unwrap_or(0) & 0xfc;
    if layout::ENTRY_CTRL_USED.read(dl_entry).unwrap_or(0) != 0 {
        flags58 = flags58.wrapping_add(1);
    }
    let ctrl_base = layout::CTRL_SUB_BASE.read(ctrl_sub).unwrap_or(0);
    let chunk_ctrl_total = layout::CHUNK_CTRL_TOTAL.read(chunk).unwrap_or(0);
    if ctrl_base != 0 && chunk_ctrl_total != ctrl_off.cast_unsigned() {
        flags58 |= 8;
        let _ = layout::ENTRY_CTRL_ADDR.write(dl_entry, ctrl_base.wrapping_add(i64::from(ctrl_off).cast_unsigned()));
        let _ = layout::ENTRY_CTRL_CAP.write(dl_entry, chunk_ctrl_total.wrapping_sub(ctrl_off.cast_unsigned()));
        let _ = layout::ENTRY_CTRL_USED.write(dl_entry, 0);
    }
    let _ = layout::ENTRY_SORT_KEY.write(dl_entry, sort_key);
    let _ = layout::ENTRY_ZERO_60.write(dl_entry, 0);
    let _ = layout::ENTRY_FLAGS.write(dl_entry, flags58 | 0x10);
    let _ = layout::ENTRY_QUEUE_NAME.write(dl_entry, queue_name_ptr);

    assign_counters(mgr, dl_entry);

    if let Some(prev) = layout::DL_ENTRY_170.read_ptr(dst_dl) {
        let _ = layout::ENTRY_OWNER_DL.write(prev, 0);
    }
    let _ = layout::ENTRY_OWNER_DL.write(dl_entry, dst_dl);
    let _ = layout::DL_ENTRY_170.write(dst_dl, dl_entry);
    let _ = layout::DL_ENTRY_178.write(dst_dl, dl_entry);
    let _ = layout::DL_SLOT.write(dst_dl, 0xffff);
    let _ = layout::ENTRY_CMD_USED.write(dl_entry, 0);
    let prev_ctrl_used = layout::ENTRY_CTRL_USED.read(dl_entry).unwrap_or(0);
    let _ = layout::ENTRY_CTRL_USED.write(dl_entry, 0);
    let mut b58 = layout::ENTRY_FLAGS.read(dl_entry).unwrap_or(0) & 0xfc;
    if prev_ctrl_used != 0 {
        b58 = b58.wrapping_add(1);
    }
    let _ = layout::ENTRY_FLAGS.write(dl_entry, b58);

    // Initialize the embedded `nvn_cmd` bytes `0x00..0xA0` cleanly (preventing stale stack `ctl`/slot state)
    // and mark the disjoint engine header at `objects::HEADER_OFFSET` (`0xA0..0xB0`).
    for off in (0..objects::HEADER_OFFSET).step_by(8) {
        let _ = mem::write(cb, off, 0u64);
    }
    let _ = layout::CB_INLINE_CUR.write(cb, u64::MAX);
    let _ = layout::CB_INLINE_END.write(cb, 0);

    let _ = layout::DL_CB.write(dst_dl, cb);
    let _ = fetch_add_u32(g_ptr.wrapping_add(layout::G_LIVE_CB_COUNT.offset()), 1);
    let _ = layout::CB_GUEST_FLAG.write(cb, 1);
    let _ = layout::ENTRY_FLAGS.write(dl_entry, b58 | 4);

    if (mgr_e9 & 1) == 0 {
        let mode = if queue_idx.wrapping_sub(4) < 0xffff_fffd { 2 } else { 1 };
        let _ = layout::DL_REC_MODE.write(dst_dl, mode);
    }
    if (mgr_e9 >> 2 & 1) == 0 {
        report_entry_counter(b, list_id, 0x10, layout::ENTRY_COUNTER_0, dl_entry);
        report_entry_counter(b, list_id, 0, layout::ENTRY_COUNTER_1, dl_entry);
    }

    let final_sort_key = if sort_key == -1 { mgr_seq.cast_signed() } else { sort_key };
    let _ = layout::ENTRY_SORT_KEY.write(dl_entry, final_sort_key);
    let _ = layout::DL_SLOT.write(dst_dl, mgr_seq as u16);

    let mut overlap = if (flags >> 1 & 1) != 0 {
        false
    } else if (flags >> 2 & 1) != 0 {
        true
    } else {
        g_overlap_default != 0
    };
    if (g_flags_272 & 0x40) != 0 {
        overlap = true;
    }
    if (g_flags_272 & 0x20) != 0 {
        overlap = false;
    }
    let src_187 = layout::DL_STATE.read(src_dl).unwrap_or(0);
    if overlap == (g_overlap_default != 0) && (g_flags_270 >> 3 & 1) == 0 {
        if (g_flags_270 >> 2 & 1) != 0 && (src_187 >> 2 & 1) != 0 {
            let _ = layout::DL_STATE.write(src_dl, src_187 & 0xfb);
        }
    } else {
        let _ = layout::DL_STATE.write(src_dl, src_187 | 4);
    }

    let dst_187 = layout::DL_STATE.read(dst_dl).unwrap_or(0);
    let _ = layout::DL_STATE.write(dst_dl, dst_187 | 2);

    objects::mark_list(g, cb, list_id);
    1
}

struct FinishArgs {
    g_ptr: u64,
    dl: u64,
    mgr: u64,
    dl_entry: u64,
    queue_idx: u32,
    immediate: bool,
    update_dl_fields: bool,
}

fn finish_list(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations, args: FinishArgs) -> i32 {
    let FinishArgs { g_ptr, dl, mgr, dl_entry, queue_idx, immediate, update_dl_fields } = args;
    let Some(owner_dl) = layout::ENTRY_OWNER_DL.read_ptr(dl_entry) else { return 0 };
    let Some(end_cb) = layout::DL_CB.read_ptr(owner_dl) else { return 0 };
    let Some(list_id) = objects::list_of(g, end_cb) else { return 0 };

    let Some(mgr_e9) = layout::MGR_FLAGS_E9.read(mgr) else { return 0 };
    let Some(num_chunks) = layout::MGR_CHUNK_COUNT.read(mgr) else { return 0 };
    let Some(chunks) = layout::MGR_CHUNKS.read_ptr(mgr) else { return 0 };
    let Some(cmd_cap) = layout::ENTRY_CMD_CAP.read(dl_entry) else { return 0 };
    let Some(ctrl_cap) = layout::ENTRY_CTRL_CAP.read(dl_entry) else { return 0 };
    let Some(c_idx_raw) = layout::ENTRY_CHUNK_IDX.read(dl_entry) else { return 0 };
    let Some(s_idx_raw) = layout::ENTRY_FRAME_IDX.read(dl_entry) else { return 0 };
    let Some(t_idx_raw) = layout::ENTRY_CTRL_SUB_IDX.read(dl_entry) else { return 0 };

    let c_idx = if u32::from(c_idx_raw) < num_chunks { u64::from(c_idx_raw) } else { 0 };
    let chunk = chunks.wrapping_add(c_idx * layout::CHUNK_STRIDE);
    let Some(cmd_cnt) = layout::CHUNK_CMD_COUNT.read(chunk) else { return 0 };
    let Some(cmd_arr) = layout::CHUNK_CMD_ARR.read_ptr(chunk) else { return 0 };
    let Some(ctrl_cnt) = layout::CHUNK_CTRL_COUNT.read(chunk) else { return 0 };
    let Some(ctrl_arr) = layout::CHUNK_CTRL_ARR.read_ptr(chunk) else { return 0 };
    let s_idx = if u32::from(s_idx_raw) < cmd_cnt { u64::from(s_idx_raw) } else { 0 };
    let t_idx = if u32::from(t_idx_raw) < ctrl_cnt { u64::from(t_idx_raw) } else { 0 };
    let cmd_sub = cmd_arr.wrapping_add(s_idx * layout::CMD_SUB_STRIDE);
    let ctrl_sub = ctrl_arr.wrapping_add(t_idx * layout::CTRL_SUB_STRIDE);

    if (mgr_e9 >> 2 & 1) == 0 {
        report_entry_counter(b, list_id, 0, layout::ENTRY_COUNTER_2, dl_entry);
    }

    if let Some(pending) = layout::DL_PENDING_168.read(owner_dl)
        && (pending & 3) != 0
    {
        let _ = layout::DL_PENDING_168.write(owner_dl, pending & 0xfd);
        if let Some(f9) = layout::DL_FLAGS_9.read(owner_dl) {
            let _ = layout::DL_FLAGS_9.write(owner_dl, (f9 & 0xfd) | ((pending & 1) << 1));
        }
    }

    let cmd_used = layout::USED.cmd_bytes.min(cmd_cap);
    let ctrl_used = layout::USED.ctrl_bytes.min(ctrl_cap);
    let valid = cmd_used != 0 || ctrl_used != 0;

    let _ = layout::ENTRY_CTRL_USED.write(dl_entry, ctrl_used);
    let _ = layout::ENTRY_CMD_USED.write(dl_entry, cmd_used);
    let b58 = (layout::ENTRY_FLAGS.read(dl_entry).unwrap_or(0) & 0xfe) | u8::from(valid);
    let _ = layout::ENTRY_FLAGS.write(dl_entry, b58);
    let _ = fetch_sub_u32(g_ptr.wrapping_add(layout::G_LIVE_CB_COUNT.offset()), 1);
    let _ = layout::ENTRY_FLAGS.write(dl_entry, (b58 & 0xfb) | 2);

    with_mgr_lock(g, locs, mgr, |_| {
        let cmd_cur = layout::CMD_SUB_CURSOR.read(cmd_sub).unwrap_or(0);
        let cmd_total = layout::CHUNK_CMD_TOTAL.read(chunk).unwrap_or(0);
        let next_cmd = cmd_cur.wrapping_add(cmd_used).wrapping_add(3) & !3;
        let _ = layout::CMD_SUB_CURSOR.write(cmd_sub, next_cmd);
        let _ = layout::CMD_SUB_FREE.write(cmd_sub, cmd_total.wrapping_sub(next_cmd));

        let ctrl_cur = layout::CTRL_SUB_CURSOR.read(ctrl_sub).unwrap_or(0);
        let ctrl_total = layout::CHUNK_CTRL_TOTAL.read(chunk).unwrap_or(0);
        let next_ctrl = ctrl_cur.wrapping_add(ctrl_used).wrapping_add(7) & !7;
        let _ = layout::CTRL_SUB_CURSOR.write(ctrl_sub, next_ctrl);
        let _ = layout::CTRL_SUB_FREE.write(ctrl_sub, ctrl_total.wrapping_sub(next_ctrl));
    });

    if let Some(p170) = layout::DL_ENTRY_170.read_ptr(dl) {
        let _ = layout::ENTRY_OWNER_DL.write(p170, 0);
    }
    let primary_cb = locs
        .data("compute.framework")
        .and_then(|slot| mem::read_ptr(slot, 0))
        .and_then(|fw| layout::FRAMEWORK_PRIMARY_CB.read(fw))
        .unwrap_or(0);
    let _ = layout::DL_ENTRY_170.write(dl, 0);
    let _ = layout::DL_ENTRY_178.write(dl, 0);
    let _ = layout::DL_CB.write(dl, primary_cb);
    let _ = layout::DL_SLOT.write(dl, 0xffff);

    if layout::CB_SLOT.read(end_cb).unwrap_or(0) != 0 {
        record_fallback("compute.nvn_leak");
    }
    objects::clear_list(g, end_cb);

    if !valid && !immediate {
        b.list_discard(list_id);
        let _ = layout::ENTRY_HANDLE.write(dl_entry, 0);
    } else if immediate {
        let mut submitted_fence: u64 = 0;
        if valid {
            let _ = layout::ENTRY_HANDLE.write(dl_entry, list_id.0);
            let q_slot = g_ptr.wrapping_add(u64::from(queue_idx) * layout::QUEUE_STRIDE);
            let queue_obj = mem::read_ptr(q_slot, layout::QUEUE_OBJECT_OFF);
            let q_flags = mem::read::<u16>(q_slot, layout::QUEUE_FLAGS_OFF).unwrap_or(0);
            if let Some(q_obj) = queue_obj
                && (q_flags >> 10 & 1) != 0
            {
                b.list_end(list_id);
                let q_mutex = mem::read_ptr(q_slot, layout::QUEUE_MUTEX_OFF).unwrap_or(0);
                submitted_fence = with_guest_mutex(g, locs, q_mutex, |_| b.list_submit(list_id, q_obj));
                LISTS_SUBMITTED.fetch_add(1, Ordering::Relaxed);
            } else {
                b.list_discard(list_id);
            }
        } else {
            b.list_discard(list_id);
            let _ = layout::ENTRY_HANDLE.write(dl_entry, 0);
        }
        let g_272 = layout::G_FLAGS_272.read(g_ptr).unwrap_or(0);
        if (g_272 >> 9 & 1) == 0 {
            let sync_q = layout::DL_QUEUE.read(dl).map(u64::from).unwrap_or_else(|| u64::from(queue_idx));
            let sync_q_slot = g_ptr.wrapping_add(sync_q * layout::QUEUE_STRIDE);
            let sync_q_obj = mem::read_ptr(sync_q_slot, layout::QUEUE_OBJECT_OFF);
            let sync_q_flags = mem::read::<u16>(sync_q_slot, layout::QUEUE_FLAGS_OFF).unwrap_or(0);
            if sync_q_obj.is_some() && (sync_q_flags >> 11 & 1) != 0 {
                let sync_addr = g_ptr.wrapping_add(sync_q * layout::G_SYNC_STRIDE + layout::G_SYNC_BASE);
                let _ = mem::write(sync_addr, layout::NVN_SYNC_FENCED_OFF, 1u32);
                if submitted_fence != 0 {
                    let _ = mem::write(sync_addr, layout::NVN_SYNC_FENCE_OFF, submitted_fence);
                }
                if (g_272 >> 13 & 1) != 0 {
                    let wait_fence = if submitted_fence != 0 {
                        submitted_fence
                    } else {
                        mem::read::<u64>(sync_addr, layout::NVN_SYNC_FENCE_OFF).unwrap_or(0)
                    };
                    if wait_fence != 0 {
                        let _ = b.wait(wait_fence, u64::MAX);
                    }
                }
            }
        }
    } else {
        b.list_end(list_id);
        let handle = objects::defer_list(list_id);
        let _ = layout::ENTRY_HANDLE.write(dl_entry, handle);
        let frame_slot = layout::G_FRAME_SLOT.read(g_ptr).unwrap_or(0);
        let dq = g_ptr
            .wrapping_add(u64::from(queue_idx) * layout::QUEUE_STRIDE)
            .wrapping_add(u64::from(frame_slot) * layout::QUEUE_DEFERRED_SLOT_STRIDE);
        if let Some(idx) = fetch_add_u32(dq.wrapping_add(layout::QUEUE_DEF_COUNT_OFF), 1)
            && let Some(cap) = mem::read::<i32>(dq, layout::QUEUE_DEF_CAP_OFF)
            && idx.cast_signed() < cap
            && let Some(arr) = mem::read_ptr(dq, layout::QUEUE_DEF_ARR_OFF)
        {
            let _ = mem::write(arr, u64::from(idx) * 8, dl_entry);
        }
    }

    if update_dl_fields {
        let dl_187 = layout::DL_STATE.read(dl).unwrap_or(0);
        if immediate {
            let _ = layout::DL_STATE.write(dl, dl_187 | 8);
        } else {
            let _ = layout::DL_QUEUE.write(dl, 0);
            let _ = layout::DL_STATE.write(dl, dl_187 & 0xfd);
        }
    }

    1
}

/// `compute.end` (`0x806668b0`, `at = "body"`): ends an engine-backed CB, writes R7 `USED` sizes and updates ring
/// cursors, submits immediately on queues `3`/`5` or defers via `objects::defer_list` on queues `1`/`2`/`4`.
pub fn on_end(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = END_PORT.backend() else { return 0 };
    let Some(locs) = crate::locations() else { return 0 };
    end(cx.guest(), b, locs)
}

/// Inner implementation of `compute.end` (`0x806668b0`).
pub fn end(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let dl = g.x(layout::END_DL_REG);
    let Some(queue_idx) = layout::DL_QUEUE.read(dl) else { return 0 };
    if layout::DL_ENTRY_178.read_ptr(dl).is_none() {
        return 0;
    }
    let Some(g_ptr) = locs.data("compute.renderer").and_then(|slot| mem::read_ptr(slot, 0)) else {
        return 0;
    };
    let Some(mgr) = layout::G_MGR.read_ptr(g_ptr) else { return 0 };
    let Some(slot_off) = layout::DL_SLOT.read(dl) else {
        if layout::DL_CB.read_ptr(dl).is_some_and(|cb| objects::list_of(g, cb).is_some()) {
            record_fallback("compute.end");
        }
        return 0;
    };
    let Some(dl_entry) = dl_entry_from_slot(mgr, i32::from(slot_off.cast_signed())) else {
        if layout::DL_CB.read_ptr(dl).is_some_and(|cb| objects::list_of(g, cb).is_some()) {
            record_fallback("compute.end");
        }
        return 0;
    };
    let immediate = queue_idx == 3 || queue_idx == 5;
    let out = finish_list(g, b, locs, FinishArgs {
        g_ptr,
        dl,
        mgr,
        dl_entry,
        queue_idx: u32::from(queue_idx),
        immediate,
        update_dl_fields: true,
    });
    if out == 0 && layout::DL_CB.read_ptr(dl).is_some_and(|cb| objects::list_of(g, cb).is_some()) {
        record_fallback("compute.end");
    }
    out
}

/// `compute.endDeferred` (`0x8007de00`, `at = "entry"`, `can_return = true`): ends an engine-backed CB reached via
/// `FUN_8007dcb0` (Sites 32, 35, 38) while leaving non-engine graphics DLs lifted (`0`).
pub fn on_end_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = END_DEFERRED_PORT.backend() else { return 0 };
    let Some(locs) = crate::locations() else { return 0 };
    end_deferred(cx.guest(), b, locs)
}

/// Inner implementation of `compute.endDeferred` (`0x8007de00`).
pub fn end_deferred(g: &mut GuestCtx<'_>, b: &dyn Backend, locs: &dyn Locations) -> i32 {
    let g_28 = g.x(layout::END_DEF_G28_REG);
    let dl = g.x(layout::END_DEF_DL_REG);
    let queue_idx = g.w(layout::END_DEF_QUEUE_REG);
    let slot_off = g.w(layout::END_DEF_SLOT_REG).cast_signed();
    let immediate = (g.w(layout::END_DEF_IMMEDIATE_REG) & 1) != 0;

    let Some(g_ptr) = g_28.checked_sub(layout::G_SUB_OFFSET) else { return 0 };
    let Some(mgr) = layout::G_MGR.read_ptr(g_ptr) else { return 0 };
    let Some(dl_entry) = dl_entry_from_slot(mgr, slot_off) else { return 0 };
    let out = finish_list(g, b, locs, FinishArgs {
        g_ptr,
        dl,
        mgr,
        dl_entry,
        queue_idx,
        immediate,
        update_dl_fields: false,
    });
    if out == 0 && layout::DL_CB.read_ptr(dl).is_some_and(|cb| objects::list_of(g, cb).is_some()) {
        record_fallback("compute.endDeferred");
    }
    out
}

fn submit_nvn_run(g: &mut GuestCtx<'_>, submit_fn: u64, queue_object: u64, ptr: u64, count: u64) {
    if count == 0 || submit_fn == 0 {
        return;
    }
    let f = GameFn(submit_fn);
    if f.exists() {
        let _ = g.call(f, &[queue_object, count, ptr]);
    }
}

/// `compute.submitDeferred` (`0x805282f0` -> `0x805282f4`, `at = "jump"`): if the batch `x2[0..w1]` contains any
/// `DEFERRED_HANDLE_TAG` handle, submits NVN runs and engine lists in order and jumps over `blr x8`; otherwise `0`.
pub fn on_submit_deferred(cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = SUBMIT_DEFERRED_PORT.backend() else { return 0 };
    submit_deferred(cx.guest(), b)
}

/// Inner implementation of `compute.submitDeferred` (`0x805282f0`).
pub fn submit_deferred(g: &mut GuestCtx<'_>, b: &dyn Backend) -> i32 {
    let queue_object = g.x(layout::SUBMIT_QUEUE_REG);
    let count = g.w(layout::SUBMIT_COUNT_REG).cast_signed();
    let handles_ptr = g.x(layout::SUBMIT_HANDLES_REG);
    let submit_fn = g.x(layout::SUBMIT_FN_REG);
    if count <= 0 || queue_object == 0 {
        return 0;
    }
    let n = count as usize;
    let mut handles = Vec::with_capacity(n);
    for i in 0..n {
        let Some(h) = mem::read::<u64>(handles_ptr, (i as u64) * 8) else {
            return 0;
        };
        handles.push(h);
    }
    if !handles.iter().any(|&h| objects::is_deferred_handle(h)) {
        return 0;
    }

    let mut nvn_start = 0usize;
    for (i, &h) in handles.iter().enumerate() {
        if objects::is_deferred_handle(h) {
            if nvn_start < i {
                submit_nvn_run(
                    g,
                    submit_fn,
                    queue_object,
                    handles_ptr.wrapping_add((nvn_start as u64) * 8),
                    (i - nvn_start) as u64,
                );
            }
            if let Some(list_id) = objects::take_deferred_list(h) {
                let _ = b.list_submit(list_id, queue_object);
                LISTS_SUBMITTED.fetch_add(1, Ordering::Relaxed);
            } else {
                record_fallback("compute.submitDeferred");
            }
            nvn_start = i + 1;
        }
    }
    if nvn_start < handles.len() {
        submit_nvn_run(
            g,
            submit_fn,
            queue_object,
            handles_ptr.wrapping_add((nvn_start as u64) * 8),
            (handles.len() - nvn_start) as u64,
        );
    }
    1
}

/// Discards any engine lists begun and not submitted by frame end, clearing their CB headers and logging once.
pub fn frame_end_discard(b: &dyn Backend) {
    let n = objects::discard_unsubmitted(b);
    if n > 0 && objects::claim_discard_log_once() {
        host_sys::log::warn(&format!("engine: compute: {n} lists begun and not submitted"));
    }
}
