//! A mod's arena (`ui.c`'s `ModUi`): its nodes by its own ids, each node's props, text, slot and draw list, its mounts,
//! its images, and its two kept callbacks. Given back whole when the mod stops.

use std::collections::{BTreeSet, HashMap};
use std::sync::Arc;

use crate::journal::LiveKey;
use crate::value::CallbackId;

use super::images::ImageSet;
use super::props::{Element, Props, WorldAt};
use super::snapshot::{DrawList, surface};
use super::{HUD_ROOTS, SLOT_FILLS, WINDOWS, WORLD_ROOTS};

/// A mod's mounts at most: its windows, HUD roots, settings page, debug page, slot fills and World roots.
pub const MOUNTS: usize = WINDOWS + HUD_ROOTS + 1 + 1 + SLOT_FILLS + WORLD_ROOTS;

/// What a root is mounted on.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Surf {
    /// Over the game.
    Hud,
    /// A window.
    Window,
    /// The mod's page in the Mods tab.
    Settings,
    /// Over a point of the world.
    World,
    /// The mod's debug page.
    Debug,
    /// Another mod's (or its own) slot.
    Slot,
}

impl Surf {
    /// By its name in a `"mount"` op.
    #[must_use]
    pub fn by_name(s: &str) -> Option<Self> {
        Some(match s {
            "hud" => Surf::Hud,
            "window" => Surf::Window,
            "settings" => Surf::Settings,
            "debug" => Surf::Debug,
            "world" => Surf::World,
            "slot" => Surf::Slot,
            _ => return None,
        })
    }

    /// Its kind in the snapshot (`MKWVK_UI_SURFACE_*`; a slot fill is none).
    #[must_use]
    pub fn kind(self) -> u8 {
        match self {
            Surf::Hud => surface::HUD,
            Surf::Window => surface::WINDOW,
            Surf::Settings => surface::SETTINGS,
            Surf::World => surface::WORLD,
            Surf::Debug => surface::DEBUG,
            Surf::Slot => 8,
        }
    }

    /// The surface's own element (a slot's root is any element but a surface).
    #[must_use]
    pub fn own(self) -> Option<Element> {
        match self {
            Surf::Hud => Some(Element::Hud),
            Surf::Window => Some(Element::Window),
            Surf::Settings => Some(Element::SettingsPage),
            Surf::World => Some(Element::World),
            Surf::Debug => Some(Element::DebugPage),
            Surf::Slot => None,
        }
    }

    /// The permission that draws it (`None`: a slot, any of the three).
    #[must_use]
    pub fn permission(self) -> Option<&'static str> {
        match self {
            Surf::Hud => Some("ui.hud"),
            Surf::World => Some("gfx.world"),
            Surf::Window => Some("ui.window"),
            Surf::Settings | Surf::Debug => Some("ui.settings"),
            Surf::Slot => None,
        }
    }
}

/// One node of a mod's tree.
#[derive(Debug, Clone)]
pub struct UiNode {
    /// The mod's id of it.
    pub id: u32,
    /// Its element.
    pub ty: Element,
    /// Removed in the batch being applied: freed when it is kept.
    pub dead: bool,
    /// Its parent, children and siblings (pool indexes).
    pub parent: Option<usize>,
    /// Its first child.
    pub first: Option<usize>,
    /// Its last child.
    pub last: Option<usize>,
    /// The sibling before it.
    pub prev: Option<usize>,
    /// The sibling after it.
    pub next: Option<usize>,
    /// Its mount (an index into [`ModUi::mounts`]).
    pub mount: Option<usize>,
    /// Its props.
    pub props: Arc<Props>,
    /// A Text's text.
    pub text: Arc<str>,
    /// The slot it declares.
    pub slot: Option<Arc<str>>,
    /// A Canvas's draw list.
    pub draw: Option<Arc<DrawList>>,
}

/// A World mount's opts (over the World element's props).
#[derive(Debug, Clone, Default, PartialEq)]
pub struct WorldOpts {
    /// `at`.
    pub at: Option<WorldAt>,
    /// `offset`.
    pub offset: Option<[f64; 3]>,
    /// `maxDistance`.
    pub max_distance: Option<f32>,
    /// `fade`.
    pub fade: Option<f32>,
    /// `occlude`.
    pub occlude: Option<u8>,
}

