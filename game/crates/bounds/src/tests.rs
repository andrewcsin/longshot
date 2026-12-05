use super::*;
use core::cell::Cell;
use game_sites::{Handler, SiteId};
use host_sys::{ctx::Ctx, fake};
use std::sync::Mutex;

type MergeFn = unsafe extern "C" fn(&mut ffi::Merge) -> i32;
thread_local! {
    pub(super) static MERGE_KERNEL: Cell<MergeFn> = const { Cell::new(ffi::bounds_sphere_800a8000) };
}
pub(super) static TEST: Mutex<()> = Mutex::new(());
const SIZE: usize = 4096;
pub(super) fn setup(mode: &str, base: u64) {
    fake::reset();
    fake::reserve_window(layout::WINDOW as usize);
    fake::map(base, SIZE);
    fake::set_switch("HOS_NATIVE_BOUNDS", mode);
    MODE.store(0, Relaxed);
}
fn fire(id: usize, c: &mut Ctx) -> i32 {
    let piece = &PIECES[id];
    Handler::Fn(piece.callback).run_for_test(SiteId::by_name(piece.site).unwrap(), c)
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
    fake::set_ab("HOS_NATIVE_BOUNDS", Some(0));
    let mut c = arguments(0, 1 << 36);
    assert_eq!(fire(0, &mut c), 0);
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
