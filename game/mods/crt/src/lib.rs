//! CRT filter, a system mod: the finished picture, the game's HUD included, shown through one of four CRT filters
//! (ported from `gpu/vk/menu/crt.cpp`, #1633; the player's guide: docs/user/graphics-and-controls.md).
//!
//! The mod draws the filter itself, as an output effect of `longshot/gfx` (docs/modding/gfx.md#output-effects), the
//! same code a script mod's `gfx.outputEffect` reaches: two passes over the picture at present, after the window's
//! scaling, frame generation and the HUD, before Longshot's overlays. `effects/downsample.glsl` reduces the picture
//! into a virtual raster of the mod's size (240, 480 or 720 lines, at most half the output's height, as wide as its
//! aspect makes them; RGBA8, an area-weighted box), and the filter's shader (`effects/lottes.glsl`, `hyllian.glsl`,
//! `zfast.glsl`, the pinned libretro sources' adapters: third_party/crt_shaders) draws the output from it, sampled
//! nearest (zfast: linear) with an opaque-black edge. The shaders are compiled beside them by `Longshot.exe mod
//! shaders` and carried in the mod's code, checked as a script mod's are when the effect is made.
//!
//! Its two settings keep the Insert menu's keys, `crt_filter` and `crt_lines`, so players' `longshot_options.ini`
//! reads the same (they are why it is a Rust mod: a script mod's settings have no options-file line or Insert-menu
//! place). With the filter Off it holds no effect, so the renderer makes no pass nor image (the row's own promise). The
//! effect takes only the SDR picture (no `hdr`): with Expanded HDR it runs before the expansion, and while the game
//! presents its own HDR the renderer bypasses it; the mod reads that from `gfx.renderer()` each frame and says so in
//! the filter row's hint. Turning the mod off takes the effect away through the journal.

use std::sync::LazyLock;

use api::manifest::native;

use api::error::ApiResult;
use api::mods::{Manifest, Mod, ModCx, ModError};
use api::settings::SettingValue;
use api::value::Handle;
use serde_json::json;

/// The mod's id.
pub const ID: &str = "system/crt";

/// The CRT filter row's key.
pub const FILTER: &str = "crt_filter";
/// The CRT lines row's key.
pub const LINES: &str = "crt_lines";

/// Its place among the output effects: before the colour-vision correction (`sysmod-colour-vision`'s order 10),
/// which recolours what the CRT made, as the renderer ran them (the window scaling, then the present's correction).
pub const ORDER: i32 = -10;

/// The filters, as the row shows them (0 Off).
pub const FILTERS: [&str; 5] = ["Off", "Lottes aperture grille", "Lottes consumer TV", "Hyllian Fast", "zfast CRT"];
/// The virtual raster's lines, as the row shows them.
pub const LINE_CHOICES: [&str; 3] = ["240", "480", "720"];
/// The raster's lines, by the row's value.
pub const RASTER_LINES: [u32; 3] = [240, 480, 720];

/// The filter row's hints while the game presents its own HDR (`gfx.renderer().nativeHdr`): the filter is bypassed,
/// as the Insert menu's CRT row said (gpu/vk/menu/crt.cpp).
pub const BYPASSED_HINTS: [&str; 5] =
    ["Off: no extra CRT passes or image allocations.", BYPASSED, BYPASSED, BYPASSED, BYPASSED];
const BYPASSED: &str =
    "Bypassed: the game is presenting Native HDR (PQ). The saved CRT choice is kept; SDR and Expanded HDR can use it.";

/// The shaders the mod carries, by path: each `effects/*.glsl` and the `.glsl.spv` `Longshot.exe mod shaders` made.
pub const SHADERS: [(&str, &[u8]); 8] = [
    ("effects/downsample.glsl", include_bytes!("../effects/downsample.glsl")),
    ("effects/downsample.glsl.spv", include_bytes!("../effects/downsample.glsl.spv")),
    ("effects/lottes.glsl", include_bytes!("../effects/lottes.glsl")),
    ("effects/lottes.glsl.spv", include_bytes!("../effects/lottes.glsl.spv")),
    ("effects/hyllian.glsl", include_bytes!("../effects/hyllian.glsl")),
    ("effects/hyllian.glsl.spv", include_bytes!("../effects/hyllian.glsl.spv")),
    ("effects/zfast.glsl", include_bytes!("../effects/zfast.glsl")),
    ("effects/zfast.glsl.spv", include_bytes!("../effects/zfast.glsl.spv")),
];

