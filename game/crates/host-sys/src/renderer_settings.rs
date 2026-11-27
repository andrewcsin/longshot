//! The Insert menu's settings as the renderer declares them (`MkwVkRenderer`'s `renderer_setting_*`, version 57; texts as keys and values since 70,
//! [`TEXT_SEP`];
//! `host/game_host.h`'s `rx_setting_*`): what the menu system mod (`game/mods/menu`, through `longshot/settings-host`) draws with the mods' UI.
//! The contract is `docs/dev/reference/settings-declarations.md`.
//!
//! [`list`] copies the declarations out whole (they are the renderer's until its generation has moved on twice);
//! [`state`] reads a row as it is now; [`set`], [`press`] and [`put_text`] change one, the renderer applying it. Every
//! call is a short one under the menu's lock: any thread.

use std::ffi::c_char;

/// What a declaration is (`MKWVK_SETTING_*`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    /// A tab of the strip.
    Tab,
    /// A page a [`Kind::Link`] opens.
    Page,
    /// A section's title.
    Heading,
    /// Off or on.
    Toggle,
    /// One of a list.
    Choice,
    /// A number in steps.
    Slider,
    /// An action.
    Button,
    /// Opens a page.
    Link,
    /// Typed text.
    Text,
    /// A line of text.
    Line,
    /// A control's inputs: two of the gamepad's, two keys and its toggle ([`Binding`]). [`set`] binds one
    /// ([`bind::value`]), [`press`] puts the control's defaults back.
    Binding,
    /// A question the menu asks of its own, not a row (Restart Needed, Keep changes?): its state shown while it waits,
    /// its text the question, its hint a line under it, its value the seconds left before it answers itself; [`text`]
    /// of [`dialog::TITLE`] its title, of 0 ..= `hi` its answers; [`set`] answers.
    Question,
}

/// Values for [`text`] beside a row's own (`MKWVK_TEXT_*`): the title and the yes button's text of the dialog a row's
/// `confirm` opens, and of a binding's question when its input is in use (`""`: the presenter's own).
pub mod dialog {
    /// The confirm dialog's title (a question's too).
    pub const TITLE: i32 = 0x7FFF_0001;
    /// Its yes button's text.
    pub const YES: i32 = 0x7FFF_0002;
    /// A binding's question's title.
    pub const SWAP_TITLE: i32 = 0x7FFF_0003;
    /// Its yes button's text.
    pub const SWAP_YES: i32 = 0x7FFF_0004;
}

/// [`text`]`("menu_language", LANG_CODE)`: the menu's language now as its code (`"en"`, `"pt-BR"`), Auto worked out to the
/// game's (`MKWVK_TEXT_LANG_CODE`): what the mods' translations are looked up in (`longshot/i18n`).
pub const LANG_CODE: i32 = 0x7FFF_0010;

/// `rx_option(HOS_OPT_UPSCALER)` (gpu/vk/vk_api.h): the vendor's upscaler that runs now, [`Upscaler`].
pub const UPSCALER_OPTION: i32 = 3995;

/// The vendor's upscaler the renderer runs now (`HOS_UPSCALER_*`), for what names it: the About page's trademark line.
/// DLAA is [`Upscaler::Dlss`]'s, FSR 3.1 and FSR 4 are [`Upscaler::Fsr`]; the game's own network and Off are none.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Upscaler {
    /// NVIDIA DLSS (and DLAA).
    Dlss,
    /// AMD FSR (3.1 and 4).
    Fsr,
    /// Intel XeSS.
    Xess,
}

impl Upscaler {
    /// From `HOS_UPSCALER_*`; `None` for none (0) or a number this side does not know (a newer renderer's).
    #[must_use]
    pub fn from_c(v: i32) -> Option<Self> {
        match v {
            1 => Some(Self::Dlss),
            2 => Some(Self::Fsr),
            3 => Some(Self::Xess),
            _ => None,
        }
    }

