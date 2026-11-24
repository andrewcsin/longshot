//! The mod tool's names of things: a module specifier made a module's name (a file's path, `node:*`, `longshot:*`),
//! paths as `file:` URLs and back, and where the game folder and its SDK are. Text alone: nothing here touches the
//! interpreter, and only [`game_dir_of`] and [`resolve_source`] look at the disk.

use std::path::{Path, PathBuf};

/// The `node:*` modules a bare specifier names too (`import fs from "fs"`), as Node takes them.
pub const BARE_BUILTINS: &[&str] = &[
    "fs",
    "path",
    "os",
    "zlib",
    "crypto",
    "child_process",
    "process",
    "buffer",
    "url",
    "util",
    "fs/promises",
    "path/posix",
    "path/win32",
    "module",
];

fn is_sep(c: char) -> bool {
    c == '/' || c == '\\'
}

/// Whether a specifier is a path written relative to its importer (`./x.js`, `../y.js`).
#[must_use]
pub fn is_relative(name: &str) -> bool {
    name.starts_with("./") || name.starts_with("../") || name == "." || name == ".."
}

/// A path joined to a folder, its `.` and `..` segments taken away, with `/` between the parts it adds (Windows takes
/// either). `..` never climbs above the folder's root.
#[must_use]
pub fn join_relative(dir: &str, rel: &str) -> String {
    let root = root_len(dir);
    let mut out = dir.to_string();
    while out.len() > root && out.ends_with(is_sep) {
        out.pop();
    }
    for part in rel.split(is_sep) {
        match part {
            "" | "." => {}
            ".." => {
                let at = out[root..].rfind(is_sep).map_or(root, |at| root + at);
                out.truncate(at);
            }
            p => {
                if !out.is_empty() && !out.ends_with(is_sep) {
                    out.push('/');
                }
                out.push_str(p);
            }
        }
    }
    out
}

/// The length of a path's root: 1 for `/x`, 3 for `C:\x` or `C:/x`, 0 for a relative path.
fn root_len(p: &str) -> usize {
    let b = p.as_bytes();
    if b.first().is_some_and(|&c| c == b'/' || c == b'\\') {
        1
    } else if b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1] == b':' && (b[2] == b'/' || b[2] == b'\\') {
        3
    } else {
        0
    }
}

/// The folder of a module's name (its path without the last part), `""` for none.
#[must_use]
pub fn dir_of(name: &str) -> &str {
    name.rfind(is_sep).map_or("", |at| if at == 0 { &name[..1] } else { &name[..at] })
}

/// A specifier imported by the module `base`, made the name the loader knows it by:
///
/// - `node:*` and `longshot:*` as they are, and a bare builtin (`fs`) as its `node:` name;
/// - a `file:` URL as its path;
/// - a relative path against the importer's folder; when the importer is TypeScript and names a `.js` file that is not
///   there, its source beside it (`x.ts`, `x.tsx`: `resolve` says which exists), as the game resolves a mod's imports;
/// - anything else (an absolute path, a package's name) as it is: the loader says when it finds nothing.
pub fn normalize_specifier(base: &str, name: &str, resolve: impl Fn(&str) -> Option<String>) -> String {
    if name.starts_with("node:") || name.starts_with("longshot:") {
        return name.to_string();
    }
    if BARE_BUILTINS.contains(&name) {
        return format!("node:{name}");
    }
    if name.starts_with("file:") {
        return file_url_to_path(name).unwrap_or_else(|| name.to_string());
    }
    if !is_relative(name) {
        return name.to_string();
    }
    let joined = join_relative(dir_of(base), name);
    if is_typescript(base) {
        if let Some(found) = resolve(&joined) {
            return found;
        }
    }
    joined
}

/// Whether a file is a TypeScript module (`.ts`, `.mts`, `.cts`, `.tsx`, not a declaration file), as mod-tools'
/// `isTypeScript` says.
#[must_use]
pub fn is_typescript(file: &str) -> bool {
    let lower = file.to_ascii_lowercase();
    let ts = [".ts", ".mts", ".cts", ".tsx"].iter().any(|e| lower.ends_with(e));
    let declaration = [".d.ts", ".d.mts", ".d.cts"].iter().any(|e| lower.ends_with(e));
    ts && !declaration
}

