//! `mod init [folder] [--id OWNER/NAME]`: a new mod in the folder (made when it is not there): its `mod.json`, a
//! `src/main.ts` to change into the mod, a `tsconfig.json` for TypeScript 7's `tsgo`, the API's types (`types/`, as
//! `mod types` writes them), a `.gitignore` and a README. Nothing needs Node or npm: the game compiles `src/` itself as
//! it loads it.
//!
//! The id is `--id`'s (`owner/name`; `owner.name`, a repository's form, is taken too), else `local/<the folder's
//! name>`: the owner `local` is for a mod never published. A folder that has a `mod.json` already is refused; a file
//! of the others that is there already is kept as it is.
//!
//! The result (`--output json`): `{"id", "dir", "written": [...], "kept": [...]}`.

use std::ffi::OsString;
use std::path::Path;

use serde_json::json;

use crate::apitypes;
use crate::args::Args;
use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::moddir::{self, MANIFEST};
use crate::out::Out;

/// The new mod's manifest (the old `mod new`'s template, shared until it goes).
const MOD_JSON: &str = include_str!("../../../../../assets/modding/templates/new-mod/mod.json");
/// Its entry module.
const MAIN_TS: &str = include_str!("../../../../../assets/modding/templates/new-mod/src/main.ts");

const TSCONFIG: &str = r#"{
  // TypeScript 7's tsgo only checks (noEmit): the game compiles src/ itself as it loads it, one file at a time, as ES
  // modules at ES2023. The API's types are in types/, written by `Longshot.exe mod types` (again after a Longshot
  // update); `Longshot.exe mod check --types` runs tsgo with this file.
  "compilerOptions": {
    "target": "ES2023",
    "lib": ["ES2023"],
    "module": "ESNext",
    "moduleDetection": "force",
    "moduleResolution": "Bundler",      // imports name a file with .js, which is found as its .ts, as the game does
    "jsx": "react-jsx",
    "jsxImportSource": "longshot/ui",
    "types": [],
    "strict": true,
    "isolatedModules": true,
    "verbatimModuleSyntax": true,
    "resolveJsonModule": true,
    "noEmit": true
  },
  "include": ["src", "test", "types"]
}
"#;

const GITIGNORE: &str = "# Packages from mod pack, npm's folder, and the API's types (mod types writes them again).
*.lsmod
node_modules/
types/longshot.d.ts
types/longshot-env.d.ts
# Never commit anything made from the game (docs/modding/tools.md).
*.skeleton.gltf
";

const README: &str = "# {{title}}

A Longshot script mod (`{{id}}`), made with `Longshot.exe mod init`. It writes Link's hearts to the log when they
change: change it into your own.