    /// Its id as the mods read it (`longshot/settings-host`'s `SettingsHostUpscaler`).
    #[must_use]
    pub fn id(self) -> &'static str {
        match self {
            Self::Dlss => "dlss",
            Self::Fsr => "fsr",
            Self::Xess => "xess",
        }
    }
}

/// The vendor's upscaler that runs now; `None` for none, no renderer, or one older than [`UPSCALER_OPTION`].
#[must_use]
pub fn upscaler() -> Option<Upscaler> {
    // (the renderer's status, LS_RUNNING_* the same numbers; the fake renderer's option in the fake game)
    #[cfg(not(feature = "fake"))]
    let running = crate::settings_link::status().map_or(0, |s| i32::from(s.upscaler));
    #[cfg(feature = "fake")]
    let running = crate::settings_link::status()
        .map_or_else(|| crate::fake::renderer_option(UPSCALER_OPTION).unwrap_or(0), |s| i32::from(s.upscaler));
    Upscaler::from_c(running)
}

/// (version 70) What ends a text's English when it was made from a format (`MKWVK_TEXT_SEP`, `gpu/vk/menu_text.h`): then
/// `{"key": ..., "vars": [...]}` in JSON, the format and its values, which the menu mod translates (`longshot/i18n`'s
/// `t(key, vars)`). A text without it is its own key. Every text a declaration, a state or [`text`] gives may be one.
// TODO(l6s, the settings rework): a bridge only; settings texts are to cross as typed fields (key, vars), and TEXT_SEP and
// text_parts are then deleted.
pub const TEXT_SEP: char = '\u{1f}';

/// A text's English and, when it was made from a format, its `{"key", "vars"}` JSON ([`TEXT_SEP`]).
#[must_use]
pub fn text_parts(text: &str) -> (&str, Option<&str>) {
    match text.split_once(TEXT_SEP) {
        Some((english, made)) => (english, Some(made)),
        None => (text, None),
    }
}

impl Kind {
    /// From `MKWVK_SETTING_*`; `None` for a number this side does not know (a newer renderer's).
    #[must_use]
    pub fn from_c(k: i32) -> Option<Self> {
        Some(match k {
            1 => Self::Tab,
            2 => Self::Page,
            3 => Self::Heading,
            4 => Self::Toggle,
            5 => Self::Choice,
            6 => Self::Slider,
            7 => Self::Button,
            8 => Self::Link,
            9 => Self::Text,
            10 => Self::Line,
            11 => Self::Binding,
            12 => Self::Question,
            _ => return None,
        })
    }

    /// Whether a row of this kind has a value (`renderer_setting_set` sets it).
    #[must_use]
    pub fn has_value(self) -> bool {
        matches!(self, Self::Toggle | Self::Choice | Self::Slider)
    }
}

/// `MKWVK_SETTING_*` flags.
pub mod flag {
    /// A change applies at the next start.
    pub const RESTART: i32 = 1;
    /// The Quality preset leaves it alone.
    pub const PRESET_EXEMPT: i32 = 2;
    /// The arrows stop at its ends.
    pub const STOPS_AT_ENDS: i32 = 4;
    /// A slider that goes round past its ends.
    pub const WRAPS: i32 = 8;
    /// A heavy slider: set when the drag ends.
    pub const COMMIT_ON_RELEASE: i32 = 32;
    /// The row has hints.
    pub const HINTS: i32 = 64;
    /// A system mod's setting the menu shows in place.
    pub const GAME: i32 = 128;
    /// Its state moves every frame (the microphone's meter): read every frame it is shown.
    pub const LIVE: i32 = 256;
}

