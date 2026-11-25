//! What a release carries, embedded in the program: the sources (crate build_driver::sources), the pack
//! `LONGSHOT_SOURCES` names, made by `longshot-builder dev release sources`; and the game's Rust built from them for the
//! program's own platform (build-compile's `rust`), the `liblongshot_rs.a` `LONGSHOT_GAME_RUST` names, compressed here
//! (one zstd frame), with Rust's name of its target: the program's own, or `LONGSHOT_GAME_RUST_TARGET`'s (a
//! developer's test of another platform's library). Each is none when its variable is unset (a developer's build).

use std::path::PathBuf;

/// `var`'s file, canonical (cargo told to run this again when it changes), or `None` when the variable is unset.
fn named(var: &str) -> Option<PathBuf> {
    println!("cargo:rerun-if-env-changed={var}");
    let value = std::env::var(var).ok().filter(|v| !v.trim().is_empty())?;
    let path = std::fs::canonicalize(value.trim()).unwrap_or_else(|e| panic!("{var} names a file: {e}"));
    println!("cargo:rerun-if-changed={}", path.display());
    Some(path)
}

fn main() {
    let out = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR"));
    let mut code = match named("LONGSHOT_SOURCES") {
        Some(path) => {
            format!("/// The sources this release carries.\npub static SOURCES: &[u8] = include_bytes!({path:?});\n")
        }
        None => "/// None: a developer's build.\npub static SOURCES: &[u8] = &[];\n".to_string(),
    };
    code.push_str(&match named("LONGSHOT_GAME_RUST") {
        Some(path) => {
            let raw = std::fs::read(&path).unwrap_or_else(|e| panic!("LONGSHOT_GAME_RUST: {e}"));
            let zst = out.join("game_rust.zst");
            let packed = ruzstd::encoding::compress_to_vec(&raw[..], ruzstd::encoding::CompressionLevel::Fastest);
            std::fs::write(&zst, packed).expect("OUT_DIR is writable");
            format!(
                "/// The game's Rust this release carries, compressed.\npub static GAME_RUST: &[u8] = include_bytes!({zst:?});\n"
            )
        }
        None => "/// None: a developer's build.\npub static GAME_RUST: &[u8] = &[];\n".to_string(),
    });
    println!("cargo:rerun-if-env-changed=LONGSHOT_GAME_RUST_TARGET");
    let triple = std::env::var("LONGSHOT_GAME_RUST_TARGET")
        .ok()
        .filter(|v| !v.trim().is_empty())
        .unwrap_or_else(|| std::env::var("TARGET").expect("cargo sets TARGET"));
    code.push_str(&format!(
        "/// Rust's name of the target the game's Rust was built for.\npub static GAME_RUST_TARGET: &str = {:?};\n",
        triple.trim()
    ));
    std::fs::write(out.join("sources.rs"), code).expect("OUT_DIR is writable");
}
