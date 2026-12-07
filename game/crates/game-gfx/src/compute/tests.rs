//! Unit tests for `crate::compute::life` and `crate::objects` over `Trace` and `host_sys::fake`.

use std::sync::Mutex;

use guest::GuestCtx;
use host_sys::call::CallResult;
use host_sys::fake;

use super::life;
use crate::Locations;
use crate::engine::ListId;
use crate::layout::compute as layout;
use crate::mem;
use crate::objects::{self, DEFERRED_HANDLE_TAG, LIST_MAGIC};
use crate::trace::{Call, Trace};

const BASE: u64 = 0x8800_0000;
const RENDERER_SLOT: u64 = BASE;
const FRAMEWORK_SLOT: u64 = BASE + 0x0008;
const QUEUE_NAMES: u64 = BASE + 0x0100;
const G: u64 = BASE + 0x1000;
const FRAMEWORK: u64 = BASE + 0x2000;
const PRIMARY_CB: u64 = BASE + 0x2200;
const MGR: u64 = BASE + 0x3000;
const CHUNKS: u64 = BASE + 0x3400;
const CMD_SUB: u64 = BASE + 0x3600;
const CTRL_SUB: u64 = BASE + 0x3800;
const ENTRIES: u64 = BASE + 0x4000;
const SRC_DL: u64 = BASE + 0x5000;
const DST_DL: u64 = BASE + 0x6000;
const HANDLES_BUF: u64 = BASE + 0x7000;
const DEF_ARRS: u64 = BASE + 0x8000;

const QUEUE_OBJ_BASE: u64 = 0x10_1000_0000;
const SUBMIT_FN: u64 = 0x8000_9000;

const CMD_TOTAL: u32 = 0x1_0000;
const CTRL_TOTAL: u32 = 0x1000;
const INITIAL_CMD_CURSOR: u32 = 0x80;
const INITIAL_CTRL_CURSOR: u32 = 0x40;

struct TestLocations;
impl Locations for TestLocations {
    fn func(&self, _name: &str) -> Option<u64> {
        None
    }

    fn data(&self, name: &str) -> Option<u64> {
        match name {
            "compute.renderer" => Some(RENDERER_SLOT),
            "compute.framework" => Some(FRAMEWORK_SLOT),
            "compute.queueNames" => Some(QUEUE_NAMES),
            _ => None,
        }
    }
}

fn queue_obj(q: u32) -> u64 {
    QUEUE_OBJ_BASE + u64::from(q) * 0x1000
}

fn queue_name_ptr(q: u32) -> u64 {
    0x83d0_0000 + u64::from(q) * 0x20
}

fn def_arr(q: u32) -> u64 {
    DEF_ARRS + u64::from(q) * 0x100
}

