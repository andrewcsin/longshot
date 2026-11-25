//! Colour vision, a system mod: the picture recoloured for red-green or blue-yellow colour vision deficiency (ported
//! from `gpu/vk/menu/colour_vision.cpp`).
//!
//! The mod recolours the picture itself, as an output effect of `longshot/gfx` (docs/modding/gfx.md#output-effects),
//! the code a script mod's `gfx.outputEffect` reaches: one pass, `effects/correct.glsl` (compiled beside it by
//! `Longshot.exe mod shaders` and carried in the mod's code), at present after the CRT filter (`sysmod-crt`'s order -10)
//! and before Longshot's overlays. It takes nits (`hdr: true`): on the SDR picture it decodes the display's colours to
//! light, corrects them in Rec. 709 and encodes them again; while the game presents HDR it corrects the light in nits
//! (Rec. 2020) before PQ, as the renderer's HDR pass did, Native HDR included. Its param `mode` is the row's (1 Protan,
//! 2 Deutan, 3 Tritan), set in place when the row changes; Off holds no effect.
//!
//! Its setting keeps the Insert menu's key, `colour_vision`, so players' `longshot_options.ini` reads the same (why it
//! is a Rust mod: a script mod's settings have no options-file line or Insert-menu place). The renderer reads the same
//! setting for the Insert menu's own palette (`menu_colour_vision_mode`), which is drawn after every output effect.
//! Turning the mod off takes the effect away through the journal.

use std::sync::LazyLock;

use api::manifest::native;

use api::error::ApiResult;
use api::mods::{Manifest, Mod, ModCx, ModError};
use api::settings::SettingValue;
use api::value::Handle;
use serde_json::json;

/// The mod's id.
pub const ID: &str = "system/colour-vision";

/// The row's key.
pub const KEY: &str = "colour_vision";

/// Its place among the output effects: after the CRT filter (`sysmod-crt`'s -10), recolouring what was made.
pub const ORDER: i32 = 10;

/// The modes, as the row shows them (0 Off).
pub const MODES: [&str; 4] = ["Off", "Protan (red-green)", "Deutan (red-green)", "Tritan (blue-yellow)"];

/// The shaders the mod carries, by path: `effects/correct.glsl` and the `.glsl.spv` `Longshot.exe mod shaders` made.
pub const SHADERS: [(&str, &[u8]); 2] = [
    ("effects/correct.glsl", include_bytes!("../effects/correct.glsl")),
    ("effects/correct.glsl.spv", include_bytes!("../effects/correct.glsl.spv")),
];

/// The mode for the row's value, `None` for Off (and for a value outside the row's range, which the renderer read as
/// Off).
#[must_use]
pub fn mode_of(value: i64) -> Option<u32> {
    u32::try_from(value).ok().filter(|m| (1..MODES.len() as u32).contains(m))
}

/// The output effect for a mode (`gfx.outputEffect`'s options).
#[must_use]
pub fn options(mode: u32) -> serde_json::Value {
    json!({
        "passes": [{ "shader": "effects/correct.glsl", "params": { "mode": mode } }],
        "hdr": true,
        // (full floats: the correction takes small differences of large nits, which half floats lose in dark channels)
        "nitsFormat": "rgba32f",
        "order": ORDER,
    })
}

/// Colour vision.
#[derive(Debug)]
pub struct ColourVision {
    manifest: Manifest,
    /// Its effect, and the mode it has.
    effect: Option<(Handle, u32)>,
}

