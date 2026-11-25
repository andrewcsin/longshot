//! Text speed and size, a system mod: how fast the letters of dialogue, Navi and signs appear, and how large they are
//! drawn (ported from `host/oot_text_step.c`, `host/oot_text_size.c` and Text speed's scale in `host/nn_vi.c`).
//!
//! Both work at one hook site, `text.letterStep`, where the game steps a text pane's letter animation
//! ([`hooks::letter_step`], this mod's own site: `sites.toml`):
//!
//! - **Text speed** multiplies the step's time: 2x, 4x, or a page at once (Instant, as the game's own skip on A).
//! - **Text size** scales the pane's text: each scaled field keeps the game's own value
//!   ([`hooks::PaneSizes`]), so Original gives it back.
//!
//! The settings are read on the game's threads through published values; the handler is the journal's, so turning
//! the mod off takes it off the site and the game steps its text as shipped.

pub mod hooks;
pub mod settings;

use std::sync::LazyLock;

use api::manifest::native;
use std::sync::{Arc, Mutex, PoisonError};

use api::mods::{Manifest, Mod, ModCx, ModError};
use api::settings::Published;
use guest::GuestCtx;
use hooks::{PaneSizes, TextSize, letter_step};

/// The mod's id.
pub const ID: &str = "system/text";
/// The site it handles.
pub const LETTER_STEP: &str = "text.letterStep";

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json")).expect("game/mods/text/mod.json is a built-in mod's manifest").manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

/// One step of a text pane's letters (`hos_text_letter_step`): Text speed's and Text size's rows as they are now,
/// and the panes' kept sizes, behind their lock (the steps run on the game's threads, one pane at a time).
pub fn step(g: &mut GuestCtx<'_>, speed: i64, size: i64, panes: &Mutex<PaneSizes>) {
    let size = TextSize::from_choice(settings::choice(size));
    let mut panes = panes.lock().unwrap_or_else(PoisonError::into_inner);
    letter_step(g, settings::speed_scale(speed), size, &mut panes);
}

/// The Text speed and size mod.
pub struct TextMod {
    manifest: Manifest,
}

impl TextMod {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest() }
    }
}

impl Default for TextMod {
    fn default() -> Self {
        Self::new()
    }
}

impl Mod for TextMod {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        let speed: Arc<Published<i64>> = cx.settings().published(settings::TEXT_SPEED)?;
        let size: Arc<Published<i64>> = cx.settings().published(settings::TEXT_SIZE)?;
        let panes = Arc::new(Mutex::new(PaneSizes::new()));
        // (recorded before the handler, so undone after it: the panes still scaled get the game's values back)
        let kept = Arc::clone(&panes);
        cx.journal().live(api::journal::Live {
            what: "the text panes' sizes".into(),
            undo: Box::new(move |_, _| kept.lock().unwrap_or_else(std::sync::PoisonError::into_inner).restore()),
        });
        let _on = cx.api.site_handler(
            LETTER_STEP,
            0,
            Arc::new(move |site: &mut game_sites::SiteCx<'_, '_>| {
                step(site.guest(), speed.get(), size.get(), &panes);
                // (an after site: the answer is not read; the rest of the chain runs as it would without the mod)
                site.next()
            }),
        )?;
        Ok(())
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(TextMod::new())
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
    fn speed_scales_the_steps_time_only_with_letters() {
        host_sys::fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        g.set_vreg_f32(0, 0.5);
        let panes = Mutex::new(PaneSizes::new());
        step(&mut g, 2, 0, &panes);
        assert!((g.vreg_f32(0) - 0.5).abs() < f32::EPSILON, "no letters: the game returns");
        g.set_w(9, 12);
        step(&mut g, 2, 0, &panes);
        assert!((g.vreg_f32(0) - 2.0).abs() < f32::EPSILON, "4x");
        step(&mut g, 0, 0, &panes);
        assert!((g.vreg_f32(0) - 2.0).abs() < f32::EPSILON, "Normal: the game's time");
    }

    #[test]
    fn a_choice_out_of_range_is_the_games() {
        host_sys::fake::reset();
        let mut raw = guest::Ctx::zeroed();
        let mut g = GuestCtx::new(&mut raw);
        g.set_w(9, 1);
        g.set_vreg_f32(0, 0.25);
        let panes = Mutex::new(PaneSizes::new());
        step(&mut g, -4, i64::MAX, &panes);
        assert!((g.vreg_f32(0) - 0.25).abs() < f32::EPSILON);
    }
}

#[cfg(test)]
mod manifest_tests {
    use super::*;

    #[test]
    fn its_mod_json_parses_and_its_keys_are_the_codes() {
        let n = native::parse(include_str!("../mod.json")).unwrap();
        assert_eq!(n.rust, env!("CARGO_PKG_NAME"));
        assert_eq!(n.manifest.id, ID);
        let keys: [&str; 2] = [settings::TEXT_SPEED, settings::TEXT_SIZE];
        assert_eq!(native::keys(&n.manifest), keys);
    }
}
