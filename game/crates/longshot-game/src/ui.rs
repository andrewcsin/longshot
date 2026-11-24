//! The mods' UI for the renderer (`game.h`'s `game_ui_snapshot` and `game_ui_post`; `host/modapi/ui.c`'s handoff): the
//! UI service's typed snapshot written into the `#[repr(C)]` block of `gpu/vk/modui_snapshot.h`, and the renderer's
//! events kept for the next frame.
//!
//! **The handoff.** [`Sink::publish`] (the main thread) writes a block and publishes it with one atomic exchange; a
//! block published and never taken is freed there and then. [`game_ui_snapshot`] (the renderer's thread that
//! presents, one caller) takes the newest with another exchange, and pushes the one it held before on a lock-free
//! stack; the main thread takes the stack whole with one swap at its next publish and frees it. So the renderer never
//! waits, and a block is freed only once nothing reads it. With nothing published the call is one relaxed load.
//!
//! **A block.** The C structs and arrays of a snapshot, its strings in one pool (each NUL-terminated), and the typed
//! snapshot itself (an `Arc`), which keeps the canvases' points and texts and the images' pixels the block points into.
//!
//! **Events.** [`game_ui_post`] copies an event (its text too) under a `Mutex` the renderer holds for one copy: at most
//! [`api::services::ui::EVENTS`] wait, the rest dropped and counted.

use core::ffi::{c_char, c_double};
use std::ptr;
use std::sync::atomic::{AtomicPtr, Ordering};
use std::sync::{Arc, Mutex, PoisonError};

use api::services::host::{CapturedPixels, UiSink};
use api::services::ui::snapshot::{self as s, Snapshot};
use api::services::ui::{EVENTS, TEXT_BYTES, UiEvent};

/// `MkwVkUiImage`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiImage {
    pub id: u32,
    pub state: u8,
    pub w: u32,
    pub h: u32,
    pub rgba: *const u8,
}

/// `MkwVkUiDrawCmd`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy, Default)]
pub struct MkwVkUiDrawCmd {
    pub op: u8,
    pub fill: u8,
    pub stroke: u8,
    pub align: u8,
    pub bold: u8,
    pub closed: u8,
    pub pad_: u16,
    pub x: f32,
    pub y: f32,
    pub w: f32,
    pub h: f32,
    pub line: f32,
    pub radius: f32,
    pub fill_rgba: u32,
    pub stroke_rgba: u32,
    pub first: u32,
    pub count: u32,
    pub image: u32,
}

/// `MkwVkUiDrawList`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiDrawList {
    pub ncmds: u32,
    pub npoints: u32,
    pub ntext: u32,
    pub cmds: *const MkwVkUiDrawCmd,
    pub points: *const f32,
    pub text: *const c_char,
}

/// `MkwVkUiNode`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiNode {
    pub id: u32,
    pub type_: u16,
    pub mod_: u16,
    pub parent: i32,
    pub first: i32,
    pub next: i32,
    pub events: u32,
    pub flags: u32,
    pub width: f32,
    pub height: f32,
    pub grow: f32,
    pub gap: f32,
    pub padding: [f32; 4],
    pub size: f32,
    pub align: u8,
    pub justify: u8,
    pub color: u8,
    pub prompt: u8,
    pub rgb: u32,
    pub columns: i32,
    pub selected: i32,
    pub max_length: i32,
    pub value: f64,
    pub min: f64,
    pub max: f64,
    pub step: f64,
    pub text: *const c_char,
    pub text_len: u32,
    pub label: *const c_char,
    pub title: *const c_char,
    pub placeholder: *const c_char,
    pub help: *const c_char,
    pub unit: *const c_char,
    pub focus_key: *const c_char,
    pub key: *const c_char,
    pub src: *const c_char,
    pub options: *const *const c_char,
    pub noptions: i32,
    pub fit: u8,
    pub icon: u8,
    pub text_align: u8,
    pub pad_: u8,
    pub image: i32,
    pub draw: *const MkwVkUiDrawList,
}