/// A relative import of a TypeScript module found as the game finds it (mod-tools' `resolveSourceImport`): the file
/// itself when it exists, else for `x.js` (or `.mjs`, `.cjs`) its source `x.ts` (`.mts`, `.cts`) or `x.tsx`; `None`
/// when none of them is there.
#[must_use]
pub fn resolve_source(target: &str) -> Option<String> {
    if Path::new(target).is_file() {
        return Some(target.to_string());
    }
    let (stem, sources): (&str, &[&str]) = if let Some(s) = target.strip_suffix(".js") {
        (s, &[".ts", ".tsx"])
    } else if let Some(s) = target.strip_suffix(".mjs") {
        (s, &[".mts"])
    } else if let Some(s) = target.strip_suffix(".cjs") {
        (s, &[".cts"])
    } else {
        return None;
    };
    sources.iter().map(|e| format!("{stem}{e}")).find(|p| Path::new(p).is_file())
}

/// A path as a `file:` URL, as Node's `pathToFileURL` writes it: `/` for `\`, a `/` before a drive letter, and every
/// byte that is not a URL's own character percent-encoded.
#[must_use]
pub fn file_url(path: &str) -> String {
    let mut out = String::with_capacity(path.len() + 8);
    out.push_str("file://");
    if !path.starts_with(is_sep) {
        out.push('/');
    }
    for &b in path.as_bytes() {
        let c = if b == b'\\' { b'/' } else { b };
        if c.is_ascii_alphanumeric() || b"/-._~!$&'()*+,;=:@".contains(&c) {
            out.push(char::from(c));
        } else {
            out.push_str(&format!("%{c:02X}"));
        }
    }
    out
}

/// A `file:` URL's path (percent-decoded; a drive letter's leading `/` dropped and `\` used on Windows), `None` when it
/// is not a `file:` URL or does not decode to UTF-8.
#[must_use]
pub fn file_url_to_path(url: &str) -> Option<String> {
    let rest = url.strip_prefix("file://")?;
    let rest = rest.strip_prefix("localhost").unwrap_or(rest);
    let rest = rest.split(['?', '#']).next().unwrap_or("");
    let mut bytes = Vec::with_capacity(rest.len());
    let b = rest.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if b[i] == b'%' && i + 2 < b.len() {
            let hex = std::str::from_utf8(&b[i + 1..i + 3]).ok()?;
            bytes.push(u8::from_str_radix(hex, 16).ok()?);
            i += 3;
        } else {
            bytes.push(b[i]);
            i += 1;
        }
    }
    let p = String::from_utf8(bytes).ok()?;
    if cfg!(windows) {
        let b = p.as_bytes();
        let p = if b.len() >= 3 && b[0] == b'/' && b[1].is_ascii_alphabetic() && b[2] == b':' { &p[1..] } else { &p };
        return Some(p.replace('/', "\\"));
    }
    Some(p)
}

/// The game's folder for the exe at `exe`: its folder, or that folder's parent when the exe is in `bin/` beside
/// `image.bin` (host/hos_paths.h's rule).
#[must_use]
pub fn game_dir_of(exe: &Path) -> PathBuf {
    let dir = exe.parent().map(Path::to_path_buf).unwrap_or_default();
    let in_bin = dir.file_name().and_then(|n| n.to_str()).is_some_and(|n| n == "bin" || n == "BIN");
    if in_bin {
        if let Some(parent) = dir.parent() {
            if parent.join("image.bin").is_file() {
                return parent.to_path_buf();
            }
        }
    }
    dir
}

/// Where mod-tools' entry (`lib/game-cli.js`) is: under `LONGSHOT_SDK` when it is set (an SDK folder, whose
/// `tools/lib/game-cli.js` it is, or mod-tools' own folder, a checkout's `assets/modding/packages/mod-tools`), else the
/// game folder's `sdk/tools/lib/game-cli.js`. The path either way; whether it exists is the caller's question.
#[must_use]
pub fn entry_path(game_dir: &Path, sdk_env: Option<&str>) -> PathBuf {
    match sdk_env.filter(|s| !s.is_empty()) {
        Some(sdk) => {
            let sdk = Path::new(sdk);
            let package = sdk.join("lib").join("game-cli.js");
            if package.is_file() { package } else { sdk.join("tools").join("lib").join("game-cli.js") }
        }
        None => game_dir.join("sdk").join("tools").join("lib").join("game-cli.js"),
    }
}

