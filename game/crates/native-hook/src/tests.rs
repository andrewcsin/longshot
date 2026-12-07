//! The helpers on the stand-in host, with made-up guest memory where the game's is (the heap from 64 GB, the stacks
//! just below the 39-bit window's top) and made-up registers: no game, no game data.

use game_sites::{Handler, SiteCx, SiteId};
use host_sys::Ctx;
use host_sys::fake;

use crate::check::{Part, Scratch, kept_diff, seen_diff};
use crate::declines::{Class, KEYS, Noted, Table, Why};
use crate::mem::{self, record_u16s, span, top_u16, u16_span};
use crate::regs::{FPCR_NOT_PLAIN, FPSR_FLAGS, Regs, lo64};
use crate::stats::{FLUSH_CALLS, LINE_MAX, LOG_NS, Lines, Local, Totals};
use crate::{Mode, Stock, read_mode, switch_on};

/// 64 GB: where the game's heap starts.
const HEAP: u64 = 0x10_0000_0000;
/// The top of the 39-bit guest window.
const TOP: u64 = 1 << 39;

fn logged() -> Vec<String> {
    fake::log_lines().into_iter().map(|(_, l)| l).collect()
}

#[test]
fn hook_read_returns_the_current_bytes_or_declines() {
    fake::reset();
    fake::map(TOP - 16, 16);
    let mut out = [0; 4];
    for bytes in [[2, 3, 4, 5], [6, 7, 8, 9]] {
        fake::write(TOP - 4, &bytes);
        assert!(mem::hook_read(TOP - 4, &mut out));
        assert_eq!(out, bytes);
    }
    assert!(!mem::hook_read(TOP - 3, &mut out));
    assert!(!mem::hook_read(HEAP, &mut out));
    assert!(!mem::hook_read(u64::MAX, &mut out));
    assert!(!mem::hook_read(u64::MAX, &mut []));
    assert!(!mem::hook_read(TOP, &mut []));
    assert!(mem::hook_read(TOP - 1, &mut []));
    fake::map(0x0f_fffc, 8);
    assert!(!mem::hook_read(0x0f_ffff, &mut out));
    assert!(!mem::hook_read(0x0f_ffff, &mut []));
    assert!(mem::hook_read(0x10_0000, &mut out));

    // the host's own: a page nothing maps reads as zeros (committed on touch, or mapped readable), the mapped bytes as
    // they are; the address checks the same
    fake::set_unmapped_reads_zero(true);
    let mut out = [0xee; 4];
    assert!(mem::hook_read(HEAP, &mut out));
    assert_eq!(out, [0; 4]);
    fake::write(TOP - 16, &[1, 2]);
    let mut out = [0xee; 4];
    assert!(mem::hook_read(TOP - 18, &mut out));
    assert_eq!(out, [0, 0, 1, 2]);
    assert!(!mem::hook_read(TOP - 3, &mut out));
    assert!(!mem::hook_read(0x0f_fffe, &mut out));
    assert!(!mem::hook_read(TOP, &mut []));
}

#[test]
fn guest_ranges_at_64_gb_and_below_the_windows_top_resolve_whole_and_nothing_past_them() {
    fake::reset();
    fake::map(HEAP, 0x1000);
    fake::map(TOP - 0x1000, 0x1000);
    fake::write(HEAP + 0x10, &0x1122_3344_5566_7788u64.to_le_bytes());
    fake::write(TOP - 8, &0xa1b2_c3d4u32.to_le_bytes());
    fake::write(TOP - 4, &0x0102_0304u32.to_le_bytes());

    let s = span(HEAP, 0x1000).expect("the heap's first page");
    assert_eq!(s.ld64(0x10), 0x1122_3344_5566_7788);
    assert_eq!(s.ld32(0x14), 0x1122_3344);
    assert_eq!(s.ld8(0x10), 0x88);
    assert_eq!(s.ptr(), mem::host(HEAP, 1).unwrap());
    let t = span(TOP - 8, 8).expect("the window's last 8 bytes");
    assert_eq!((t.ld32(0), t.ld32(4)), (0xa1b2_c3d4, 0x0102_0304));

    // the address kept whole: no truncation to 32 bits finds these
    assert!(span(HEAP & 0xffff_ffff, 1).is_none());
    assert!(span((TOP - 8) & 0xffff_ffff, 8).is_none());
    // one byte past a range, past the window's top, wrapping, nothing mapped
    assert!(span(HEAP, 0x1001).is_none());
    assert!(span(HEAP - 1, 2).is_none());
    assert!(span(TOP - 8, 9).is_none());
    assert!(span(TOP, 1).is_none());
    assert!(mem::host(TOP - 8, u64::MAX).is_none());
    assert!(mem::host(u64::MAX, 2).is_none());
    assert!(span(0x1000, 4).is_none());
}

