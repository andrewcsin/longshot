//! The game folder: its checks before a build, the files the finish puts in it, and what it keeps for the next build.
//!
//! The new files are copied in beside the old ones as `<name>.new` and swapped in only once all are complete: a build
//! stopped while copying, or a full disk, once left a half-written 460 MB exe and no game to play; the old game stays
//! playable until the swap. A file the last finish put there, still as it was, with the same bytes as the new one, is
//! not copied again (the installed note): an update with nothing changed would copy the same exe again, 4-8 s and
//! more where an antivirus reads each new exe.

use crate::options::{CompileShaders, GameSource, LANGUAGES, Upscaler};
use build_core::{Error, IoContext, Result, fsx};
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// A path as compared: its real place where it exists (links and `..` resolved), else absolute; on Windows without
/// regard to case, as its file systems take it.
fn compared(p: &Path) -> PathBuf {
    let p = std::fs::canonicalize(p).unwrap_or_else(|_| std::path::absolute(p).unwrap_or_else(|_| p.to_path_buf()));
    if cfg!(windows) { PathBuf::from(p.to_string_lossy().to_lowercase()) } else { p }
}

fn overlap(a: &Path, b: &Path) -> bool {
    let (a, b) = (compared(a), compared(b));
    a.starts_with(&b) || b.starts_with(&a)
}

/// Where a build writes is apart from what it must not touch: the game folder `out` from the builder's own folders
/// (`builder`: the work folder, the store, the tools: a clean-up of one would take the other), and both `out` and
/// the work folder from the player's game files (a dump's folders, either way round: linking its romfs into a game
/// folder inside it, or making the work folder's exefs again in it, would delete the dump's own files; the .nup
/// inside either).
pub fn check_places(out: &Path, work: &Path, builder: &[(&str, &Path)], game: &GameSource) -> Result<()> {
    for (what, dir) in builder {
        if overlap(out, dir) {
            return Err(Error::player(
                "game_folder_overlaps",
                format!(
                    "The game folder {} and the builder's {what} {} are one inside the other. Choose another game folder.",
                    out.display(),
                    dir.display()
                ),
            ));
        }
    }
    let theirs: Vec<&Path> = match game {
        GameSource::Nup(n) => vec![n.as_path()],
        GameSource::Folder { romfs, exefs } => vec![romfs.as_path(), exefs.as_path()],
    };
    for (what, ours) in [("game folder", out), ("work folder", work)] {
        for t in &theirs {
            let clash = match game {
                GameSource::Nup(_) => compared(t).starts_with(compared(ours)),
                GameSource::Folder { .. } => overlap(ours, t),
            };
            if clash {
                return Err(Error::player(
                    "game_files_overlap",
                    format!(
                        "Your game files {} and the {what} {} are one inside the other: the build would write over \
                         them. Choose a {what} apart from your game files.",
                        t.display(),
                        ours.display()
                    ),
                ));
            }
        }
    }
    Ok(())
}

// ---- installing

/// What the last finish copied in, each file's hash and stat (`<out>/.longshot_installed.json`).
pub const INSTALLED_NOTE: &str = ".longshot_installed.json";

#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
struct Installed {
    sha1: String,
    stat: (u64, u128, u64),
}

/// What says a file in the game folder is still the one the finish put there: nothing but a write that keeps its size
/// and time, in place, changes all three.
fn stat_of(path: &Path) -> Option<(u64, u128, u64)> {
    let m = std::fs::metadata(path).ok()?;
    let t = m.modified().ok()?.duration_since(std::time::UNIX_EPOCH).ok()?.as_nanos();
    #[cfg(unix)]
    let id = std::os::unix::fs::MetadataExt::ino(&m);
    #[cfg(not(unix))]
    let id = 0;
    Some((m.len(), t, id))
}

fn rel_name(out: &Path, dst: &Path) -> String {
    dst.strip_prefix(out).unwrap_or(dst).to_string_lossy().replace('\\', "/")
}

fn with_suffix(p: &Path, suffix: &str) -> PathBuf {
    let mut s = p.as_os_str().to_os_string();
    s.push(suffix);
    PathBuf::from(s)
}

