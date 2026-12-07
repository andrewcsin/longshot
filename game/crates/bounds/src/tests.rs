use super::*;
use core::cell::Cell;
use game_sites::{Handler, SiteId};
use host_sys::{ctx::Ctx, fake};
use std::sync::Mutex;

type BoxFn = unsafe extern "C" fn(&ffi::BoxCall, &mut ffi::BoxResult) -> i32;
type BsphereFn = unsafe extern "C" fn(&mut ffi::BoundingSphere) -> i32;
thread_local! {
    pub(super) static BOX_KERNEL: Cell<BoxFn> = const { Cell::new(ffi::bounds_model_box_80ba37a0) };
    pub(super) static BSPHERE_KERNEL: Cell<BsphereFn> = const { Cell::new(ffi::bounds_bsphere_800a8400) };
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
/// A piece's callback as `callbacks` selects it, an unwired piece's too.
pub(super) fn fire_at(site: &str, c: &mut Ctx) -> i32 {
    let callback = every_callback().into_iter().find(|(name, _)| *name == site).unwrap().1;
    // The callbacks use the guest context only. An unwired site has no ID in the table: model box's stands in.
    let id = SiteId::by_name(site).unwrap_or_else(|| SiteId::by_name(MODEL_BOX.site).unwrap());
    Handler::Fn(callback).run_for_test(id, c)
}
fn fire(id: usize, c: &mut Ctx) -> i32 {
    fire_at(PIECES[id].site, c)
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
        for id in 0..2 {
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
    assert_eq!(callbacks().len(), 1);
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

/// The unwired pieces' sites, slower than main's lift: none is in the site table or installed, in any mode.
const UNWIRED: [&str; 5] = [
    "bounds.boundingSphere",
    "bounds.rotation",
    "bounds.rotationZero",
    "bounds.rotationAcosEnd",
    "bounds.rotationZeroEnd",
];
#[test]
fn only_the_model_box_is_installed() {
    let _lock = TEST.lock().unwrap();
    for (mode, ab) in [("1", None), ("1", Some("HOS_NATIVE_BOUNDS=0,3,60")), ("check", None)] {
        setup(mode, 1 << 36);
        if let Some(ab) = ab {
            fake::set_switch("HOS_AB", ab);
        }
        let installed: Vec<_> = callbacks().into_iter().map(|(site, _)| site).collect();
        assert_eq!(installed, [MODEL_BOX.site], "{mode}");
        for site in UNWIRED {
            assert!(SiteId::by_name(site).is_none(), "{site}");
        }
    }
    // Their counts are not logged either.
    end();
    let lines = fake::log_lines();
    assert!(lines.iter().any(|(_, s)| s.contains("modelBox: calls")));
    assert!(!lines.iter().any(|(_, s)| s.contains("boundingSphere") || s.contains("rotation")));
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
    for id in 0..2 {
        setup("1", base);
        let mut c = arguments(id, base);
        let out = match id {
            0 => {
                c.x[31] = c.x[1] + 32;
                c.x[1]
            } // Output inside the private frame.
            _ => {
                fake::write(base, &(base + 256 - 64).to_le_bytes());
                base + 256
            } // Descriptor field aliases the record.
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
fn a_model_box_that_leaves_a_computed_nan_is_declined_and_one_it_drops_answered() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    let corners = [1f32, 2., 3., 4., 1., 2., 3., 4.].map(f32::to_le_bytes);
    let finished = [1f32, 2., 3., 1., 2., 3.].map(f32::to_le_bytes);
    // the one bone's matrix has an infinite lane met by the local box's zero: inf x 0, a NaN the routine makes, in the
    // corners and the mesh box it leaves (main's lift gives x86's NaN bits there): declined `nan`, nothing written
    setup("1", base);
    let mut c = populated_box(base);
    let sp = c.x[31];
    fake::write(base + 2300, &f32::INFINITY.to_le_bytes());
    let out = fake::read(c.x[1], 24);
    assert_eq!(fire(0, &mut c), 0);
    assert!(fake::marks().is_empty());
    assert_eq!(fake::read(c.x[1], 24), out);
    end();
    assert!(fake::log_lines().iter().any(|(_, s)| s.contains("bounds declines modelBox") && s.contains("nan")));

    // two bones, the infinite lane in the first one's matrix: its NaN corner is never taken into the mesh box and the
    // corners left are the last bone's, so no word the call leaves is a NaN: answered
    setup("1", base);
    let mut c = populated_box(base);
    fake::write(base + 1900 + layout::MESH_MULTI as u64, &[1]);
    fake::write(base + 1900 + layout::MESH_BONE_COUNT as u64, &2u16.to_le_bytes());
    fake::write(base + 1900 + layout::MESH_BONES as u64, &(base + 2600).to_le_bytes());
    fake::write(base + 2600, &[1, 0, 0, 0]);
    fake::write(base + 2300 + 64, &f32::INFINITY.to_le_bytes());
    fake::write(base + 2300 + 64 + 48, [1f32, 2., 3., 4.].map(f32::to_le_bytes).as_flattened());
    assert_eq!(fire(0, &mut c), 1);
    assert_eq!(fake::read(sp - layout::BOX_CORNERS, 32), corners.as_flattened());
    assert_eq!(fake::read(sp - layout::BOX_FINISHED, 24), finished.as_flattened());
    assert_eq!(fake::read(c.x[1], 24), finished.as_flattened());

    // an ordinary call: answered as before
    setup("1", base);
    let mut c = populated_box(base);
    assert_eq!(fire(0, &mut c), 1);
    assert_eq!(fake::read(sp - layout::BOX_CORNERS, 32), corners.as_flattened());
    assert_eq!(fake::read(c.x[1], 24), finished.as_flattened());
}

#[test]
fn an_inaccessible_selected_matrix_declines_before_any_frame_or_record_store() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    for mode in ["1", "check"] {
        for (id, piece) in PIECES.iter().take(2).enumerate() {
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
fn only_a_replaced_sphere_requires_the_stack_tail() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    let sp = base + 2 * SIZE as u64;
    for replace in [false, true] {
        setup("1", base);
        let mut c = arguments(1, base);
        c.x[31] = sp;
        fake::map(sp - layout::SPHERE_SAVED, 16);
        fake::map(sp - layout::LAST_PROJECTION, 20);
        let desc = base + 768;
        fake::write(desc + layout::SEVERAL as u64, &[1]);
        fake::write(desc + layout::COUNT as u64, &2u16.to_le_bytes());
        fake::write_u64(desc + layout::INDICES as u64, base + 1400);
        for i in 0..4 {
            fake::write(base + 1024 + 20 * i, &1f32.to_le_bytes());
        }
        let radii = if replace { [1f32, 2.] } else { [2., 1.] };
        for (i, radius) in radii.into_iter().enumerate() {
            fake::write(base + 1280 + 12 + i as u64 * 16, &radius.to_le_bytes());
        }
        let before = fake::read(base, SIZE);
        assert_eq!(fire(1, &mut c), i32::from(!replace));
        if replace {
            assert_eq!(fake::read(base, SIZE), before);
            assert_eq!(fake::read(sp - layout::SPHERE_SAVED, 16), [0; 16]);
            assert_eq!(fake::read(sp - layout::LAST_PROJECTION, 20), [0; 20]);
            assert!(fake::marks().is_empty());
        }
    }
}

#[test]
fn sparse_table_reads_preserve_item_order_and_skip_unmapped_padding() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("1", base);
    let high = base + 2 * SIZE as u64;
    fake::map(high, 2);
    fake::map(high + 12, 2);
    fake::write(high, &[7, 8]);
    fake::write(high + 12, &[9, 10]);
    let mut reads = model::gather::Gather::default();
    let mut seen = [[0; 2]; 4];
    for (i, at) in [high + 12, base, high, high + 12].into_iter().enumerate() {
        reads.push(i, at, 2);
    }
    reads
        .read(|i, at, bytes| {
            seen[i] = model::gather::field(bytes, at, 0)?;
            Ok(())
        })
        .unwrap();
    assert_eq!(seen, [[9, 10], [0, 0], [7, 8], [9, 10]]);
}

#[test]
fn a_shared_table_page_is_read_again_when_a_model_changes() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("1", base);
    let mut c = populated_box(base);
    let page = base + 2 * SIZE as u64;
    fake::map(page, SIZE);
    let shapes = page + 32;
    let shape = page + 96;
    let entries = page + 256;
    fake::write_u64(base + layout::MODEL_INDICES as u64, page);
    fake::write_u64(base + layout::MODEL_SHAPES as u64, shapes);
    fake::write_u64(base + layout::MODEL_ENTRIES as u64, entries);
    fake::write_u64(shapes, shape);
    fake::write_u64(entries, base + 1900);
    assert_eq!(fire(0, &mut c), 1);

    fake::write(shape + layout::SHAPE_KEY as u64, &1u16.to_le_bytes());
    fake::write_u64(entries + layout::MESH_ENTRY_SIZE as u64, c.x[1]);
    let before = fake::read(base, SIZE);
    let marks = fake::marks();
    assert_eq!(fire(0, &mut c), 0);
    assert_eq!(fake::read(base, SIZE), before);
    assert_eq!(fake::marks(), marks);
}

#[test]
fn bounding_sphere_requires_only_selected_descriptor_fields() {
    let _lock = TEST.lock().unwrap();
    let base = 1 << 36;
    setup("1", base);
    let mut c = arguments(1, base);
    let desc = base + 2 * SIZE as u64 - layout::SPHERES as u64;
    fake::write_u64(base, desc);
    for (offset, len) in [(layout::SPHERES, 8), (layout::SINGLE_INDEX, 2), (layout::SEVERAL, 1)] {
        fake::map(desc + offset as u64, len);
    }
    fake::write_u64(desc + layout::SPHERES as u64, base + 1280);
    assert_eq!(fire(1, &mut c), 1);
    fake::write(desc + layout::SEVERAL as u64, &[1]);
    let before = fake::read(base, SIZE);
    let marks = fake::marks();
    assert_eq!(fire(1, &mut c), 0);
    assert_eq!(fake::read(base, SIZE), before);
    assert_eq!(fake::marks(), marks);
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
        assert!(stock(BOUNDING_SPHERE.slot));
    }
    host_sys::info::set_exefs_writes(None);
    refresh_patch_ranges();
    assert!((0..PIECES.len()).all(|slot| !stock(slot)));
    assert!(fake::marks().is_empty());
}

#[test]
fn an_exited_worker_leaves_the_registry_and_keeps_its_counts_in_the_totals() {
    let _lock = TEST.lock().unwrap();
    setup("1", 1 << 36);
    const THREADS: usize = 4;
    let before = stats::test_counts(0);
    let started = std::sync::Arc::new(std::sync::Barrier::new(THREADS + 1));
    let release = std::sync::Arc::new(std::sync::Barrier::new(THREADS + 1));
    let workers: Vec<_> = (0..THREADS)
        .map(|n| {
            let (started, release) = (started.clone(), release.clone());
            std::thread::spawn(move || {
                for _ in 0..=n {
                    stats::call(0, None);
                }
                stats::call(0, Some(Error::Gate));
                let mine = stats::test_own_counts();
                started.wait();
                release.wait();
                mine
            })
        })
        .collect();
    started.wait();
    let during = stats::test_live_workers();
    release.wait();
    let mine: Vec<usize> = workers.into_iter().map(|w| w.join().unwrap()).collect();
    let after = stats::test_live_workers();
    // Other tests' threads may exit meanwhile, never join: the registry lost at least these four.
    assert!(during >= after + THREADS, "{during} live with the workers, {after} after they exited");
    assert!(mine.iter().all(|&m| !stats::test_registered(m)));
    let (answered, gate) = stats::test_counts(0);
    assert_eq!((answered - before.0, gate - before.1), ((1..=THREADS as i64).sum(), THREADS as i64));
    stats::log(false);
    let lines = fake::log_lines();
    let line = lines.iter().rev().find(|(_, s)| s.contains("modelBox: calls")).expect("a bounds line").1.clone();
    assert!(line.contains(&format!(" answered {answered} ")), "{line}");
}

thread_local! {
    /// The MXCSR the last planted kernel below was entered at.
    pub(super) static SEEN: Cell<u32> = const { Cell::new(0) };
}
unsafe extern "C" fn seen_box(call: &ffi::BoxCall, result: &mut ffi::BoxResult) -> i32 {
    SEEN.set(native_hook::fp::mxcsr());
    // SAFETY: the callback's checked arguments, as the real kernel takes them.
    unsafe { ffi::bounds_model_box_80ba37a0(call, result) }
}
unsafe extern "C" fn seen_sphere(call: &mut ffi::BoundingSphere) -> i32 {
    SEEN.set(native_hook::fp::mxcsr());
    // SAFETY: the callback's resolved sphere call, as the real kernel takes it.
    unsafe { ffi::bounds_bsphere_800a8400(call) }
}

/// A game thread's MXCSR under FZ since #2235 (FTZ and DAZ), a flag (precision) raised.
pub(super) const GAME_WORD: u32 = 0x9FC0 | 0x20;

/// The test thread's MXCSR at a word until dropped; its own put back then (after a failed assert too).
pub(super) struct AtWord(u32);
impl AtWord {
    pub(super) fn set(word: u32) -> Self {
        let own = native_hook::fp::mxcsr();
        // SAFETY: a valid word; the thread's own is put back on drop.
        unsafe { native_hook::fp::set_mxcsr(word) };
        Self(own)
    }
}
impl Drop for AtWord {
    fn drop(&mut self) {
        // SAFETY: the word this thread had.
        unsafe { native_hook::fp::set_mxcsr(self.0) };
    }
}

#[cfg(target_arch = "x86_64")]
#[test]
fn on_a_game_threads_float_control_both_kernels_run_at_their_proofs_and_the_callers_comes_back() {
    use native_hook::fp::{DEFAULT, mxcsr};
    let _lock = TEST.lock().unwrap();
    BOX_KERNEL.set(seen_box);
    BSPHERE_KERNEL.set(seen_sphere);
    let base = 1 << 36;
    let near_one = f32::from_bits(1f32.to_bits() - 1);
    for id in 0..2 {
        let mut got = Vec::new();
        for word in [DEFAULT, GAME_WORD] {
            setup("1", base);
            let mut c = if id == 0 { populated_box(base) } else { arguments(id, base) };
            SEEN.set(0);
            let at = AtWord::set(word);
            let answered = fire(id, &mut c);
            let after = mxcsr();
            drop(at);
            assert_eq!((answered, after), (1, word), "piece {id}: answered, the caller's word back");
            assert_eq!(SEEN.get(), DEFAULT | (word & 0x3f), "piece {id}: the kernel entered at the default");
            got.push((fake::marks(), fake::read(base, SIZE), c.x, c.vreg, c.fpsr, c.n, c.z, c.c, c.v));
        }
        assert!(got[0] == got[1], "piece {id}: the same answer and bytes at {GAME_WORD:#x} as at {DEFAULT:#x}");
    }
    // The FZ round-up class (both_fresh_kernels_decline_a_product_that_rounds_up_under_fz) is declined at the game
    // thread's word too, nothing written.
    for id in 0..2 {
        setup("1", base);
        let mut c = if id == 0 { populated_box(base) } else { arguments(id, base) };
        let (min, near) = if id == 0 { (2300, 2020) } else { (1024, 1280) };
        fake::write(base + min, &f32::MIN_POSITIVE.to_le_bytes());
        fake::write(base + near, &near_one.to_le_bytes());
        let at = AtWord::set(GAME_WORD);
        let answered = fire(id, &mut c);
        let after = mxcsr();
        drop(at);
        assert_eq!((answered, after), (0, GAME_WORD), "piece {id}: the class declined at the game thread's word");
        assert!(fake::marks().is_empty());
    }
    // Check mode: the kernel at the default, the lifted routine at the thread's word.
    for (id, piece) in PIECES.iter().enumerate() {
        setup("check", base);
        let mut c = if id == 0 { populated_box(base) } else { arguments(id, base) };
        let lifted = std::rc::Rc::new(Cell::new(0));
        let l = lifted.clone();
        fake::add_function(piece.entry, move |args| {
            l.set(mxcsr());
            host_sys::call::CallResult { x0: args[0], ..Default::default() }
        });
        SEEN.set(0);
        let at = AtWord::set(GAME_WORD);
        assert_eq!(fire(id, &mut c), 1);
        let after = mxcsr();
        drop(at);
        assert_eq!((SEEN.get(), lifted.get(), after), (DEFAULT | 0x20, GAME_WORD, GAME_WORD), "piece {id}");
    }
    BOX_KERNEL.set(ffi::bounds_model_box_80ba37a0);
    BSPHERE_KERNEL.set(ffi::bounds_bsphere_800a8400);
}