#[test]
#[should_panic(expected = "a load outside its resolved range")]
fn a_load_past_its_span_stops() {
    fake::reset();
    fake::map(TOP - 0x1000, 0x1000);
    let s = span(TOP - 16, 16).unwrap();
    let _ = s.ld32(13);
}

#[test]
fn the_scans_read_u16_records_checked_once() {
    fake::reset();
    fake::map(HEAP, 0x100);
    // three records of 6 bytes: u16 at +0 and +4
    let recs: [[u16; 3]; 3] = [[5, 0xffff, 9], [2, 0, 7], [11, 0, 3]];
    let bytes: Vec<u8> = recs.iter().flatten().flat_map(|v| v.to_le_bytes()).collect();
    fake::write(HEAP, &bytes);
    let s = span(HEAP, bytes.len() as u64).unwrap();
    let got: Vec<u32> = record_u16s(s, 0, 3, 6, &[0, 4]).collect();
    assert_eq!(got, [5, 9, 2, 7, 11, 3]);
    assert_eq!(u16_span(s, 1, 3, 6, &[0, 4]), (2, 11));
    assert_eq!(u16_span(s, 3, 3, 6, &[0]), (0xffff, 0));
    assert_eq!(top_u16(s, 3, 6, &[4]), 9);
    assert_eq!(s.u16s(0, 3, 6).collect::<Vec<_>>(), [5, 2, 11]);
    assert_eq!(s.u16_runs([2u32, 8].into_iter(), 0, 8, 2).collect::<Vec<_>>(), [0xffff, 9, 0, 7]);
    assert!(mem::overlaps(HEAP, 16, HEAP + 15, 1));
    assert!(!mem::overlaps(HEAP, 16, HEAP + 16, 1));
}

#[test]
#[should_panic(expected = "records outside their resolved range")]
fn records_past_their_span_stop() {
    fake::reset();
    fake::map(HEAP, 0x100);
    let s = span(HEAP, 12).unwrap();
    let _ = record_u16s(s, 0, 3, 6, &[0]).count();
}

#[test]
fn a_store_is_marked() {
    fake::reset();
    mem::mark(TOP - 0x40, 0x40);
    assert_eq!(fake::marks(), [(TOP - 0x40, 0x40)]);
}

fn some_regs() -> Regs {
    let mut r = Regs { x: [0; 32], v: [[0; 2]; 32], fpcr: 0, fpsr: 0, nzcv: 0 };
    for i in 0..32 {
        r.x[i] = HEAP + 8 * i as u64;
        r.v[i] = [0x1000 + i as u64, 0x2000 + i as u64];
    }
    r
}

#[test]
fn the_callee_saved_compare_catches_each_changed_register_and_no_dead_one() {
    let want = some_regs();
    assert_eq!(seen_diff(&want, &want.clone(), 0), None);
    for r in (19..30).chain([31]) {
        let mut got = want.clone();
        got.x[r] ^= 1 << 40;
        let d = seen_diff(&want, &got, 0).unwrap_or_else(|| panic!("x{r} not caught"));
        assert_eq!(d, format!("x{r} host {:#x} lifted {:#x}", want.x[r], got.x[r]));
    }
    for r in 8..16 {
        let mut got = want.clone();
        got.v[r][0] ^= 1;
        assert_eq!(
            seen_diff(&want, &got, 0).unwrap(),
            format!(
                "v{r} host {:016x}{:016x} lifted {:016x}{:016x}",
                want.v[r][1], want.v[r][0], got.v[r][1], got.v[r][0]
            )
        );
    }
    // dead at the return: the scratch registers, x30, the callee-saved ones' high halves, the flags
    let mut got = want.clone();
    for r in (0..19).chain([30]) {
        got.x[r] = 0;
    }
    for r in (0..8).chain(16..32) {
        got.v[r] = [0; 2];
    }
    for r in 8..16 {
        got.v[r][1] = 0;
    }
    got.nzcv = 0xf;
    assert_eq!(seen_diff(&want, &got, 0), None);
    // ... but a value the function hands back (`keep`) is compared whole
    assert!(seen_diff(&want, &got, 1 << 0).unwrap().starts_with("v0 host "));
    let mut hi = want.clone();
    hi.v[9][1] ^= 1;
    assert_eq!(seen_diff(&want, &hi, 0), None);
    assert!(seen_diff(&want, &hi, 1 << 9).unwrap().starts_with("v9 host "));
    // FPSR last
    let mut f = want.clone();
    f.fpsr = 0x10;
    assert_eq!(seen_diff(&want, &f, 0).unwrap(), "FPSR host 0x0 lifted 0x10");
}

