//! A mod folder's manifest file: `mod.toml` (the preferred one) or `mod.json` (still taken), exactly one of them.
//!
//! The two are one manifest written two ways: a `mod.toml` is read into the same JSON value its `mod.json` twin would
//! be ([`to_json`], [`to_value`]), and everything after that (the game's `api::manifest::parse`, the tools' reading of
//! the fields as written) sees JSON only, so the rules, the limits and the JSON Schema
//! (`website/public/schemas/mod.schema.json`) are the same for both. A folder with both files is refused, naming both
//! ([`FindError::Both`]): which one counts is never a guess.
//!
//! What TOML has and JSON has not: a date or time is read as its text (no field of the manifest is one, so the
//! manifest's reader refuses it where a string is not wanted); `nan` and `inf` are refused here. What JSON has and
//! TOML has not: `null`, which no manifest needs (a field left out means the same, a keybind's `"pad"` too).
//!
//! For an editor, a `mod.toml`'s first line names the schema, as taplo (Even Better TOML) reads it: [`SCHEMA_LINE`].
//! A `mod.json` names it in its `"$schema"` field.
//!
//! Every reader of a mod's folder finds its manifest here: the game's loader, the builder, the modtool and schema-gen.
//! Nothing else is a manifest: the signed repository index, a profile and the builder's documents stay JSON.

use std::borrow::Cow;
use std::fmt;
use std::io::Read as _;
use std::path::{Path, PathBuf};

/// The preferred manifest's file name.
pub const TOML: &str = "mod.toml";
/// The manifest's file name in JSON, still taken.
pub const JSON: &str = "mod.json";
/// Both names, the preferred first.
pub const NAMES: [&str; 2] = [TOML, JSON];
/// The manifest's JSON Schema, as published (`api::manifest::schema::URL` is the same).
pub const SCHEMA_URL: &str = "https://longshot.magicbean.dev/schemas/mod.schema.json";
/// The first line of a `mod.toml` that names the schema for taplo and Even Better TOML.
pub const SCHEMA_LINE: &str = "#:schema https://longshot.magicbean.dev/schemas/mod.schema.json";

/// Which of the two a manifest is written in.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Format {
    /// `mod.toml`.
    Toml,
    /// `mod.json`.
    Json,
}

impl Format {
    /// Its file name.
    #[must_use]
    pub const fn name(self) -> &'static str {
        match self {
            Self::Toml => TOML,
            Self::Json => JSON,
        }
    }

    /// The format of a manifest's file name, `None` for any other name.
    #[must_use]
    pub fn of(name: &str) -> Option<Self> {
        match name {
            TOML => Some(Self::Toml),
            JSON => Some(Self::Json),
            _ => None,
        }
    }
}

impl fmt::Display for Format {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.name())
    }
}

/// Whether `name` is a manifest's file name (either one).
#[must_use]
pub fn is_name(name: &str) -> bool {
    Format::of(name).is_some()
}

/// Why a folder's manifest cannot be chosen.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum FindError {
    /// Both files are there.
    #[error(
        "{} and {} are both there: a mod has one manifest, mod.toml or mod.json; remove one",
        toml.display(),
        json.display()
    )]
    Both {
        /// The `mod.toml`.
        toml: PathBuf,
        /// The `mod.json`.
        json: PathBuf,
    },
}

/// The manifest of the folder `dir`, from `is_file` (whether a file of that name is in it: any disk's way of looking):
/// `None` when there is none, an error naming both when both are there.
pub fn choose(dir: &Path, is_file: impl Fn(&str) -> bool) -> Result<Option<Format>, FindError> {
    match (is_file(TOML), is_file(JSON)) {
        (true, true) => Err(FindError::Both { toml: dir.join(TOML), json: dir.join(JSON) }),
        (true, false) => Ok(Some(Format::Toml)),
        (false, true) => Ok(Some(Format::Json)),
        (false, false) => Ok(None),
    }
}

/// [`choose`] on the file system.
pub fn find(dir: &Path) -> Result<Option<Format>, FindError> {
    choose(dir, |n| dir.join(n).is_file())
}

