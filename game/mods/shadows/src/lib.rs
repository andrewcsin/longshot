//! Shadows, a system mod: the sun's shadow maps at the game's own larger sizes, and the nearest one kept steady near
//! Link (ported from `host/oot_shadow.c`, `host/oot_shadow_fit.c` and their three callbacks in `host/oot_sites.c`).
//!
//! The game's side of both is [`oot::sysmods::shadows`]; this crate is the mod around it: its settings, and handlers on
//! the three sites (`shadow.cascadeSize`, `shadow.fitBasis`, `shadow.fitBox`), which are not outcome sites, so the
//! mod owns them itself (`hooks.unsafe`). Each handler is journaled: turning the mod off takes them away, and the game
//! fits and sizes its shadows as it shipped from the next frame (nothing is left written: the size is a register, the
//! basis rows and the box are the game's own values of that frame).
//!
//! **Shadow resolution** (`shadow_resolution`, the old `HOS_OPT_SHADOW_RES` 56): Auto, Game's, High (2200) or Highest
//! (3072). The handlers read the resolved size from an atomic the main thread stores at each change.
//!
//! **Steady sun shadows** (`shadow_steady_fit`, new): where the steady fit of the nearest cascade runs. Its three
//! choices are the old switch `HOS_SHADOW_STABLE`'s (unset: with Highest only; `0`: never; `1`: at every size), which
//! is gone.

use std::borrow::Cow;
use std::collections::VecDeque;
use std::sync::atomic::{AtomicU8, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};

use api::error::ApiResult;
use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};
use game_sites::SiteCx;
use guest::GuestCtx;
use oot::layout::sysmods::shadows as layout;
use oot::sysmods::shadows::{self as game, FitMode, ShadowRes, SteadyFit};

/// The mod's id.
pub const ID: &str = "system/shadows";

/// Shadow resolution's key (the menu row's).
pub const RESOLUTION: &str = "shadow_resolution";
/// Steady sun shadows' key (new: the switch `HOS_SHADOW_STABLE` had no row).
pub const STEADY: &str = "shadow_steady_fit";

/// `HOS_OPT_SHADOW_RES`, the row's old number. Not the row's legacy id: the old renderer answered it with the size
/// resolved (0 the game's, 1 2200, 2 3072), not the row's choice, and no input movie holds it (host/input_movie.c's
/// `MOVIE_OPTION_IDS`), so nothing maps one onto the other.
pub const LEGACY_RESOLUTION: u16 = 56;

/// The sites the mod's handlers use.
pub const SITES: [&str; 3] = ["shadow.cascadeSize", "shadow.fitBasis", "shadow.fitBox"];

/// Shadow resolution's choices, as the row shows them.
pub const RESOLUTIONS: [&str; 4] = ["Auto", "Game's", "High", "Highest"];
/// Each choice's hint under the row.
pub const RESOLUTION_HINTS: [&str; 4] = [
    "Chosen from the graphics card's memory: the game's size on 4 and 6 GB, High on 8 GB, Highest on 12 GB or more.",
    "1600 pixels a side, the console's. About 31 MB of video memory.",
    "2200 pixels a side. About 58 MB of video memory.",
    "3072 pixels a side, the game's own highest, and the shadows near you shimmer less while the camera moves. About \
     113 MB of video memory.",
];

/// Steady sun shadows' choices, in [`fit_mode`]'s order.
pub const STEADY_CHOICES: [&str; 3] = ["Off", "With Highest", "Always"];
/// Each choice's hint.
pub const STEADY_HINTS: [&str; 3] = [
    "The game's own fit at every size, as on the console: the shadows near you crawl while the camera turns.",
    "Kept steady when the shadow map is 3072 pixels or more (Shadow resolution Highest); the game's own fit below it.",
    "Kept steady at every size. Below Highest thin shadows near you are softer standing still.",
];

/// The lines kept for the log between two frames (the fit notes a few a minute; the rest are dropped).
pub const NOTES_KEPT: usize = 32;

const fn detail(after: &'static str, order: i32) -> Section {
    Section {
        tab: Cow::Borrowed("graphics"),
        heading: Cow::Borrowed("detail"),
        order,
        after: Some(Cow::Borrowed(after)),
        before: None,
    }
}

