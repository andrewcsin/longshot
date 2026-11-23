//! What the game binary's `longshot mod` commands call of the game side (the mod tool's natives, `host/modtool`).

use core::ffi::{CStr, c_char, c_int};
use std::path::Path;

/// `longshot mod format <dir> [--check]`: the mod's JavaScript and TypeScript formatted (the crate `mod-format`), its
/// lines printed to the standard output and error; the command's exit code (0, 1 not formatted or failed, 2 the
/// options could not be read).
///
/// # Safety
///
/// `dir` must be null or a NUL-terminated UTF-8 path.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_mod_format(dir: *const c_char, check: c_int) -> c_int {
    if dir.is_null() {
        return 2;
    }
    // SAFETY: the caller's contract.
    let Ok(dir) = unsafe { CStr::from_ptr(dir) }.to_str() else { return 2 };
    mod_format::command(Path::new(dir), check != 0)
}
