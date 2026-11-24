//! `longshot mod <command>`: the game binary's mod tool, mod-tools' JavaScript run in QuickJS-ng (game/DESIGN.md "Node
//! is optional for mods").
//!
//! [`run`] loads `lib/game-cli.js` of the SDK the game folder ships (`<game>/sdk/tools/`, or `LONGSHOT_SDK`:
//! [`paths::entry_path`]) and runs its `main(argv)` to its end, with:
//!
//! - a module loader for files (TypeScript compiled as it loads, with the game's own compiler: [`crate::ts`]), `node:*`
//!   and `longshot:*` (`state`);
//! - `longshot:native` (`natives`): the system calls under the `node:*` subset `shim.js` makes (files, the process,
//!   processes, the control bridge's socket, deflate, SHA-256);
//! - `longshot:host` (`host`): the game's own parts (its version and folder, its TypeScript compiler, the manifest
//!   reader, the formatter, the data readers [`ToolHost`] gives) and realms, which mod-tools' `lib/vm.js` makes into
//!   the subset of `node:vm` the fake game uses, so `longshot mod test` runs a mod's tests in QuickJS, the mod in a
//!   realm of its own;
//! - a loop for promise jobs and the shim's timers.
//!
//! The two native modules are also `globalThis.__longshotNatives` (`{ native, host }`), which mod-tools'
//! `lib/host-game.js` reads instead of importing them, so Node loads that file too. Everything runs on a thread of its
//! own with a stack the interpreter's limit fits in, and a JavaScript exception or a refusal of a native is a JavaScript
//! error: nothing panics across the FFI.
//!
//! The file natives do the one operation their name says on the path they are given, as Node's do, inside the folders
//! the command needs ([`fence`]): `lib/game-cli.js` confines each command once, before any of the mod's code runs, to
//! the mod's folder and those the command names on purpose (`new`'s target, `data --out`'s file, `dev`'s copy in the
//! game's `mods/`, the game folder it reads), with the SDK's own files (read only) and the run's scratch folder in the
//! system's temp folder; a path outside them, or one that reaches outside through `..` or a link, is refused with
//! `ERR_ACCESS_DENIED`. The processes a command starts (tsc, zstd, the game) are not confined.

pub mod fence;
mod host;
mod natives;
pub mod paths;
mod state;
mod sys;

use std::path::{Path, PathBuf};
use std::sync::Arc;

pub use state::run_entry;

/// What a mod's `mod.json` is, as the game reads it: its id and how many permissions it asks for.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ManifestSummary {
    /// The mod's id (`owner/name`).
    pub id: String,
    /// How many permissions it lists.
    pub permissions: usize,
}

/// Why the game refuses a `mod.json`: the top-level field at fault (`""` the file) and what is wrong.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ManifestRefusal {
    /// The field, `""` for the file itself.
    pub field: String,
    /// What is wrong.
    pub why: String,
}

/// The game's own parts the tool reaches through `longshot:host`, which `longshot-game` gives (the crates that own
/// them sit above this one). A reader the build does not have says so as its error, which the command prints.
pub trait ToolHost: Send + Sync {
    /// The game's version (`"<release> (source <fingerprint>)"`).
    fn version(&self) -> String;
    /// `longshot mod format <dir> [--check]` (the crate `mod-format`): its exit code, its lines printed.
    fn format(&self, dir: &Path, check: bool) -> i32;
    /// A `mod.json`'s text read as the game reads it.
    fn manifest(&self, text: &[u8]) -> Result<ManifestSummary, ManifestRefusal>;
    /// A BYML document (the bytes of a decompressed file) as JSON text, by `read.row`'s rules.
    fn byml(&self, bytes: &[u8]) -> Result<String, String>;
    /// A SARC archive's named members, in its order.
    fn sarc(&self, bytes: &[u8]) -> Result<Vec<(String, Vec<u8>)>, String>;
    /// A message file's labelled texts as `read.text` gives them (plain UTF-8), in its order.
    fn msbt(&self, bytes: &[u8]) -> Result<Vec<(String, String)>, String>;
    /// A sound archive's (BARS) assets' names, in its order.
    fn bars(&self, bytes: &[u8]) -> Result<Vec<String>, String>;
    /// The text archive's code of a language as `read.text` takes it (`"USen"`, `"en"`, `"fr-CA"`), `None` for none.
    fn archive_code(&self, language: &str) -> Option<String>;
    /// zstd frames decompressed (with a dictionary when given): the content, or why not.
    fn zstd(&self, bytes: &[u8], dictionary: Option<&[u8]>) -> Result<Vec<u8>, String>;
}

