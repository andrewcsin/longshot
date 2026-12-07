/// The game's language as the player chose it (`"en-US"`, `"fr"` ...); `"en-US"` when the host has none.
#[must_use]
pub fn game_language() -> String {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: the host's static string, or null.
        crate::host_str(unsafe { crate::ffi::hos_game_language() })
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "en-US".to_owned())
    }
    #[cfg(feature = "fake")]
    {
        "en-US".to_owned()
    }
}

/// The language the player chose, as the host read it at the start: the id of a game language a mod adds when it is
/// one (`"en-US-x-retold"`), else [`game_language`]'s.
#[must_use]
pub fn game_language_id() -> String {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: the host's static string, or null.
        crate::host_str(unsafe { crate::ffi::hos_game_language_id() })
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "en-US".to_owned())
    }
    #[cfg(feature = "fake")]
    {
        "en-US".to_owned()
    }
}

/// Every movie's totals this session (the performance summary's five numbers).
#[must_use]
pub fn movie_stats() -> [i64; 5] {
    #[cfg(not(feature = "fake"))]
    {
        let mut out = [0i64; 5];
        // SAFETY: out holds the five numbers the host writes.
        unsafe { crate::ffi::hos_movie_stats(out.as_mut_ptr()) };
        out
    }
    #[cfg(feature = "fake")]
    {
        [0; 5]
    }
}

/// The widescreen picture's size as `(w, h)`, `(0, 0)` for none (16:9): the host's `hos_wide_out`, set at the start.
#[must_use]
pub fn wide_out() -> (u32, u32) {
    #[cfg(not(feature = "fake"))]
    let v = {
        // SAFETY: a host global read atomically.
        unsafe { crate::ffi::hos_wide_out.load(core::sync::atomic::Ordering::Relaxed) }
    };
    #[cfg(feature = "fake")]
    let v = 0u64;
    #[allow(clippy::cast_possible_truncation, reason = "the two words of h << 32 | w")]
    ((v & 0xffff_ffff) as u32, (v >> 32) as u32)
}

/// The sun's shadow size past 3072 the render targets' pool has room for (host/nn_applet.c, host/shadow_res.h),
/// 0 for none.
#[must_use]
pub fn shadow_res_granted() -> u32 {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a host global read atomically.
        unsafe { crate::ffi::hos_shadow_res_granted.load(core::sync::atomic::Ordering::Relaxed) }
    }
    #[cfg(feature = "fake")]
    {
        0
    }
}

/// `"<release> (source <fingerprint>)"`.
#[must_use]
pub fn version() -> String {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: the host's static string.
        crate::host_str(unsafe { crate::ffi::hos_version() }).unwrap_or_default()
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::version()
    }
}

/// [`version`] as the host's own static C string, for a C caller (the renderer's performance summary); a static
/// stand-in in the fake host, so a build with it links no host.
#[must_use]
pub fn version_c() -> *const core::ffi::c_char {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: a plain call; the host returns its static string.
        unsafe { crate::ffi::hos_version() }
    }
    #[cfg(feature = "fake")]
    {
        c"0.0.0 (source test)".as_ptr()
    }
}

/// The stamp of the builder that built the game (host/version.c's `hos_build_stamp`): its channel's `hello` says it,
/// and the builder that starts the game refuses another's. Empty with none (and in the fake host).
#[must_use]
pub fn build_stamp() -> String {
    #[cfg(not(feature = "fake"))]
    {
        // SAFETY: the host's static string.
        crate::host_str(unsafe { crate::ffi::hos_build_stamp() }).unwrap_or_default()
    }
    #[cfg(feature = "fake")]
    {
        String::new()
    }
}

/// Where the game's main module is in guest memory.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct MainImage {
    /// Its guest address; 0 when the build has no main.
    pub base: u64,
    /// Its size in bytes.
    pub size: u64,
    /// The end of its code (compiled by the lift, never read from guest memory); its read-only data starts there.
    pub code_end: u64,
}

/// The game's main module.
#[must_use]
pub fn main_image() -> MainImage {
    #[cfg(not(feature = "fake"))]
    {
        use core::sync::atomic::Ordering::Relaxed;
        // SAFETY: the host's globals, set when the game module loads (before the game side starts), read as atomics.
        unsafe {
            MainImage {
                base: crate::ffi::hos_main_base.load(Relaxed),
                size: crate::ffi::hos_main_size.load(Relaxed),
                code_end: crate::ffi::hos_main_code_end.load(Relaxed),
            }
        }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::main_image()
    }
}

