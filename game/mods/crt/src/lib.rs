//! CRT filter, a system mod: the finished picture, the game's HUD included, shown through one of four CRT filters
//! (ported from `gpu/vk/menu/crt.cpp`, #1633; docs/development.md, "CRT output stage").
//!
//! The renderer draws the filter; this mod decides whether it runs and with what. Its two settings keep the Insert
//! menu's keys, `crt_filter` and `crt_lines`, so players' `longshot_options.ini` reads the same. While the filter is
//! on, the mod holds one post-process pass of kind [`PostKind::Crt`] at the output point, its parameters the filter
//! (1 to 4) and the lines (0 to 2) as `game/game.h` says; with the filter Off it holds none, so the renderer makes no
//! extra pass nor image (the row's own promise). The pass is the mod's own (`ModApi::post_pass_add`, a system mod's
//! only), so turning the mod off takes it away through the journal.

use std::borrow::Cow;

use api::error::ApiResult;
use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::services::ModApi;
use api::services::host::{PostKind, PostPoint};
use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// The mod's id.
pub const ID: &str = "system/crt";

/// The CRT filter row's key.
pub const FILTER: &str = "crt_filter";
/// The CRT lines row's key.
pub const LINES: &str = "crt_lines";

/// Where the pass runs: on the finished picture, the HUD included, as the C++ pass did (after the window's effects).
pub const POINT: PostPoint = PostPoint::Output;
/// Its order at that point: before the colour-vision correction (`sysmod-colour-vision`'s order 90), which recolours
/// what the CRT made, as the renderer ran them (the window scaling, then the present's correction).
pub const ORDER: i32 = 10;

/// The filters, as the row shows them (0 Off).
pub const FILTERS: [&str; 5] = ["Off", "Lottes aperture grille", "Lottes consumer TV", "Hyllian Fast", "zfast CRT"];
/// Each filter's hint under the row.
pub const FILTER_HINTS: [&str; 5] = [
    "Off: no extra CRT passes or image allocations.",
    "Timothy Lottes' crt-lottes: flat aperture grille, a PVM-style look, not a calibrated Sony model.",
    "Timothy Lottes' crt-lottes: curved consumer TV with a shadow mask and beam bloom.",
    "Hyllian's crt-hyllian-fast: cubic reconstruction, scanlines and a magenta/green mask.",
    "Greg Hogan's zfast CRT: softer scanlines and a monochrome aperture mask.",
];
/// The virtual raster's lines, as the row shows them.
pub const LINE_CHOICES: [&str; 3] = ["240", "480", "720"];
/// Each raster's hint under the row.
pub const LINE_HINTS: [&str; 3] = [
    "240 virtual lines: a coarser raster and wider scanline spacing.",
    "480 virtual lines: a finer raster, reduced when the destination is too small.",
    "720 virtual lines: the finest raster, reduced when the destination is too small.",
];

const fn screen(after: &'static str, order: i32) -> Section {
    Section {
        tab: Cow::Borrowed("graphics"),
        heading: Cow::Borrowed("screen"),
        order,
        after: Some(Cow::Borrowed(after)),
        before: None,
    }
}

