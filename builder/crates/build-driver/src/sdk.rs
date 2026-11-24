//! The SDK's mod tools in the game folder: mod-tools' `bin/`, `lib/` and `package.json`, from the tree (a release's
//! carried sources, or a checkout), as `sdk/tools/`, where the game's `longshot mod` runs them
//! (`game/crates/script/src/modtool/paths.rs`, `entry_path`). The finish copies them in with the build's other files,
//! each by its bytes (a file that changed is copied again, one that did not is kept), and takes out those it put there
//! that the tools no longer have ([`is_tools`]).

use build_core::{Result, fsx};
use std::path::{Path, PathBuf};

/// Where mod-tools is in the tree.
pub const TOOLS_SOURCE: &str = "assets/modding/packages/mod-tools";

/// Where the tools go in the game folder.
pub const TOOLS_PLACE: &str = "sdk/tools";

/// What of mod-tools the SDK ships: the command, its library and its package's file (not its tests).
pub const TOOLS_PARTS: [&str; 3] = ["bin", "lib", "package.json"];

/// The SDK's tools as the finish copies them: (the file in the tree `root`, its place in the game folder `out`), in a
/// stable order; none when the tree has no mod-tools (an older release's sources).
pub fn files(root: &Path, out: &Path) -> Result<Vec<(PathBuf, PathBuf)>> {
    let from = root.join(TOOLS_SOURCE);
    let to = out.join(TOOLS_PLACE);
    let mut files = Vec::new();
    for part in TOOLS_PARTS {
        let src = from.join(part);
        if src.is_file() {
            files.push((src, to.join(part)));
        } else if src.is_dir() {
            for rel in fsx::files_under(&src)? {
                files.push((src.join(&rel), to.join(part).join(&rel)));
            }
        }
    }
    Ok(files)
}

/// Whether a file of the game folder (its path in it, with `/`) is one of the SDK's tools: the finish takes out those
/// it put there that are not among its new files.
#[must_use]
pub fn is_tools(rel: &str) -> bool {
    rel.strip_prefix(TOOLS_PLACE).is_some_and(|rest| rest.starts_with('/'))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::scratch;

    #[test]
    fn the_tools_are_mod_tools_bin_lib_and_package_without_its_tests() {
        let d = scratch("sdk-tools");
        let tools = d.join("tree").join(TOOLS_SOURCE);
        for (rel, text) in [
            ("bin/longshot-mod.js", "#!/usr/bin/env node\n"),
            ("lib/game-cli.js", "export function main() {}\n"),
            ("lib/sub/x.json", "{}"),
            ("package.json", "{}"),
            ("test/a.test.mjs", ""),
        ] {
            let p = tools.join(rel);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            std::fs::write(p, text).unwrap();
        }
        let out = d.join("game");
        let got: Vec<(PathBuf, PathBuf)> = files(&d.join("tree"), &out).unwrap();
        let places: Vec<PathBuf> = got.iter().map(|(_, to)| to.strip_prefix(&out).unwrap().to_path_buf()).collect();
        let want: Vec<PathBuf> = [
            "sdk/tools/bin/longshot-mod.js",
            "sdk/tools/lib/game-cli.js",
            "sdk/tools/lib/sub/x.json",
            "sdk/tools/package.json",
        ]
        .iter()
        .map(PathBuf::from)
        .collect();
        assert_eq!(places, want);
        assert!(got.iter().all(|(from, _)| from.starts_with(&tools)));
        // (a tree without mod-tools: no SDK, and no error)
        assert!(files(&d.join("none"), &out).unwrap().is_empty());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn only_what_is_under_sdk_tools_is_the_tools() {
        assert!(is_tools("sdk/tools/lib/game-cli.js"));
        assert!(!is_tools("sdk/tools"));
        assert!(!is_tools("sdk/toolsx/a"));
        assert!(!is_tools("sdk/docs/modding/tools.md"));
    }
}
