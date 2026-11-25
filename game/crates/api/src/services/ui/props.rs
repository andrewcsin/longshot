//! The elements and their props (spec 11.4; `ui.c`'s `props_table`): which element takes which prop, each prop's kind
//! and range, and a node's props read from a batch's JSON ([`props_from`]).
//!
//! A refusal is the text the batch's fault says after its op ("op 3 (create): Text has no prop ..."); its words are
//! the C's, so the players' guide (`assets/modding/docs/ui-channel.md`) and the fake game read the same.

use std::sync::Arc;

use crate::json::{Kind as J, Node, printf_g};

use super::images::{IMAGE_PATH, ImageSet};
use super::snapshot::{ICON_NAMES, Look, align, color, flag, occlude, want};
use super::{NODES, PROPS_BYTES, TEXT_BYTES, WORLD_FAR, WORLD_METRES_MAX, WORLD_METRES_MIN};

/// The closed list of elements (`MKWVK_UI_*`), by their numbers in the snapshot.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
#[repr(u8)]
#[allow(missing_docs)]
pub enum Element {
    Row = 1,
    Column,
    Stack,
    Grid,
    Scroll,
    Spacer,
    Divider,
    Tabs,
    Tab,
    Section,
    Text,
    Image,
    Icon,
    Badge,
    Progress,
    ButtonPrompt,
    Canvas,
    Button,
    Toggle,
    Choice,
    Slider,
    TextInput,
    Keybind,
    List,
    Hud,
    Window,
    SettingsPage,
    World,
    DebugPage,
    /// (12) Two children shown as a before and after split, a divider between them the player drags.
    Compare,
    /// (12) Another mod's settings page, drawn in this tree's place (its nodes are that mod's, as a slot's fillers).
    ModPage,
}

/// Every element, in the order of its number.
pub const ELEMENTS: [Element; 31] = {
    use Element as E;
    [
        E::Row,
        E::Column,
        E::Stack,
        E::Grid,
        E::Scroll,
        E::Spacer,
        E::Divider,
        E::Tabs,
        E::Tab,
        E::Section,
        E::Text,
        E::Image,
        E::Icon,
        E::Badge,
        E::Progress,
        E::ButtonPrompt,
        E::Canvas,
        E::Button,
        E::Toggle,
        E::Choice,
        E::Slider,
        E::TextInput,
        E::Keybind,
        E::List,
        E::Hud,
        E::Window,
        E::SettingsPage,
        E::World,
        E::DebugPage,
        E::Compare,
        E::ModPage,
    ]
};

impl Element {
    /// Its name in a batch (`"Row"`, `"TextInput"`).
    #[must_use]
    pub fn name(self) -> &'static str {
        use Element as E;
        match self {
            E::Row => "Row",
            E::Column => "Column",
            E::Stack => "Stack",
            E::Grid => "Grid",
            E::Scroll => "Scroll",
            E::Spacer => "Spacer",
            E::Divider => "Divider",
            E::Tabs => "Tabs",
            E::Tab => "Tab",
            E::Section => "Section",
            E::Text => "Text",
            E::Image => "Image",
            E::Icon => "Icon",
            E::Badge => "Badge",
            E::Progress => "Progress",
            E::ButtonPrompt => "ButtonPrompt",
            E::Canvas => "Canvas",
            E::Button => "Button",
            E::Toggle => "Toggle",
            E::Choice => "Choice",
            E::Slider => "Slider",
            E::TextInput => "TextInput",
            E::Keybind => "Keybind",
            E::List => "List",
            E::Hud => "Hud",
            E::Window => "Window",
            E::SettingsPage => "SettingsPage",
            E::World => "World",
            E::DebugPage => "DebugPage",
            E::Compare => "Compare",
            E::ModPage => "ModPage",
        }
    }

    /// The element of that name.
    #[must_use]
    pub fn by_name(name: &str) -> Option<Self> {
        ELEMENTS.iter().copied().find(|e| e.name() == name)
    }

    /// Its bit in the elements' masks.
    #[must_use]
    pub const fn bit(self) -> u32 {
        1 << self as u32
    }

    /// One of the surfaces' own elements (mounted, never inserted).
    #[must_use]
    pub fn is_surface(self) -> bool {
        SURFACES & self.bit() != 0
    }

    /// It holds children.
    #[must_use]
    pub fn holds_children(self) -> bool {
        PARENTS & self.bit() != 0
    }
}

const fn e(x: Element) -> u32 {
    x.bit()
}

use Element as El;

const SURFACES: u32 = e(El::Hud) | e(El::Window) | e(El::SettingsPage) | e(El::World) | e(El::DebugPage);
const CONTAINERS: u32 = e(El::Row)
    | e(El::Column)
    | e(El::Stack)
    | e(El::Grid)
    | e(El::Scroll)
    | e(El::Section)
    | e(El::Tabs)
    | e(El::Tab)
    | e(El::List);
const INPUTS: u32 =
    e(El::Button) | e(El::Toggle) | e(El::Choice) | e(El::Slider) | e(El::TextInput) | e(El::Keybind) | e(El::List);
const ELEMENTS_MASK: u32 = !1 & !SURFACES;
/// The elements that hold children: the containers, the surfaces, and Button and Badge (their label).
const PARENTS: u32 = CONTAINERS | SURFACES | e(El::Button) | e(El::Badge) | e(El::Compare);

/// The strings a node's props hold.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(usize)]
pub enum S {
    /// `label`.
    Label,
    /// `title`.
    Title,
    /// `placeholder`.
    Placeholder,
    /// `help`.
    Help,
    /// `unit`.
    Unit,
    /// `focusKey`.
    FocusKey,
    /// A ButtonPrompt's `key`.
    Key,
    /// An Image's `src`, an Icon's `name`.
    Src,
    /// A TextInput's or Keybind's `value`.
    Value,
    /// A Window's `id`.
    Id,
}

const S_COUNT: usize = 10;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum K {
    Num,
    Int,
    Bool,
    Str,
    Enum,
    Color,
    Pad,
    Grow,
    Event,
    Options,
    Value,
    Size,
    At,
    Vec,
    Icon,
}

