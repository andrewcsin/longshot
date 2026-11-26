//! Makes the API's bindings from the schema (`game/modapi/schema/*.toml`): `$OUT_DIR/bindings.rs`, included by
//! `src/bindings.rs` (and `$OUT_DIR/permissions.rs`, their permissions alone, without the feature `runtime`), and the table of the system mods' folders (`game/mods`): `$OUT_DIR/system_mods.rs`, included by
//! `src/system.rs`; and the API's TypeScript declarations, `$OUT_DIR/longshot.d.ts`, which `src/bindings.rs` holds as
//! `DTS` for the mod tools (a mod's `types/`). The schema crate reads and checks both and writes them.
//!
//! The system mods' table covers their compiled screen effects (`gen/shaders/mods`), so this first makes Longshot's
//! compiled shaders current with the pinned glslang (`scripts/shaders.py all --pinned`: nothing written when its
//! STAMP says they are), and a plain `cargo build` after `mise install` just works. With no pinned glslang, a tools or
//! tests build leaves the system mods whose effects are not compiled out of the table (the game trusts none of that
//! name) and says so in one warning; a game build (`--profile game`, or `LONGSHOT_REQUIRE_SHADERS=1`) needs them and
//! stops.

use std::path::{Path, PathBuf};

fn main() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR"));
    let root = manifest.join("../../..");
    let dir = root.join("game/modapi");
    println!("cargo::rerun-if-changed={}", dir.display());
    // (a system mod's files are in its tree hash: any change makes the table again)
    println!("cargo::rerun-if-changed={}", root.join("game/mods").display());
    // (and their compiled screen effects, scripts/shaders.py's: in the hash too)
    println!("cargo::rerun-if-changed={}", root.join(schema::system_mods::COMPILED_DIR).display());
    // (what the compile reads and writes: it runs again only when one changes)
    for rel in ["scripts/shaders.py", "gpu/vk/shaders", "gpu/vk/host_shaders", "gen/shaders/STAMP"] {
        println!("cargo::rerun-if-changed={}", root.join(rel).display());
    }
    println!("cargo::rerun-if-env-changed=LONGSHOT_GLSLANG");
    println!("cargo::rerun-if-env-changed=LONGSHOT_REQUIRE_SHADERS");
    let out = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR"));
    let game = std::env::var("LONGSHOT_REQUIRE_SHADERS").is_ok_and(|v| v == "1")
        || schema::system_mods::game_profile(&out.to_string_lossy());
    let compiled = compile_shaders(&root);
    let schema = match schema::Schema::load(&root) {
        Ok(s) => s,
        Err(e) => panic!("the mod API's schema: {e}"),
    };
    std::fs::write(out.join("bindings.rs"), schema::emit::rust(&schema)).expect("bindings.rs is written");
    // (without the feature `runtime`, the manifest's reader alone: the permissions' part of the bindings)
    std::fs::write(out.join("permissions.rs"), schema::emit::rust_permissions(&schema))
        .expect("permissions.rs is written");
    // (a game build is never made with a system mod left out: its compiled effects must be there)
    let (table, left) = match schema::emit::system_mods_rust_leaving(&schema, !game && !compiled) {
        Ok(t) => t,
        Err(e) => panic!("the system mods' table: {e}"),
    };
    if !left.is_empty() {
        println!(
            "cargo::warning=no glslang {}: the system mods {} are left out of the table (not trusted) in this build; \
             `mise install` then `mise run shaders` compiles their screen effects",
            schema::system_mods::PINNED_GLSLANG,
            left.join(", ")
        );
    }
    std::fs::write(out.join("system_mods.rs"), table).expect("system_mods.rs is written");
    let dts = match schema::emit::dts(&schema) {
        Ok(t) => t,
        Err(e) => panic!("the API's declarations: {e}"),
    };
    std::fs::write(out.join("longshot.d.ts"), dts).expect("longshot.d.ts is written");
}

/// Longshot's compiled shaders made current (`scripts/shaders.py all --pinned`): `true` when they were (or already
/// were), `false` when there is no pinned glslang or no Python. A shader that does not compile stops the build.
fn compile_shaders(root: &Path) -> bool {
    let python = if cfg!(windows) { "python" } else { "python3" };
    let status = std::process::Command::new(python)
        .args(["-I", "-B", "scripts/shaders.py", "all", "--pinned"])
        .current_dir(root)
        .stdout(std::process::Stdio::null())
        .status();
    match status {
        Ok(s) if s.success() => true,
        Ok(s) if s.code() == Some(3) => false,
        Ok(s) => panic!("scripts/shaders.py all failed ({s}): Longshot's shaders do not compile"),
        Err(_) => false,
    }
}
