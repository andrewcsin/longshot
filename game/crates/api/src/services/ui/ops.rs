//! A batch of ops checked and applied whole (`ui.c`'s `commit_json`): op by op with an undo journal, the first op that
//! breaks a rule or a cap rolling the whole batch back. What a removed node held, and what a changed prop replaced, is
//! let go only once the batch is kept; a removed node's id cannot be used again in the batch that removed it.

use std::sync::Arc;

use crate::json::{Kind as J, Node, Rules, parse};

use super::canvas::{DRAW_CMDS, draw_make};
use super::props::{Element, P, S, anchor_of, at_of, fits, name_ok, occlude_of, props_from, region_of, vec_of};
use super::snapshot::DrawList;
use super::tree::{ModUi, Mount, Surf, UiNode, WorldOpts};
use super::{
    BATCH_BYTES, DEPTH, HUD_ROOTS, MEMBERS, NODES, OPS, SLOT_FILLS, SLOTS, TEXT_BYTES, WINDOWS, WORLD_FAR, WORLD_ROOTS,
};

/// What the mod holds of the UI's permissions (a mount's surface needs its own).
#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub struct UiGrants {
    /// `ui.hud`: HUD roots.
    pub hud: bool,
    /// `ui.window`: windows.
    pub window: bool,
    /// `ui.settings`: the settings page and the debug page.
    pub settings: bool,
    /// `gfx.world`: World roots, drawn in the scene (spec 10.2).
    pub world: bool,
}

impl UiGrants {
    /// Whether a mount on `s` may be drawn (a slot fill: any of the three).
    #[must_use]
    pub fn allows(self, s: Surf) -> bool {
        match s {
            Surf::Hud => self.hud,
            Surf::World => self.world,
            Surf::Window => self.window,
            Surf::Settings | Surf::Debug => self.settings,
            Surf::Slot => self.hud || self.window || self.settings,
        }
    }
}

/// The service's numbers a batch moves on.
#[derive(Debug, Default)]
pub struct Counters {
    /// Mounts made in this run (a mod's surfaces go in this order).
    pub mount_order: u64,
    /// Opens in this run.
    pub open_serial: u64,
}

enum Undo {
    Create(usize),
    Props(usize, Arc<super::props::Props>),
    Text(usize, Arc<str>),
    Draw(usize, Option<Arc<DrawList>>),
    Slot(usize, Option<Arc<str>>),
    Link { node: usize, parent: Option<usize>, before: Option<usize> },
    Remove { node: usize, count: usize, slots: usize },
    Mount { k: usize, was: Option<Box<Mount>>, node: usize, node_mount: Option<usize> },
}

struct Batch<'a> {
    u: &'a mut ModUi,
    undo: Vec<Undo>,
    linked: bool,
    drew: bool,
    grants: UiGrants,
    counters: &'a mut Counters,
}

type R<T = ()> = Result<T, String>;

/// A node id: a whole number from 1 to 2^31 - 1.
fn id_arg(v: &Node, what: &str) -> R<u32> {
    v.as_f64()
        .filter(|n| n.fract() == 0.0 && *n >= 1.0 && *n <= 2_147_483_647.0)
        .map(|n| {
            #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
            let id = n as u32;
            id
        })
        .ok_or_else(|| format!("{what} is a node id, a whole number from 1 to 2^31 - 1"))
}