/// The mod's settings, in the Graphics tab's Detail section: Shadow resolution after Grass distance, as the menu had
/// it, and Steady sun shadows under it.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        SettingDecl {
            key: Cow::Borrowed(RESOLUTION),
            kind: SettingKind::Choice { choices: Cow::Borrowed(&RESOLUTIONS), hints: Cow::Borrowed(&RESOLUTION_HINTS) },
            default: SettingValue::Int(0),
            label: Cow::Borrowed("Shadow resolution"),
            help: Cow::Borrowed(
                "The size of the sun's shadow maps: higher keeps the shadows of thin things near you, such as chains, \
                 fences and leaves, smooth instead of stair-stepped, for more video memory and a little GPU time. \
                 Highest also makes them shimmer less while the camera moves. Applies at once.",
            ),
            section: detail("grass_distance", 0),
            restart: false,
            // (a quality preset sets it back to Auto, as the menu's preset did: it is the preset's row)
            preset_exempt: false,
            store: Store::Options,
            legacy_id: None,
            shown_if: None,
            format: Format::PLAIN,
        },
        SettingDecl {
            key: Cow::Borrowed(STEADY),
            kind: SettingKind::Choice { choices: Cow::Borrowed(&STEADY_CHOICES), hints: Cow::Borrowed(&STEADY_HINTS) },
            default: SettingValue::Int(1),
            label: Cow::Borrowed("Steady sun shadows"),
            help: Cow::Borrowed(
                "Keeps the sun's nearest shadow map fixed in the world, so the edges of thin shadows near you (fences, \
                 chains, ivy, grass) no longer shimmer and crawl as the camera moves. Applies at once.",
            ),
            section: detail(RESOLUTION, 10),
            restart: false,
            preset_exempt: true,
            store: Store::Options,
            legacy_id: None,
            shown_if: None,
            format: Format::PLAIN,
        },
    ]
}

/// The memory tier the renderer chose (its quality preset's, or Auto's for this PC): 1 Minimum (4 GB), 2 Low (6 GB),
/// 3 Balanced (8 GB), 4 High (12 GB) and up.
pub type Tier = u8;

/// Shadow resolution's Auto for a memory tier (`menu_shadow_res`'s): the game's on Minimum and Low, where 113 MB is a
/// lot, High on Balanced, Highest from High up; High for a tier not known.
#[must_use]
pub fn auto_resolution(tier: Option<Tier>) -> ShadowRes {
    match tier {
        Some(1 | 2) => ShadowRes::Game,
        Some(t) if t >= 4 => ShadowRes::Highest,
        _ => ShadowRes::High,
    }
}

/// The size the row's choice draws at (0 Auto, 1 Game's, 2 High, 3 Highest; anything else Auto, as the menu read it).
#[must_use]
pub fn resolution(choice: i64, tier: Option<Tier>) -> ShadowRes {
    resolution_with(choice, tier, None)
}

/// [`resolution`], a render-target recipe's size for `sunShadow` standing in for Auto (`recipe`: its level, 0 the
/// game's 1600, 1 2200, 2 3072; assets/modding/docs/textures.md#recipes). A size the player chose wins.
#[must_use]
pub fn resolution_with(choice: i64, tier: Option<Tier>, recipe: Option<usize>) -> ShadowRes {
    match (choice, recipe) {
        (1, _) => ShadowRes::Game,
        (2, _) => ShadowRes::High,
        (3, _) => ShadowRes::Highest,
        (_, Some(level)) => ShadowRes::from_choice(i32::try_from(level).unwrap_or(0)),
        _ => auto_resolution(tier),
    }
}

/// The level a mod's render-target recipe gave the sun's shadows (`api::textures`), `None` when none sizes them.
#[must_use]
pub fn recipe_level() -> Option<usize> {
    api::textures::target_level(api::textures::SUN_SHADOW).map(|(level, _)| level)
}

/// The fit's mode for Steady sun shadows' choice (0 Off, 1 With Highest, 2 Always; anything else the default).
#[must_use]
pub fn fit_mode(choice: i64) -> FitMode {
    match choice {
        0 => FitMode::Off,
        2 => FitMode::Always,
        _ => FitMode::Highest,
    }
}