/// What [`install`] did.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct InstallCount {
    /// Files copied in.
    pub copied: usize,
    /// Files already there as they would be.
    pub kept: usize,
}

fn read_note(out: &Path) -> BTreeMap<String, Installed> {
    std::fs::read(out.join(INSTALLED_NOTE)).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}

fn write_note(out: &Path, note: &BTreeMap<String, Installed>) {
    // (not written: the next finish copies them all again, and takes no file there for its own)
    let _ = serde_json::to_vec(note).map(|b| fsx::write_atomic(&out.join(INSTALLED_NOTE), &b));
}

/// Whether the file at `dst` in the game folder is one the builder put there and nobody changed since (the installed
/// note's stat): such a file is the builder's to replace or remove; any other is the player's own, left alone.
pub fn ours(out: &Path, dst: &Path) -> bool {
    read_note(out).get(&rel_name(out, dst)).is_some_and(|h| Some(h.stat) == stat_of(dst))
}

/// The files of `dsts` the builder put in the game folder (and that are as it left them) removed, with their notes;
/// the player's own stay. The names removed.
pub fn uninstall(out: &Path, dsts: &[PathBuf]) -> Result<Vec<String>> {
    let mut note = read_note(out);
    let mut gone = Vec::new();
    for dst in dsts {
        let rel = rel_name(out, dst);
        if note.get(&rel).is_some_and(|h| Some(h.stat) == stat_of(dst)) {
            fsx::remove_file(dst)?;
            note.remove(&rel);
            gone.push(rel);
            if let Some(dir) = dst.parent().filter(|d| *d != out) {
                let _ = std::fs::remove_dir(dir); // (its folder too, once empty: ngx/)
            }
        }
    }
    if !gone.is_empty() {
        write_note(out, &note);
    }
    Ok(gone)
}

/// `files` (source, destination in `out`) put in the game folder whole: the changed ones staged as `<dst>.new`, then
/// swapped in together, each old file moved aside first (`<dst>.old`) and put back if a later swap fails, so the folder
/// holds the old build or the new one, never half of each; the note of what was installed written after.
pub fn install(out: &Path, files: &[(PathBuf, PathBuf)]) -> Result<InstallCount> {
    let mut note = read_note(out);
    let mut staged = Vec::new();
    let mut count = InstallCount::default();
    for (src, dst) in files {
        let sha1 = build_core::key::file_sha1(src)?;
        let had = note.get(&rel_name(out, dst));
        // (the destination itself is never read: on a cold cache that read took longer than the copy)
        if had.is_some_and(|h| h.sha1 == sha1 && Some(h.stat) == stat_of(dst)) {
            let _ = std::fs::remove_file(with_suffix(dst, ".new")); // (an earlier build's, stopped before its swap)
            count.kept += 1;
            continue;
        }
        let new = with_suffix(dst, ".new");
        if let Some(dir) = new.parent() {
            std::fs::create_dir_all(dir).at(dir)?;
        }
        let _ = std::fs::remove_file(&new);
        if let Err(e) = std::fs::copy(src, &new) {
            for (_, n, _) in &staged {
                let _ = std::fs::remove_file(n);
            }
            let _ = std::fs::remove_file(&new);
            return Err(Error::player(
                "stage_failed",
                format!(
                    "Could not put the new build at {} ({e}). Check that the game folder is writable and has room, then \
                     build again. Nothing of the game there was replaced.",
                    new.display()
                ),
            ));
        }
        staged.push((dst.clone(), new, sha1));
    }
    // (each swap: the old file aside, the new one in; undone in reverse on the first that fails)
    let mut swapped: Vec<(&PathBuf, Option<PathBuf>)> = Vec::new();
    let mut failed = None;
    for (dst, new, _) in &staged {
        let old = with_suffix(dst, ".old");
        let _ = std::fs::remove_file(&old);
        let aside = match dst.symlink_metadata() {
            Ok(_) => match fsx::rename(dst, &old) {
                Ok(()) => Some(old),
                Err(e) => {
                    failed = Some((dst, e));
                    break;
                }
            },
            Err(_) => None,
        };
        // (Linux: a running copy keeps its own file; Windows: a running exe can be moved aside, not written over)
        match fsx::rename(new, dst) {
            Ok(()) => swapped.push((dst, aside)),
            Err(e) => {
                if let Some(old) = aside {
                    let _ = fsx::rename(&old, dst);
                }
                failed = Some((dst, e));
                break;
            }
        }
    }
    if let Some((dst, e)) = failed {
        for (d, aside) in swapped.into_iter().rev() {
            match aside {
                Some(old) => {
                    let _ = fsx::rename(&old, d);
                }
                None => {
                    let _ = std::fs::remove_file(d);
                }
            }
        }
        for (_, n, _) in &staged {
            let _ = std::fs::remove_file(n);
        }
        return Err(Error::player(
            "game_running",
            format!(
                "Could not replace {} ({e}). Close any running copy of Longshot from this folder, then build again. \
                 The game folder is as it was before this build.",
                dst.display()
            ),
        ));
    }
    for (_, aside) in &swapped {
        if let Some(old) = aside {
            let _ = std::fs::remove_file(old); // (a running exe's old file: gone when it ends, or at the next build)
        }
    }
    for (dst, _, sha1) in staged {
        if let Some(stat) = stat_of(&dst) {
            note.insert(rel_name(out, &dst), Installed { sha1, stat });
        }
        count.copied += 1;
    }
    write_note(out, &note);
    Ok(count)
}

