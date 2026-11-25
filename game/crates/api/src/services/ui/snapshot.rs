//! The snapshot: every running mod's mounted trees composed into one immutable value (`ui.c`'s `modui_frame_end`), and
//! the numbers of `gpu/vk/modui_snapshot.h` it is read by.
//!
//! The service builds a typed [`Snapshot`] (an `Arc`, never changed once made) when anything changed since the last,
//! and hands it to the host's [`super::super::host::UiSink`]; `longshot-game::ui` writes it into the `#[repr(C)]`
//! block of the header for the renderer. The numbers below are the header's, by its names (`MKWVK_UI_*`): the renderer
//! reads them as they are, so they never change meaning, and new ones are added at their lists' ends.

use std::sync::Arc;

/// `MKWVK_UI_SNAPSHOT_VERSION`: the layout of the block the renderer reads.
pub const SNAPSHOT_VERSION: u32 = 12;

/// `MKWVK_UI_ALIGN_*`: a container's children across its axis (and a HUD root's anchor, a Text's lines).
pub mod align {
    /// The element's own default.
    pub const DEFAULT: u8 = 0;
    /// The start.
    pub const START: u8 = 1;
    /// The middle.
    pub const CENTER: u8 = 2;
    /// The end.
    pub const END: u8 = 3;
    /// Stretched across.
    pub const STRETCH: u8 = 4;
}

/// `MKWVK_UI_COLOR_*`: a colour token, or an RGB value given with it.
pub mod color {
    /// The element's own colour.
    pub const DEFAULT: u8 = 0;
    /// The menu's accent.
    pub const ACCENT: u8 = 1;
    /// Muted text.
    pub const MUTED: u8 = 2;
    /// A danger's red.
    pub const DANGER: u8 = 3;
    /// The ink.
    pub const INK: u8 = 4;
    /// `0xRRGGBB` (a node's `rgb`) or `0xRRGGBBAA` (a draw command's).
    pub const RGB: u8 = 5;
}

/// `MKWVK_UI_SURFACE_*`: where a root is mounted.
pub mod surface {
    /// Over the game, in a region of the screen.
    pub const HUD: u8 = 1;
    /// A window, with the input while it has the focus.
    pub const WINDOW: u8 = 2;
    /// The mod's page in the Mods tab.
    pub const SETTINGS: u8 = 3;
    /// Over a point of the world.
    pub const WORLD: u8 = 4;
    /// The mod's debug page, which the player opens.
    pub const DEBUG: u8 = 5;
}

/// `MKWVK_UI_DEBUG_KEY`: an open debug page's surface key (no window id of a mod's can be it).
pub const DEBUG_KEY: &str = "$debug";

/// `MKWVK_UI_WANT_*`: the events a node asked for (its `on*` props).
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
    /// `onOpen`.
    pub const OPEN: u32 = 1024;
    /// `onReset` (12).
    pub const RESET: u32 = 2048;
}

/// `MKWVK_UI_FLAG_*`: a node's switches.
pub mod flag {
    /// `disabled`.
    pub const DISABLED: u32 = 1;
    /// `autoFocus`.
    pub const AUTOFOCUS: u32 = 2;
    /// `outline`.
    pub const OUTLINE: u32 = 4;
    /// `wrap` true.
    pub const WRAP: u32 = 8;
    /// `weight` bold.
    pub const BOLD: u32 = 16;
    /// `width` given.
    pub const HAS_WIDTH: u32 = 32;
    /// `height` given.
    pub const HAS_HEIGHT: u32 = 64;
    /// `selected` given.
    pub const HAS_SELECTED: u32 = 128;
    /// `wrap` given.
    pub const HAS_WRAP: u32 = 256;
    /// `gap` given.
    pub const HAS_GAP: u32 = 512;
    /// `padding` given.
    pub const HAS_PADDING: u32 = 1024;
    /// A declared slot: the roots of the mods that fill it are its last children.
    pub const SLOT: u32 = 2048;
    /// `follow="end"`: kept at its end while it is at its end.
    pub const FOLLOW_END: u32 = 4096;
    /// (12) A TextInput's `multiline`.
    pub const MULTILINE: u32 = 8192;
    /// (12) A Slider's `commitOnRelease`.
    pub const COMMIT_ON_RELEASE: u32 = 16384;
    /// (12) A Keybind's `pad`.
    pub const PAD: u32 = 32768;
    /// (12) A Window's `passInput`.
    pub const PASS_INPUT: u32 = 65536;
}

