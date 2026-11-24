//! The manifest mods that bring code of their own (the unsafe tier: assets/modding/docs/unsafe.md), as the build
//! finds them: a folder with `mod.json` under the mods folder, its id and permissions, its code files (its
//! `sites.toml`, and its `exefs/` patch files when it holds the permission `exefs`), the hash of them the player
//! accepts, and the trust file (`mods-trust.json`) that keeps each acceptance.
//!
//! The game makes the same hash of the same files (`api::loader`'s `code_status`), so a mod is taken by the build
//! exactly when the game's Mods tab would hold it for a build: accepted as it is now, and not built in yet. Nothing
//! here reads a package (`.lsmod`): its code is read from its folder once the game has unpacked it
//! ([`unpacked_package`]).

use crate::patches::{self, Context};
use sha2::{Digest, Sha256};
use std::path::{Path, PathBuf};

/// A mod's own hook sites, beside its `mod.json`.
pub const SITES: &str = "sites.toml";
/// The most bytes a `mod.json` the build reads (the game's `MANIFEST_MAX`).
pub const MANIFEST_MAX: u64 = 1 << 20;
/// The most bytes of a `sites.toml` (a larger one is not read: the game's `SITES_MAX`).
pub const SITES_MAX: u64 = 1 << 20;
/// The most bytes of one code file hashed (the game's `EXEFS_FILE_MAX`).
pub const CODE_FILE_MAX: u64 = 64 << 20;
/// The permission a manifest mod's `exefs/` patches need.
pub const EXEFS: &str = "exefs";
/// The permission a manifest mod's own sites need.
pub const HOOKS_UNSAFE: &str = "hooks.unsafe";

/// A manifest mod found in the mods folder.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ManifestMod {
    /// Its folder from the mods folder, `/` between.
    pub rel: String,
    /// Its folder (a package's: the game's unpacked copy).
    pub path: PathBuf,
    /// Its id.
    pub id: String,
    /// Its `permissions`.
    pub permissions: Vec<String>,
    /// The package it came in, when it is one.
    pub package: Option<PathBuf>,
}

impl ManifestMod {
    /// Whether it holds `permission`.
    pub fn holds(&self, permission: &str) -> bool {
        self.permissions.iter().any(|p| p == permission)
    }
}

/// Whether `id` is a mod's id: `owner/name`, each 1 to 64 of `a-z` and `0-9` with one of `-`, `_`, `.` between
/// them (the manifest reader's rule; one with a tab or a line break would write lines of its own into a list).
pub fn id_valid(id: &str) -> bool {
    let part = |p: &str| {
        let b = p.as_bytes();
        let alnum = |c: &u8| c.is_ascii_lowercase() || c.is_ascii_digit();
        !b.is_empty()
            && b.len() <= 64
            && alnum(&b[0])
            && alnum(&b[b.len() - 1])
            && b.iter().all(|c| alnum(c) || matches!(c, b'-' | b'_' | b'.'))
            && !b.windows(2).any(|w| !alnum(&w[0]) && !alnum(&w[1]))
    };
    matches!(id.split_once('/'), Some((o, n)) if part(o) && part(n))
}

/// (id, permissions) of the `mod.json` in `dir`, or `None` when it is not one the game reads.
pub fn manifest(dir: &Path) -> Option<(String, Vec<String>)> {
    let path = dir.join("mod.json");
    if std::fs::metadata(&path).ok()?.len() >= MANIFEST_MAX {
        return None;
    }
    let doc: serde_json::Value = serde_json::from_slice(&std::fs::read(&path).ok()?).ok()?;
    let id = doc.get("id")?.as_str().filter(|i| id_valid(i))?.to_string();
    let permissions = doc
        .get("permissions")
        .and_then(serde_json::Value::as_array)
        .map(|a| a.iter().filter_map(|p| p.as_str().map(String::from)).collect())
        .unwrap_or_default();
    Some((id, permissions))
}

