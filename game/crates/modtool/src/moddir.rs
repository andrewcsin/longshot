//! A mod's folder as the author's commands take it: the folder argument, and its `mod.json` read as the game reads a
//! player's mod (`api::manifest`, the one reader).

use std::path::{Path, PathBuf};

use api::manifest::{ManifestError, ModManifest, Reader};

use crate::error::{Error, Result};

/// The manifest's name in a mod's folder.
pub(crate) const MANIFEST: &str = "mod.json";

/// A mod's folder and its manifest.
#[derive(Debug)]
pub(crate) struct ModDir {
    /// The folder.
    pub dir: PathBuf,
    /// The manifest as the game reads it, or why it refuses it.
    pub manifest: Result<ModManifest, ManifestError>,
    /// The manifest's JSON as written (`None` when it is not a JSON object): what the reader does not keep.
    pub raw: Option<serde_json::Map<String, serde_json::Value>>,
}

impl ModDir {
    /// The mod at `dir`: an error when it has no `mod.json` (or it cannot be read), a refused manifest kept as such.
    pub fn open(dir: &Path) -> Result<Self> {
        Self::open_as(dir, Reader::Player)
    }

    /// The mod at `dir`, its manifest read by `reader` (the system mods' reader for a built-in script mod of a
    /// checkout's `game/mods/`).
    pub fn open_as(dir: &Path, reader: Reader) -> Result<Self> {
        let file = dir.join(MANIFEST);
        let text = match std::fs::read(&file) {
            Ok(t) => t,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                return Err(Error::Failed(format!(
                    "{}: no {MANIFEST}: the folder is not a mod's (mod init makes one)",
                    dir.display()
                )));
            }
            Err(e) => return Err(Error::io(&file, e)),
        };
        let manifest = api::manifest::parse(&text, reader);
        let body = text.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(&text);
        let raw = match serde_json::from_slice(body) {
            Ok(serde_json::Value::Object(m)) => Some(m),
            _ => None,
        };
        Ok(Self { dir: dir.to_path_buf(), manifest, raw })
    }

    /// The manifest, or the game's refusal of it as a failure.
    pub fn manifest(&self) -> Result<&ModManifest> {
        self.manifest.as_ref().map_err(|e| Error::Failed(format!("{MANIFEST}: {e}")))
    }

    /// A string field of the manifest as written.
    #[must_use]
    pub fn raw_str(&self, field: &str) -> Option<&str> {
        self.raw.as_ref()?.get(field)?.as_str()
    }
}

/// The folder a command names (its one plain argument), `.` when none.
#[must_use]
pub(crate) fn folder(plain: &[String]) -> PathBuf {
    PathBuf::from(plain.first().map_or(".", String::as_str))
}
