//! Differential test against `tests/engine_diff/FORMAT.txt` v1 cases and `nvn_effects` `.want` output.
//!
//! `diff::w2a_25000` reads `ENGINE_DIFF_CASES` and `ENGINE_DIFF_WANT` (returning immediately when unset) and runs each
//! case on [`crate::binds`] over [`crate::trace::Trace`], comparing the resulting block byte-for-byte with `.want`.

use std::collections::BTreeMap;
use std::io::BufRead;

use guest::GuestCtx;
use host_sys::fake;
use host_sys::gfx_engine::MkwVkEngListDesc;

use crate::Locations;
use crate::binds::{self, Outcome};
use crate::compute::{f110, f117, f169, f203, f31, f86, helpers, helpers2};
use crate::engine::{Backend, ListId};
use crate::trace::Trace;
use crate::{binds19, events, mem, objects, program};

/// Build `e0f3ccfa`'s named locations for the ported functions in `binds`, `program`, `binds19`, `events`, and
/// `compute::helpers`.
struct E0Locations;

impl Locations for E0Locations {
    fn func(&self, name: &str) -> Option<u64> {
        match name {
            "render.blockAlignFixed" => Some(0x8002_a580),
            "render.blockAlignField" => Some(0x8036_5940),
            "render.uniformBlockBind" => Some(0x8353_e5d0),
            "render.storageBlockBind" => Some(0x834b_c160),
            _ => None,
        }
    }

    fn data(&self, name: &str) -> Option<u64> {
        match name {
            "compute.renderer" => Some(0x84e9_fca8),
            "events.counter" => Some(0x84e9_fc78),
            "program.uniformData" => Some(0x84ea_1888),
            _ => None,
        }
    }
}

struct Case {
    fn_addr: u64,
    regs: [u64; 32],
    vregs: [[u64; 2]; 32],
    fpcr: u64,
    mem: Vec<(u64, Vec<u8>)>,
    x0: u64,
}

fn parse_hex_bytes(s: &str) -> Vec<u8> {
    assert!(s.len().is_multiple_of(2), "odd hex bytes length: {}", s.len());
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
}

fn parse_u128_le(s: &str) -> [u64; 2] {
    assert_eq!(s.len(), 32, "V register must be 32 hex chars: {s}");
    let lo = u64::from_str_radix(&s[16..32], 16).unwrap();
    let hi = u64::from_str_radix(&s[0..16], 16).unwrap();
    [lo, hi]
}

fn parse_cases<R: BufRead>(reader: R) -> Vec<Case> {
    let mut out = Vec::new();
    let mut cur: Option<Case> = None;
    for (lineno, line) in reader.lines().enumerate() {
        let line = line.unwrap();
        let line = line.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let mut parts = line.split_whitespace();
        let tag = parts.next().unwrap();
        match tag {
            "C" => {
                assert!(cur.is_none(), "line {}: nested C", lineno + 1);
                let fn_addr = u64::from_str_radix(parts.next().unwrap(), 16).unwrap();
                cur = Some(Case { fn_addr, regs: [0; 32], vregs: [[0; 2]; 32], fpcr: 0, mem: Vec::new(), x0: 0 });
            }
            "R" => {
                let c = cur.as_mut().unwrap();
                let reg: usize = parts.next().unwrap().parse().unwrap();
                let val = u64::from_str_radix(parts.next().unwrap(), 16).unwrap();
                c.regs[reg] = val;
            }
            "V" => {
                let c = cur.as_mut().unwrap();
                let reg: usize = parts.next().unwrap().parse().unwrap();
                let val = parse_u128_le(parts.next().unwrap());
                c.vregs[reg] = val;
            }
            "F" => {
                let c = cur.as_mut().unwrap();
                c.fpcr = u64::from_str_radix(parts.next().unwrap(), 16).unwrap();
            }
            "M" => {
                let c = cur.as_mut().unwrap();
                let addr = u64::from_str_radix(parts.next().unwrap(), 16).unwrap();
                let bytes = parse_hex_bytes(parts.next().unwrap());
                c.mem.push((addr, bytes));
            }
            "N" | "S" => {}
            "X" => {
                let c = cur.as_mut().unwrap();
                c.x0 = u64::from_str_radix(parts.next().unwrap(), 16).unwrap();
            }
            "E" => {
                out.push(cur.take().unwrap());
            }
            other => panic!("line {}: unexpected tag {other}", lineno + 1),
        }
    }
    assert!(cur.is_none(), "unterminated case");
    out
}