/// Whether a folder at `rel` may be the mod `id`: one directly in the mods folder may hold any id; one deeper sits at
/// `<owner>/<name>` of its id (the game's `folder_matches`).
pub fn folder_matches(rel: &str, id: &str) -> bool {
    if !rel.contains('/') {
        return true;
    }
    rel.len() >= id.len()
        && rel.ends_with(id)
        && (rel.len() == id.len() || rel.as_bytes()[rel.len() - id.len() - 1] == b'/')
}

/// The manifest mods' folders under `root`, up to four deep (`.`, `-`, `_` left out), as the game walks them: a
/// folder with `mod.json` is a mod (nothing below it is looked at), and so is one of the emulators' layout (`romfs`,
/// `exefs`, `cheats`), which is not a manifest mod. A folder whose `mod.json` cannot be read, or that sits where its
/// id does not say, is left out, as the game leaves it.
pub fn find(root: &Path) -> Vec<ManifestMod> {
    fn walk(d: &Path, rel: &str, depth: usize, out: &mut Vec<ManifestMod>) {
        if depth > 0 && d.join("mod.json").is_file() {
            if let Some((id, permissions)) = manifest(d).filter(|(id, _)| folder_matches(rel, id)) {
                out.push(ManifestMod { rel: rel.into(), path: d.into(), id, permissions, package: None });
            }
            return;
        }
        if depth > 0 && ["romfs", "exefs", "cheats"].iter().any(|p| d.join(p).is_dir()) {
            return;
        }
        if depth >= 4 {
            return;
        }
        let Ok(listing) = std::fs::read_dir(d) else { return };
        let mut names: Vec<String> = listing.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
        names.sort();
        for n in names {
            if n.starts_with(['.', '-', '_']) || !d.join(&n).is_dir() {
                continue;
            }
            let sub = if rel.is_empty() { n.clone() } else { format!("{rel}/{n}") };
            walk(&d.join(&n), &sub, depth + 1, out);
        }
    }
    let mut out = Vec::new();
    if root.is_dir() {
        walk(root, "", 0, &mut out);
    }
    out
}

/// The game's unpacked copy of the package at `path` (`<game>/modcache/packages/<sha256 of its bytes>`), when the game
/// has unpacked it: the build reads a package's code there, as it reads no archive itself.
pub fn unpacked_package(game: &Path, path: &Path) -> Option<PathBuf> {
    let mut h = Sha256::new();
    std::io::copy(&mut std::fs::File::open(path).ok()?, &mut h).ok()?;
    let dir = game.join("modcache").join("packages").join(build_core::key::to_hex(&h.finalize()));
    dir.join("mod.json").is_file().then_some(dir)
}

/// The packages (`.lsmod`, `.zip`) under `root`, as (folder from the mods folder, path), up to four deep.
pub fn find_packages(root: &Path) -> Vec<(String, PathBuf)> {
    fn walk(d: &Path, rel: &str, depth: usize, out: &mut Vec<(String, PathBuf)>) {
        if depth > 0
            && (d.join("mod.json").is_file() || ["romfs", "exefs", "cheats"].iter().any(|p| d.join(p).is_dir()))
        {
            return;
        }
        if depth >= 4 {
            return;
        }
        let Ok(listing) = std::fs::read_dir(d) else { return };
        let mut names: Vec<String> = listing.flatten().map(|e| e.file_name().to_string_lossy().into_owned()).collect();
        names.sort();
        for n in names {
            if n.starts_with(['.', '-', '_']) {
                continue;
            }
            let p = d.join(&n);
            let sub = if rel.is_empty() { n.clone() } else { format!("{rel}/{n}") };
            let l = n.to_ascii_lowercase();
            if p.is_dir() {
                walk(&p, &sub, depth + 1, out);
            } else if (l.len() > 6 && l.ends_with(".lsmod")) || (l.len() > 4 && l.ends_with(".zip")) {
                out.push((sub, p));
            }
        }
    }
    let mut out = Vec::new();
    if root.is_dir() {
        walk(root, "", 0, &mut out);
    }
    out
}