/// Whether the folder has a manifest file at all (both counts: it is a mod's folder, and its reading says what is
/// wrong).
#[must_use]
pub fn has(dir: &Path) -> bool {
    NAMES.iter().any(|n| dir.join(n).is_file())
}

/// Why a manifest's text is not a manifest's value: the file, its line when known, and the parser's message.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SyntaxError {
    /// The format it was read as.
    pub format: Format,
    /// The line (from 1) where the parser stopped, when it said.
    pub line: Option<usize>,
    /// The parser's message.
    pub message: String,
}

impl fmt::Display for SyntaxError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self.line {
            Some(line) => write!(f, "{}:{line}: {}", self.format, self.message),
            None => write!(f, "{}: {}", self.format, self.message),
        }
    }
}

impl std::error::Error for SyntaxError {}

/// The manifest's JSON text: a `mod.json`'s as it is (its own reader checks it, limits and all), a `mod.toml`'s
/// read and written again as the JSON of the same value.
pub fn to_json(format: Format, text: &[u8]) -> Result<Cow<'_, [u8]>, SyntaxError> {
    match format {
        Format::Json => Ok(Cow::Borrowed(text)),
        Format::Toml => {
            let mut out = String::new();
            write_json(&toml::Value::Table(toml_table(text)?), &mut out).map_err(|message| SyntaxError {
                format,
                line: None,
                message,
            })?;
            Ok(Cow::Owned(out.into_bytes()))
        }
    }
}

/// The manifest's value, as JSON: what either file says.
pub fn to_value(format: Format, text: &[u8]) -> Result<serde_json::Value, SyntaxError> {
    match format {
        Format::Toml => toml_value(text),
        Format::Json => {
            let body = text.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(text);
            serde_json::from_slice(body).map_err(|e| SyntaxError {
                format,
                line: (e.line() > 0).then_some(e.line()),
                message: e.to_string(),
            })
        }
    }
}

fn toml_value(text: &[u8]) -> Result<serde_json::Value, SyntaxError> {
    json_of(toml::Value::Table(toml_table(text)?)).map_err(|m| SyntaxError {
        format: Format::Toml,
        line: None,
        message: m,
    })
}

/// TOML's value as JSON's text, each table's keys in the order written (what a reader that keeps a `mod.json`'s
/// order, the schema crate's, sees of a `mod.toml`).
fn write_json(v: &toml::Value, out: &mut String) -> Result<(), String> {
    let text = |s: &str| serde_json::Value::String(s.to_owned()).to_string();
    match v {
        toml::Value::String(s) => out.push_str(&text(s)),
        toml::Value::Integer(i) => out.push_str(&i.to_string()),
        toml::Value::Float(f) => {
            let n = serde_json::Number::from_f64(*f).ok_or_else(|| format!("{f} is not a number JSON has"))?;
            out.push_str(&n.to_string());
        }
        toml::Value::Boolean(b) => out.push_str(if *b { "true" } else { "false" }),
        toml::Value::Datetime(d) => out.push_str(&text(&d.to_string())),
        toml::Value::Array(a) => {
            out.push('[');
            for (i, x) in a.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                write_json(x, out)?;
            }
            out.push(']');
        }
        toml::Value::Table(t) => {
            out.push('{');
            for (i, (k, x)) in t.iter().enumerate() {
                if i > 0 {
                    out.push(',');
                }
                out.push_str(&text(k));
                out.push(':');
                write_json(x, out)?;
            }
            out.push('}');
        }
    }
    Ok(())
}

fn toml_table(text: &[u8]) -> Result<toml::Table, SyntaxError> {
    let bad = |line, message: String| SyntaxError { format: Format::Toml, line, message };
    let body = text.strip_prefix(b"\xEF\xBB\xBF").unwrap_or(text);
    let body = std::str::from_utf8(body).map_err(|e| {
        let line = body.get(..e.valid_up_to()).map_or(1, |b| b.iter().filter(|&&c| c == b'\n').count() + 1);
        bad(Some(line), "not UTF-8 text".to_owned())
    })?;
    let table: toml::Table = toml::from_str(body).map_err(|e| {
        let line = e.span().map(|s| body.get(..s.start).map_or(1, |b| b.matches('\n').count() + 1));
        bad(line, e.message().trim_end().to_owned())
    })?;
    Ok(table)
}

