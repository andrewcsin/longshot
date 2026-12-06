use super::*;
use core::cell::Cell;
use game_sites::{Handler, SiteId};
use host_sys::{ctx::Ctx, fake};
use std::sync::Mutex;

type BoxFn = unsafe extern "C" fn(&ffi::BoxCall, &mut ffi::BoxResult) -> i32;
type BsphereFn = unsafe extern "C" fn(&mut ffi::BoundingSphere) -> i32;
type MergeFn = unsafe extern "C" fn(&mut ffi::Merge) -> i32;
thread_local! {
    pub(super) static BOX_KERNEL: Cell<BoxFn> = const { Cell::new(ffi::bounds_model_box_80ba37a0) };
    pub(super) static BSPHERE_KERNEL: Cell<BsphereFn> = const { Cell::new(ffi::bounds_bsphere_800a8400) };
    pub(super) static MERGE_KERNEL: Cell<MergeFn> = const { Cell::new(ffi::bounds_sphere_800a8000) };
}
pub(super) static TEST: Mutex<()> = Mutex::new(());
const SIZE: usize = 4096;
pub(super) fn setup(mode: &str, base: u64) {
    fake::reset();
    host_sys::info::set_exefs_writes(Some(Vec::new()));
    refresh_patch_ranges();
    fake::map(base, SIZE);
    fake::set_switch("HOS_NATIVE_BOUNDS", mode);
    MODE.store(0, Relaxed);
}
fn fire(id: usize, c: &mut Ctx) -> i32 {
    let piece = &PIECES[id];
    let callback = callbacks().into_iter().find(|(name, _)| *name == piece.site).unwrap().1;
    Handler::Fn(callback).run_for_test(SiteId::by_name(piece.site).unwrap(), c)
}
fn arguments(id: usize, base: u64) -> Ctx {
    let mut c = Ctx::zeroed();
    c.fpcr = 1 << 24;
    c.fpsr = 0x80;
    c.x[31] = base + SIZE as u64;
    c.x[0] = base;
    c.x[1] = base + 512;
    c.x[2] = base + 1024;
    if id == 1 {
        let descriptor = base + 768;
        fake::write(base + layout::RECORD as u64, &(base + 256).to_le_bytes());
        fake::write(base, &descriptor.to_le_bytes());
        fake::write(base + 512 + layout::PALETTE as u64, &(base + 1024).to_le_bytes());
        fake::write(descriptor + layout::SPHERES as u64, &(base + 1280).to_le_bytes());
    }
    c
}
#[test]
fn every_callback_answers_at_both_ends_of_the_heap_and_declines_before_an_image_store() {
    let _lock = TEST.lock().unwrap();
    for base in [1 << 36, layout::WINDOW - SIZE as u64] {
        for id in 0..3 {
            setup("1", base);
            let mut c = arguments(id, base);
            assert_eq!(fire(id, &mut c), 1);
            assert_eq!(c.fpsr, 0x80);
            let marks = fake::marks();
            let (at, n) = marks[0];
            let mut c = arguments(id, base);
            fake::set_image_span(at + n - 1, at + n + 1);
            assert_eq!(fire(id, &mut c), 0);
            assert_eq!(fake::marks(), marks);
            c.fpcr = 1 << 25;
            assert_eq!(fire(id, &mut c), 0);
        }
    }
}
#[test]
fn modes_and_residual_worker_counts() {
    let _lock = TEST.lock().unwrap();
    setup("0", 1 << 36);
    assert!(callbacks().is_empty());
    setup("1", 1 << 36);
    assert_eq!(callbacks().len(), if cfg!(feature = "rotation") { 5 } else { 3 });
    fake::set_switch("HOS_AB", "HOS_NATIVE_BOUNDS=0,3,60");
    let (_, installed) = callbacks().into_iter().find(|(name, _)| *name == MODEL_BOX.site).unwrap();
    let site = SiteId::by_name(MODEL_BOX.site).unwrap();
    let mut c = arguments(0, 1 << 36);
    assert_eq!(Handler::Fn(installed).run_for_test(site, &mut c), 1);
    fake::set_ab("HOS_NATIVE_BOUNDS", Some(0));
    assert_eq!(Handler::Fn(installed).run_for_test(site, &mut c), 0);
    fake::set_ab("HOS_NATIVE_BOUNDS", Some(1));
    assert_eq!(Handler::Fn(installed).run_for_test(site, &mut c), 1);
    let before = stats::test_counts(0);
    std::thread::spawn(|| {
        let base = 1 << 36;
        setup("1", base);
        let mut c = arguments(0, base);
        assert_eq!(fire(0, &mut c), 1);
        c.fpcr = 1 << 25;
        assert_eq!(fire(0, &mut c), 0);
    })
    .join()
    .unwrap();
    end();
    let (a, g) = stats::test_counts(0);
    assert_eq!((a - before.0, g - before.1), (1, 1));
    assert!(fake::log_lines().iter().any(|(_, s)| s.contains("bounds declines modelBox") && s.contains("FPCR")));
}