/// `MkwVkUiSurface`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiSurface {
    pub kind: u8,
    pub region: u8,
    pub anchor: u8,
    pub focus: u8,
    pub mod_: u16,
    pub root: i32,
    pub margin: f32,
    pub key: *const c_char,
    pub title: *const c_char,
    pub opened: u64,
    pub fx: f32,
    pub fy: f32,
    pub depth: f32,
    pub alpha: f32,
    pub visible: u8,
    pub occlude: u8,
    pub billboard: u8,
    pub metres_px: f32,
    pub point: [f32; 3],
    pub metres: f32,
    pub placed: u8,
    pub resizable: u8,
    pub x: f32,
    pub y: f32,
    pub fullscreen: u8,
    pub node: u32,
}

/// `MkwVkUiMod`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiMod {
    pub serial: u32,
    pub id: *const c_char,
    pub name: *const c_char,
}

/// `MkwVkUiCapture` (11).
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiCapture {
    pub id: u32,
    pub w: u32,
    pub h: u32,
    pub x: f32,
    pub y: f32,
    pub cw: f32,
    pub ch: f32,
}

/// `MkwVkUiSnapshot`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiSnapshot {
    pub version: u32,
    pub nnodes: u32,
    pub nsurfaces: u32,
    pub nmods: u32,
    pub serial: u64,
    pub layout: u64,
    pub nodes: *const MkwVkUiNode,
    pub surfaces: *const MkwVkUiSurface,
    pub mods: *const MkwVkUiMod,
    pub nimages: u32,
    pub images: *const MkwVkUiImage,
    pub ncaptures: u32,
    pub captures: *const MkwVkUiCapture,
}

/// `MkwVkUiEvent`.
#[repr(C)]
#[allow(missing_docs)]
#[derive(Debug, Clone, Copy)]
pub struct MkwVkUiEvent {
    pub mod_: u32,
    pub node: u32,
    pub kind: u8,
    pub value_kind: u8,
    pub a: c_double,
    pub b: c_double,
    pub text: *const c_char,
    pub text_len: u32,
}

/// One published block: the C snapshot and everything it points into.
struct Block {
    /// On the stack of the ones the renderer let go.
    next: *mut Block,
    snap: MkwVkUiSnapshot,
    _nodes: Vec<MkwVkUiNode>,
    _surfaces: Vec<MkwVkUiSurface>,
    _mods: Vec<MkwVkUiMod>,
    _images: Vec<MkwVkUiImage>,
    _captures: Vec<MkwVkUiCapture>,
    _lists: Vec<MkwVkUiDrawList>,
    _cmds: Vec<Vec<MkwVkUiDrawCmd>>,
    _options: Vec<*const c_char>,
    _pool: Vec<u8>,
    /// The typed snapshot: the draw lists' points and texts and the images' pixels.
    _typed: Arc<Snapshot>,
}

/// The strings of a snapshot, gathered first: their offsets (+1; 0 none), made pointers once the pool is whole.
#[derive(Default)]
struct Pool {
    bytes: Vec<u8>,
}

impl Pool {
    fn put(&mut self, s: Option<&str>) -> usize {
        let Some(s) = s else { return 0 };
        let at = self.bytes.len();
        self.bytes.extend_from_slice(s.as_bytes());
        self.bytes.push(0);
        at + 1
    }
}

fn b(v: bool) -> u8 {
    u8::from(v)
}

fn len32(n: usize) -> u32 {
    u32::try_from(n).unwrap_or(u32::MAX)
}