- `src/main.ts`: the mod. The game compiles it as it loads it, and reloads it when a file changes.
- `mod.json`: its id, version, permissions and settings (the game's manifest: docs/modding/manifest.md).
- `types/`: the API's types for your editor and TypeScript 7's `tsgo`, written by `Longshot.exe mod types`.

`Longshot.exe mod check` checks it as the game would take it (`--types`: with tsgo too), `mod run` plays it, and
`mod pack` makes its `.lsmod`.
";

/// The id `--id` gives, as `owner/name`.
fn id_of(given: &str) -> Result<String> {
    let id = if given.contains('/') {
        given.to_owned()
    } else {
        given.split_once('.').map(|(o, n)| format!("{o}/{n}")).unwrap_or_default()
    };
    if !api::manifest::id_valid(&id) {
        return Err(Error::Usage(format!(
            "mod init: --id {given}: a mod's id is owner/name, each 1 to 64 of a-z, 0-9 and . _ - (between letters or \
             digits)"
        )));
    }
    if id.starts_with("longshot/") || id.starts_with("system/") {
        return Err(Error::Usage(format!("mod init: --id {given}: the owners longshot and system are Longshot's own")));
    }
    Ok(id)
}

/// `local/<name>`, the name made of the folder's (lower case, other characters `-`).
fn default_id(dir: &Path) -> Result<String> {
    let full = std::path::absolute(dir).map_err(|e| Error::io(dir, e))?;
    let folder = full.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let mut name: String = folder
        .to_lowercase()
        .chars()
        .map(|c| if c.is_ascii_lowercase() || c.is_ascii_digit() { c } else { '-' })
        .collect();
    while name.contains("--") {
        name = name.replace("--", "-");
    }
    let name: String = name.trim_matches('-').chars().take(64).collect();
    let id = format!("local/{}", name.trim_end_matches('-'));
    if api::manifest::id_valid(&id) {
        Ok(id)
    } else {
        Err(Error::Usage(format!(
            "mod init: no mod's name in the folder's name \"{folder}\": give one, --id owner/name"
        )))
    }
}

/// The name a person reads, of the id's name: `heart-log` is `Heart Log`.
fn title_of(name: &str) -> String {
    name.split(['-', '.', '_'])
        .filter(|w| !w.is_empty())
        .map(|w| {
            let mut c = w.chars();
            c.next().map(|f| f.to_uppercase().chain(c).collect::<String>()).unwrap_or_default()
        })
        .collect::<Vec<_>>()
        .join(" ")
}

/// A template with its `{{id}}`, `{{title}}`, `{{api}}` filled.
fn fill(text: &str, id: &str, title: &str) -> String {
    text.replace("{{id}}", id).replace("{{title}}", title).replace("{{api}}", api::bindings::API_VERSION)
}

/// Runs `mod init`.
pub(crate) fn run(args: &[OsString], _cx: &BuilderCx<'_>, out: &mut Out) -> Result<()> {
    let a = Args::parse("init", args, &[], &["--id"])?;
    let dir = moddir::folder(a.at_most("init", 1)?);
    if dir.join(MANIFEST).exists() {
        return Err(Error::Failed(format!(
            "{}: a mod is there already ({MANIFEST}): nothing was written",
            dir.display()
        )));
    }
    let id = match a.value("--id") {
        Some(given) => id_of(given)?,
        None => default_id(&dir)?,
    };
    let title = title_of(id.split_once('/').map_or(id.as_str(), |(_, n)| n));
    let manifest = fill(MOD_JSON, &id, &title);
    // (the template is the game's to read: a change of either that breaks it fails here, not in a player's game)
    if let Err(e) = api::manifest::parse(manifest.as_bytes(), api::manifest::Reader::Player) {
        return Err(Error::Failed(format!("the new mod's {MANIFEST} is refused by the game: {e}")));
    }
    let files = [
        (MANIFEST, manifest.clone()),
        ("src/main.ts", fill(MAIN_TS, &id, &title)),
        ("tsconfig.json", TSCONFIG.to_owned()),
        (".gitignore", GITIGNORE.to_owned()),
        ("README.md", fill(README, &id, &title)),
    ];
    let (mut written, mut kept) = (Vec::new(), Vec::new());
    for (rel, text) in &files {
        let path = dir.join(rel);
        if path.exists() {
            kept.push(*rel);
            continue;
        }
        apitypes::write_if_changed(&dir, rel, text)?;
        written.push(*rel);
    }
    let m = api::manifest::parse(manifest.as_bytes(), api::manifest::Reader::Player).ok();
    for (rel, w) in apitypes::write(&dir, m.as_ref())? {
        if w { written.push(rel) } else { kept.push(rel) }
    }
    out.line(format!("made {id} in {}:", dir.display()));
    for rel in &written {
        out.line(format!("  {rel}"));
    }
    for rel in &kept {
        out.line(format!("  {rel} (there already: kept)"));
    }
    out.line("next: change src/main.ts, then Longshot.exe mod check, and mod run to play it");
    out.result(json!({"id": id, "dir": dir.display().to_string(), "written": written, "kept": kept}));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::moddir::ModDir;
    use crate::report::{Report, Severity};
    use crate::testing::{FakeBuilder, Scratch};

    #[test]
    fn a_new_mod_is_one_the_game_takes_and_check_passes() {
        let s = Scratch::new("init");
        let dir = s.path().join("Heart Log");
        let d = dir.to_string_lossy().into_owned();
        let b = FakeBuilder::new("init");
        let (r, text) = b.run(&["init", &d]);
        assert!(r.is_ok(), "{text}");
        for f in ["mod.json", "src/main.ts", "tsconfig.json", ".gitignore", "README.md", "types/longshot.d.ts"] {
            assert!(dir.join(f).is_file(), "{f}");
        }
        let m = ModDir::open(&dir).expect("a mod");
        let man = m.manifest.as_ref().expect("the game reads it");
        assert_eq!(man.id, "local/heart-log");
        assert_eq!(man.name, "Heart Log");
        let mut report = Report::default();
        crate::cmd::check::check(&m, &mut report).expect("checked");
        assert_eq!(report.count(Severity::Error), 0, "{:?}", report.findings);
        // (a second init is refused: nothing is written over)
        let (r, _) = b.run(&["init", &d]);
        assert!(matches!(r, Err(Error::Failed(_))));
    }

    #[test]
    fn the_id_given_and_its_rules() {
        assert_eq!(id_of("mooki/heart-log").expect("ok"), "mooki/heart-log");
        assert_eq!(id_of("mooki.heart-log").expect("ok"), "mooki/heart-log");
        assert!(id_of("Mooki/x").is_err());
        assert!(id_of("system/x").is_err());
        assert!(id_of("nothing").is_err());
        assert_eq!(title_of("heart-log_2"), "Heart Log 2");
        let s = Scratch::new("init-id");
        let d = s.path().join("x").to_string_lossy().into_owned();
        let (r, text) = FakeBuilder::new("init-id").run(&["init", &d, "--id", "mooki.rupee-rain"]);
        assert!(r.is_ok(), "{text}");
        let m = ModDir::open(&s.path().join("x")).expect("a mod");
        assert_eq!(m.manifest.expect("read").id, "mooki/rupee-rain");
    }
}