impl Batch<'_> {
    /// A live node of the mod's by id.
    fn node_arg(&self, v: &Node, what: &str) -> R<usize> {
        let id = id_arg(v, what)?;
        match self.u.find(id) {
            Some(i) if !self.u.node(i).dead => Ok(i),
            Some(_) => Err(format!("{what} {id} is no node of the mod's (removed by this batch)")),
            None => Err(format!("{what} {id} is no node of the mod's")),
        }
    }

    fn create(&mut self, a: &[Node]) -> R {
        if a.len() != 4 {
            return Err("[\"create\", id, type, props]".into());
        }
        let id = id_arg(&a[1], "its id")?;
        if let Some(was) = self.u.find(id) {
            return Err(if self.u.node(was).dead {
                format!(
                    "node {id} was removed by this batch: an id is used again only after the commit that removed it"
                )
            } else {
                format!("node {id} already exists")
            });
        }
        let Some(name) = a[2].as_str() else { return Err("its type is an element's name".into()) };
        let Some(t) = Element::by_name(name) else {
            let shown: String = name.chars().take(40).collect();
            return Err(format!("\"{shown}\" is not an element (docs/modding/ui-channel.md lists them)"));
        };
        if self.u.live >= NODES {
            return Err(format!("a mod may have {NODES} nodes"));
        }
        let p = props_from(&mut self.u.images, t, None, Some(&a[3]))?;
        let i = self.u.add(UiNode {
            id,
            ty: t,
            dead: false,
            parent: None,
            first: None,
            last: None,
            prev: None,
            next: None,
            mount: None,
            props: Arc::new(p),
            text: Arc::from(""),
            slot: None,
            draw: None,
        });
        self.u.live += 1;
        self.undo.push(Undo::Create(i));
        Ok(())
    }

    fn set(&mut self, a: &[Node]) -> R {
        if a.len() != 3 {
            return Err("[\"set\", id, props]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        if !matches!(a[2].kind, J::Object(_)) {
            return Err("props are an object of plain values".into());
        }
        let (t, base) = {
            let n = self.u.node(i);
            (n.ty, Arc::clone(&n.props))
        };
        let p = props_from(&mut self.u.images, t, Some(&base), Some(&a[2]))?;
        let old = std::mem::replace(&mut self.u.node_mut(i).props, Arc::new(p));
        self.undo.push(Undo::Props(i, old));
        Ok(())
    }

    fn text(&mut self, a: &[Node]) -> R {
        if a.len() != 3 {
            return Err("[\"text\", id, string]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        let n = self.u.node(i);
        if n.ty != Element::Text {
            return Err(format!("node {} is a {}: only a Text has text", n.id, n.ty.name()));
        }
        let Some(s) = a[2].as_str() else { return Err("a Text's text is a string".into()) };
        if s.len() > TEXT_BYTES {
            return Err(format!("a Text's text is at most {TEXT_BYTES} bytes (it has {})", s.len()));
        }
        let old = std::mem::replace(&mut self.u.node_mut(i).text, Arc::from(s));
        self.undo.push(Undo::Text(i, old));
        Ok(())
    }

    fn insert(&mut self, a: &[Node]) -> R {
        if a.len() != 4 {
            return Err("[\"insert\", parentId, id, beforeId or 0]".into());
        }
        let parent = self.node_arg(&a[1], "its parent")?;
        let i = self.node_arg(&a[2], "its node")?;
        let before = if a[3].as_f64() == Some(0.0) { None } else { Some(self.node_arg(&a[3], "before")?) };
        let (pt, pid) = {
            let p = self.u.node(parent);
            (p.ty, p.id)
        };
        let n = self.u.node(i);
        if let Some(no) = fits(pt, n.ty) {
            return Err(format!("a {} {no}", pt.name()));
        }
        if n.mount.is_some() {
            return Err(format!("node {} is mounted: unmount it before it goes into a tree", n.id));
        }
        if let Some(b) = before
            && (self.u.node(b).parent != Some(parent) || b == i)
        {
            return Err(format!("node {} is not a child of node {pid}", self.u.node(b).id));
        }
        let mut p = Some(parent);
        let mut steps = 0;
        while let Some(x) = p {
            steps += 1;
            if x == i || steps > 2 * NODES {
                return Err(format!("node {} would be inside itself", n.id));
            }
            p = self.u.node(x).parent;
        }
        let (was_parent, was_next) = (n.parent, n.next);
        self.undo.push(Undo::Link {
            node: i,
            parent: was_parent,
            before: if was_parent.is_some() { was_next } else { None },
        });
        self.u.unlink(i);
        self.u.link(i, parent, before);
        self.linked = true;
        Ok(())
    }

    fn remove(&mut self, a: &[Node]) -> R {
        if a.len() != 2 {
            return Err("[\"remove\", id]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        self.remove_node(i)
    }

    /// `["reset"]`: every node of the mod's removed, its mounts with them, as `remove` of each root.
    fn reset(&mut self, a: &[Node]) -> R {
        if a.len() != 1 {
            return Err("[\"reset\"]".into());
        }
        let roots: Vec<usize> =
            self.u.indexes().filter(|&i| !self.u.node(i).dead && self.u.node(i).parent.is_none()).collect();
        for i in roots {
            self.remove_node(i)?;
        }
        Ok(())
    }

    fn remove_node(&mut self, i: usize) -> R {
        if self.u.node(i).mount.is_some() {
            self.unmount_node(i);
        }
        let n = self.u.node(i);
        self.undo.push(Undo::Link {
            node: i,
            parent: n.parent,
            before: if n.parent.is_some() { n.next } else { None },
        });
        self.u.unlink(i);
        let sub = self.u.subtree(i);
        let slots = sub.iter().filter(|&&x| self.u.node(x).slot.is_some()).count();
        for &x in &sub {
            self.u.node_mut(x).dead = true;
        }
        self.u.live -= sub.len();
        self.u.nslots -= slots;
        self.undo.push(Undo::Remove { node: i, count: sub.len(), slots });
        Ok(())
    }

    fn journal_mount(&mut self, k: usize, node: usize) {
        let was = self.u.mounts[k].clone().map(Box::new);
        let node_mount = self.u.node(node).mount;
        self.undo.push(Undo::Mount { k, was, node, node_mount });
    }

    fn unmount_node(&mut self, i: usize) {
        let Some(k) = self.u.node(i).mount else { return };
        self.journal_mount(k, i);
        self.u.mounts[k] = None;
        self.u.node_mut(i).mount = None;
    }

    fn unmount(&mut self, a: &[Node]) -> R {
        if a.len() != 2 {
            return Err("[\"unmount\", id]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        if self.u.node(i).mount.is_none() {
            return Err(format!("node {} is not mounted", self.u.node(i).id));
        }
        self.unmount_node(i);
        Ok(())
    }

    #[allow(clippy::too_many_lines, clippy::cast_possible_truncation)]
    fn mount(&mut self, a: &[Node]) -> R {
        if a.len() != 3 && a.len() != 4 {
            return Err("[\"mount\", id, surface, opts]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        let Some(sname) = a[2].as_str() else {
            return Err("the surface is \"hud\", \"window\", \"settings\", \"debug\", \"world\" or \"slot\"".into());
        };
        let Some(surface) = Surf::by_name(sname) else {
            let shown: String = sname.chars().take(20).collect();
            return Err(format!(
                "\"{shown}\" is no surface: \"hud\", \"window\", \"settings\", \"debug\", \"world\" or \"slot\""
            ));
        };
        // (each surface's permission: longshot/ui's mount() throws PermissionError first, so a batch refused here is
        // a reconciler that did not ask. A slot is drawn inside another mod's surface: any of the three)
        if !self.grants.allows(surface) {
            let need = surface.permission().unwrap_or("ui.hud, ui.window or ui.settings");
            return Err(format!(
                "mounting on \"{sname}\" needs the permission {need} (mod.json's \"permissions\", granted by the player)"
            ));
        }
        let opts = a.get(3);
        if let Some(o) = opts
            && !matches!(o.kind, J::Object(_) | J::Null)
        {
            return Err("opts are an object".into());
        }
        let (nid, nty, nparent, nmount, props) = {
            let n = self.u.node(i);
            (n.id, n.ty, n.parent, n.mount, Arc::clone(&n.props))
        };
        if nparent.is_some() {
            return Err(format!("node {nid} is in a tree: a root is mounted, not a child"));
        }
        if nty.is_surface() && Some(nty) != surface.own() {
            return Err(format!("a {} cannot be mounted on \"{sname}\"", nty.name()));
        }
        let mut want = Mount {
            node: i,
            surface,
            region: None,
            anchor: None,
            margin: None,
            shown_alone: false,
            focus: false,
            closed: false,
            key: None,
            title: None,
            owner: None,
            slot: None,
            order: 0,
            opened: 0,
            world: WorldOpts::default(),
            placed: super::tree::Placed::default(),
            occluded: false,
        };
        if let Some(J::Object(members)) = opts.map(|o| &o.kind) {
            for (k, v) in members {
                let ok = match (surface, k.as_str()) {
                    (Surf::Hud, "region") => region_of(v).map(|r| want.region = Some(r)).is_some(),
                    (Surf::Hud, "anchor") => anchor_of(v).map(|r| want.anchor = Some(r)).is_some(),
                    (Surf::Hud, "margin") => {
                        v.as_f64().filter(|m| (0.0..=512.0).contains(m)).map(|m| want.margin = Some(m as f32)).is_some()
                    }
                    (Surf::Hud, "hideWithGame") => match v.kind {
                        J::Bool(b) => {
                            want.shown_alone = !b;
                            true
                        }
                        _ => false,
                    },
                    (Surf::Window, "id") => {
                        v.as_str().filter(|s| name_ok(s)).map(|s| want.key = Some(Arc::from(s))).is_some()
                    }
                    (Surf::Window, "title") => {
                        v.as_str().filter(|s| s.len() <= 256).map(|s| want.title = Some(Arc::from(s))).is_some()
                    }
                    (Surf::Window, "focus") => match v.kind {
                        J::Bool(b) => {
                            want.focus = b;
                            true
                        }
                        _ => false,
                    },
                    (Surf::Slot, "mod") => {
                        v.as_str().filter(|s| s.len() <= 256).map(|s| want.owner = Some(Arc::from(s))).is_some()
                    }
                    (Surf::Slot, "name") => {
                        v.as_str().filter(|s| name_ok(s)).map(|s| want.slot = Some(Arc::from(s))).is_some()
                    }
                    (Surf::World, "at") => at_of(v).map(|at| want.world.at = Some(at)).is_some(),
                    (Surf::World, "offset") => vec_of(v, -100.0, 100.0).map(|o| want.world.offset = Some(o)).is_some(),
                    (Surf::World, "maxDistance") => v
                        .as_f64()
                        .filter(|m| (0.5..=WORLD_FAR).contains(m))
                        .map(|m| want.world.max_distance = Some(m as f32))
                        .is_some(),
                    (Surf::World, "fade") => v
                        .as_f64()
                        .filter(|m| (0.0..=WORLD_FAR).contains(m))
                        .map(|m| want.world.fade = Some(m as f32))
                        .is_some(),
                    (Surf::World, "occlude") => occlude_of(v).map(|o| want.world.occlude = Some(o)).is_some(),
                    _ => false,
                };
                if !ok {
                    let shown: String = k.chars().take(40).collect();
                    return Err(format!(
                        "\"{sname}\"'s opts take no \"{shown}\" of that value (docs/modding/ui-channel.md, Surfaces)"
                    ));
                }
            }
        }
        if surface == Surf::Window && want.key.is_none() {
            // (the Window element's id, else none)
            match props.str(S::Id) {
                Some(id) => want.key = Some(Arc::clone(id)),
                None => return Err("a window needs an id (its opts' \"id\", or the Window's)".into()),
            }
        }
        if surface == Surf::Slot && (want.owner.is_none() || want.slot.is_none()) {
            return Err("a slot's opts are {mod: its owner's id, name}".into());
        }
        if surface == Surf::World && want.world.at.is_none() && !(nty == Element::World && props.has(P::At)) {
            return Err("a World root needs a place: its opts' \"at\", or the World's".into());
        }
        // mounted already: a window the player closed opens again; anything else is refused
        if let Some(k) = nmount {
            let m = self.u.mounts[k].as_ref();
            if !m.is_some_and(|m| m.surface == Surf::Window && surface == Surf::Window && m.closed) {
                return Err(format!("node {nid} is mounted already"));
            }
        }
        // the caps, and the uniqueness of a window's id, the settings page and the debug page
        let (mut windows, mut huds, mut fills, mut worlds, mut free) = (0, 0, 0, 0, None);
        for (j, m) in self.u.mounts.iter().enumerate() {
            let Some(m) = m else {
                free = free.or(Some(j));
                continue;
            };
            if m.node == i {
                continue;
            }
            match m.surface {
                Surf::Window => windows += 1,
                Surf::Hud => huds += 1,
                Surf::Slot => fills += 1,
                Surf::World => worlds += 1,
                _ => {}
            }
            if surface == Surf::Settings && m.surface == Surf::Settings {
                return Err("the mod's settings page is mounted already".into());
            }
            if surface == Surf::Debug && m.surface == Surf::Debug {
                return Err("the mod's debug page is mounted already".into());
            }
            if surface == Surf::Window && m.surface == Surf::Window && m.key == want.key {
                return Err(format!("the mod has a window \"{}\" already", want.key.as_deref().unwrap_or("")));
            }
        }
        match surface {
            Surf::Window if windows >= WINDOWS => return Err(format!("a mod may have {WINDOWS} windows")),
            Surf::Hud if huds >= HUD_ROOTS => return Err(format!("a mod may have {HUD_ROOTS} HUD roots")),
            Surf::Slot if fills >= SLOT_FILLS => return Err(format!("a mod may fill {SLOT_FILLS} slots")),
            Surf::World if worlds >= WORLD_ROOTS => return Err(format!("a mod may have {WORLD_ROOTS} World roots")),
            _ => {}
        }
        let Some(k) = nmount.or(free) else { return Err("the mod's mounts are full".into()) };
        self.journal_mount(k, i);
        self.counters.mount_order += 1;
        self.counters.open_serial += 1;
        want.order = self.counters.mount_order;
        want.opened = self.counters.open_serial;
        // (a debug page starts closed: the player opens it)
        want.closed = surface == Surf::Debug;
        self.u.mounts[k] = Some(want);
        self.u.node_mut(i).mount = Some(k);
        Ok(())
    }

    fn slot(&mut self, a: &[Node]) -> R {
        if a.len() != 3 {
            return Err("[\"slot\", id, name or null]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        let name = match &a[2].kind {
            J::Null => None,
            J::String(s) if name_ok(s) => Some(s.as_str()),
            _ => return Err("a slot's name is 1 to 64 of a-z, A-Z, 0-9, '.', '_', ':' and '-'".into()),
        };
        let (ty, had) = {
            let n = self.u.node(i);
            (n.ty, n.slot.is_some())
        };
        if let Some(name) = name {
            if !ty.holds_children() || ty.is_surface() || ty == Element::Tabs {
                return Err(format!(
                    "a {} cannot be a slot (a slot holds other mods' roots: a container, a Button or a Badge)",
                    ty.name()
                ));
            }
            for c in self.u.indexes() {
                let n = self.u.node(c);
                if c != i && !n.dead && n.slot.as_deref() == Some(name) {
                    return Err(format!("the mod has a slot \"{name}\" already (node {})", n.id));
                }
            }
            if !had && self.u.nslots >= SLOTS {
                return Err(format!("a mod may declare {SLOTS} slots"));
            }
        }
        let old = std::mem::replace(&mut self.u.node_mut(i).slot, name.map(Arc::from));
        match (had, name.is_some()) {
            (true, false) => self.u.nslots -= 1,
            (false, true) => self.u.nslots += 1,
            _ => {}
        }
        self.undo.push(Undo::Slot(i, old));
        Ok(())
    }

    fn draw(&mut self, a: &[Node]) -> R {
        if a.len() != 3 {
            return Err("[\"draw\", id, commands]".into());
        }
        let i = self.node_arg(&a[1], "its id")?;
        let n = self.u.node(i);
        if n.ty != Element::Canvas {
            return Err(format!("node {} is a {}: only a Canvas draws", n.id, n.ty.name()));
        }
        let J::Array(cmds) = &a[2].kind else { return Err("a draw list is an array of commands".into()) };
        let list = draw_make(&mut self.u.images, cmds)?;
        let old = std::mem::replace(&mut self.u.node_mut(i).draw, list);
        self.undo.push(Undo::Draw(i, old));
        self.drew = true;
        Ok(())
    }

    /// Every tree's depth within [`DEPTH`].
    fn depth_ok(&self) -> R {
        for r in self.u.indexes() {
            let n = self.u.node(r);
            if n.dead || n.parent.is_some() {
                continue;
            }
            if self.u.depth(r) > DEPTH {
                return Err(format!("node {}'s tree is deeper than {DEPTH}", n.id));
            }
        }
        Ok(())
    }

    fn rollback(&mut self) {
        while let Some(e) = self.undo.pop() {
            match e {
                Undo::Create(i) => {
                    self.u.release(i);
                    self.u.live -= 1;
                }
                Undo::Props(i, p) => self.u.node_mut(i).props = p,
                Undo::Text(i, t) => self.u.node_mut(i).text = t,
                Undo::Draw(i, d) => self.u.node_mut(i).draw = d,
                Undo::Slot(i, s) => {
                    let had = self.u.node(i).slot.is_some();
                    match (had, s.is_some()) {
                        (true, false) => self.u.nslots -= 1,
                        (false, true) => self.u.nslots += 1,
                        _ => {}
                    }
                    self.u.node_mut(i).slot = s;
                }
                Undo::Link { node, parent, before } => {
                    self.u.unlink(node);
                    if let Some(p) = parent {
                        self.u.link(node, p, before);
                    }
                }
                Undo::Remove { node, count, slots } => {
                    for x in self.u.subtree(node) {
                        self.u.node_mut(x).dead = false;
                    }
                    self.u.live += count;
                    self.u.nslots += slots;
                }
                Undo::Mount { k, was, node, node_mount } => {
                    self.u.mounts[k] = was.map(|m| *m);
                    self.u.node_mut(node).mount = node_mount;
                }
            }
        }
    }

    fn keep(&mut self) {
        for e in std::mem::take(&mut self.undo) {
            if let Undo::Remove { node, .. } = e {
                // (the removed subtree freed now: its ids free for the next batch)
                if self.u.node(node).dead {
                    for x in self.u.subtree(node) {
                        self.u.release(x);
                    }
                }
            }
        }
    }
}

/// What a commit asks for, besides its batch.
pub struct Commit<'a> {
    /// The mod's UI.
    pub ui: &'a mut ModUi,
    /// What it holds of the UI's permissions.
    pub grants: UiGrants,
    /// The service's numbers.
    pub counters: &'a mut Counters,
}

/// A batch as JSON text applied to a mod's tree, whole or not at all: `Ok(ops)` with its ops when it was applied,
/// `Err(why)` when it was refused (nothing changed). `why` is the fault's text: `"op 3 (insert): ..."`.
pub fn commit(c: Commit<'_>, text: &str) -> Result<usize, String> {
    if text.len() > BATCH_BYTES {
        return Err(format!("the batch is {} bytes of JSON, over the {BATCH_BYTES} a batch may be", text.len()));
    }
    let rules = Rules {
        depth: 64,
        members: Some(MEMBERS),
        max_bytes: Some(BATCH_BYTES),
        refuse_duplicate_keys: true,
        strict_numbers: true,
    };
    let root = parse(text, rules).map_err(|e| format!("the batch is not JSON the game takes: {e}"))?;
    let J::Array(ops) = &root.kind else { return Err("a batch is an array of ops".into()) };
    if ops.len() > OPS {
        return Err(format!("a batch has at most {OPS} ops"));
    }
    let mut b = Batch { u: c.ui, undo: Vec::new(), linked: false, drew: false, grants: c.grants, counters: c.counters };
    let mut result = Ok(());
    for (index, op) in ops.iter().enumerate() {
        let J::Array(a) = &op.kind else {
            result = Err(format!("op {index} (?): an op is an array that starts with its name"));
            break;
        };
        let Some(name) = a.first().and_then(Node::as_str) else {
            result = Err(format!("op {index} (?): an op is an array that starts with its name"));
            break;
        };
        if a.len() > 4 {
            result = Err(format!("op {index} (?): too many parts"));
            break;
        }
        let r = match name {
            "create" => b.create(a),
            "set" => b.set(a),
            "text" => b.text(a),
            "insert" => b.insert(a),
            "remove" => b.remove(a),
            "reset" => b.reset(a),
            "mount" => b.mount(a),
            "unmount" => b.unmount(a),
            "slot" => b.slot(a),
            "draw" => b.draw(a),
            _ => {
                let shown: String = name.chars().take(20).collect();
                result = Err(format!(
                    "op {index} (?): \"{shown}\" is no op: create, set, text, insert, remove, reset, mount, unmount, slot, draw"
                ));
                break;
            }
        };
        if let Err(why) = r {
            result = Err(format!("op {index} ({name}): {why}"));
            break;
        }
    }
    if result.is_ok() && b.linked {
        result = b.depth_ok();
    }
    if result.is_ok() && b.drew {
        let total = b.u.draw_cmds();
        if total > DRAW_CMDS {
            result = Err(format!(
                "the mod's canvases would draw {total} commands together, over the {DRAW_CMDS} a mod's may"
            ));
        }
    }
    match result {
        Ok(()) => b.keep(),
        Err(_) => b.rollback(),
    }
    // (the images the tree no longer holds, or a refused batch made, let go)
    let used = b.u.images_used();
    b.u.images.retain(&used);
    result.map(|()| ops.len())
}
