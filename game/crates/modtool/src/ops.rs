//! The mod operations, defined once: what the game asks the builder over its channel (`modhook::serve`) and what the
//! CLI's commands do (`Longshot.exe mod <command> --output json` answers with the same result types).
//!
//! The builder's channel (#2286) carries JSON lines: the game sends `{"id": N, "op": "...", "args": {...}}`, the
//! builder answers `{"id": N, "ok": true, "result": ...}` or `{"id": N, "ok": false, "code": "...", "text": "..."}`
//! and sends events `{"event": "...", ...}`. The builder answers `hello`, `profile`, `restart_to_apply` and `cancel`
//! itself; the ops here are the rest ([`Op`]). The game is untrusted on the channel ([`Caller::Game`]):
//!
//! - it installs, updates and removes only from the configured sources, by id, version and content hash: it never
//!   adds a source or names a URL;
//! - it asks for trust ([`Op::RequestTrust`]), the builder's own window asks the player, and the answer is the
//!   player's: the game never decides, and [`Op::SetMods`] never changes a mod's `granted` list or the trust file;
//! - every write is made under the profile's edit lock.

use serde::{Deserialize, Serialize};

/// Who asks: the player (at a terminal, or through the launcher) or the game over its channel.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Caller {
    /// The player's own: `Longshot.exe mod ...`, and the launcher over `mod serve`. May add and remove sources and
    /// name a URL.
    Cli,
    /// The game over the builder's channel: only what the module doc allows.
    Game,
}

/// One operation and its arguments (`{"op": "...", "args": {...}}`).
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(tag = "op", content = "args", rename_all = "snake_case", deny_unknown_fields)]
pub enum Op {
    /// The profile's mods: which are on, and their order. Every other key of each entry is kept as it is; `granted`
    /// and trust are never changed here.
    SetMods(SetMods),
    /// The configured sources and what each holds (`refresh`: fetched again first).
    Sources(SourcesArgs),
    /// The mods the sources offer, matching a query.
    Search(SearchArgs),
    /// A mod from a source into the store and the profile.
    Install(Pick),
    /// A mod already installed to another release of its source.
    Update(Pick),
    /// A mod out of the profile (the store keeps its files while another profile uses them).
    Remove(RemoveArgs),
    /// Ask the player, in the builder's own window, to trust a mod's code (its content hash and permissions).
    RequestTrust(TrustArgs),
    /// The load order of a set of mods and what keeps any of them from loading, by the game loader's own rules.
    Resolve(ResolveArgs),
}

/// `set_mods`' arguments.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SetMods {
    /// The profile's mods in their new order, each `{id, on}` (other keys are refused: they are not the game's to
    /// set).
    pub mods: Vec<ModOn>,
}

/// One mod's place and switch.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ModOn {
    /// The mod's id.
    pub id: String,
    /// Whether it loads.
    pub on: bool,
}

/// `sources`' arguments.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SourcesArgs {
    /// Fetch each source again first.
    #[serde(default)]
    pub refresh: bool,
}

/// `search`'s arguments.
#[derive(Debug, Clone, Default, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct SearchArgs {
    /// Words the mod's id, name or summary holds (empty: every mod).
    #[serde(default)]
    pub query: String,
    /// Only this source (its URL, as `sources` lists it).
    #[serde(default)]
    pub source: Option<String>,
}

/// A release picked from a configured source: what `install` and `update` take.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Pick {
    /// The mod's id.
    pub id: String,
    /// The source, as `sources` lists it (the CLI may leave it out: the first source by the player's order that has
    /// the mod).
    #[serde(default)]
    pub source: Option<String>,
    /// The release's version (the CLI may leave it out: the newest).
    #[serde(default)]
    pub version: Option<String>,
    /// The release's content hash, as the source lists it (required from the game).
    #[serde(default)]
    pub sha256: Option<String>,
}

/// `remove`'s arguments.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct RemoveArgs {
    /// The mod's id.
    pub id: String,
}

/// `request_trust`'s arguments.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TrustArgs {
    /// The mod's id (installed in the profile).
    pub id: String,
}

/// `resolve`'s arguments.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ResolveArgs {
    /// The mods to load, in the list's order, each on.
    pub mods: Vec<ResolveMod>,
}

/// One mod of a set to resolve.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct ResolveMod {
    /// The mod's id.
    pub id: String,
    /// A pinned version (none: the newest there).
    #[serde(default)]
    pub version: Option<String>,
}

/// What an operation failed with: `{"ok": false, "code": ..., "text": ...}`.
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize, thiserror::Error)]
#[error("{text}")]
pub struct OpError {
    /// A short code a program reads (`refused`, `not_found`, `hash_mismatch`, `cancelled`, `failed`...).
    pub code: String,
    /// What a person reads.
    pub text: String,
}

impl OpError {
    /// An error with `code`.
    pub fn new(code: &str, text: impl Into<String>) -> Self {
        Self { code: code.into(), text: text.into() }
    }

    /// A request the caller may not make (the game naming a URL, a source not configured...).
    pub fn refused(text: impl Into<String>) -> Self {
        Self::new("refused", text)
    }
}

/// An event an operation sends while it runs, with its request's id.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "event", rename_all = "snake_case")]
pub enum Event {
    /// How far it is (`done` of `total` bytes or steps, `total` 0 when not known).
    Progress {
        /// The request's id.
        id: u64,
        /// What it is doing.
        text: String,
        /// Done so far.
        done: u64,
        /// Of.
        total: u64,
    },
    /// It finished (its answer follows).
    Done {
        /// The request's id.
        id: u64,
    },
    /// The profile's files changed (mods installed, removed, switched or trusted).
    ProfileChanged {
        /// Whether code mods changed, so the game offers Restart to apply.
        code_changed: bool,
    },
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ops_read_as_the_channel_sends_them() {
        let op: Op = serde_json::from_str(
            r#"{"op":"install","args":{"id":"a.b","source":"s","version":"1.0.0","sha256":"00"}}"#,
        )
        .unwrap();
        assert!(matches!(op, Op::Install(Pick { ref id, .. }) if id == "a.b"));
        let op: Op = serde_json::from_str(r#"{"op":"sources","args":{}}"#).unwrap();
        assert_eq!(op, Op::Sources(SourcesArgs::default()));
        assert!(
            serde_json::from_str::<Op>(r#"{"op":"set_mods","args":{"mods":[{"id":"a","on":true,"granted":[]}]}}"#)
                .is_err()
        );
        assert!(serde_json::from_str::<Op>(r#"{"op":"net","args":{}}"#).is_err());
        let e = serde_json::to_value(Event::Progress { id: 3, text: "x".into(), done: 1, total: 2 }).unwrap();
        assert_eq!(e["event"], "progress");
    }
}