/// `HOS_OPT_MEMORY_TIER` (gpu/vk/vk_api.h): the renderer's answer of the memory tier its Quality preset or Auto
/// picked.
const MEMORY_TIER_OPTION: i32 = 3998;

/// The memory tier for Auto: the one the renderer's Quality preset or Auto picked (`menu_shadow_res` read the same),
/// `None` before it knows one.
#[must_use]
pub fn memory_tier() -> Option<Tier> {
    Tier::try_from(host_sys::options::renderer(MEMORY_TIER_OPTION, 0)).ok().filter(|&t| t > 0)
}

fn res_code(r: ShadowRes) -> u8 {
    match r {
        ShadowRes::Game => 0,
        ShadowRes::High => 1,
        ShadowRes::Highest => 2,
    }
}

fn res_of(code: u8) -> ShadowRes {
    ShadowRes::from_choice(i32::from(code))
}

fn mode_code(m: FitMode) -> u8 {
    match m {
        FitMode::Off => 0,
        FitMode::Highest => 1,
        FitMode::Always => 2,
    }
}

/// What the handlers share with the main thread: the resolved settings (stored by the main thread, read with one load
/// at each hit), the steady fit's state (behind a lock its two handlers take once each, after
/// [`game::sun_cascade0`], which reads guest memory alone), and the lines the fit asks to log.
#[derive(Debug)]
pub struct Shared {
    res: AtomicU8,
    mode: AtomicU8,
    fit: Mutex<SteadyFit>,
    notes: Mutex<VecDeque<String>>,
}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

impl Shared {
    /// The game's size and fit until the settings are read.
    #[must_use]
    pub fn new() -> Self {
        Self {
            res: AtomicU8::new(res_code(ShadowRes::Game)),
            mode: AtomicU8::new(mode_code(FitMode::Off)),
            fit: Mutex::new(SteadyFit::new()),
            notes: Mutex::new(VecDeque::new()),
        }
    }

    /// The settings resolved, from now on.
    pub fn set(&self, res: ShadowRes, mode: FitMode) {
        self.res.store(res_code(res), Ordering::Relaxed);
        self.mode.store(mode_code(mode), Ordering::Relaxed);
    }

    /// The size now.
    #[must_use]
    pub fn res(&self) -> ShadowRes {
        res_of(self.res.load(Ordering::Relaxed))
    }

    /// The fit's mode now.
    #[must_use]
    pub fn mode(&self) -> FitMode {
        match self.mode.load(Ordering::Relaxed) {
            0 => FitMode::Off,
            2 => FitMode::Always,
            _ => FitMode::Highest,
        }
    }

    fn note(&self, lines: impl IntoIterator<Item = String>) {
        let mut q = lock(&self.notes);
        for l in lines {
            if q.len() < NOTES_KEPT {
                q.push_back(l);
            }
        }
    }

    /// The lines to log since the last call.
    pub fn take_notes(&self) -> Vec<String> {
        lock(&self.notes).drain(..).collect()
    }

    /// `shadow.cascadeSize`: the sun's cascades raised to the size.
    pub fn cascade_size(&self, g: &mut GuestCtx<'_>) {
        game::cascade_size(g, self.res());
    }

    /// `shadow.fitBasis`: the sun's cascade 0's basis rows made the carried ones.
    pub fn fit_basis(&self, g: &mut GuestCtx<'_>) {
        let mode = self.mode();
        if mode == FitMode::Off {
            return;
        }
        let cascade = g.x(layout::FIT_BASIS_REG);
        let Some(size) = game::sun_cascade0(cascade) else { return };
        let notes = lock(&self.fit).basis(cascade, size, mode);
        self.note(notes.iter().map(game::FitNote::line));
    }

    /// `shadow.fitBox`: the sun's cascade 0's box made the steady square, written back when it changed.
    pub fn fit_box(&self, g: &mut GuestCtx<'_>) {
        let mode = self.mode();
        if mode == FitMode::Off {
            return;
        }
        let cascade = g.x(layout::FIT_BOX_REG);
        let Some(size) = game::sun_cascade0(cascade) else { return };
        let mut b = game::fit_box_bounds(g);
        let (changed, notes) = lock(&self.fit).fit_box(cascade, size, mode, &mut b);
        if changed {
            game::set_fit_box_bounds(g, b);
        }
        self.note(notes.iter().map(game::FitNote::line));
    }
}