// A broken copy takes the normal copy path but loses its final byte. Altering the reported path as well
// ensures the check discovers the missing write independently of the kernel's report.
unsafe extern "C" fn missing_tail(c: &mut ffi::Merge) -> i32 {
    // SAFETY: the merge callback supplies three resolved records. This test uses disjoint input and output.
    unsafe {
        let tail = c.mem.add(c.out as usize + 31);
        let before = tail.read();
        let result = ffi::bounds_sphere_800a8000(c);
        if result == 1 {
            tail.write(before);
            c.path = 2;
        }
        result
    }
}
#[test]
fn check_logs_the_planted_missing_write_and_keeps_the_translated_answer() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("check", base);
    let mut c = arguments(2, base);
    let out = c.x[0];
    let b = c.x[2];
    fake::write(b + 31, &[123]);
    fake::add_function(layout::MERGE, move |args| {
        assert_eq!(fake::read(out, 32), vec![0; 32], "kernel output must be private");
        fake::write(out, &fake::read(b, 32));
        host_sys::call::CallResult { x0: args[0], ..Default::default() }
    });
    assert_eq!(fire(2, &mut c), 1);
    assert!(fake::log_lines().iter().all(|(_, s)| !s.contains(" MISMATCH ")));
    fake::write(out, &[0; 32]);
    MERGE_KERNEL.set(missing_tail);
    assert_eq!(fire(2, &mut c), 1);
    MERGE_KERNEL.set(ffi::bounds_sphere_800a8000);
    assert_eq!(fake::read(out + 31, 1), vec![123]);
    assert!(fake::log_lines().iter().any(|(_, s)| s.contains("MISMATCH output byte 31")));
}
#[test]
fn a_missing_record_has_no_owner_or_stack_input() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("check", base);
    let mut c = Ctx::zeroed();
    c.x[0] = base;
    c.x[1] = u64::MAX;
    c.x[31] = 0;
    fake::add_function(layout::BOUNDING_SPHERE, |args| host_sys::call::CallResult {
        x0: args[0],
        ..Default::default()
    });
    assert_eq!(fire(1, &mut c), 1);
    assert!(fake::marks().is_empty());
    assert!(!fake::log_lines().iter().any(|(_, s)| s.contains("MISMATCH")));
}

#[test]
fn bounding_sphere_check_reads_the_selected_matrix_and_the_replacement_tail() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("check", base);
    let mut c = arguments(1, base);
    let descriptor = base + 768;
    let palette = base + 1024;
    let spheres = base + 1280;
    let index_list = base + 1400;
    let out = base + 256;
    let residue = [0x93; 12];
    fake::write(descriptor + layout::SEVERAL as u64, &[1]);
    fake::write(descriptor + layout::COUNT as u64, &2u16.to_le_bytes());
    fake::write(descriptor + layout::INDICES as u64, &index_list.to_le_bytes());
    fake::write(index_list, &[2, 0, 2, 0]);
    for i in 0..4 {
        fake::write(palette + 2 * 64 + 20 * i, &1f32.to_le_bytes());
    }
    fake::write(spheres + 12, &1f32.to_le_bytes());
    fake::write(spheres + 28, &2f32.to_le_bytes());
    fake::write(c.x[31] - layout::STACK_RESIDUE, &residue);
    fake::write(out, &[0xb7; 32]);
    fake::add_function(layout::BOUNDING_SPHERE, move |args| {
        assert_eq!(fake::read(out, 32), vec![0xb7; 32]);
        let mut record = [0; 32];
        record[12..16].copy_from_slice(&1f32.to_le_bytes());
        record[16..20].copy_from_slice(&2f32.to_le_bytes());
        record[20..].copy_from_slice(&residue);
        fake::write(base + SIZE as u64 - layout::LAST_PROJECTION, &record[..20]);
        fake::write(out, &record);
        host_sys::call::CallResult { x0: args[0], ..Default::default() }
    });
    assert_eq!(fire(1, &mut c), 1);
    assert!(fake::log_lines().iter().all(|(_, s)| !s.contains(" MISMATCH ")));
    assert_eq!(fake::read(out + 20, 12), residue);
    fake::write(out, &[0xb7; 32]);
    BSPHERE_KERNEL.set(missing_last_radius);
    assert_eq!(fire(1, &mut c), 1);
    BSPHERE_KERNEL.set(ffi::bounds_bsphere_800a8400);
    assert!(fake::log_lines().iter().any(|(_, msg)| msg.contains("MISMATCH frame byte")));
}

