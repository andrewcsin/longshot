//! The lifter's own key (`LIFTER_SOURCES`): a hash of the sources of every crate that shapes the lifted code (the
//! decoder, the semantics, the mid IR, the passes, the IR writer, the profile, this crate, the edits' lowering) and the runtime written
//! beside it, so a lift's cache is new exactly when the lifter is; and `EDITS_SOURCES`, a hash of the edits and sites crates (the
//! patches, the sites' placement and code), which the whole lift's key holds. Tests are left out: they change no output.

use std::path::{Path, PathBuf};

const CRATES: &[&str] = &["a64", "sem", "mir", "passes", "llvm", "profile", "plan", "image", "lift"];
/// Single files of other crates: the edits' translation into mid IR (code.rs: statements and wrappers). (What the edits are, each site's code and each
/// patch's, is in each function's own key, FunctionEdits::key: one patch changed is not a new lifter.)
const FILES: &[&str] = &["edits/src/code.rs"];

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

/// The hash of these files (named by their paths from `crates`), each a rerun trigger.
fn hash(crates: &Path, all: Vec<PathBuf>) -> String {
    let mut rel: Vec<(String, PathBuf)> = all
        .into_iter()
        .map(|p| (p.strip_prefix(crates).unwrap_or(&p).to_string_lossy().replace('\\', "/"), p))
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
    format!("{a:016x}{b:016x}")
}

fn main() {
    let here = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets it"));
    let crates = here.parent().expect("crates/").to_path_buf();
    let mut dirs: Vec<PathBuf> = CRATES.iter().map(|c| crates.join(c).join("src")).collect();
    dirs.push(crates.parent().expect("rust/").join("rt"));
    let mut all: Vec<PathBuf> = FILES.iter().map(|f| crates.join(f)).collect();
    for d in &dirs {
        println!("cargo:rerun-if-changed={}", d.display());
        files(d, &mut all);
    }
    println!("cargo:rustc-env=LIFTER_SOURCES={}", hash(&crates, all));
    // (the edits' data, compiled in: the patches, each site form's code. A change of them is a lift to do, not a new
    // lifter: the functions' own keys then say which units it changes)
    let mut edits = Vec::new();
    for c in ["edits", "sites"] {
        let dir = crates.join(c).join("src");
        println!("cargo:rerun-if-changed={}", dir.display());
        files(&dir, &mut edits);
    }
    println!("cargo:rustc-env=EDITS_SOURCES={}", hash(&crates, edits));
}