/// The props, by their numbers in a node's `has` bits.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
#[allow(missing_docs)]
pub enum P {
    Width,
    Height,
    Grow,
    Gap,
    Padding,
    Align,
    Justify,
    Wrap,
    Columns,
    Color,
    Size,
    Weight,
    Outline,
    Title,
    Label,
    Help,
    Placeholder,
    Value,
    Min,
    Max,
    Step,
    Unit,
    Options,
    Selected,
    MaxLength,
    Disabled,
    FocusKey,
    AutoFocus,
    Src,
    Name,
    Action,
    Key,
    Region,
    Anchor,
    Margin,
    Id,
    At,
    Offset,
    MaxDistance,
    Fade,
    Occlude,
    Billboard,
    Metres,
    Fit,
    Tint,
    OnPress,
    OnChange,
    OnSubmit,
    OnFocus,
    OnBlur,
    OnClose,
    OnLayout,
    X,
    Y,
    Resizable,
    Fullscreen,
    OnMove,
    OnResize,
    OnPointer,
    TextAlign,
    OnOpen,
    Follow,
    Item,
    Multiline,
    CommitOnRelease,
    Pad,
    PassInput,
    Dock,
    OnReset,
    Of,
}

const P_COUNT: usize = 70;

struct Prop {
    name: &'static str,
    kind: K,
    s: Option<S>,
    /// The range (a text's least and most bytes; an event's `want` bit in `lo`).
    lo: f64,
    hi: f64,
    names: &'static [&'static str],
    elems: u32,
}

const ALIGN_NAMES: &[&str] = &["start", "center", "end", "stretch"];
const JUSTIFY_NAMES: &[&str] = &["start", "center", "end", "between", "around"];
const WEIGHT_NAMES: &[&str] = &["regular", "bold"];
const ACTION_NAMES: &[&str] = &["confirm", "back", "updown", "leftright", "tabs", "key"];
const REGION_NAMES: &[&str] =
    &["top-left", "top", "top-right", "left", "center", "right", "bottom-left", "bottom", "bottom-right"];
const ANCHOR_NAMES: &[&str] = &["start", "center", "end"];
/// (`MKWVK_UI_OCCLUDE_*`; `true` is "hide" and `false` "none", as the spec writes `occlude`)
const OCCLUDE_NAMES: &[&str] = &["hide", "fade", "none", "depth"];
const FIT_NAMES: &[&str] = &["contain", "cover", "fill", "none"];
const FOLLOW_NAMES: &[&str] = &["none", "end"];
const COLOR_TOKENS: &[&str] = &["accent", "muted", "danger", "ink"];

const fn pr(
    name: &'static str,
    kind: K,
    s: Option<S>,
    lo: f64,
    hi: f64,
    names: &'static [&'static str],
    elems: u32,
) -> Prop {
    Prop { name, kind, s, lo, hi, names, elems }
}

const fn ev(name: &'static str, bit: u32, elems: u32) -> Prop {
    pr(name, K::Event, None, bit as f64, 0.0, &[], elems)
}