/// The C block of a typed snapshot.
#[allow(clippy::too_many_lines)]
fn block(t: Arc<Snapshot>) -> Box<Block> {
    // the strings, each node's, surface's and mod's, then the options
    let mut pool = Pool::default();
    let node_strs: Vec<[usize; 9]> = t
        .nodes
        .iter()
        .map(|n| {
            [
                pool.put(n.text.as_deref()),
                pool.put(n.label.as_deref()),
                pool.put(n.title.as_deref()),
                pool.put(n.placeholder.as_deref()),
                pool.put(n.help.as_deref()),
                pool.put(n.unit.as_deref()),
                pool.put(n.focus_key.as_deref()),
                pool.put(n.key.as_deref()),
                pool.put(n.src.as_deref()),
            ]
        })
        .collect();
    let option_strs: Vec<Vec<usize>> =
        t.nodes.iter().map(|n| n.options.iter().map(|o| pool.put(Some(o))).collect()).collect();
    let surf_strs: Vec<[usize; 2]> =
        t.surfaces.iter().map(|s| [pool.put(s.key.as_deref()), pool.put(s.title.as_deref())]).collect();
    let mod_strs: Vec<[usize; 2]> = t.mods.iter().map(|m| [pool.put(Some(&m.id)), pool.put(Some(&m.name))]).collect();
    let bytes = pool.bytes;
    let base = bytes.as_ptr().cast::<c_char>();
    // (the pool is whole: its offsets made pointers into it)
    let at = |o: usize| if o == 0 { ptr::null() } else { base.wrapping_add(o - 1) };
    let mut options: Vec<*const c_char> = option_strs.iter().flatten().map(|&o| at(o)).collect();
    options.shrink_to_fit();
    // the canvases' lists, each once
    let mut cmds: Vec<Vec<MkwVkUiDrawCmd>> = Vec::new();
    let mut list_of: Vec<Option<usize>> = Vec::with_capacity(t.nodes.len());
    for n in &t.nodes {
        list_of.push(n.draw.as_ref().map(|d| {
            cmds.push(
                d.cmds
                    .iter()
                    .map(|c| MkwVkUiDrawCmd {
                        op: c.op,
                        fill: c.fill,
                        stroke: c.stroke,
                        align: c.align,
                        bold: b(c.bold),
                        closed: b(c.closed),
                        pad_: 0,
                        x: c.x,
                        y: c.y,
                        w: c.w,
                        h: c.h,
                        line: c.line,
                        radius: c.radius,
                        fill_rgba: c.fill_rgba,
                        stroke_rgba: c.stroke_rgba,
                        first: c.first,
                        count: c.count,
                        image: c.image,
                    })
                    .collect(),
            );
            cmds.len() - 1
        }));
    }
    let lists: Vec<MkwVkUiDrawList> = t
        .nodes
        .iter()
        .zip(&list_of)
        .filter_map(|(n, l)| Some((n.draw.as_ref()?, (*l)?)))
        .map(|(d, l)| MkwVkUiDrawList {
            ncmds: len32(d.cmds.len()),
            npoints: len32(d.points.len() / 2),
            ntext: len32(d.text.len()),
            cmds: cmds[l].as_ptr(),
            points: d.points.as_ptr(),
            text: d.text.as_ptr().cast(),
        })
        .collect();
    let mut list_ptr = lists.iter();
    let mut next_option = 0usize;
    let nodes: Vec<MkwVkUiNode> = t
        .nodes
        .iter()
        .zip(&node_strs)
        .map(|(n, st)| {
            let l = &n.look;
            let opts = if n.options.is_empty() { ptr::null() } else { options.as_ptr().wrapping_add(next_option) };
            next_option += n.options.len();
            let draw = if n.draw.is_some() { list_ptr.next().map_or(ptr::null(), ptr::from_ref) } else { ptr::null() };
            MkwVkUiNode {
                id: n.id,
                type_: u16::from(n.ty),
                mod_: n.owner,
                parent: n.parent,
                first: n.first,
                next: n.next,
                events: l.events,
                flags: l.flags,
                width: l.width,
                height: l.height,
                grow: l.grow,
                gap: l.gap,
                padding: l.padding,
                size: l.size,
                align: l.align,
                justify: l.justify,
                color: l.color,
                prompt: l.prompt,
                rgb: l.rgb,
                columns: l.columns,
                selected: l.selected,
                max_length: l.max_length,
                value: l.value,
                min: l.min,
                max: l.max,
                step: l.step,
                text: at(st[0]),
                text_len: len32(n.text.as_ref().map_or(0, |t| t.len())),
                label: at(st[1]),
                title: at(st[2]),
                placeholder: at(st[3]),
                help: at(st[4]),
                unit: at(st[5]),
                focus_key: at(st[6]),
                key: at(st[7]),
                src: at(st[8]),
                options: opts,
                noptions: i32::try_from(n.options.len()).unwrap_or(0),
                fit: l.fit,
                icon: l.icon,
                text_align: l.text_align,
                pad_: 0,
                image: n.image,
                draw,
            }
        })
        .collect();
    let surfaces: Vec<MkwVkUiSurface> = t
        .surfaces
        .iter()
        .zip(&surf_strs)
        .map(|(s, st)| MkwVkUiSurface {
            kind: s.kind,
            region: s.region,
            anchor: s.anchor,
            focus: b(s.focus),
            mod_: s.owner,
            root: s.root,
            margin: s.margin,
            key: at(st[0]),
            title: at(st[1]),
            opened: s.opened,
            fx: s.fx,
            fy: s.fy,
            depth: s.depth,
            alpha: s.alpha,
            visible: b(s.visible),
            occlude: s.occlude,
            billboard: b(s.billboard),
            metres_px: s.metres_px,
            point: s.point,
            metres: s.metres,
            placed: s.placed,
            resizable: b(s.resizable),
            x: s.x,
            y: s.y,
            fullscreen: b(s.fullscreen),
            node: s.node,
        })
        .collect();
    let mods: Vec<MkwVkUiMod> = t
        .mods
        .iter()
        .zip(&mod_strs)
        .map(|(m, st)| MkwVkUiMod { serial: m.serial, id: at(st[0]), name: at(st[1]) })
        .collect();
    let images: Vec<MkwVkUiImage> = t
        .images
        .iter()
        .map(|i| MkwVkUiImage {
            id: i.id,
            state: i.state,
            w: i.w,
            h: i.h,
            rgba: i.rgba.as_ref().map_or(ptr::null(), |p| p.as_ptr()),
        })
        .collect();
    let captures: Vec<MkwVkUiCapture> = t
        .captures
        .iter()
        .map(|c| MkwVkUiCapture { id: c.id, w: c.w, h: c.h, x: c.rect[0], y: c.rect[1], cw: c.rect[2], ch: c.rect[3] })
        .collect();
    let snap = MkwVkUiSnapshot {
        version: s::SNAPSHOT_VERSION,
        nnodes: len32(nodes.len()),
        nsurfaces: len32(surfaces.len()),
        nmods: len32(mods.len()),
        serial: t.serial,
        layout: t.layout,
        nodes: nodes.as_ptr(),
        surfaces: surfaces.as_ptr(),
        mods: mods.as_ptr(),
        nimages: len32(images.len()),
        images: images.as_ptr(),
        ncaptures: len32(captures.len()),
        captures: if captures.is_empty() { ptr::null() } else { captures.as_ptr() },
    };
    Box::new(Block {
        next: ptr::null_mut(),
        snap,
        _nodes: nodes,
        _surfaces: surfaces,
        _mods: mods,
        _images: images,
        _captures: captures,
        _lists: lists,
        _cmds: cmds,
        _options: options,
        _pool: bytes,
        _typed: t,
    })
}

