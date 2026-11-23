//! Host calls the game side needs that `host-sys` does not mirror yet, declared here until it does (each is the C the
//! host already has, but `hos_game_language`, which `host/nn_applet.c` exports for this). Under `cfg(test)` each is a
//! stand-in, so the crate's tests link without the host.
//!
//! To move into `host-sys` (and `host/game_host.h`) when the boundary lands: `hos_zs_read`, `hos_fs_save_root`,
//! `hos_fs_save_end`, `hos_mem_region`, `hos_game_language`, `hos_movie_stats` (which `game_host.h` declares already),
//! `hos_wide_keep_mask` (the same).

use core::ffi::{c_char, c_int};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};

#[cfg(not(test))]
mod ffi {
    use core::ffi::{c_char, c_int};

    unsafe extern "C" {
        /// host/zs.c: a host file read and decoded whole (with the game's zstd dictionaries), at most `limit` bytes
        /// decoded (malloc'd, freed with `host_sys::mem::free_host`; `*n` its size); null when none, larger, or not zstd.
        pub fn hos_zs_read(path: *const c_char, n: *mut usize, limit: usize) -> *mut u8;
        /// host/nn_fs.c: the save folder's host path, held until `hos_fs_save_end`: 1, or 0 before the game mounted it.
        pub fn hos_fs_save_root(out: *mut c_char, cap: usize) -> c_int;
        /// host/nn_fs.c: lets go of what `hos_fs_save_root` held.
        pub fn hos_fs_save_end();
        /// host/hos_mem.c: the class of guest memory `[addr, addr + size)` is wholly in (1 the image, 2 the system
        /// region, 3 the heap, 4 an address region), 0 when it is not wholly mapped.
        pub fn hos_mem_region(addr: u64, size: u64) -> c_int;
        /// host/nn_applet.c: the game's language as the player chose it (`"en-US"`, `"fr"` ...).
        pub fn hos_game_language() -> *const c_char;
        /// host/nn_video.c: every movie's totals this session, for the performance summary (five numbers).
        pub fn hos_movie_stats(out: *mut i64);
        /// host/hos_main.c: the screens kept whole, as the renderer's Ultrawide menus row (or `HOS_WIDE_KEEP`) set it
        /// at this present (`host_wide_menus`, before `hos_wide_ui_tick`). A C `volatile uint32_t`.
        pub static hos_wide_keep_mask: u32;
    }
}

/// `hos_mem_region`'s classes.
pub mod region {
    /// The game's image.
    pub const IMAGE: i32 = 1;
    /// Longshot's own objects.
    pub const SYSTEM: i32 = 2;
    /// The heap.
    pub const HEAP: i32 = 3;
    /// An address region the game mapped.
    pub const REGION: i32 = 4;
}

/// Where the guest heap starts (`HOS_HEAP_BASE`, host/hos.h).
pub const HEAP_BASE: u64 = 0x10_0000_0000;

static CONFINED: AtomicBool = AtomicBool::new(false);

/// Whether the host's sandbox confines the game (the host says so through `game_set_confined`).
#[must_use]
pub fn confined() -> bool {
    CONFINED.load(Ordering::Relaxed)
}

/// The host's sandbox confines the game (1) or not (0): a player's script mod starts only in a confined game, or with
/// `HOS_SANDBOX=0`. Any thread, before or after `game_init`; not confined until it is called.
#[unsafe(no_mangle)]
pub extern "C" fn game_set_confined(on: c_int) {
    CONFINED.store(on != 0, Ordering::Relaxed);
}

/// A host file read and decoded whole (a `.zs` file of a mod's layer), at most `limit` bytes.
#[must_use]
pub fn zs_read_file(path: &Path, limit: usize) -> Option<Vec<u8>> {
    #[cfg(not(test))]
    {
        let p = std::ffi::CString::new(path.to_string_lossy().as_bytes()).ok()?;
        let mut n = 0usize;
        // SAFETY: a NUL-terminated path and a local; the host returns null or a malloc'd buffer of n bytes.
        let data = unsafe { ffi::hos_zs_read(p.as_ptr(), &raw mut n, limit) };
        if data.is_null() {
            return None;
        }
        // SAFETY: data holds n bytes the host allocated; copied, then freed with the host's free.
        let out = unsafe { core::slice::from_raw_parts(data, n) }.to_vec();
        // SAFETY: data came from the host's allocator and is not used again.
        unsafe { host_sys::mem::free_host(data.cast()) };
        Some(out)
    }
    #[cfg(test)]
    {
        std::fs::read(path).ok().filter(|d| d.len() <= limit)
    }
}