// ---- the folder's own files

/// The language a game folder was built in: the code line of its language.txt.
pub fn folder_language(out: &Path) -> Option<&'static str> {
    let text = std::fs::read_to_string(out.join("language.txt")).ok()?;
    text.lines()
        .map(str::trim)
        .filter(|l| !l.is_empty() && !l.starts_with('#'))
        .find_map(|l| LANGUAGES.iter().map(|x| x.0).find(|c| *c == l))
}

/// `language.txt`: the code the game reads (host/nn_applet.c writes the same text).
pub fn language_text(code: &str) -> String {
    let mut s = String::from(
        "# The game's language. Change the line below to one of the codes listed here, save, and start the game \
         again.\n\n",
    );
    s.push_str(code);
    s.push_str("\n\n");
    for (c, name) in LANGUAGES {
        s.push_str(&format!("# {c:<8} {name}\n"));
    }
    s
}

/// The game folder's `longshot_options.ini`, which the game's menu also writes.
pub fn options_path(out: &Path) -> PathBuf {
    out.join("longshot_options.ini")
}

const COMPILE_KEY: &str = "compile_shaders";

/// The Compile shaders choice the folder holds, if it holds one.
pub fn folder_compile_shaders(out: &Path) -> Option<CompileShaders> {
    let text = std::fs::read_to_string(options_path(out)).ok()?;
    text.lines().find_map(|l| {
        let (k, v) = l.trim().split_once('=')?;
        (k.trim() == COMPILE_KEY).then(|| if v.trim() == "1" { CompileShaders::All } else { CompileShaders::Most })
    })
}

/// `compile_shaders=<n>` into the folder's `longshot_options.ini`, its other lines as they are. A file with only this
/// line still makes the game's first start a first start (gpu/vk/vk_menu.cpp menu_init).
pub fn write_compile_shaders(out: &Path, level: CompileShaders) -> Result<()> {
    let path = options_path(out);
    let old = std::fs::read_to_string(&path).unwrap_or_default();
    let mut lines: Vec<&str> =
        old.lines().filter(|l| l.split('=').next().map(str::trim) != Some(COMPILE_KEY)).collect();
    let line = format!("{COMPILE_KEY}={}", level.number());
    lines.push(&line);
    fsx::write_if_changed(&path, format!("{}\n", lines.join("\n")).as_bytes()).map(|_| ())
}

