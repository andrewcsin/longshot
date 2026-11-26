//! The game's settings and the renderer, #2434 (`MkwVkRenderer` version 71, `host/rx_backend.c`): the typed snapshot
//! the game hands over ([`apply`], `game/settings_abi.h`, [`crate::settings_abi`]) and what only the renderer knows,
//! its capabilities ([`capabilities`]) and its status ([`status`]), `game/settings_caps.h` mirrored here.
//!
//! With the feature `fake` the renderer is a stand-in: [`apply`] keeps the last snapshot ([`fake_applied`]), and the
//! capabilities and the status are a test's ([`fake_set`]).

use crate::settings_abi::LsSettings;

/// `LS_CAPS_LAYOUT`: moves on with any change of [`LsCapabilities`] or [`LsRendererStatus`].
pub const CAPS_LAYOUT: u32 = 3;
/// `LS_CAPS_SIZES`: the output sizes, at most.
pub const CAPS_SIZES: usize = 64;
/// `LS_CAPS_NAMES`: the monitors and the GPUs, at most.
pub const CAPS_NAMES: usize = 8;
/// `LS_CAPS_NAME_BYTES`: a name's bytes, its NUL included.
pub const CAPS_NAME_BYTES: usize = 128;

/// The capabilities' bits, `LS_CAP_*`, by name: the names `api::settings::decl::CAPABILITIES` lists, in its order.
pub const CAP_NAMES: [&str; 20] = [
    "dlss",
    "dlaa",
    "fsr3",
    "fsr4",
    "fsr4Aa",
    "xess",
    "xessAa",
    "dlssFg",
    "builtinFg",
    "fsr3Fg",
    "framegen",
    "hdr",
    "reflex",
    "antiLag",
    "intel",
    "presentQueue",
    "gyro",
    "nfc",
    "microphone",
    "laptop",
];

/// `LsSize`: an output size.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct LsSize {
    /// Its width.
    pub w: u16,
    /// Its height.
    pub h: u16,
    /// 1: the monitor's own size.
    pub monitors: u8,
    /// (0)
    pub reserved: [u8; 3],
}

/// `LsCapabilities` (`game/settings_caps.h`): what this PC can run.
#[repr(C)]
#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(missing_docs, reason = "each field is game/settings_caps.h's, which says what it holds")]
pub struct LsCapabilities {
    pub size: u32,
    pub layout: u32,
    pub generation: u64,
    pub has: u32,
    pub vendor: u32,
    pub vram_mb: u32,
    pub refresh_mhz: u32,
    pub framegen_most: u8,
    pub auto_tier: u8,
    pub auto_upscaler: u8,
    pub auto_resolution: u8,
    pub n_sizes: u16,
    pub n_monitors: u16,
    pub n_gpus: u16,
    pub reserved2: u16,
    pub sizes: [LsSize; CAPS_SIZES],
    pub monitors: [[u8; CAPS_NAME_BYTES]; CAPS_NAMES],
    pub gpus: [[u8; CAPS_NAME_BYTES]; CAPS_NAMES],
}

impl Default for LsCapabilities {
    fn default() -> Self {
        Self {
            size: u32::try_from(std::mem::size_of::<Self>()).unwrap_or(u32::MAX),
            layout: CAPS_LAYOUT,
            generation: 0,
            has: 0,
            vendor: 0,
            vram_mb: 0,
            refresh_mhz: 0,
            framegen_most: 0,
            auto_tier: 0,
            auto_upscaler: 0,
            auto_resolution: 0,
            n_sizes: 0,
            n_monitors: 0,
            n_gpus: 0,
            reserved2: 0,
            sizes: [LsSize::default(); CAPS_SIZES],
            monitors: [[0; CAPS_NAME_BYTES]; CAPS_NAMES],
            gpus: [[0; CAPS_NAME_BYTES]; CAPS_NAMES],
        }
    }
}

impl LsCapabilities {
    /// Whether it has the capability of that name ([`CAP_NAMES`]); false for a name it does not know.
    #[must_use]
    pub fn has(&self, name: &str) -> bool {
        CAP_NAMES.iter().position(|n| *n == name).is_some_and(|i| (self.has >> i) & 1 == 1)
    }

    /// The output sizes the renderer offers after the game's own, smallest first.
    #[must_use]
    pub fn sizes(&self) -> &[LsSize] {
        &self.sizes[..usize::from(self.n_sizes).min(CAPS_SIZES)]
    }

    /// The monitors' names.
    #[must_use]
    pub fn monitors(&self) -> Vec<String> {
        names(&self.monitors, self.n_monitors)
    }

