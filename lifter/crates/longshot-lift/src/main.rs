//! `longshot-lift`: the lifter's command. For now it has two tools: `decode <word> ...` prints each instruction word
//! (hex, as the instruction reads, e.g. 8b020020) as the decoder sees it; `sites` places the build's hook sites
//! ([`sites_cmd`]). The lift itself comes with discovery and the mid IR (lifter/README.md).

mod sites_cmd;

use std::process::ExitCode;

mod discover;

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("discover") => discover::run(&args[1..]),
        Some("decode") if args.len() > 1 => {
            let mut ok = true;
            for a in &args[1..] {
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
        Some("sites") => sites_cmd::run(&args[1..]),
        Some("--version") => {
            println!("longshot-lift {}", env!("CARGO_PKG_VERSION"));
            ExitCode::SUCCESS
        }
        _ => {
            eprintln!(
                "usage: longshot-lift decode <hex word> ...   |   longshot-lift sites ...   |   longshot-lift --version"
            );
            ExitCode::from(2)
        }
    }
}