fn setup_world() -> (std::sync::MutexGuard<'static, ()>, Trace) {
    let guard = objects::test_lock();
    fake::reset();
    objects::reset_for_test();
    fake::map(BASE, 0x1_0000);

    assert!(mem::write(RENDERER_SLOT, 0, G));
    assert!(mem::write(FRAMEWORK_SLOT, 0, FRAMEWORK));
    assert!(mem::write(FRAMEWORK, layout::FRAMEWORK_PRIMARY_CB.offset(), PRIMARY_CB));

    for q in 0..8u32 {
        assert!(mem::write(QUEUE_NAMES, u64::from(q) * 8, queue_name_ptr(q)));
        let q_base = G + u64::from(q) * layout::QUEUE_STRIDE;
        assert!(mem::write(q_base, layout::QUEUE_OBJECT_OFF, queue_obj(q)));
        assert!(mem::write(q_base, layout::QUEUE_FLAGS_OFF, (1u16 << 10) | (1u16 << 11)));
        assert!(mem::write(q_base, layout::QUEUE_DEF_COUNT_OFF, 0u32));
        assert!(mem::write(q_base, layout::QUEUE_DEF_CAP_OFF, 16u32));
        assert!(mem::write(q_base, layout::QUEUE_DEF_ARR_OFF, def_arr(q)));
    }

    assert!(layout::G_FLAGS_270.write(G, 1));
    assert!(layout::G_FLAGS_272.write(G, 0));
    assert!(layout::G_MGR.write(G, MGR));
    assert!(layout::G_FRAME_SLOT.write(G, 0));
    assert!(layout::G_OVERLAP_DEFAULT.write(G, 0));
    assert!(layout::G_LIVE_CB_COUNT.write(G, 0));

    assert!(layout::MGR_SEQ.write(MGR, 0));
    assert!(layout::MGR_CHUNK_COUNT.write(MGR, 1));
    assert!(layout::MGR_CHUNKS.write(MGR, CHUNKS));
    assert!(layout::MGR_ENTRY_CAP.write(MGR, 8));
    assert!(layout::MGR_ENTRIES.write(MGR, ENTRIES));
    assert!(layout::MGR_FRAME_IDX.write(MGR, 0));
    assert!(layout::MGR_CTRL_SUB_IDX.write(MGR, 0));
    assert!(layout::MGR_FLAGS_E8.write(MGR, 1));
    assert!(layout::MGR_FLAGS_E9.write(MGR, 0));
    assert!(layout::MGR_PER_FRAME.write(MGR, 2));
    assert!(layout::MGR_COUNTERS.write(MGR, 0));

    assert!(layout::CHUNK_CMD_COUNT.write(CHUNKS, 1));
    assert!(layout::CHUNK_CMD_ARR.write(CHUNKS, CMD_SUB));
    assert!(layout::CHUNK_CTRL_COUNT.write(CHUNKS, 1));
    assert!(layout::CHUNK_CTRL_ARR.write(CHUNKS, CTRL_SUB));
    assert!(layout::CHUNK_CMD_TOTAL.write(CHUNKS, CMD_TOTAL));
    assert!(layout::CHUNK_CTRL_TOTAL.write(CHUNKS, CTRL_TOTAL));

    assert!(layout::CMD_SUB_GPU.write(CMD_SUB, 0x2_0000_0000));
    assert!(layout::CMD_SUB_POOL_OFF.write(CMD_SUB, 0x100));
    assert!(layout::CMD_SUB_POOL.write(CMD_SUB, 0x8900_0000));
    assert!(layout::CMD_SUB_CPU.write(CMD_SUB, 0x8901_0000));
    assert!(layout::CMD_SUB_CURSOR.write(CMD_SUB, INITIAL_CMD_CURSOR));
    assert!(layout::CMD_SUB_FREE.write(CMD_SUB, CMD_TOTAL - INITIAL_CMD_CURSOR));

    assert!(layout::CTRL_SUB_BASE.write(CTRL_SUB, 0x8902_0000));
    assert!(layout::CTRL_SUB_CURSOR.write(CTRL_SUB, INITIAL_CTRL_CURSOR));
    assert!(layout::CTRL_SUB_FREE.write(CTRL_SUB, CTRL_TOTAL - INITIAL_CTRL_CURSOR));

    assert!(layout::DL_CB.write(SRC_DL, PRIMARY_CB));
    assert!(layout::DL_ENTRY_170.write(SRC_DL, 0));
    assert!(layout::DL_ENTRY_178.write(SRC_DL, 0));
    assert!(layout::DL_STATE.write(SRC_DL, 0));

    (guard, Trace::new())
}

fn call_begin(t: &Trace, dst_dl: u64, src_dl: u64, queue_idx: u32, flags: u32, sort_key: i32) -> i32 {
    let mut raw = guest::Ctx::zeroed();
    raw.x[layout::BEGIN_DST_DL_REG] = dst_dl;
    raw.x[layout::BEGIN_SRC_DL_REG] = src_dl;
    raw.x[layout::BEGIN_QUEUE_REG] = u64::from(queue_idx);
    raw.x[layout::BEGIN_FLAGS_REG] = u64::from(flags);
    raw.x[layout::BEGIN_SORT_KEY_REG] = i64::from(sort_key).cast_unsigned();
    life::begin(&mut GuestCtx::new(&mut raw), t, &TestLocations)
}