#[test]
fn a_loops_compare_takes_what_it_hands_back() {
    let want = some_regs();
    let mut got = want.clone();
    got.x[9] = 0;
    got.v[3] = [0; 2];
    assert_eq!(kept_diff(&want, &got, 0, 0), None);
    assert_eq!(kept_diff(&want, &got, 1 << 9, 0).unwrap(), format!("x9 host {:#x} lifted 0x0", want.x[9]));
    assert!(kept_diff(&want, &got, 0, 1 << 3).unwrap().starts_with("v3 host "));
    got.fpsr = 1;
    assert_eq!(kept_diff(&want, &got, 0, 0).unwrap(), "FPSR host 0x0 lifted 0x1");
}

fn on_site(cx: &mut SiteCx<'_, '_>) -> i32 {
    let mut r = Regs::of(cx);
    r.x[0] = r.x[1] + u64::from(r.w(2));
    r.set_q(4, [1, 2, 3, 4]);
    r.fpsr = 0x11;
    r.nzcv = 0;
    r.put(cx);
    r.fz()
}

#[test]
fn a_hook_reads_and_puts_back_the_registers_and_leaves_the_status_alone() {
    let mut c = Ctx::zeroed();
    c.x[1] = HEAP;
    c.x[2] = 0xffff_ffff_0000_0010;
    c.x[7] = 77;
    c.n = 1;
    c.fpcr = 1 << 24;
    c.fpsr = 0x80 | 1 << 27;
    let site = SiteId::all().next().expect("a site of the table");
    let fz = Handler::Fn(on_site).run_for_test(site, &mut c);
    assert_eq!(fz, 1);
    assert_eq!((c.x[0], c.x[7], c.n), (HEAP + 0x10, 77, 1));
    assert_eq!(c.vreg[4], [lo64(1, 2), lo64(3, 4)]);
    // FPSR, FPCR and the flags as they were at the site: `put` writes the X and V registers only
    assert_eq!((c.fpsr, c.fpcr), (0x80 | 1 << 27, 1 << 24));
    assert_eq!((c.n, c.z, c.c, c.v), (1, 0, 0, 0));
    // what a kernel is told is set already: every cumulative flag, IOC to IXC and IDC
    assert_eq!(FPSR_FLAGS, 0x1f | 1 << 7);
}

#[test]
fn the_float_mode_gate_takes_fz_and_nothing_else() {
    let mut r = some_regs();
    r.fpcr = 0;
    assert!(r.fpcr_plain());
    assert_eq!(r.fz(), 0);
    r.fpcr = 1 << 24;
    assert!(r.fpcr_plain());
    assert_eq!(r.fz(), 1);
    for bit in (0..64).filter(|b| FPCR_NOT_PLAIN >> b & 1 != 0) {
        r.fpcr = 1 << 24 | 1 << bit;
        assert!(!r.fpcr_plain(), "FPCR bit {bit}");
    }
    // DN (25), the rounding mode (22, 23), FZ16 (19)
    for bit in [19, 22, 23, 25] {
        assert!(FPCR_NOT_PLAIN >> bit & 1 != 0);
    }
}

