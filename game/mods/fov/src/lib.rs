//! Field of view, a system mod: the gameplay camera's vertical angle as a percentage of the game's own (ported from
//! `host/oot_fov.c` and the `camera.lens` callback of `host/oot_sites.c`).
//!
//! At the hook site `camera.lens`, after the camera update loads its vertical angle and before the game builds its
//! projection, the angle of camera zero's gameplay view becomes the game's times the percentage, kept within 5 to 140
//! degrees ([`oot::sysmods::fov::lens`]). Event cameras keep their authored angle; portraits, reflections and the UI
//! are left alone. The camera's own angle is never written, so 100% gives the game's back at the next update.
//!
//! The same site tells a script mod's camera the angle (`oot::camera::fov_hook`, through `lens`), and puts an
//! override's angle in its place: while this mod runs, that works at any percentage.
//!
//! `camera.lens` is the core's site, not this mod's (it has no `sites.toml`): the core's engine callback there serves
//! the camera API whether this mod runs or not, so this mod's handler only hands its row down the chain
//! (`oot::sysmods::fov::with_row`) and the core's callback scales by it.
//!
//! The setting is read on the game's threads through a published value; the handler is the journal's, so turning the
//! mod off takes it off the site and the camera keeps the game's angle.

pub mod settings;

use std::sync::{Arc, LazyLock};

use api::manifest::native;
use api::mods::{Manifest, Mod, ModCx, ModError};
use api::settings::Published;
use guest::GuestCtx;

/// The mod's id.
pub const ID: &str = "system/fov";
/// The site it handles.
pub const LENS: &str = "camera.lens";

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json")).expect("game/mods/fov/mod.json is a built-in mod's manifest").manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

/// The lens of one camera update (`hos_oot_fov`): the Field of view row's value as it is now.
pub fn lens(g: &mut GuestCtx<'_>, row: i64) {
    oot::sysmods::fov::lens(g, settings::percent(row));
}

/// The Field of view mod.
pub struct FovMod {
    manifest: Manifest,
}

impl FovMod {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest() }
    }
}

impl Default for FovMod {
    fn default() -> Self {
        Self::new()
    }
}

impl Mod for FovMod {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        let row: Arc<Published<i64>> = cx.settings().published(settings::FIELD_OF_VIEW)?;
        let _on = cx.api.site_handler(
            LENS,
            0,
            Arc::new(move |site: &mut game_sites::SiteCx<'_, '_>| {
                // (the core's callback, last in the chain, scales by the row once and tells a mod's camera; the
                // handlers after this one run too)
                oot::sysmods::fov::with_row(settings::percent(row.get()), || site.next())
            }),
        )?;
        Ok(())
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(FovMod::new())
}

// (the list holds `api::mods::ModCtor`s)
const _: api::mods::ModCtor = ctor;

#[cfg(test)]
mod tests {
    use super::*;
    use game_sites::SiteId;

    #[test]
    fn its_site_is_the_games_and_no_outcome_site() {
        let m = manifest();
        assert_eq!(m.id, ID);
        for s in m.sites.iter() {
            let site = SiteId::by_name(s).expect("in game/sites.def");
            assert!(!site.is_outcome(), "{s} takes handlers");
        }
        assert!(m.permissions.contains(&"hooks.unsafe"));
    }

    #[test]
    fn its_mod_json_parses_and_its_keys_are_the_codes() {
        let n = native::parse(include_str!("../mod.json")).unwrap();
        assert_eq!(n.rust, env!("CARGO_PKG_NAME"));
        assert_eq!(n.manifest.id, ID);
        assert_eq!(n.manifest.sites.as_ref(), [LENS]);
        assert_eq!(native::keys(&n.manifest), [settings::FIELD_OF_VIEW]);
    }

    #[test]
    fn no_camera_keeps_the_games_angle() {
        host_sys::fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        g.set_vreg_f32(0, 1.0);
        lens(&mut g, 150);
        assert!((g.vreg_f32(0) - 1.0).abs() < f32::EPSILON, "x19 is no camera");
        g.set_x(19, 0x9000_0000);
        lens(&mut g, 150);
        assert!((g.vreg_f32(0) - 1.0).abs() < f32::EPSILON, "a camera with no gameplay view");
    }
}