fn call_end(t: &Trace, dl: u64) -> i32 {
    let mut raw = guest::Ctx::zeroed();
    raw.x[layout::END_DL_REG] = dl;
    life::end(&mut GuestCtx::new(&mut raw), t, &TestLocations)
}

fn call_end_deferred(t: &Trace, dl: u64, queue_idx: u32, slot_off: u32, immediate: u32) -> i32 {
    let mut raw = guest::Ctx::zeroed();
    raw.x[layout::END_DEF_G28_REG] = G + layout::G_SUB_OFFSET;
    raw.x[layout::END_DEF_DL_REG] = dl;
    raw.x[layout::END_DEF_QUEUE_REG] = u64::from(queue_idx);
    raw.x[layout::END_DEF_SLOT_REG] = u64::from(slot_off);
    raw.x[layout::END_DEF_IMMEDIATE_REG] = u64::from(immediate);
    life::end_deferred(&mut GuestCtx::new(&mut raw), t, &TestLocations)
}

fn call_submit_deferred(t: &Trace, queue_object: u64, handles: &[u64]) -> i32 {
    for (i, &h) in handles.iter().enumerate() {
        assert!(mem::write(HANDLES_BUF, (i as u64) * 8, h));
    }
    let mut raw = guest::Ctx::zeroed();
    raw.x[layout::SUBMIT_QUEUE_REG] = queue_object;
    raw.x[layout::SUBMIT_COUNT_REG] = handles.len() as u64;
    raw.x[layout::SUBMIT_HANDLES_REG] = HANDLES_BUF;
    raw.x[layout::SUBMIT_FN_REG] = SUBMIT_FN;
    life::submit_deferred(&mut GuestCtx::new(&mut raw), t)
}

#[test]
fn begin_marks_and_stores_as_f96() {
    let (_guard, t) = setup_world();
    let res = call_begin(&t, DST_DL, SRC_DL, 1, 0, -1);
    assert_eq!(res, 1);

    let cb = DST_DL + layout::DL_CB_EMBEDDED_OFFSET;
    assert_eq!(layout::DL_CB.read(DST_DL), Some(cb));
    assert_eq!(layout::DL_QUEUE.read(DST_DL), Some(1));
    assert_eq!(layout::DL_REC_MODE.read(DST_DL), Some(1));
    assert_eq!(layout::DL_SLOT.read(DST_DL), Some(0));
    assert_eq!(layout::DL_ENTRY_170.read(DST_DL), Some(ENTRIES));
    assert_eq!(layout::DL_ENTRY_178.read(DST_DL), Some(ENTRIES));
    assert_eq!(layout::DL_STATE.read(DST_DL), Some(2));
    assert_eq!(layout::CB_GUEST_FLAG.read(cb), Some(1));

    assert_eq!(layout::ENTRY_CMD_GPU.read(ENTRIES), Some(0x2_0000_0000 + u64::from(INITIAL_CMD_CURSOR)));
    assert_eq!(layout::ENTRY_CMD_POOL_OFF.read(ENTRIES), Some(0x100));
    assert_eq!(layout::ENTRY_CMD_POOL.read(ENTRIES), Some(0x8900_0000));
    assert_eq!(layout::ENTRY_CMD_CPU.read(ENTRIES), Some(0x8901_0000));
    assert_eq!(layout::ENTRY_CMD_CAP.read(ENTRIES), Some(CMD_TOTAL - INITIAL_CMD_CURSOR));
    assert_eq!(layout::ENTRY_CMD_USED.read(ENTRIES), Some(0));
    assert_eq!(layout::ENTRY_QUEUE_NAME.read(ENTRIES), Some(queue_name_ptr(1)));
    assert_eq!(layout::ENTRY_OWNER_DL.read(ENTRIES), Some(DST_DL));
    assert_eq!(layout::ENTRY_CTRL_ADDR.read(ENTRIES), Some(0x8902_0000 + u64::from(INITIAL_CTRL_CURSOR)));
    assert_eq!(layout::ENTRY_CTRL_CAP.read(ENTRIES), Some(CTRL_TOTAL - INITIAL_CTRL_CURSOR));
    assert_eq!(layout::ENTRY_CTRL_USED.read(ENTRIES), Some(0));
    assert_eq!(layout::ENTRY_FLAGS.read(ENTRIES), Some(0x1c));
    assert_eq!(layout::ENTRY_SORT_KEY.read(ENTRIES), Some(0));
    assert_eq!(layout::ENTRY_CHUNK_IDX.read(ENTRIES), Some(0));
    assert_eq!(layout::ENTRY_FRAME_IDX.read(ENTRIES), Some(0));
    assert_eq!(layout::ENTRY_CTRL_SUB_IDX.read(ENTRIES), Some(0));

    assert_eq!(layout::CMD_SUB_FREE.read(CMD_SUB), Some(0));
    assert_eq!(layout::CTRL_SUB_FREE.read(CTRL_SUB), Some(0));
    assert_eq!(layout::G_LIVE_CB_COUNT.read(G), Some(1));
    assert_eq!(layout::MGR_SEQ.read(MGR), Some(1));
    assert_eq!(mem::read::<u32>(G + layout::QUEUE_STRIDE, layout::QUEUE_SEQ_OFF), Some(1));

    let mut raw = guest::Ctx::zeroed();
    let gctx = GuestCtx::new(&mut raw);
    let list = objects::list_of(&gctx, cb).expect("CB marked with live engine list");
    assert_eq!(mem::read::<u32>(cb, objects::HEADER_OFFSET), Some(LIST_MAGIC));

    assert!(matches!(
        t.calls().as_slice(),
        [Call::ListBegin { desc, list: l }] if desc.census_site == layout::BEGIN_CENSUS_SITE && *l == list
    ));
}

