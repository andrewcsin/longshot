//! Text speed and size, a system mod: how fast the letters of dialogue, Navi and signs appear, and how large they are
//! drawn (first written in C, as `game/oot_text_step.c` and `game/oot_text_size.c`).
//!
//! Both work at one hook site, `text.letterStep`, where the game steps a text pane's letter animation
//! ([`hooks::letter_step`], this mod's own site: `sites.toml`):
//!
//! - **Text speed** multiplies the step's time: 2x, 4x, or a page at once (Instant, as the game's own skip on A).
//! - **Text size** scales the pane's text: each scaled field keeps the game's own value
//!   ([`hooks::PaneSizes`]), so Original gives it back.
//!
//! Everything of the feature is in this folder, and nothing outside it names the site: the site's row (`sites.toml`:
//! its definition, its slot made from it, and where it is in each supported game build), its handler ([`hooks`]), put
//! on the site by its name at the start, and the game's registers and fields it reads ([`layout`]). The settings are read on the game's threads through published values; the handler is the journal's,
//! so turning the mod off takes it off the site and the game steps its text as shipped.

pub mod hooks;
pub mod layout;
pub mod settings;

use std::sync::{Arc, Mutex, PoisonError};

use api::mods::{Mod, ModCx, ModError};
use api::settings::Published;
use guest::GuestCtx;
use hooks::{PaneSizes, TextSize, letter_step};

/// The mod's id.
pub const ID: &str = "system/text";
/// The site it handles.
pub const LETTER_STEP: &str = "text.letterStep";

/// One step of a text pane's letters: Text speed's and Text size's rows as they are now,
/// and the panes' kept sizes, behind their lock (the steps run on the game's threads, one pane at a time).
pub fn step(g: &mut GuestCtx<'_>, speed: i64, size: i64, panes: &Mutex<PaneSizes>) {
    let size = TextSize::from_choice(settings::choice(size));
    let mut panes = panes.lock().unwrap_or_else(PoisonError::into_inner);
    letter_step(g, settings::speed_scale(speed), size, &mut panes);
}

/// The Text speed and size mod.
pub struct TextMod;

impl Mod for TextMod {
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

api::native_mod!(TextMod, keys: [settings::TEXT_SPEED, settings::TEXT_SIZE]);

#[cfg(test)]
mod tests {
    use super::*;
    use game_sites::SiteId;

    #[test]
    fn its_site_is_the_games_and_no_outcome_site() {
        let m = manifest();
        assert_eq!(m.id, ID);
        for s in m.sites.iter() {
            let site = SiteId::by_name(s).expect("a site of game-sites, its slot made from sites.toml");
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