#[test]
fn check_modes_copy_catches_a_changed_byte_and_says_where() {
    fake::reset();
    fake::map(HEAP, 0x100);
    fake::write(HEAP, &[0x11; 0x40]);
    let scratch = Scratch::new();
    let buf = scratch.get(0x80);
    assert_eq!(scratch.get(0x80), buf, "the scratch does not move");
    let real = mem::host(HEAP, 0x40).unwrap();
    // SAFETY: the scratch is 0x80 bytes; `real` is the host pointer of the 0x40 bytes at HEAP.
    let p = unsafe { Part::copy(buf, 0x80, HEAP, real, 0x40, 0x20, "the output") }.expect("copied");
    assert_eq!(p.buf, buf.wrapping_add(0x20));
    // SAFETY: both are 0x40 bytes, nothing else writes them.
    assert_eq!(unsafe { p.diff() }, None);
    fake::write(HEAP + 0x25, &[0x7f]);
    // SAFETY: as above.
    assert_eq!(unsafe { p.diff() }.unwrap(), "the output byte 37: host 11 lifted 7f");

    // by records: only the records kept are compared, each said by its number
    let r = Part { unit: 16, what: "particle", ..p };
    // SAFETY: as above.
    unsafe {
        assert_eq!(r.diff().unwrap(), "particle 2 byte 5: host 11 lifted 7f");
        assert_eq!(r.diff_records(|rec| rec != 2), None);
        assert_eq!(r.diff_records(|rec| rec == 2).unwrap(), "particle 2 byte 5: host 11 lifted 7f");
    }

    // past the scratch, or not readable: no copy
    // SAFETY: as above.
    unsafe {
        assert!(Part::copy(buf, 0x80, HEAP, real, 0x40, 0x41, "the output").is_none());
        assert!(Part::copy(buf, 0x80, TOP - 0x10, real, 0x10, 0, "the output").is_none());
        // a length that wraps past the scratch's end: refused before any slice is made
        assert!(Part::copy(buf, 0x80, HEAP, real, u64::MAX - 0x1f, 0x20, "the output").is_none());
        assert!(Part::copy(buf, 0x80, HEAP, real, u64::MAX, 1, "the output").is_none());
    }
}

#[test]
#[should_panic(expected = "a scratch asked for another size than its first")]
fn a_scratch_has_one_size() {
    let scratch = Scratch::new();
    let _ = scratch.get(0x80);
    let _ = scratch.get(0x100);
}

#[test]
fn the_counts_go_into_the_totals_every_256_calls_and_the_log_every_10_s() {
    fake::reset();
    fake::set_now(5);
    let totals: Totals<2, 3> = Totals::new();
    let mut local: Local<2, 3> = Local::new();
    local.count(1, 2, 7);
    for _ in 1..FLUSH_CALLS {
        assert!(!local.call_done());
    }
    assert!(local.call_done());
    assert_eq!(totals.get(1, 2), 0, "nothing before the flush");
    local.flush(&totals);
    assert_eq!(totals.get(1, 2), 7);
    local.flush(&totals);
    assert_eq!(totals.get(1, 2), 7, "the table back at zero");
    // the first flush starts the clock; the line is due 10 s on, once
    assert!(!totals.log_due());
    fake::advance(LOG_NS - 1);
    assert!(!totals.log_due());
    fake::advance(1);
    assert!(totals.log_due());
    assert!(!totals.log_due());
    // the first mismatch is said once
    totals.add(0, 0, 1);
    assert!(totals.first_report());
    assert!(!totals.first_report());
    totals.reset();
    assert_eq!((totals.get(0, 0), totals.get(1, 2)), (0, 0));
    assert!(totals.first_report());
}

#[test]
fn the_count_line_holds_whole_parts_under_the_loggers_limit() {
    fake::reset();
    let mut l = Lines::new("area (HOS_NATIVE_AREA=1)".to_owned());
    l.push(" a: calls 1");
    l.push(" b: calls 2");
    l.end("; MISMATCHES in all 0");
    assert_eq!(logged(), ["area (HOS_NATIVE_AREA=1) a: calls 1; b: calls 2; MISMATCHES in all 0"]);

    fake::reset();
    let part = format!(" p: {}", "x".repeat(300));
    let mut l = Lines::new("area (HOS_NATIVE_AREA=check)".to_owned());
    for _ in 0..7 {
        l.push(&part);
    }
    l.end("");
    let lines = logged();
    assert_eq!(lines.len(), 3);
    for line in &lines {
        assert!(line.len() <= LINE_MAX, "{}", line.len());
        assert!(line.starts_with("area (HOS_NATIVE_AREA=check) p: "));
    }
    assert_eq!(lines.iter().map(|l| l.matches(" p: ").count()).sum::<usize>(), 7);
}