fn parse_wants<R: BufRead>(reader: R) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut in_block = false;
    for line in reader.lines() {
        let line = line.unwrap();
        let line = line.strip_suffix('\r').unwrap_or(&line);
        if !in_block {
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            assert!(line.starts_with("C "), "expected C line, got {line:?}");
            in_block = true;
            cur.clear();
            cur.push_str(line);
            cur.push('\n');
        } else if line.starts_with("# ") {
            continue;
        } else {
            cur.push_str(line);
            cur.push('\n');
            if line == "E" {
                out.push(core::mem::take(&mut cur));
                in_block = false;
            }
        }
    }
    assert!(!in_block, "unterminated want block");
    out
}

/// Coalesce `M` slices into sorted, non-overlapping regions with later writes winning over earlier ones.
fn merge_regions(mem: &[(u64, Vec<u8>)]) -> Vec<(u64, Vec<u8>)> {
    if mem.is_empty() {
        return Vec::new();
    }
    let mut spans: Vec<(u64, u64)> = mem.iter().map(|(a, b)| (*a, a + b.len() as u64)).collect();
    spans.sort_unstable();
    let mut merged: Vec<(u64, u64)> = Vec::with_capacity(spans.len());
    for (s, e) in spans {
        if s == e {
            continue;
        }
        if let Some(last) = merged.last_mut()
            && s <= last.1
        {
            last.1 = last.1.max(e);
            continue;
        }
        merged.push((s, e));
    }
    let mut out: Vec<(u64, Vec<u8>)> =
        merged.into_iter().map(|(s, e)| (s, vec![0u8; usize::try_from(e - s).unwrap()])).collect();
    for (addr, bytes) in mem {
        if bytes.is_empty() {
            continue;
        }
        let idx = out.partition_point(|(s, d)| *s + d.len() as u64 <= *addr);
        let (s, d) = &mut out[idx];
        let off = usize::try_from(*addr - *s).unwrap();
        d[off..off + bytes.len()].copy_from_slice(bytes);
    }
    out
}

struct Stats {
    cases: usize,
    mismatches: usize,
    lifted: usize,
}

