//! Area names, a system mod: the place a map of the game is, in English (ported from `host/oot_area_names.c`), and a
//! banner with that name at the top of the screen for a few seconds when the player enters a new area.
//!
//! The game names its maps in its data, with the age, a changed state or Master Quest as a suffix: `_Child`,
//! `_Adult`, `_Alternative` (Kakariko after the fire, Zora's Domain frozen), `_MQ`. The suffixes are taken off and the
//! rest looked up; a few places are named by the age (the market's ruins). The rooms of the bosses and of the fights
//! inside a dungeon are maps of their own (`GohmaStage`): they get the fight's name. The table and its rules are
//! `oot::sysmods::area_names` ([`name`] is that one).
//!
//! **The banner.** While its setting (`area_name_banner`, the Gameplay tab, off by default) is on, the mod reads the
//! game's state each frame (`state.read`) and, when play begins on a map other than the last one it saw, shows the
//! map's name in a small banner at the top centre (`ui.hud`: a `longshot/ui` HUD root holding a Canvas), whole for
//! [`SHOWN_S`] seconds and then faded out over [`FADE_S`]. A load screen, a movie and the pause screen never show one;
//! the title screen forgets the last map, so a save loaded shows its place. It goes through the API alone, as a
//! script's UI does: its tree is a batch of ops (`ModApi::ui_commit`), and turning the mod off takes it down with its
//! other effects (the journal).
//!
//! The Discord status's `{location}` names the place as the player's own game does (`content.read.mapName`, the
//! `discord` script system mod), so the English names here are the banner's.

use std::borrow::Cow;
use std::time::Instant;

use api::bindings::GameMode;
use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// The mod's id.
pub const ID: &str = "system/area-names";
/// The banner's setting: its line in `longshot_options.ini`.
pub const BANNER: &str = "area_name_banner";
/// Seconds the banner is shown whole.
pub const SHOWN_S: f64 = 3.0;
/// Seconds it fades out over after.
pub const FADE_S: f64 = 1.0;

const PERMISSIONS: &[&str] = &["state.read", "ui.hud"];

/// The banner's height, virtual px.
const HEIGHT: u32 = 64;
/// Its text's size, virtual px.
const TEXT_SIZE: u32 = 34;
/// Its background's alpha when shown whole (of 255).
const BACK_ALPHA: f64 = 176.0;

/// The place `map` (the game's own map name, `Sequence_CurrentBanc`: `"KakarikoVillage_Adult"`) is, in English
/// (`"Kakariko Village"`). A map the table does not know is spelt out from its name (`"SomeNewPlace_Child"`:
/// `"Some New Place"`). `None` for an empty map name.
#[must_use]
pub fn name(map: &str) -> Option<String> {
    oot::sysmods::area_names::area_name(map)
}

/// The Gameplay tab's Area name banner row.
#[must_use]
pub fn setting() -> SettingDecl {
    SettingDecl {
        key: Cow::Borrowed(BANNER),
        kind: SettingKind::Toggle,
        // (off out of the box: the banner is new, English only, and changes what a player sees)
        default: SettingValue::Bool(false),
        label: Cow::Borrowed("Area name banner"),
        help: Cow::Borrowed(
            "Shows the name of the place at the top of the screen for a few seconds when you enter a new area.",
        ),
        section: Section {
            tab: Cow::Borrowed("gameplay"),
            heading: Cow::Borrowed(""),
            order: 510,
            after: None,
            before: Some(Cow::Borrowed("bug_report")),
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: None,
        shown_if: None,
        format: Format::PLAIN,
    }
}

/// The mod's manifest: the game's state read, a HUD root drawn, and the banner's switch.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Area names"),
        version: Cow::Borrowed("1.1.0"),
        permissions: Cow::Borrowed(PERMISSIONS),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Owned(vec![setting()]),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

/// The game's mode, as the banner tells it apart.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Seen {
    /// Playing.
    Play,
    /// A map loads.
    Loading,
    /// The title screen (or before it).
    Title,
    /// Paused, or a movie: nothing changes.
    Other,
}

impl Seen {
    /// Of the API's mode.
    #[must_use]
    pub fn of(m: GameMode) -> Self {
        match m {
            GameMode::Play => Seen::Play,
            GameMode::Loading => Seen::Loading,
            GameMode::Title => Seen::Title,
            _ => Seen::Other,
        }
    }
}

/// What the banner does this frame.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Step {
    /// Nothing changes.
    Nothing,
    /// Shown with this name.
    Show(String),
    /// Its alpha now (0 to 255), fading.
    Alpha(u8),
    /// Taken down.
    Hide,
}

/// When the banner shows, and how much of it: the game's state frame by frame in, what to draw out.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Banner {
    /// The last map play was on (`None`: none since the title screen).
    last: Option<String>,
    /// When the one shown was shown, seconds.
    shown_at: Option<f64>,
    /// The alpha drawn last.
    alpha: u8,
}

impl Banner {
    /// Whether one is shown.
    #[must_use]
    pub fn shown(&self) -> bool {
        self.shown_at.is_some()
    }