#[allow(clippy::cast_precision_loss)]
static PROPS: [Prop; P_COUNT] = [
    pr("width", K::Num, None, 0.0, 8192.0, &[], ELEMENTS_MASK | e(El::Window)),
    pr("height", K::Num, None, 0.0, 8192.0, &[], ELEMENTS_MASK | e(El::Window)),
    pr("grow", K::Grow, None, 0.0, 64.0, &[], ELEMENTS_MASK),
    pr("gap", K::Num, None, 0.0, 512.0, &[], CONTAINERS | SURFACES),
    pr("padding", K::Pad, None, 0.0, 512.0, &[], CONTAINERS | SURFACES | e(El::Button) | e(El::Badge)),
    pr("align", K::Enum, None, 0.0, 0.0, ALIGN_NAMES, CONTAINERS | SURFACES),
    pr(
        "justify",
        K::Enum,
        None,
        0.0,
        0.0,
        JUSTIFY_NAMES,
        e(El::Row) | e(El::Column) | e(El::Stack) | e(El::Scroll) | e(El::Section) | e(El::Tab) | SURFACES,
    ),
    pr("wrap", K::Bool, None, 0.0, 0.0, &[], e(El::Row) | e(El::Column) | e(El::Text)),
    pr("columns", K::Int, None, 1.0, 32.0, &[], e(El::Grid)),
    pr(
        "color",
        K::Color,
        None,
        0.0,
        0.0,
        &[],
        e(El::Text) | e(El::Badge) | e(El::Progress) | e(El::Divider) | e(El::Icon) | e(El::Section),
    ),
    pr("size", K::Size, None, 0.0, 4096.0, &[], e(El::Text) | e(El::Icon) | e(El::Spacer)),
    pr("weight", K::Enum, None, 0.0, 0.0, WEIGHT_NAMES, e(El::Text)),
    pr(
        "outline",
        K::Bool,
        None,
        0.0,
        0.0,
        &[],
        e(El::Text)
            | e(El::Badge)
            | e(El::Row)
            | e(El::Column)
            | e(El::Stack)
            | e(El::Grid)
            | e(El::Scroll)
            | e(El::Section)
            | e(El::Hud)
            | e(El::World),
    ),
    pr(
        "title",
        K::Str,
        Some(S::Title),
        0.0,
        256.0,
        &[],
        e(El::Section) | e(El::Tab) | e(El::Window) | e(El::DebugPage) | e(El::Hud),
    ),
    pr(
        "label",
        K::Str,
        Some(S::Label),
        0.0,
        256.0,
        &[],
        e(El::Toggle) | e(El::Choice) | e(El::Slider) | e(El::TextInput) | e(El::Keybind),
    ),
    pr("help", K::Str, Some(S::Help), 0.0, 1024.0, &[], INPUTS),
    pr("placeholder", K::Str, Some(S::Placeholder), 0.0, 256.0, &[], e(El::TextInput)),
    pr(
        "value",
        K::Value,
        Some(S::Value),
        -1e9,
        1e9,
        &[],
        e(El::Toggle)
            | e(El::Choice)
            | e(El::Slider)
            | e(El::Progress)
            | e(El::TextInput)
            | e(El::Keybind)
            | e(El::Compare),
    ),
    pr("min", K::Num, None, -1e9, 1e9, &[], e(El::Slider)),
    pr("max", K::Num, None, -1e9, 1e9, &[], e(El::Slider) | e(El::Progress)),
    pr("step", K::Num, None, 0.0, 1e9, &[], e(El::Slider)),
    pr("unit", K::Str, Some(S::Unit), 0.0, 16.0, &[], e(El::Slider)),
    // (a Slider's own value texts, 12: one for each step from min)
    pr("options", K::Options, None, 0.0, 0.0, &[], e(El::Choice) | e(El::Slider)),
    pr("selected", K::Int, None, 0.0, (NODES - 1) as f64, &[], e(El::Tabs) | e(El::List) | e(El::Scroll)),
    pr("maxLength", K::Int, None, 1.0, TEXT_BYTES as f64, &[], e(El::TextInput)),
    pr("disabled", K::Bool, None, 0.0, 0.0, &[], INPUTS),
    pr("focusKey", K::Str, Some(S::FocusKey), 0.0, 64.0, &[], INPUTS),
    pr("autoFocus", K::Bool, None, 0.0, 0.0, &[], INPUTS),
    pr("src", K::Str, Some(S::Src), 1.0, IMAGE_PATH as f64, &[], e(El::Image)),
    pr("name", K::Icon, Some(S::Src), 0.0, 64.0, &ICON_NAMES, e(El::Icon)),
    pr("action", K::Enum, None, 0.0, 0.0, ACTION_NAMES, e(El::ButtonPrompt)),
    pr("key", K::Str, Some(S::Key), 0.0, 32.0, &[], e(El::ButtonPrompt)),
    pr("region", K::Enum, None, 0.0, 0.0, REGION_NAMES, e(El::Hud)),
    pr("anchor", K::Enum, None, 0.0, 0.0, ANCHOR_NAMES, e(El::Hud)),
    pr("margin", K::Num, None, 0.0, 512.0, &[], e(El::Hud)),
    pr("id", K::Str, Some(S::Id), 1.0, 64.0, &[], e(El::Window) | e(El::Hud)),
    pr("at", K::At, None, 0.0, 0.0, &[], e(El::World)),
    pr("offset", K::Vec, None, -100.0, 100.0, &[], e(El::World)),
    pr("maxDistance", K::Num, None, 0.5, WORLD_FAR, &[], e(El::World)),
    pr("fade", K::Num, None, 0.0, WORLD_FAR, &[], e(El::World)),
    pr("occlude", K::Enum, None, 0.0, 0.0, OCCLUDE_NAMES, e(El::World)),
    pr("billboard", K::Bool, None, 0.0, 0.0, &[], e(El::World)),
    pr("metres", K::Num, None, WORLD_METRES_MIN, WORLD_METRES_MAX, &[], e(El::World)),
    pr("fit", K::Enum, None, 0.0, 0.0, FIT_NAMES, e(El::Image)),
    pr("tint", K::Color, None, 0.0, 0.0, &[], e(El::Image)),
    ev("onPress", want::PRESS, e(El::Button) | e(El::List)),
    ev(
        "onChange",
        want::CHANGE,
        e(El::Toggle)
            | e(El::Choice)
            | e(El::Slider)
            | e(El::TextInput)
            | e(El::Keybind)
            | e(El::List)
            | e(El::Tabs)
            | e(El::Compare),
    ),
    ev("onSubmit", want::SUBMIT, e(El::TextInput)),
    ev("onFocus", want::FOCUS, INPUTS),
    ev("onBlur", want::BLUR, INPUTS),
    ev("onClose", want::CLOSE, e(El::Window) | e(El::DebugPage)),
    ev("onLayout", want::LAYOUT, ELEMENTS_MASK | SURFACES),
    // (a window's place, its frame's top-left in the virtual space, and whether the player may resize it)
    pr("x", K::Num, None, 0.0, 8192.0, &[], e(El::Window)),
    pr("y", K::Num, None, 0.0, 8192.0, &[], e(El::Window)),
    pr("resizable", K::Bool, None, 0.0, 0.0, &[], e(El::Window)),
    // (the whole virtual screen, under the game's title bar)
    pr("fullscreen", K::Bool, None, 0.0, 0.0, &[], e(El::Window)),
    ev("onMove", want::MOVE, e(El::Window)),
    ev("onResize", want::RESIZE, e(El::Window)),
    ev("onPointer", want::POINTER, e(El::Canvas)),
    // (a Text's lines across its box)
    pr("textAlign", K::Enum, None, 0.0, 0.0, ANCHOR_NAMES, e(El::Text)),
    // (a debug page opened by the player)
    ev("onOpen", want::OPEN, e(El::DebugPage)),
    // (a Scroll or a List kept at its end while it is at its end)
    pr("follow", K::Enum, None, 0.0, 0.0, FOLLOW_NAMES, e(El::Scroll) | e(El::List)),
    // (an Icon of the game's own: the item's icon, by its name)
    pr("item", K::Str, None, 1.0, 63.0, &[], e(El::Icon)),
    // (12) a TextInput of several lines; a heavy Slider set once its drag ends; a Keybind that takes a gamepad's button
    pr("multiline", K::Bool, None, 0.0, 0.0, &[], e(El::TextInput)),
    pr("commitOnRelease", K::Bool, None, 0.0, 0.0, &[], e(El::Slider)),
    pr("pad", K::Bool, None, 0.0, 0.0, &[], e(El::Keybind)),
    // (12) a window that leaves the game its input and its picture undimmed, and a window docked at the screen's edge
    pr("passInput", K::Bool, None, 0.0, 0.0, &[], e(El::Window)),
    pr("dock", K::Enum, None, 0.0, 0.0, DOCK_NAMES, e(El::Window)),
    // (12) Delete on an input: its default asked for
    ev("onReset", want::RESET, INPUTS),
    // (12) a ModPage's mod, by its id
    pr("of", K::Str, Some(S::Key), 1.0, 64.0, &[], e(El::ModPage)),
];

/// A window's `dock` (`MkwVkUiNode.text_align` for a Window): none, or the screen's edge it is docked at.
pub const DOCK_NAMES: &[&str] = &["none", "top", "bottom", "left", "right"];