/// The mod's settings: the Graphics tab's Screen rows, after Fullscreen monitor, as the menu had them. Neither had an
/// `HOS_OPT_*` number (they were the renderer's own), so neither has a `legacy_id`.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![
        SettingDecl {
            key: Cow::Borrowed(FILTER),
            kind: SettingKind::Choice { choices: Cow::Borrowed(&FILTERS), hints: Cow::Borrowed(&FILTER_HINTS) },
            default: SettingValue::Int(0),
            label: Cow::Borrowed("CRT filter"),
            help: Cow::Borrowed(
                "Filters the finished picture, including the game's HUD, after window effects. Longshot's menu and \
                 overlays stay clean. Changes at once; quality presets leave it alone.",
            ),
            section: screen("fullscreen_monitor", 30),
            restart: false,
            preset_exempt: true,
            store: Store::Options,
            legacy_id: None,
            shown_if: None,
            format: Format::PLAIN,
        },
        SettingDecl {
            key: Cow::Borrowed(LINES),
            kind: SettingKind::Choice { choices: Cow::Borrowed(&LINE_CHOICES), hints: Cow::Borrowed(&LINE_HINTS) },
            default: SettingValue::Int(0),
            label: Cow::Borrowed("CRT lines"),
            help: Cow::Borrowed(
                "Virtual CRT raster, not Render resolution. Capped at half the destination height (at least one \
                 line); width follows its aspect. Non-integer scaling can cause moire.",
            ),
            section: screen("fullscreen_monitor", 40),
            restart: false,
            preset_exempt: true,
            store: Store::Options,
            legacy_id: None,
            shown_if: Some(Cow::Borrowed(FILTER)),
            format: Format::PLAIN,
        },
    ]
}

/// The pass's parameters for the rows' values, `None` with the filter Off. A value outside the row's range reads as
/// the row's first, as the C++ row's text did.
#[must_use]
pub fn params(filter: i64, lines: i64) -> Option<[i32; 4]> {
    let filter = i32::try_from(filter).ok().filter(|f| (1..FILTERS.len() as i32).contains(f))?;
    let lines = i32::try_from(lines).ok().filter(|l| (0..LINE_CHOICES.len() as i32).contains(l)).unwrap_or(0);
    Some([filter, lines, 0, 0])
}

/// What the mod asks of the renderer's passes (the API's, or a test's).
pub trait PassHost {
    /// A pass of its own added: its id.
    fn add(&mut self, params: [i32; 4]) -> ApiResult<u64>;
    /// Its pass's parameters changed: `false` when the pass is not its any more.
    fn set(&mut self, pass: u64, params: [i32; 4]) -> bool;
    /// Its pass taken off.
    fn remove(&mut self, pass: u64);
}

/// The API's passes, for a running mod.
struct ApiPasses<'m, 'a> {
    api: &'m mut ModApi<'a>,
}

impl PassHost for ApiPasses<'_, '_> {
    fn add(&mut self, params: [i32; 4]) -> ApiResult<u64> {
        self.api.post_pass_add(PostKind::Crt, POINT, ORDER, params)
    }

    fn set(&mut self, pass: u64, params: [i32; 4]) -> bool {
        self.api.post_pass_set(pass, params)
    }

    fn remove(&mut self, pass: u64) {
        self.api.post_pass_remove(pass);
    }
}

/// The one pass the mod holds, or none.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct PassSlot {
    pass: Option<u64>,
}

impl PassSlot {
    /// The pass it holds.
    #[must_use]
    pub fn pass(&self) -> Option<u64> {
        self.pass
    }

    /// Made what `want` says: added, changed or taken off. A pass the renderer no longer holds as the mod's is added
    /// again.
    pub fn apply(&mut self, host: &mut dyn PassHost, want: Option<[i32; 4]>) -> ApiResult<()> {
        match (self.pass, want) {
            (None, None) => {}
            (Some(p), None) => {
                host.remove(p);
                self.pass = None;
            }
            (Some(p), Some(params)) => {
                if !host.set(p, params) {
                    self.pass = None;
                    self.pass = Some(host.add(params)?);
                }
            }
            (None, Some(params)) => self.pass = Some(host.add(params)?),
        }
        Ok(())
    }

    /// Forgotten (the journal took the pass off at the mod's stop).
    pub fn forget(&mut self) {
        self.pass = None;
    }
}

/// The CRT filter.
#[derive(Debug)]
pub struct Crt {
    manifest: Manifest,
    slot: PassSlot,
}

impl Crt {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest(), slot: PassSlot::default() }
    }

    fn update(&mut self, cx: &mut ModCx<'_>) -> ApiResult<()> {
        let filter = int(cx, FILTER)?;
        let lines = int(cx, LINES)?;
        self.slot.apply(&mut ApiPasses { api: &mut cx.api }, params(filter, lines))
    }
}

