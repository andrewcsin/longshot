//! Makes the API's bindings from the schema (`game/modapi/schema/*.toml`): `$OUT_DIR/bindings.rs`, included by
//! `src/bindings.rs`. The schema crate reads and checks the schema and writes the Rust.

use std::path::PathBuf;

fn main() {
    let manifest = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").expect("cargo sets CARGO_MANIFEST_DIR"));
    let root = manifest.join("../../..");
    let dir = root.join("game/modapi");
    println!("cargo::rerun-if-changed={}", dir.display());
    let schema = match schema::Schema::load(&root) {
        Ok(s) => s,
        Err(e) => panic!("the mod API's schema: {e}"),
    };
    let out = PathBuf::from(std::env::var("OUT_DIR").expect("cargo sets OUT_DIR")).join("bindings.rs");
    std::fs::write(out, schema::emit::rust(&schema)).expect("bindings.rs is written");
}