/// A manifest mod's code files, names from its folder in the order of their bytes: its `sites.toml`, and the
/// `.ips` and `.pchtxt` files and code modules (`subsdk0` .. `subsdk9`) of its `exefs/` folder when it holds
/// [`EXEFS`].
pub fn code_files(m: &ManifestMod) -> Vec<String> {
    let mut names = Vec::new();
    if m.path.join(SITES).is_file() {
        names.push(SITES.to_string());
    }
    if m.holds(EXEFS) {
        names.extend(patches::patch_files(&m.path).into_iter().map(|f| format!("exefs/{f}")));
        // (its code modules too: crate::modules)
        names.extend(
            crate::modules::NAMES
                .iter()
                .filter(|n| m.path.join("exefs").join(n).is_file())
                .map(|n| format!("exefs/{n}")),
        );
    }
    names.sort();
    names
}

/// The hash of a mod's code files (`files`, names from its folder), the one its acceptance keeps (`sha256:` and 64
/// hex digits): with its `sites.toml` alone, the SHA-256 of that file's bytes; with ExeFS patch files, the SHA-256
/// over each file as its name's bytes, a 0 byte, its size (8 bytes, little-endian) and its bytes. `None` for no code,
/// or a file that cannot be read or is too large.
pub fn code_hash(dir: &Path, files: &[String]) -> Option<String> {
    let read = |name: &str| -> Option<Vec<u8>> {
        let path = dir.join(name);
        let cap = if name == SITES { SITES_MAX } else { CODE_FILE_MAX };
        (std::fs::metadata(&path).ok()?.len() < cap).then(|| std::fs::read(&path).ok()).flatten()
    };
    let mut h = Sha256::new();
    match files {
        [] => return None,
        [only] if only == SITES => h.update(read(only)?),
        _ => {
            for name in files {
                let bytes = read(name)?;
                h.update(name.as_bytes());
                h.update([0]);
                h.update((bytes.len() as u64).to_le_bytes());
                h.update(&bytes);
            }
        }
    }
    Some(format!("sha256:{}", build_core::key::to_hex(&h.finalize())))
}

/// The trust file of the list at `list` (`mods-trust.json` beside `mods.json`, its name the list's without `.json`
/// and `-trust.json`): in the game folder `game` when the list is in the game folder's `user/` folder, which the
/// sandbox lets the game write (the game's `trust::path`).
pub fn trust_file(list: &Path, game: &Path) -> PathBuf {
    let name = list.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    let stem = name.strip_suffix(".json").filter(|s| !s.is_empty()).unwrap_or(&name);
    let file = format!("{stem}-trust.json");
    let dir = list.parent().unwrap_or(Path::new(""));
    let in_user = dir.file_name().is_some_and(|n| n == "user")
        && dir.parent().is_some_and(|g| {
            std::path::absolute(g).ok().zip(std::path::absolute(game).ok()).is_some_and(|(a, b)| a == b)
        });
    if in_user { game.join(file) } else { dir.join(file) }
}

/// Each mod's accepted hash in the trust file at `path` (`{"mods": [{"id": ..., "accepted": "sha256:..."}]}`):
/// `Err` with why when there is a file that is not such a list (no mod's code is then taken).
pub fn accepted(path: &Path) -> Result<Vec<(String, String)>, String> {
    let Ok(raw) = std::fs::read(path) else { return Ok(Vec::new()) };
    let doc: serde_json::Value =
        serde_json::from_slice(&raw).map_err(|e| format!("{} is not a list ({e})", path.display()))?;
    let mods = doc
        .get("mods")
        .and_then(serde_json::Value::as_array)
        .ok_or_else(|| format!("{} is not a list (no \"mods\" array)", path.display()))?;
    Ok(mods
        .iter()
        .filter_map(|m| Some((m.get("id")?.as_str()?.to_string(), m.get("accepted")?.as_str()?.to_string())))
        .collect())
}