#[test]
fn end_submits_on_queue_3_and_5_only() {
    let (_guard, t) = setup_world();

    // Immediate queues 3 and 5 submit right inside `end`.
    for q in [3u32, 5u32] {
        assert_eq!(call_begin(&t, DST_DL, SRC_DL, q, 0, -1), 1);
        let cb = layout::DL_CB.read(DST_DL).unwrap();
        let list = objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb).unwrap();

        assert!(layout::G_FLAGS_272.write(G, 1 << 13));
        assert_eq!(call_end(&t, DST_DL), 1);
        assert_eq!(layout::DL_STATE.read(DST_DL).unwrap() & 8, 8);
        assert_eq!(layout::DL_CB.read(DST_DL), Some(PRIMARY_CB));
        assert_eq!(layout::DL_ENTRY_178.read(DST_DL), Some(0));
        assert_eq!(objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb), None);

        let calls = t.calls();
        assert!(calls.contains(&Call::ListEnd(list)));
        assert!(calls.contains(&Call::ListSubmit { list, queue_object: queue_obj(q) }));
        assert!(calls.iter().any(|c| matches!(c, Call::Wait { .. })));
    }

    // Deferred queues 1, 2, 4 do NOT submit in `end`; instead they store a tagged handle in dl_entry+0x50
    // and submit in order when `submit_deferred` runs.
    drop(_guard);
    let (_guard, t2) = setup_world();
    let mut deferred_lists = Vec::new();
    let mut deferred_handles = Vec::new();
    for q in [1u32, 2u32, 4u32] {
        assert_eq!(call_begin(&t2, DST_DL, SRC_DL, q, 0, -1), 1);
        let dl_entry = layout::DL_ENTRY_178.read(DST_DL).unwrap();
        let cb = layout::DL_CB.read(DST_DL).unwrap();
        let list = objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb).unwrap();

        assert_eq!(call_end(&t2, DST_DL), 1);
        let handle = layout::ENTRY_HANDLE.read(dl_entry).unwrap();
        assert!(objects::is_deferred_handle(handle));
        assert_eq!(handle & !0xFFFF_FFFF_FFFFu64, DEFERRED_HANDLE_TAG);
        assert_eq!(layout::DL_QUEUE.read(DST_DL), Some(0));

        let q_base = G + u64::from(q) * layout::QUEUE_STRIDE;
        assert_eq!(mem::read::<u32>(q_base, layout::QUEUE_DEF_COUNT_OFF), Some(1));
        assert_eq!(mem::read::<u64>(def_arr(q), 0), Some(dl_entry));

        assert!(!t2.calls().iter().any(|c| matches!(c, Call::ListSubmit { list: l, .. } if *l == list)));
        deferred_lists.push((q, list));
        deferred_handles.push((q, handle));
    }

    // Interleaved NVN handles + engine handles preserve exact submission order.
    static NVN_LOG: Mutex<Vec<(u64, u32, Vec<u64>)>> = Mutex::new(Vec::new());
    NVN_LOG.lock().unwrap().clear();
    fake::add_function(SUBMIT_FN, |args| {
        let q = args[0];
        let n = args[1] as u32;
        let ptr = args[2];
        let mut hs = Vec::new();
        for i in 0..n {
            hs.push(mem::read::<u64>(ptr, u64::from(i) * 8).unwrap());
        }
        NVN_LOG.lock().unwrap().push((q, n, hs));
        CallResult::default()
    });

    let nvn_a = 0x0000_7777_0000_0001u64;
    let nvn_b = 0x0000_7777_0000_0002u64;
    let (q1, h1) = deferred_handles[0];
    assert_eq!(call_submit_deferred(&t2, queue_obj(q1), &[nvn_a, h1, nvn_b]), 1);
    assert_eq!(*NVN_LOG.lock().unwrap(), vec![(queue_obj(q1), 1, vec![nvn_a]), (queue_obj(q1), 1, vec![nvn_b])]);

    let (q2, h2) = deferred_handles[1];
    let (q4, h4) = deferred_handles[2];
    assert_eq!(call_submit_deferred(&t2, queue_obj(q2), &[h2]), 1);
    assert_eq!(call_submit_deferred(&t2, queue_obj(q4), &[h4]), 1);

    let submits: Vec<(ListId, u64)> = t2
        .calls()
        .into_iter()
        .filter_map(|c| match c {
            Call::ListSubmit { list, queue_object } => Some((list, queue_object)),
            _ => None,
        })
        .collect();
    assert_eq!(
        submits,
        vec![
            (deferred_lists[0].1, queue_obj(1)),
            (deferred_lists[1].1, queue_obj(2)),
            (deferred_lists[2].1, queue_obj(4)),
        ]
    );
}

