//! The crate on the stand-in host: which callbacks the switches install, a port's answer before the renderer's table
//! exists and after, the groups' list, and the trace backend's effect against `tests/data/effect_golden.txt`, the
//! encoding's examples that `gpu/vk/draw_tuple.cpp` is held to as well (tests/test_engine_abi.py), byte for byte.
#![allow(unsafe_code)]

use std::collections::BTreeMap;
use std::sync::Mutex;

use game_sites::{Handler, SiteCx, SiteFn, SiteId};
use host_sys::gfx_engine::{
    MKWVK_ENG_IMAGE, MKWVK_ENG_SAMPLER, MKWVK_ENG_STORAGE, MKWVK_ENG_TEXTURE, MKWVK_ENG_UNIFORM, MKWVK_ENGINE_VERSION,
    MkwVkEngEvent, MkwVkEngList, MkwVkEngListDesc, MkwVkEngRange, MkwVkEngine, layout,
};
use host_sys::{Ctx, fake};

use crate::engine::{self, Backend, ListId, Port};
use crate::parts::Parts;
use crate::trace::{self, Args, Blend, Color, Ds, Ms, Poly, StateObject, Target, Targets, Trace};

/// No named location at all.
struct NoLocations;
impl crate::Locations for NoLocations {
    fn func(&self, _name: &str) -> Option<u64> {
        None
    }
}

fn answer_one(_cx: &mut SiteCx<'_, '_>) -> i32 {
    1
}

