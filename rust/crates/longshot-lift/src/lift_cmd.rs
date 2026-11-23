//! `longshot-lift lift`: the whole lift, from the game's image to gen/ ([`lift::whole`]; rust/README.md, "The gen/
//! folder"). The options:
//!
//! - `--work <dir>`: the folder holding `image/` (read) and `gen/` (written); or `--image <dir>` and `--gen <dir>`;
//! - `--repo <dir>`: the repository whose `host/` (HLE functions, entry hooks) and `host/game/` (site tables) the lift
//!   reads (`--host <dir>` and `--tables <dir>` name them one by one); `--exefs <dir>` or `--npdm <file>`: the game's
//!   `main.npdm`, for the boot constants;
//! - `--entries <file>` (more entries, hex a line), `--devirt <file>` (`<blr> <target>` a line);
//! - the guest profile: `--profile-generate`, or `--profile <file>` [`--hot-share F`] [`--hot-max N`];
//! - the IR: `--no-polls`, `--no-mark-bitmap`, `--sync-all-at-calls`, `--reg-calls` (direct calls pass guest registers in machine registers: llvm::regs), `--mark-each`, `--no-simplify`; `--split-over
//!   N` (a function of more mid IR instructions is split into pieces for the compiler; 0: none) and `--split-piece N`
//!   (about how many a piece holds);
//! - `--unit-cost N` (a unit's budget, `--hot-unit-cost N` a hot one's, `--cold-unit-cost N` a cold one's, 0: no cold
//!   units), `--jobs N`, `--store <dir>`, `--force`;
//! - `--json`: the events as JSON Lines;
//! - `--check-plan <lift_plan.txt>`: compare the discovery with an old checkout's plan, and
//!   stop (a parity check: nothing is written).
//!
//! gen/edits.txt lists each function the edits change, its edits' key and what changes it.

use build_core::report::{Format, Reporter};
use lift::whole::{self, LiftOptions, Profiling};
use std::path::PathBuf;
use std::process::ExitCode;

struct Args {
    o: LiftOptions,
    json: bool,
    check_plan: Option<PathBuf>,
}

