//! `longshot-lift emit --image <dir> --plan <file> --out <dir> [--only <file>] [--except <file>] [--per-unit N]
//! [--no-polls] [--no-mark-bitmap] [--mark-each] [--no-simplify]`: the plan's functions as LLVM IR, for the build to compile beside the old lifter's C.
//!
//! It writes `<out>/lifted_NNN.ll` (units of `--per-unit` functions, 4096 by default, by address: an unchanged run of
//! functions keeps its unit's text, so its object is reused) and `<out>/lifted.txt`, the entries it wrote, one hex
//! address a line: the old lifter leaves those out of its C. A function it cannot write yet (an instruction it does
//! not cover, C only the old lifter splices) is left to the old lifter, counted by why. `--only` and `--except` (files
//! of hex entries) narrow what it writes: to find, by halves, a function the two lifters disagree on. `--no-polls` and
//! `--no-mark-bitmap` are the build's RX_MARK_BITMAP=0 and `lift.py --no-polls`; `--mark-each` keeps every store's own
//! page mark (the old lifter's A64_MARK_EACH=1), where they are otherwise shared ([`passes::share_marks`]); `--no-simplify` writes the guest state's reads and writes as
//! the semantics made them ([`passes::simplify`]: to tell whether a difference comes from it).

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Instant;

struct Args {
    image: PathBuf,
    plan: PathBuf,
    out: PathBuf,
    only: Option<PathBuf>,
    except: Option<PathBuf>,
    per_unit: usize,
    mark_each: bool,
    no_simplify: bool,
    opts: llvm::Options,
}

fn parse(args: &[String]) -> Result<Args, String> {
    let mut a = Args {
        image: PathBuf::new(),
        plan: PathBuf::new(),
        out: PathBuf::new(),
        only: None,
        except: None,
        per_unit: 4096,
        mark_each: false,
        no_simplify: false,
        opts: llvm::Options::default(),
    };
    let mut it = args.iter();
    while let Some(arg) = it.next() {
        let mut value = |what: &str| it.next().cloned().ok_or(format!("{arg} needs {what}"));
        match arg.as_str() {
            "--image" => a.image = value("a folder")?.into(),
            "--plan" => a.plan = value("a file")?.into(),
            "--out" => a.out = value("a folder")?.into(),
            "--only" => a.only = Some(value("a file")?.into()),
            "--except" => a.except = Some(value("a file")?.into()),
            "--per-unit" => a.per_unit = value("a number")?.parse().map_err(|_| "--per-unit needs a number")?,
            "--no-polls" => a.opts.polls = false,
            "--no-mark-bitmap" => a.opts.mark_bitmap = false,
            "--mark-each" => a.mark_each = true,
            "--no-simplify" => a.no_simplify = true,
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    for (name, p) in [("--image", &a.image), ("--plan", &a.plan), ("--out", &a.out)] {
        if p.as_os_str().is_empty() {
            return Err(format!("{name} is required"));
        }
    }
    if a.per_unit == 0 {
        return Err("--per-unit must be at least 1".into());
    }
    Ok(a)
}

/// The hex entries listed in `path`, one a line (`#` comments and blank lines left out).
fn entries(path: &Path) -> Result<BTreeSet<u64>, String> {
    let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
    text.lines()
        .map(|l| l.split('#').next().unwrap_or("").trim())
        .filter(|l| !l.is_empty())
        .map(|l| u64::from_str_radix(l.trim_start_matches("0x"), 16).map_err(|_| format!("{}: {l:?}", path.display())))
        .collect()
}

/// The command; `args` are those after `emit`.
pub fn run(args: &[String]) -> ExitCode {
    match emit(args) {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("longshot-lift emit: {e}");
            ExitCode::FAILURE
        }
    }
}

fn emit(args: &[String]) -> Result<(), String> {
    let a = parse(args)?;
    let t0 = Instant::now();
    let image = image::Image::load(&a.image).map_err(|e| e.to_string())?;
    let plan = plan::Plan::load(&a.plan).map_err(|e| e.to_string())?;
    let only = a.only.as_deref().map(entries).transpose()?;
    let except = a.except.as_deref().map(entries).transpose()?.unwrap_or_default();
    let program = lift::Program::new(&image, &plan);
    std::fs::create_dir_all(&a.out).map_err(|e| format!("{}: {e}", a.out.display()))?;

    let mut why: BTreeMap<String, usize> = BTreeMap::new();
    let mut marks = passes::MarkStats::default();
    let mut simplified = passes::SimplifyStats::default();
    let mut written: Vec<u64> = Vec::new();
    let mut unit = llvm::Module::new(a.opts);
    let mut units = 0usize;
    let flush = |unit: llvm::Module, units: &mut usize| -> Result<(), String> {
        let path = a.out.join(format!("lifted_{:03}.ll", *units));
        std::fs::write(&path, unit.finish()).map_err(|e| format!("{}: {e}", path.display()))?;
        *units += 1;
        Ok(())
    };
    for &entry in plan.functions.keys() {
        if only.as_ref().is_some_and(|o| !o.contains(&entry)) || except.contains(&entry) {
            *why.entry("not selected (--only, --except)".into()).or_default() += 1;
            continue;
        }
        match program.lift(entry) {
            Ok(mut f) => {
                if !a.mark_each {
                    marks += passes::share_marks(&mut f);
                }
                if !a.no_simplify {
                    simplified += passes::simplify(&mut f);
                }
                f.verify().map_err(|e| format!("the IR of f_{entry:08x} is not valid: {e}"))?;
                unit.add(&f);
                written.push(entry);
                if unit.len() >= a.per_unit {
                    flush(std::mem::replace(&mut unit, llvm::Module::new(a.opts)), &mut units)?;
                }
            }
            Err(lift::Skip::Unsupported { what, .. }) => *why.entry(what.to_string()).or_default() += 1,
            Err(lift::Skip::OldOnly(reason)) => *why.entry(format!("old lifter only: {reason}")).or_default() += 1,
            Err(lift::Skip::NoFunction) => unreachable!("a plan's own function"),
        }
    }
    if !unit.is_empty() {
        flush(unit, &mut units)?;
    }
    // (a unit file left from a run that wrote more units is no part of this lift)
    for stale in units.. {
        let path = a.out.join(format!("lifted_{stale:03}.ll"));
        if !path.exists() {
            break;
        }
        std::fs::remove_file(&path).map_err(|e| format!("{}: {e}", path.display()))?;
    }
    let mut list = String::new();
    for e in &written {
        let _ = writeln!(list, "{e:x}");
    }
    let list_path = a.out.join("lifted.txt");
    std::fs::write(&list_path, list).map_err(|e| format!("{}: {e}", list_path.display()))?;

    let total = plan.functions.len();
    println!(
        "longshot-lift emit: {} of {total} functions in {units} units ({:.1}%), {:.1} s",
        written.len(),
        100.0 * written.len() as f64 / total.max(1) as f64,
        t0.elapsed().as_secs_f64()
    );
    println!(
        "  page marks: {} groups share one mark for {} of {} stores through a base register",
        marks.groups, marks.grouped, marks.stores
    );
    println!(
        "  simplified: {} reads forwarded, {} dead writes, {} dead values",
        simplified.forwarded, simplified.dead_writes, simplified.dead_values
    );
    let mut reasons: Vec<_> = why.into_iter().collect();
    reasons.sort_by_key(|(_, n)| std::cmp::Reverse(*n));
    for (what, n) in reasons {
        println!("  left to the old lifter: {n:>7}  {what}");
    }
    Ok(())
}