impl ColourVision {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest(), effect: None }
    }

    fn update(&mut self, cx: &mut ModCx<'_>) -> ApiResult<()> {
        let want = mode_of(match cx.settings().get(KEY)? {
            SettingValue::Int(v) => v,
            _ => 0,
        });
        match (self.effect, want) {
            (None, None) => {}
            (Some((h, _)), None) => {
                self.effect = None;
                cx.api.gfx().release(h);
            }
            (Some((h, now)), Some(m)) => {
                if now != m {
                    // (a mode is a param: the same effect, from the next frame)
                    if cx.api.gfx().set(h, &json!({ "mode": m })).is_ok() {
                        self.effect = Some((h, m));
                    } else {
                        cx.api.gfx().release(h);
                        self.effect = None;
                        self.effect = Some((cx.api.gfx().output_effect(&options(m), &SHADERS)?, m));
                    }
                }
            }
            (None, Some(m)) => self.effect = Some((cx.api.gfx().output_effect(&options(m), &SHADERS)?, m)),
        }
        Ok(())
    }
}

impl Default for ColourVision {
    fn default() -> Self {
        Self::new()
    }
}

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json"))
        .expect("game/mods/colour-vision/mod.json is a built-in mod's manifest")
        .manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

impl Mod for ColourVision {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.effect = None;
        self.update(cx)?;
        Ok(())
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == KEY {
            // (a refused effect leaves the picture as it is; the next change tries again)
            let _ = self.update(cx);
        }
    }

    fn stop(&mut self, _cx: &mut ModCx<'_>) {
        // (the journal takes the effect off after this)
        self.effect = None;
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
    use api::settings::Store;

    #[test]
    fn each_mode_and_off() {
        assert_eq!(mode_of(0), None);
        assert_eq!(mode_of(1), Some(1));
        assert_eq!(mode_of(3), Some(3));
        assert_eq!(mode_of(4), None);
        assert_eq!(mode_of(-2), None);
    }

    #[test]
    fn its_effect_is_one_pass_in_nits_after_the_crt() {
        let o = options(2);
        assert_eq!(o["passes"].as_array().map(Vec::len), Some(1));
        assert_eq!(o["passes"][0]["shader"], "effects/correct.glsl");
        assert_eq!(o["passes"][0]["params"]["mode"], 2);
        assert_eq!(o["hdr"], true, "corrected in nits while the game presents HDR, Native included");
        assert_eq!(o["order"], ORDER);
        assert_eq!(o["nitsFormat"], "rgba32f", "the nits in full floats, for PQ-code parity with the old pass");
    }

    // (after the CRT filter's, sysmod-crt's ORDER -10: it recolours what the CRT made)
    const _: () = assert!(ORDER > -10);

    #[test]
    fn its_shader_is_in_the_template_and_compiled_from_its_source() {
        let [(glsl, src), (spv, words)] = SHADERS;
        assert_eq!(format!("{glsl}.spv"), spv);
        let w: Vec<u32> = words.as_chunks::<4>().0.iter().map(|c| u32::from_le_bytes(*c)).collect();
        let info = api::spirv::check(&w).unwrap_or_else(|e| panic!("{glsl}: {e}"));
        let kept = info.source.as_deref().map(|s| s.replace("\r\n", "\n"));
        assert_eq!(kept.as_deref(), Some(String::from_utf8_lossy(src).replace("\r\n", "\n").as_str()));
        let names: Vec<&str> = info.params.iter().map(|p| p.name.as_str()).collect();
        assert_eq!(names, ["OutputSize", "hdr", "mode"]);
        assert_eq!(info.inputs, 1);
    }

    #[test]
    fn the_row_keeps_its_key() {
        let s = manifest().settings.into_owned();
        assert_eq!(s.len(), 1);
        assert_eq!(s[0].key, KEY);
        assert_eq!(s[0].store, Store::Options);
        assert_eq!(s[0].section.heading, "accessibility");
        assert!(
            matches!(&s[0].kind, api::settings::SettingKind::Choice { choices, .. } if choices.as_ref() == MODES),
            "the row's choices are the modes the effect takes"
        );
        assert!(manifest().permissions.contains(&"gfx.shader"), "its effect needs gfx.shader");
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
        let keys: [&str; 1] = [KEY];
        assert_eq!(native::keys(&n.manifest), keys);
    }
}
