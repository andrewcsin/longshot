//! Makes the API's bindings from the schema (`game/modapi/schema/*.toml`): `$OUT_DIR/bindings.rs`, included by
//! `src/bindings.rs` (and `$OUT_DIR/permissions.rs`, their permissions alone, without the feature `runtime`), and the table of the system mods' folders (`game/mods`): `$OUT_DIR/system_mods.rs`, included by
//! `src/system.rs`; and the API's TypeScript declarations, `$OUT_DIR/longshot.d.ts`, which `src/bindings.rs` holds as
//! `DTS` for the mod tools (a mod's `types/`). The schema crate reads and checks both and writes them.

use std::path::PathBuf;

fn main() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR"));
    let root = manifest.join("../../..");
    let dir = root.join("game/modapi");
    println!("cargo::rerun-if-changed={}", dir.display());
    // (a system mod's files are in its tree hash: any change makes the table again)
    println!("cargo::rerun-if-changed={}", root.join("game/mods").display());
    // (and their compiled screen effects, scripts/shaders.py's: in the hash too)
    println!("cargo::rerun-if-changed={}", root.join(schema::system_mods::COMPILED_DIR).display());
    let schema = match schema::Schema::load(&root) {
        Ok(s) => s,
        Err(e) => panic!("the mod API's schema: {e}"),
    };
    let out = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR"));
    std::fs::write(out.join("bindings.rs"), schema::emit::rust(&schema)).expect("bindings.rs is written");
    // (without the feature `runtime`, the manifest's reader alone: the permissions' part of the bindings)
    std::fs::write(out.join("permissions.rs"), schema::emit::rust_permissions(&schema))
        .expect("permissions.rs is written");
    let table = match schema::emit::system_mods_rust(&schema) {
        Ok(t) => t,
        Err(e) => panic!("the system mods' table: {e}"),
    };
    std::fs::write(out.join("system_mods.rs"), table).expect("system_mods.rs is written");
    let dts = match schema::emit::dts(&schema) {
        Ok(t) => t,
        Err(e) => panic!("the API's declarations: {e}"),
    };
    std::fs::write(out.join("longshot.d.ts"), dts).expect("longshot.d.ts is written");
}