/// TOML's value as JSON's.
fn json_of(v: toml::Value) -> Result<serde_json::Value, String> {
    use serde_json::Value as J;
    Ok(match v {
        toml::Value::String(s) => J::String(s),
        toml::Value::Integer(i) => J::from(i),
        toml::Value::Float(f) => {
            J::Number(serde_json::Number::from_f64(f).ok_or_else(|| format!("{f} is not a number JSON has"))?)
        }
        toml::Value::Boolean(b) => J::Bool(b),
        toml::Value::Datetime(d) => J::String(d.to_string()),
        toml::Value::Array(a) => J::Array(a.into_iter().map(json_of).collect::<Result<_, _>>()?),
        toml::Value::Table(t) => {
            J::Object(t.into_iter().map(|(k, v)| Ok((k, json_of(v)?))).collect::<Result<_, String>>()?)
        }
    })
}

/// A folder's manifest file, read.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct File {
    /// Its path.
    pub path: PathBuf,
    /// Its format.
    pub format: Format,
    /// Its bytes as written.
    pub text: Vec<u8>,
}

impl File {
    /// Its JSON text ([`to_json`]), an error naming its path.
    pub fn json(&self) -> Result<Cow<'_, [u8]>, ReadError> {
        to_json(self.format, &self.text).map_err(|e| ReadError::Syntax { path: self.path.clone(), error: e })
    }

    /// Its value ([`to_value`]), an error naming its path.
    pub fn value(&self) -> Result<serde_json::Value, ReadError> {
        to_value(self.format, &self.text).map_err(|e| ReadError::Syntax { path: self.path.clone(), error: e })
    }
}