    /// The GPUs' names, in the GPU device row's order.
    #[must_use]
    pub fn gpus(&self) -> Vec<String> {
        names(&self.gpus, self.n_gpus)
    }
}

/// The first `n` of the names, each up to its NUL, read as UTF-8 (a byte that is not: replaced).
fn names(list: &[[u8; CAPS_NAME_BYTES]; CAPS_NAMES], n: u16) -> Vec<String> {
    list.iter()
        .take(usize::from(n).min(CAPS_NAMES))
        .map(|b| {
            let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
            String::from_utf8_lossy(&b[..end]).into_owned()
        })
        .collect()
}

/// `LsRendererStatus` (`game/settings_caps.h`): what the renderer does now.
#[repr(C)]
#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(missing_docs, reason = "each field is game/settings_caps.h's, which says what it holds")]
pub struct LsRendererStatus {
    pub size: u32,
    pub layout: u32,
    pub upscaler: u8,
    pub memory_tier: u8,
    pub measured_tier: u8,
    pub render_thread: u8,
    pub hdr_native: u8,
    pub vibration: u8,
    pub menu_open: u8,
    pub input_held: u8,
    pub dynres: u8,
    pub native_zstd: u8,
    pub render_state: u8,
    pub dynres_scale: i32,
    pub jitter: [i32; 3],
    pub preview_seconds: i32,
    pub question: i32,
    pub mic_state: i32,
    pub mic_levels: [i32; 2],
}

impl Default for LsRendererStatus {
    fn default() -> Self {
        Self {
            size: u32::try_from(std::mem::size_of::<Self>()).unwrap_or(u32::MAX),
            layout: CAPS_LAYOUT,
            upscaler: 0,
            memory_tier: 0,
            measured_tier: 0,
            render_thread: 0,
            hdr_native: 0,
            vibration: 0,
            menu_open: 0,
            input_held: 0,
            dynres: 0,
            native_zstd: 0,
            render_state: 0,
            dynres_scale: 0,
            jitter: [0; 3],
            preview_seconds: 0,
            question: 0,
            mic_state: 0,
            mic_levels: [0; 2],
        }
    }
}

/// The game's settings handed to the renderer: `now` as the game holds them, `at_start` as this run started with
/// them (a setting that applies at the next start is read from it). True: taken; false: no renderer, one before
/// version 71, or a snapshot of another layout.
pub fn apply(now: &LsSettings, at_start: &LsSettings) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: both point at whole snapshots for the call's length; the renderer copies what it reads.
        unsafe { crate::ffi::rx_settings_apply(now, at_start) == 1 }
    }
    #[cfg(feature = "fake")]
    {
        let _ = at_start;
        *fake::lock(&fake::APPLIED) = Some(now.clone());
        true
    }
}

/// What this PC can run; `None` with no renderer, or before the card is chosen.
#[must_use]
pub fn capabilities() -> Option<LsCapabilities> {
    #[cfg(not(feature = "fake"))]
    {
        let mut out = LsCapabilities::default();
        // SAFETY: out is a whole LsCapabilities the renderer fills.
        let ok = unsafe { crate::ffi::rx_capabilities(&raw mut out) } == 1;
        (ok && out.layout == CAPS_LAYOUT).then_some(out)
    }
    #[cfg(feature = "fake")]
    {
        fake::lock(&fake::CAPS).clone()
    }
}

/// Whether the Insert menu is open or the mods' UI holds the game's input (`input_held`, as the renderer's option 1
/// said it), from [`status`]; that option where the renderer gives no status (the fake game's).
#[must_use]
pub fn menu_open() -> bool {
    #[cfg(not(feature = "fake"))]
    {
        status().map_or_else(|| crate::options::renderer(1, 0) != 0, |s| s.input_held != 0)
    }
    #[cfg(feature = "fake")]
    {
        // (the fake game's menu opens by its option, whatever status a test gives)
        crate::options::renderer(1, 0) != 0
    }
}

/// What the renderer does now; `None` with no renderer.
#[must_use]
pub fn status() -> Option<LsRendererStatus> {
    #[cfg(not(feature = "fake"))]
    {
        let mut out = LsRendererStatus::default();
        // SAFETY: out is a whole LsRendererStatus the renderer fills.
        let ok = unsafe { crate::ffi::rx_renderer_status(&raw mut out) } == 1;
        (ok && out.layout == CAPS_LAYOUT).then_some(out)
    }
    #[cfg(feature = "fake")]
    {
        fake::lock(&fake::STATUS).clone()
    }
}

/// (the stand-in renderer: a test sets what it reports) The capabilities and the status [`capabilities`] and
/// [`status`] give.
#[cfg(feature = "fake")]
pub fn fake_set(caps: Option<LsCapabilities>, status: Option<LsRendererStatus>) {
    *fake::lock(&fake::CAPS) = caps;
    *fake::lock(&fake::STATUS) = status;
}

