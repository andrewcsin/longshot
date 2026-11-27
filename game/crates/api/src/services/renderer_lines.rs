//! The renderer's rows' lines the game words from the renderer's state (#2434 f): HDR's "why SDR", Frame generation's
//! Auto with its maker, Frame generation by's "DLSS FG cannot run" and "paused", the NFC Scan row's, the weak laptop's
//! Applied, and the game's own upscaler's line with why DLSS, FSR 4 and XeSS are not offered. The renderer gives each
//! as a number (`LsRendererStatus`); its English is the old renderer rows', kept to the letter, so the menu mod's
//! strings files (keyed by English) translate it as they did.

use host_sys::settings_link::{LsCapabilities, LsRendererStatus, c_text};
use serde_json::{Value as J, json};

use super::settings_host::text_json;

/// A text with values (`{ key, vars }`).
fn with(key: &str, vars: Vec<J>) -> J {
    json!({ "key": key, "vars": vars })
}

/// `vk_framegen.h FgMaker`.
const FG_BUILT_IN: u8 = 1;
const FG_FSR3: u8 = 3;
const FG_DLSS_PAUSED: u8 = 4;

/// `vk_dlss.h FgSkip`.
const FG_SKIP_OFF: u8 = 1;
const FG_SKIP_DEVICE: u8 = 2;
const FG_SKIP_START: u8 = 3;
const FG_SKIP_TOO_MANY: u8 = 4;
const FG_SKIP_INPUTS: u8 = 5;
const FG_SKIP_REFUSED: u8 = 6;
const FG_SKIP_NOT_BUILT: u8 = 7;
/// (`FG_SKIP_COUNT`: Frame generation's Auto, which DLSS FG does not make)
const FG_SKIP_AUTO: u8 = 8;
/// `LsRendererStatus.fg_unavailable`'s bit: `RX_VK_DLSS_FG=1` chooses DLSS FG for the run.
const FG_FORCED: u8 = 0x80;

/// HDR's line when the picture stays SDR (`vk_internal.h HdrSdrWhy`, 1 on).
const HDR_SDR: [&str; 4] = [
    "The picture stays SDR: the graphics driver offers no HDR output (no VK_EXT_swapchain_colorspace).",
    "The picture stays SDR: HDR is off for this display in Windows' display settings.",
    "The picture stays SDR: Windows has HDR on, but the graphics driver offers the game no HDR output. Reinstall the \
     driver with a clean install, then restart the PC (longshot.magicbean.dev/help).",
    "The picture stays SDR: the display offers no HDR output. Is HDR on in the display settings?",
];

/// Why DLSS does not run here (`vk_dlss.h DlssWhy`, 1 on).
const DLSS_WHY: [&str; 6] = [
    "DLSS and DLAA: not in this build (built without NVIDIA's DLSS SDK, see the readme).",
    "DLSS and DLAA: off for this run (RX_VK_DLSS=0).",
    "DLSS and DLAA: need an NVIDIA RTX GPU.",
    "DLSS and DLAA: need a newer NVIDIA driver.",
    "DLSS and DLAA: DLSS's runtime was not found (the game folder's ngx folder, see the readme).",
    "DLSS and DLAA: NVIDIA's NGX on Linux loads DLSS's runtime only from a folder named in ASCII (see the readme).",
];

const PAUSED: &str = "DLSS FG paused: the game's own menus, movies and loading screens draw no 3D to make frames from, so \
                      only the game's own frames show.";

/// HDR's line: on (`value` not 0) with the picture SDR, why; `None` otherwise (its choice's own line).
pub(super) fn hdr_hint(value: i64, s: &LsRendererStatus) -> Option<J> {
    let why = usize::from(s.hdr_sdr_why);
    (value != 0 && why != 0).then(|| text_json(HDR_SDR[why.clamp(1, HDR_SDR.len()) - 1]))
}

/// Frame generation's text at Auto (`mode` 1): who makes its frames now, `None` otherwise.
pub(super) fn framegen_text(mode: i64, s: &LsRendererStatus) -> Option<J> {
    (mode == 1)
        .then_some(match s.fg_maker {
            FG_FSR3 => Some("Auto (FSR 3.1 FG)"),
            FG_BUILT_IN => Some("Auto (Built-in FG)"),
            _ => None,
        })
        .flatten()
        .map(text_json)
}