/// `MKWVK_UI_IMAGE_*`: an image's state as a snapshot shows it.
pub mod image_state {
    /// Being read and decoded.
    pub const LOADING: u8 = 0;
    /// Its pixels are there.
    pub const READY: u8 = 1;
    /// It failed: its place is shown.
    pub const FAILED: u8 = 2;
}

/// `MKWVK_UI_DRAW_*`: a draw command's op, and [`draw::NONE`], no colour.
pub mod draw {
    /// `["rect", x, y, w, h, fill, stroke, lineWidth, radius]`.
    pub const RECT: u8 = 1;
    /// `["line", x1, y1, x2, y2, color, lineWidth]`.
    pub const LINE: u8 = 2;
    /// `["circle", x, y, r, fill, stroke, lineWidth]`.
    pub const CIRCLE: u8 = 3;
    /// `["path", points, fill, stroke, lineWidth, closed]`.
    pub const PATH: u8 = 4;
    /// `["text", x, y, text, color, size, align, bold]`.
    pub const TEXT: u8 = 5;
    /// `["image", src, x, y, w, h, tint, fit]`.
    pub const IMAGE: u8 = 6;
    /// `["clip", x, y, w, h]`.
    pub const CLIP: u8 = 7;
    /// `["unclip"]`.
    pub const UNCLIP: u8 = 8;
    /// `MKWVK_UI_DRAW_NONE`: a colour kind of none.
    pub const NONE: u8 = 0xFF;
}

/// `MKWVK_UI_OCCLUDE_*`: a World root behind the scene.
pub mod occlude {
    /// Hidden where the scene is in front (the default).
    pub const HIDE: u8 = 0;
    /// Dimmed.
    pub const FADE: u8 = 1;
    /// Never tested.
    pub const NONE: u8 = 2;
    /// Drawn in the scene, each pixel tested.
    pub const DEPTH: u8 = 3;
}

/// `MKWVK_UI_PLACED_*`: which of a window's `x` and `y` were given.
pub mod placed {
    /// `x`.
    pub const X: u8 = 1;
    /// `y`.
    pub const Y: u8 = 2;
}

/// `MKWVK_UI_EVENT_*`: an event's kind, as the renderer posts it.
pub mod event {
    /// A Button pressed, a List's item chosen.
    pub const PRESS: u8 = 1;
    /// An input's value changed.
    pub const CHANGE: u8 = 2;
    /// A TextInput submitted.
    pub const SUBMIT: u8 = 3;
    /// An input took the focus.
    pub const FOCUS: u8 = 4;
    /// It lost it.
    pub const BLUR: u8 = 5;
    /// A window or a debug page closed by the player.
    pub const CLOSE: u8 = 6;
    /// A node's laid-out size.
    pub const LAYOUT: u8 = 7;
    /// The host's own: a World root's point went behind the scene's depth, or came out.
    pub const OCCLUDED: u8 = 8;
    /// A window dropped where the player dragged it.
    pub const MOVE: u8 = 9;
    /// A window resized by the player.
    pub const RESIZE: u8 = 10;
    /// The pointer over a Canvas.
    pub const POINTER: u8 = 11;
    /// A debug page opened by the player.
    pub const OPEN: u8 = 12;
    /// (11) The host's own: a thumbnail of the picture, its pixels or none (`longshot/capture`); never a mod's event.
    pub const CAPTURED: u8 = 13;
    /// (12) Delete on an input: its default asked for (`onReset`).
    pub const RESET: u8 = 14;
    /// One past the last.
    pub const COUNT: u8 = 15;
}

/// `MKWVK_UI_VALUE_*`: what an event's value is.
pub mod value {
    /// Nothing.
    pub const NONE: u8 = 0;
    /// A number (an index too): `a`.
    pub const NUMBER: u8 = 1;
    /// A boolean: `a != 0`.
    pub const BOOL: u8 = 2;
    /// Text.
    pub const TEXT: u8 = 3;
    /// A size: `a` wide, `b` high.
    pub const SIZE: u8 = 4;
    /// A point: `a`, `b`.
    pub const POINT: u8 = 5;
    /// A pointer: `a`, `b` and its kind as the text.
    pub const POINTER: u8 = 6;
    /// (11) A thumbnail's pixels: `a` wide, `b` high, the text its RGBA8 rows.
    pub const PIXELS: u8 = 7;
}

/// The built-in icons' names (`MKWVK_UI_ICON_NAMES`), in the order of their numbers.
pub const ICON_NAMES: [&str; 30] = [
    "heart",
    "heart-empty",
    "rupee",
    "arrow-up",
    "arrow-down",
    "arrow-left",
    "arrow-right",
    "check",
    "cross",
    "plus",
    "minus",
    "gear",
    "star",
    "map-pin",
    "info",
    "warning",
    "clock",
    "eye",
    "lock",
    "bell",
    "home",
    "search",
    "person",
    "flag",
    "sword",
    "shield",
    "key",
    "dot",
    "circle",
    "square",
];