/// What the rows ask for: the filter (1 to 4) and the lines (0 to 2), `None` with the filter Off. A value outside the
/// row's range reads as the row's first, as the C++ row's text did.
#[must_use]
pub fn wanted(filter: i64, lines: i64) -> Option<(u32, usize)> {
    let filter = u32::try_from(filter).ok().filter(|f| (1..FILTERS.len() as u32).contains(f))?;
    let lines = usize::try_from(lines).ok().filter(|l| *l < LINE_CHOICES.len()).unwrap_or(0);
    Some((filter, lines))
}

/// The output effect for a filter and its lines (`gfx.outputEffect`'s options): the raster, then the filter, as the
/// renderer's CRT pass drew them (style: the filter row's value, which the Lottes shader reads as its flat or curved
/// profile).
#[must_use]
pub fn options(filter: u32, lines: usize) -> serde_json::Value {
    let (shader, sampled) = match filter {
        1 | 2 => ("effects/lottes.glsl", "nearest"),
        3 => ("effects/hyllian.glsl", "nearest"),
        _ => ("effects/zfast.glsl", "linear"),
    };
    let lines = RASTER_LINES.get(lines).copied().unwrap_or(RASTER_LINES[0]);
    json!({
        "passes": [
            { "shader": "effects/downsample.glsl", "size": { "lines": lines, "maxScale": 0.5 }, "format": "rgba8" },
            { "shader": shader, "inputs": [{ "filter": sampled, "edge": "black" }], "params": { "style": filter } },
        ],
        "order": ORDER,
    })
}

/// The CRT filter.
#[derive(Debug)]
pub struct Crt {
    manifest: Manifest,
    /// Its effect, and what it was made for.
    effect: Option<(Handle, (u32, usize))>,
    /// The game presents its own HDR, as the hints say now.
    bypassed: bool,
}

impl Crt {
    /// The mod, not started.
    #[must_use]
    pub fn new() -> Self {
        Self { manifest: manifest(), effect: None, bypassed: false }
    }

