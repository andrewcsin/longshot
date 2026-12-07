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
use crate::engine::Backend;
use crate::trace::Trace;

/// Build `e0f3ccfa`'s named locations for the four functions in `binds`.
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
}

struct Case {
    fn_addr: u64,
    regs: [u64; 32],
    vregs: [[u64; 2]; 32],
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
                cur = Some(Case { fn_addr, regs: [0; 32], vregs: [[0; 2]; 32], mem: Vec::new(), x0: 0 });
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

fn run_diff<R1: BufRead, R2: BufRead>(cases_reader: R1, want_reader: R2) -> (usize, usize, usize, String) {
    let cases = parse_cases(cases_reader);
    let wants = parse_wants(want_reader);
    assert_eq!(cases.len(), wants.len(), "case count ({}) != want block count ({})", cases.len(), wants.len());

    let locs = E0Locations;
    let mut total = 0usize;
    let mut mismatches = 0usize;
    let mut lifted = 0usize;
    let mut by_fn: BTreeMap<u64, Stats> = BTreeMap::new();

    for (idx, (case, want)) in cases.iter().zip(wants.iter()).enumerate() {
        total += 1;
        let st = by_fn.entry(case.fn_addr).or_insert(Stats { cases: 0, mismatches: 0, lifted: 0 });
        st.cases += 1;

        fake::reset();
        let regions = merge_regions(&case.mem);
        for (addr, data) in &regions {
            fake::map(*addr, data.len());
            fake::write(*addr, data);
        }

        let mut raw = guest::Ctx::zeroed();
        raw.x = case.regs;
        raw.vreg = case.vregs;

        let trace = Trace::new();
        let list = trace.list_begin(&MkwVkEngListDesc::default());
        let outcome = {
            let mut g = GuestCtx::new(&mut raw);
            match case.fn_addr {
                0x8029_6c30 => binds::bind_block(&mut g, &trace, list, &locs),
                0x801a_2d70 => binds::bind_block_listed(&mut g, &trace, list, &locs),
                0x801a_6a40 => binds::bind_block_shader(&mut g, &trace, list, &locs),
                0x802a_67c0 => binds::bind_texture(&mut g, &trace, list),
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
