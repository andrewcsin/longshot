//! `longshot-lift sites --image <dir> --plan <lift_plan.txt> --tables <host/game> [--check]`: the build's hook sites
//! read, resolved and placed over the image and the lift plan's functions, a line each. `--check` compares each
//! placement with the plan's `site` record (the old lifter's, nx2/lift_plan.py) and exits 1 naming each difference.

use image::Image;
use plan::{Plan, SiteRecord};
use std::collections::BTreeMap;
use std::path::PathBuf;
use std::process::ExitCode;

const USAGE: &str = "usage: longshot-lift sites --image <dir> --plan <lift_plan.txt> --tables <host/game> [--check]";

struct Args {
    image: PathBuf,
    plan: PathBuf,
    tables: PathBuf,
    check: bool,
}

fn parse(args: &[String]) -> Result<Args, String> {
    let (mut image, mut plan, mut tables, mut check) = (None, None, None, false);
    let mut it = args.iter();
    while let Some(a) = it.next() {
        let slot = match a.as_str() {
            "--check" => {
                check = true;
                continue;
            }
            "--image" => &mut image,
            "--plan" => &mut plan,
            "--tables" => &mut tables,
            other => return Err(format!("unknown argument {other}")),
        };
        *slot = Some(PathBuf::from(it.next().ok_or_else(|| format!("{a} needs a path"))?));
    }
    match (image, plan, tables) {
        (Some(image), Some(plan), Some(tables)) => Ok(Args { image, plan, tables, check }),
        _ => Err("--image, --plan and --tables are each needed".into()),
    }
}

/// The differences between the placements and the plan's records, a line each (none: they agree).
fn compare(ours: &[SiteRecord], theirs: &[SiteRecord]) -> Vec<String> {
    let old: BTreeMap<&str, &SiteRecord> = theirs.iter().map(|r| (r.name.as_str(), r)).collect();
    let new: BTreeMap<&str, &SiteRecord> = ours.iter().map(|r| (r.name.as_str(), r)).collect();
    let mut out = Vec::new();
    for (name, r) in &new {
        let Some(o) = old.get(name) else {
            out.push(format!("{name}: placed here, not in the plan"));
            continue;
        };
        let mut say = |what: &str, a: String, b: String| {
            if a != b {
                out.push(format!("{name}: {what} {a} here, {b} in the plan"));
            }
        };
        say("ident", r.ident.clone(), o.ident.clone());
        say("form", r.form.clone(), o.form.clone());
        say("function", format!("{:#x}", r.entry), format!("{:#x}", o.entry));
        say("instruction", format!("{:#x}", r.pc), format!("{:#x}", o.pc));
        say("fields", format!("{:?}", r.fields), format!("{:?}", o.fields));
    }
    out.extend(old.keys().filter(|n| !new.contains_key(*n)).map(|n| format!("{n}: in the plan, not placed here")));
    let order = |rs: &[SiteRecord]| rs.iter().map(|r| r.name.clone()).collect::<Vec<_>>();
    if out.is_empty() && order(ours) != order(theirs) {
        out.push("the sites are in another order than the plan's".into());
    }
    out
}

/// Runs the command on its arguments (after `sites`).
pub fn run(args: &[String]) -> ExitCode {
    let args = match parse(args) {
        Ok(a) => a,
        Err(e) => {
            eprintln!("longshot-lift sites: {e}\n{USAGE}");
            return ExitCode::from(2);
        }
    };
    let image = match Image::load(&args.image) {
        Ok(i) => i,
        Err(e) => {
            eprintln!("longshot-lift sites: {}: {e}", args.image.display());
            return ExitCode::FAILURE;
        }
    };
    let plan = match Plan::load(&args.plan) {
        Ok(p) => p,
        Err(e) => {
            eprintln!("longshot-lift sites: {}: {e}", args.plan.display());
            return ExitCode::FAILURE;
        }
    };
    let placement = match sites::apply(&sites::Tables::new(&args.tables), &image, &plan) {
        Ok(Some((_, p))) => p,
        Ok(None) => {
            println!("hooks: no site table for this build: nothing placed");
            return if args.check && !plan.sites.is_empty() { ExitCode::FAILURE } else { ExitCode::SUCCESS };
        }
        Err(e) => {
            eprintln!("{e}");
            return ExitCode::FAILURE;
        }
    };
    for line in &placement.log {
        println!("{line}");
    }
    if !args.check {
        return ExitCode::SUCCESS;
    }
    let ours: Vec<SiteRecord> = placement.sites.iter().map(sites::Placed::record).collect();
    let diff = compare(&ours, &plan.sites);
    if diff.is_empty() {
        println!("check: all {} site(s) match the plan's records", ours.len());
        ExitCode::SUCCESS
    } else {
        for d in &diff {
            eprintln!("check: {d}");
        }
        eprintln!("check: {} difference(s) from the plan", diff.len());
        ExitCode::FAILURE
    }
}