/// A Choice's options, at most.
pub const OPTIONS_MAX: usize = 64;
/// One option's text, at most bytes.
pub const OPTION_BYTES: usize = 128;
/// The size tokens, virtual px (the Insert menu's 14, 18, 21 and 24 points at 1080 lines).
const TEXT_SIZES: [f32; 4] = [21.0, 27.0, 32.0, 36.0];
const SIZE_NAMES: &[&str] = &["small", "body", "large", "title"];
/// Metres from the world's origin a World point may be.
pub const WORLD_FAR_ORIGIN: f64 = 1e6;

/// Where a World root is: a point (metres, the game's axes) or an actor (its handle's slot and generation).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub enum WorldAt {
    /// Nowhere given.
    #[default]
    None,
    /// A point.
    Point([f64; 3]),
    /// An actor, by its handle.
    Actor {
        /// Its slot.
        id: u32,
        /// Its generation.
        generation: u32,
    },
}

/// A node's props: its numbers as the snapshot has them, its strings, and what the surfaces' elements keep.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Props {
    /// `1 << P`: the props given.
    pub has: u128,
    /// The numbers the renderer reads.
    pub look: Look,
    /// The strings, by [`S`].
    pub s: [Option<Arc<str>>; S_COUNT],
    /// A Choice's options.
    pub options: Arc<[Arc<str>]>,
    /// A Hud's region.
    pub region: u8,
    /// A Hud's anchor.
    pub anchor: u8,
    /// A Hud's margin.
    pub margin: f32,
    /// A World's place.
    pub at: WorldAt,
    /// A World's offset, metres added to its place.
    pub offset: [f64; 3],
    /// A World's maxDistance, metres.
    pub max_distance: f32,
    /// A World's fade, metres.
    pub fade: f32,
    /// A World's occlude.
    pub occlude: u8,
    /// A World faces the camera.
    pub billboard: bool,
    /// A World's height in the world, metres.
    pub metres: f32,
    /// A Window's place, virtual px.
    pub x: f32,
    /// Likewise.
    pub y: f32,
    /// A Window the player may resize.
    pub resizable: bool,
    /// A Window that fills the screen.
    pub fullscreen: bool,
    /// An Image's picture: the mod's image's id.
    pub image: Option<u32>,
}

impl Props {
    /// Whether prop `p` was given.
    #[must_use]
    pub fn has(&self, p: P) -> bool {
        self.has >> p as u32 & 1 == 1
    }

    /// A string prop.
    #[must_use]
    pub fn str(&self, s: S) -> Option<&Arc<str>> {
        self.s[s as usize].as_ref()
    }

    /// What they count against [`PROPS_BYTES`]: their strings' bytes, and 16 for each prop given.
    #[must_use]
    pub fn bytes(&self) -> usize {
        let strings: usize = self.s.iter().flatten().map(|s| s.len()).sum();
        let options: usize = self.options.iter().map(|o| o.len() + 1).sum();
        strings + options + 16 * self.has.count_ones() as usize
    }
}

/// A whole number of the range.
fn is_int(v: &Node, lo: f64, hi: f64) -> Option<f64> {
    v.as_f64().filter(|n| n.fract() == 0.0 && *n >= lo && *n <= hi)
}

/// The index of a string among `names`.
fn enum_of(v: &Node, names: &[&str]) -> Option<usize> {
    let s = v.as_str()?;
    names.iter().position(|n| *n == s)
}

/// A name a window's id, a slot's name and a mount's id may be: 1 to 64 of a-z, A-Z, 0-9, `.`, `_`, `:` and `-`.
#[must_use]
pub fn name_ok(s: &str) -> bool {
    !s.is_empty() && s.len() <= 64 && s.bytes().all(|c| c.is_ascii_alphanumeric() || b"._:-".contains(&c))
}

/// `{x, y, z}`, each a number from `lo` to `hi`.
pub(crate) fn vec_of(v: &Node, lo: f64, hi: f64) -> Option<[f64; 3]> {
    let J::Object(members) = &v.kind else { return None };
    let mut out = [0.0; 3];
    let mut got = 0u8;
    for (k, c) in members {
        let i = match k.as_str() {
            "x" => 0,
            "y" => 1,
            "z" => 2,
            _ => return None,
        };
        let n = c.as_f64().filter(|n| *n >= lo && *n <= hi)?;
        if got >> i & 1 == 1 {
            return None;
        }
        out[i] = n;
        got |= 1 << i;
    }
    (got == 7).then_some(out)
}

/// A World's `at`: `{x, y, z}` or `{actor: {id, generation}}` (an Actor handle's, as the reconciler sends it).
pub(crate) fn at_of(v: &Node) -> Option<WorldAt> {
    let J::Object(members) = &v.kind else { return None };
    if let [(k, h)] = members.as_slice()
        && k == "actor"
    {
        let J::Object(hm) = &h.kind else { return None };
        let (mut id, mut generation, mut got) = (0u32, 0u32, 0u8);
        for (k, c) in hm {
            let i = match k.as_str() {
                "id" => 0,
                "generation" => 1,
                _ => return None,
            };
            let n = is_int(c, if i == 1 { 0.0 } else { 1.0 }, 4_294_967_295.0)?;
            if got >> i & 1 == 1 {
                return None;
            }
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let n = n as u32;
            if i == 1 {
                generation = n;
            } else {
                id = n;
            }
            got |= 1 << i;
        }
        return (got == 3).then_some(WorldAt::Actor { id, generation });
    }
    vec_of(v, -WORLD_FAR_ORIGIN, WORLD_FAR_ORIGIN).map(WorldAt::Point)
}

/// `"#rrggbb"` as `0xRRGGBB`.
fn rgb_of(s: &str) -> Option<u32> {
    let hex = s.strip_prefix('#')?;
    (hex.len() == 6 && hex.bytes().all(|c| c.is_ascii_hexdigit())).then(|| u32::from_str_radix(hex, 16).ok()).flatten()
}

fn g(v: f64) -> String {
    printf_g(v, 6)
}

fn set_flag(flags: &mut u32, bit: u32, on: bool) {
    if on {
        *flags |= bit;
    } else {
        *flags &= !bit;
    }
}