impl Default for Crt {
    fn default() -> Self {
        Self::new()
    }
}

fn int(cx: &mut ModCx<'_>, key: &str) -> ApiResult<i64> {
    Ok(match cx.settings().get(key)? {
        SettingValue::Int(v) => v,
        _ => 0,
    })
}

/// The mod's manifest: no permission (its pass is a system mod's own), its two settings, on unless the player turns it
/// off.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("CRT filter"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&[]),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Owned(settings()),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

impl Mod for Crt {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.slot.forget();
        self.update(cx)?;
        Ok(())
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == FILTER || key == LINES {
            // (a refused pass leaves the picture unfiltered; the next change tries again)
            let _ = self.update(cx);
        }
    }

    fn stop(&mut self, _cx: &mut ModCx<'_>) {
        // (the journal takes the pass off after this)
        self.slot.forget();
    }
}

/// The mod's constructor, for `longshot-game`'s list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(Crt::new())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(Default)]
    struct Fake {
        next: u64,
        passes: Vec<(u64, [i32; 4])>,
    }

    impl PassHost for Fake {
        fn add(&mut self, params: [i32; 4]) -> ApiResult<u64> {
            self.next += 1;
            self.passes.push((self.next, params));
            Ok(self.next)
        }
        fn set(&mut self, pass: u64, params: [i32; 4]) -> bool {
            self.passes.iter_mut().find(|(p, _)| *p == pass).map(|(_, v)| *v = params).is_some()
        }
        fn remove(&mut self, pass: u64) {
            self.passes.retain(|(p, _)| *p != pass);
        }
    }

    #[test]
    fn off_makes_no_pass() {
        assert_eq!(params(0, 2), None);
        assert_eq!(params(5, 0), None, "past the last filter: the row's first, Off");
        assert_eq!(params(-1, 0), None);
        assert_eq!(params(1, 0), Some([1, 0, 0, 0]));
        assert_eq!(params(4, 2), Some([4, 2, 0, 0]));
        assert_eq!(params(3, 9), Some([3, 0, 0, 0]), "past the last raster: 240");
    }

    #[test]
    fn the_slot_follows_the_rows() {
        let mut host = Fake::default();
        let mut slot = PassSlot::default();
        slot.apply(&mut host, None).unwrap();
        assert!(host.passes.is_empty());
        slot.apply(&mut host, params(2, 1)).unwrap();
        assert_eq!(host.passes, [(1, [2, 1, 0, 0])]);
        slot.apply(&mut host, params(2, 2)).unwrap();
        assert_eq!(host.passes, [(1, [2, 2, 0, 0])], "changed in place");
        slot.apply(&mut host, params(0, 2)).unwrap();
        assert!(host.passes.is_empty() && slot.pass().is_none(), "Off takes it away");
    }

    #[test]
    fn a_pass_gone_from_under_it_is_added_again() {
        let mut host = Fake::default();
        let mut slot = PassSlot::default();
        slot.apply(&mut host, params(1, 0)).unwrap();
        host.passes.clear();
        slot.apply(&mut host, params(1, 1)).unwrap();
        assert_eq!(host.passes, [(2, [1, 1, 0, 0])]);
        assert_eq!(slot.pass(), Some(2));
    }

    #[test]
    fn the_rows_keep_their_keys() {
        let s = settings();
        let keys: Vec<&str> = s.iter().map(|d| d.key.as_ref()).collect();
        assert_eq!(keys, [FILTER, LINES]);
        assert!(s.iter().all(|d| d.store == Store::Options && d.preset_exempt && d.legacy_id.is_none()));
        assert_eq!(s[1].shown_if.as_deref(), Some(FILTER), "lines only with a filter on");
        let SettingKind::Choice { choices, hints } = &s[0].kind else { panic!("a choice") };
        assert_eq!(choices.len(), hints.len());
        assert_eq!(manifest().settings.len(), 2);
    }
}