/// `MKWVK_UI_REGION_TOP_LEFT`, a HUD root's region when it names none.
pub const REGION_TOP_LEFT: u8 = 0;

/// A node's numbers as the renderer reads them (`MkwVkUiNode`'s, but for its tree's links and strings).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Look {
    /// `MKWVK_UI_WANT_*`.
    pub events: u32,
    /// `MKWVK_UI_FLAG_*`.
    pub flags: u32,
    /// Virtual px, with `HAS_WIDTH`.
    pub width: f32,
    /// Virtual px, with `HAS_HEIGHT`.
    pub height: f32,
    /// A share of the free room along its parent's axis.
    pub grow: f32,
    /// Between children, with `HAS_GAP`.
    pub gap: f32,
    /// Top, right, bottom, left, with `HAS_PADDING`.
    pub padding: [f32; 4],
    /// A Text's or Icon's size (0 the default); a Spacer's length.
    pub size: f32,
    /// [`align`].
    pub align: u8,
    /// `MKWVK_UI_JUSTIFY_*`.
    pub justify: u8,
    /// [`color`].
    pub color: u8,
    /// A ButtonPrompt's action.
    pub prompt: u8,
    /// `0xRRGGBB`, with [`color::RGB`].
    pub rgb: u32,
    /// A Grid's columns.
    pub columns: i32,
    /// Tabs', a List's selected child, with `HAS_SELECTED`; a Scroll's child kept in view.
    pub selected: i32,
    /// A TextInput's most bytes (0 the default).
    pub max_length: i32,
    /// A Slider's, a Progress's, a Choice's or a Toggle's value.
    pub value: f64,
    /// A Slider's least.
    pub min: f64,
    /// A Slider's or a Progress's most.
    pub max: f64,
    /// A Slider's step.
    pub step: f64,
    /// An Image's fit.
    pub fit: u8,
    /// An Icon's number in [`ICON_NAMES`].
    pub icon: u8,
    /// A Text's lines across its box.
    pub text_align: u8,
}

/// One node of a snapshot (`MkwVkUiNode`).
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Node {
    /// The mod's node id (events name it).
    pub id: u32,
    /// Its element (`MKWVK_UI_*`).
    pub ty: u8,
    /// Its mod: an index into [`Snapshot::mods`].
    pub owner: u16,
    /// Indexes into [`Snapshot::nodes`], -1 none.
    pub parent: i32,
    /// Its first child.
    pub first: i32,
    /// Its next sibling.
    pub next: i32,
    /// Its numbers.
    pub look: Look,
    /// A Text's text, a TextInput's or a Keybind's value (`None`: not one of those).
    pub text: Option<Arc<str>>,
    /// `label`.
    pub label: Option<Arc<str>>,
    /// `title`.
    pub title: Option<Arc<str>>,
    /// `placeholder`.
    pub placeholder: Option<Arc<str>>,
    /// `help`.
    pub help: Option<Arc<str>>,
    /// `unit`.
    pub unit: Option<Arc<str>>,
    /// `focusKey`.
    pub focus_key: Option<Arc<str>>,
    /// A ButtonPrompt's `key`.
    pub key: Option<Arc<str>>,
    /// An Image's `src` (an Icon's name).
    pub src: Option<Arc<str>>,
    /// A Choice's options.
    pub options: Arc<[Arc<str>]>,
    /// An Image's picture: an index into [`Snapshot::images`], -1 none.
    pub image: i32,
    /// A Canvas's draw list.
    pub draw: Option<Arc<DrawList>>,
}