/// One declaration (`MkwVkSettingDecl`), copied out.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Decl {
    /// Its key: a page's id, a section's id, a row's `longshot_options.ini` key, or `@` and its label.
    pub key: String,
    /// The tab or page it is on (`""` for a tab or a page).
    pub page: String,
    /// The section it is in (`""` the page's top).
    pub section: String,
    /// What it is; `None` for a kind this side does not know (drawn as nothing).
    pub kind: Option<Kind>,
    /// Its label: a key, in English ([`TEXT_SEP`]).
    pub label: String,
    /// Its help line (and tooltip): a key.
    pub help: String,
    /// Its lowest value.
    pub lo: i32,
    /// Its highest value.
    pub hi: i32,
    /// Its step.
    pub step: i32,
    /// A fresh options file's value.
    pub default_value: i32,
    /// The texts of `lo ..`, when they never change (else empty: [`text`] gives each).
    pub choices: Vec<String>,
    /// A link's page.
    pub opens: String,
    /// What a button's press does, for a prompt; on a choice, a press acts on the value chosen (`""` none).
    pub verb: String,
    /// The question asked before a press acts, or a toggle is turned on (`""` none).
    pub confirm: String,
    /// [`flag`]s.
    pub flags: i32,
    /// A slider's unit, when its values' texts are its numbers and that unit (`"%"`, `" ms"`; `""` the number alone);
    /// `None` when they are texts of their own (Native, Auto). Version 70.
    pub unit: Option<String>,
}

impl Decl {
    /// Whether it has the flag `f`.
    #[must_use]
    pub fn has(&self, f: i32) -> bool {
        self.flags & f != 0
    }
}

/// A row as it is now (`MkwVkSettingState`).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct State {
    /// Its value.
    pub value: i32,
    /// Shown on its page now.
    pub shown: bool,
    /// Nothing to choose on this PC.
    pub fixed: bool,
    /// The value's text (a text row's text).
    pub text: String,
    /// The line about the value now.
    pub hint: String,
    /// Why it cannot change now (`""` it can).
    pub locked: String,
}

/// A [`Kind::Binding`]'s slots and values (`MKWVK_BIND`).
pub mod bind {
    /// The gamepad's first and second inputs (a code: the renderer's pad position, `lo ..= hi`).
    pub const PAD: [u16; 2] = [0, 1];
    /// The first and second keys (a code: a Windows virtual key).
    pub const KEY: [u16; 2] = [2, 3];
    /// The toggle (a code: 0 off, 1 on).
    pub const TOGGLE: u16 = 4;
    /// Or'd into a value for [`text`](super::text): the question to ask before it is set when another control uses
    /// the input (`"F7 is used by Jump."`, in the menu's language), `""` when none does. A [`set`](super::set) of an
    /// input in use without [`SWAP`] changes nothing and returns `-3`.
    pub const ASK: i32 = 1 << 25;
    /// Or'd into a value for [`set`](super::set): the player said Swap: each control that used the input gets the
    /// slot's old input in its place (or loses it, when the slot had none).
    pub const SWAP: i32 = 1 << 24;

    /// The value that binds `code` to `slot` (`None`: clears the slot).
    #[must_use]
    pub fn value(slot: u16, code: Option<u16>) -> i32 {
        (i32::from(slot) << 16) | i32::from(code.unwrap_or(0xFFFF))
    }
}

/// A [`Kind::Binding`]'s inputs as its state's text gives them, each its name in the menu's language.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Binding {
    /// The gamepad's two (`None`: a control of the keys alone).
    pub pad: Option<[String; 2]>,
    /// The two keys.
    pub keys: [String; 2],
    /// Its toggle's text (`None`: none).
    pub toggle: Option<String>,
}

impl Binding {
    /// From a state's text, `"pad0\tpad1\tkey0\tkey1\ttoggle"` (`""` a slot the control has not).
    #[must_use]
    pub fn parse(text: &str) -> Self {
        let mut c = text.split('\t').map(str::to_owned);
        let mut next = || c.next().unwrap_or_default();
        let (p0, p1, k0, k1, t) = (next(), next(), next(), next(), next());
        Self {
            pad: (!p0.is_empty() || !p1.is_empty()).then_some([p0, p1]),
            keys: [k0, k1],
            toggle: (!t.is_empty()).then_some(t),
        }
    }
}

