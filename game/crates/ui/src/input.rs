//! What the renderer hands the UI each present (`MkwUi2Input`, `gpu/vk/ui2_draw.h`) and what the UI says back
//! (`MkwUi2Output`), and the same as plain Rust ([`Input`]) for the UI thread and the tests.

/// `MKW_UI2_NAV_*`: the menu's own actions, from the keys and the controller as the Insert menu reads them
/// (`gpu/vk/vk_menu_keys.h`): each bit set the present it was pressed (the renderer repeats a held one as the menu
/// does).
pub mod nav {
    /// Up (the arrow, the D-pad, the left stick).
    pub const UP: u32 = 1;
    /// Down.
    pub const DOWN: u32 = 2;
    /// Left.
    pub const LEFT: u32 = 4;
    /// Right.
    pub const RIGHT: u32 = 8;
    /// Confirm (Enter, the button A is bound to).
    pub const CONFIRM: u32 = 16;
    /// Back (Esc, B's button, a right click).
    pub const BACK: u32 = 32;
    /// The tab before (PageUp, the left shoulder).
    pub const TAB_PREV: u32 = 64;
    /// The tab after (PageDown, the right shoulder).
    pub const TAB_NEXT: u32 = 128;
    /// Delete: an input's default asked for (`onReset`).
    pub const RESET: u32 = 256;
}

/// `MKW_UI2_IN_*`: the input's own switches.
pub mod flag {
    /// The Insert menu is open: it has every input, the UI none.
    pub const MENU_OPEN: u32 = 1;
    /// The pointer is over the window's client area.
    pub const POINTER_IN: u32 = 2;
    /// The last input was the controller's (prompts show its glyphs; the focus ring shows).
    pub const PAD: u32 = 4;
    /// Shift held.
    pub const SHIFT: u32 = 8;
    /// Ctrl (Command) held.
    pub const CTRL: u32 = 16;
    /// The old UI (`vk_modui.cpp`) has a window with the focus: it keeps the input.
    pub const OLD_FOCUS: u32 = 32;
}

/// `MKW_UI2_OUT_*`: what the UI asks of the renderer after a present.
pub mod out {
    /// A window of the UI has the focus: the game and the old UI get no keys or controller (unless `PASS_INPUT`).
    pub const FOCUS: u32 = 1;
    /// A text field is being typed into: the window's text input (and the IME) on, `ime_rect` where.
    pub const TEXT: u32 = 2;
    /// The focused window leaves the game its keys and controller (`passInput`); its clicks are its own.
    pub const PASS_INPUT: u32 = 4;
    /// The pointer is over a window of the UI: a click there is the UI's.
    pub const POINTER_OVER: u32 = 8;
    /// Something animates (a caret, a drag, a scroll easing): tick again next present even with no input.
    pub const ANIMATING: u32 = 16;
}

/// `MKW_UI2_BUTTON_*`: the mouse's buttons.
pub mod button {
    /// The left one.
    pub const LEFT: u32 = 1;
    /// The right one.
    pub const RIGHT: u32 = 2;
    /// The middle one.
    pub const MIDDLE: u32 = 4;
}

/// `MkwUi2Input`: one present's input, the renderer's.
#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct InputC {
    /// `MKW_UI2_VERSION`.
    pub version: u32,
    /// [`flag`].
    pub flags: u32,
    /// The pointer, pixels of the target.
    pub pointer: [f32; 2],
    /// [`button`] held now.
    pub buttons: u32,
    /// Pressed since the last present.
    pub pressed: u32,
    /// Let go since the last present.
    pub released: u32,
    /// [`nav`] pressed (or repeated) this present.
    pub nav: u32,
    /// The wheel since the last present, lines (x, y; y up positive).
    pub wheel: [f32; 2],
    /// Seconds since the last present.
    pub dt: f32,
    /// The controller's glyphs: 0 keyboard, 1 Xbox, 2 PlayStation, 3 Switch, 4 Steam Deck.
    pub glyphs: u32,
    /// Keys pressed this present, Windows virtual-key codes (a `Keybind` waiting, a text field's editing keys).
    pub keys: *const u16,
    /// Text typed this present, UTF-8 (`ntext` bytes; not NUL-terminated).
    pub text: *const u8,
    /// The IME's composition now, UTF-8 (`ncompose` bytes; 0 none).
    pub compose: *const u8,
    /// How many keys.
    pub nkeys: u32,
    /// Text bytes.
    pub ntext: u32,
    /// Composition bytes.
    pub ncompose: u32,
    /// The caret inside the composition, bytes (-1: at its end).
    pub compose_caret: i32,
}

/// `MkwUi2Output`: what the UI asks of the renderer, as of the last tick done.
#[repr(C)]
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct OutputC {
    /// [`out`].
    pub flags: u32,
    /// Reserved, 0.
    pub pad: u32,
    /// The caret's box while typing (for the IME's candidates), pixels: left, top, right, bottom.
    pub ime_rect: [f32; 4],
}

/// One present's input, as the UI reads it.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Input {
    /// [`flag`].
    pub flags: u32,
    /// The pointer, pixels.
    pub pointer: [f32; 2],
    /// [`button`] held.
    pub buttons: u32,
    /// Pressed this present.
    pub pressed: u32,
    /// Let go this present.
    pub released: u32,
    /// [`nav`] this present.
    pub nav: u32,
    /// The wheel, lines.
    pub wheel: [f32; 2],
    /// Seconds since the last present.
    pub dt: f32,
    /// The controller's glyphs.
    pub glyphs: u32,
    /// Keys pressed, virtual-key codes.
    pub keys: Vec<u16>,
    /// Text typed.
    pub text: String,
    /// The IME's composition (empty: none), and its caret in bytes.
    pub compose: String,
    /// Likewise.
    pub compose_caret: Option<usize>,
}

impl Input {
    /// Nothing at all happened: no tick is needed for it.
    #[must_use]
    pub fn is_idle(&self, last: &Input) -> bool {
        self.pressed == 0
            && self.released == 0
            && self.nav == 0
            && self.wheel == [0.0, 0.0]
            && self.keys.is_empty()
            && self.text.is_empty()
            && self.compose == last.compose
            && self.pointer == last.pointer
            && self.buttons == last.buttons
            && self.flags == last.flags
    }

    /// Held: a [`flag`].
    #[must_use]
    pub fn has(&self, f: u32) -> bool {
        self.flags & f != 0
    }
}

/// Windows' virtual-key codes the UI reads itself.
pub mod vk {
    /// Backspace.
    pub const BACK: u16 = 0x08;
    /// Tab.
    pub const TAB: u16 = 0x09;
    /// Enter.
    pub const RETURN: u16 = 0x0D;
    /// Esc.
    pub const ESCAPE: u16 = 0x1B;
    /// End.
    pub const END: u16 = 0x23;
    /// Home.
    pub const HOME: u16 = 0x24;
    /// Left.
    pub const LEFT: u16 = 0x25;
    /// Up.
    pub const UP: u16 = 0x26;
    /// Right.
    pub const RIGHT: u16 = 0x27;
    /// Down.
    pub const DOWN: u16 = 0x28;
    /// Delete.
    pub const DELETE: u16 = 0x2E;
    /// A (with Ctrl: all).
    pub const A: u16 = 0x41;
    /// C (copy).
    pub const C: u16 = 0x43;
    /// V (paste).
    pub const V: u16 = 0x56;
    /// X (cut).
    pub const X: u16 = 0x58;
}
