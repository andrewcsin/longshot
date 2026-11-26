//! The wire format (game/DESIGN.md, "The wire format"): a batch's ops read from JSON ([`parse`]), the kinds, the
//! surfaces, and a node's props typed and checked against its kind ([`NodeProps::apply`]). Nothing here keeps state:
//! [`crate::shadow`] applies a batch whole and turns it into [`Change`]s for the UI thread.

use std::sync::Arc;

use serde_json::{Map, Value};

use crate::canvas::CanvasList;
use crate::caps;
use crate::style::StyleDef;

/// The kinds of node (the behaviour primitives).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Kind {
    /// A box of children.
    Box,
    /// Text, by the `text` op.
    Text,
    /// A PNG of the mod's folder.
    Image,
    /// A built-in icon.
    Icon,
    /// Something the player presses: focusable, with states.
    Pressable,
    /// A virtualised list of items.
    List,
    /// A number along a track.
    Slider,
    /// One of some options.
    Choice,
    /// A key or a button the player binds.
    Keybind,
    /// Text the player types.
    TextInput,
    /// What scrolls.
    Scroll,
    /// Free drawing, by the `draw` op.
    Canvas,
    /// The player's own controller's glyph, or a key cap.
    ButtonPrompt,
    /// A window: dragged, docked, closed by the player.
    Window,
    /// Panels, one shown, with a strip of titles.
    Tabs,
}

impl Kind {
    const ALL: [(&'static str, Kind); 15] = [
        ("Box", Kind::Box),
        ("Text", Kind::Text),
        ("Image", Kind::Image),
        ("Icon", Kind::Icon),
        ("Pressable", Kind::Pressable),
        ("List", Kind::List),
        ("Slider", Kind::Slider),
        ("Choice", Kind::Choice),
        ("Keybind", Kind::Keybind),
        ("TextInput", Kind::TextInput),
        ("Scroll", Kind::Scroll),
        ("Canvas", Kind::Canvas),
        ("ButtonPrompt", Kind::ButtonPrompt),
        ("Window", Kind::Window),
        ("Tabs", Kind::Tabs),
    ];

    /// By its name in a `create` op.
    #[must_use]
    pub fn by_name(s: &str) -> Option<Self> {
        Self::ALL.iter().find(|(n, _)| *n == s).map(|(_, k)| *k)
    }

    /// Its name.
    #[must_use]
    pub fn name(self) -> &'static str {
        Self::ALL.iter().find(|(_, k)| *k == self).map_or("", |(n, _)| n)
    }

    /// It holds children.
    #[must_use]
    pub fn has_children(self) -> bool {
        matches!(self, Kind::Box | Kind::Pressable | Kind::List | Kind::Scroll | Kind::Window | Kind::Tabs)
    }

    /// The focus reaches it.
    #[must_use]
    pub fn focusable(self) -> bool {
        matches!(self, Kind::Pressable | Kind::Slider | Kind::Choice | Kind::Keybind | Kind::TextInput | Kind::Tabs)
    }

    /// It takes the input props (`disabled`, `help`, `focusKey`, `autoFocus`, `onFocus`, `onBlur`, `onReset`).
    #[must_use]
    pub fn is_input(self) -> bool {
        matches!(self, Kind::Pressable | Kind::Slider | Kind::Choice | Kind::Keybind | Kind::TextInput | Kind::List)
    }
}

/// The events a node asked for (its `on*` props): `MKW_UI2_WANT_*`.
pub mod want {
    /// `onPress`.
    pub const PRESS: u32 = 1;
    /// `onChange`.
    pub const CHANGE: u32 = 2;
    /// `onSubmit`.
    pub const SUBMIT: u32 = 4;
    /// `onFocus`.
    pub const FOCUS: u32 = 8;
    /// `onBlur`.
    pub const BLUR: u32 = 16;
    /// `onClose`.
    pub const CLOSE: u32 = 32;
    /// `onLayout`.
    pub const LAYOUT: u32 = 64;
    /// `onMove`.
    pub const MOVE: u32 = 128;
    /// `onResize`.
    pub const RESIZE: u32 = 256;
    /// `onPointer`.
    pub const POINTER: u32 = 512;
    /// `onReset`.
    pub const RESET: u32 = 1024;
    /// `onRange`.
    pub const RANGE: u32 = 2048;
    /// `onOpen` (a debug page's Window).
    pub const OPEN: u32 = 4096;
}