/// Prop `k` taken off.
fn clear_prop(p: &mut Props, k: P) {
    let n = &mut p.look;
    p.has &= !(1u128 << k as u32);
    let d = &PROPS[k as usize];
    if k == P::Src || k == P::Item {
        p.image = None;
    }
    if k == P::Name {
        n.icon = 0;
    }
    if let Some(s) = d.s
        && k != P::Value
    {
        p.s[s as usize] = None;
        return;
    }
    match k {
        P::Width => {
            n.width = 0.0;
            n.flags &= !flag::HAS_WIDTH;
        }
        P::Height => {
            n.height = 0.0;
            n.flags &= !flag::HAS_HEIGHT;
        }
        P::Grow => n.grow = 0.0,
        P::Gap => {
            n.gap = 0.0;
            n.flags &= !flag::HAS_GAP;
        }
        P::Padding => {
            n.padding = [0.0; 4];
            n.flags &= !flag::HAS_PADDING;
        }
        P::Align => n.align = align::DEFAULT,
        P::Justify => n.justify = 0,
        P::Wrap => n.flags &= !(flag::WRAP | flag::HAS_WRAP),
        P::Columns => n.columns = 0,
        P::Color | P::Tint => {
            n.color = color::DEFAULT;
            n.rgb = 0;
        }
        P::Size => n.size = 0.0,
        P::Weight => n.flags &= !flag::BOLD,
        P::Outline => n.flags &= !flag::OUTLINE,
        P::Follow => n.flags &= !flag::FOLLOW_END,
        P::Multiline => n.flags &= !flag::MULTILINE,
        P::CommitOnRelease => n.flags &= !flag::COMMIT_ON_RELEASE,
        P::Pad => n.flags &= !flag::PAD,
        P::PassInput => n.flags &= !flag::PASS_INPUT,
        P::Dock => n.text_align = 0,
        P::Value => {
            n.value = 0.0;
            p.s[S::Value as usize] = None;
        }
        P::Min => n.min = 0.0,
        P::Max => n.max = 0.0,
        P::Step => n.step = 0.0,
        P::Options => p.options = Arc::from(Vec::new()),
        P::Selected => {
            n.selected = 0;
            n.flags &= !flag::HAS_SELECTED;
        }
        P::MaxLength => n.max_length = 0,
        P::Disabled => n.flags &= !flag::DISABLED,
        P::AutoFocus => n.flags &= !flag::AUTOFOCUS,
        P::Action => n.prompt = 0,
        P::Region => p.region = 0,
        P::Anchor => p.anchor = 0,
        P::Margin => p.margin = 0.0,
        P::At => p.at = WorldAt::None,
        P::Offset => p.offset = [0.0; 3],
        P::MaxDistance => p.max_distance = 0.0,
        P::Fade => p.fade = 0.0,
        P::Occlude => p.occlude = 0,
        P::Billboard => p.billboard = false,
        P::Metres => p.metres = 0.0,
        P::X => p.x = 0.0,
        P::Y => p.y = 0.0,
        P::Resizable => p.resizable = false,
        P::Fullscreen => p.fullscreen = false,
        P::TextAlign => n.text_align = align::DEFAULT,
        P::Fit => n.fit = 0,
        _ => {
            if d.kind == K::Event {
                #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
                let bit = d.lo as u32;
                n.events &= !bit;
            }
        }
    }
}

/// The prop of that name.
fn prop_by_name(name: &str) -> Option<P> {
    let i = PROPS.iter().position(|p| p.name == name)?;
    // (the table is in P's order, P_COUNT long: a test checks it)
    Some(P_ALL[i])
}

const P_ALL: [P; P_COUNT] = {
    use P::*;
    [
        Width,
        Height,
        Grow,
        Gap,
        Padding,
        Align,
        Justify,
        Wrap,
        Columns,
        Color,
        Size,
        Weight,
        Outline,
        Title,
        Label,
        Help,
        Placeholder,
        Value,
        Min,
        Max,
        Step,
        Unit,
        Options,
        Selected,
        MaxLength,
        Disabled,
        FocusKey,
        AutoFocus,
        Src,
        Name,
        Action,
        Key,
        Region,
        Anchor,
        Margin,
        Id,
        At,
        Offset,
        MaxDistance,
        Fade,
        Occlude,
        Billboard,
        Metres,
        Fit,
        Tint,
        OnPress,
        OnChange,
        OnSubmit,
        OnFocus,
        OnBlur,
        OnClose,
        OnLayout,
        X,
        Y,
        Resizable,
        Fullscreen,
        OnMove,
        OnResize,
        OnPointer,
        TextAlign,
        OnOpen,
        Follow,
        Item,
        Multiline,
        CommitOnRelease,
        Pad,
        PassInput,
        Dock,
        OnReset,
        Of,
    ]
};