fn parse(args: &[String]) -> Result<Args, String> {
    let mut o = LiftOptions::new(PathBuf::new(), PathBuf::new());
    let (mut work, mut repo, mut exefs) = (None::<PathBuf>, None::<PathBuf>, None::<PathBuf>);
    let (mut share, mut max, mut profile, mut generate) = (0.95, 4000, None::<PathBuf>, false);
    let (mut json, mut check_plan) = (false, None);
    let mut it = args.iter();
    while let Some(arg) = it.next() {
        let mut value = |what: &str| it.next().cloned().ok_or(format!("{arg} needs {what}"));
        let number = |v: String| v.parse::<u64>().map_err(|_| format!("{arg} needs a number"));
        let read = |e: build_core::Error| e.to_string();
        match arg.as_str() {
            "--work" => work = Some(value("a folder")?.into()),
            "--image" => o.image = value("a folder")?.into(),
            "--gen" => o.gen_dir = value("a folder")?.into(),
            "--repo" => repo = Some(value("a folder")?.into()),
            "--host" => o.host = Some(value("a folder")?.into()),
            "--tables" => o.tables = Some(value("a folder")?.into()),
            "--exefs" => exefs = Some(value("a folder")?.into()),
            "--npdm" => o.npdm = Some(value("a file")?.into()),
            "--entries" => o.entries = whole::read_entries(&PathBuf::from(value("a file")?)).map_err(read)?,
            "--devirt" => o.devirt = whole::read_pairs(&PathBuf::from(value("a file")?)).map_err(read)?,
            "--profile-generate" => generate = true,
            "--profile" => profile = Some(value("a file")?.into()),
            "--hot-share" => {
                share = value("a share")?.parse().map_err(|_| "--hot-share needs a number from 0 to 1")?;
                if !(0.0..=1.0).contains(&share) {
                    return Err("--hot-share needs a number from 0 to 1".into());
                }
            }
            "--hot-max" => max = number(value("a number")?)? as usize,
            "--no-polls" => o.codegen.polls = false,
            "--no-mark-bitmap" => o.codegen.mark_bitmap = false,
            "--sync-all-at-calls" => o.codegen.callee_saved = false,
            "--reg-calls" => o.codegen.reg_calls = true,
            "--mark-each" => o.mark_each = true,
            "--no-simplify" => o.no_simplify = true,
            "--split-over" => o.split.over = number(value("a number")?)? as usize,
            "--split-piece" => o.split.piece = number(value("a number")?)?.max(1) as usize,
            "--unit-cost" => o.sizing.budget = number(value("a number")?)?.max(1),
            "--hot-unit-cost" => o.sizing.hot_budget = number(value("a number")?)?.max(1),
            "--cold-unit-cost" => o.sizing.cold_budget = number(value("a number")?)?,
            "--jobs" => o.jobs = number(value("a number")?)?.max(1) as usize,
            "--store" => o.store = Some(value("a folder")?.into()),
            "--force" => o.force = true,
            "--json" => json = true,
            "--check-plan" => check_plan = Some(value("a file")?.into()),
            other => return Err(format!("unknown argument {other:?}")),
        }
    }
    if let Some(w) = work {
        if o.image.as_os_str().is_empty() {
            o.image = w.join("image");
        }
        if o.gen_dir.as_os_str().is_empty() {
            o.gen_dir = w.join("gen");
        }
    }
    if let Some(r) = repo {
        o.host.get_or_insert_with(|| r.join("host"));
        o.tables.get_or_insert_with(|| r.join("host").join("game"));
    }
    if let Some(e) = exefs {
        o.npdm.get_or_insert_with(|| e.join("main.npdm"));
    }
    if o.image.as_os_str().is_empty() || (o.gen_dir.as_os_str().is_empty() && check_plan.is_none()) {
        return Err("--work, or --image and --gen, are needed".into());
    }
    o.profiling = match (generate, profile) {
        (true, Some(_)) => return Err("--profile-generate and --profile: one or the other".into()),
        (true, None) => Profiling::Generate,
        (false, Some(path)) => Profiling::Use { path, share, max },
        (false, None) => Profiling::Off,
    };
    Ok(Args { o, json, check_plan })
}

/// The parity check: this checkout's discovery against an older checkout's lift plan.
fn check_plan(o: &LiftOptions, path: &std::path::Path) -> Result<bool, String> {
    let image = image::Image::load(&o.image).map_err(|e| e.to_string())?;
    let old = plan::Plan::load(path).map_err(|e| e.to_string())?;
    let new = whole::discover(o, &image).map_err(|e| e.to_string())?;
    let diff = plan::compare(&old, &new);
    let same = diff.is_empty() && old.hooks == new.hooks;
    if same {
        println!("check: the discovery is the plan's ({} functions)", new.functions.len());
    } else {
        print!("check: the discovery differs from the plan (first: the plan's; second: this one's):\n{diff}");
    }
    Ok(same)
}

/// The command; `args` are those after `lift`.
pub fn run(args: &[String]) -> ExitCode {
    let a = match parse(args) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("longshot-lift lift: {e}");
            return ExitCode::from(2);
        }
    };
    if let Some(p) = &a.check_plan {
        return match check_plan(&a.o, p) {
            Ok(true) => ExitCode::SUCCESS,
            Ok(false) => ExitCode::FAILURE,
            Err(e) => {
                eprintln!("longshot-lift lift: {e}");
                ExitCode::from(2)
            }
        };
    }
    let r = Reporter::stdout(if a.json { Format::Json } else { Format::Text });
    match whole::run(&a.o, &r) {
        Ok(_) => ExitCode::SUCCESS,
        Err(e) => {
            r.error(&e);
            ExitCode::FAILURE
        }
    }
}