/// The SDK's folder for mod-tools' entry (`entry`, a `lib/game-cli.js`): the folder above `tools/` in a game's SDK
/// (`<game>/sdk/tools/lib/game-cli.js`: `<game>/sdk`); in a checkout (`assets/modding/packages/mod-tools/lib/...`)
/// `assets/modding`, which the tools read as an SDK there; else the package's own folder.
#[must_use]
pub fn sdk_root(entry: &Path) -> PathBuf {
    let package = entry.parent().and_then(Path::parent).unwrap_or_else(|| Path::new(""));
    let named = |p: &Path, name: &str| p.file_name().and_then(|n| n.to_str()) == Some(name);
    let above = |p: &Path| p.parent().filter(|q| !q.as_os_str().is_empty()).map(Path::to_path_buf);
    if named(package, "tools")
        && let Some(sdk) = above(package)
    {
        return sdk;
    }
    if let Some(packages) = package.parent().filter(|p| named(p, "packages"))
        && let Some(modding) = above(packages)
    {
        return modding;
    }
    package.to_path_buf()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn specifiers_become_names() {
        let none = |_: &str| None;
        assert_eq!(normalize_specifier("/a/b/c.js", "./d.js", none), "/a/b/d.js");
        assert_eq!(normalize_specifier("/a/b/c.js", "../d.js", none), "/a/d.js");
        assert_eq!(normalize_specifier("/a/b/c.js", "./x/../y/./z.js", none), "/a/b/y/z.js");
        assert_eq!(normalize_specifier("/a/b/c.js", "fs", none), "node:fs");
        assert_eq!(normalize_specifier("/a/b/c.js", "fs/promises", none), "node:fs/promises");
        assert_eq!(normalize_specifier("/a/b/c.js", "node:vm", none), "node:vm");
        assert_eq!(normalize_specifier("/a/b/c.js", "longshot:host", none), "longshot:host");
        assert_eq!(normalize_specifier("/a/b/c.js", "oxc-transform", none), "oxc-transform");
        assert_eq!(normalize_specifier("<boot>", "/x/y.js", none), "/x/y.js");
    }

    #[test]
    fn a_typescript_importer_finds_its_source() {
        let found = |p: &str| (p == "/m/src/x.js").then(|| "/m/src/x.ts".to_string());
        assert_eq!(normalize_specifier("/m/test/a.test.ts", "../src/x.js", found), "/m/src/x.ts");
        // (a JavaScript importer gets what it names)
        assert_eq!(normalize_specifier("/m/test/a.test.js", "../src/x.js", found), "/m/src/x.js");
    }

    #[test]
    fn dotdot_stops_at_the_root() {
        assert_eq!(join_relative("/a", "../../x.js"), "/x.js");
        assert_eq!(join_relative("C:\\g\\lib", "../x.js"), "C:\\g/x.js");
        assert_eq!(dir_of("/x.js"), "/");
        assert_eq!(dir_of("x.js"), "");
    }

    #[test]
    fn file_urls_round_trip() {
        assert_eq!(file_url("/home/a b/x#.js"), "file:///home/a%20b/x%23.js");
        assert_eq!(file_url("C:\\Games\\L"), "file:///C:/Games/L");
        if !cfg!(windows) {
            assert_eq!(file_url_to_path("file:///home/a%20b/x%23.js").as_deref(), Some("/home/a b/x#.js"));
            assert_eq!(normalize_specifier("<boot>", "file:///t/a%20b.test.ts", |_| None), "/t/a b.test.ts");
        }
        assert_eq!(file_url_to_path("http://x/y"), None);
    }

    #[test]
    fn typescript_files_are_known() {
        assert!(is_typescript("a/b.ts") && is_typescript("x.tsx") && is_typescript("x.mts"));
        assert!(!is_typescript("x.d.ts") && !is_typescript("x.js"));
    }

    #[test]
    fn the_entry_is_the_sdks_or_the_packages() {
        let game = Path::new("/g");
        assert_eq!(entry_path(game, None), Path::new("/g/sdk/tools/lib/game-cli.js"));
        assert_eq!(entry_path(game, Some("")), Path::new("/g/sdk/tools/lib/game-cli.js"));
        assert_eq!(entry_path(game, Some("/nowhere/sdk")), Path::new("/nowhere/sdk/tools/lib/game-cli.js"));
    }

    #[test]
    fn the_sdks_folder_is_above_its_tools() {
        assert_eq!(sdk_root(Path::new("/g/sdk/tools/lib/game-cli.js")), Path::new("/g/sdk"));
        let checkout = Path::new("/c/assets/modding/packages/mod-tools/lib/game-cli.js");
        assert_eq!(sdk_root(checkout), Path::new("/c/assets/modding"));
        assert_eq!(sdk_root(Path::new("/t/x/lib/game-cli.js")), Path::new("/t/x"));
    }

    #[test]
    fn an_exe_in_bin_beside_the_image_is_its_parents() {
        let base = std::env::temp_dir().join(format!("longshot-modtool-paths-{}", std::process::id()));
        std::fs::create_dir_all(base.join("bin")).unwrap();
        assert_eq!(game_dir_of(&base.join("bin").join("longshot")), base.join("bin"));
        std::fs::write(base.join("image.bin"), b"").unwrap();
        assert_eq!(game_dir_of(&base.join("bin").join("longshot")), base);
        std::fs::remove_dir_all(&base).unwrap();
    }
}