/// Why DLSS FG does not make the frames (`FgSkip`, [`FG_SKIP_AUTO`] Frame generation's Auto).
fn skip_text(why: u8, most: u8) -> Option<J> {
    Some(text_json(match why {
        FG_SKIP_OFF => "DLSS Frame Generation is turned off for this run (RX_VK_DLSS_FG=0).",
        FG_SKIP_DEVICE => "NVIDIA DLSS does not run on this GPU.",
        FG_SKIP_START => {
            "NVIDIA's runtime did not start DLSS Frame Generation: it needs an RTX 40 or newer, and nvngx_dlssg.dll in \
             the game's ngx folder (the builder's NVIDIA DLSS tick)."
        }
        FG_SKIP_TOO_MANY => {
            return Some(with(
                "Its runtime makes %u made frames at most: a lower Frame generation, or a newer nvngx_dlssg.dll.",
                vec![json!(most.max(1))],
            ));
        }
        FG_SKIP_INPUTS => {
            "No picture from a temporal Upscaler to make them from: NVIDIA DLSS or DLAA, or AMD FSR, on the Upscaler \
             row. The game's own menus have none."
        }
        FG_SKIP_REFUSED => "NGX refused its frames.",
        FG_SKIP_NOT_BUILT => "This build has no NVIDIA DLSS (the builder's NVIDIA DLSS tick).",
        FG_SKIP_AUTO => "DLSS Frame Generation makes a fixed 2x and up, not Frame generation's Auto.",
        _ => return None,
    }))
}

/// Frame generation by's line at `by` (0 DLSS FG, 1 Built-in, 2 FSR 3.1) with Frame generation at `mode` (0 Off, 1
/// Auto, 2 Fixed): where DLSS FG cannot run this run, why; with `RX_VK_DLSS_FG=1`, that it chooses; at DLSS FG with
/// another making the frames now, why, or that it is paused. `None`: the choice's own line.
pub(super) fn framegen_by_hint(by: i64, mode: i64, s: &LsRendererStatus) -> Option<J> {
    let forced = s.fg_unavailable & FG_FORCED != 0;
    let cannot = s.fg_unavailable & !FG_FORCED;
    if by == 1 && !forced {
        return None;
    }
    if cannot != 0 {
        let dlss = usize::from(s.dlss_why);
        let text = if cannot == FG_SKIP_DEVICE && (1..=DLSS_WHY.len()).contains(&dlss) {
            text_json(DLSS_WHY[dlss - 1])
        } else {
            skip_text(cannot, s.fg_most)?
        };
        return Some(with("DLSS FG cannot run: %s", vec![text]));
    }
    if forced {
        return Some(with("%s is set: it chooses for this run.", vec![json!("RX_VK_DLSS_FG=1")]));
    }
    if by != 0 {
        return None;
    }
    let maker = if mode >= 1 { s.fg_maker } else { 0 };
    if maker == FG_DLSS_PAUSED {
        return Some(text_json(PAUSED));
    }
    if maker != FG_BUILT_IN && maker != FG_FSR3 {
        return None;
    }
    let why = if mode == 1 { FG_SKIP_AUTO } else { s.fg_skip };
    Some(with("Not DLSS FG now: %s", vec![skip_text(why, s.fg_most)?]))
}

/// The NFC Scan row's line: what the scan is doing, or did (`host/nn_nfp.c` SCAN_*); `None` before any.
pub(super) fn nfc_scan_hint(s: &LsRendererStatus) -> Option<J> {
    const LOOKING: &str = "Hold the tag to the controller: on the logo in the middle of a Switch 2 Pro Controller, for \
                           up to ten seconds.";
    Some(text_json(match s.nfc_scan {
        1 => LOOKING,
        2 => {
            return Some(with(
                "Saved as \"%s\": it is in the NFC tag row's list now. The launcher's NFC page renames it.",
                vec![json!(c_text(&s.nfc_scan_name))],
            ));
        }
        3 => "No tag was found in ten seconds. Hold it flat on the controller's logo and scan again.",
        4 => "That tag was read, but it is not a figure's tag: nothing was saved.",
        5 => "No Switch 2 Pro Controller over USB: plug it in, with Steam and any bridge program closed.",
        6 => "The tag could not be read, or its file could not be written. Scan again.",
        _ => return None,
    }))
}

/// Set up for a weak laptop's text once applied this run.
pub(super) fn laptop_text(s: &LsRendererStatus) -> Option<J> {
    (s.laptop_applied != 0).then(|| text_json("Applied"))
}

/// The Upscaler's line at the game's own network (`hint` its own): with why DLSS, FSR 4 and XeSS are not offered,
/// as the capabilities say them (`upscaler_why`, each `""` when offered or not in the build).
pub(super) fn game_upscaler_hint(hint: J, caps: &LsCapabilities) -> J {
    caps.upscaler_why()
        .iter()
        .filter(|w| !w.is_empty())
        .fold(hint, |line, why| with("%s %s", vec![line, text_json(why)]))
}