/// Where a root is shown.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Surface {
    /// Over the game, in a cell of the screen's 3 x 3 grid (0 top-left ... 8 bottom-right); hidden while the game hides
    /// its HUD unless `alone`.
    Hud {
        /// Its cell.
        region: u8,
        /// Shown while the game hides its own HUD.
        alone: bool,
    },
    /// A window; it takes the focus when it opens if `focus`.
    Window {
        /// It takes the focus when it opens.
        focus: bool,
    },
    /// The mod's page in the Mods tab.
    Settings,
    /// The mod's debug page, the whole screen.
    Debug,
}

impl Surface {
    /// The permission that shows it.
    #[must_use]
    pub fn permission(self) -> &'static str {
        match self {
            Surface::Hud { .. } => "ui.hud",
            Surface::Window { .. } => "ui.window",
            Surface::Settings | Surface::Debug => "ui.settings",
        }
    }
}

/// The HUD's regions by name.
pub const REGIONS: [&str; 9] =
    ["top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"];

/// An Image's fit.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Fit {
    /// All of it in the box.
    #[default]
    Contain,
    /// The box covered.
    Cover,
    /// Stretched.
    Fill,
    /// Its own size.
    None,
}

/// A Scroll's axes.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Axis {
    /// Down.
    #[default]
    Block,
    /// Across.
    Inline,
    /// Both.
    Both,
}

/// A Window's dock.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Dock {
    /// At the top edge, centred along it.
    Top,
    /// At the bottom.
    Bottom,
    /// At the inline start.
    Start,
    /// At the inline end.
    End,
}

/// A ButtonPrompt's action.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Action {
    /// Confirm.
    #[default]
    Confirm,
    /// Back.
    Back,
    /// Up and down.
    UpDown,
    /// Left and right.
    LeftRight,
    /// The shoulders.
    Tabs,
    /// A key, by `keyName`.
    Key,
}

/// A node's props, typed; each `None` when not given.
#[allow(missing_docs)]
#[derive(Debug, Clone, PartialEq, Default)]
pub struct NodeProps {
    /// Its styles, later ones over earlier ones.
    pub style: Option<Arc<[u32]>>,
    /// [`want`].
    pub want: u32,
    pub disabled: bool,
    /// A Pressable's `selected`.
    pub selected: bool,
    /// A List's or a Tabs' selected index.
    pub selected_index: Option<u32>,
    pub help: Option<Arc<str>>,
    pub focus_key: Option<Arc<str>>,
    pub auto_focus: bool,
    pub max_lines: Option<u32>,
    pub src: Option<Arc<str>>,
    pub fit: Fit,
    pub icon: Option<u16>,
    pub count: u32,
    pub item_size: f32,
    pub first: u32,
    /// A Slider's value, a Choice's index.
    pub value: f64,
    /// A Keybind's or a TextInput's value.
    pub text: Option<Arc<str>>,
    pub min: f64,
    pub max: f64,
    pub step: f64,
    pub commit_on_release: bool,
    /// A Choice's options, a Tabs' titles.
    pub options: Arc<[Arc<str>]>,
    pub pad: bool,
    pub placeholder: Option<Arc<str>>,
    pub max_length: Option<u32>,
    pub multiline: bool,
    pub axis: Axis,
    pub follow_end: bool,
    pub action: Action,
    pub key_name: Option<Arc<str>>,
    pub title: Option<Arc<str>>,
    pub x: Option<f32>,
    pub y: Option<f32>,
    pub width: Option<f32>,
    pub height: Option<f32>,
    pub resizable: bool,
    pub dock: Option<Dock>,
    pub pass_input: bool,
    /// Their strings' bytes and 16 for each prop given (the cap).
    pub bytes: usize,
}

