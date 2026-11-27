//! A mod's folder as the author's commands take it: the folder argument, and its manifest (`mod.toml` or `mod.json`,
//! exactly one: `api::manifest::file`) read as the game reads a player's mod (`api::manifest`, the one reader).

use std::path::{Path, PathBuf};

use api::manifest::file::{self, Format};
use api::manifest::{ManifestError, ModManifest, Reader};

use crate::error::{Error, Result};

/// The manifest's name a new mod gets: `mod.toml`.
pub(crate) const NEW_MANIFEST: &str = file::TOML;

/// Which manifest file `dir` has, `None` none: an error naming both when both are there.
pub(crate) fn find(dir: &Path) -> Result<Option<Format>> {
    file::find(dir).map_err(|e| Error::Failed(e.to_string()))
}

/// The name of `dir`'s manifest file: the one it has, else `mod.toml` (the tests' copy of a built-in mod).
#[cfg(test)]
#[must_use]
pub(crate) fn manifest_name(dir: &Path) -> &'static str {
    find(dir).ok().flatten().map_or(NEW_MANIFEST, Format::name)
}

/// A refusal of the manifest `format` as a line: `mod.json: <why>` (a TOML syntax error's own `mod.toml:<line>: ..`).
#[must_use]
pub(crate) fn refusal(format: Format, e: &ManifestError) -> String {
    let text = e.to_string();
    if text.starts_with(format.name()) { text } else { format!("{format}: {text}") }
}

/// A mod's folder and its manifest.
#[derive(Debug)]
pub(crate) struct ModDir {
    /// The folder.
    pub dir: PathBuf,
    /// Which file its manifest is.
    pub format: Format,
    /// The manifest as the game reads it, or why it refuses it.
    pub manifest: Result<ModManifest, ManifestError>,
    /// The manifest's value as written (`None` when it is not an object): what the reader does not keep.
    pub raw: Option<serde_json::Map<String, serde_json::Value>>,
}

impl ModDir {
    /// The mod at `dir`: an error when it has no manifest (or it cannot be read, or it has both), a refused manifest
    /// kept as such.
    pub fn open(dir: &Path) -> Result<Self> {
        Self::open_as(dir, Reader::Player)
    }

    /// The mod at `dir`, its manifest read by `reader` (the system mods' reader for a built-in script mod of a
    /// checkout's `game/mods/`).
    pub fn open_as(dir: &Path, reader: Reader) -> Result<Self> {
        let Some(format) = find(dir)? else {
            return Err(Error::Failed(format!(
                "{}: no mod.toml or mod.json: the folder is not a mod's (mod init makes one)",
                dir.display()
            )));
        };
        let path = dir.join(format.name());
        let text = std::fs::read(&path).map_err(|e| Error::io(&path, e))?;
        let manifest = api::manifest::parse_as(format, &text, reader);
        let raw = match file::to_value(format, &text) {
            Ok(serde_json::Value::Object(m)) => Some(m),
            _ => None,
        };
        Ok(Self { dir: dir.to_path_buf(), format, manifest, raw })
    }

    /// Its manifest file's name.
    #[must_use]
    pub fn file_name(&self) -> &'static str {
        self.format.name()
    }

    /// The manifest, or the game's refusal of it as a failure.
    pub fn manifest(&self) -> Result<&ModManifest> {
        self.manifest.as_ref().map_err(|e| Error::Failed(refusal(self.format, e)))
    }

    /// A string field of the manifest as written.
    #[must_use]
    pub fn raw_str(&self, field: &str) -> Option<&str> {
        self.raw.as_ref()?.get(field)?.as_str()
    }
}

/// Whether `dir` is a built-in mod's folder: a folder of a checkout's `game/mods/` (beside `game/crates/api/`). Only
/// those are read as the game reads its own (`system/` ids allowed); a player's folder claiming a `system/` id elsewhere
/// is read as a player's, which refuses it.
#[must_use]
pub(crate) fn is_built_in(dir: &Path) -> bool {
    let Ok(dir) = dir.canonicalize() else { return false };
    let Some(mods) = dir.parent() else { return false };
    let Some(game) = mods.parent() else { return false };
    mods.file_name().is_some_and(|n| n == "mods")
        && game.file_name().is_some_and(|n| n == "game")
        && game.join("crates").join("api").join("Cargo.toml").is_file()
}

/// The folder a command names (its one plain argument), `.` when none.
#[must_use]
pub(crate) fn folder(plain: &[String]) -> PathBuf {
    PathBuf::from(plain.first().map_or(".", String::as_str))
}