/// The renderer's declarations now and their generation; `(0, [])` with no renderer (or one older than version 57).
#[must_use]
pub fn list() -> (u64, Vec<Decl>) {
    #[cfg(not(feature = "fake"))]
    {
        real::list()
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::list()
    }
}

/// Whether the declarations may be read from another thread than the caller's (the fake renderer's are the test
/// thread's own: read there, at the next step).
pub const READ_OFF_THREAD: bool = cfg!(not(feature = "fake"));

/// Whether a read of the declarations is held back, as a renderer still busy at its start (the fake's `hold`; never
/// the real one's).
#[must_use]
pub fn held() -> bool {
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::held()
    }
    #[cfg(not(feature = "fake"))]
    false
}

/// The generation of the declarations: it moves on when they change (built, the menu's language changed).
#[must_use]
pub fn generation() -> u64 {
    #[cfg(not(feature = "fake"))]
    // SAFETY: a call into the renderer's table through the host; no arguments.
    unsafe {
        crate::ffi::rx_settings_generation()
    }
    #[cfg(feature = "fake")]
    crate::fake::settings::generation()
}

/// The row of `key` as it is now; `None` for no such row.
#[must_use]
pub fn state(key: &str) -> Option<State> {
    #[cfg(not(feature = "fake"))]
    {
        real::state(key)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::state(key)
    }
}

/// The rows of `keys` as they are now, in one call to the renderer (one hold of its menu's lock); `None` for no such row.
#[must_use]
pub fn states(keys: &[&str]) -> Vec<Option<State>> {
    #[cfg(not(feature = "fake"))]
    {
        real::states(keys)
    }
    #[cfg(feature = "fake")]
    {
        keys.iter().map(|k| crate::fake::settings::state(k)).collect()
    }
}

/// The text of `value` on the row of `key` (`""` none).
#[must_use]
pub fn text(key: &str, value: i32) -> String {
    #[cfg(not(feature = "fake"))]
    {
        real::text(key, value)
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::text(key, value)
    }
}

/// The row of `key` set to `value` as the menu's arrows set it: 1 set, 0 no such row, -1 fixed here, -2 no step
/// reaches it.
pub fn set(key: &str, value: i32) -> i32 {
    #[cfg(not(feature = "fake"))]
    {
        let k = crate::c_string(key);
        // SAFETY: a NUL-terminated key, read during the call only.
        unsafe { crate::ffi::rx_setting_set(k.as_ptr(), value) }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::set(key, value)
    }
}

/// A button row's press, made at the menu's next tick: whether it was taken.
pub fn press(key: &str) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        let k = crate::c_string(key);
        // SAFETY: a NUL-terminated key, read during the call only.
        unsafe { crate::ffi::rx_setting_press(k.as_ptr()) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::press(key)
    }
}

/// A text row's text, applied at the menu's next tick: whether it was taken.
pub fn put_text(key: &str, text: &str) -> bool {
    #[cfg(not(feature = "fake"))]
    {
        let (k, t) = (crate::c_string(key), crate::c_string(text));
        // SAFETY: NUL-terminated strings, read during the call only.
        unsafe { crate::ffi::rx_setting_put_text(k.as_ptr(), t.as_ptr()) != 0 }
    }
    #[cfg(feature = "fake")]
    {
        crate::fake::settings::put_text(key, text)
    }
}

/// A fixed C string field as a Rust string (up to its first NUL; lossy).
#[cfg_attr(feature = "fake", allow(dead_code))]
fn field(b: &[c_char]) -> String {
    let bytes: Vec<u8> = b.iter().take_while(|&&c| c != 0).map(|&c| u8::from_ne_bytes(c.to_ne_bytes())).collect();
    String::from_utf8_lossy(&bytes).into_owned()
}