type R<T = ()> = Result<T, String>;

/// A whole number from `lo` to `hi`.
pub fn int(v: &Value, what: &str, lo: u32, hi: u32) -> R<u32> {
    v.as_u64()
        .and_then(|n| u32::try_from(n).ok())
        .filter(|n| (lo..=hi).contains(n))
        .ok_or_else(|| format!("{what} is a whole number from {lo} to {hi}"))
}

/// A number from `lo` to `hi`.
pub fn number(v: &Value, what: &str, lo: f64, hi: f64) -> R<f64> {
    v.as_f64()
        .filter(|n| n.is_finite() && (lo..=hi).contains(n))
        .ok_or_else(|| format!("{what} is a number from {lo} to {hi}"))
}

fn boolean(v: &Value, what: &str) -> R<bool> {
    v.as_bool().ok_or_else(|| format!("{what} is true or false"))
}

/// Text of at most `max` bytes.
pub fn text(v: &Value, what: &str, max: usize) -> R<Arc<str>> {
    match v.as_str() {
        Some(s) if s.len() <= max => Ok(Arc::from(s)),
        Some(_) => Err(format!("{what} is at most {max} bytes")),
        None => Err(format!("{what} is text")),
    }
}

fn texts(v: &Value, what: &str) -> R<Arc<[Arc<str>]>> {
    let Some(a) = v.as_array().filter(|a| a.len() <= caps::OPTIONS) else {
        return Err(format!("{what} is an array of at most {} texts", caps::OPTIONS));
    };
    a.iter().enumerate().map(|(i, x)| text(x, &format!("{what}[{i}]"), caps::OPTION_BYTES)).collect()
}

fn word<'a>(v: &'a Value, what: &str, words: &[&str]) -> R<&'a str> {
    match v.as_str() {
        Some(s) if words.contains(&s) => Ok(s),
        _ => {
            Err(format!("{what} is one of {}", words.iter().map(|w| format!("\"{w}\"")).collect::<Vec<_>>().join(", ")))
        }
    }
}

/// A style list: an id, or an array of them.
pub fn style_list(v: &Value) -> R<Arc<[u32]>> {
    let one = |x: &Value| int(x, "a style id", 1, MAX_ID);
    match v {
        Value::Array(a) if a.len() <= caps::STYLE_LIST => a.iter().map(one).collect(),
        Value::Array(_) => Err(format!("style is at most {} ids", caps::STYLE_LIST)),
        _ => Ok(Arc::from([one(v)?])),
    }
}

/// The largest id.
pub const MAX_ID: u32 = 0x7FFF_FFFF;

/// Each `on*` prop's [`want`] bit and the kinds that take it (`None`: every kind).
fn handler(k: &str) -> Option<(u32, Option<&'static [Kind]>)> {
    use Kind as K;
    const INPUTS: &[Kind] = &[K::Pressable, K::Slider, K::Choice, K::Keybind, K::TextInput, K::List];
    Some(match k {
        "onLayout" => (want::LAYOUT, None),
        "onPress" => (want::PRESS, Some(&[K::Pressable, K::List])),
        "onChange" => (want::CHANGE, Some(&[K::Slider, K::Choice, K::Keybind, K::TextInput, K::List, K::Tabs])),
        "onSubmit" => (want::SUBMIT, Some(&[K::TextInput])),
        "onFocus" => (want::FOCUS, Some(INPUTS)),
        "onBlur" => (want::BLUR, Some(INPUTS)),
        "onReset" => (want::RESET, Some(INPUTS)),
        "onClose" => (want::CLOSE, Some(&[K::Window])),
        "onMove" => (want::MOVE, Some(&[K::Window])),
        "onResize" => (want::RESIZE, Some(&[K::Window])),
        "onPointer" => (want::POINTER, Some(&[K::Canvas])),
        "onRange" => (want::RANGE, Some(&[K::List])),
        "onOpen" => (want::OPEN, Some(&[K::Window])),
        _ => return None,
    })
}

