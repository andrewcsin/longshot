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
/// The fake game's copy of the schema (`@longshot/mod-tools`).
pub const OUT_JSON: &str = "assets/modding/packages/mod-tools/lib/schema.json";
/// The reference.
pub const OUT_REFERENCE: &str = "assets/modding/docs/reference.md";
/// The permission table.
pub const OUT_PERMISSIONS: &str = "assets/modding/docs/permissions.md";
/// The author's guide: hand-written, with blocks the schema fills (`<!-- generated:NAME -->`).
pub const GUIDE: &str = "assets/modding/docs/scripting.md";
/// The packages whose version is the API's (`"@longshot/api": "~0.1"` is a mod's `"api": "0.1"`).
pub const PACKAGES: [&str; 2] =
    ["assets/modding/packages/api/package.json", "assets/modding/packages/mod-tools/package.json"];
/// The fake game's services, which must fake every function, event and record constant.
pub const SERVICES: &str = "assets/modding/packages/mod-tools/lib/services.js";
/// Where the script system mods are, the first one first: a folder of `game/mods/` hides the same name's in
/// `assets/modding/system/` (they move from the second to the first), and one with a `Cargo.toml` is a native mod.
pub const SYSTEM_MOD_DIRS: [&str; 2] = ["game/mods", "assets/modding/system"];

/// The tool the outputs' first lines say made them.
pub const GENERATOR: &str = "game/tools/schema-gen";
/// What the outputs' first lines say to run.
pub const RUN: &str = "cargo run -p schema-gen";

/// The shipped JavaScript the schema's modules name (`js`): the source, as the schema names it, and the fake game's
/// copy.
pub const JS_SOURCES: [(&str, &str); 3] = [
    ("modapi/ui/runtime.js", "assets/modding/packages/mod-tools/lib/ui-runtime.js"),
    ("modapi/together/runtime.js", "assets/modding/packages/mod-tools/lib/together-runtime.js"),
    ("modapi/behaviour/runtime.js", "assets/modding/packages/mod-tools/lib/behaviour-runtime.js"),
];
/// The shipped JavaScript that is no module of the API (the game's test runner), and the fake game's copy.
pub const HOST_JS: [(&str, &str); 1] =
    [("modapi/testing/runner.js", "assets/modding/packages/mod-tools/lib/testing-runtime.js")];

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