#[cfg(not(feature = "fake"))]
mod real {
    use std::ffi::c_char;

    use super::{Decl, Kind, State, field};
    use crate::ffi::{MkwVkSettingDecl, MkwVkSettingState};

    fn s(p: *const c_char) -> String {
        crate::host_str(p).unwrap_or_default()
    }

    pub(super) fn list() -> (u64, Vec<Decl>) {
        // SAFETY: calls into the renderer's table through the host. A declaration lives until the generation has moved
        // on twice: each is copied out at once, and the generation read again after, so a list that moved on twice
        // meanwhile is read again (at most a few times: it moves on with the menu's language alone).
        for _ in 0..4 {
            let generation = unsafe { crate::ffi::rx_settings_generation() };
            let n = unsafe { crate::ffi::rx_setting_count() };
            let mut out = Vec::with_capacity(usize::try_from(n).unwrap_or(0));
            for i in 0..n {
                let p = unsafe { crate::ffi::rx_setting_decl(i) };
                if p.is_null() {
                    break;
                }
                // SAFETY: not null, valid until the generation moves on twice (above).
                out.push(copy(unsafe { &*p }));
            }
            if unsafe { crate::ffi::rx_settings_generation() } == generation {
                return (generation, out);
            }
        }
        (0, Vec::new())
    }

    fn copy(d: &MkwVkSettingDecl) -> Decl {
        let n = usize::try_from(d.nchoices).unwrap_or(0);
        let choices = if d.choices.is_null() {
            Vec::new()
        } else {
            // SAFETY: nchoices pointers at choices, each NULL or a NUL-terminated string, as long as the declaration.
            (0..n).map(|i| s(unsafe { *d.choices.add(i) })).collect()
        };
        Decl {
            key: s(d.key),
            page: s(d.page),
            section: s(d.section),
            kind: Kind::from_c(d.kind),
            label: s(d.label),
            help: s(d.help),
            lo: d.lo,
            hi: d.hi,
            step: d.step,
            default_value: d.default_value,
            choices,
            opens: s(d.opens),
            verb: s(d.verb),
            confirm: s(d.confirm),
            flags: d.flags,
            unit: (!d.unit.is_null()).then(|| s(d.unit)),
        }
    }

    pub(super) fn state(key: &str) -> Option<State> {
        let k = crate::c_string(key);
        // SAFETY: the struct is plain data the renderer fills; zeroed first.
        let mut st: MkwVkSettingState = unsafe { std::mem::zeroed() };
        // SAFETY: a NUL-terminated key and a struct of the declared layout.
        if unsafe { crate::ffi::rx_setting_state(k.as_ptr(), &raw mut st) } == 0 {
            return None;
        }
        Some(State {
            value: st.value,
            shown: st.shown != 0,
            fixed: st.fixed != 0,
            text: field(&st.text),
            hint: field(&st.hint),
            locked: field(&st.locked),
        })
    }

    fn of(st: &MkwVkSettingState) -> State {
        State {
            value: st.value,
            shown: st.shown != 0,
            fixed: st.fixed != 0,
            text: field(&st.text),
            hint: field(&st.hint),
            locked: field(&st.locked),
        }
    }

    pub(super) fn states(keys: &[&str]) -> Vec<Option<State>> {
        let owned: Vec<_> = keys.iter().map(|k| crate::c_string(k)).collect();
        let ptrs: Vec<*const c_char> = owned.iter().map(|k| k.as_ptr()).collect();
        let Ok(n) = std::ffi::c_int::try_from(ptrs.len()) else { return vec![None; keys.len()] };
        // SAFETY: plain data the renderer fills; zeroed first.
        let mut out: Vec<MkwVkSettingState> = (0..ptrs.len()).map(|_| unsafe { std::mem::zeroed() }).collect();
        let mut found = vec![0; ptrs.len()];
        // SAFETY: n NUL-terminated keys, n states and n flags, read and written during the call only.
        unsafe { crate::ffi::rx_setting_states(ptrs.as_ptr(), n, out.as_mut_ptr(), found.as_mut_ptr()) };
        out.iter().zip(&found).map(|(st, &f)| (f != 0).then(|| of(st))).collect()
    }

