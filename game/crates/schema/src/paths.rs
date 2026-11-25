//! Where the schema, the files it names and its outputs are in the repository, relative to its root.

use std::path::{Path, PathBuf};

/// The schema's folder: one `.toml` a namespace, plus `api.toml` and `types.toml`.
pub const SCHEMA_DIR: &str = "game/modapi/schema";
/// The folder the schema's JavaScript paths (`modapi/ui/runtime.js`) are under: the schema names them as they were
/// before `modapi/` moved into `game/`.
pub const MODAPI_PARENT: &str = "game";
/// The modding docs, where a JavaScript module's `guide` is.
pub const DOCS_DIR: &str = "assets/modding/docs";
/// The TypeScript declarations (`@longshot/api`).
pub const OUT_DTS: &str = "assets/modding/packages/api/longshot.d.ts";
/// The reference.
pub const OUT_REFERENCE: &str = "assets/modding/docs/reference.md";
/// The permission table.
pub const OUT_PERMISSIONS: &str = "assets/modding/docs/permissions.md";
/// The author's guide: hand-written, with blocks the schema fills (`<!-- generated:NAME -->`).
pub const GUIDE: &str = "assets/modding/docs/scripting.md";
/// The packages whose version is the API's (`"@longshot/api": "~0.1"` is a mod's `"api": "0.1"`).
pub const PACKAGES: [&str; 1] = ["assets/modding/packages/api/package.json"];
/// Where the script system mods are, the first one first: a folder of `game/mods/` hides the same name's in
/// `assets/modding/system/` (they move from the second to the first), and one with a `Cargo.toml` is a native mod.
pub const SYSTEM_MOD_DIRS: [&str; 2] = ["game/mods", "assets/modding/system"];

/// The tool the outputs' first lines say made them.
pub const GENERATOR: &str = "game/tools/schema-gen";
/// What the outputs' first lines say to run.
pub const RUN: &str = "cargo run -p schema-gen";

/// The shipped JavaScript that is no module of the API (the game's test runner), as the schema names it.
pub const HOST_JS: [&str; 1] = ["modapi/testing/runner.js"];

/// A file the schema names under `modapi/` (`modapi/ui/runtime.js`), in the repository at `root`.
#[must_use]
pub fn modapi_file(root: &Path, rel: &str) -> PathBuf {
    root.join(MODAPI_PARENT).join(rel)
}

/// The same path as the repository writes it (`game/modapi/ui/runtime.js`).
#[must_use]
pub fn modapi_rel(rel: &str) -> String {
    format!("{MODAPI_PARENT}/{rel}")
}
