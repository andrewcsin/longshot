//! `game/game.h`'s functions, `extern "C"`: what the game side gives the host and the renderer (game/DESIGN.md).
//!
//! This crate wires the others together: it starts the game side (`game_init`), runs its frame, and exports each
//! function the host's and the renderer's C call, each a thin layer over the crate that owns the work. It also
//! holds the compile-time list of the native system mods.
#![allow(unsafe_code)]

pub mod layout;
pub mod modtool;
pub mod post;
pub mod romfs;
pub mod tables;

/// Frees memory the game side handed to the host or the renderer (a JSON answer of the control bridge's).
///
/// # Safety
///
/// `p` must be null or a pointer this crate returned as one to free with `game_free`, not freed before.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_free(p: *mut core::ffi::c_void) {
    if !p.is_null() {
        // SAFETY: the caller's contract: p is a CString this crate turned into a raw pointer (into_raw).
        drop(unsafe { std::ffi::CString::from_raw(p.cast()) });
    }
}
