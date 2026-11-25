//! Native mods: the [`Mod`] trait a system mod written in Rust implements, and the [`ModCx`] it is given.
//!
//! A native mod is registered at compile time (one list in `longshot-game`) and uses the API exactly as a script mod
//! does: every call goes through the same typed service methods, checked against the permissions its manifest
//! declares. What it changes is recorded in the undo journal, so turning it off undoes it.

use std::borrow::Cow;

#[cfg(feature = "runtime")]
use game_sites::MainThread;

#[cfg(feature = "runtime")]
use crate::call::ModId;
use crate::settings::decl::SettingDecl;

/// How a system mod starts.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Enabled {
    /// On unless the player switched it off; loads with no mod of the player's too.
    Always,
    /// On unless switched off, but only loads when the player has a mod of their own on.
    WithMods,
}

/// A native mod's manifest: what `mod.json` says for a script mod.
#[derive(Debug, Clone, PartialEq)]
pub struct Manifest {
    /// Its id: `"system/<name>"`.
    pub id: Cow<'static, str>,
    /// Its name as the Mods tab shows it.
    pub name: Cow<'static, str>,
    /// Its version, `major.minor.patch`.
    pub version: Cow<'static, str>,
    /// The permissions it needs, by their schema names (`"state.read"`, `"hooks.unsafe"`): checked when it is
    /// registered, and granted to it as a system mod.
    pub permissions: Cow<'static, [&'static str]>,
    /// The game's sites its handlers use (`hooks.unsafe`), by name.
    pub sites: Cow<'static, [&'static str]>,
    /// Its settings.
    pub settings: Cow<'static, [SettingDecl]>,
    /// How it starts.
    pub enabled: Enabled,
    /// The player cannot switch it off.
    pub required: bool,
    /// The options-file key that was its switch before it was a mod (`"discord_status"`), kept so a player's
    /// choice carries over.
    pub legacy_switch: Option<Cow<'static, str>>,
}

/// Why a native mod did not start.
#[cfg(feature = "runtime")]
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
pub enum ModError {
    /// An API call it made at start failed.
    #[error(transparent)]
    Api(#[from] crate::error::ApiError),
    /// It refused to start, for its own reason.
    #[error("{0}")]
    Refused(String),
}

/// What a native mod is given each time it is called: the main thread's token, its id, and the API.
#[cfg(feature = "runtime")]
pub struct ModCx<'a> {
    /// Proof that it runs on the main thread, at the acquire phase.
    pub main: &'a MainThread,
    /// Its id.
    pub id: &'a ModId,
    /// The API, as this mod sees it (its grants, its journal).
    pub api: crate::services::ModApi<'a>,
}

#[cfg(feature = "runtime")]
impl ModCx<'_> {
    /// Its settings.
    pub fn settings(&mut self) -> crate::services::ModSettings<'_> {
        self.api.settings()
    }

    /// Its own data in a scope (`storage`).
    pub fn storage(
        &mut self,
        scope: crate::storage::Scope,
    ) -> crate::error::ApiResult<crate::services::ModStorage<'_>> {
        self.api.storage(scope)
    }

    /// The claims it takes and gives back.
    pub fn claims(&mut self) -> crate::services::ModClaims<'_> {
        self.api.claims()
    }

    /// Its entries in the undo journal.
    pub fn journal(&mut self) -> crate::services::ModJournal<'_> {
        self.api.journal()
    }
}

/// A system mod written in Rust.
#[cfg(feature = "runtime")]
pub trait Mod: Send + 'static {
    /// Its manifest.
    fn manifest(&self) -> &Manifest;
    /// Called once when it starts, on the main thread, with its permissions granted.
    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError>;
    /// Called at each acquire phase while it runs.
    fn frame(&mut self, _cx: &mut ModCx<'_>) {}
    /// One of its settings changed (the player, the mod itself, a save).
    fn setting_changed(&mut self, _cx: &mut ModCx<'_>, _key: &str) {}
    /// Called once before it stops. What it registered is undone by the journal afterwards, whatever it does here.
    fn stop(&mut self, _cx: &mut ModCx<'_>) {}
}

/// A native mod's constructor, as the compile-time list holds it.
#[cfg(feature = "runtime")]
pub type ModCtor = fn() -> Box<dyn Mod>;