#[test]
fn end_deferred_handles_8007de00() {
    let (_guard, t) = setup_world();
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, 77), 1);
    let dl_entry = layout::DL_ENTRY_178.read(DST_DL).unwrap();
    let cb = layout::DL_CB.read(DST_DL).unwrap();
    let list = objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb).unwrap();
    let slot_off = u32::from(layout::DL_SLOT.read(DST_DL).unwrap());

    assert_eq!(call_end_deferred(&t, DST_DL, 1, slot_off, 0), 1);

    let handle = layout::ENTRY_HANDLE.read(dl_entry).unwrap();
    assert!(objects::is_deferred_handle(handle));
    assert_eq!(layout::DL_CB.read(DST_DL), Some(PRIMARY_CB));
    assert_eq!(layout::DL_ENTRY_178.read(DST_DL), Some(0));
    assert_eq!(objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb), None);
    assert!(!t.calls().iter().any(|c| matches!(c, Call::ListSubmit { .. })));

    let q1_base = G + layout::QUEUE_STRIDE;
    assert_eq!(mem::read::<u32>(q1_base, layout::QUEUE_DEF_COUNT_OFF), Some(1));
    assert_eq!(mem::read::<u64>(def_arr(1), 0), Some(dl_entry));

    assert_eq!(call_submit_deferred(&t, queue_obj(1), &[handle]), 1);
    assert!(t.calls().contains(&Call::ListSubmit { list, queue_object: queue_obj(1) }));
}

