//! UI2 for the renderer (`game.h`'s `game_ui2_present`, `game_ui2_theme`, `game_ui2_font`; game/DESIGN.md, "The
//! mods' UI in Rust"): the UI thread (`game_ui::thread::UiThread`) made at the first use,
//! the main thread's batches sent to it ([`Sink`], `api::services::ui2::Ui2Sink`), and each present's input handed
//! over and the newest frame given back as `gpu/vk/ui2_draw.h`'s `MkwUi2Frame`.
//!
//! The frame stays in the thread's handle (behind one `Mutex`, taken for a copy of the input and a pointer swap), and
//! its C view (whose arrays the view owns) in a thread-local of the presenting thread, its one caller: both live
//! until the next present.

use core::ffi::c_int;
use std::cell::RefCell;
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use api::services::ui2::Ui2Sink;
use game_ui::core::Msg;
use game_ui::draw::{FrameC, FrameView};
use game_ui::events::Event;
use game_ui::input::{Input, InputC, Output, OutputC};
use game_ui::thread::UiThread;

fn thread() -> Option<&'static Mutex<UiThread>> {
    static T: OnceLock<Option<Mutex<UiThread>>> = OnceLock::new();
    T.get_or_init(|| match UiThread::spawn(host_sys::run::thread_background) {
        Ok(t) => {
            host_sys::log::info("mods: UI2: its thread runs");
            Some(Mutex::new(t))
        }
        Err(e) => {
            host_sys::log::warn(&format!("mods: UI2: its thread could not be made ({e}): no UI2"));
            None
        }
    })
    .as_ref()
}

/// The main thread's way to UI2: none while it is off.
#[must_use]
pub fn sink() -> Option<Arc<dyn Ui2Sink>> {
    Some(Arc::new(Sink) as Arc<dyn Ui2Sink>)
}

/// [`Ui2Sink`] over the UI thread.
#[derive(Debug)]
pub struct Sink;

impl Ui2Sink for Sink {
    fn send(&self, m: Msg) {
        if let Some(t) = thread() {
            t.lock().unwrap_or_else(PoisonError::into_inner).send(m);
        }
    }

    fn take_events(&self) -> (Vec<Event>, u64) {
        thread().map_or_else(|| (Vec::new(), 0), |t| t.lock().unwrap_or_else(PoisonError::into_inner).take_events())
    }
}

thread_local! {
    /// The frame's C view the renderer reads until its next present (the presenting thread's alone).
    static VIEW: RefCell<Option<FrameView>> = const { RefCell::new(None) };
    /// What the UI asked, whose texts the output's C view points into until the next present.
    static ASKED: RefCell<Output> = RefCell::new(Output::default());
}

/// `n` items of `p`, or none for a null or empty one.
///
/// # Safety
///
/// `p` is null or points to `n` readable `T`s that live while the slice is used.
unsafe fn slice<'a, T>(p: *const T, n: u32) -> &'a [T] {
    if p.is_null() || n == 0 {
        return &[];
    }
    // SAFETY: the caller's: `p` points to `n` items.
    unsafe { std::slice::from_raw_parts(p, n as usize) }
}

/// The renderer's input as the UI reads it.
///
/// # Safety
///
/// `c`'s pointers are null or point to their counts' bytes or keys.
unsafe fn input_of(c: &InputC) -> Input {
    // SAFETY: the caller's.
    let (keys, text, compose, host_mod) = unsafe {
        (slice(c.keys, c.nkeys), slice(c.text, c.ntext), slice(c.compose, c.ncompose), slice(c.host_mod, c.nhost_mod))
    };
    let host = (c.host_surface != 0 && !host_mod.is_empty()).then(|| {
        let mod_id = String::from_utf8_lossy(host_mod).into_owned();
        // (the Insert menu's body: the engine's fallback page in system/menu's place while it has one)
        let fallback = (c.host_surface == 1 && crate::menu_fallback::MENU_MODS.contains(&mod_id.as_str()))
            .then(|| crate::menu_fallback::ID.to_owned());
        game_ui::core::Host {
            rect: c.host_rect,
            mod_id,
            surface: c.host_surface,
            bar: (c.bar_rect[2] > c.bar_rect[0] && c.bar_rect[3] > c.bar_rect[1]).then_some(c.bar_rect),
            fallback,
        }
    });
    Input {
        flags: c.flags,
        pointer: c.pointer,
        buttons: c.buttons,
        pressed: c.pressed,
        released: c.released,
        nav: c.nav,
        wheel: c.wheel,
        dt: c.dt,
        glyphs: c.glyphs,
        keys: keys.to_vec(),
        text: String::from_utf8_lossy(text).into_owned(),
        compose: String::from_utf8_lossy(compose).into_owned(),
        compose_caret: usize::try_from(c.compose_caret).ok(),
        host,
        taken: (c.flags & game_ui::input::flag::TAKEN != 0).then_some(c.taken),
    }
}

/// One present: its input handed to the UI thread and the newest frame given back (the renderer's until its next
/// call), and what the UI asks of the renderer in `out`. Null while UI2 is off or before its first frame. The thread
/// that presents, one caller.
///
/// # Safety
///
/// `input` is null or a valid `MkwUi2Input` (its arrays as its counts say), `out` null or writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_ui2_present(
    input: *const InputC,
    width: u32,
    height: u32,
    out: *mut OutputC,
) -> *const FrameC {
    let Some(t) = thread() else { return std::ptr::null() };
    // SAFETY: the caller's: null or a valid input.
    let inp = unsafe { input.as_ref() }.map_or_else(Input::default, |c| {
        // SAFETY: the caller's: its arrays as its counts say.
        unsafe { input_of(c) }
    });
    let mut g = t.lock().unwrap_or_else(PoisonError::into_inner);
    let (frame, o) = g.present(inp, width, height);
    let view = frame.map(game_ui::draw::Frame::view);
    drop(g);
    let c = ASKED.with(|a| {
        let mut a = a.borrow_mut();
        *a = o;
        a.c()
    });
    if !out.is_null() {
        // SAFETY: the caller's: writable. Its texts point into ASKED, kept until the next call.
        unsafe { out.write(c) };
    }
    VIEW.with(|v| {
        let mut v = v.borrow_mut();
        *v = view;
        v.as_ref().map_or(std::ptr::null(), FrameView::as_ptr)
    })
}

/// The Menu theme the tokens resolve against (0 Modern dark, 1 Classic). Any thread.
#[unsafe(no_mangle)]
pub extern "C" fn game_ui2_theme(theme: c_int) {
    if let Some(t) = thread() {
        t.lock().unwrap_or_else(PoisonError::into_inner).send(Msg::Theme(theme));
    }
}

/// A font the renderer has, for the UI's fallbacks; the bytes copied. Any thread.
///
/// # Safety
///
/// `data` is null or points to `len` readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_ui2_font(data: *const u8, len: usize) {
    if data.is_null() || len == 0 || len > 64 << 20 {
        return;
    }
    let Some(t) = thread() else { return };
    // SAFETY: the caller's: `len` readable bytes.
    let bytes = unsafe { std::slice::from_raw_parts(data, len) }.to_vec();
    t.lock().unwrap_or_else(PoisonError::into_inner).send(Msg::Font(bytes));
}