/// One prop of an element `t` set from its JSON value (`null`: taken off), the mod's images at hand for an Image's
/// `src`. `Err` says why not.
#[allow(clippy::too_many_lines, clippy::cast_possible_truncation, clippy::cast_sign_loss, clippy::cast_precision_loss)]
fn apply_prop(images: &mut ImageSet, p: &mut Props, t: Element, name: &str, v: &Node) -> Result<(), String> {
    let tn = t.name();
    let Some(k) = prop_by_name(name) else {
        let shown: String = name.chars().take(40).collect();
        return Err(format!("{tn} has no prop \"{shown}\" (docs/modding/ui-channel.md lists each element's)"));
    };
    let d = &PROPS[k as usize];
    if d.elems & t.bit() == 0 {
        return Err(format!("{tn} takes no \"{}\"", d.name));
    }
    if v.kind == J::Null {
        clear_prop(p, k);
        return Ok(());
    }
    let n = &mut p.look;
    match d.kind {
        K::Num => {
            let Some(x) = v.as_f64().filter(|x| *x >= d.lo && *x <= d.hi) else {
                return Err(format!("{tn}'s \"{}\" is a number from {} to {}", d.name, g(d.lo), g(d.hi)));
            };
            match k {
                P::Width => {
                    n.width = x as f32;
                    n.flags |= flag::HAS_WIDTH;
                }
                P::Height => {
                    n.height = x as f32;
                    n.flags |= flag::HAS_HEIGHT;
                }
                P::Gap => {
                    n.gap = x as f32;
                    n.flags |= flag::HAS_GAP;
                }
                P::Min => n.min = x,
                P::Max => n.max = x,
                P::Step => n.step = x,
                P::Margin => p.margin = x as f32,
                P::MaxDistance => p.max_distance = x as f32,
                P::Fade => p.fade = x as f32,
                P::Metres => p.metres = x as f32,
                P::X => p.x = x as f32,
                P::Y => p.y = x as f32,
                _ => {}
            }
        }
        K::At => {
            p.at = at_of(v).ok_or_else(|| {
                format!(
                    "World's \"at\" is a point {{x, y, z}} (metres, each within {} of the origin) or an actor {{actor: {{id, \
                     generation}}}} (its handle's)",
                    g(WORLD_FAR_ORIGIN)
                )
            })?;
        }
        K::Vec => {
            p.offset = vec_of(v, d.lo, d.hi).ok_or_else(|| {
                format!("World's \"offset\" is {{x, y, z}}, metres, each from {} to {}", g(d.lo), g(d.hi))
            })?;
        }
        K::Int => {
            let Some(x) = is_int(v, d.lo, d.hi) else {
                return Err(format!("{tn}'s \"{}\" is a whole number from {} to {}", d.name, g(d.lo), g(d.hi)));
            };
            match k {
                P::Columns => n.columns = x as i32,
                P::Selected => {
                    n.selected = x as i32;
                    n.flags |= flag::HAS_SELECTED;
                }
                P::MaxLength => n.max_length = x as i32,
                _ => {}
            }
        }
        K::Bool | K::Event => {
            let J::Bool(on) = v.kind else {
                let extra = if d.kind == K::Event {
                    " (the reconciler sends true for a handler it holds; never a function)"
                } else {
                    ""
                };
                return Err(format!("{tn}'s \"{}\" is true or false{extra}", d.name));
            };
            if d.kind == K::Event {
                set_flag(&mut n.events, d.lo as u32, on);
            } else {
                match k {
                    P::Wrap => {
                        n.flags |= flag::HAS_WRAP;
                        set_flag(&mut n.flags, flag::WRAP, on);
                    }
                    P::Outline => set_flag(&mut n.flags, flag::OUTLINE, on),
                    P::Disabled => set_flag(&mut n.flags, flag::DISABLED, on),
                    P::AutoFocus => set_flag(&mut n.flags, flag::AUTOFOCUS, on),
                    P::Billboard => p.billboard = on,
                    P::Resizable => p.resizable = on,
                    P::Fullscreen => p.fullscreen = on,
                    P::Multiline => set_flag(&mut n.flags, flag::MULTILINE, on),
                    P::CommitOnRelease => set_flag(&mut n.flags, flag::COMMIT_ON_RELEASE, on),
                    P::Pad => set_flag(&mut n.flags, flag::PAD, on),
                    P::PassInput => set_flag(&mut n.flags, flag::PASS_INPUT, on),
                    _ => {}
                }
            }
        }
        K::Str => {
            let Some(s) = v.as_str().filter(|s| s.len() as f64 <= d.hi && s.len() as f64 >= d.lo) else {
                return Err(format!("{tn}'s \"{}\" is text of {} to {} bytes", d.name, g(d.lo), g(d.hi)));
            };
            if k == P::Id && !name_ok(s) {
                return Err(format!("{tn}'s \"id\" is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'"));
            }
            if k == P::Src {
                // (the mod's image of that file: shared with its other nodes that show it, decoded once)
                let id = images.get(s).map_err(|why| format!("Image's \"src\": {why}"))?;
                p.image = Some(id);
            }
            if k == P::Item {
                // (the game's icon of that item, read from its own textures: drawn in the Icon's place)
                let id = images.item(s).map_err(|why| format!("Icon's \"item\": {why}"))?;
                p.image = Some(id);
            }
            if let Some(slot) = d.s {
                p.s[slot as usize] = Some(Arc::from(s));
            }
        }
        K::Icon => {
            let Some(i) = enum_of(v, d.names) else {
                let shown: String = v.as_str().unwrap_or("?").chars().take(40).collect();
                return Err(format!(
                    "Icon's \"name\" is one of the built-in icons (\"heart\", \"rupee\", \"star\"...: docs/modding/ui.md \
                     lists them), not \"{shown}\""
                ));
            };
            p.s[S::Src as usize] = v.as_str().map(Arc::from);
            n.icon = i as u8;
        }
        K::Enum => {
            if k == P::Occlude
                && let J::Bool(on) = v.kind
            {
                p.occlude = if on { occlude::HIDE } else { occlude::NONE };
            } else {
                let Some(i) = enum_of(v, d.names) else {
                    let list: Vec<String> = d.names.iter().map(|n| format!("\"{n}\"")).collect();
                    return Err(format!("{tn}'s \"{}\" is one of {}", d.name, list.join(", ")));
                };
                let i8 = i as u8;
                match k {
                    P::Align => n.align = i8 + 1,
                    P::Justify => n.justify = i8,
                    P::Weight => set_flag(&mut n.flags, flag::BOLD, i == 1),
                    P::Action => n.prompt = i8,
                    P::Region => p.region = i8,
                    P::Anchor => p.anchor = i8 + 1,
                    P::TextAlign => n.text_align = i8 + 1,
                    P::Dock => n.text_align = i8,
                    P::Occlude => p.occlude = i8,
                    P::Fit => n.fit = i8,
                    P::Follow => set_flag(&mut n.flags, flag::FOLLOW_END, i == 1),
                    _ => {}
                }
            }
        }
        K::Color => {
            if let Some(i) = enum_of(v, COLOR_TOKENS) {
                n.color = color::ACCENT + i as u8;
                n.rgb = 0;
            } else if let Some(rgb) = v.as_str().and_then(rgb_of) {
                n.color = color::RGB;
                n.rgb = rgb;
            } else {
                return Err(format!(
                    "{tn}'s \"{}\" is \"accent\", \"muted\", \"danger\", \"ink\" or \"#rrggbb\" (style is tokens, not CSS)",
                    d.name
                ));
            }
        }
        K::Pad => {
            let bad = || {
                format!(
                    "{tn}'s \"padding\" is a number, [vertical, horizontal] or [top, right, bottom, left], each 0 to 512"
                )
            };
            let ok = |x: &Node| x.as_f64().filter(|x| *x >= d.lo && *x <= d.hi).map(|x| x as f32);
            let pad = match &v.kind {
                J::Number(_) => {
                    let x = ok(v).ok_or_else(bad)?;
                    [x; 4]
                }
                J::Array(a) if a.len() == 2 || a.len() == 4 => {
                    let got: Vec<f32> = a.iter().map(ok).collect::<Option<_>>().ok_or_else(bad)?;
                    if got.len() == 2 { [got[0], got[1], got[0], got[1]] } else { [got[0], got[1], got[2], got[3]] }
                }
                _ => return Err(bad()),
            };
            n.padding = pad;
            n.flags |= flag::HAS_PADDING;
        }
        K::Grow => match v.kind {
            J::Bool(on) => n.grow = if on { 1.0 } else { 0.0 },
            J::Number(x) if (d.lo..=d.hi).contains(&x) => n.grow = x as f32,
            _ => return Err(format!("{tn}'s \"grow\" is true, false or a number from 0 to 64")),
        },
        K::Size => {
            if t == El::Spacer {
                let Some(x) = v.as_f64().filter(|x| *x >= 0.0 && *x <= d.hi) else {
                    return Err("Spacer's \"size\" is a number from 0 to 4096 (its length)".into());
                };
                n.size = x as f32;
            } else if let Some(i) = enum_of(v, SIZE_NAMES) {
                n.size = TEXT_SIZES[i];
            } else if let Some(x) = v.as_f64().filter(|x| (8.0..=96.0).contains(x)) {
                n.size = x as f32;
            } else {
                return Err(format!(
                    "{tn}'s \"size\" is \"small\", \"body\", \"large\", \"title\" or a number from 8 to 96"
                ));
            }
        }
        K::Options => {
            let J::Array(a) = &v.kind else {
                return Err(format!("Choice's \"options\" is an array of at most {OPTIONS_MAX} texts"));
            };
            if a.len() > OPTIONS_MAX {
                return Err(format!("Choice's \"options\" is an array of at most {OPTIONS_MAX} texts"));
            }
            let mut out = Vec::with_capacity(a.len());
            for c in a {
                match c.as_str() {
                    Some(s) if s.len() <= OPTION_BYTES => out.push(Arc::<str>::from(s)),
                    _ => return Err(format!("Choice's \"options\" are texts of at most {OPTION_BYTES} bytes")),
                }
            }
            p.options = Arc::from(out);
        }
        K::Value => match t {
            El::Toggle => {
                let J::Bool(on) = v.kind else { return Err("Toggle's \"value\" is true or false".into()) };
                n.value = if on { 1.0 } else { 0.0 };
            }
            #[allow(clippy::cast_precision_loss)]
            El::Choice => {
                let Some(x) = is_int(v, 0.0, (OPTIONS_MAX - 1) as f64) else {
                    return Err(format!("Choice's \"value\" is an option's index, 0 to {}", OPTIONS_MAX - 1));
                };
                n.value = x;
            }
            El::Slider | El::Progress => {
                let Some(x) = v.as_f64().filter(|x| *x >= d.lo && *x <= d.hi) else {
                    return Err(format!("{tn}'s \"value\" is a number"));
                };
                n.value = x;
            }
            _ => {
                // (TextInput, Keybind: text)
                let most = if t == El::TextInput { TEXT_BYTES } else { 32 };
                let Some(s) = v.as_str().filter(|s| s.len() <= most) else {
                    return Err(format!("{tn}'s \"value\" is text of at most {most} bytes"));
                };
                p.s[S::Value as usize] = Some(Arc::from(s));
            }
        },
    }
    p.has |= 1u128 << k as u32;
    Ok(())
}