    /// One frame: the game's mode and map, `now` in seconds, and whether the banner is on.
    pub fn step(&mut self, seen: Seen, map: Option<&str>, now: f64, on: bool) -> Step {
        match seen {
            Seen::Title => {
                self.last = None;
                return self.hide();
            }
            Seen::Loading => return self.hide(),
            Seen::Other => {}
            Seen::Play => {
                if let Some(m) = map
                    && self.last.as_deref() != Some(m)
                {
                    self.last = Some(m.to_owned());
                    if let Some(n) = name(m).filter(|_| on) {
                        self.shown_at = Some(now);
                        self.alpha = 255;
                        return Step::Show(n);
                    }
                    return self.hide();
                }
            }
        }
        let Some(at) = self.shown_at else { return Step::Nothing };
        if !on {
            return self.hide();
        }
        let t = now - at;
        if t >= SHOWN_S + FADE_S {
            return self.hide();
        }
        if t <= SHOWN_S {
            return Step::Nothing;
        }
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let a = (((SHOWN_S + FADE_S - t) / FADE_S).clamp(0.0, 1.0) * 255.0).round() as u8;
        if a == self.alpha {
            return Step::Nothing;
        }
        self.alpha = a;
        Step::Alpha(a)
    }

    /// Taken down now, if one is shown.
    pub fn hide(&mut self) -> Step {
        if self.shown_at.take().is_some() { Step::Hide } else { Step::Nothing }
    }
}

/// The banner's width for a name: about its text's, at least 320 and at most 1200 virtual px.
fn width_of(name: &str) -> u32 {
    let chars = u32::try_from(name.chars().count()).unwrap_or(60);
    (chars.saturating_mul(TEXT_SIZE * 11 / 20) + 96).clamp(320, 1200)
}

/// The canvas's draw list for `name` at `alpha` (0 to 255): a dark rounded box, the name in white, centred.
#[must_use]
pub fn draw_list(name: &str, alpha: u8) -> String {
    let w = width_of(name);
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let back = (BACK_ALPHA * f64::from(alpha) / 255.0).round() as u8;
    format!(
        "[[\"rect\",0,0,{w},{HEIGHT},\"#101010{back:02x}\",null,0,14],[\"text\",{},{},{},\"#ffffff{alpha:02x}\",{TEXT_SIZE},\"center\",true]]",
        w / 2,
        (HEIGHT - TEXT_SIZE) / 2,
        api::json::string(name)
    )
}

/// The batch that shows the banner: its tree made again (a reset first) and mounted at the top centre.
#[must_use]
pub fn show_batch(name: &str) -> String {
    format!(
        "[[\"reset\"],[\"create\",1,\"Hud\",null],[\"create\",2,\"Canvas\",{{\"width\":{},\"height\":{HEIGHT}}}],\
         [\"insert\",1,2,0],[\"draw\",2,{}],[\"mount\",1,\"hud\",{{\"region\":\"top\",\"anchor\":\"center\",\"margin\":40}}]]",
        width_of(name),
        draw_list(name, 255)
    )
}

/// The Area names mod.
pub struct AreaNames {
    manifest: Manifest,
    banner: Banner,
    name: String,
    clock: Instant,
    /// The UI could not be drawn (said once).
    told: bool,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(AreaNames {
        manifest: manifest(),
        banner: Banner::default(),
        name: String::new(),
        clock: Instant::now(),
        told: false,
    })
}

impl AreaNames {
    fn commit(&mut self, cx: &mut ModCx<'_>, ops: &str) {
        if let Err(e) = cx.api.ui_commit(ops)
            && !self.told
        {
            self.told = true;
            cx.api.log(api::services::LogLevel::Warn, &format!("the area banner could not be drawn: {}", e.message));
        }
    }

    fn apply(&mut self, cx: &mut ModCx<'_>, step: Step) {
        match step {
            Step::Nothing => {}
            Step::Show(n) => {
                let ops = show_batch(&n);
                self.name = n;
                self.commit(cx, &ops);
            }
            Step::Alpha(a) => {
                let ops = format!("[[\"draw\",2,{}]]", draw_list(&self.name, a));
                self.commit(cx, &ops);
            }
            Step::Hide => self.commit(cx, "[[\"reset\"]]"),
        }
    }

    fn on(cx: &mut ModCx<'_>) -> bool {
        cx.settings().get_bool(BANNER).unwrap_or(false)
    }
}