/// One surface of a snapshot (`MkwVkUiSurface`).
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Surface {
    /// [`surface`].
    pub kind: u8,
    /// A HUD root's region.
    pub region: u8,
    /// A HUD root's anchor.
    pub anchor: u8,
    /// A window takes the focus when it opens.
    pub focus: bool,
    /// Its mod: an index into [`Snapshot::mods`].
    pub owner: u16,
    /// Its root: an index into [`Snapshot::nodes`] (-1: a closed debug page).
    pub root: i32,
    /// A HUD root's margin.
    pub margin: f32,
    /// A window's id.
    pub key: Option<Arc<str>>,
    /// A window's title.
    pub title: Option<Arc<str>>,
    /// Changes each time it is mounted or opened again.
    pub opened: u64,
    /// A World root's place on the picture, 0 to 1.
    pub fx: f32,
    /// Likewise, 0 its top.
    pub fy: f32,
    /// Metres along the view.
    pub depth: f32,
    /// Its fade.
    pub alpha: f32,
    /// Shown this frame.
    pub visible: bool,
    /// [`occlude`].
    pub occlude: u8,
    /// It faces the camera.
    pub billboard: bool,
    /// Its metres as virtual px at its point (0: its own size).
    pub metres_px: f32,
    /// Its point this frame, metres.
    pub point: [f32; 3],
    /// Its `metres` prop (0 none).
    pub metres: f32,
    /// [`placed`].
    pub placed: u8,
    /// A window the player may resize.
    pub resizable: bool,
    /// A window's place, virtual px.
    pub x: f32,
    /// Likewise.
    pub y: f32,
    /// A fullscreen window.
    pub fullscreen: bool,
    /// Its root's node id.
    pub node: u32,
}

/// One mod of a snapshot (`MkwVkUiMod`).
#[derive(Debug, Clone, PartialEq, Default)]
pub struct ModEntry {
    /// Its UI's serial, for events (never reused in a run).
    pub serial: u32,
    /// Its manifest's id.
    pub id: Arc<str>,
    /// Its name as windows' title bars show it.
    pub name: Arc<str>,
}

/// One image of a snapshot (`MkwVkUiImage`): its pixels held for as long as the snapshot is.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Image {
    /// The image's, never reused in a run.
    pub id: u32,
    /// [`image_state`].
    pub state: u8,
    /// Pixels across, when ready.
    pub w: u32,
    /// Pixels down.
    pub h: u32,
    /// `w * h * 4` bytes, RGBA8, rows top first, when ready.
    pub rgba: Option<Arc<[u8]>>,
}

/// One command of a Canvas's draw list (`MkwVkUiDrawCmd`).
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct DrawCmd {
    /// [`draw`].
    pub op: u8,
    /// The fill's colour kind (a line's and a text's colour, an image's tint).
    pub fill: u8,
    /// The stroke's.
    pub stroke: u8,
    /// A text's alignment; an image's fit.
    pub align: u8,
    /// A bold text.
    pub bold: bool,
    /// A closed path.
    pub closed: bool,
    /// The box; a line's start; a circle's centre (w its radius); a text's place.
    pub x: f32,
    /// Likewise.
    pub y: f32,
    /// The box's width; a line's end's x.
    pub w: f32,
    /// Its height; a line's end's y.
    pub h: f32,
    /// The stroke's width; a text's size.
    pub line: f32,
    /// A rect's corners.
    pub radius: f32,
    /// `0xRRGGBBAA` with [`color::RGB`].
    pub fill_rgba: u32,
    /// Likewise.
    pub stroke_rgba: u32,
    /// A path's first point; a text's first byte.
    pub first: u32,
    /// A path's points; a text's bytes.
    pub count: u32,
    /// An image command's image id.
    pub image: u32,
}

/// A Canvas's draw list (`MkwVkUiDrawList`): never changed once made; a snapshot holds it.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct DrawList {
    /// The commands, drawn in order.
    pub cmds: Vec<DrawCmd>,
    /// The paths' points, x and y pairs.
    pub points: Vec<f32>,
    /// The texts, one after another.
    pub text: String,
    /// The images its commands name, each once (their ids).
    pub images: Vec<u32>,
}

/// (11) A thumbnail asked of the picture (`MkwVkUiCapture`): listed until the renderer answers it.
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct CaptureAsk {
    /// The ask's id, never used again in a run.
    pub id: u32,
    /// Its width in pixels.
    pub w: u32,
    /// Its height.
    pub h: u32,
    /// The part of the picture: x, y, width, height as fractions of the picture's.
    pub rect: [f32; 4],
}

/// One snapshot of every mod's UI (`MkwVkUiSnapshot`): built once, never changed.
#[derive(Debug, Clone, PartialEq, Default)]
pub struct Snapshot {
    /// One more for each snapshot published.
    pub serial: u64,
    /// One more for each one whose trees, props or mounts changed (one made only because World points moved keeps the
    /// last one's).
    pub layout: u64,
    /// The nodes.
    pub nodes: Vec<Node>,
    /// World roots, HUD roots, windows, settings pages, then debug pages; each kind in load order.
    pub surfaces: Vec<Surface>,
    /// The mods with a UI, in load order.
    pub mods: Vec<ModEntry>,
    /// The images its nodes and draw lists name, each once.
    pub images: Vec<Image>,
    /// (11) The thumbnails asked for and not answered yet.
    pub captures: Vec<CaptureAsk>,
}