/// Published, not taken yet.
static LATEST: AtomicPtr<Block> = AtomicPtr::new(ptr::null_mut());
/// The renderer's (its thread only).
static HELD: AtomicPtr<Block> = AtomicPtr::new(ptr::null_mut());
/// Let go by the renderer, to free (a lock-free stack: pushed by it, taken whole by the main thread).
static RETIRED: AtomicPtr<Block> = AtomicPtr::new(ptr::null_mut());

/// The blocks the renderer let go, freed (the main thread's).
fn free_retired() {
    let mut r = RETIRED.swap(ptr::null_mut(), Ordering::Acquire);
    while !r.is_null() {
        // SAFETY: a block on the stack was made by Box::into_raw in publish, taken by the renderer and pushed once it
        // let go of it: nothing reads it any more, and the swap above made it this thread's alone.
        let blk = unsafe { Box::from_raw(r) };
        r = blk.next;
    }
}

/// A snapshot published for the renderer (the main thread).
pub fn publish(t: Arc<Snapshot>) {
    free_retired();
    let blk = Box::into_raw(block(t));
    let old = LATEST.swap(blk, Ordering::AcqRel);
    if !old.is_null() {
        // SAFETY: published and never taken (the swap took it back): the renderer never saw it.
        drop(unsafe { Box::from_raw(old) });
    }
}

