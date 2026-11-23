//! `longshot-lift emit --image <dir> --plan <file> --out <dir> [--only <file>] [--except <file>] [--per-unit N]
//! [--no-polls] [--no-mark-bitmap] [--mark-each] [--no-simplify] [--profile-generate | --profile <file>
//! [--hot-share F] [--hot-max N]]`: the plan's functions as LLVM IR, for the build to compile beside the old lifter's C.
//!
//! It writes `<out>/lifted_NNN.ll` (units of `--per-unit` functions, 4096 by default, by address: an unchanged run of
//! functions keeps its unit's text, so its object is reused) and `<out>/lifted.txt`, the entries it wrote, one hex
//! address a line: the old lifter leaves those out of its C. A function it cannot write yet (an instruction it does
//! not cover, C only the old lifter splices) is left to the old lifter, counted by why. `--only` and `--except` (files
//! of hex entries) narrow what it writes: to find, by halves, a function the two lifters disagree on. `--no-polls` and
//! `--no-mark-bitmap` are the build's RX_MARK_BITMAP=0 and `lift.py --no-polls`; `--mark-each` keeps every store's own
//! page mark (the old lifter's A64_MARK_EACH=1), where they are otherwise shared ([`passes::share_marks`]);
//! `--no-simplify` writes the guest state's reads and writes as the semantics made them ([`passes::simplify`]: to
//! tell whether a difference comes from it); `--sync-all-at-calls` reloads X19 to X29 and SP after a guest call too,
//! where they are otherwise taken as the calling convention gives them back.
//!
//! The guest profile (the `profile` crate):
//! - `--profile-generate`: every unit counts its blocks and branches, and `<out>/profile_map.txt` says what each
//!   counter is (a run with HOS_GUEST_PROFILE writes the counts; `longshot-lift profile` makes them a profile);
//! - `--profile <file>`: branch weights and entry counts from it, the functions it says never ran `cold`, and the
//!   hottest functions (those that ran most, together `--hot-share` of all it counted, 0.95 by default, at most
//!   `--hot-max`, 4000) in `<out>/lifted_hot_NNN.ll` units of 256, which the build compiles at the hot code's level.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write as _;
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Instant;

/// What the guest profile does in this lift.
enum Profiling {
    Off,
    Generate,
    Use { profile: profile::Profile, share: f64, max: usize },
}

struct Args {
    image: PathBuf,
    plan: PathBuf,
    out: PathBuf,
    only: Option<PathBuf>,
    except: Option<PathBuf>,
    per_unit: usize,
    mark_each: bool,
    no_simplify: bool,
    profiling: Profiling,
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
        profiling: Profiling::Off,
        opts: llvm::Options::default(),
    };
    let (mut share, mut max, mut use_profile) = (0.95, 4000, None);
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
            "--sync-all-at-calls" => a.opts.callee_saved = false,
            "--mark-each" => a.mark_each = true,
            "--no-simplify" => a.no_simplify = true,
            "--profile-generate" => a.profiling = Profiling::Generate,
            "--profile" => use_profile = Some(PathBuf::from(value("a file")?)),
            "--hot-share" => {
                share = value("a share")?.parse().map_err(|_| "--hot-share needs a number from 0 to 1")?;
                if !(0.0..=1.0).contains(&share) {
                    return Err("--hot-share needs a number from 0 to 1".into());
                }
            }
            "--hot-max" => max = value("a number")?.parse().map_err(|_| "--hot-max needs a number")?,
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
    if let Some(path) = use_profile {
        if matches!(a.profiling, Profiling::Generate) {
            return Err("--profile-generate and --profile: one or the other".into());
        }
        let profile = profile::Profile::load(&path).map_err(|e| e.to_string())?;
        a.profiling = Profiling::Use { profile, share, max };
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

/// One stream of units (`<prefix>_NNN.ll`): functions go in in order, a unit is written each `per_unit`.
struct Units<'a> {
    out: &'a Path,
    prefix: &'static str,
    per_unit: usize,
    opts: llvm::Options,
    instrument: bool,
    cur: llvm::Module,
    written: usize,
    map: BTreeMap<String, Vec<profile::Counted>>,
}