/// The props of an element from a JSON object (or `null`), over `base` (a copy: `base` is left as it is).
pub(crate) fn props_from(
    images: &mut ImageSet,
    t: Element,
    base: Option<&Props>,
    obj: Option<&Node>,
) -> Result<Props, String> {
    let mut p = base.cloned().unwrap_or_default();
    match obj.map(|o| &o.kind) {
        None | Some(J::Null) => {}
        Some(J::Object(members)) => {
            for (k, v) in members {
                apply_prop(images, &mut p, t, k, v)?;
            }
        }
        Some(_) => return Err("props are an object of plain values".into()),
    }
    let bytes = p.bytes();
    if bytes > PROPS_BYTES {
        return Err(format!("its props come to {bytes} bytes, over the {PROPS_BYTES} a node may have"));
    }
    Ok(p)
}

/// Whether a child of element `c` may go into a parent of element `p`: `None`, or why not.
#[must_use]
pub fn fits(p: Element, c: Element) -> Option<&'static str> {
    if !p.holds_children() {
        return Some("takes no children");
    }
    if c.is_surface() {
        return Some(
            "cannot hold a surface (Hud, Window, SettingsPage, DebugPage and World are mounted, not inserted)",
        );
    }
    if p == El::Tabs && c != El::Tab {
        return Some("holds only Tab");
    }
    if c == El::Tab && p != El::Tabs {
        return Some("cannot hold a Tab (a Tab goes in Tabs)");
    }
    None
}

/// A HUD mount's region by name.
pub(crate) fn region_of(v: &Node) -> Option<u8> {
    enum_of(v, REGION_NAMES).and_then(|i| u8::try_from(i).ok())
}

/// A HUD mount's anchor by name ([`align::START`] to [`align::END`]).
pub(crate) fn anchor_of(v: &Node) -> Option<u8> {
    enum_of(v, ANCHOR_NAMES).and_then(|i| u8::try_from(i + 1).ok())
}

/// A World mount's occlude by name.
pub(crate) fn occlude_of(v: &Node) -> Option<u8> {
    match v.kind {
        J::Bool(on) => Some(if on { occlude::HIDE } else { occlude::NONE }),
        _ => enum_of(v, OCCLUDE_NAMES).and_then(|i| u8::try_from(i).ok()),
    }
}

/// An image fit by name.
pub(crate) fn fit_of(v: &Node) -> Option<u8> {
    enum_of(v, FIT_NAMES).and_then(|i| u8::try_from(i).ok())
}