/// Threaded rendering's line while the environment chooses for the run (`RX_VK_ASYNC` the render thread, else
/// `RX_VK_RECORDER` the recorder; `set` says whether a variable is set), `None` otherwise (its choice's own line,
/// its declaration's hints).
pub(super) fn threaded_env_hint(set: impl Fn(&str) -> bool) -> Option<J> {
    ["RX_VK_ASYNC", "RX_VK_RECORDER"]
        .into_iter()
        .find(|k| set(k))
        .map(|k| with("%s is set: it chooses for this run.", vec![json!(k)]))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn status() -> LsRendererStatus {
        LsRendererStatus::default()
    }
    fn key(j: &J) -> &str {
        j["key"].as_str().expect("a key")
    }

    #[test]
    fn hdr_says_why_the_picture_stays_sdr() {
        let mut s = status();
        assert_eq!(hdr_hint(1, &s), None, "HDR runs");
        s.hdr_sdr_why = 2;
        assert_eq!(hdr_hint(0, &s), None, "HDR is off");
        assert_eq!(
            hdr_hint(1, &s),
            Some(text_json("The picture stays SDR: HDR is off for this display in Windows' display settings."))
        );
        s.hdr_sdr_why = 9;
        assert!(key(&hdr_hint(2, &s).expect("a line")).starts_with("The picture stays SDR: the display offers"));
    }

    #[test]
    fn framegen_auto_names_its_maker() {
        let mut s = status();
        s.fg_maker = FG_FSR3;
        assert_eq!(framegen_text(1, &s), Some(text_json("Auto (FSR 3.1 FG)")));
        assert_eq!(framegen_text(2, &s), None, "Fixed");
        s.fg_maker = FG_BUILT_IN;
        assert_eq!(framegen_text(1, &s), Some(text_json("Auto (Built-in FG)")));
        s.fg_maker = 2;
        assert_eq!(framegen_text(1, &s), None, "DLSS FG: Auto alone");
    }

    #[test]
    fn framegen_by_says_why_dlss_fg_cannot_run_or_is_paused() {
        let mut s = status();
        assert_eq!(framegen_by_hint(0, 2, &s), None, "DLSS FG makes them");
        s.fg_maker = FG_DLSS_PAUSED;
        assert_eq!(framegen_by_hint(0, 2, &s), Some(text_json(PAUSED)));
        s.fg_maker = FG_FSR3;
        s.fg_skip = FG_SKIP_TOO_MANY;
        s.fg_most = 3;
        let now = framegen_by_hint(0, 2, &s).expect("not now");
        assert_eq!(key(&now), "Not DLSS FG now: %s");
        assert_eq!(now["vars"][0]["vars"][0], json!(3));
        let auto = framegen_by_hint(0, 1, &s).expect("auto");
        assert_eq!(
            auto["vars"][0],
            text_json("DLSS Frame Generation makes a fixed 2x and up, not Frame generation's Auto.")
        );
        s.fg_unavailable = FG_SKIP_DEVICE;
        s.dlss_why = 3;
        let off = framegen_by_hint(0, 2, &s).expect("cannot");
        assert_eq!(key(&off), "DLSS FG cannot run: %s");
        assert_eq!(off["vars"][0], text_json("DLSS and DLAA: need an NVIDIA RTX GPU."));
        assert_eq!(framegen_by_hint(1, 2, &s), None, "Built-in FG chosen");
        s.fg_unavailable = FG_SKIP_OFF;
        assert_eq!(
            framegen_by_hint(2, 2, &s).expect("off")["vars"][0],
            text_json("DLSS Frame Generation is turned off for this run (RX_VK_DLSS_FG=0).")
        );
        s.fg_unavailable = FG_FORCED;
        assert_eq!(key(&framegen_by_hint(1, 2, &s).expect("forced")), "%s is set: it chooses for this run.");
    }

    #[test]
    fn the_nfc_scan_says_what_it_did() {
        let mut s = status();
        assert_eq!(nfc_scan_hint(&s), None);
        s.nfc_scan = 3;
        assert_eq!(
            nfc_scan_hint(&s),
            Some(text_json("No tag was found in ten seconds. Hold it flat on the controller's logo and scan again."))
        );
        s.nfc_scan = 2;
        s.nfc_scan_name[..5].copy_from_slice(b"Epona");
        let saved = nfc_scan_hint(&s).expect("saved");
        assert!(key(&saved).starts_with("Saved as \"%s\""));
        assert_eq!(saved["vars"][0], json!("Epona"));
    }

    #[test]
    fn the_weak_laptop_says_applied() {
        let mut s = status();
        assert_eq!(laptop_text(&s), None);
        s.laptop_applied = 1;
        assert_eq!(laptop_text(&s), Some(text_json("Applied")));
    }

    #[test]
    fn the_games_upscaler_says_why_xess_is_not_offered() {
        let mut caps = LsCapabilities::default();
        let own = text_json("The game's own network.");
        assert_eq!(game_upscaler_hint(own.clone(), &caps), own, "every one offered");
        let xess = b"Intel XeSS: off for this run (RX_VK_XESS=0).";
        caps.upscaler_why[2][..xess.len()].copy_from_slice(xess);
        let line = game_upscaler_hint(own.clone(), &caps);
        assert_eq!(line, with("%s %s", vec![own, text_json("Intel XeSS: off for this run (RX_VK_XESS=0).")]));
    }

    #[test]
    fn threaded_rendering_says_the_environment_chooses() {
        assert_eq!(threaded_env_hint(|_| false), None);
        let line = threaded_env_hint(|k| k == "RX_VK_RECORDER").expect("set");
        assert_eq!(line, with("%s is set: it chooses for this run.", vec![json!("RX_VK_RECORDER")]));
        assert_eq!(threaded_env_hint(|_| true).expect("both")["vars"][0], json!("RX_VK_ASYNC"), "the first named");
    }
}
