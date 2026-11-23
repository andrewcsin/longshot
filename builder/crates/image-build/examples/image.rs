//! The image of an exefs, for a parity check against an image the old builder wrote.
//!
//! `cargo run --release --example image -- <exefs> <out dir> [--like <old image.json>] [--patches <json>]`
//!
//! `--like`: the ASLR offset and the HLE set taken from an old image.json (its base, and its hooks' symbols less its
//! unresolved imports), so the two can be compared byte for byte.

use std::collections::BTreeSet;
use std::path::PathBuf;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let mut args = std::env::args().skip(1);
    let (exefs, out) = (PathBuf::from(args.next().ok_or("exefs")?), PathBuf::from(args.next().ok_or("out")?));
    let mut opts = image_build::Options::default();
    let mut files = Vec::new();
    while let Some(a) = args.next() {
        let v = args.next().ok_or("a value")?;
        match a.as_str() {
            "--like" => {
                let old: serde_json::Value = serde_json::from_slice(&std::fs::read(&v)?)?;
                opts.aslr = old["base"].as_u64().ok_or("base")? - image_build::CODE_39BIT;
                let unresolved: BTreeSet<String> =
                    old["unresolved"].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
                opts.hle = old["hooks"]
                    .as_array()
                    .ok_or("hooks")?
                    .iter()
                    .filter_map(|h| h["sym"].as_str().map(str::to_string))
                    .filter(|s| !unresolved.contains(s))
                    .collect();
            }
            "--patches" => files = game_files::patches::from_json(&std::fs::read(&v)?)?,
            _ => return Err(format!("unknown option {a}").into()),
        }
    }
    let t = std::time::Instant::now();
    let img = image_build::build_from_exefs(&exefs, &files, &opts)?;
    let built = t.elapsed();
    img.write(&out)?;
    println!(
        "{} modules, {:#x}..{:#x}, {} hooks, {} trampolines, {} unresolved; built in {:.2}s, written in {:.2}s",
        img.modules.len(),
        img.base,
        img.end,
        img.hooks.len(),
        img.trampolines(),
        img.unresolved.len(),
        built.as_secs_f64(),
        (t.elapsed() - built).as_secs_f64()
    );
    Ok(())
}