impl Default for Shared {
    fn default() -> Self {
        Self::new()
    }
}

/// Shadows.
#[derive(Debug)]
pub struct Shadows {
    manifest: Manifest,
    shared: Arc<Shared>,
}

impl Shadows {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest(), shared: Arc::new(Shared::new()) }
    }

    fn read_settings(&self, cx: &mut ModCx<'_>) -> ApiResult<()> {
        let int = |v: SettingValue| match v {
            SettingValue::Int(i) => i,
            _ => 0,
        };
        let res = resolution_with(int(cx.settings().get(RESOLUTION)?), memory_tier(), recipe_level());
        let mode = fit_mode(int(cx.settings().get(STEADY)?));
        self.shared.set(res, mode);
        Ok(())
    }

    fn handle(&self, cx: &mut ModCx<'_>, site: &str, run: fn(&Shared, &mut GuestCtx<'_>)) -> Result<(), ModError> {
        let shared = Arc::clone(&self.shared);
        let f = move |scx: &mut SiteCx<'_, '_>| -> i32 {
            let answer = scx.next();
            run(&shared, scx.guest());
            answer
        };
        // (kept on until the mod stops: the journal takes it off)
        let _on = cx.api.site_handler(site, 0, Arc::new(f))?;
        Ok(())
    }
}

impl Default for Shadows {
    fn default() -> Self {
        Self::new()
    }
}

/// The mod's manifest: `hooks.unsafe` for its handlers on [`SITES`], its two settings, on unless the player turns it
/// off.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Shadows"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&["hooks.unsafe"]),
        sites: Cow::Borrowed(&SITES),
        settings: Cow::Owned(settings()),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

impl Mod for Shadows {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        cx.api.require("hooks.unsafe")?;
        // (a fit carried from an earlier run of the mod would start from rows the game no longer holds)
        self.shared = Arc::new(Shared::new());
        self.read_settings(cx)?;
        self.handle(cx, SITES[0], Shared::cascade_size)?;
        self.handle(cx, SITES[1], Shared::fit_basis)?;
        self.handle(cx, SITES[2], Shared::fit_box)?;
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        for line in self.shared.take_notes() {
            cx.api.log(api::services::LogLevel::Info, &line);
        }
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == RESOLUTION || key == STEADY {
            // (a setting that cannot be read keeps the values before)
            let _ = self.read_settings(cx);
        }
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(Shadows::new())
}

#[cfg(test)]
mod tests {
    use std::sync::Arc;

    use api::ModId;
    use api::disk::MemDisk;
    use api::perms::Grants;
    use api::services::Services;
    use game_sites::{MainThread, SiteId};
    use host_sys::fake;

    use super::*;

    #[test]
    fn auto_follows_the_memory_tier_as_the_menu_did() {
        assert_eq!(resolution(0, Some(1)), ShadowRes::Game);
        assert_eq!(resolution(0, Some(2)), ShadowRes::Game);
        assert_eq!(resolution(0, Some(3)), ShadowRes::High);
        assert_eq!(resolution(0, Some(4)), ShadowRes::Highest);
        assert_eq!(resolution(0, Some(6)), ShadowRes::Highest);
        assert_eq!(resolution(0, None), ShadowRes::High, "a tier not known: the middle");
        assert_eq!(resolution(1, Some(6)), ShadowRes::Game, "the row's own choice over the tier");
        assert_eq!(resolution(2, None), ShadowRes::High);
        assert_eq!(resolution(3, Some(1)), ShadowRes::Highest);
        assert_eq!(resolution(9, Some(4)), ShadowRes::Highest, "past the last: Auto");
    }

    #[test]
    fn a_render_target_recipe_stands_in_for_auto_and_the_players_choice_wins() {
        assert_eq!(resolution_with(0, Some(1), Some(2)), ShadowRes::Highest, "a recipe's 3072 over the tier's Auto");
        assert_eq!(resolution_with(0, Some(6), Some(0)), ShadowRes::Game, "a recipe's 1600, even on a large card");
        assert_eq!(resolution_with(9, None, Some(1)), ShadowRes::High);
        assert_eq!(resolution_with(1, Some(6), Some(2)), ShadowRes::Game, "the player's choice wins");
        assert_eq!(resolution_with(3, None, Some(0)), ShadowRes::Highest);
        assert_eq!(resolution_with(0, Some(3), None), ShadowRes::High, "no recipe: Auto");
        assert_eq!(recipe_level(), None, "no recipe read in a test");
    }