/// A draw command's colour: `null` (none), a token, `"#rrggbb"` or `"#rrggbbaa"`: its kind and `0xRRGGBBAA`.
pub(crate) fn draw_color(v: &Node) -> Option<(u8, u32)> {
    use super::snapshot::draw;
    match &v.kind {
        J::Null => Some((draw::NONE, 0)),
        J::String(s) => {
            if let Some(i) = COLOR_TOKENS.iter().position(|t| t == s) {
                return Some((color::ACCENT + u8::try_from(i).ok()?, 0));
            }
            let hex = s.strip_prefix('#')?;
            if (hex.len() != 6 && hex.len() != 8) || !hex.bytes().all(|c| c.is_ascii_hexdigit()) {
                return None;
            }
            let x = u32::from_str_radix(hex, 16).ok()?;
            Some((color::RGB, if hex.len() == 6 { x << 8 | 0xFF } else { x }))
        }
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::json::{Rules, parse};

    fn node(text: &str) -> Node {
        parse(text, Rules::VALUE).unwrap()
    }

    fn props(t: Element, json: &str) -> Result<Props, String> {
        let mut images = ImageSet::default();
        props_from(&mut images, t, None, Some(&node(json)))
    }

    #[test]
    fn the_table_is_in_the_props_order() {
        assert_eq!(PROPS.len(), P_ALL.len());
        for (i, p) in P_ALL.iter().enumerate() {
            assert_eq!(*p as usize, i, "{}", PROPS[i].name);
        }
        assert_eq!(prop_by_name("onOpen"), Some(P::OnOpen));
        assert_eq!(prop_by_name("follow"), Some(P::Follow));
        const { assert!(P_COUNT <= 128, "a node's has holds a bit a prop") }
    }

    #[test]
    fn elements_have_their_names_and_numbers() {
        assert_eq!(Element::Row as u8, 1);
        assert_eq!(Element::DebugPage as u8, 29);
        assert_eq!(Element::by_name("TextInput"), Some(Element::TextInput));
        assert_eq!(Element::by_name("Div"), None);
        assert!(Element::Window.is_surface() && Element::Window.holds_children());
        assert!(!Element::Text.holds_children() && !Element::Text.is_surface());
    }

    #[test]
    fn props_are_read_as_the_c_read_them() {
        let p = props(Element::Text, r##"{"color":"#ff8000","size":"large","weight":"bold","wrap":true}"##).unwrap();
        assert_eq!(p.look.color, color::RGB);
        assert_eq!(p.look.rgb, 0xff8000);
        assert!((p.look.size - 32.0).abs() < f32::EPSILON);
        assert_eq!(p.look.flags & (flag::BOLD | flag::WRAP | flag::HAS_WRAP), flag::BOLD | flag::WRAP | flag::HAS_WRAP);
        let p = props(Element::Row, r#"{"padding":[4,8],"gap":6,"align":"center"}"#).unwrap();
        assert_eq!(p.look.padding, [4.0, 8.0, 4.0, 8.0]);
        assert_eq!(p.look.align, align::CENTER);
        assert!(p.has(P::Gap) && p.has(P::Padding) && !p.has(P::Width));
    }

    #[test]
    fn a_wrong_prop_is_refused_with_the_cs_words() {
        assert_eq!(
            props(Element::Text, r#"{"bogus":1}"#).unwrap_err(),
            "Text has no prop \"bogus\" (docs/modding/ui-channel.md lists each element's)"
        );
        assert_eq!(props(Element::Text, r#"{"columns":2}"#).unwrap_err(), "Text takes no \"columns\"");
        assert_eq!(
            props(Element::Grid, r#"{"columns":0}"#).unwrap_err(),
            "Grid's \"columns\" is a whole number from 1 to 32"
        );
        assert!(props(Element::Text, r#"{"color":"red"}"#).unwrap_err().contains("style is tokens, not CSS"));
        assert!(props(Element::Button, r#"{"onPress":"f"}"#).unwrap_err().contains("never a function"));
        assert_eq!(
            props(Element::Window, r#"{"id":"no spaces"}"#).unwrap_err(),
            "Window's \"id\" is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'"
        );
    }

    #[test]
    fn a_null_takes_a_prop_off() {
        let mut images = ImageSet::default();
        let base = props(Element::Row, r#"{"width":100,"onLayout":true}"#).unwrap();
        assert_eq!(base.look.flags & flag::HAS_WIDTH, flag::HAS_WIDTH);
        let p = props_from(&mut images, Element::Row, Some(&base), Some(&node(r#"{"width":null,"onLayout":null}"#)))
            .unwrap();
        assert_eq!(p.look.flags & flag::HAS_WIDTH, 0);
        assert_eq!(p.look.events, 0);
        assert!(!p.has(P::Width));
    }

    #[test]
    fn props_are_capped_at_8_kib() {
        let help = "x".repeat(1000);
        let opts: Vec<String> = (0..64).map(|_| format!("\"{}\"", "o".repeat(128))).collect();
        let json = format!(r#"{{"help":"{help}","options":[{}]}}"#, opts.join(","));
        let e = props(Element::Choice, &json).unwrap_err();
        assert!(e.starts_with("its props come to ") && e.ends_with("over the 8192 a node may have"), "{e}");
    }

    #[test]
    fn world_places_are_points_or_actors() {
        assert_eq!(at_of(&node(r#"{"x":1,"y":2,"z":3}"#)), Some(WorldAt::Point([1.0, 2.0, 3.0])));
        assert_eq!(at_of(&node(r#"{"actor":{"id":4,"generation":0}}"#)), Some(WorldAt::Actor { id: 4, generation: 0 }));
        assert_eq!(at_of(&node(r#"{"actor":{"id":0,"generation":0}}"#)), None);
        assert_eq!(at_of(&node(r#"{"x":1,"y":2}"#)), None);
        assert_eq!(draw_color(&node(r##""#11223344""##)), Some((color::RGB, 0x1122_3344)));
        assert_eq!(draw_color(&node(r##""#112233""##)), Some((color::RGB, 0x1122_33FF)));
        assert_eq!(draw_color(&node("null")), Some((super::super::snapshot::draw::NONE, 0)));
    }
}