/// The save folder's last part (the user id), `None` before the game mounted its saves (storage's `save_user`).
#[must_use]
pub fn save_user() -> Option<String> {
    #[cfg(not(test))]
    {
        let mut buf = [0 as c_char; 1024];
        // SAFETY: a buffer of its own size; the host NUL-terminates what it writes.
        if unsafe { ffi::hos_fs_save_root(buf.as_mut_ptr(), buf.len()) } == 0 {
            return None;
        }
        // (only the name is wanted: held on, the game's next save open would wait for it for ever)
        // SAFETY: a plain call, after a hos_fs_save_root that returned 1.
        unsafe { ffi::hos_fs_save_end() };
        // SAFETY: NUL-terminated by the host.
        let root = unsafe { core::ffi::CStr::from_ptr(buf.as_ptr()) }.to_string_lossy().replace('\\', "/");
        last_part(&root)
    }
    #[cfg(test)]
    {
        None
    }
}

/// A path's last part, its trailing slashes dropped.
#[must_use]
pub fn last_part(path: &str) -> Option<String> {
    let t = path.trim_end_matches('/');
    let last = t.rsplit('/').next().unwrap_or(t);
    (!last.is_empty()).then(|| last.to_owned())
}

/// The class of guest memory `[addr, addr + size)` is wholly in ([`region`]), 0 when not wholly mapped.
#[must_use]
pub fn mem_region(addr: u64, size: u64) -> i32 {
    #[cfg(not(test))]
    {
        // SAFETY: a value call; the host checks the range under its own lock.
        unsafe { ffi::hos_mem_region(addr, size) }
    }
    #[cfg(test)]
    {
        let _ = (addr, size);
        0
    }
}

/// The game's language (`"en-US"` ...), `"en-US"` when the host says none.
#[must_use]
pub fn game_language() -> String {
    #[cfg(not(test))]
    {
        // SAFETY: the host's static string, or null.
        let p = unsafe { ffi::hos_game_language() };
        if p.is_null() {
            return "en-US".into();
        }
        // SAFETY: NUL-terminated, static.
        let s = unsafe { core::ffi::CStr::from_ptr(p) }.to_string_lossy().into_owned();
        if s.is_empty() { "en-US".into() } else { s }
    }
    #[cfg(test)]
    {
        "en-US".into()
    }
}

/// Every movie's totals this session, for the performance summary (`hos_movie_stats`); zeros in tests.
#[must_use]
pub fn movie_stats() -> [i64; 5] {
    #[cfg(not(test))]
    {
        let mut out = [0i64; 5];
        // SAFETY: a buffer of the five numbers the host writes.
        unsafe { ffi::hos_movie_stats(out.as_mut_ptr()) };
        out
    }
    #[cfg(test)]
    {
        [0; 5]
    }
}

/// `"<release> (source <fingerprint>)"`, the host's static text (`hos_version`); a static stand-in in tests.
#[must_use]
pub fn version_text() -> *const c_char {
    #[cfg(not(test))]
    {
        // SAFETY: a plain call; the host returns its static string.
        unsafe { host_sys::ffi::hos_version() }
    }
    #[cfg(test)]
    {
        c"0.0.0 (source test)".as_ptr()
    }
}

/// The screens the renderer keeps whole at this present (`hos_wide_keep_mask`, bits as the widescreen mod's
/// `KEEP_*`); all five in tests.
#[must_use]
pub fn wide_keep_mask() -> u32 {
    #[cfg(not(test))]
    {
        // SAFETY: the host's word, written by the presenting thread (this one) before the tick; read as the C's
        // volatile is.
        unsafe { core::ptr::read_volatile(&raw const ffi::hos_wide_keep_mask) }
    }
    #[cfg(test)]
    {
        0x1f
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn the_save_folders_last_part_is_the_user() {
        assert_eq!(last_part("C:/game/user/save/0123abcd/").as_deref(), Some("0123abcd"));
        assert_eq!(last_part("abc").as_deref(), Some("abc"));
        assert_eq!(last_part("/"), None);
    }
}