// Published once, at game_init (`switches::apply`), on the host's main thread before any guest thread runs; read
// without a lock by hooks on every thread. Unset reads as unknown.
#[cfg(not(feature = "fake"))]
static EXEFS_WRITES: std::sync::OnceLock<Option<Box<[(u64, u64)]>>> = std::sync::OnceLock::new();

/// Publish a build's sorted, disjoint patch intervals in guest coordinates, or unknown (`None`, also for a list that is
/// not sorted and disjoint). The game publishes once, at its start: a later call is ignored (the stand-in host takes
/// every call, for tests).
pub fn set_exefs_writes(ranges: Option<Vec<(u64, u64)>>) {
    let ranges = ranges.filter(|v| v.iter().all(|&(lo, hi)| lo < hi) && v.windows(2).all(|w| w[0].1 <= w[1].0));
    #[cfg(feature = "fake")]
    crate::fake::set_patch_ranges(ranges);
    #[cfg(not(feature = "fake"))]
    {
        let _ = EXEFS_WRITES.set(ranges.map(Vec::into_boxed_slice));
    }
}

/// Whether any build-time ExeFS patch could write a byte in these (address, length) spans: `None` (unknown) before the
/// list is published, when the build left none (`exefs_ranges.txt`), or when a span wraps. No lock: a hook may ask on every
/// call.
#[must_use]
pub fn exefs_overlaps(spans: &[(u64, u64)]) -> Option<bool> {
    #[cfg(feature = "fake")]
    {
        crate::fake::with_patch_ranges(|writes| overlap(writes?, spans))
    }
    #[cfg(not(feature = "fake"))]
    {
        overlap(EXEFS_WRITES.get()?.as_deref()?, spans)
    }
}

/// Whether any of `spans` (address, length) meets one of `writes` (sorted, disjoint `[lo, hi)`); `None` when a span
/// wraps. An empty span meets nothing.
fn overlap(writes: &[(u64, u64)], spans: &[(u64, u64)]) -> Option<bool> {
    for &(a, len) in spans {
        let end = a.checked_add(len)?;
        let i = writes.partition_point(|&(_, hi)| hi <= a);
        if len != 0 && writes.get(i).is_some_and(|&(lo, _)| lo < end) {
            return Some(true);
        }
    }
    Some(false)
}

/// The loaded image's span, every module the build loads (rtld, main, the subsdks, the sdk): `(base, end)`, `(0, 0)`
/// before the game module loads.
#[must_use]
pub fn image_span() -> (u64, u64) {
    #[cfg(not(feature = "fake"))]
    {
        use core::sync::atomic::Ordering::Relaxed;
        // SAFETY: the host's globals, set when the game module loads (before the game side starts), read as atomics.
        unsafe { (crate::ffi::hos_image_base.load(Relaxed), crate::ffi::hos_image_end.load(Relaxed)) }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::image_span()
    }
}

/// The game's main build id, in hex.
#[must_use]
pub fn build_id() -> String {
    #[cfg(not(feature = "fake"))]
    {
        // (the generated image's NUL-terminated array of hex digits, never written; its first character's address is
        // the array's: a raw pointer to a static is made safely)
        crate::host_str(&raw const crate::ffi::hos_main_build_id).unwrap_or_default()
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::build_id()
    }
}

#[cfg(test)]
mod overlap_tests {
    use super::overlap;

    #[test]
    fn a_span_meets_a_patch_when_they_share_a_byte() {
        let writes = [(0x100, 0x108), (0x200, 0x201)];
        // touching either end, inside, around: met
        for span in [(0x100, 1), (0x107, 1), (0xff, 2), (0x104, 2), (0xf0, 0x200), (0x200, 1), (0x1ff, 2)] {
            assert_eq!(overlap(&writes, &[span]), Some(true), "{span:x?}");
        }
        // just before, just after, between, past the last, empty: not met
        for span in [(0xf8, 8), (0x108, 8), (0x108, 0xf8), (0x201, 0x100), (0x104, 0), (0, 0)] {
            assert_eq!(overlap(&writes, &[span]), Some(false), "{span:x?}");
        }
        // any of several
        assert_eq!(overlap(&writes, &[(0, 0x10), (0x1f0, 0x20)]), Some(true));
        assert_eq!(overlap(&writes, &[(0, 0x10), (0x108, 0x10)]), Some(false));
        // no patch, no span
        assert_eq!(overlap(&[], &[(0x100, 8)]), Some(false));
        assert_eq!(overlap(&writes, &[]), Some(false));
        // a span that wraps: unknown, not "not met"
        assert_eq!(overlap(&writes, &[(u64::MAX, 2)]), None);
        assert_eq!(overlap(&writes, &[(0x100, 1), (u64::MAX, 2)]), Some(true));
    }
}