/// What the build knows of the player's mods: the list it reads (`mods.json`, by the game's rule), each listed mod's
/// switch in its order, and the accepted hashes.
#[derive(Clone, Debug, Default)]
pub struct Choices {
    /// The list's file.
    pub list: PathBuf,
    /// (id, on), in the list's order.
    pub order: Vec<(String, bool)>,
    /// (id, accepted hash).
    pub accepted: Vec<(String, String)>,
    /// Why no mod's code can be taken (a list or trust file that cannot be read), empty when it can.
    pub broken: String,
}

impl Choices {
    /// The list and the trust file of `cx`, read; what was read goes to `log`.
    pub fn read(cx: &Context, log: &mut dyn FnMut(String)) -> Choices {
        let list = patches::list_file(cx, log);
        let mut c = Choices { list: list.clone(), ..Choices::default() };
        if list.exists() {
            match std::fs::read(&list).map_err(|e| e.to_string()).and_then(|raw| patches::parse_list(&raw)) {
                Ok(order) => c.order = order,
                Err(e) => c.broken = format!("{} cannot be read ({e})", list.display()),
            }
        }
        match accepted(&trust_file(&list, &cx.game)) {
            Ok(a) => c.accepted = a,
            Err(e) if c.broken.is_empty() => c.broken = e,
            Err(_) => {}
        }
        c
    }

    /// A mod's place in the list (those it does not name after, by id) and its switch (on when not listed).
    pub fn place(&self, id: &str) -> (usize, bool) {
        self.order.iter().position(|(i, _)| i == id).map_or((self.order.len(), true), |k| (k, self.order[k].1))
    }

    /// Whether `hash` is the one the player accepted for `id`.
    pub fn is_accepted(&self, id: &str, hash: &str) -> bool {
        self.accepted.iter().any(|(i, h)| i == id && h == hash)
    }
}

/// The mods folder of `cx`: `HOS_MODS`, else the game folder's `mods`.
pub fn mods_root(cx: &Context) -> PathBuf {
    cx.mods.clone().unwrap_or_else(|| cx.game.join("mods"))
}

/// Every manifest mod of `cx`'s mods folder, its folders and the packages the game has unpacked (a folder of an id
/// wins over a package of it; two packages of one id: the first kept, the others said), in the list's order (those
/// it does not name after, by id). What is left out goes to `log`.
pub fn ordered(cx: &Context, choices: &Choices, log: &mut dyn FnMut(String)) -> Vec<ManifestMod> {
    let root = mods_root(cx);
    let mut mods = find(&root);
    for (rel, path) in find_packages(&root) {
        let Some(dir) = unpacked_package(&cx.game, &path) else { continue };
        let Some((id, permissions)) = manifest(&dir) else { continue };
        if mods.iter().any(|m| m.id == id) {
            log(format!(
                "mods: {rel}: not taken: {}",
                if mods.iter().any(|m| m.id == id && m.package.is_none()) {
                    format!("a folder of the id {id} is the mod (a folder wins over a package)")
                } else {
                    format!("another package of {id} is taken (keep one in the mods folder)")
                }
            ));
            continue;
        }
        mods.push(ManifestMod { rel, path: dir, id, permissions, package: Some(path) });
    }
    mods.sort_by(|a, b| (choices.place(&a.id).0, &a.id).cmp(&(choices.place(&b.id).0, &b.id)));
    mods
}