fn run_jump_site(
    g: &mut GuestCtx<'_>,
    trace: &Trace,
    list: ListId,
    handler: fn(&mut GuestCtx<'_>, &dyn Backend) -> i32,
) -> Outcome {
    let cmd = g.x(0);
    if mem::at(cmd, objects::HEADER_OFFSET, 16).is_none() {
        fake::map(cmd + objects::HEADER_OFFSET, 16);
    }
    let saved = (0..16)
        .map(|i| mem::read::<u8>(cmd, objects::HEADER_OFFSET + i))
        .collect::<Option<Vec<u8>>>();
    objects::mark_list(g, cmd, list);
    let ret = handler(g, trace);
    objects::clear_list(g, cmd);
    if let Some(bytes) = saved {
        for (i, b) in bytes.into_iter().enumerate() {
            let _ = mem::write(cmd, objects::HEADER_OFFSET + (i as u64), b);
        }
    }
    if ret == 1 { Outcome::Done { x0: None } } else { Outcome::Lifted }
}

fn run_diff<R1: BufRead, R2: BufRead>(cases_reader: R1, want_reader: R2) -> (usize, usize, usize, String) {
    let _guard = crate::objects::test_lock();
    let cases = parse_cases(cases_reader);
    let wants = parse_wants(want_reader);
    assert_eq!(cases.len(), wants.len(), "case count ({}) != want block count ({})", cases.len(), wants.len());

    let locs = E0Locations;
    let mut total = 0usize;
    let mut mismatches = 0usize;
    let mut lifted = 0usize;
    let mut by_fn: BTreeMap<u64, Stats> = BTreeMap::new();

    objects::reset_for_test();

    for (idx, (case, want)) in cases.iter().zip(wants.iter()).enumerate() {
        total += 1;
        let st = by_fn.entry(case.fn_addr).or_insert(Stats { cases: 0, mismatches: 0, lifted: 0 });
        st.cases += 1;

        fake::reset();
        objects::reset_for_test();
        let regions = merge_regions(&case.mem);
        for (addr, data) in &regions {
            fake::map(*addr, data.len());
            fake::write(*addr, data);
        }
        // Synthetic differential cases place renderer/counter/program-UBO structs in the 0x2000_0000 guest window;
        // provide the read-only global pointer slots outside `regions` when not explicitly mapped by `case.mem`.
        for (slot, target) in [
            (0x84e9_fca8u64, 0x2000_2000u64),
            (0x84e9_fc78u64, 0x2000_3000u64),
            (0x84ea_1888u64, 0x2000_4000u64),
        ] {
            let covered = regions.iter().any(|(a, d)| slot >= *a && slot + 8 <= *a + d.len() as u64);
            if !covered {
                fake::map(slot, 8);
                fake::write(slot, &target.to_le_bytes());
            }
        }

        let mut raw = guest::Ctx::zeroed();
        raw.x = case.regs;
        raw.vreg = case.vregs;
        raw.fpcr = case.fpcr;

        let trace = Trace::new();
        let list = trace.list_begin(&MkwVkEngListDesc::default());
        let outcome = {
            let mut g = GuestCtx::new(&mut raw);
            match case.fn_addr {
                0x8029_6c30 => binds::bind_block(&mut g, &trace, list, &locs),
                0x801a_2d70 => binds::bind_block_listed(&mut g, &trace, list, &locs),
                0x801a_6a40 => binds::bind_block_shader(&mut g, &trace, list, &locs),
                0x802a_67c0 => binds::bind_texture(&mut g, &trace, list),
                0x802a_1760 => program::bind_with_locs(&mut g, &trace, list, &locs),
                0x8067_e350 => binds19::apply(&mut g, &trace, list, &locs),
                0x834b_bd40 => events::signal_with_locs(&mut g, &trace, list, &locs),
                0x834b_be40 => events::wait_with_locs(&mut g, &trace, list, &locs),
                0x809e_bc00 => helpers::barrier_helper(&mut g, &trace, list, &locs),
                0x8353_e5d0 => helpers::ubo_bind_fast(&mut g, &trace, list),
                0x812b_d7f0 => helpers2::nngfx_dispatch(&mut g, &trace, list),
                0x812b_d9d0 => helpers2::nngfx_bind_program(&mut g, &trace, list),
                0x8002_d440 => helpers2::nngfx_bind_ubo(&mut g, &trace, list),
                0x812b_e080 => helpers2::nngfx_bind_ssbo(&mut g, &trace, list),
                0x8010_4de0 => helpers2::nngfx_bind_texture(&mut g, &trace, list),
                0x8058_3170 => helpers2::bind_ubo_583170(&mut g, &trace, list, &locs),
                0x8029_f590 => helpers2::bind_ubo_29f590(&mut g, &trace, list, &locs),
                0x8029_8a70 => helpers2::bind_tex_298a70(&mut g, &trace, list),
                0x8006_62e0 => helpers2::bind_img_0662e0(&mut g, &trace, list),
                0x8010_0210 => helpers2::bind_ssbo_100210(&mut g, &trace, list, &locs),
                0x8010_1060 => helpers2::bind_ubo_101060(&mut g, &trace, list, &locs),
                0x8010_60f0 => helpers2::bind_ssbo_1060f0(&mut g, &trace, list, &locs),
                0x8067_da58 => run_jump_site(&mut g, &trace, list, f169::s0),
                0x8067_da70 => run_jump_site(&mut g, &trace, list, f169::s1),
                0x8067_de00 => run_jump_site(&mut g, &trace, list, f169::s2),
                0x8067_debc => run_jump_site(&mut g, &trace, list, f169::s3),
                0x8067_e124 => run_jump_site(&mut g, &trace, list, f117::s0),
                0x8067_e160 => run_jump_site(&mut g, &trace, list, f117::s1),
                0x8067_e208 => run_jump_site(&mut g, &trace, list, f117::s2),
                0x8066_4f10 => run_jump_site(&mut g, &trace, list, f203::s0_on),
                0x8066_4f8c => run_jump_site(&mut g, &trace, list, f203::s1_on),
                0x8066_5064 => run_jump_site(&mut g, &trace, list, f203::s2_on),
                0x8029_5ff4 => run_jump_site(&mut g, &trace, list, f203::h0_on),
                0x8029_6014 => run_jump_site(&mut g, &trace, list, f203::h1_on),
                0x8029_61b0 => run_jump_site(&mut g, &trace, list, f203::h2_on),
                0x8029_61d0 | 0x834b_c040 => f203::vtable_barrier(&mut g, &trace, list),
                0x8066_740c => run_jump_site(&mut g, &trace, list, f110::s0_on),
                0x8066_74ac => run_jump_site(&mut g, &trace, list, f110::s1_on),
                0x8066_75d8 => run_jump_site(&mut g, &trace, list, f110::s2_on),
                0x8066_7684 => run_jump_site(&mut g, &trace, list, f110::s3_on),
                0x8066_7a18 => run_jump_site(&mut g, &trace, list, f110::s4_on),
                0x8066_7a90 => run_jump_site(&mut g, &trace, list, f110::s5_on),
                0x8027_42ec => run_jump_site(&mut g, &trace, list, f86::s0_on),
                0x8027_438c => run_jump_site(&mut g, &trace, list, f86::s1_on),
                0x8027_464c => run_jump_site(&mut g, &trace, list, f86::s2_on),
                0x8058_48d0 => f31::bind_named_block(&mut g, &trace, list, &locs),
                0x8058_5c40 => f31::bind_named_block_listed(&mut g, &trace, list, &locs),
                0x8029_143c => run_jump_site(&mut g, &trace, list, helpers::call::event_signal_on),
                0x8058_3004 => run_jump_site(&mut g, &trace, list, helpers::call::dispatch_compute_on),
                0x8058_3fd8 => run_jump_site(&mut g, &trace, list, helpers::call::barrier_on),
                0x8058_46a8 => run_jump_site(&mut g, &trace, list, helpers::call::dispatch_compute_indirect_on),
                other => panic!("unexpected function {other:#x} in case {idx}"),
            }
        };

        match outcome {
            Outcome::Lifted => {
                lifted += 1;
                mismatches += 1;
                st.lifted += 1;
                st.mismatches += 1;
                if mismatches <= 5 {
                    eprintln!("case #{idx} ({:#x}): lifted\nwant:\n{want}", case.fn_addr);
                }
            }
            Outcome::Done { x0 } => {
                let mut changed = Vec::new();
                for (addr, before) in &regions {
                    let after = fake::read(*addr, before.len());
                    for (off, (&b, &a)) in before.iter().zip(after.iter()).enumerate() {
                        if a != b {
                            changed.push((*addr + off as u64, a));
                        }
                    }
                }
                let got = trace.case_block(case.fn_addr, list, &changed, x0.unwrap_or(case.x0));
                if &got != want {
                    mismatches += 1;
                    st.mismatches += 1;
                    if mismatches <= 5 {
                        eprintln!("case #{idx} ({:#x}): mismatch\ngot:\n{got}want:\n{want}", case.fn_addr);
                    }
                }
            }
        }
    }

    let summary_by_fn: Vec<String> = by_fn
        .iter()
        .map(|(f, s)| format!("{f:x}={}/{}/{}", s.cases, s.mismatches, s.lifted))
        .collect();
    let msg = format!(
        "differential: {total} cases, {mismatches} mismatches, {lifted} lifted; by function {}",
        summary_by_fn.join(" ")
    );
    (total, mismatches, lifted, msg)
}

#[test]
fn w2a_25000() {
    let (Some(cases_path), Some(want_path)) =
        (std::env::var_os("ENGINE_DIFF_CASES"), std::env::var_os("ENGINE_DIFF_WANT"))
    else {
        return;
    };
    let cases_file = std::io::BufReader::new(std::fs::File::open(&cases_path).expect("open ENGINE_DIFF_CASES"));
    let want_file = std::io::BufReader::new(std::fs::File::open(&want_path).expect("open ENGINE_DIFF_WANT"));
    let (total, mismatches, lifted, msg) = run_diff(cases_file, want_file);
    println!("{msg}");
    assert!(total > 0, "no cases in {}", cases_path.to_string_lossy());
    assert_eq!(mismatches, 0, "{msg}");
    assert_eq!(lifted, 0, "{msg}");
}

#[test]
fn diff_runs_synthetic_v1_cases() {
    let mut blk = vec![0u8; 0x90];
    blk[0..8].copy_from_slice(&0x2000_2000u64.to_le_bytes());
    let mut ctx = vec![0u8; 0xe0];
    ctx[0xd8..0xe0].copy_from_slice(&0x2000_0000u64.to_le_bytes());
    let mut vt = vec![0u8; 0x58];
    vt[0x28..0x30].copy_from_slice(&0x8002_a580u64.to_le_bytes());
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    let cases = format!(
        "C 80296c30\nR 0 20003000\nR 1 20001000\nR 2 feffffff\nR 3 0\n\
         M 20002000 {}\nM 20001000 {}\nM 20000000 {}\nM 20003000 {}\nX 1\nE\n",
        hex(&vt),
        hex(&ctx),
        hex(&[0x5a; 32]),
        hex(&blk),
    );
    let want = "C 80296c30\nX 1\nE\n";
    let (total, mismatches, lifted, msg) = run_diff(cases.as_bytes(), want.as_bytes());
    assert_eq!((total, mismatches, lifted), (1, 0, 0), "{msg}");
}

#[test]
fn diff_sets_guest_fpcr_from_f_line() {
    let mut blk = vec![0u8; 0x90];
    blk[0..8].copy_from_slice(&0x2000_2000u64.to_le_bytes());
    let mut ctx = vec![0u8; 0xe0];
    ctx[0xd8..0xe0].copy_from_slice(&0x2000_0000u64.to_le_bytes());
    let mut vt = vec![0u8; 0x58];
    vt[0x28..0x30].copy_from_slice(&0x8002_a580u64.to_le_bytes());
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    let mem_lines = format!(
        "M 20002000 {}\nM 20001000 {}\nM 20000000 {}\nM 20003000 {}\n",
        hex(&vt),
        hex(&ctx),
        hex(&[0x5a; 32]),
        hex(&blk),
    );
    let cases = format!(
        "C 80296c30\nF 3000000\nR 0 20003000\nR 1 20001000\nR 2 feffffff\nR 3 0\n{mem_lines}X 1\nE\n\
         C 80296c30\nR 0 20003000\nR 1 20001000\nR 2 feffffff\nR 3 0\n{mem_lines}X 1\nE\n",
    );
    let parsed = parse_cases(cases.as_bytes());
    assert_eq!(parsed.len(), 2);
    let mut seen_fpcr = Vec::new();
    for case in &parsed {
        let mut raw = guest::Ctx::zeroed();
        raw.x = case.regs;
        raw.vreg = case.vregs;
        raw.fpcr = case.fpcr;
        let _g = GuestCtx::new(&mut raw);
        seen_fpcr.push(raw.fpcr);
    }
    assert_eq!(seen_fpcr, [0x300_0000, 0]);
    let want = "C 80296c30\nX 1\nE\nC 80296c30\nX 1\nE\n";
    let (total, mismatches, lifted, msg) = run_diff(cases.as_bytes(), want.as_bytes());
    assert_eq!((total, mismatches, lifted), (2, 0, 0), "{msg}");
}

#[test]
fn diff_compares_d_and_q_lines() {
    use host_sys::gfx_engine::{MkwVkEngEvent, MkwVkEngRange};
    let t = Trace::new();
    let l = t.list_begin(&MkwVkEngListDesc::default());
    t.bind_program(l, 0x2000_4000, 0x20);
    t.bind_buffers(l, host_sys::gfx_engine::MKWVK_ENG_STORAGE, 5, 0, &[MkwVkEngRange {
        address: 0x3000_0000,
        size: 0x100,
    }]);
    t.dispatch(l, 2, 1, 1);
    t.barrier(l, 0xf);
    t.event_signal(l, &MkwVkEngEvent { address: 0x2000_7000, value: 1, mode: 2 });
    t.event_wait(l, &MkwVkEngEvent { address: 0x2000_7000, value: 1, mode: 0 });
    t.report_counter(l, 3, 0x7100_0000);
    t.copy_texture(l, 0x2000_8000, 0x2000_8100, &[1, 2, 3]);
    t.dispatch_indirect(l, 0x7200_0000);
    t.list_end(l);
    t.list_submit(l, 0x2000_b000);
    let got = t.case_block(0x8066_0320, l, &[], 0);
    let want_blocks = parse_wants(got.as_bytes());
    assert_eq!(want_blocks.len(), 1);
    assert_eq!(got, want_blocks[0]);
    assert!(got.contains("D 0 p=20004000 a=2,1,1,0"));
    assert!(got.contains("Q barrier f\n"));
    assert!(got.contains("Q signal 20007000 1 2\n"));
    assert!(got.contains("Q wait 20007000 1 0\n"));
    assert!(got.contains("Q counter 3 71000000\n"));
    assert!(got.contains("Q copy 20008000 20008100 "));
    assert!(got.contains("D 0 p=20004000 a=0,0,0,72000000"));
    assert!(got.contains("Q end\n"));
    assert!(got.contains("Q submit 2000b000\n"));
}

#[test]
fn diff_runs_compute_jump_sites() {
    let cmd = "00".repeat(64);
    let cases = format!(
        "C 8067da58\nR 0 20000000\nR 1 4\nR 2 1\nR 3 1\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067da70\nR 0 20000000\nR 1 21\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067de00\nR 0 20000000\nR 1 2\nR 2 1\nR 3 1\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067debc\nR 0 20000000\nR 1 1\nR 2 1\nR 3 1\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067e124\nR 0 20000000\nR 1 8\nR 2 3\nR 3 1\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067e160\nR 0 20000000\nR 1 111\nM 20000000 {cmd}\nX 0\nE\n\
         C 8067e208\nR 0 20000000\nR 1 1\nR 2 1\nR 3 1\nM 20000000 {cmd}\nX 0\nE\n"
    );
    let want = "\
        C 8067da58\nD 0 p=0 a=4,1,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n\
        C 8067da70\nQ barrier 21\nX 0\nE\n\
        C 8067de00\nD 0 p=0 a=2,1,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n\
        C 8067debc\nD 0 p=0 a=1,1,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n\
        C 8067e124\nD 0 p=0 a=8,3,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n\
        C 8067e160\nQ barrier 111\nX 0\nE\n\
        C 8067e208\nD 0 p=0 a=1,1,1,0 b=ef46db3751d8e999 pc=ef46db3751d8e999 ff=0 rt=0 vb=0 c=1\nX 0\nE\n";
    let (total, mismatches, lifted, msg) = run_diff(cases.as_bytes(), want.as_bytes());
    assert_eq!((total, mismatches, lifted), (7, 0, 0), "{msg}");
}