/// How [`run`] ends when it cannot run the tools at all.
#[derive(Debug, thiserror::Error, PartialEq, Eq)]
pub enum ToolError {
    /// The SDK's entry is not there.
    #[error(
        "this game has no SDK ({0} is missing): build it again with a Longshot that ships sdk/ (or set LONGSHOT_SDK)"
    )]
    NoSdk(String),
    /// The interpreter could not be made.
    #[error("out of memory: the interpreter could not be made")]
    NoMemory,
    /// The tool's thread could not be started, or ended without an exit code.
    #[error("the tool's thread failed: {0}")]
    Thread(String),
}

impl ToolError {
    /// The error's stable code.
    #[must_use]
    pub fn code(&self) -> &'static str {
        match self {
            ToolError::NoSdk(_) => "modtool.no_sdk",
            ToolError::NoMemory => "modtool.no_memory",
            ToolError::Thread(_) => "modtool.thread",
        }
    }

    /// The exit code the command ends with: 2 for a game without its SDK (as the C said), 1 else.
    #[must_use]
    pub fn exit_code(&self) -> i32 {
        match self {
            ToolError::NoSdk(_) => 2,
            _ => 1,
        }
    }
}

/// The stack of the tool's thread, and the interpreter's limit inside it (room left for the natives' own frames).
const THREAD_STACK: usize = 64 << 20;
const JS_STACK: usize = 48 << 20;
/// The interpreter's heap at most: the tools and a test run's realms together.
const HEAP_LIMIT: usize = 8 << 30;

/// The exe's path, `None` when the system does not say.
#[must_use]
pub fn exe_path() -> Option<PathBuf> {
    let exe = std::env::current_exe().ok()?;
    Some(exe.canonicalize().unwrap_or(exe))
}

/// The game's folder (the exe's, or its parent's when the exe is in `bin/` beside `image.bin`), `None` when unknown.
#[must_use]
pub fn game_dir() -> Option<PathBuf> {
    exe_path().map(|e| paths::game_dir_of(&e))
}

/// The SDK's entry this game runs (`LONGSHOT_SDK`, else the game folder's `sdk/`), and whether it is there.
#[must_use]
pub fn sdk_entry() -> (PathBuf, bool) {
    let sdk = std::env::var("LONGSHOT_SDK").ok();
    let entry = paths::entry_path(&game_dir().unwrap_or_default(), sdk.as_deref());
    let there = entry.is_file();
    (entry, there)
}

/// `longshot mod <args...>`: `argv` is the exe's whole command line (`[exe, "mod", command, ...]`); game-cli.js's
/// `main` gets what follows `mod`. Its exit code, or why it could not run.
pub fn run(host: Arc<dyn ToolHost>, argv: Vec<String>) -> Result<i32, ToolError> {
    let (entry, there) = sdk_entry();
    if !there {
        return Err(ToolError::NoSdk(entry.display().to_string()));
    }
    run_on_thread(host, entry, argv, 2)
}

/// [`run_entry`] on a thread of its own, with [`THREAD_STACK`] of stack: `first` is where `main`'s arguments begin in
/// `argv`.
pub fn run_on_thread(
    host: Arc<dyn ToolHost>,
    entry: PathBuf,
    argv: Vec<String>,
    first: usize,
) -> Result<i32, ToolError> {
    let thread = std::thread::Builder::new()
        .name("longshot mod".into())
        .stack_size(THREAD_STACK)
        .spawn(move || run_entry(host, &entry, argv, first, JS_STACK, HEAP_LIMIT))
        .map_err(|e| ToolError::Thread(e.to_string()))?;
    match thread.join() {
        Ok(r) => r,
        Err(_) => Err(ToolError::Thread("it panicked".into())),
    }
}

#[cfg(test)]
mod tests;
