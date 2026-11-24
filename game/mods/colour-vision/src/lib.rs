//! Colour vision, a system mod: the picture recoloured for red-green or blue-yellow colour vision deficiency (ported
//! from `gpu/vk/menu/colour_vision.cpp`).
//!
//! The renderer recolours; this mod decides whether and how. Its setting keeps the Insert menu's key,
//! `colour_vision`, so players' `longshot_options.ini` reads the same. While a mode is chosen the mod holds one
//! post-process pass of kind [`PostKind::ColourVision`] at the output point, its first parameter the mode (1 Protan,
//! 2 Deutan, 3 Tritan) as `game/game.h` says; Off holds none. The renderer reads the mode from that pass for the
//! picture and for the Insert menu's own palette (what the row's `menu_colour_vision_changed` hook told it before).
//! Turning the mod off takes the pass away through the journal.

use std::borrow::Cow;

use api::error::ApiResult;
use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::services::ModApi;
use api::services::host::{PostKind, PostPoint};
use api::settings::{Format, Section, SettingDecl, SettingKind, SettingValue, Store};

/// The mod's id.
pub const ID: &str = "system/colour-vision";

/// The row's key.
pub const KEY: &str = "colour_vision";

/// Where the pass runs: on the finished picture, as the renderer's present did.
pub const POINT: PostPoint = PostPoint::Output;
/// Its order there: after the CRT filter (`sysmod-crt`'s order 10), recolouring what was made.
pub const ORDER: i32 = 90;

/// The modes, as the row shows them (0 Off).
pub const MODES: [&str; 4] = ["Off", "Protan (red-green)", "Deutan (red-green)", "Tritan (blue-yellow)"];

/// The mod's setting: the Graphics tab's Accessibility section's one row. It had no `HOS_OPT_*` number (it was the
/// renderer's own), so no `legacy_id`.
#[must_use]
pub fn settings() -> Vec<SettingDecl> {
    vec![SettingDecl {
        key: Cow::Borrowed(KEY),
        kind: SettingKind::Choice { choices: Cow::Borrowed(&MODES), hints: Cow::Borrowed(&[]) },
        default: SettingValue::Int(0),
        label: Cow::Borrowed("Colour vision correction"),
        help: Cow::Borrowed(
            "Recolours the picture for red-green or blue-yellow colour vision deficiency. Changes apply immediately.",
        ),
        section: Section {
            tab: Cow::Borrowed("graphics"),
            heading: Cow::Borrowed("accessibility"),
            order: 0,
            after: None,
            before: None,
        },
        restart: false,
        preset_exempt: true,
        store: Store::Options,
        legacy_id: None,
        shown_if: None,
        format: Format::PLAIN,
    }]
}

/// The pass's parameters for the row's value, `None` for Off (and for a value outside the row's range, which the
/// renderer read as Off).
#[must_use]
pub fn params(mode: i64) -> Option<[i32; 4]> {
    let mode = i32::try_from(mode).ok().filter(|m| (1..MODES.len() as i32).contains(m))?;
    Some([mode, 0, 0, 0])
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

struct ApiPasses<'m, 'a> {
    api: &'m mut ModApi<'a>,
}

impl PassHost for ApiPasses<'_, '_> {
    fn add(&mut self, params: [i32; 4]) -> ApiResult<u64> {
        self.api.post_pass_add(PostKind::ColourVision, POINT, ORDER, params)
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

/// Colour vision.
#[derive(Debug)]
pub struct ColourVision {
    manifest: Manifest,
    slot: PassSlot,
}

impl ColourVision {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest(), slot: PassSlot::default() }
    }

    fn update(&mut self, cx: &mut ModCx<'_>) -> ApiResult<()> {
        let mode = match cx.settings().get(KEY)? {
            SettingValue::Int(v) => v,
            _ => 0,
        };
        self.slot.apply(&mut ApiPasses { api: &mut cx.api }, params(mode))
    }
}

impl Default for ColourVision {
    fn default() -> Self {
        Self::new()
    }
}

/// The mod's manifest: no permission (its pass is a system mod's own), its one setting, on unless the player turns it
/// off.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Colour vision"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(&[]),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Owned(settings()),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

impl Mod for ColourVision {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.slot.forget();
        self.update(cx)?;
        Ok(())
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == KEY {
            // (a refused pass leaves the picture as it is; the next change tries again)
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
    Box::new(ColourVision::new())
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
    fn each_mode_and_off() {
        assert_eq!(params(0), None);
        assert_eq!(params(1), Some([1, 0, 0, 0]));
        assert_eq!(params(3), Some([3, 0, 0, 0]));
        assert_eq!(params(4), None);
        assert_eq!(params(-2), None);
    }

    #[test]
    fn the_slot_follows_the_row() {
        let mut host = Fake::default();
        let mut slot = PassSlot::default();
        slot.apply(&mut host, params(2)).unwrap();
        assert_eq!(host.passes, [(1, [2, 0, 0, 0])]);
        slot.apply(&mut host, params(3)).unwrap();
        assert_eq!(host.passes, [(1, [3, 0, 0, 0])]);
        host.passes.clear();
        slot.apply(&mut host, params(1)).unwrap();
        assert_eq!(host.passes, [(2, [1, 0, 0, 0])], "gone from under it: added again");
        slot.apply(&mut host, params(0)).unwrap();
        assert!(host.passes.is_empty() && slot.pass().is_none());
    }

    #[test]
    fn the_row_keeps_its_key() {
        let s = settings();
        assert_eq!(s.len(), 1);
        assert_eq!(s[0].key, KEY);
        assert_eq!(s[0].store, Store::Options);
        assert_eq!(s[0].section.heading, "accessibility");
    }
}