#[test]
fn the_declines_are_put_down_to_their_reasons_and_said_by_records() {
    fake::reset();
    let mut t = Table::default();
    t.call(10, 10, false, None);
    let gate = Noted { why: Why { what: "gate: FPCR", cls: Class::Call }, counted: false };
    t.call(4, 0, true, Some(gate));
    let w = Why::stopped(Some("a NaN"));
    let i = t.stop(w, 8, 3);
    t.call(8, 3, true, Some(Noted { why: w, counted: true }));
    t.call(2, 0, true, None);
    assert_eq!((t.calls, t.declined, t.records, t.lifted), (4, 3, 24, 11));
    assert_eq!(t.keys[i].why, Why { what: "a NaN", cls: Class::Kernel });
    assert_eq!(t.find("a NaN", Class::Kernel), Some((1, 5)));
    assert_eq!(t.find("gate: FPCR", Class::Call), Some((1, 4)));
    assert_eq!(t.find("(no reason noted)", Class::Unexplained), Some((1, 2)));
    assert_eq!(Why::stopped(None).text(), "(the kernel stopped, its why found nothing) unexplained");
    t.log("area declines p");
    assert_eq!(
        logged(),
        ["area declines p: calls 4 (declined 3), records 24, lifted 11 (45.8 %); a NaN (kernel): calls 1, records 5 \
          (20.8 %); gate: FPCR call: calls 1, records 4 (16.7 %); (no reason noted) unexplained: calls 1, records 2 (8.3 %)"]
    );

    // past the table's rows: the last one takes the rest
    let mut t = Table::default();
    let names: Vec<&'static str> = (0..KEYS + 5).map(|i| -> &'static str { format!("r{i}").leak() }).collect();
    for n in &names {
        t.stop(Why { what: n, cls: Class::Kernel }, 1, 0);
    }
    assert_eq!(t.keys.len(), KEYS);
    assert_eq!(t.keys[KEYS - 1].why, Why { what: "(other reasons)", cls: Class::Other });
    assert_eq!(t.keys[KEYS - 1].calls, 6);
    fake::reset();
    t.log("area declines p");
    let lines = logged();
    assert_eq!(lines.len(), 2, "two lines at most");
    assert!(lines[1].starts_with("area declines p (more); "));
    assert!(lines[1].ends_with(" more reasons"));
}

#[test]
fn the_mode_is_read_by_the_switches_rule() {
    fake::reset();
    assert_eq!(read_mode("HOS_NATIVE_AREA"), Mode::On);
    assert!(!switch_on("HOS_NATIVE_AREA"));
    for (v, m) in [("0", Mode::Off), (" Off\t", Mode::Off), ("", Mode::Off), ("1", Mode::On), ("check", Mode::Check)] {
        fake::set_switch("HOS_NATIVE_AREA", v);
        assert_eq!(read_mode("HOS_NATIVE_AREA"), m, "{v:?}");
        assert_eq!(switch_on("HOS_NATIVE_AREA"), m != Mode::Off, "{v:?}");
    }
    fake::set_switch("HOS_NATIVE_AREA", " Check");
    assert_eq!(read_mode("HOS_NATIVE_AREA"), Mode::Check);
}

#[test]
fn a_piece_is_stock_only_where_the_build_says_no_patch_writes_its_code() {
    static CODE: [(u64, u64); 2] = [(0x8000_1000, 0x40), (0x8000_2000, 0x10)];
    let piece = Stock::new(&CODE);
    fake::reset();
    host_sys::info::set_exefs_writes(None);
    assert!(!piece.is_stock(), "no ranges (an older build): not known to be stock");
    let cases = [
        (vec![], true),
        (vec![(0x8000_103f, 0x8000_1040)], false),
        (vec![(0x8000_1040, 0x8000_2000)], true),
        (vec![(0x8000_200f, 0x8000_2010)], false),
    ];
    for (writes, stock) in cases {
        host_sys::info::set_exefs_writes(Some(writes));
        piece.forget();
        assert_eq!(piece.is_stock(), stock);
    }
    host_sys::info::set_exefs_writes(Some(vec![]));
    assert!(!piece.is_stock(), "the first answer is kept");
    assert_eq!(piece.spans(), &CODE);
}

#[cfg(target_arch = "x86_64")]
#[test]
fn a_kernel_runs_at_the_default_float_control_and_the_callers_comes_back() {
    use crate::fp::{DEFAULT, at_default, mxcsr, set_mxcsr};
    let before = mxcsr();
    // a game thread under FZ (FTZ and DAZ, #2235) with two flags raised; round toward zero; an exception unmasked
    for caller in [0x9FC0 | 0x21, 0x7F80, 0x1F00, DEFAULT | 0x01] {
        // SAFETY: valid words; this thread's own word is put back at the end.
        unsafe { set_mxcsr(caller) };
        let inside = at_default(mxcsr);
        assert_eq!(inside, DEFAULT | (caller & 0x3F), "{caller:#x}: entered at the default, the caller's flags kept");
        assert_eq!(mxcsr(), caller, "{caller:#x}: the caller's word back");
    }
    // SAFETY: the word the test thread started with.
    unsafe { set_mxcsr(before) };
}
