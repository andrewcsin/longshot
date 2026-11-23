//! The host's services the game's Rust calls (host/game_host.h): guest memory (host/game_guest.c) and the options
//! (host/rx_backend.c). Declared once, here; the safe wrappers are what the game's crates call.
//!
//! A test of this crate has no host: its functions are stand-ins over a map of guest memory of its own.

#[cfg(not(test))]
use crate::Ctx;

#[cfg(not(test))]
unsafe extern "C" {
    /// The guest window's end (host/game_guest.c).
    safe fn hos_guest_end() -> u64;
    /// `size` bytes at `a`, as the lift's `recomp_load*`.
    ///
    /// # Safety
    ///
    /// `a` is checked first (aligned to `size`, inside the window) and `c` is the calling thread's own context.
    pub fn hos_guest_load(c: *mut Ctx, a: u64, size: u32) -> u64;
    /// `v` written at `a` as the lift's `recomp_store*`, its pages marked.
    ///
    /// # Safety
    ///
    /// As [`hos_guest_load`].
    pub fn hos_guest_store(c: *mut Ctx, a: u64, size: u32, v: u64);
    /// An option's value as the Insert menu has it, else `otherwise` (host/rx_backend.c).
    safe fn rx_option(id: i32, otherwise: i32) -> i32;
}

/// The guest window's end: an address below it is in the window.
pub fn guest_end() -> u64 {
    hos_guest_end()
}

/// The option `id`'s value (game/options.h's ids), else `otherwise`.
pub fn option(id: i32, otherwise: i32) -> i32 {
    rx_option(id, otherwise)
}

#[cfg(test)]
pub use fake::*;

#[cfg(test)]
mod fake {
    //! The host for this crate's tests: a guest window of 1 MB and a map of the bytes written into it.
    use crate::Ctx;
    use std::cell::RefCell;
    use std::collections::HashMap;

    thread_local! {
        static BYTES: RefCell<HashMap<u64, u8>> = RefCell::new(HashMap::new());
    }

    /// The stand-in window's end: 1 MB.
    pub fn hos_guest_end() -> u64 {
        1 << 20
    }

    /// The stand-in's read: the bytes written before, else 0.
    ///
    /// # Safety
    ///
    /// None needed by the stand-in; unsafe as the host's own is.
    pub unsafe fn hos_guest_load(_c: *mut Ctx, a: u64, size: u32) -> u64 {
        BYTES.with(|b| {
            let b = b.borrow();
            (0..u64::from(size)).fold(0, |v, i| v | u64::from(*b.get(&(a + i)).unwrap_or(&0)) << (8 * i))
        })
    }

    /// The stand-in's write, into its map.
    ///
    /// # Safety
    ///
    /// None needed by the stand-in; unsafe as the host's own is.
    pub unsafe fn hos_guest_store(_c: *mut Ctx, a: u64, size: u32, v: u64) {
        BYTES.with(|b| {
            let mut b = b.borrow_mut();
            for i in 0..u64::from(size) {
                b.insert(a + i, (v >> (8 * i)) as u8);
            }
        });
    }

    /// The stand-in's options: none set, every one its default.
    pub fn rx_option(_id: i32, otherwise: i32) -> i32 {
        otherwise
    }
}