impl NodeProps {
    /// `obj`'s props over these, for a node of `kind`: a prop set to null is taken off. `src` checks an Image's path
    /// (the caller's rule: a path of the mod's folder).
    #[allow(clippy::too_many_lines)]
    pub fn apply(&mut self, kind: Kind, obj: &Map<String, Value>, src: &dyn Fn(&str) -> R) -> R {
        use Kind as K;
        for (k, v) in obj {
            let k = k.as_str();
            let off = v.is_null();
            let only = |kinds: &[Kind]| -> R {
                if kinds.contains(&kind) { Ok(()) } else { Err(format!("a {} takes no \"{k}\"", kind.name())) }
            };
            if let Some((bit, kinds)) = handler(k) {
                if let Some(kinds) = kinds {
                    only(kinds)?;
                }
                if off || v == &Value::Bool(false) {
                    self.want &= !bit;
                } else {
                    boolean(v, k)?;
                    self.want |= bit;
                }
                continue;
            }
            let input = || if kind.is_input() { Ok(()) } else { Err(format!("a {} takes no \"{k}\"", kind.name())) };
            match k {
                "style" => self.style = if off { None } else { Some(style_list(v)?) },
                "disabled" => {
                    input()?;
                    self.disabled = !off && boolean(v, k)?;
                }
                "help" => {
                    input()?;
                    self.help = if off { None } else { Some(text(v, k, 1024)?) };
                }
                "focusKey" => {
                    input()?;
                    self.focus_key = if off { None } else { Some(text(v, k, 128)?) };
                }
                "autoFocus" => {
                    input()?;
                    self.auto_focus = !off && boolean(v, k)?;
                }
                "selected" => {
                    only(&[K::Pressable, K::List, K::Tabs])?;
                    if kind == K::Pressable {
                        self.selected = !off && boolean(v, k)?;
                    } else {
                        self.selected_index = if off { None } else { Some(int(v, k, 0, caps::LIST_ITEMS)?) };
                    }
                }
                "maxLines" => {
                    only(&[K::Text])?;
                    self.max_lines = if off { None } else { Some(int(v, k, 1, 1000)?) };
                }
                "src" => {
                    only(&[K::Image])?;
                    self.src = if off {
                        None
                    } else {
                        let s = text(v, k, 256)?;
                        src(&s).map_err(|e| format!("src: {e}"))?;
                        Some(s)
                    };
                }
                "fit" => {
                    only(&[K::Image])?;
                    self.fit = if off {
                        Fit::Contain
                    } else {
                        match word(v, k, &["contain", "cover", "fill", "none"])? {
                            "cover" => Fit::Cover,
                            "fill" => Fit::Fill,
                            "none" => Fit::None,
                            _ => Fit::Contain,
                        }
                    };
                }
                "name" => {
                    only(&[K::Icon])?;
                    self.icon = if off {
                        None
                    } else {
                        let n = v.as_str().unwrap_or("");
                        let i = crate::icons::icon(n).ok_or_else(|| format!("\"{n}\" is no built-in icon"))?;
                        Some(u16::try_from(i).unwrap_or(0))
                    };
                }
                "count" => {
                    only(&[K::List])?;
                    self.count = if off { 0 } else { int(v, k, 0, caps::LIST_ITEMS)? };
                }
                "itemSize" => {
                    only(&[K::List])?;
                    #[allow(clippy::cast_possible_truncation)]
                    let n = if off { 0.0 } else { number(v, k, 1.0, 4096.0)? as f32 };
                    self.item_size = n;
                }
                "first" => {
                    only(&[K::List])?;
                    self.first = if off { 0 } else { int(v, k, 0, caps::LIST_ITEMS)? };
                }
                "value" => match kind {
                    K::Slider => self.value = if off { 0.0 } else { number(v, k, -1e12, 1e12)? },
                    K::Choice => self.value = if off { 0.0 } else { f64::from(int(v, k, 0, 63)?) },
                    K::Keybind => self.text = if off { None } else { Some(text(v, k, 64)?) },
                    K::TextInput => self.text = if off { None } else { Some(text(v, k, caps::TEXT_BYTES)?) },
                    _ => return Err(format!("a {} takes no \"value\"", kind.name())),
                },
                "min" | "max" | "step" => {
                    only(&[K::Slider])?;
                    let n = if off { 0.0 } else { number(v, k, -1e12, 1e12)? };
                    match k {
                        "min" => self.min = n,
                        "max" => self.max = n,
                        _ => self.step = n.max(0.0),
                    }
                }
                "commitOnRelease" => {
                    only(&[K::Slider])?;
                    self.commit_on_release = !off && boolean(v, k)?;
                }
                "options" | "titles" => {
                    only(if k == "options" { &[K::Choice] } else { &[K::Tabs] })?;
                    self.options = if off { Arc::from([]) } else { texts(v, k)? };
                }
                "pad" => {
                    only(&[K::Keybind])?;
                    self.pad = !off && boolean(v, k)?;
                }
                "placeholder" => {
                    only(&[K::TextInput])?;
                    self.placeholder = if off { None } else { Some(text(v, k, 1024)?) };
                }
                "maxLength" => {
                    only(&[K::TextInput])?;
                    #[allow(clippy::cast_possible_truncation)]
                    let most = caps::TEXT_BYTES as u32;
                    self.max_length = if off { None } else { Some(int(v, k, 1, most)?) };
                }
                "multiline" => {
                    only(&[K::TextInput])?;
                    self.multiline = !off && boolean(v, k)?;
                }
                "axis" => {
                    only(&[K::Scroll])?;
                    self.axis = if off {
                        Axis::Block
                    } else {
                        match word(v, k, &["block", "inline", "both"])? {
                            "inline" => Axis::Inline,
                            "both" => Axis::Both,
                            _ => Axis::Block,
                        }
                    };
                }
                "follow" => {
                    only(&[K::Scroll])?;
                    self.follow_end = !off && word(v, k, &["none", "end"])? == "end";
                }
                "action" => {
                    only(&[K::ButtonPrompt])?;
                    self.action = if off {
                        Action::Confirm
                    } else {
                        match word(v, k, &["confirm", "back", "updown", "leftright", "tabs", "key"])? {
                            "back" => Action::Back,
                            "updown" => Action::UpDown,
                            "leftright" => Action::LeftRight,
                            "tabs" => Action::Tabs,
                            "key" => Action::Key,
                            _ => Action::Confirm,
                        }
                    };
                }
                "keyName" => {
                    only(&[K::ButtonPrompt])?;
                    self.key_name = if off { None } else { Some(text(v, k, 32)?) };
                }
                "title" => {
                    only(&[K::Window])?;
                    self.title = if off { None } else { Some(text(v, k, 256)?) };
                }
                "x" | "y" | "width" | "height" => {
                    only(&[K::Window])?;
                    let lo = if matches!(k, "x" | "y") { 0.0 } else { 1.0 };
                    #[allow(clippy::cast_possible_truncation)]
                    let n = if off { None } else { Some(number(v, k, lo, 8192.0)? as f32) };
                    match k {
                        "x" => self.x = n,
                        "y" => self.y = n,
                        "width" => self.width = n,
                        _ => self.height = n,
                    }
                }
                "resizable" | "passInput" => {
                    only(&[K::Window])?;
                    let b = !off && boolean(v, k)?;
                    if k == "resizable" {
                        self.resizable = b;
                    } else {
                        self.pass_input = b;
                    }
                }
                "dock" => {
                    only(&[K::Window])?;
                    self.dock = if off {
                        None
                    } else {
                        Some(match word(v, k, &["top", "bottom", "start", "end"])? {
                            "top" => Dock::Top,
                            "bottom" => Dock::Bottom,
                            "start" => Dock::Start,
                            _ => Dock::End,
                        })
                    };
                }
                _ => return Err(format!("a {} takes no \"{k}\"", kind.name())),
            }
        }
        if kind == Kind::Slider && self.max < self.min {
            return Err("a Slider's max is at least its min".into());
        }
        self.bytes = self.weigh();
        if self.bytes > caps::PROPS_BYTES {
            return Err(format!("its props are more than {} bytes", caps::PROPS_BYTES));
        }
        Ok(())
    }