/// `longshot_version.txt`: which release these tools are (`version=`) and their sources' fingerprint (`source=`, the
/// game's first log line's: the crash report calls a build a release only when the two match a release's), and where
/// the game sends what the player agreed to send (the tree's addresses).
pub fn version_text(release: &str, describe: &str, addresses: &BTreeMap<String, String>) -> String {
    let mut s = format!("version={release}\nsource={describe}\n");
    if let Ok(exe) = std::env::var("LONGSHOT_BUILDER_EXE") {
        s.push_str(&format!("builder={exe}\n"));
    }
    for key in ["crash_reports", "perf_reports"] {
        if let Some(v) = addresses.get(key).filter(|v| v.starts_with("https://")) {
            s.push_str(&format!("{key}={v}\n"));
        }
    }
    s
}

/// The `[addresses]` of an ini file (the tree's addresses.ini): `key = value` lines.
pub fn read_addresses(path: &Path) -> BTreeMap<String, String> {
    let text = std::fs::read_to_string(path).unwrap_or_default();
    text.lines()
        .map(str::trim)
        .filter(|l| !l.starts_with('#') && !l.starts_with('['))
        .filter_map(|l| l.split_once('='))
        .map(|(k, v)| (k.trim().to_string(), v.trim().to_string()))
        .filter(|(_, v)| !v.is_empty())
        .collect()
}

// ---- the build record

/// The record a build leaves in the game folder (`longshot_build.json`): what `longshot-build update` builds it
/// again from.
pub const RECORD_FILE: &str = "longshot_build.json";
const RECORD_FORMAT: u32 = 1;

/// What a game folder was built from and with.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Record {
    /// The record's format.
    pub format: u32,
    /// The builder's release that built it.
    pub builder: String,
    /// The player's copy.
    pub game: GameSource,
    /// The upscalers built in.
    pub upscalers: Vec<Upscaler>,
    /// The user folder the mods' list was read from, when one was named.
    pub user: Option<PathBuf>,
    /// The vendors' licenses accepted for it, each for its files' pin (crate::runtimes): `update` downloads what they
    /// cover again, and asks again for a vendor whose pin changed since.
    #[serde(default)]
    pub accepted: Vec<Accepted>,
}

/// A vendor's license accepted for the files of one pin.
#[derive(Clone, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub struct Accepted {
    /// The vendor.
    pub vendor: crate::runtimes::Vendor,
    /// The pin its files came from ([`crate::runtimes::Vendor::pin`]).
    pub pin: String,
}

impl Accepted {
    /// The vendors accepted for their pins as this builder has them.
    pub fn current(list: &[Accepted]) -> Vec<crate::runtimes::Vendor> {
        list.iter().filter(|a| a.pin == a.vendor.pin()).map(|a| a.vendor).collect()
    }

    /// The vendors accepted now, for this builder's pins.
    pub fn of(vendors: &[crate::runtimes::Vendor]) -> Vec<Accepted> {
        vendors.iter().map(|&vendor| Accepted { vendor, pin: vendor.pin().to_string() }).collect()
    }
}

impl Record {
    /// A record for this build.
    pub fn new(builder: &str, game: &GameSource, upscalers: &[Upscaler], user: Option<&Path>) -> Record {
        Record {
            format: RECORD_FORMAT,
            builder: builder.to_string(),
            game: game.clone(),
            upscalers: upscalers.to_vec(),
            user: user.map(Path::to_path_buf),
            accepted: Vec::new(),
        }
    }

    /// The record of game folder `out`, or the player told it was not built by this builder.
    pub fn read(out: &Path) -> Result<Record> {
        let path = out.join(RECORD_FILE);
        let not_ours = || {
            Error::player(
                "not_built_here",
                format!(
                    "The folder {} was not built by this builder (it has no {RECORD_FILE}). Choose your game files and \
                     build into it once; updates after that work by themselves.",
                    out.display()
                ),
            )
        };
        let bytes = std::fs::read(&path).map_err(|_| not_ours())?;
        let r: Record = serde_json::from_slice(&bytes).map_err(|_| not_ours())?;
        if r.format != RECORD_FORMAT {
            return Err(not_ours());
        }
        Ok(r)
    }

    /// The record written into `out`.
    pub fn write(&self, out: &Path) -> Result<()> {
        let bytes = serde_json::to_vec_pretty(self).map_err(|e| Error::format("the build record", e.to_string()))?;
        fsx::write_if_changed(&out.join(RECORD_FILE), &bytes).map(|_| ())
    }
}