/// Where a World root was this frame.
#[derive(Debug, Clone, Copy, Default, PartialEq)]
pub struct Placed {
    /// On the picture, 0 to 1.
    pub fx: f32,
    /// Likewise.
    pub fy: f32,
    /// Metres along the view.
    pub depth: f32,
    /// Its fade.
    pub alpha: f32,
    /// Its metres as virtual px.
    pub metres_px: f32,
    /// Its point, metres.
    pub point: [f32; 3],
    /// Shown.
    pub visible: bool,
}

/// One mount of a mod's.
#[derive(Debug, Clone, PartialEq)]
pub struct Mount {
    /// The root's pool index.
    pub node: usize,
    /// Its surface.
    pub surface: Surf,
    /// A HUD mount's region, anchor and margin, when its opts gave them.
    pub region: Option<u8>,
    /// Likewise.
    pub anchor: Option<u8>,
    /// Likewise.
    pub margin: Option<f32>,
    /// A HUD root shown while the game hides its HUD (`hideWithGame: false`).
    pub shown_alone: bool,
    /// A window takes the focus when it opens.
    pub focus: bool,
    /// A window (or debug page) the player closed.
    pub closed: bool,
    /// A window's id.
    pub key: Option<Arc<str>>,
    /// A window's title from its opts.
    pub title: Option<Arc<str>>,
    /// A slot fill's owner's id.
    pub owner: Option<Arc<str>>,
    /// A slot fill's slot name.
    pub slot: Option<Arc<str>>,
    /// When it was mounted: a mod's surfaces go in that order.
    pub order: u64,
    /// Changes each time it is mounted or opened again.
    pub opened: u64,
    /// A World mount's opts.
    pub world: WorldOpts,
    /// Where a World root was this frame.
    pub placed: Placed,
    /// The renderer says a World root's point is behind the scene.
    pub occluded: bool,
}

/// What a mod's commits cost since its UI was made (wall ns), for its first flush's line and the inspector.
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct Cost {
    /// Batches committed.
    pub commits: i64,
    /// Their ops.
    pub ops: i64,
    /// Their JSON's bytes.
    pub bytes: i64,
    /// Parsing them.
    pub parse_ns: i64,
    /// Applying them.
    pub apply_ns: i64,
}

/// A mod's UI.
#[derive(Debug, Default)]
pub struct ModUi {
    /// Its serial, for events (never reused in a run).
    pub serial: u32,
    nodes: Vec<Option<UiNode>>,
    free: Vec<usize>,
    index: HashMap<u32, usize>,
    /// Nodes not dead.
    pub live: usize,
    /// Its mounts, [`MOUNTS`] places.
    pub mounts: Vec<Option<Mount>>,
    /// Slots it declares.
    pub nslots: usize,
    /// The image files its tree shows.
    pub images: ImageSet,
    /// `onEvents`'s function.
    pub on_events: Option<CallbackId>,
    /// A native mod's events (it has no `onEvents`): kept until it takes them ([`crate::services::ModApi::ui_take_events`]),
    /// at most [`super::EVENTS`].
    pub native_events: Vec<super::UiEvent>,
    /// `requestFlush`'s function, called at the end of this frame's update round.
    pub flush: Option<CallbackId>,
    /// A flush was called: the next is no longer its first.
    pub flushed: bool,
    /// Its commits' time, ops and bytes in this flush (the first flush's line says them).
    pub flush_ns: i64,
    /// Likewise.
    pub flush_ops: usize,
    /// Likewise.
    pub flush_bytes: usize,
    /// Every commit's since it was made.
    pub cost: Cost,
    /// Its journal entry (its stop gives the UI back).
    pub live_key: Option<LiveKey>,
}

impl ModUi {
    /// A mod's new UI.
    #[must_use]
    pub fn new(serial: u32) -> Self {
        Self { serial, mounts: vec![None; MOUNTS], ..Self::default() }
    }

    /// A node by pool index.
    ///
    /// # Panics
    ///
    /// When `i` is no node: the tree's own links never are.
    #[must_use]
    pub fn node(&self, i: usize) -> &UiNode {
        self.nodes[i].as_ref().expect("a node of the pool")
    }

    pub(crate) fn node_mut(&mut self, i: usize) -> &mut UiNode {
        self.nodes[i].as_mut().expect("a node of the pool")
    }

    /// A node's pool index by the mod's id (a dead one's too).
    #[must_use]
    pub fn find(&self, id: u32) -> Option<usize> {
        self.index.get(&id).copied()
    }