#[test]
fn kernel_declines_keep_all_destination_bytes() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    for id in 0..3 {
        setup("1", base);
        let mut c = arguments(id, base);
        let out = match id {
            0 => {
                c.x[31] = c.x[1] + 32;
                c.x[1]
            } // Output inside the private frame.
            1 => {
                fake::write(base, &(base + 256 - 64).to_le_bytes());
                base + 256
            } // Descriptor field aliases the record.
            _ => {
                fake::write(c.x[2], &f32::INFINITY.to_bits().to_le_bytes());
                c.x[0]
            }
        };
        let original = fake::read(out, 32);
        assert_eq!(fire(id, &mut c), 0);
        assert_eq!(fake::read(out, 32), original);
        assert!(fake::marks().is_empty());
    }
}

#[test]
fn a_later_whole_sphere_copy_observes_the_previous_box_frame() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    for deeper in [0, 16, 32] {
        setup("1", base);
        let mut c = arguments(0, base);
        for i in 19..=30 {
            c.x[i] = 0xa1b2c3d400000000 | (i as u64 * 0x10101);
        }
        let mut saved = Vec::new();
        for i in [29, 30].into_iter().chain((19..=28).rev()) {
            saved.extend_from_slice(&c.x[i].to_le_bytes());
        }
        assert_eq!(fire(0, &mut c), 1);
        let mut c = arguments(1, base);
        c.x[31] -= deeper;
        let desc = base + 768;
        let indices = base + 1480;
        fake::write(desc + layout::SEVERAL as u64, &[1]);
        fake::write(desc + layout::COUNT as u64, &2u16.to_le_bytes());
        fake::write(desc + layout::INDICES as u64, &indices.to_le_bytes());
        assert_eq!(fire(1, &mut c), 1);
        let at = (layout::BOX_SAVED - deeper - layout::STACK_RESIDUE) as usize;
        assert_eq!(fake::read(base + 256 + 20, 12), saved[at..at + 12]);
    }
}

unsafe extern "C" fn missing_last_radius(call: &mut ffi::BoundingSphere) -> i32 {
    // SAFETY: the callback supplies the ordinary resolved sphere call.
    let answer = unsafe { ffi::bounds_bsphere_800a8400(call) };
    call.left = 0;
    call.last[4] = 0;
    answer
}
unsafe extern "C" fn missing_corners(call: &ffi::BoxCall, result: &mut ffi::BoxResult) -> i32 {
    // SAFETY: the original kernel receives the callback's checked arguments.
    let answer = unsafe { ffi::bounds_model_box_80ba37a0(call, result) };
    result.left.parts &= !2;
    answer
}

fn populated_box(base: u64) -> Ctx {
    let mut c = arguments(0, base);
    c.x[1] = base + 2800;
    c.x[2] = 0;
    let ptr = |at: u64, value: u64| fake::write(base + at, &(base + value).to_le_bytes());
    ptr(0, 768);
    fake::write(base + layout::MODEL_MESH_COUNT as u64, &1u16.to_le_bytes());
    ptr(layout::MODEL_INDICES as u64, 1540);
    ptr(layout::MODEL_ENTRIES as u64, 1600);
    ptr(layout::MODEL_SHAPES as u64, 1752);
    ptr(layout::MODEL_HOLDER, 2200);
    fake::write(base + 768 + layout::CLASS_SHAPE, &layout::SHAPE_FN.to_le_bytes());
    fake::write(base + 768 + layout::CLASS_MESH_BOX, &layout::MESH_BOX_FN.to_le_bytes());
    ptr(1752, 1800);
    ptr(1600, 1900);
    ptr(1900 + layout::MESH_LOCAL_BOXES, 2020);
    ptr(2200 + layout::PALETTE as u64, 2300);
    fake::write(base + 2300 + 48, [1f32, 2., 3., 4.].map(f32::to_le_bytes).as_flattened());
    c
}