/// The mods' UI to draw: the newest snapshot, the one returned before until a newer one is published (the older one
/// then goes back to the game side, freed at its next build on the main thread). NULL while no mod has mounted
/// anything; one relaxed load while nothing changed. The renderer's thread that presents, one caller.
#[unsafe(no_mangle)]
pub extern "C" fn game_ui_snapshot() -> *const MkwVkUiSnapshot {
    if !LATEST.load(Ordering::Relaxed).is_null() {
        let n = LATEST.swap(ptr::null_mut(), Ordering::Acquire);
        if !n.is_null() {
            let held = HELD.swap(n, Ordering::Relaxed);
            if !held.is_null() {
                let mut top = RETIRED.load(Ordering::Relaxed);
                loop {
                    // SAFETY: the block held is this thread's until it is on the stack.
                    unsafe { (*held).next = top };
                    match RETIRED.compare_exchange_weak(top, held, Ordering::Release, Ordering::Relaxed) {
                        Ok(_) => break,
                        Err(t) => top = t,
                    }
                }
            }
        }
    }
    let h = HELD.load(Ordering::Relaxed);
    if h.is_null() {
        ptr::null()
    } else {
        // SAFETY: the block held lives until this thread lets it go at a later call.
        unsafe { ptr::addr_of!((*h).snap) }
    }
}

struct Posted {
    events: Vec<UiEvent>,
    dropped: u64,
}

static POSTED: Mutex<Posted> = Mutex::new(Posted { events: Vec::new(), dropped: 0 });

/// Thumbnails the renderer took and the game side has not yet (`MKWVK_UI_EVENT_CAPTURED`), at most this many; more are
/// dropped (their asks then fail by their wait).
const CAPTURED_WAITING: usize = 8;
static CAPTURED: Mutex<Vec<CapturedPixels>> = Mutex::new(Vec::new());

/// A thumbnail's answer as the game side keeps it: its pixels when they are a whole picture of 1 to 256 a side.
fn captured_of(e: &MkwVkUiEvent, text: Option<&[u8]>) -> CapturedPixels {
    #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
    let (w, h) = (e.a as u32, e.b as u32);
    let whole = e.value_kind == s::value::PIXELS
        && (1.0..=256.0).contains(&e.a)
        && (1.0..=256.0).contains(&e.b)
        && text.is_some_and(|t| t.len() == (w as usize) * (h as usize) * 4);
    CapturedPixels { id: e.node, pixels: whole.then(|| (w, h, text.unwrap_or_default().to_vec())) }
}

/// An event as the game side keeps it: `None` for one that is not an event (a kind past the list, a pointer's kind
/// that is not one of its four words).
fn event_of(e: &MkwVkUiEvent, text: Option<&[u8]>) -> Option<UiEvent> {
    if e.kind < s::event::PRESS || e.kind >= s::event::COUNT {
        return None;
    }
    if e.value_kind == s::value::POINTER
        && (e.kind != s::event::POINTER || !matches!(text, Some(b"move" | b"down" | b"up" | b"leave")))
    {
        return None;
    }
    let text = (e.value_kind == s::value::TEXT || e.value_kind == s::value::POINTER).then(|| {
        let t = text.filter(|t| t.len() <= TEXT_BYTES).unwrap_or_default();
        String::from_utf8_lossy(t).into_owned()
    });
    Some(UiEvent { mod_serial: e.mod_, node: e.node, kind: e.kind, value_kind: e.value_kind, a: e.a, b: e.b, text })
}

/// An event of the renderer's for the mod that owns a node, copied (its text too) for the next frame: at most 256
/// waiting, the rest dropped and counted. Any thread.
///
/// # Safety
///
/// `event` is null or points at an event whose `text` is null or `text_len` readable bytes, for the call's length.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn game_ui_post(event: *const MkwVkUiEvent) {
    if event.is_null() {
        return;
    }
    // SAFETY: the caller's contract.
    let e = unsafe { &*event };
    let text = (!e.text.is_null()).then(|| {
        // SAFETY: the caller's contract: text_len bytes at text.
        unsafe { std::slice::from_raw_parts(e.text.cast::<u8>(), e.text_len as usize) }
    });
    if e.kind == s::event::CAPTURED {
        let mut c = CAPTURED.lock().unwrap_or_else(PoisonError::into_inner);
        if c.len() < CAPTURED_WAITING {
            c.push(captured_of(e, text));
        }
        return;
    }
    let Some(ev) = event_of(e, text) else { return };
    let mut g = POSTED.lock().unwrap_or_else(PoisonError::into_inner);
    if g.events.len() >= EVENTS {
        g.dropped += 1;
        return;
    }
    g.events.push(ev);
}

