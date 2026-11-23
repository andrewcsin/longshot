//! The RomFS as the game is served it: the host's file system asks the mods' layers (`content::layers`) before its
//! own index. These keep the C names the host's `nn_fs.c` and `romfs.c` call (they were `host/romfs_layers.c`'s), so
//! the host needs no change; `game.h`'s `game_romfs_resolve` and `game_romfs_opened` are the same under the
//! boundary's names. Also the damaged files' stand-ins (`hos_stand_in_damaged`, `nn_fs.c`'s OpenFile).

use core::ffi::{CStr, c_char, c_int, c_void};
use std::path::Path;

use content::layers::LAYERS;

/// A path the C handed over, `None` for null or text that is not UTF-8 (no RomFS path is).
///
/// # Safety
///
/// `p` must be null or a NUL-terminated string valid for the call.
unsafe fn arg<'a>(p: *const c_char) -> Option<&'a str> {
    if p.is_null() {
        return None;
    }
    // SAFETY: the caller's contract.
    unsafe { CStr::from_ptr(p) }.to_str().ok()
}

/// `path` into the caller's buffer, NUL-ended: `false` when it does not fit (or holds a NUL).
///
/// # Safety
///
/// `out` must be writable for `cap` bytes.
unsafe fn put(path: &Path, out: *mut c_char, cap: usize) -> bool {
    let s = path.to_string_lossy();
    let b = s.as_bytes();
    if out.is_null() || b.len() + 1 > cap || b.contains(&0) {
        return false;
    }
    // SAFETY: the caller's contract: cap bytes, and b.len() + 1 <= cap.
    unsafe {
        core::ptr::copy_nonoverlapping(b.as_ptr(), out.cast::<u8>(), b.len());
        *out.add(b.len()) = 0;
    }
    true
}

/// The host path of the top layer's copy of `rel` (what the game opens), when a mod's layer has one: 1 with it in
/// `out`, 0 the base's. Any thread; never blocks on a rebuild. Notes the open, for the reload of the map.
///
/// # Safety
///
/// `rel` must be null or NUL-terminated; `out` writable for `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hos_romfs_resolve(rel: *const c_char, out: *mut c_char, cap: usize) -> c_int {
    // SAFETY: the caller's contract.
    let Some(rel) = (unsafe { arg(rel) }) else { return 0 };
    match LAYERS.resolve(rel) {
        // SAFETY: the caller's contract.
        Some(p) => c_int::from(unsafe { put(&p, out, cap) }),
        None => 0,
    }
}

/// `game.h`'s name for [`hos_romfs_resolve`].
///
/// # Safety
///
/// As `hos_romfs_resolve`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_romfs_resolve(rel: *const c_char, out: *mut c_char, cap: usize) -> c_int {
    // SAFETY: the same contract.
    unsafe { hos_romfs_resolve(rel, out, cap) }
}

/// The host file a mod's layer serves for `rel` whole (a made file, a mod's own), without noting an open: 1, or 0.
///
/// # Safety
///
/// As `hos_romfs_resolve`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hos_romfs_file(rel: *const c_char, out: *mut c_char, cap: usize) -> c_int {
    // SAFETY: the caller's contract.
    let Some(rel) = (unsafe { arg(rel) }) else { return 0 };
    match LAYERS.file(rel) {
        // SAFETY: the caller's contract.
        Some(p) => c_int::from(unsafe { put(&p, out, cap) }),
        None => 0,
    }
}

/// What the host's folder listing calls for each entry the layers add.
pub type DirVisit = unsafe extern "C" fn(arg: *mut c_void, name: *const c_char, is_dir: c_int, size: u64);

/// The entries the mods' layers add to the folder `rel` that the base folder `base_dir` (null: none) does not
/// have, each given to `visit`: how many.
///
/// # Safety
///
/// `rel` and `base_dir` null or NUL-terminated; `visit` callable with `arg` for the call's length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hos_romfs_dir_extras(
    rel: *const c_char,
    base_dir: *const c_char,
    visit: Option<DirVisit>,
    arg_ptr: *mut c_void,
) -> c_int {
    // SAFETY: the caller's contract.
    let (Some(rel), Some(visit)) = ((unsafe { arg(rel) }), visit) else { return 0 };
    // SAFETY: the caller's contract.
    let base = unsafe { arg(base_dir) }.map(Path::new);
    let extras = LAYERS.dir_extras(rel, base);
    for e in &extras {
        let Ok(name) = std::ffi::CString::new(e.name.as_str()) else { continue };
        // SAFETY: the caller's contract; name lives for the call.
        unsafe { visit(arg_ptr, name.as_ptr(), c_int::from(e.is_dir), e.size) };
    }
    c_int::try_from(extras.len()).unwrap_or(c_int::MAX)
}

/// Whether the game opened `key` since its map began loading (the reload of the map): 1 or 0.
///
/// # Safety
///
/// `key` null or NUL-terminated.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn romfs_opened(key: *const c_char) -> c_int {
    // SAFETY: the caller's contract.
    (unsafe { arg(key) }).map_or(0, |k| c_int::from(LAYERS.opened(k)))
}

/// `game.h`'s name for [`romfs_opened`].
///
/// # Safety
///
/// As `romfs_opened`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_romfs_opened(key: *const c_char) -> c_int {
    // SAFETY: the same contract.
    unsafe { romfs_opened(key) }
}

// ---- the damaged files (host/nn_fs.c) ----

/// OpenFile's host path for a game file: one of the damaged textures of an incomplete dump becomes its whole stand-in
/// (`oot::fixes::damaged_files`): 1 with `path` rewritten, 0 left as it is. The calling thread's.
///
/// # Safety
///
/// `guest` null or NUL-terminated; `path` NUL-terminated and writable for `cap` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn hos_stand_in_damaged(guest: *const c_char, path: *mut c_char, cap: usize) -> c_int {
    // SAFETY: the caller's contract.
    let (Some(guest), Some(host)) = (unsafe { arg(guest) }, unsafe { arg(path) }) else { return 0 };
    if cap == 0 {
        return 0;
    }
    match oot::fixes::damaged_files::stand_in(guest, host, cap - 1) {
        Some(p) if p.len() < cap => {
            // SAFETY: the caller's contract; p fits with its NUL.
            unsafe { crate::options::put_text(&p, path, cap) };
            1
        }
        _ => 0,
    }
}