impl<'a> Units<'a> {
    fn new(out: &'a Path, prefix: &'static str, per_unit: usize, opts: llvm::Options, instrument: bool) -> Units<'a> {
        let cur = Units::module(prefix, 0, opts, instrument);
        Units { out, prefix, per_unit, opts, instrument, cur, written: 0, map: BTreeMap::new() }
    }

    fn name(prefix: &str, n: usize) -> String {
        format!("{prefix}_{n:03}")
    }

    fn module(prefix: &str, n: usize, opts: llvm::Options, instrument: bool) -> llvm::Module {
        if instrument { llvm::Module::instrumented(opts, &Units::name(prefix, n)) } else { llvm::Module::new(opts) }
    }

    fn add(&mut self, f: &mir::Function, runs: llvm::Runs<'_>) -> Result<(), String> {
        self.cur.add_with(f, runs);
        if self.cur.len() >= self.per_unit {
            self.flush()?;
        }
        Ok(())
    }

    fn flush(&mut self) -> Result<(), String> {
        let next = Units::module(self.prefix, self.written + 1, self.opts, self.instrument);
        let unit = std::mem::replace(&mut self.cur, next);
        let name = Units::name(self.prefix, self.written);
        if self.instrument {
            self.map.insert(name.clone(), unit.counted().to_vec());
        }
        let path = self.out.join(format!("{name}.ll"));
        std::fs::write(&path, unit.finish()).map_err(|e| format!("{}: {e}", path.display()))?;
        self.written += 1;
        Ok(())
    }

    /// The last unit written, and the units an earlier lift wrote beyond these removed: how many it wrote.
    fn finish(mut self) -> Result<(usize, BTreeMap<String, Vec<profile::Counted>>), String> {
        if !self.cur.is_empty() {
            self.flush()?;
        }
        for stale in self.written.. {
            let path = self.out.join(format!("{}.ll", Units::name(self.prefix, stale)));
            if !path.exists() {
                break;
            }
            std::fs::remove_file(&path).map_err(|e| format!("{}: {e}", path.display()))?;
        }
        Ok((self.written, self.map))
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
    let build = image.modules().iter().find(|m| m.name == "main").map(|m| m.build_id.clone()).unwrap_or_default();
    let hash_of = |entry: u64| -> u64 {
        let words = plan.functions[&entry].pcs().map(|pc| image.insn(pc).unwrap_or(0));
        profile::code_hash(words)
    };

    // (with a profile: the functions that ran most, hottest first, until they hold the share of everything counted)
    let hot: BTreeSet<u64> = match &a.profiling {
        Profiling::Use { profile, share, max } => {
            let mut ranked: Vec<(u64, u64)> = plan
                .functions
                .keys()
                .filter_map(|&e| profile.function(e, hash_of(e)).map(|f| (f.weight(), e)))
                .filter(|&(w, _)| w > 0)
                .collect();
            ranked.sort_by_key(|&(w, e)| (std::cmp::Reverse(w), e));
            let total: u64 = ranked.iter().map(|&(w, _)| w).sum();
            let (mut sum, mut hot) = (0u64, BTreeSet::new());
            for &(w, e) in &ranked {
                if hot.len() >= *max || (sum as f64) >= share * total as f64 {
                    break;
                }
                sum += w;
                hot.insert(e);
            }
            hot
        }
        _ => BTreeSet::new(),
    };

    let instrument = matches!(a.profiling, Profiling::Generate);
    let mut regular = Units::new(&a.out, "lifted", a.per_unit, a.opts, instrument);
    let mut hot_units = Units::new(&a.out, "lifted_hot", 256, a.opts, instrument);
    let mut why: BTreeMap<String, usize> = BTreeMap::new();
    let mut marks = passes::MarkStats::default();
    let mut simplified = passes::SimplifyStats::default();
    let (mut written, mut cold) = (Vec::new(), 0usize);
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
                let hash = hash_of(entry);
                let runs = match &a.profiling {
                    Profiling::Use { profile, .. } => llvm::Runs {
                        hash,
                        counts: profile.function(entry, hash),
                        cold: profile.never_ran(&build, entry, hash),
                    },
                    _ => llvm::Runs { hash, ..llvm::Runs::default() },
                };
                cold += usize::from(runs.cold);
                if hot.contains(&entry) {
                    hot_units.add(&f, runs)?
                } else {
                    regular.add(&f, runs)?
                }
                written.push(entry);
            }
            Err(lift::Skip::Unsupported { what, .. }) => *why.entry(what.to_string()).or_default() += 1,
            Err(lift::Skip::OldOnly(reason)) => *why.entry(format!("old lifter only: {reason}")).or_default() += 1,
            Err(lift::Skip::NoFunction) => unreachable!("a plan's own function"),
        }
    }
    let (units, mut map) = regular.finish()?;
    let (hot_n, hot_map) = hot_units.finish()?;
    map.extend(hot_map);
    if instrument {
        let path = a.out.join("profile_map.txt");
        let text = profile::Map { build: build.clone(), units: map }.to_text();
        std::fs::write(&path, text).map_err(|e| format!("{}: {e}", path.display()))?;
    } else {
        let _ = std::fs::remove_file(a.out.join("profile_map.txt"));
    }
    let mut list = String::new();
    for e in &written {
        let _ = writeln!(list, "{e:x}");
    }
    let list_path = a.out.join("lifted.txt");
    std::fs::write(&list_path, list).map_err(|e| format!("{}: {e}", list_path.display()))?;

    let total = plan.functions.len();
    println!(
        "longshot-lift emit: {} of {total} functions in {} units ({:.1}%), {:.1} s",
        written.len(),
        units + hot_n,
        100.0 * written.len() as f64 / total.max(1) as f64,
        t0.elapsed().as_secs_f64()
    );
    match &a.profiling {
        Profiling::Off => {}
        Profiling::Generate => println!("  guest profile: every block and branch counted (profile_map.txt)"),
        Profiling::Use { profile, .. } => println!(
            "  guest profile ({} functions, build {}): {} hot in {hot_n} units, {cold} cold",
            profile.functions.len(),
            if profile.build == build { "the same" } else { "another" },
            hot.len()
        ),
    }
    println!(
        "  page marks: {} groups share one mark for {} of {} stores through a base register",
        marks.groups, marks.grouped, marks.stores
    );
    println!(
        "  simplified: {} reads forwarded, {} pure ops shared, {} dead writes, {} dead values",
        simplified.forwarded, simplified.shared, simplified.dead_writes, simplified.dead_values
    );
    let mut reasons: Vec<_> = why.into_iter().collect();
    reasons.sort_by_key(|(_, n)| std::cmp::Reverse(*n));
    for (what, n) in reasons {
        println!("  left to the old lifter: {n:>7}  {what}");
    }
    Ok(())
}