fn names(v: &[(&'static str, SiteFn)]) -> Vec<&'static str> {
    v.iter().map(|s| s.0).collect()
}

// ---- the switches ----

#[test]
fn callbacks_off_by_default() {
    fake::reset();
    assert!(crate::callbacks(&NoLocations).is_empty(), "RX_VK_ENGINE unset");
    fake::set_switch("RX_VK_ENGINE", "0");
    assert!(crate::callbacks(&NoLocations).is_empty(), "RX_VK_ENGINE=0");
    // (on: the sites of each group RX_VK_ENGINE_PARTS leaves on, in the groups' order)
    fake::set_switch("RX_VK_ENGINE", "1");
    assert_eq!(names(&crate::callbacks(&NoLocations)), names(crate::compute::SITES), "default parts include compute");
    fake::set_switch("RX_VK_ENGINE_PARTS", "compute");
    assert_eq!(names(&crate::callbacks(&NoLocations)), names(crate::compute::SITES), "explicit compute part");
    fake::set_switch("RX_VK_ENGINE_PARTS", "nope");
    assert!(crate::callbacks(&NoLocations).is_empty(), "unknown part installs nothing");
    let groups = ["compute", "mesh"];
    let table: [&[(&'static str, SiteFn)]; 2] =
        [&[("a.one", answer_one), ("a.two", answer_one)], &[("b.one", answer_one)]];
    assert_eq!(names(&crate::sites(Parts::parse_in(None, &groups), &table)), ["a.one", "a.two", "b.one"]);
    assert_eq!(names(&crate::sites(Parts::parse_in(Some("mesh"), &groups), &table)), ["b.one"]);
    assert!(crate::sites(Parts::parse_in(Some("nope"), &groups), &table).is_empty());
}

#[test]
fn parts_parse() {
    fake::reset();
    let groups = ["compute"];
    assert!(Parts::parse_in(None, &groups).on_index(0), "unset: every group");
    assert!(Parts::parse_in(Some(""), &groups).on_index(0), "empty: every group");
    let p = Parts::parse_in(Some("compute,nope"), &groups);
    assert!(p.on_index(0) && !p.on_index(1));
    let p = Parts::parse_in(Some(" nope , nope,"), &groups);
    assert!(!p.on_index(0), "only unknown names: none");
    let unknown = fake::log_lines().iter().filter(|(_, t)| t == "engine: unknown group nope").count();
    assert_eq!(unknown, 2, "once a list it is named in");
    assert!(fake::log_lines().iter().all(|(_, t)| !t.contains("compute")), "{:?}", fake::log_lines());
    // (the shipped list: E1 enables compute)
    assert!(Parts::parse(None).on("compute"));
}

// ---- a port's answer, before the renderer's table exists and after ----

/// What the stand-in table was called with.
static TABLE_CALLS: Mutex<Vec<String>> = Mutex::new(Vec::new());

fn called(s: String) {
    TABLE_CALLS.lock().unwrap_or_else(std::sync::PoisonError::into_inner).push(s);
}

unsafe extern "C" fn t_begin(d: *const MkwVkEngListDesc) -> *mut MkwVkEngList {
    // SAFETY: the backend hands its caller's descriptor.
    let d = unsafe { &*d };
    called(format!("begin {:x} {}", d.census_site, d.secondary));
    core::ptr::without_provenance_mut(0x5000)
}
unsafe extern "C" fn t_end(l: *mut MkwVkEngList) {
    called(format!("end {:x}", l.addr()));
}
unsafe extern "C" fn t_discard(l: *mut MkwVkEngList) {
    called(format!("discard {:x}", l.addr()));
}
unsafe extern "C" fn t_buffers(l: *mut MkwVkEngList, kind: u32, stage: u32, first: u32, n: u32, r: *const MkwVkEngRange) {
    // SAFETY: n ranges at r, the caller's slice.
    let r = unsafe { core::slice::from_raw_parts(r, n as usize) };
    called(format!("buffers {:x} {kind} {stage} {first} {:x?}", l.addr(), r.iter().map(|r| (r.address, r.size)).collect::<Vec<_>>()));
}
unsafe extern "C" fn t_handles(l: *mut MkwVkEngList, kind: u32, stage: u32, first: u32, n: u32, h: *const u64) {
    // SAFETY: n handles at h, the caller's slice.
    let h = unsafe { core::slice::from_raw_parts(h, n as usize) };
    called(format!("handles {:x} {kind} {stage} {first} {h:x?}", l.addr()));
}
unsafe extern "C" fn t_bind_program(l: *mut MkwVkEngList, program_object: u64, stages: u32) {
    called(format!("bind_program {:x} {program_object:x} {stages:x}", l.addr()));
}
unsafe extern "C" fn t_dispatch(l: *mut MkwVkEngList, x: u32, y: u32, z: u32) {
    called(format!("dispatch {:x} {x} {y} {z}", l.addr()));
}
unsafe extern "C" fn t_dispatch_indirect(l: *mut MkwVkEngList, address: u64) {
    called(format!("dispatch_indirect {:x} {address:x}", l.addr()));
}
unsafe extern "C" fn t_barrier(l: *mut MkwVkEngList, flags: u32) {
    called(format!("barrier {:x} {flags:x}", l.addr()));
}
unsafe extern "C" fn t_event_signal(l: *mut MkwVkEngList, e: *const MkwVkEngEvent) {
    // SAFETY: the backend hands its caller's event.
    let e = unsafe { &*e };
    called(format!("event_signal {:x} {:x} {:x} {:x}", l.addr(), e.address, e.value, e.mode));
}
unsafe extern "C" fn t_event_wait(l: *mut MkwVkEngList, e: *const MkwVkEngEvent) {
    // SAFETY: the backend hands its caller's event.
    let e = unsafe { &*e };
    called(format!("event_wait {:x} {:x} {:x} {:x}", l.addr(), e.address, e.value, e.mode));
}
unsafe extern "C" fn t_report_counter(l: *mut MkwVkEngList, kind: u32, address: u64) {
    called(format!("report_counter {:x} {kind:x} {address:x}", l.addr()));
}
unsafe extern "C" fn t_copy_texture(
    l: *mut MkwVkEngList,
    src_object: u64,
    dst_object: u64,
    regions: *const core::ffi::c_void,
    region_bytes: u32,
) {
    // SAFETY: region_bytes bytes at regions, the caller's slice.
    let bytes = unsafe { core::slice::from_raw_parts(regions.cast::<u8>(), region_bytes as usize) };
    called(format!("copy_texture {:x} {src_object:x} {dst_object:x} {bytes:x?}", l.addr()));
}
unsafe extern "C" fn t_list_submit(l: *mut MkwVkEngList, queue_object: u64) -> u64 {
    called(format!("list_submit {:x} {queue_object:x}", l.addr()));
    42
}
unsafe extern "C" fn t_wait(value: u64, timeout_ns: u64) -> core::ffi::c_int {
    called(format!("wait {value} {timeout_ns}"));
    1
}

static TABLE: MkwVkEngine = MkwVkEngine {
    version: MKWVK_ENGINE_VERSION,
    size: layout::SIZE_ENGINE as u32,
    list_begin: Some(t_begin),
    list_end: Some(t_end),
    list_discard: Some(t_discard),
    bind_buffers: Some(t_buffers),
    bind_handles: Some(t_handles),
    bind_program: Some(t_bind_program),
    dispatch: Some(t_dispatch),
    dispatch_indirect: Some(t_dispatch_indirect),
    barrier: Some(t_barrier),
    event_signal: Some(t_event_signal),
    event_wait: Some(t_event_wait),
    report_counter: Some(t_report_counter),
    copy_texture: Some(t_copy_texture),
    list_submit: Some(t_list_submit),
    wait: Some(t_wait),
};

static PORT: Port = Port::new("test.port");

/// A ported callback as each one starts: no table, 0 (the lifted body runs).
fn test_port(_cx: &mut SiteCx<'_, '_>) -> i32 {
    let Some(b) = PORT.backend() else { return 0 };
    let l = b.list_begin(&MkwVkEngListDesc { census_site: 0x8000_1234, secondary: 1, reserved: 0 });
    b.bind_buffers(l, MKWVK_ENG_STORAGE, 5, 2, &[MkwVkEngRange { address: 0x1000, size: 0x40 }, MkwVkEngRange {
        address: 0x2000,
        size: 0x1_0000_0000,
    }]);
    b.bind_handles(l, MKWVK_ENG_SAMPLER, 1, 3, &[7, 8, 9]);
    b.bind_program(l, 0x8400_0000, 1 << 5);
    b.dispatch(l, 2, 3, 4);
    b.dispatch_indirect(l, 0x9000_0000);
    b.barrier(l, 0xf);
    b.event_signal(l, &MkwVkEngEvent { address: 0x7000, value: 1, mode: 2 });
    b.event_wait(l, &MkwVkEngEvent { address: 0x7000, value: 1, mode: 0 });
    b.report_counter(l, 3, 0x7100);
    b.copy_texture(l, 0x8000, 0x8100, &[1, 2, 3]);
    b.list_end(l);
    let fence = b.list_submit(l, 0x9000);
    assert_eq!(fence, 42);
    assert!(b.wait(fence, 1000));
    b.list_discard(ListId(0x6000));
    1
}

#[test]
fn callbacks_answer_zero_without_table() {
    fake::reset();
    fake::set_switch("RX_VK_ENGINE", "1");
    fake::set_gfx_engine(None);
    // (any site of the table: the callback reads nothing of it)
    let site = SiteId::by_name("occ.raster").expect("a site of the table");
    let run = || Handler::Fn(test_port).run_for_test(site, &mut Ctx::zeroed());
    assert_eq!(run(), 0, "no table yet: the lifted body");
    assert_eq!(run(), 0);
    let said = fake::log_lines().iter().filter(|(_, t)| t == "engine: test.port: no table").count();
    assert_eq!(said, 1, "said once: {:?}", fake::log_lines());
    assert!(TABLE_CALLS.lock().unwrap().is_empty());
    // (the renderer has started since: its table, asked for again at this call)
    fake::set_gfx_engine(Some(&TABLE));
    assert_eq!(run(), 1, "the table: the port's own work");
    assert_eq!(*TABLE_CALLS.lock().unwrap(), [
        "begin 80001234 1",
        "buffers 5000 1 5 2 [(1000, 40), (2000, 100000000)]",
        "handles 5000 2 1 3 [7, 8, 9]",
        "bind_program 5000 84000000 20",
        "dispatch 5000 2 3 4",
        "dispatch_indirect 5000 90000000",
        "barrier 5000 f",
        "event_signal 5000 7000 1 2",
        "event_wait 5000 7000 1 0",
        "report_counter 5000 3 7100",
        "copy_texture 5000 8000 8100 [1, 2, 3]",
        "end 5000",
        "list_submit 5000 9000",
        "wait 42 1000",
        "discard 6000",
    ]);
    assert_eq!(fake::log_lines().iter().filter(|(_, t)| t.contains("no table")).count(), 1);
}

#[test]
fn with_backend_is_the_threads_alone() {
    let t = Trace::new();
    let same = |b: Option<&'static dyn Backend>| b.is_some_and(|b| core::ptr::addr_eq(b, &t));
    let l = engine::with_backend(&t, || {
        let b = engine::backend().expect("the scoped backend");
        assert!(same(Some(b)));
        let l = b.list_begin(&MkwVkEngListDesc::default());
        b.bind_handles(l, MKWVK_ENG_TEXTURE, 0, 1, &[0x77]);
        assert!(!std::thread::scope(|s| s.spawn(|| same(engine::backend())).join().unwrap()), "another thread's");
        l
    });
    assert!(!same(engine::backend()), "gone after the scope");
    assert_eq!(t.effect_lines(l), "B t 0 1 77 0\n");
}

// ---- the trace backend ----

#[test]
fn trace_keeps_a_state_per_list() {
    let t = Trace::new();
    let a = t.list_begin(&MkwVkEngListDesc::default());
    let b = t.list_begin(&MkwVkEngListDesc { census_site: 1, secondary: 1, reserved: 0 });
    assert_ne!(a, b);
    t.bind_buffers(a, MKWVK_ENG_UNIFORM, 0, 15, &[MkwVkEngRange { address: 0x10, size: 0x20 }, MkwVkEngRange {
        address: 0x30,
        size: 0x40,
    }]);
    t.bind_handles(b, MKWVK_ENG_IMAGE, 2, 30, &[1, 2, 3]);
    t.bind_buffers(b, MKWVK_ENG_UNIFORM, 0, u32::MAX, &[MkwVkEngRange { address: 0x50, size: 0x60 }; 2]);
    t.bind_buffers(b, 7, 0, 0, &[MkwVkEngRange { address: 0x50, size: 0x60 }]);
    t.bind_handles(b, 3, 0, 0, &[5]);
    // (each list its own binds; a range or handle past its kind's slots, or of no kind, binds nothing)
    assert_eq!(t.effect_lines(a), "B u 0 15 10 20\n");
    assert_eq!(t.effect_lines(b), "B i 2 30 1 0\nB i 2 31 2 0\n");
    t.list_end(a);
    assert_eq!(t.effect_lines(a), "B u 0 15 10 20\n", "an ended list's state stays");
    t.list_discard(b);
    assert_eq!(t.effect_lines(b), "", "a dropped one has none");
    t.bind_handles(b, MKWVK_ENG_TEXTURE, 0, 0, &[1]);
    assert_eq!(t.effect_lines(b), "");
    assert_eq!(t.calls().len(), 10, "{:?}", t.calls());
    assert_eq!(t.calls()[0], trace::Call::ListBegin { desc: MkwVkEngListDesc::default(), list: a });
}

#[test]
fn trace_submit_ends_ownership_and_wait_returns_true() {
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.bind_program(l, 0x8400_0000, 1 << 5);
    t.dispatch(l, 1, 1, 1);
    t.list_end(l);
    let f1 = t.list_submit(l, 0x9000_0000);
    assert_eq!(f1, 1);
    // (mutations after list_submit do not touch the submitted list)
    t.barrier(l, 0xf);
    t.dispatch(l, 2, 2, 2);
    assert_eq!(t.list_submit(l, 0x9000_0000), 0, "resubmitting ended list returns 0");
    assert!(t.wait(f1, 1234));
    assert_eq!(
        t.ops_lines(l),
        "D 0 p=84000000 a=1,1,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\n\
         Q end\n\
         Q submit 90000000\n"
    );
    assert_eq!(t.calls().last(), Some(&trace::Call::Wait { value: 1, timeout_ns: 1234 }));
}

/// The harness's case blocks as the NVN side writes them (tests/engine_diff/FORMAT.txt; these cases and their output
/// are its dispatch and unsupported examples).
#[test]
fn trace_writes_the_harness_blocks() {
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    let range = |address, size| [MkwVkEngRange { address, size }];
    t.bind_buffers(l, MKWVK_ENG_STORAGE, 5, 0, &range(0x3_0000_0000, 0x400));
    t.bind_buffers(l, MKWVK_ENG_UNIFORM, 0, 0, &range(0x3_0000_1000, 0x100));
    t.op(l, &Args { op: 0, x: 8, y: 4, z: 1, ..Args::default() }, 0x2000_4000);
    t.bind_buffers(l, MKWVK_ENG_STORAGE, 5, 0, &range(0x3_0000_2000, 0x800));
    t.op(l, &Args { op: 0, x: 1, y: 1, z: 1, ..Args::default() }, 0x2000_5000);
    assert_eq!(
        t.case_block(0x40000, l, &[], 0),
        "C 40000\nB u 0 0 300001000 100\nB s 5 0 300002000 800\n\
         D 0 p=20004000 a=8,4,1,0 b=2f4b3c4b2c186af6 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\n\
         D 0 p=20005000 a=1,1,1,0 b=0b0887b582e227b6 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n"
    );

    // (a bind of 33 handles stops the game on the NVN side: the case ends at that call, its binds before and after
    // dropped; why is a comment line the comparison passes over)
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.bind_buffers(l, MKWVK_ENG_UNIFORM, 0, 0, &range(0x1000, 0x100));
    t.bind_handles(l, MKWVK_ENG_TEXTURE, 0, 0, &[0x1234; 33]);
    t.bind_handles(l, MKWVK_ENG_TEXTURE, 0, 0, &[5]);
    t.stop("BindImages", "a later stop");
    t.returned("DeviceGetTextureHandle", 1, 2);
    assert_eq!(t.ended().as_deref(), Some("stop BindTextures\n# bind of 33 handles\n"), "the first end stands");
    assert_eq!(
        t.case_block(0x30004, l, &[(0x2000_0000, 1)], 0),
        "C 30004\nstop BindTextures\n# bind of 33 handles\nE\n"
    );
    for (kind, proc) in [(MKWVK_ENG_IMAGE, "BindImages"), (MKWVK_ENG_SAMPLER, "BindSeparateSamplers")] {
        let t = Trace::new();
        t.bind_handles(t.list_begin(&MkwVkEngListDesc::default()), kind, 1, 0, &[1; 40]);
        assert_eq!(t.ended(), Some(format!("stop {proc}\n# bind of 40 handles\n")));
    }
    // (a port's own stop: no why, no comment line)
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.stop("BindStorageBuffers", "");
    assert_eq!(t.case_block(0x30006, l, &[], 0), "C 30006\nstop BindStorageBuffers\nE\n");
    // (a value returned other than the case's function saw: the case ends there; the same value is no end)
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.returned("DeviceGetTextureHandle", 0x5_0000_0007, 0x5_0000_0007);
    assert_eq!(t.ended(), None);
    t.returned("DeviceGetSeparateSamplerHandle", 0x3_0000_0001, 0x3_0000_0002);
    t.bind_handles(l, MKWVK_ENG_SAMPLER, 0, 0, &[0x3_0000_0002]);
    assert_eq!(
        t.case_block(0x30010, l, &[], 0),
        "C 30010\nret DeviceGetSeparateSamplerHandle want=300000001 got=300000002\nE\n"
    );
    // (32 handles is a bind as any other)
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.bind_handles(l, MKWVK_ENG_TEXTURE, 0, 96, &[0x1234; 32]);
    t.bind_buffers(l, MKWVK_ENG_STORAGE, 5, 0, &range(0x1000, 0x40));
    assert_eq!(t.ended(), None);
    assert!(t.case_block(0x30008, l, &[], 0).ends_with("B t 0 127 1234 0\nX 0\nE\n"));
    assert!(t.case_block(0x30008, l, &[], 0).starts_with("C 30008\nB s 5 0 1000 40\nB t 0 96 1234 0\n"));
}

/// One case of the golden file.
struct Case {
    name: String,
    inputs: Vec<String>,
    want: String,
}

fn read_golden() -> Vec<Case> {
    let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../tests/data/effect_golden.txt");
    let text = std::fs::read_to_string(path).unwrap_or_else(|e| panic!("{path}: {e}"));
    let mut cases = Vec::new();
    let mut open: Option<(Case, bool)> = None;
    for line in text.lines() {
        let line = line.strip_suffix('\r').unwrap_or(line);
        match open.as_mut() {
            None => {
                if let Some(name) = line.strip_prefix("case ") {
                    open = Some((Case { name: name.to_owned(), inputs: Vec::new(), want: String::new() }, false));
                }
            }
            Some(_) if line == "end" => cases.push(open.take().unwrap().0),
            Some((_, wanting)) if line == "want" => *wanting = true,
            Some((c, true)) => c.want += &format!("{line}\n"),
            Some((c, false)) => {
                if !line.is_empty() && !line.starts_with('#') {
                    c.inputs.push(line.to_owned());
                }
            }
        }
    }
    assert!(open.is_none() && !cases.is_empty(), "{path}: no cases, or one with no end");
    cases
}

fn bad_line(case: &str, line: &str) -> ! {
    panic!("{case}: bad input line: {line}")
}

fn hex(s: &str) -> u64 {
    u64::from_str_radix(s, 16).unwrap_or_else(|e| panic!("{s}: {e}"))
}

/// A `state` line's object: its fields by name, every one not named 0.
fn state_object(w: &[&str]) -> StateObject {
    let mut f: BTreeMap<&str, u64> = w[1..]
        .iter()
        .map(|p| {
            let (k, v) = p.split_once('=').unwrap_or_else(|| panic!("{p}: no ="));
            (k, hex(v))
        })
        .collect();
    // (the channel mask's one field is 32 bits; every other field fits a byte)
    let mask = if w[0] == "chmask" { f.remove("mask").unwrap_or(0) as u32 } else { 0 };
    let mut take = |name: &str| f.remove(name).unwrap_or(0) as u8;
    let o = match w[0] {
        "blend" => StateObject::Blend(Blend {
            target: take("target"),
            src_rgb: take("src_rgb"),
            dst_rgb: take("dst_rgb"),
            src_a: take("src_a"),
            dst_a: take("dst_a"),
            eq_rgb: take("eq_rgb"),
            eq_a: take("eq_a"),
        }),
        "color" => StateObject::Color(Color {
            blend_en: take("blend_en"),
            logic_op: take("logic_op"),
            alpha_func: take("alpha_func"),
        }),
        "chmask" => StateObject::ChannelMask(mask),
        "ms" => StateObject::Multisample(Ms {
            enable: take("enable"),
            samples: take("samples"),
            a2c: take("a2c"),
            a2c_dither: take("a2c_dither"),
            raster_samples: take("raster_samples"),
            cov_mod: take("cov_mod"),
            cov2color_en: take("cov2color_en"),
            cov2color_out: take("cov2color_out"),
            sl_en: take("sl_en"),
            sl_grid: take("sl_grid"),
        }),
        "poly" => StateObject::Polygon(Poly {
            cull: take("cull"),
            front: take("front"),
            mode: take("mode"),
            offset_en: take("offset_en"),
        }),
        "ds" => StateObject::DepthStencil(Ds {
            dt: take("dt"),
            dw: take("dw"),
            df: take("df"),
            st: take("st"),
            sf_f: take("sf_f"),
            sf_b: take("sf_b"),
            fail_f: take("fail_f"),
            zfail_f: take("zfail_f"),
            zpass_f: take("zpass_f"),
            fail_b: take("fail_b"),
            zfail_b: take("zfail_b"),
            zpass_b: take("zpass_b"),
        }),
        k => panic!("no state object {k}"),
    };
    assert!(f.is_empty(), "{w:?}: fields of no such name: {f:?}");
    o
}

/// What a case gives: its inputs through the trace, then the lines its kind wants (an op's D line, the stores' W lines
/// and X, or the state's B lines)
fn effect(c: &Case) -> (&'static str, String) {
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    let (mut prog, mut x0, mut op, mut has_q, mut has_dispatch) = (0, 0, None, false, false);
    let (mut initial, mut stores) = (Vec::new(), Vec::new());
    let mut rt = Targets::default();
    for line in &c.inputs {
        let w: Vec<&str> = line.split(' ').collect();
        match (w[0], w.len()) {
            ("bind", 5 | 6) => {
                let stage = w[2].parse::<i32>().unwrap() as u32;
                let slot = w[3].parse::<i32>().unwrap() as u32;
                let (value, size) = (hex(w[4]), w.get(5).map_or(0, |s| hex(s)));
                let r = [MkwVkEngRange { address: value, size }];
                match w[1] {
                    "u" => t.bind_buffers(l, MKWVK_ENG_UNIFORM, stage, slot, &r),
                    "s" => t.bind_buffers(l, MKWVK_ENG_STORAGE, stage, slot, &r),
                    "t" => t.bind_handles(l, MKWVK_ENG_TEXTURE, stage, slot, &[value]),
                    "i" => t.bind_handles(l, MKWVK_ENG_IMAGE, stage, slot, &[value]),
                    "m" => t.bind_handles(l, MKWVK_ENG_SAMPLER, stage, slot, &[value]),
                    _ => bad_line(&c.name, line),
                }
            }
            ("target", 6) => {
                let target =
                    Target { gpu: hex(w[2]), format: hex(w[3]) as u32, width: hex(w[4]) as u32, height: hex(w[5]) as u32 };
                match w[1].as_bytes() {
                    b"d" => rt.depth = Some(target),
                    [b'c', i @ b'0'..=b'7'] => rt.color[usize::from(i - b'0')] = Some(target),
                    _ => bad_line(&c.name, line),
                }
            }
            ("set_rt", 2) => {
                rt.n = w[1].parse().unwrap();
                t.set_targets(l, &rt);
                rt = Targets::default();
            }
            ("state", n) if n >= 2 => t.bind_state(l, state_object(&w[1..])),
            ("push", 3) => {
                let bytes: Vec<u8> = (0..w[2].len()).step_by(2).map(|i| hex(&w[2][i..i + 2]) as u8).collect();
                t.push_constants(l, hex(w[1]) as u32, &bytes);
            }
            ("prog", 2) => {
                prog = hex(w[1]);
                t.bind_program(l, prog, 1 << 5);
            }
            ("op", 3) => {
                let f: Vec<u64> = w[2].split(',').map(hex).collect();
                match (w[1], f.len()) {
                    ("dispatch", 4) => {
                        has_dispatch = true;
                        let indirect = f[3];
                        if indirect == 0 {
                            t.dispatch(l, f[0] as u32, f[1] as u32, f[2] as u32);
                        } else {
                            assert_eq!((f[0], f[1], f[2]), (0, 0, 0));
                            t.dispatch_indirect(l, indirect);
                        }
                        op = Some(Args {
                            op: 0,
                            x: f[0] as u32,
                            y: f[1] as u32,
                            z: f[2] as u32,
                            indirect,
                            ..Args::default()
                        });
                    }
                    ("draw", 9) => {
                        op = Some(Args {
                            op: 1,
                            count: f[0] as u32,
                            instances: f[1] as u32,
                            first: f[2] as u32,
                            base_vertex: f[3] as u32,
                            base_instance: f[4] as u32,
                            primitive: f[5] as u32,
                            index_type: f[6] as u32,
                            index_address: f[7],
                            indirect: f[8],
                            ..Args::default()
                        });
                    }
                    _ => bad_line(&c.name, line),
                }
            }
            ("q", _) => {
                has_q = true;
                match w[1..] {
                    ["barrier", flags] => t.barrier(l, hex(flags) as u32),
                    ["signal", addr, value, mode] => t.event_signal(l, &MkwVkEngEvent {
                        address: hex(addr),
                        value: hex(value) as u32,
                        mode: hex(mode) as u32,
                    }),
                    ["wait", addr, value, mode] => t.event_wait(l, &MkwVkEngEvent {
                        address: hex(addr),
                        value: hex(value) as u32,
                        mode: hex(mode) as u32,
                    }),
                    ["counter", kind, addr] => t.report_counter(l, hex(kind) as u32, hex(addr)),
                    ["copy", src, dst] => t.copy_texture(l, hex(src), hex(dst), &[]),
                    ["copy", src, dst, bytes] => {
                        assert!(bytes.len().is_multiple_of(2));
                        let regions: Vec<u8> =
                            (0..bytes.len()).step_by(2).map(|i| hex(&bytes[i..i + 2]) as u8).collect();
                        t.copy_texture(l, hex(src), hex(dst), &regions);
                    }
                    ["submit", queue] => {
                        t.list_submit(l, hex(queue));
                    }
                    ["end"] => t.list_end(l),
                    _ => bad_line(&c.name, line),
                }
            }
            ("mem", 3) => initial.extend(
                (0..w[2].len()).step_by(2).map(|i| (hex(w[1]) + i as u64 / 2, hex(&w[2][i..i + 2]) as u8)),
            ),
            ("store", 3) => stores.push((hex(w[1]), hex(w[2]) as u8)),
            ("x0", 2) => x0 = hex(w[1]),
            _ => bad_line(&c.name, line),
        }
    }
    if has_q {
        return ("q_lines", t.ops_lines(l));
    }
    if has_dispatch {
        return ("dispatch", t.ops_lines(l));
    }
    if let Some(a) = op {
        return (if a.op == 0 { "dispatch" } else { "draw" }, t.op_line(l, &a, prog));
    }
    if !stores.is_empty() {
        // (the bytes whose last store differs from what was there; a byte no mem line gives was 0)
        let before: BTreeMap<u64, u8> = initial.into_iter().collect();
        let after: BTreeMap<u64, u8> = stores.into_iter().collect();
        let mut changed: Vec<(u64, u8)> =
            after.into_iter().filter(|(a, v)| *v != before.get(a).copied().unwrap_or(0)).collect();
        changed.reverse(); // (any order: effect_tail sorts)
        return ("stores", trace::effect_tail(&changed, x0));
    }
    ("state", t.effect_lines(l))
}

#[test]
fn trace_matches_golden() {
    let mut kinds = BTreeMap::new();
    let mut wrong = Vec::new();
    for c in read_golden() {
        let (kind, got) = effect(&c);
        *kinds.entry(kind).or_insert(0) += 1;
        if got != c.want {
            wrong.push(format!("case {}:\n--- got\n{got}--- want\n{}", c.name, c.want));
        }
    }
    assert!(wrong.is_empty(), "{}", wrong.join(""));
    // (the golden's corners all reached: state cases, dispatches, draws, q_lines, stores)
    for (kind, least) in [("state", 4), ("dispatch", 3), ("draw", 2), ("q_lines", 2), ("stores", 1)] {
        assert!(kinds.get(kind).copied().unwrap_or(0) >= least, "{kinds:?}");
    }
}