impl Mod for AreaNames {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.banner = Banner::default();
        self.clock = Instant::now();
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        let Ok(state) = cx.api.game_state() else { return };
        let on = Self::on(cx);
        let now = self.clock.elapsed().as_secs_f64();
        let step = self.banner.step(Seen::of(state.mode), state.map.as_deref(), now, on);
        self.apply(cx, step);
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == BANNER && !Self::on(cx) {
            let step = self.banner.hide();
            self.apply(cx, step);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn names_by_the_table_and_its_suffixes() {
        assert_eq!(name("KokiriForest_Child").as_deref(), Some("Kokiri Forest"));
        assert_eq!(name("Market_Adult").as_deref(), Some("Market Ruins"));
        assert_eq!(name("KakarikoVillage_Adult_Alternative").as_deref(), Some("Kakariko Village"));
        assert_eq!(name("ForestTemple_MQ").as_deref(), Some("Forest Temple (Master Quest)"));
        assert_eq!(name("GohmaStage").as_deref(), Some("Fighting Queen Gohma"));
        assert_eq!(name(""), None);
    }

    #[test]
    fn a_map_not_in_the_table_is_spelt_out() {
        assert_eq!(name("SomeNewPlace_Child").as_deref(), Some("Some New Place"));
        assert_eq!(name("Test_Map").as_deref(), Some("Test Map"));
    }

    #[test]
    fn the_manifest_asks_for_the_state_and_the_hud_and_has_its_switch() {
        let m = manifest();
        assert_eq!(m.id, ID);
        assert_eq!(&*m.permissions, &["state.read", "ui.hud"]);
        assert!(m.sites.is_empty());
        assert_eq!(m.settings.len(), 1);
        assert_eq!(m.settings[0].key, BANNER);
        assert_eq!(m.settings[0].default, SettingValue::Bool(false), "off by default");
    }

    #[test]
    fn a_new_map_shows_the_banner() {
        let mut b = Banner::default();
        assert_eq!(b.step(Seen::Play, Some("KokiriForest_Child"), 0.0, true), Step::Show("Kokiri Forest".into()));
        assert!(b.shown());
        // (another map later: shown again)
        assert_eq!(b.step(Seen::Play, Some("LostWoods_Child"), 10.0, true), Step::Show("Lost Woods".into()));
    }

    #[test]
    fn the_same_map_again_does_not() {
        let mut b = Banner::default();
        b.step(Seen::Play, Some("KokiriForest_Child"), 0.0, true);
        assert_eq!(b.step(Seen::Play, Some("KokiriForest_Child"), 0.5, true), Step::Nothing);
        // (a pause and back: the same map, not shown again)
        b.step(Seen::Other, Some("KokiriForest_Child"), 1.0, true);
        assert_eq!(b.step(Seen::Play, Some("KokiriForest_Child"), 1.5, true), Step::Nothing);
    }

    #[test]
    fn a_load_screen_does_not() {
        let mut b = Banner::default();
        assert_eq!(b.step(Seen::Loading, Some("HyruleField"), 0.0, true), Step::Nothing);
        assert!(!b.shown());
        // (one shown is taken down by the next load)
        b.step(Seen::Play, Some("HyruleField"), 1.0, true);
        assert_eq!(b.step(Seen::Loading, Some("HyruleField"), 1.2, true), Step::Hide);
        // (back in play on the same map after the load: not shown again)
        assert_eq!(b.step(Seen::Play, Some("HyruleField"), 2.0, true), Step::Nothing);
    }

    #[test]
    fn the_title_screen_forgets_the_last_map() {
        let mut b = Banner::default();
        b.step(Seen::Play, Some("HyruleField"), 0.0, true);
        b.step(Seen::Title, None, 1.0, true);
        assert_eq!(b.step(Seen::Play, Some("HyruleField"), 2.0, true), Step::Show("Hyrule Field".into()));
    }

    #[test]
    fn it_fades_out_and_goes() {
        let mut b = Banner::default();
        b.step(Seen::Play, Some("HyruleField"), 0.0, true);
        assert_eq!(b.step(Seen::Play, Some("HyruleField"), SHOWN_S - 0.1, true), Step::Nothing);
        let Step::Alpha(a) = b.step(Seen::Play, Some("HyruleField"), SHOWN_S + FADE_S / 2.0, true) else {
            panic!("fading")
        };
        assert!((120..=135).contains(&a), "{a}");
        assert_eq!(b.step(Seen::Play, Some("HyruleField"), SHOWN_S + FADE_S, true), Step::Hide);
        assert!(!b.shown());
    }

    #[test]
    fn switched_off_it_shows_nothing_and_takes_one_down() {
        let mut b = Banner::default();
        assert_eq!(b.step(Seen::Play, Some("HyruleField"), 0.0, false), Step::Nothing);
        b.step(Seen::Play, Some("LakeHylia"), 1.0, true);
        assert_eq!(b.step(Seen::Play, Some("LakeHylia"), 1.5, false), Step::Hide);
    }

    #[test]
    fn the_batch_is_a_hud_canvas_with_the_name_escaped() {
        let ops = show_batch("Zora's \"Domain\"");
        assert!(ops.starts_with("[[\"reset\"],[\"create\",1,\"Hud\",null]"));
        assert!(ops.contains("\"Zora's \\\"Domain\\\"\""));
        assert!(ops.contains("{\"region\":\"top\",\"anchor\":\"center\",\"margin\":40}"));
        assert!(draw_list("A", 0).contains("#ffffff00"));
        assert!(api::json::parse(&ops, api::json::Rules::VALUE).is_ok());
    }
}
