//! The knobs: the published values the system mods' outcome sites read.
//!
//! An outcome site (`HOS_SITE_OUTCOME` in `game/sites.def`: a branch, allow, jump, replace or can-return site on a
//! worker thread) takes no handler at run time: its engine callback alone answers, installed by the core at start. A
//! system mod on such a site never owns it; it sets a knob here through the API, and the engine callback reads it at
//! each hit. Turning the mod off is the knob set back to its default, which is always the game as shipped.
//!
//! Each knob is one atomic: the API sets it (any thread), the site reads it with one load.
//!
//! The system mods' sites in `game/sites.def`, against the outcome list: `text.letterStep`, `menu.buttonWait`,
//! `menu.buttonWaitNoDecideAnim`, `player.lifeHit`, `player.lifeWrite`, `camera.lens`, `shadow.cascadeSize`,
//! `shadow.fitBasis`, `shadow.fitBox`, `sprint.link`, `sprint.stance`, every `wide.*` and `ui.*` are not outcome
//! sites (each mod handles its own through the API); `options.voiceWritten` is, so it has the one knob below.

use std::sync::atomic::{AtomicBool, Ordering};

/// A published switch an outcome site's engine callback reads.
#[derive(Debug)]
pub struct Knob {
    name: &'static str,
    site: &'static str,
    default: bool,
    on: AtomicBool,
}

impl Knob {
    /// A knob named `name`, read at the site `site`, at `default` (the game as shipped) until set.
    #[must_use]
    pub const fn new(name: &'static str, site: &'static str, default: bool) -> Self {
        Self { name, site, default, on: AtomicBool::new(default) }
    }

    /// Its name, as the API knows it.
    #[must_use]
    pub const fn name(&self) -> &'static str {
        self.name
    }

    /// The site whose engine callback reads it.
    #[must_use]
    pub const fn site(&self) -> &'static str {
        self.site
    }

    /// Its value when nothing set it: the game as shipped.
    #[must_use]
    pub const fn default_value(&self) -> bool {
        self.default
    }

    /// Its value now (one relaxed load: the site reads it at each hit; a change shows at the next).
    #[must_use]
    pub fn get(&self) -> bool {
        self.on.load(Ordering::Relaxed)
    }

    /// Sets it (the API, when the mod's setting changes or the mod starts). Any thread.
    pub fn set(&self, on: bool) {
        self.on.store(on, Ordering::Relaxed);
    }

    /// Back to its default (the API, when the mod stops).
    pub fn reset(&self) {
        self.set(self.default);
    }
}

/// Voice language's "follow the saved option": at `options.voiceWritten`, the Voice Language option counts as
/// written whenever its value changed since the update before, so the game applies a saved choice after a restart
/// ([`super::voice`]).
///
/// - **Set by** the Voice language mod through the API: on while the mod runs (its default), off when it stops. The
///   C's switch `HOS_VOICE_OPTION_FOLLOW=0` (the game's answer alone) is the mod's to honour: the API reads it with
///   [`super::voice::follow_switch`] when the mod starts.
/// - **Default**: off, the game's own answer, as shipped.
/// - **Read by** `options.voiceWritten`'s engine callback, [`super::voice::on_options_voice_written`].
pub static VOICE_FOLLOW: Knob = Knob::new("voice.followOption", "options.voiceWritten", false);

/// Every knob, for the API's table of them.
#[must_use]
pub fn all() -> [&'static Knob; 1] {
    [&VOICE_FOLLOW]
}

/// The knob of that name, `None` for none.
#[must_use]
pub fn by_name(name: &str) -> Option<&'static Knob> {
    all().into_iter().find(|k| k.name() == name)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_knob_starts_at_the_game_as_shipped_and_goes_back_to_it() {
        static K: Knob = Knob::new("test.knob", "test.site", false);
        assert!(!K.get());
        K.set(true);
        assert!(K.get());
        K.reset();
        assert!(!K.get());
    }

    #[test]
    fn every_knob_names_an_outcome_site() {
        for k in all() {
            assert!(!k.default_value(), "{}: off is the game as shipped", k.name());
            let site = game_sites::SiteId::by_name(k.site()).expect("the knob's site is in game/sites.def");
            assert!(site.is_outcome(), "{} is read at {}, which a mod could own itself", k.name(), k.site());
        }
        assert_eq!(by_name("voice.followOption").map(Knob::site), Some("options.voiceWritten"));
    }
}