    pub(super) fn text(key: &str, value: i32) -> String {
        let k = crate::c_string(key);
        let mut out = [0 as c_char; 256];
        // SAFETY: a NUL-terminated key and a buffer of its length.
        unsafe { crate::ffi::rx_setting_text(k.as_ptr(), value, out.as_mut_ptr(), out.len()) };
        field(&out)
    }
}

#[cfg(all(test, feature = "fake"))]
mod tests {
    use super::*;

    #[test]
    fn the_fake_renderer_answers_what_it_was_given() {
        crate::fake::reset();
        assert_eq!(list(), (0, Vec::new()));
        let d = Decl { key: "vsync".into(), kind: Some(Kind::Choice), hi: 2, ..Decl::default() };
        crate::fake::settings::put(vec![d.clone()]);
        crate::fake::settings::put_state(
            "vsync",
            State { value: 1, shown: true, text: "On".into(), ..State::default() },
        );
        let (g, l) = list();
        assert!(g > 0);
        assert_eq!(l, vec![d]);
        assert_eq!(state("vsync").map(|s| s.value), Some(1));
        assert_eq!(set("vsync", 2), 1);
        assert_eq!(state("vsync").map(|s| s.value), Some(2));
        assert_eq!(set("nothing", 2), 0);
        assert!(!press("vsync"));
        assert_eq!(crate::fake::settings::asked(), vec!["set vsync 2".to_owned()]);
    }

    #[test]
    fn the_upscaler_is_the_renderers_option_by_its_number() {
        crate::fake::reset();
        assert_eq!(upscaler(), None, "no renderer: none");
        for (n, want) in
            [(0, None), (1, Some(Upscaler::Dlss)), (2, Some(Upscaler::Fsr)), (3, Some(Upscaler::Xess)), (4, None)]
        {
            crate::fake::set_renderer_option(UPSCALER_OPTION, n);
            assert_eq!(upscaler(), want, "HOS_UPSCALER {n}");
        }
        assert_eq!([Upscaler::Dlss, Upscaler::Fsr, Upscaler::Xess].map(Upscaler::id), ["dlss", "fsr", "xess"]);
    }

    #[test]
    fn a_kind_of_a_newer_renderer_is_none() {
        assert_eq!(Kind::from_c(4), Some(Kind::Toggle));
        assert_eq!(Kind::from_c(99), None);
        assert!(Kind::Slider.has_value() && !Kind::Button.has_value());
        assert_eq!(Kind::from_c(11), Some(Kind::Binding));
    }

    #[test]
    fn a_bindings_text_and_values() {
        let b = Binding::parse("A\tNone\tSpace\tNone\tOff");
        assert_eq!(b.pad, Some(["A".to_owned(), "None".to_owned()]));
        assert_eq!(b.keys, ["Space".to_owned(), "None".to_owned()]);
        assert_eq!(b.toggle.as_deref(), Some("Off"));
        let keys = Binding::parse("\t\tW\tUp\t");
        assert_eq!((keys.pad, keys.toggle), (None, None));
        assert_eq!(Binding::parse(""), Binding { keys: [String::new(), String::new()], ..Binding::default() });
        assert_eq!(bind::value(bind::KEY[0], Some(0x20)), 0x0002_0020);
        assert_eq!(bind::value(bind::PAD[1], None), 0x0001_FFFF);
        assert_eq!(bind::value(bind::TOGGLE, Some(1)), 0x0004_0001);
    }
}
