//! The game's cursor held in its window for it (build_driver::channel's `clip_cursor`). Windows confines the cursor to a
//! rectangle with `ClipCursor`, which needs the window station's `WINSTA_WRITEATTRIBUTES`: an AppContainer has none, so
//! the confined game's own call is refused (error 5) and the cursor runs onto the player's other monitors. The builder
//! clips it for the game, to the client area of the game's own window and only while that window is in front: the game
//! names no rectangle, so a game that was taken over can hold the cursor nowhere but over itself. The clip is let go
//! when the game asks, and when its channel ends (the game gone, crashed or not).

use std::sync::atomic::{AtomicBool, Ordering};

/// Whether the builder holds a clip it made for the game.
static HELD: AtomicBool = AtomicBool::new(false);

/// The cursor clipped to the client area of process `pid`'s window in front (`on`), or a clip the builder made let go
/// (`!on`): whether a clip is held now, or why none could be made.
///
/// # Errors
///
/// The game not started, its window not in front, an empty client area or Windows' refusal, as a sentence.
pub fn clip(pid: u32, on: bool) -> Result<bool, String> {
    if !on {
        release();
        return Ok(false);
    }
    imp::clip(pid).map(|()| {
        HELD.store(true, Ordering::SeqCst);
        true
    })
}

/// A clip the builder made let go (the game's channel ended); nothing when it holds none, so another program's clip
/// stays.
pub fn release() {
    if HELD.swap(false, Ordering::SeqCst) {
        imp::unclip();
    }
}

#[cfg(windows)]
#[allow(unsafe_code)]
mod imp {
    use windows_sys::Win32::Foundation::RECT;
    use windows_sys::Win32::UI::HiDpi::{DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2, SetThreadDpiAwarenessContext};
    use windows_sys::Win32::UI::WindowsAndMessaging::{
        ClipCursor, GetForegroundWindow, GetWindowInfo, GetWindowThreadProcessId, WINDOWINFO,
    };

    /// The thread's DPI awareness the game's own (per monitor), so the client area and the clip are in the screen's
    /// real pixels on a scaled display; the thread's before put back when it goes.
    struct PerMonitor(windows_sys::Win32::UI::HiDpi::DPI_AWARENESS_CONTEXT);
    impl PerMonitor {
        fn new() -> Self {
            // SAFETY: a documented context constant; the call changes this thread's awareness alone.
            Self(unsafe { SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) })
        }
    }
    impl Drop for PerMonitor {
        fn drop(&mut self) {
            if !self.0.is_null() {
                // SAFETY: the context the thread had, which SetThreadDpiAwarenessContext returned.
                unsafe { SetThreadDpiAwarenessContext(self.0) };
            }
        }
    }

    pub(super) fn clip(pid: u32) -> Result<(), String> {
        if pid == 0 {
            return Err("the game has not started".into());
        }
        let _aware = PerMonitor::new();
        // SAFETY: no argument; a null window when none is in front.
        let window = unsafe { GetForegroundWindow() };
        let mut owner = 0u32;
        if !window.is_null() {
            // SAFETY: a window handle Windows just gave; one closed since leaves `owner` 0.
            unsafe { GetWindowThreadProcessId(window, &mut owner) };
        }
        if window.is_null() || owner != pid {
            return Err("the game's window is not in front".into());
        }
        // SAFETY: a zeroed WINDOWINFO with its size set, as GetWindowInfo asks; the window as above.
        let mut info: WINDOWINFO = unsafe { std::mem::zeroed() };
        info.cbSize = u32::try_from(std::mem::size_of::<WINDOWINFO>()).unwrap_or(0);
        // SAFETY: as above.
        if unsafe { GetWindowInfo(window, &mut info) } == 0 {
            return Err("the game's window could not be read".into());
        }
        let r: RECT = info.rcClient;
        if r.right <= r.left || r.bottom <= r.top {
            return Err("the game's window has no area".into());
        }
        // SAFETY: a rectangle on the stack, read during the call.
        if unsafe { ClipCursor(&r) } == 0 {
            return Err(format!("Windows refused the clip (error {})", std::io::Error::last_os_error()));
        }
        Ok(())
    }

    pub(super) fn unclip() {
        let _aware = PerMonitor::new();
        // SAFETY: a null rectangle lets the cursor go.
        unsafe { ClipCursor(std::ptr::null()) };
    }
}

#[cfg(not(windows))]
mod imp {
    pub(super) fn clip(_pid: u32) -> Result<(), String> {
        Err("the cursor is clipped for the game on Windows alone".into())
    }
    pub(super) fn unclip() {}
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_game_that_has_not_started_is_clipped_nowhere() {
        assert!(clip(0, true).is_err());
        assert!(!HELD.load(Ordering::SeqCst), "nothing held after a refusal");
    }

    #[test]
    fn letting_go_holds_nothing_and_touches_no_clip_it_did_not_make() {
        assert_eq!(clip(0, false), Ok(false));
        release();
        assert!(!HELD.load(Ordering::SeqCst));
    }

    #[cfg(windows)]
    #[test]
    fn another_program_s_window_in_front_is_never_clipped() {
        // (this test's own process is never the window in front's owner here: a pid no window has)
        assert!(clip(u32::MAX - 1, true).is_err());
        assert!(!HELD.load(Ordering::SeqCst));
    }
}