    fn weigh(&self) -> usize {
        let s = |o: &Option<Arc<str>>| o.as_ref().map_or(0, |s| s.len() + 16);
        s(&self.help)
            + s(&self.focus_key)
            + s(&self.src)
            + s(&self.text)
            + s(&self.placeholder)
            + s(&self.key_name)
            + s(&self.title)
            + self.options.iter().map(|o| o.len() + 16).sum::<usize>()
            + self.style.as_ref().map_or(0, |l| 16 + 4 * l.len())
            + 16 * 8
    }
}

/// One op of a batch, its JSON borrowed.
#[derive(Debug, Clone, PartialEq)]
pub enum Op<'a> {
    /// `["style", sid, def]`.
    Style(u32, &'a Value),
    /// `["unstyle", sid]`: a style no node names any more, let go.
    Unstyle(u32),
    /// `["create", id, kind, props]`.
    Create(u32, Kind, Option<&'a Map<String, Value>>),
    /// `["set", id, props]`.
    Set(u32, &'a Map<String, Value>),
    /// `["text", id, string]`.
    Text(u32, &'a str),
    /// `["insert", parent, id, before]` (0: last).
    Insert {
        /// The parent.
        parent: u32,
        /// The node.
        id: u32,
        /// Its sibling after, 0 none.
        before: u32,
    },
    /// `["remove", id]`.
    Remove(u32),
    /// `["reset"]`.
    Reset,
    /// `["mount", id, surface, opts]`.
    Mount(u32, Surface),
    /// `["unmount", id]`.
    Unmount(u32),
    /// `["draw", id, commands]`.
    Draw(u32, &'a Value),
}

impl Op<'_> {
    /// Its name, for a refusal's message.
    #[must_use]
    pub fn name(&self) -> &'static str {
        match self {
            Op::Style(..) => "style",
            Op::Unstyle(_) => "unstyle",
            Op::Create(..) => "create",
            Op::Set(..) => "set",
            Op::Text(..) => "text",
            Op::Insert { .. } => "insert",
            Op::Remove(_) => "remove",
            Op::Reset => "reset",
            Op::Mount(..) => "mount",
            Op::Unmount(_) => "unmount",
            Op::Draw(..) => "draw",
        }
    }
}

/// Why a batch was refused: the op (from 0) and what.
#[derive(Debug, Clone, PartialEq, Eq, thiserror::Error)]
#[error("op {at} ({op}): {why}")]
pub struct Refused {
    /// Its index in the batch.
    pub at: usize,
    /// Its name.
    pub op: &'static str,
    /// Why.
    pub why: String,
}

fn id(v: Option<&Value>, what: &str) -> R<u32> {
    v.ok_or_else(|| format!("it has no {what}")).and_then(|v| int(v, what, 1, MAX_ID))
}

fn surface(name: &Value, opts: Option<&Value>) -> R<Surface> {
    let o = match opts {
        None | Some(Value::Null) => None,
        Some(Value::Object(o)) => Some(o),
        Some(_) => return Err("its options are an object or null".into()),
    };
    let allowed: &[&str] = match name.as_str() {
        Some("hud") => &["region", "hideWithGame"],
        Some("window") => &["focus"],
        Some("settings" | "debug") => &[],
        _ => return Err("its surface is \"hud\", \"window\", \"settings\" or \"debug\"".into()),
    };
    if let Some(o) = o {
        for k in o.keys() {
            if !allowed.contains(&k.as_str()) {
                return Err(format!("a {} mount takes no \"{k}\"", name.as_str().unwrap_or("")));
            }
        }
    }
    let get = |k: &str| o.and_then(|o| o.get(k));
    Ok(match name.as_str() {
        Some("hud") => Surface::Hud {
            region: match get("region") {
                None => 0,
                Some(r) => {
                    let w = word(r, "region", &REGIONS)?;
                    u8::try_from(REGIONS.iter().position(|x| *x == w).unwrap_or(0)).unwrap_or(0)
                }
            },
            alone: get("hideWithGame").map(|v| boolean(v, "hideWithGame")).transpose()? == Some(false),
        },
        Some("window") => {
            Surface::Window { focus: get("focus").map(|v| boolean(v, "focus")).transpose()?.unwrap_or(false) }
        }
        Some("settings") => Surface::Settings,
        _ => Surface::Debug,
    })
}

fn one(a: &[Value]) -> R<Op<'_>> {
    let name = a.first().and_then(Value::as_str).ok_or("an op is an array, its name first")?;
    let want = |n: usize| -> R { if a.len() == n { Ok(()) } else { Err(format!("a {name} op has {n} parts")) } };
    Ok(match name {
        "style" => {
            want(3)?;
            if !a[2].is_object() {
                return Err("a style's definition is an object".into());
            }
            Op::Style(id(a.get(1), "style id")?, &a[2])
        }
        "unstyle" => {
            want(2)?;
            Op::Unstyle(id(a.get(1), "style id")?)
        }
        "create" => {
            want(4)?;
            let kind = a[2]
                .as_str()
                .and_then(Kind::by_name)
                .ok_or_else(|| format!("{} is no kind (Box, Text, Pressable, List ...)", a[2]))?;
            let props = match &a[3] {
                Value::Null => None,
                Value::Object(o) => Some(o),
                _ => return Err("its props are an object or null".into()),
            };
            Op::Create(id(a.get(1), "id")?, kind, props)
        }
        "set" => {
            want(3)?;
            let Value::Object(o) = &a[2] else { return Err("its props are an object".into()) };
            Op::Set(id(a.get(1), "id")?, o)
        }
        "text" => {
            want(3)?;
            let t = a[2].as_str().ok_or("its text is a string")?;
            if t.len() > caps::TEXT_BYTES {
                return Err(format!("a text is at most {} bytes", caps::TEXT_BYTES));
            }
            Op::Text(id(a.get(1), "id")?, t)
        }
        "insert" => {
            want(4)?;
            let before = int(&a[3], "before", 0, MAX_ID)?;
            Op::Insert { parent: id(a.get(1), "parent")?, id: id(a.get(2), "id")?, before }
        }
        "remove" => {
            want(2)?;
            Op::Remove(id(a.get(1), "id")?)
        }
        "reset" => {
            want(1)?;
            Op::Reset
        }
        "mount" => {
            want(4)?;
            Op::Mount(id(a.get(1), "id")?, surface(&a[2], a.get(3))?)
        }
        "unmount" => {
            want(2)?;
            Op::Unmount(id(a.get(1), "id")?)
        }
        "draw" => {
            want(3)?;
            if !a[2].is_array() {
                return Err("its commands are an array".into());
            }
            Op::Draw(id(a.get(1), "id")?, &a[2])
        }
        _ => return Err(format!("\"{name}\" is no op")),
    })
}

/// A batch's ops read (not yet checked against the tree): the first that is not well formed refuses it.
pub fn parse(batch: &Value) -> Result<Vec<Op<'_>>, Refused> {
    let Some(list) = batch.as_array() else {
        return Err(Refused { at: 0, op: "batch", why: "a batch is an array of ops".into() });
    };
    if list.len() > caps::OPS {
        return Err(Refused { at: 0, op: "batch", why: format!("a batch has at most {} ops", caps::OPS) });
    }
    let mut out = Vec::with_capacity(list.len());
    for (at, v) in list.iter().enumerate() {
        let Some(a) = v.as_array() else {
            return Err(Refused { at, op: "?", why: "an op is an array, its name first".into() });
        };
        let op_name = a.first().and_then(Value::as_str).unwrap_or("?");
        let named: &'static str = OP_NAMES.iter().find(|n| **n == op_name).copied().unwrap_or("?");
        out.push(one(a).map_err(|why| Refused { at, op: named, why })?);
    }
    Ok(out)
}

