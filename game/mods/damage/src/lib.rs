//! Damage taken, a system mod: how much health Link loses from a hit (ported from `host/oot_damage.c` and the
//! `player.lifeHit` and `player.lifeWrite` callbacks of `host/oot_sites.c`).
//!
//! Life is in quarter hearts. Normal keeps the game's result; Half rounds the damage up, so a one-quarter hit still
//! hurts; Double and Quadruple multiply it. Healing is never scaled. The Debug tab's heart protection
//! (`oot::debug::hearts_protected`) takes priority: Link keeps his life ([`oot::sysmods::damage::scaled_life`]).
//!
//! Two sites write Link's life: `player.lifeHit` hands over the whole hit, as the mods' damage rules made it
//! (`oot::rules::hit`: the rules first, then this scale, then heart protection), and `player.lifeWrite` the life the
//! write leaves. Only Link's own life field is changed ([`oot::sysmods::damage::is_player`]).
//!
//! The setting is read on the game's threads through a published value; the handlers are the journal's, so turning
//! the mod off takes them off both sites and Link takes the game's own damage.

pub mod settings;

use std::borrow::Cow;
use std::sync::Arc;

use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::settings::Published;
use guest::GuestCtx;
use oot::sysmods::damage::{life_hit, life_written};

/// The mod's id.
pub const ID: &str = "system/damage";
/// The mod that owns the Debug tools row.
pub const DEBUG_TOOLS_MOD: &str = "system/cheats";
/// The Debug tools row's key.
pub const DEBUG_TOOLS: &str = "debug_tools";

/// The row's value as the handlers read it: Normal (1) while the Debug tools are off.
struct Gated {
    row: Arc<Published<i64>>,
    tools: Option<Arc<Published<bool>>>,
}

impl Gated {
    fn get(&self) -> i64 {
        if self.tools.as_ref().is_some_and(|t| t.get()) { self.row.get() } else { settings::NORMAL }
    }
}
/// The site of a hit: the life write with the whole hit in hand.
pub const LIFE_HIT: &str = "player.lifeHit";
/// The site of the other life write.
pub const LIFE_WRITE: &str = "player.lifeWrite";

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Damage taken"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&["hooks.unsafe"]),
        sites: Cow::Borrowed(&[LIFE_HIT, LIFE_WRITE]),
        settings: Cow::Owned(settings::settings()),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

/// `player.lifeHit` (`hos_site_life_hit`): the row's value as it is now.
pub fn on_life_hit(g: &mut GuestCtx<'_>, row: i64) {
    life_hit(g, settings::scale(row), oot::debug::hearts_protected());
}

/// `player.lifeWrite` (`hos_site_life_write`): the row's value as it is now.
pub fn on_life_write(g: &mut GuestCtx<'_>, row: i64) {
    life_written(g, settings::scale(row), oot::debug::hearts_protected());
}

/// The Damage taken mod.
pub struct DamageMod {
    manifest: Manifest,
}

impl DamageMod {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest() }
    }
}

impl Default for DamageMod {
    fn default() -> Self {
        Self::new()
    }
}

impl Mod for DamageMod {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        let row: Arc<Published<i64>> = cx.settings().published(settings::DAMAGE_TAKEN)?;
        // (Damage taken works while the Debug tools are on, as the C had it: Normal otherwise, or when the Cheats mod,
        // which owns that row, is not there)
        let tools: Option<Arc<Published<bool>>> = cx.settings().published_of(DEBUG_TOOLS_MOD, DEBUG_TOOLS).ok();
        let row = Arc::new(Gated { row, tools });
        let hit_row = Arc::clone(&row);
        let _on = cx.api.site_handler(
            LIFE_HIT,
            0,
            Arc::new(move |site: &mut game_sites::SiteCx<'_, '_>| {
                on_life_hit(site.guest(), hit_row.get());
                // (the site's answer is not read: the rest of the chain runs on the life as changed here)
                site.next()
            }),
        )?;
        // (if this one fails, the journal still takes the first off at the stop)
        let _on = cx.api.site_handler(
            LIFE_WRITE,
            0,
            Arc::new(move |site: &mut game_sites::SiteCx<'_, '_>| {
                on_life_write(site.guest(), row.get());
                site.next()
            }),
        )?;
        Ok(())
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(DamageMod::new())
}

// (the list holds `api::mods::ModCtor`s)
const _: api::mods::ModCtor = ctor;

#[cfg(test)]
mod tests {
    use super::*;
    use game_sites::SiteId;

    #[test]
    fn its_sites_are_the_games_and_no_outcome_sites() {
        let m = manifest();
        assert_eq!(m.id, ID);
        assert_eq!(m.sites.len(), 2);
        for s in m.sites.iter() {
            let site = SiteId::by_name(s).expect("in game/sites.def");
            assert!(!site.is_outcome(), "{s} takes handlers");
        }
        assert!(m.permissions.contains(&"hooks.unsafe"));
    }

    #[test]
    fn another_actors_life_is_left_alone() {
        host_sys::fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        // (x19 no actor the game has: not Link)
        g.set_x(19, 0x9000_0000);
        g.set_w(11, 12);
        g.set_w(12, 8);
        g.set_w(9, 4);
        on_life_hit(&mut g, 3);
        assert_eq!(g.w(12), 8);
        on_life_write(&mut g, 0);
        assert_eq!(g.w(12), 8);
    }
}