/// What an older builder left in a game folder that this one does not use (its marks, its copy of the exefs, its
/// unpack's staging folder): the names removed. Its unpacked romfs goes with the romfs's placing (crate::read).
pub fn old_builder_leftovers(out: &Path) -> Result<Vec<String>> {
    let mut gone = Vec::new();
    for name in [".longshot_romfs", ".longshot_romfs_heads", ".longshot_romfs_checked", ".longshot_exefs", ".game"] {
        let p = out.join(name);
        if p.is_dir() {
            fsx::remove_tree(&p)?;
            gone.push(name.to_string());
        } else if p.is_file() {
            fsx::remove_file(&p)?;
            gone.push(name.to_string());
        }
    }
    Ok(gone)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("build-driver-folder-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn an_install_copies_what_changed_and_keeps_what_did_not() {
        let d = scratch("install");
        let (src, out) = (d.join("src"), d.join("out"));
        std::fs::create_dir_all(&src).unwrap();
        std::fs::write(src.join("a"), b"one").unwrap();
        std::fs::write(src.join("b"), b"two").unwrap();
        let files = vec![(src.join("a"), out.join("a")), (src.join("b"), out.join("bin/b"))];
        assert_eq!(install(&out, &files).unwrap(), InstallCount { copied: 2, kept: 0 });
        assert_eq!(std::fs::read(out.join("bin/b")).unwrap(), b"two");
        assert_eq!(install(&out, &files).unwrap(), InstallCount { copied: 0, kept: 2 });
        std::fs::write(src.join("a"), b"three").unwrap();
        assert_eq!(install(&out, &files).unwrap(), InstallCount { copied: 1, kept: 1 });
        assert_eq!(std::fs::read(out.join("a")).unwrap(), b"three");
        // (a file changed in the folder since is copied again)
        std::fs::write(out.join("bin/b"), b"twO").unwrap();
        assert_eq!(install(&out, &files).unwrap().copied, 1);
        assert_eq!(std::fs::read(out.join("bin/b")).unwrap(), b"two");
        assert!(!out.join("a.new").exists());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn a_swap_that_fails_half_way_leaves_the_old_build() {
        let d = scratch("rollback");
        let (src, out) = (d.join("src"), d.join("out"));
        std::fs::create_dir_all(&src).unwrap();
        for (n, t) in [("a", "old a"), ("b", "old b")] {
            std::fs::write(src.join(n), t).unwrap();
        }
        let files = vec![(src.join("a"), out.join("a")), (src.join("b"), out.join("b"))];
        install(&out, &files).unwrap();
        std::fs::write(src.join("a"), "new a").unwrap();
        std::fs::write(src.join("b"), "new b").unwrap();
        // (b cannot be moved aside, as a file held open on Windows: a folder in its place, and one where it would go)
        std::fs::remove_file(out.join("b")).unwrap();
        std::fs::create_dir_all(out.join("b/held")).unwrap();
        std::fs::create_dir_all(out.join("b.old/held")).unwrap();
        assert!(matches!(install(&out, &files), Err(Error::Player { code: "game_running", .. })));
        assert_eq!(std::fs::read_to_string(out.join("a")).unwrap(), "old a", "the first swap was undone");
        let left: Vec<PathBuf> = fsx::files_under(&out).unwrap();
        assert!(
            left.iter().all(|f| !f.to_string_lossy().ends_with(".new") && !f.to_string_lossy().ends_with(".old")),
            "{left:?}"
        );
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn only_what_the_builder_put_there_is_its_to_replace_or_remove() {
        let d = scratch("ours");
        let (src, out) = (d.join("src"), d.join("out"));
        std::fs::create_dir_all(&src).unwrap();
        std::fs::write(src.join("lib.dll"), "pinned 1").unwrap();
        let ngx = out.join("ngx/x.dll");
        install(&out, &[(src.join("lib.dll"), out.join("lib.dll")), (src.join("lib.dll"), ngx.clone())]).unwrap();
        assert!(ours(&out, &out.join("lib.dll")));
        std::fs::write(out.join("theirs.dll"), "the player's").unwrap();
        assert!(!ours(&out, &out.join("theirs.dll")));
        std::fs::write(out.join("lib.dll"), "the player's newer").unwrap();
        assert!(!ours(&out, &out.join("lib.dll")), "changed since: the player's");
        let gone = uninstall(&out, &[out.join("lib.dll"), out.join("theirs.dll"), ngx.clone()]).unwrap();
        assert_eq!(gone, ["ngx/x.dll"]);
        assert!(out.join("lib.dll").is_file() && out.join("theirs.dll").is_file() && !out.join("ngx").exists());
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn the_folder_s_choices_read_back() {
        let d = scratch("choices");
        std::fs::write(d.join("language.txt"), language_text("de")).unwrap();
        assert_eq!(folder_language(&d), Some("de"));
        assert_eq!(folder_compile_shaders(&d), None);
        std::fs::write(options_path(&d), "fps=60\ncompile_shaders=0\n").unwrap();
        write_compile_shaders(&d, CompileShaders::All).unwrap();
        assert_eq!(std::fs::read_to_string(options_path(&d)).unwrap(), "fps=60\ncompile_shaders=1\n");
        assert_eq!(folder_compile_shaders(&d), Some(CompileShaders::All));
        let mut r = Record::new("v1", &GameSource::Nup("/g/x.nup".into()), &[Upscaler::Fsr4], None);
        r.accepted = Accepted::of(&[crate::runtimes::Vendor::Amd]);
        r.accepted.push(Accepted { vendor: crate::runtimes::Vendor::Nvidia, pin: "an earlier pin".into() });
        r.write(&d).unwrap();
        assert_eq!(Record::read(&d).unwrap(), r);
        // (a license accepted for an earlier pin is not this pin's: asked again)
        assert_eq!(Accepted::current(&r.accepted), [crate::runtimes::Vendor::Amd]);
        assert!(matches!(Record::read(&d.join("none")), Err(Error::Player { code: "not_built_here", .. })));
        std::fs::remove_dir_all(&d).unwrap();
    }

    #[test]
    fn the_places_are_apart_from_the_builder_s_and_the_game_s() {
        let d = scratch("apart");
        let nup = GameSource::Nup(d.join("dl/g.nup"));
        let (game, work) = (d.join("game"), d.join("work"));
        assert!(check_places(&game, &work, &[("work folder", &work)], &nup).is_ok());
        assert!(check_places(&work.join("game"), &work, &[("work folder", &work)], &nup).is_err());
        assert!(check_places(&d, &work, &[("store", &d.join("store"))], &nup).is_err());
        // (a .nup beside the game folder is fine; inside the game folder or the work folder it is not)
        assert!(check_places(&d.join("dl/Longshot"), &work, &[], &nup).is_ok());
        assert!(check_places(&d.join("dl"), &work, &[], &nup).is_err());
        assert!(check_places(&game, &d.join("dl"), &[], &nup).is_err());
        // (a dump: either way round, the game folder or the work folder)
        let dump = d.join("dump");
        let folder = GameSource::Folder { romfs: dump.join("romfs"), exefs: dump.join("exefs") };
        assert!(check_places(&game, &work, &[], &folder).is_ok());
        for (out, w) in [(&dump, &work), (&dump.join("romfs/x"), &work), (&game, &dump.join("exefs")), (&d, &work)] {
            assert!(
                matches!(check_places(out, w, &[], &folder), Err(Error::Player { code: "game_files_overlap", .. })),
                "{} {}",
                out.display(),
                w.display()
            );
        }
        std::fs::write(d.join(".longshot_romfs"), b"unpacked by this builder: x.nup 1\n").unwrap();
        std::fs::create_dir_all(d.join(".longshot_exefs")).unwrap();
        assert_eq!(old_builder_leftovers(&d).unwrap(), [".longshot_romfs", ".longshot_exefs"]);
        assert!(old_builder_leftovers(&d).unwrap().is_empty());
        std::fs::remove_dir_all(&d).unwrap();
    }
}
