//! The lifter's own key (`LIFTER_SOURCES`): a hash of the sources of every crate that shapes the lifted code (the
//! decoder, the semantics, the mid IR, the passes, the IR writer, the profile, this crate) and the runtime written
//! beside it, so a lift's cache is new exactly when the lifter is. Tests are left out: they change no output.

use std::path::{Path, PathBuf};

const CRATES: &[&str] = &["a64", "sem", "mir", "passes", "llvm", "profile", "plan", "image", "lift"];

fn files(dir: &Path, out: &mut Vec<PathBuf>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let p = e.path();
        let name = e.file_name().to_string_lossy().into_owned();
        if p.is_dir() {
            if name != "tests" {
                files(&p, out);
            }
        } else if name != "tests.rs" && (name.ends_with(".rs") || name.ends_with(".c") || name.ends_with(".h")) {
            out.push(p);
        }
    }
}

/// FNV-1a, 64 bits, from `seed`.
fn fnv(seed: u64, bytes: &[u8]) -> u64 {
    bytes.iter().fold(seed, |h, &b| (h ^ u64::from(b)).wrapping_mul(0x0100_0000_01b3))
}

fn main() {
    let here = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets it"));
    let crates = here.parent().expect("crates/").to_path_buf();
    let mut dirs: Vec<PathBuf> = CRATES.iter().map(|c| crates.join(c).join("src")).collect();
    dirs.push(crates.parent().expect("rust/").join("rt"));
    let mut all = Vec::new();
    for d in &dirs {
        println!("cargo:rerun-if-changed={}", d.display());
        files(d, &mut all);
    }
    let mut rel: Vec<(String, PathBuf)> = all
        .into_iter()
        .map(|p| (p.strip_prefix(&crates).unwrap_or(&p).to_string_lossy().replace('\\', "/"), p))
        .collect();
    rel.sort();
    let (mut a, mut b) = (0xcbf2_9ce4_8422_2325u64, 0x8422_2325_cbf2_9ce4u64);
    for (name, path) in &rel {
        println!("cargo:rerun-if-changed={}", path.display());
        let text = std::fs::read(path).expect("a source file");
        for part in [name.as_bytes(), &(text.len() as u64).to_le_bytes(), &text] {
            a = fnv(a, part);
            b = fnv(b, part);
        }
    }
    println!("cargo:rustc-env=LIFTER_SOURCES={a:016x}{b:016x}");
}