/// The UI service's sink: [`publish`] and the events posted.
#[derive(Debug, Default, Clone, Copy)]
pub struct Sink;

impl UiSink for Sink {
    fn publish(&self, s: Arc<Snapshot>) {
        publish(s);
    }

    fn take_events(&self) -> Vec<UiEvent> {
        std::mem::take(&mut POSTED.lock().unwrap_or_else(PoisonError::into_inner).events)
    }

    fn dropped(&self) -> u64 {
        POSTED.lock().unwrap_or_else(PoisonError::into_inner).dropped
    }

    fn take_captured(&self) -> Vec<CapturedPixels> {
        std::mem::take(&mut *CAPTURED.lock().unwrap_or_else(PoisonError::into_inner))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::mem::{offset_of, size_of};

    /// The header's sizes and offsets (`gpu/vk/modui_snapshot.h`, version 11, a 64-bit target), which
    /// `host/rx_backend.c` checks on the C side with `_Static_assert`s of the same numbers.
    #[test]
    fn the_blocks_layout_is_the_headers() {
        assert_eq!(size_of::<MkwVkUiImage>(), 24);
        assert_eq!(offset_of!(MkwVkUiImage, rgba), 16);
        assert_eq!(size_of::<MkwVkUiDrawCmd>(), 52);
        assert_eq!(offset_of!(MkwVkUiDrawCmd, x), 8);
        assert_eq!(offset_of!(MkwVkUiDrawCmd, image), 48);
        assert_eq!(size_of::<MkwVkUiDrawList>(), 40);
        assert_eq!(offset_of!(MkwVkUiDrawList, text), 32);
        assert_eq!(size_of::<MkwVkUiNode>(), 232);
        assert_eq!(offset_of!(MkwVkUiNode, rgb), 68);
        assert_eq!(offset_of!(MkwVkUiNode, value), 88);
        assert_eq!(offset_of!(MkwVkUiNode, text), 120);
        assert_eq!(offset_of!(MkwVkUiNode, label), 136);
        assert_eq!(offset_of!(MkwVkUiNode, options), 200);
        assert_eq!(offset_of!(MkwVkUiNode, fit), 212);
        assert_eq!(offset_of!(MkwVkUiNode, image), 216);
        assert_eq!(offset_of!(MkwVkUiNode, draw), 224);
        assert_eq!(size_of::<MkwVkUiSurface>(), 104);
        assert_eq!(offset_of!(MkwVkUiSurface, root), 8);
        assert_eq!(offset_of!(MkwVkUiSurface, key), 16);
        assert_eq!(offset_of!(MkwVkUiSurface, opened), 32);
        assert_eq!(offset_of!(MkwVkUiSurface, visible), 56);
        assert_eq!(offset_of!(MkwVkUiSurface, metres_px), 60);
        assert_eq!(offset_of!(MkwVkUiSurface, placed), 80);
        assert_eq!(offset_of!(MkwVkUiSurface, x), 84);
        assert_eq!(offset_of!(MkwVkUiSurface, fullscreen), 92);
        assert_eq!(offset_of!(MkwVkUiSurface, node), 96);
        assert_eq!(size_of::<MkwVkUiMod>(), 24);
        assert_eq!(size_of::<MkwVkUiSnapshot>(), 88);
        assert_eq!(offset_of!(MkwVkUiSnapshot, ncaptures), 72);
        assert_eq!(offset_of!(MkwVkUiSnapshot, captures), 80);
        assert_eq!(size_of::<MkwVkUiCapture>(), 28);
        assert_eq!(offset_of!(MkwVkUiSnapshot, serial), 16);
        assert_eq!(offset_of!(MkwVkUiSnapshot, nodes), 32);
        assert_eq!(offset_of!(MkwVkUiSnapshot, nimages), 56);
        assert_eq!(offset_of!(MkwVkUiSnapshot, images), 64);
        assert_eq!(size_of::<MkwVkUiEvent>(), 48);
        assert_eq!(offset_of!(MkwVkUiEvent, a), 16);
        assert_eq!(offset_of!(MkwVkUiEvent, text), 32);
    }

    #[test]
    fn a_block_points_into_itself() {
        use api::services::ui::snapshot::{ModEntry, Node, Surface};
        let t = Arc::new(Snapshot {
            serial: 3,
            layout: 2,
            nodes: vec![Node {
                id: 7,
                ty: 11,
                parent: -1,
                first: -1,
                next: -1,
                text: Some(Arc::from("Kokiri Forest")),
                options: Arc::from(vec![Arc::<str>::from("a"), Arc::from("b")]),
                image: -1,
                ..Node::default()
            }],
            surfaces: vec![Surface {
                kind: s::surface::HUD,
                root: 0,
                title: Some(Arc::from("t")),
                ..Surface::default()
            }],
            mods: vec![ModEntry { serial: 1, id: Arc::from("system/area-names"), name: Arc::from("Area names") }],
            images: Vec::new(),
            captures: vec![s::CaptureAsk { id: 4, w: 64, h: 32, rect: [0.0, 0.5, 1.0, 0.5] }],
        });
        let blk = block(t);
        let snap = &blk.snap;
        assert_eq!((snap.version, snap.nnodes, snap.nsurfaces, snap.nmods), (11, 1, 1, 1));
        // SAFETY: the block's own captures, alive while it is.
        let c = unsafe { &*snap.captures };
        assert_eq!((snap.ncaptures, c.id, c.w, c.h, c.y), (1, 4, 64, 32, 0.5));
        // SAFETY: the block's own arrays and strings, alive while it is.
        unsafe {
            let n = &*snap.nodes;
            assert_eq!(std::ffi::CStr::from_ptr(n.text).to_str(), Ok("Kokiri Forest"));
            assert_eq!(n.text_len, 13);
            assert_eq!(n.noptions, 2);
            assert_eq!(std::ffi::CStr::from_ptr(*n.options.add(1)).to_str(), Ok("b"));
            assert!(n.label.is_null());
            let m = &*snap.mods;
            assert_eq!(std::ffi::CStr::from_ptr(m.name).to_str(), Ok("Area names"));
        }
    }

    #[test]
    fn posted_events_are_checked() {
        let e = MkwVkUiEvent {
            mod_: 1,
            node: 2,
            kind: s::event::POINTER,
            value_kind: s::value::POINTER,
            a: 1.0,
            b: 2.0,
            text: ptr::null(),
            text_len: 0,
        };
        assert!(event_of(&e, Some(b"move")).is_some());
        assert!(event_of(&e, Some(b"jump")).is_none());
        assert!(event_of(&MkwVkUiEvent { kind: 0, ..e }, None).is_none());
        let t = MkwVkUiEvent { kind: s::event::CHANGE, value_kind: s::value::TEXT, ..e };
        assert_eq!(event_of(&t, Some(b"hi")).unwrap().text.as_deref(), Some("hi"));
    }

    #[test]
    fn a_thumbnails_answer_is_whole_or_none() {
        let e = MkwVkUiEvent {
            mod_: 0,
            node: 9,
            kind: s::event::CAPTURED,
            value_kind: s::value::PIXELS,
            a: 2.0,
            b: 1.0,
            text: ptr::null(),
            text_len: 0,
        };
        assert_eq!(captured_of(&e, Some(&[1; 8])).pixels, Some((2, 1, vec![1; 8])));
        assert_eq!(captured_of(&e, Some(&[1; 7])).pixels, None, "short");
        assert_eq!(captured_of(&MkwVkUiEvent { a: 300.0, ..e }, Some(&[1; 300 * 4])).pixels, None, "too wide");
        assert_eq!(
            captured_of(&MkwVkUiEvent { value_kind: s::value::NONE, ..e }, None),
            CapturedPixels { id: 9, pixels: None }
        );
    }
}