const OP_NAMES: [&str; 11] =
    ["style", "unstyle", "create", "set", "text", "insert", "remove", "reset", "mount", "unmount", "draw"];

/// What the UI thread is told of a batch kept: the same, typed and whole.
#[derive(Debug, Clone)]
pub enum Change {
    /// A style defined.
    Style(u32, Arc<StyleDef>),
    /// A style let go (no node names it).
    Unstyle(u32),
    /// A node made.
    Create(u32, Kind, Arc<NodeProps>),
    /// A node's props, whole.
    Props(u32, Arc<NodeProps>),
    /// A Text's text.
    Text(u32, Arc<str>),
    /// A node put in its place.
    Insert {
        /// Its parent.
        parent: u32,
        /// It.
        id: u32,
        /// Its sibling after (0 none).
        before: u32,
    },
    /// A node and its subtree gone.
    Remove(u32),
    /// Everything of the mod's gone.
    Reset,
    /// A root mounted.
    Mount(u32, Surface),
    /// A root unmounted.
    Unmount(u32),
    /// A Canvas's commands.
    Draw(u32, Arc<CanvasList>),
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn no_src(_: &str) -> R {
        Ok(())
    }

    #[test]
    fn a_batch_reads_each_op_and_names_the_first_wrong_one() {
        let b = json!([["style", 1, {"padding": 8}], ["create", 2, "Box", {"style": 1}], ["insert", 3, 2, 0],
            ["mount", 2, "hud", {"region": "top-right"}]]);
        let ops = parse(&b).unwrap();
        assert_eq!(ops.len(), 4);
        assert_eq!(ops[3], Op::Mount(2, Surface::Hud { region: 2, alone: false }));
        let bad = json!([["create", 1, "Box", null], ["create", 2, "Div", null]]);
        let e = parse(&bad).unwrap_err();
        assert_eq!((e.at, e.op), (1, "create"));
        assert!(e.why.contains("no kind"));
        assert!(parse(&json!([["mount", 1, "window", {"region": "top"}]])).is_err());
        assert!(parse(&json!([["text", 1]])).is_err());
    }

    #[test]
    fn props_are_checked_against_the_kind() {
        let mut p = NodeProps::default();
        let o = json!({"onPress": true, "disabled": true, "style": [1, 2]});
        p.apply(Kind::Pressable, o.as_object().unwrap(), &no_src).unwrap();
        assert_eq!(p.want, want::PRESS);
        assert!(p.disabled);
        assert_eq!(p.style.as_deref(), Some(&[1, 2][..]));
        let mut q = NodeProps::default();
        let e = q.apply(Kind::Text, json!({"onPress": true}).as_object().unwrap(), &no_src).unwrap_err();
        assert!(e.contains("a Text takes no \"onPress\""));
        p.apply(Kind::Pressable, json!({"onPress": null, "disabled": null}).as_object().unwrap(), &no_src).unwrap();
        assert_eq!(p.want, 0);
        assert!(!p.disabled);
        let mut s = NodeProps::default();
        assert!(s.apply(Kind::Slider, json!({"min": 5, "max": 1}).as_object().unwrap(), &no_src).is_err());
    }
}