    #[test]
    fn the_steady_choices_are_the_old_switchs() {
        assert_eq!(fit_mode(0), FitMode::from_switch(Some("0")));
        assert_eq!(fit_mode(1), FitMode::from_switch(None));
        assert_eq!(fit_mode(2), FitMode::from_switch(Some("1")));
        assert_eq!(fit_mode(7), FitMode::Highest);
        let SettingValue::Int(d) = settings()[1].default else { panic!("a choice") };
        assert_eq!(fit_mode(d), FitMode::default(), "the default is the unset switch's");
    }

    #[test]
    fn the_shared_values_round_trip() {
        let s = Shared::new();
        assert_eq!((s.res(), s.mode()), (ShadowRes::Game, FitMode::Off));
        for r in [ShadowRes::Game, ShadowRes::High, ShadowRes::Highest] {
            for m in [FitMode::Off, FitMode::Highest, FitMode::Always] {
                s.set(r, m);
                assert_eq!((s.res(), s.mode()), (r, m));
            }
        }
    }

    #[test]
    fn the_cascade_handler_raises_the_suns_size() {
        fake::reset();
        fake::map(0x9100_0000, 0x10);
        fake::write_u64(0x9100_0000, layout::SUN_SHADOW_VTABLE);
        let mut raw = guest::Ctx::zeroed();
        raw.x[layout::SHADOW_REG] = 0x9100_0000;
        raw.x[layout::SIZE_REG] = 1600;
        let mut g = GuestCtx::new(&mut raw);
        let s = Shared::new();
        s.cascade_size(&mut g);
        assert_eq!(g.w(layout::SIZE_REG), 1600, "Game's: unchanged");
        s.set(ShadowRes::Highest, FitMode::Off);
        s.cascade_size(&mut g);
        assert_eq!(g.w(layout::SIZE_REG), 3072);
    }

    #[test]
    fn the_fit_handlers_leave_anything_but_the_suns_cascade_alone() {
        fake::reset();
        let mut raw = guest::Ctx::zeroed();
        raw.x[layout::FIT_BOX_REG] = 0x9200_0000;
        let mut g = GuestCtx::new(&mut raw);
        g.set_vreg_f32(5, -3.0);
        let s = Shared::new();
        s.set(ShadowRes::Highest, FitMode::Always);
        s.fit_basis(&mut g);
        s.fit_box(&mut g);
        assert_eq!(g.vreg_f32(5), -3.0, "no scene: the game's box");
        assert!(s.take_notes().is_empty());
    }

    #[test]
    fn the_notes_are_kept_up_to_a_bound() {
        let s = Shared::new();
        s.note((0..100).map(|i| i.to_string()));
        assert_eq!(s.take_notes().len(), NOTES_KEPT);
        assert!(s.take_notes().is_empty());
    }

    #[test]
    fn it_does_not_start_without_its_permission() {
        fake::reset();
        let main = MainThread::for_tests();
        let mut services = Services::for_tests(Arc::new(MemDisk::new()));
        let id = ModId::new(ID);
        let mut cx = services.cx(&main, &id, Grants::default());
        let mut m = Shadows::new();
        assert!(matches!(m.start(&mut cx), Err(ModError::Api(_))));
    }

    #[test]
    fn its_rows_keys_and_sites() {
        let s = settings();
        assert_eq!(s[0].key, RESOLUTION);
        assert_eq!(s[0].legacy_id, None, "56 was a resolved size, not the row's choice");
        assert_eq!(s[1].key, STEADY);
        assert!(s.iter().all(|d| d.store == Store::Options));
        for site in SITES {
            let id = SiteId::by_name(site).expect("in game/sites.def");
            assert!(!id.is_outcome(), "{site}: a mod may handle it");
        }
        assert_eq!(manifest().sites.as_ref(), SITES);
    }
}
