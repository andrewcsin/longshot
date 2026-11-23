//! `longshot-lift`: the lifter's command (rust/README.md).
//!
//! - `discover`: the image's functions, compared with the old lifter's plan (discover.rs);
//! - `sites`: the build's hook sites, read, resolved and placed over the image's own discovery (sites_cmd.rs);
//! - `lift`: the whole lift, from the image to gen/ (lift_cmd.rs, the `lift` crate's `whole`);
//! - `profile`: a run's counts as a guest profile (profile_cmd.rs);
//! - `words`: single instructions as functions, for the semantics check (words.rs);
//! - `decode <hex word> ...`: each instruction word as the decoder sees it.

use std::process::ExitCode;

mod discover;
mod lift_cmd;
mod profile_cmd;
mod sites_cmd;
mod words;

const USAGE: &str = "usage: longshot-lift discover --image <dir> [--plan <file>] [--check] [--plan-inputs]
       longshot-lift sites --image <dir> --tables <host/game>
       longshot-lift lift (--work <dir> | --image <dir> --gen <dir>) [--repo <dir> | --host <dir> --tables <dir>]
                          [--exefs <dir> | --npdm <file>] [--entries <file>] [--devirt <file>]
                          [--profile-generate | --profile <file> [--hot-share F] [--hot-max N]]
                          [--no-polls] [--no-mark-bitmap] [--sync-all-at-calls] [--reg-calls] [--mark-each] [--no-simplify]
                          [--split-over N] [--split-piece N] [--unit-cost N] [--hot-unit-cost N] [--cold-unit-cost N]
                          [--jobs N] [--store <dir>] [--force]
                          [--json] [--check-plan <lift_plan.txt>]
       longshot-lift profile --map <profile_map.txt> --raw <counts> ... [--into <profile>] --out <profile>
       longshot-lift words --in <file> --pc <hex> --out <file.ll> --list <file>
       longshot-lift decode <hex word> ...
       longshot-lift --version";

fn decode(words: &[String]) -> ExitCode {
    let mut ok = true;
    for a in words {
        let Ok(w) = u32::from_str_radix(a.trim_start_matches("0x"), 16) else {
            eprintln!("longshot-lift: not a hex word: {a}");
            ok = false;
            continue;
        };
        match a64::decode(w) {
            Some(insn) => println!("{w:08x}  {insn}  {:?}", insn.flow()),
            None => println!("{w:08x}  (unallocated)"),
        }
    }
    if ok { ExitCode::SUCCESS } else { ExitCode::FAILURE }
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("discover") => discover::run(&args[1..]),
        Some("sites") => sites_cmd::run(&args[1..]),
        Some("lift") => lift_cmd::run(&args[1..]),
        Some("words") => words::run(&args[1..]),
        Some("profile") => profile_cmd::run(&args[1..]),
        Some("decode") if args.len() > 1 => decode(&args[1..]),
        Some("--version") => {
            println!("longshot-lift {}", env!("CARGO_PKG_VERSION"));
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!("{USAGE}");
            ExitCode::from(2)
        }
    }
}