#[test]
fn populated_model_leaves_only_the_groups_its_meshes_used_and_detects_a_lost_group() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("1", base);
    let mut c = populated_box(base);
    let sp = c.x[31];
    let corners = [1f32, 2., 3., 4., 1., 2., 3., 4.].map(f32::to_le_bytes);
    let finished = [1f32, 2., 3., 1., 2., 3.].map(f32::to_le_bytes);
    assert_eq!(fire(0, &mut c), 1);
    assert_eq!(fake::read(sp - layout::BOX_CORNERS, 32), corners.as_flattened());
    assert_eq!(fake::read(c.x[1], 24), finished.as_flattened());

    fake::write(base + 1900 + layout::MESH_MULTI as u64, &[1]);
    fake::write(sp - layout::BOX_CORNERS, &[0x5a; 32]);
    assert_eq!(fire(0, &mut c), 1);
    assert_eq!(fake::read(sp - layout::BOX_CORNERS, 32), [0x5a; 32]);

    setup("check", base);
    let mut c = populated_box(base);
    fake::add_function(layout::BOX, move |args| {
        fake::write(args[1], finished.as_flattened());
        fake::write(
            sp - layout::BOX_ARGUMENTS,
            [sp - layout::BOX_LOCAL, args[1], base, base + 2200].map(u64::to_le_bytes).as_flattened(),
        );
        fake::write(sp - layout::BOX_ENTRY, [base + 1600, base + 2020].map(u64::to_le_bytes).as_flattened());
        fake::write(sp - layout::BOX_FINISHED, finished.as_flattened());
        fake::write(sp - layout::BOX_MODEL_KEY, &base.to_le_bytes());
        fake::write(sp - layout::BOX_CORNERS, corners.as_flattened());
        host_sys::call::CallResult::default()
    });
    assert_eq!(fire(0, &mut c), 1);
    assert!(fake::log_lines().iter().all(|(_, msg)| !msg.contains("MISMATCH")));
    c.x[0] = base;
    fake::write(sp - layout::BOX_CORNERS, &[0x5a; 32]);
    BOX_KERNEL.set(missing_corners);
    assert_eq!(fire(0, &mut c), 1);
    BOX_KERNEL.set(ffi::bounds_model_box_80ba37a0);
    assert!(fake::log_lines().iter().any(|(_, msg)| msg.contains("MISMATCH frame byte")));
}

#[test]
fn both_fresh_kernels_decline_a_product_that_rounds_up_under_fz() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    let near_one = f32::from_bits(1f32.to_bits() - 1);
    setup("1", base);
    let mut c = populated_box(base);
    fake::write(base + 2300, &f32::MIN_POSITIVE.to_le_bytes());
    fake::write(base + 2020, &near_one.to_le_bytes());
    assert_eq!(fire(0, &mut c), 0);
    assert!(fake::marks().is_empty());

    setup("1", base);
    let mut c = arguments(1, base);
    fake::write(base + 1024, &f32::MIN_POSITIVE.to_le_bytes());
    fake::write(base + 1280, &near_one.to_le_bytes());
    assert_eq!(fire(1, &mut c), 0);
    assert!(fake::marks().is_empty());
}

#[test]
fn an_inaccessible_selected_matrix_declines_before_any_frame_or_record_store() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    for mode in ["1", "check"] {
        for (id, piece) in PIECES.iter().enumerate().take(2) {
            setup(mode, base);
            let mut c = if id == 0 { populated_box(base) } else { arguments(id, base) };
            let owner = if id == 0 { base + 2200 } else { c.x[1] };
            fake::write(owner + layout::PALETTE as u64, &(base + SIZE as u64 - 32).to_le_bytes());
            fake::add_function(piece.entry, |_| panic!("decline must precede check-mode translation"));
            let before = fake::read(base, SIZE);
            assert_eq!(fire(id, &mut c), 0);
            assert_eq!(fake::read(base, SIZE), before);
            assert!(fake::marks().is_empty());
        }
    }
}

#[test]
fn patched_code_and_unknown_coverage_leave_each_affected_piece_translated() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("1", base);
    let mut c = arguments(0, base);
    for &(at, len) in layout::BOX_CODE {
        host_sys::info::set_exefs_writes(Some(vec![(at + len - 1, at + len)]));
        refresh_patch_ranges();
        assert_eq!(fire(0, &mut c), 0);
        assert!(stock(BOUNDING_SPHERE.slot) && stock(SPHERE_MERGE.slot));
    }
    host_sys::info::set_exefs_writes(None);
    refresh_patch_ranges();
    assert!((0..4).all(|slot| !stock(slot)));
    assert!(fake::marks().is_empty());
}