#[test]
fn begun_not_submitted_is_discarded() {
    let (_guard, t) = setup_world();
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 1);
    let cb = layout::DL_CB.read(DST_DL).unwrap();
    let list = objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb).unwrap();

    life::frame_end_discard(&t);
    assert_eq!(objects::list_of(&GuestCtx::new(&mut guest::Ctx::zeroed()), cb), None);
    assert_eq!(mem::read::<u32>(cb, objects::HEADER_OFFSET), Some(0));
    assert!(t.calls().contains(&Call::ListDiscard(list)));

    let warns: Vec<_> =
        fake::log_lines().into_iter().filter(|(_, msg)| msg == "engine: compute: 1 lists begun and not submitted").collect();
    assert_eq!(warns.len(), 1, "logged once: {:?}", fake::log_lines());

    // Second discard finds nothing and logs nothing more.
    life::frame_end_discard(&t);
    let warns2: Vec<_> =
        fake::log_lines().into_iter().filter(|(_, msg)| msg.contains("lists begun and not submitted")).collect();
    assert_eq!(warns2.len(), 1);
}

#[test]
fn used_sizes_equal_main() {
    let (_guard, t) = setup_world();
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 1);
    let dl_entry = layout::DL_ENTRY_178.read(DST_DL).unwrap();
    assert_eq!(call_end(&t, DST_DL), 1);

    let cmd_used = layout::ENTRY_CMD_USED.read(dl_entry).unwrap();
    let ctrl_used = layout::ENTRY_CTRL_USED.read(dl_entry).unwrap();
    assert_eq!(cmd_used, layout::USED.cmd_bytes);
    assert_eq!(ctrl_used, layout::USED.ctrl_bytes);
    assert!(cmd_used > 0 && ctrl_used > 0);

    let flags = layout::ENTRY_FLAGS.read(dl_entry).unwrap();
    assert_ne!(flags & 1, 0, "valid bit 0 must be set");
    assert_ne!(flags & 2, 0, "ended bit 1 must be set");
    assert_eq!(flags & 4, 0, "recording bit 2 must be cleared");

    let expected_cmd_cursor = (INITIAL_CMD_CURSOR + cmd_used + 3) & !3;
    let expected_ctrl_cursor = (INITIAL_CTRL_CURSOR + ctrl_used + 7) & !7;
    assert_eq!(layout::CMD_SUB_CURSOR.read(CMD_SUB), Some(expected_cmd_cursor));
    assert_eq!(layout::CMD_SUB_FREE.read(CMD_SUB), Some(CMD_TOTAL - expected_cmd_cursor));
    assert_eq!(layout::CTRL_SUB_CURSOR.read(CTRL_SUB), Some(expected_ctrl_cursor));
    assert_eq!(layout::CTRL_SUB_FREE.read(CTRL_SUB), Some(CTRL_TOTAL - expected_ctrl_cursor));
}

#[test]
fn non_engine_cb_left_lifted() {
    let (_guard, t) = setup_world();

    // Graphics/NVN CB in DST_DL -> end, end_deferred, and submit_deferred (NVN-only) all return 0 and call nothing.
    let nvn_cb = DST_DL + layout::DL_CB_EMBEDDED_OFFSET;
    assert!(mem::write(nvn_cb, 0, 0x4244_4d43u32)); // "CMDB"
    assert!(layout::DL_CB.write(DST_DL, nvn_cb));
    assert!(layout::DL_ENTRY_178.write(DST_DL, ENTRIES));
    assert!(layout::ENTRY_OWNER_DL.write(ENTRIES, DST_DL));

    assert_eq!(call_end(&t, DST_DL), 0);
    assert_eq!(call_end_deferred(&t, DST_DL, 0, 0, 0), 0);
    assert_eq!(call_submit_deferred(&t, queue_obj(1), &[0x1234_5678, 0x1234_5679]), 0);

    // Non-compute begin paths (queue 0, flags & 1, g+0x270 bit 0 off, src_dl == 0) stay lifted too.
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 0, 0, -1), 0);
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 1, -1), 0);
    assert_eq!(call_begin(&t, DST_DL, 0, 1, 0, -1), 0);
    assert!(layout::G_FLAGS_270.write(G, 0));
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 0);

    assert!(t.calls().is_empty(), "non-engine/fallback paths must not touch Backend: {:?}", t.calls());
}