/// (the stand-in renderer) The last snapshot [`apply`] handed over.
#[cfg(feature = "fake")]
#[must_use]
pub fn fake_applied() -> Option<LsSettings> {
    fake::lock(&fake::APPLIED).clone()
}

#[cfg(feature = "fake")]
mod fake {
    use std::sync::{Mutex, MutexGuard, PoisonError};

    use super::{LsCapabilities, LsRendererStatus, LsSettings};

    pub(super) static APPLIED: Mutex<Option<LsSettings>> = Mutex::new(None);
    pub(super) static CAPS: Mutex<Option<LsCapabilities>> = Mutex::new(None);
    pub(super) static STATUS: Mutex<Option<LsRendererStatus>> = Mutex::new(None);

    pub(super) fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
        m.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const CAPS_H: &str = include_str!("../../../settings_caps.h");

    /// The struct's fields in `settings_caps.h`, in order, as `(type, name)`.
    fn c_fields(name: &str) -> Vec<(String, String)> {
        let start = CAPS_H.find(&format!("typedef struct {name} {{")).unwrap();
        let end = start + CAPS_H[start..].find(&format!("}} {name};")).unwrap();
        let mut out = Vec::new();
        for line in CAPS_H[start..end].lines().skip(1) {
            let code = line.split("/*").next().unwrap_or("").trim().trim_end_matches(';');
            let Some((ty, names)) = code.split_once(' ') else { continue };
            for n in names.split(',') {
                let n = n.trim();
                let n = n.split('[').next().unwrap_or(n);
                out.push((ty.to_owned(), n.to_owned()));
            }
        }
        out
    }

    #[test]
    fn the_mirrors_are_the_headers_structs() {
        let names = |v: Vec<(String, String)>| v.into_iter().map(|(_, n)| n).collect::<Vec<_>>();
        assert_eq!(
            names(c_fields("LsCapabilities")),
            [
                "size",
                "layout",
                "generation",
                "has",
                "vendor",
                "vram_mb",
                "refresh_mhz",
                "framegen_most",
                "auto_tier",
                "auto_upscaler",
                "auto_resolution",
                "n_sizes",
                "n_monitors",
                "n_gpus",
                "reserved2",
                "sizes",
                "monitors",
                "gpus"
            ]
        );
        assert_eq!(
            names(c_fields("LsRendererStatus")),
            [
                "size",
                "layout",
                "upscaler",
                "memory_tier",
                "measured_tier",
                "render_thread",
                "hdr_native",
                "vibration",
                "menu_open",
                "input_held",
                "dynres",
                "native_zstd",
                "render_state",
                "dynres_scale",
                "jitter",
                "preview_seconds",
                "question",
                "mic_state",
                "mic_levels"
            ]
        );
        assert_eq!(std::mem::size_of::<LsSize>(), 8);
        assert_eq!(
            std::mem::size_of::<LsCapabilities>(),
            44 + 8 * CAPS_SIZES + 2 * CAPS_NAMES * CAPS_NAME_BYTES + 4,
            "C's padding to 8"
        );
        assert_eq!(std::mem::size_of::<LsRendererStatus>(), 60);
        assert!(CAPS_H.contains(&format!("#define LS_CAPS_LAYOUT {CAPS_LAYOUT}u")));
        assert!(CAPS_H.contains(&format!("#define LS_CAPS_SIZES {CAPS_SIZES} ")));
    }

    #[test]
    fn each_capabilitys_bit_is_its_place_in_the_list() {
        let bits: Vec<&str> = CAPS_H.lines().filter_map(|l| l.trim().strip_prefix("LS_CAP_")).collect();
        assert_eq!(bits.len(), CAP_NAMES.len());
        for (i, (line, name)) in bits.iter().zip(CAP_NAMES).enumerate() {
            assert!(line.ends_with(&format!("= 1u << {i},")), "{line}");
            let c: String = name
                .chars()
                .flat_map(|c| if c.is_ascii_uppercase() { vec!['_', c] } else { vec![c.to_ascii_uppercase()] })
                .collect();
            assert!(line.starts_with(&format!("{c} ")), "{line}: {name}");
        }
        let mut caps = LsCapabilities { has: 1 << 11, ..LsCapabilities::default() };
        assert!(caps.has("hdr") && !caps.has("dlss") && !caps.has("nothing"));
        caps.n_gpus = 1;
        caps.gpus[0][..3].copy_from_slice(b"RTX");
        assert_eq!(caps.gpus(), ["RTX"]);
    }
}