/// Why a folder's manifest cannot be read.
#[derive(Debug, thiserror::Error)]
pub enum ReadError {
    /// Both files are there.
    #[error(transparent)]
    Find(#[from] FindError),
    /// It cannot be read.
    #[error("{}: {source}", path.display())]
    Io {
        /// The file.
        path: PathBuf,
        /// Why.
        #[source]
        source: std::io::Error,
    },
    /// It is larger than the reader takes.
    #[error("{}: larger than {max} bytes", path.display())]
    TooLarge {
        /// The file.
        path: PathBuf,
        /// The most taken.
        max: usize,
    },
    /// It is not TOML (or JSON).
    #[error("{}{}: {}", path.display(), error.line.map(|l| format!(":{l}")).unwrap_or_default(), error.message)]
    Syntax {
        /// The file.
        path: PathBuf,
        /// What the parser said.
        error: SyntaxError,
    },
}

/// The manifest file of the folder `dir`, at most `max` bytes: `None` when it has none.
pub fn read(dir: &Path, max: usize) -> Result<Option<File>, ReadError> {
    let Some(format) = find(dir)? else { return Ok(None) };
    let path = dir.join(format.name());
    let file = std::fs::File::open(&path).map_err(|source| ReadError::Io { path: path.clone(), source })?;
    let mut text = Vec::new();
    let limit = u64::try_from(max).unwrap_or(u64::MAX).saturating_add(1);
    file.take(limit).read_to_end(&mut text).map_err(|source| ReadError::Io { path: path.clone(), source })?;
    if text.len() > max {
        return Err(ReadError::TooLarge { path, max });
    }
    Ok(Some(File { path, format, text }))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn scratch(name: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("mod-manifest-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    const TWIN_TOML: &str = r#"#:schema https://longshot.magicbean.dev/schemas/mod.schema.json
id = "me/twin"
name = "Twin"
version = "1.0.0"
api = "0.3"
runtime = "js"
entry = "src/main.ts"
permissions = ["state.read"]

[game]
builds = ["*"]

[[settings]]
id = "speed"
type = "float"
default = 1.5
min = 0
"#;
    const TWIN_JSON: &str = r#"{
  "$schema": "https://longshot.magicbean.dev/schemas/mod.schema.json",
  "id": "me/twin", "name": "Twin", "version": "1.0.0", "api": "0.3", "runtime": "js", "entry": "src/main.ts",
  "permissions": ["state.read"], "game": { "builds": ["*"] },
  "settings": [{ "id": "speed", "type": "float", "default": 1.5, "min": 0 }]
}"#;

    #[test]
    fn a_toml_manifest_is_the_value_of_its_json_twin() {
        let mut json = to_value(Format::Json, TWIN_JSON.as_bytes()).unwrap();
        json.as_object_mut().unwrap().remove("$schema");
        assert_eq!(to_value(Format::Toml, TWIN_TOML.as_bytes()).unwrap(), json);
        let again: serde_json::Value =
            serde_json::from_slice(&to_json(Format::Toml, TWIN_TOML.as_bytes()).unwrap()).unwrap();
        assert_eq!(again, json);
        assert!(matches!(to_json(Format::Json, b"{}").unwrap(), Cow::Borrowed(_)), "JSON as it is");
        // (the JSON text keeps the order written: a table's keys, not sorted)
        let text = to_json(Format::Toml, b"z = 1\na = { y = 2, b = 3 }\n").unwrap();
        assert_eq!(std::str::from_utf8(&text).unwrap(), r#"{"z":1,"a":{"y":2,"b":3}}"#);
    }

    #[test]
    fn both_files_are_refused_naming_both() {
        let d = scratch("both");
        std::fs::write(d.join(TOML), "id = \"a/b\"\n").unwrap();
        std::fs::write(d.join(JSON), "{}").unwrap();
        let e = read(&d, 1 << 20).unwrap_err().to_string();
        assert!(
            e.contains(&d.join(TOML).display().to_string()) && e.contains(&d.join(JSON).display().to_string()),
            "{e}"
        );
        assert!(has(&d));
        std::fs::remove_file(d.join(JSON)).unwrap();
        let f = read(&d, 1 << 20).unwrap().unwrap();
        assert_eq!((f.format, f.path), (Format::Toml, d.join(TOML)));
        std::fs::remove_file(d.join(TOML)).unwrap();
        assert!(read(&d, 1 << 20).unwrap().is_none() && !has(&d));
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn a_toml_syntax_error_names_mod_toml_and_its_line() {
        let e = to_value(Format::Toml, b"id = \"a/b\"\nname = \"x\"\nversion = = 1\n").unwrap_err();
        assert_eq!((e.format, e.line), (Format::Toml, Some(3)), "{e}");
        assert!(e.to_string().starts_with("mod.toml:3: "), "{e}");
        let d = scratch("syntax");
        std::fs::write(d.join(TOML), "a = 1\n[b\n").unwrap();
        let e = read(&d, 1 << 20).unwrap().unwrap().value().unwrap_err().to_string();
        assert!(e.starts_with(&format!("{}:2: ", d.join(TOML).display())), "{e}");
        let _ = std::fs::remove_dir_all(&d);
    }

    #[test]
    fn what_json_cannot_hold_is_refused_or_kept_as_text() {
        assert!(to_value(Format::Toml, b"x = nan\n").is_err());
        assert_eq!(to_value(Format::Toml, b"x = 1979-05-27\n").unwrap()["x"], "1979-05-27");
        assert_eq!(to_value(Format::Toml, b"\xEF\xBB\xBFx = 1\n").unwrap()["x"], 1);
    }

    #[test]
    fn a_too_large_manifest_is_refused() {
        let d = scratch("large");
        std::fs::write(d.join(JSON), "{}   ").unwrap();
        assert!(matches!(read(&d, 4), Err(ReadError::TooLarge { .. })));
        assert!(read(&d, 5).is_ok());
        let _ = std::fs::remove_dir_all(&d);
    }
}