#[test]
fn begin_initializes_cb_header_and_detects_nvn_leak() {
    let (_guard, t) = setup_world();
    let cb = DST_DL + layout::DL_CB_EMBEDDED_OFFSET;
    for off in (0..layout::DL_CB_EMBEDDED_SIZE).step_by(8) {
        assert!(mem::write(cb, off, 0xAAAA_AAAA_AAAA_AAAAu64));
    }

    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 1);
    for off in (0..objects::HEADER_OFFSET).step_by(8) {
        let got = mem::read::<u64>(cb, off).unwrap();
        match off {
            0x10 => assert_eq!(got, 1, "cb+0x10 must only have guest_flag=1"),
            0x20 => assert_eq!(got, u64::MAX, "cb+0x20 inline_cur must be !0"),
            _ => assert_eq!(got, 0, "cb+{off:#x} must be zeroed"),
        }
    }
    assert_eq!(mem::read::<u32>(cb, objects::HEADER_OFFSET), Some(LIST_MAGIC));

    // Simulate a native NVN leak overwriting nvn_cmd::slot at cb+0x08.
    let fallbacks_before = life::stats().1;
    assert!(layout::CB_SLOT.write(cb, 7));
    assert_eq!(call_end(&t, DST_DL), 1);
    assert!(life::stats().1 > fallbacks_before, "non-zero nvn_cmd::slot at finish must record fallback");
}

#[test]
fn immediate_submit_updates_nvn_sync_and_entry_handle() {
    let (_guard, t) = setup_world();
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 3, 0, -1), 1);
    let dl_entry = layout::DL_ENTRY_178.read(DST_DL).unwrap();
    let sync_addr = G + 3 * layout::G_SYNC_STRIDE + layout::G_SYNC_BASE;
    assert!(mem::write(sync_addr, layout::NVN_SYNC_FENCED_OFF, 0u32));
    assert!(mem::write(sync_addr, layout::NVN_SYNC_FENCE_OFF, 0u64));

    // Bit 13 off: no b.wait call, yet nvn_sync is still fenced and ENTRY_HANDLE updated.
    assert!(layout::G_FLAGS_272.write(G, 0));
    assert_eq!(call_end(&t, DST_DL), 1);

    assert_eq!(layout::ENTRY_HANDLE.read(dl_entry), Some(1));
    assert_eq!(mem::read::<u32>(sync_addr, layout::NVN_SYNC_FENCED_OFF), Some(1));
    assert_eq!(mem::read::<u64>(sync_addr, layout::NVN_SYNC_FENCE_OFF), Some(1));
    assert!(!t.calls().iter().any(|c| matches!(c, Call::Wait { .. })));
}

#[test]
fn begin_checks_cmd_pool_for_cmd_cap() {
    let (_guard, t) = setup_world();
    assert!(layout::CMD_SUB_CPU.write(CMD_SUB, 0));
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 1);
    let dl_entry = layout::DL_ENTRY_178.read(DST_DL).unwrap();
    assert_eq!(layout::ENTRY_CMD_CAP.read(dl_entry), Some(CMD_TOTAL - INITIAL_CMD_CURSOR));
    assert_eq!(call_end(&t, DST_DL), 1);

    assert!(layout::CMD_SUB_POOL.write(CMD_SUB, 0));
    assert!(layout::CMD_SUB_CPU.write(CMD_SUB, 0x8901_0000));
    assert_eq!(call_begin(&t, DST_DL, SRC_DL, 1, 0, -1), 1);
    let dl_entry2 = layout::DL_ENTRY_178.read(DST_DL).unwrap();
    assert_eq!(layout::ENTRY_CMD_CAP.read(dl_entry2), Some(0));
}