/// The mods' stamp for the game folder's record (`mods-stamp`, the game's own compute: `api::loader`'s
/// `Loader::mods_stamp`): every mod with code the build finds in `cx`, manifest mods ([`ordered`]: a package's
/// `sites.toml` alone, as the game reads a package's code) and mods of the emulators' layout (their `exefs/` patch
/// files and code modules), with the list's order and switches, the acceptances and the switch table `switches`
/// (`exefs_switch.txt`'s text, empty for none) the build made.
pub fn stamp(cx: &Context, switches: &str) -> mods_stamp::Stamp {
    let choices = Choices::read(cx, &mut |_| {});
    let mut found = Vec::new();
    for m in ordered(cx, &choices, &mut |_| {}) {
        let mut files = code_files(&m);
        if m.package.is_some() {
            files.retain(|f| f == SITES);
        }
        let accepted = choices.accepted.iter().find(|(id, _)| *id == m.id).map(|(_, h)| h.clone());
        found.push(mods_stamp::Found {
            id: m.id,
            manifest: true,
            code_hash: code_hash(&m.path, &files),
            files,
            accepted,
        });
    }
    for (name, path) in patches::find_mods(&mods_root(cx)) {
        if path.join("mod.json").is_file() {
            continue;
        }
        let mut files: Vec<String> = patches::patch_files(&path).into_iter().map(|f| format!("exefs/{f}")).collect();
        files.extend(
            crate::modules::NAMES.iter().filter(|n| path.join("exefs").join(n).is_file()).map(|n| format!("exefs/{n}")),
        );
        if files.is_empty() {
            continue;
        }
        files.sort();
        found.push(mods_stamp::Found {
            id: format!("local/{name}"),
            manifest: false,
            code_hash: code_hash(&path, &files),
            files,
            accepted: None,
        });
    }
    let switched = mods_stamp::switch_mods(switches);
    mods_stamp::stamp(
        &found,
        mods_stamp::Choices { list: &choices.order, switches: &switched, broken: !choices.broken.is_empty() },
    )
}

/// The mods' stamp now, for game folder `game` started with user folder `user` and the environment `get`
/// (`HOS_MODS`, `HOS_OPTIONS_FILE`): [`stamp`] with the switch table the folder's last build made. The builder's one
/// call before it starts the game: `mods_stamp::compare` of the build record's stamp with this says what needs an
/// update first (nothing: the game is up to date with the mods).
pub fn current_stamp(game: &Path, user: Option<&Path>, get: impl Fn(&str) -> Option<String>) -> mods_stamp::Stamp {
    let cx = Context::new(game, user, get);
    let table = game.join(crate::switches::FILE);
    let small = std::fs::metadata(&table).is_ok_and(|m| m.len() <= SWITCH_TABLE_MAX);
    let text = if small { std::fs::read_to_string(&table).unwrap_or_default() } else { String::new() };
    stamp(&cx, &text)
}

/// The most bytes of the switch table [`current_stamp`] reads (the game's `api::loader::switch::FILE_MAX`).
const SWITCH_TABLE_MAX: u64 = 64 << 20;

/// A mod's place among the mods with patches: its place in the list, 0 for one of the emulators' layout (1 for a
/// manifest mod), its place in its own kind's order.
type Place = (usize, u8, usize);