    fn update(&mut self, cx: &mut ModCx<'_>) -> ApiResult<()> {
        let want = wanted(int(cx, FILTER)?, int(cx, LINES)?);
        if self.effect.map(|(_, w)| w) == want {
            return Ok(());
        }
        if let Some((h, _)) = self.effect.take() {
            cx.api.gfx().release(h);
        }
        if let Some((filter, lines)) = want {
            let h = cx.api.gfx().output_effect(&options(filter, lines), &SHADERS)?;
            self.effect = Some((h, (filter, lines)));
        }
        Ok(())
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

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json")).expect("game/mods/crt/mod.json is a built-in mod's manifest").manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

impl Mod for Crt {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.effect = None;
        self.bypassed = false;
        self.update(cx)?;
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        // (the renderer bypasses the filter while the game presents its own HDR: the row says so)
        let bypassed = cx.api.gfx().renderer().native_hdr;
        if bypassed != self.bypassed {
            self.bypassed = bypassed;
            let _ = cx.settings().set_hints(FILTER, bypassed.then_some(&BYPASSED_HINTS[..]));
        }
    }

    fn setting_changed(&mut self, cx: &mut ModCx<'_>, key: &str) {
        if key == FILTER || key == LINES {
            // (a refused effect leaves the picture unfiltered; the next change tries again)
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
    Box::new(Crt::new())
}

#[cfg(test)]
mod tests {
    use super::*;
    use api::settings::{SettingKind, Store};

    #[test]
    fn off_makes_no_effect() {
        assert_eq!(wanted(0, 2), None);
        assert_eq!(wanted(5, 0), None, "past the last filter: the row's first, Off");
        assert_eq!(wanted(-1, 0), None);
        assert_eq!(wanted(1, 0), Some((1, 0)));
        assert_eq!(wanted(4, 2), Some((4, 2)));
        assert_eq!(wanted(3, 9), Some((3, 0)), "past the last raster: 240");
    }

    #[test]
    fn each_filter_is_the_raster_then_its_shader() {
        for (filter, shader, sampled) in [
            (1, "effects/lottes.glsl", "nearest"),
            (2, "effects/lottes.glsl", "nearest"),
            (3, "effects/hyllian.glsl", "nearest"),
            (4, "effects/zfast.glsl", "linear"),
        ] {
            let o = options(filter, 1);
            let p = &o["passes"];
            assert_eq!(p[0]["shader"], "effects/downsample.glsl");
            assert_eq!(p[0]["size"], json!({ "lines": 480, "maxScale": 0.5 }), "half the output's height at most");
            assert_eq!(p[0]["format"], "rgba8", "the raster kept as the renderer kept it");
            assert_eq!(p[1]["shader"], shader);
            assert_eq!(p[1]["inputs"], json!([{ "filter": sampled, "edge": "black" }]));
            assert_eq!(p[1]["params"]["style"], filter);
            assert_eq!(o["order"], ORDER);
            assert!(o.get("hdr").is_none(), "the SDR picture only: bypassed while the game presents its own HDR");
        }
        assert_eq!(options(1, 7)["passes"][0]["size"]["lines"], 240);
    }

    #[test]
    fn its_shaders_are_in_the_template_and_compiled_from_their_sources() {
        for pair in SHADERS.chunks(2) {
            let [(glsl, src), (spv, words)] = pair else { panic!("pairs") };
            assert_eq!(format!("{glsl}.spv"), *spv);
            let w: Vec<u32> = words.chunks_exact(4).map(|c| u32::from_le_bytes([c[0], c[1], c[2], c[3]])).collect();
            let info = api::spirv::check(&w).unwrap_or_else(|e| panic!("{glsl}: {e}"));
            let kept = info.source.as_deref().map(|s| s.replace("\r\n", "\n"));
            assert_eq!(kept.as_deref(), Some(String::from_utf8_lossy(src).replace("\r\n", "\n").as_str()), "{glsl}");
            assert_eq!(info.inputs, 1, "{glsl}: the picture or the raster alone");
            let names: Vec<&str> = info.params.iter().map(|p| p.name.as_str()).collect();
            if glsl.ends_with("downsample.glsl") {
                assert_eq!(names, ["OutputSize"]);
            } else {
                assert_eq!(names, ["SourceSize", "OutputSize", "style"], "{glsl}");
            }
        }
    }

    #[test]
    fn the_bypass_hints_are_a_line_a_filter() {
        assert_eq!(BYPASSED_HINTS.len(), FILTERS.len());
        let SettingKind::Choice { hints, .. } = &manifest().settings[0].kind else { panic!("a choice") };
        assert_eq!(hints[0], BYPASSED_HINTS[0], "Off's own line kept");
        assert!(BYPASSED_HINTS[1..].iter().all(|h| h.starts_with("Bypassed: the game is presenting Native HDR")));
    }

    #[test]
    fn the_rows_keep_their_keys() {
        let s = manifest().settings.into_owned();
        let keys: Vec<&str> = s.iter().map(|d| d.key.as_ref()).collect();
        assert_eq!(keys, [FILTER, LINES]);
        assert!(s.iter().all(|d| d.store == Store::Options && d.preset_exempt && d.legacy_id.is_none()));
        assert_eq!(s[1].shown_if.as_deref(), Some(FILTER), "lines only with a filter on");
        let SettingKind::Choice { choices, hints } = &s[0].kind else { panic!("a choice") };
        assert_eq!(choices.len(), hints.len());
        assert_eq!(choices.as_ref(), FILTERS, "the filters are the code's");
        let SettingKind::Choice { choices, .. } = &s[1].kind else { panic!("a choice") };
        assert_eq!(choices.as_ref(), LINE_CHOICES, "the rasters are the code's");
        assert_eq!(manifest().settings.len(), 2);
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
        let keys: [&str; 2] = [FILTER, LINES];
        assert_eq!(native::keys(&n.manifest), keys);
    }
}