    /// Every node's pool index, in no order.
    pub fn indexes(&self) -> impl Iterator<Item = usize> + '_ {
        self.nodes.iter().enumerate().filter(|(_, n)| n.is_some()).map(|(i, _)| i)
    }

    /// A new node in the pool: its index.
    pub(crate) fn add(&mut self, n: UiNode) -> usize {
        let id = n.id;
        let i = if let Some(i) = self.free.pop() {
            self.nodes[i] = Some(n);
            i
        } else {
            self.nodes.push(Some(n));
            self.nodes.len() - 1
        };
        self.index.insert(id, i);
        i
    }

    /// A node freed (its slot back in the pool; its id free again).
    pub(crate) fn release(&mut self, i: usize) {
        if let Some(n) = self.nodes[i].take() {
            self.index.remove(&n.id);
            self.free.push(i);
        }
    }

    /// `i` taken off its parent.
    pub(crate) fn unlink(&mut self, i: usize) {
        let (parent, prev, next) = {
            let n = self.node(i);
            (n.parent, n.prev, n.next)
        };
        let Some(p) = parent else { return };
        match prev {
            Some(pv) => self.node_mut(pv).next = next,
            None => self.node_mut(p).first = next,
        }
        match next {
            Some(nx) => self.node_mut(nx).prev = prev,
            None => self.node_mut(p).last = prev,
        }
        let n = self.node_mut(i);
        n.parent = None;
        n.prev = None;
        n.next = None;
    }

    /// `i` made a child of `parent`, before `before` (`None`: last).
    pub(crate) fn link(&mut self, i: usize, parent: usize, before: Option<usize>) {
        let prev = match before {
            Some(b) => self.node(b).prev,
            None => self.node(parent).last,
        };
        {
            let n = self.node_mut(i);
            n.parent = Some(parent);
            n.next = before;
            n.prev = prev;
        }
        match prev {
            Some(pv) => self.node_mut(pv).next = Some(i),
            None => self.node_mut(parent).first = Some(i),
        }
        match before {
            Some(b) => self.node_mut(b).prev = Some(i),
            None => self.node_mut(parent).last = Some(i),
        }
    }

    /// `i`'s children, in order.
    #[must_use]
    pub fn children(&self, i: usize) -> Vec<usize> {
        let mut out = Vec::new();
        let mut c = self.node(i).first;
        while let Some(x) = c {
            out.push(x);
            c = self.node(x).next;
        }
        out
    }

    /// `i` and every node below it, parents before their children.
    #[must_use]
    pub fn subtree(&self, i: usize) -> Vec<usize> {
        let mut out = Vec::new();
        let mut stack = vec![i];
        while let Some(x) = stack.pop() {
            out.push(x);
            let mut kids = self.children(x);
            kids.reverse();
            stack.extend(kids);
        }
        out
    }

    /// The depth of `i`'s tree (1: a leaf).
    #[must_use]
    pub fn depth(&self, i: usize) -> usize {
        let mut most = 0;
        let mut stack = vec![(i, 1usize)];
        while let Some((x, d)) = stack.pop() {
            most = most.max(d);
            let mut c = self.node(x).first;
            while let Some(k) = c {
                stack.push((k, d + 1));
                c = self.node(k).next;
            }
        }
        most
    }

    /// The image ids its live nodes and draw lists hold.
    #[must_use]
    pub fn images_used(&self) -> BTreeSet<u32> {
        let mut used = BTreeSet::new();
        for n in self.nodes.iter().flatten() {
            used.extend(n.props.image);
            if let Some(d) = &n.draw {
                used.extend(d.images.iter().copied());
            }
        }
        used
    }

    /// Its live canvases' commands together.
    #[must_use]
    pub fn draw_cmds(&self) -> usize {
        self.nodes.iter().flatten().filter(|n| !n.dead).filter_map(|n| n.draw.as_ref()).map(|d| d.cmds.len()).sum()
    }

    /// Whether it has a window (or a debug page) open: a pointer capture applies while it has one.
    #[must_use]
    pub fn window_open(&self) -> bool {
        self.mounts.iter().flatten().any(|m| matches!(m.surface, Surf::Window | Surf::Debug) && !m.closed)
    }

    /// The root of `i`'s tree.
    #[must_use]
    pub fn root_of(&self, mut i: usize) -> usize {
        while let Some(p) = self.node(i).parent {
            i = p;
        }
        i
    }
}