/// The mods whose ExeFS patches the build reads, `mods` ([`patches::mod_order`]'s: name, folder, on) with the manifest
/// mods' put in: a folder with `mod.json` is a manifest mod, whose `exefs/` is taken only when its `mod.json` asks
/// for [`EXEFS`] and the player accepted its code as it is now ([`code_hash`]: the Mods tab's warning), and then under
/// its id, at its place in the list. Without both its files are not read (the game holds the mod until then).
pub fn with_manifest_exefs(
    mods: Vec<(String, PathBuf, bool)>,
    cx: &Context,
    log: &mut dyn FnMut(String),
) -> Vec<(String, PathBuf, bool)> {
    let choices = Choices::read(cx, &mut |_| {});
    let mut all: Vec<(Place, (String, PathBuf, bool))> = mods
        .into_iter()
        .filter(|(_, p, _)| !p.join("mod.json").is_file())
        .enumerate()
        .map(|(i, m)| ((choices.place(&format!("local/{}", m.0)).0, 0, i), m))
        .collect();
    for (i, m) in ordered(cx, &choices, &mut *log).into_iter().enumerate() {
        if patches::patch_files(&m.path).is_empty() && !crate::modules::has_modules(&m.path) {
            continue;
        }
        if !m.holds(EXEFS) {
            log(format!(
                "exefs: {}: its exefs patches are not applied: its mod.json does not ask for the permission exefs",
                m.id
            ));
            continue;
        }
        let (place, on) = choices.place(&m.id);
        let hash = code_hash(&m.path, &code_files(&m));
        let taken = choices.broken.is_empty() && hash.as_deref().is_some_and(|h| choices.is_accepted(&m.id, h));
        if !taken {
            log(format!(
                "exefs: {}: its exefs patches are not applied: {}",
                m.id,
                if !choices.broken.is_empty() {
                    choices.broken.clone()
                } else if hash.is_none() {
                    "its code files cannot be read".to_string()
                } else {
                    "the player has not accepted its code as it is now (the Mods tab asks)".to_string()
                }
            ));
        }
        all.push(((place, 1, i), (m.id, m.path, on && taken)));
    }
    all.sort_by_key(|(k, _)| *k);
    all.into_iter().map(|(_, m)| m).collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ids_and_places_as_the_game_reads_them() {
        assert!(id_valid("a-b/c.d_e1") && !id_valid("A/b") && !id_valid("a/b\tc") && !id_valid("a/-b"));
        assert!(folder_matches("anything", "a/b") && folder_matches("x/a/b", "a/b") && !folder_matches("x/ab", "a/b"));
    }

    #[test]
    fn the_code_hash_is_the_games() {
        let d = crate::nup::tests::scratch("code-mods");
        std::fs::create_dir_all(d.join("m/exefs")).unwrap();
        std::fs::write(d.join("m/mod.json"), br#"{"id":"a/b","permissions":["exefs","hooks.unsafe"]}"#).unwrap();
        std::fs::write(d.join("m/sites.toml"), b"format = 1\n").unwrap();
        std::fs::write(d.join("m/exefs/x.ips"), b"PATCHEOF").unwrap();
        let (id, permissions) = manifest(&d.join("m")).unwrap();
        let mut m = ManifestMod { rel: "m".into(), path: d.join("m"), id, permissions, package: None };
        assert_eq!(code_files(&m), ["exefs/x.ips", "sites.toml"]);
        // (with its sites alone: the SHA-256 of that file, as the game hashes it)
        m.permissions.retain(|p| p != EXEFS);
        let alone = code_hash(&m.path, &code_files(&m)).unwrap();
        assert_eq!(alone, format!("sha256:{}", build_core::key::to_hex(&Sha256::digest(b"format = 1\n"))));
        m.permissions.push(EXEFS.into());
        let both = code_hash(&m.path, &code_files(&m)).unwrap();
        let mut h = Sha256::new();
        for (n, b) in [("exefs/x.ips", &b"PATCHEOF"[..]), ("sites.toml", b"format = 1\n")] {
            h.update(n.as_bytes());
            h.update([0]);
            h.update((b.len() as u64).to_le_bytes());
            h.update(b);
        }
        assert_eq!(both, format!("sha256:{}", build_core::key::to_hex(&h.finalize())));
        assert_eq!(code_hash(&m.path, &[]), None);
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn the_trust_file_is_beside_the_list_or_the_game_folders() {
        let g = Path::new("/g");
        assert_eq!(trust_file(Path::new("/p/mods.json"), g), Path::new("/p/mods-trust.json"));
        assert_eq!(trust_file(Path::new("/g/user/mods.json"), g), Path::new("/g/mods-trust.json"));
        assert_eq!(trust_file(Path::new("/h/user/own.json"), g), Path::new("/h/user/own-trust.json"));
    }

    #[test]
    fn mods_are_found_in_the_lists_order() {
        let d = crate::nup::tests::scratch("code-mods-order");
        for (dir, id) in [("mods/one", "x/one"), ("mods/x/two", "x/two"), ("mods/y/z", "x/wrong")] {
            std::fs::create_dir_all(d.join(dir)).unwrap();
            std::fs::write(d.join(dir).join("mod.json"), format!("{{\"id\":\"{id}\"}}")).unwrap();
        }
        std::fs::create_dir_all(d.join("mods/emu/exefs")).unwrap();
        std::fs::write(d.join("mods.json"), br#"{"mods":[{"id":"x/two","enabled":false}]}"#).unwrap();
        std::fs::write(d.join("mods-trust.json"), br#"{"mods":[{"id":"x/two","accepted":"sha256:1"}]}"#).unwrap();
        let cx = Context { game: d.clone(), ..Context::default() };
        let choices = Choices::read(&cx, &mut |_| {});
        assert_eq!(choices.place("x/two"), (0, false));
        assert!(choices.is_accepted("x/two", "sha256:1") && !choices.is_accepted("x/one", "sha256:1"));
        let ids: Vec<String> = ordered(&cx, &choices, &mut |_| {}).into_iter().map(|m| m.id).collect();
        assert_eq!(
            ids,
            ["x/two", "x/one"],
            "the list's first, then by id; a misplaced folder and an emulator mod are none"
        );
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_manifest_mods_exefs_is_taken_under_its_permission_and_acceptance() {
        let d = crate::nup::tests::scratch("code-mods-exefs");
        let put = |rel: &str, bytes: &[u8]| {
            let p = d.join(rel);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            std::fs::write(p, bytes).unwrap();
        };
        put("mods/emu/exefs/E0.ips", b"PATCHEOF");
        put("mods/code/mod.json", br#"{"id":"a/code","permissions":["exefs"]}"#);
        put("mods/code/exefs/E0.ips", b"PATCHEOF");
        put("mods/bare/mod.json", br#"{"id":"a/bare"}"#);
        put("mods/bare/exefs/E0.ips", b"PATCHEOF");
        put("mods.json", br#"{"mods":[{"id":"a/code"},{"id":"local/emu"}]}"#);
        let cx = Context { game: d.clone(), ..Context::default() };
        let take = |log: &mut Vec<String>| {
            let (_, mods) = patches::mod_order(&cx, &mut |_| {});
            with_manifest_exefs(mods, &cx, &mut |l| log.push(l))
                .into_iter()
                .map(|(n, _, on)| (n, on))
                .collect::<Vec<_>>()
        };
        let mut log = Vec::new();
        assert_eq!(take(&mut log), [(String::from("a/code"), false), (String::from("emu"), true)], "not accepted: off");
        assert!(log.iter().any(|l| l.contains("a/bare") && l.contains("does not ask for the permission exefs")));
        assert!(log.iter().any(|l| l.contains("a/code") && l.contains("has not accepted")));
        let m = ManifestMod {
            rel: "code".into(),
            path: d.join("mods/code"),
            id: "a/code".into(),
            permissions: vec![EXEFS.into()],
            package: None,
        };
        let hash = code_hash(&m.path, &code_files(&m)).unwrap();
        put("mods-trust.json", format!("{{\"mods\":[{{\"id\":\"a/code\",\"accepted\":\"{hash}\"}}]}}").as_bytes());
        assert_eq!(take(&mut Vec::new()), [(String::from("a/code"), true), (String::from("emu"), true)], "accepted");
        // (its code changed since: held again)
        put("mods/code/exefs/E0.ips", b"PATCH\0\0\0EOF");
        assert_eq!(take(&mut Vec::new())[0], (String::from("a/code"), false), "its code changed: held again");
        std::fs::remove_dir_all(&d).unwrap();
    }
}
