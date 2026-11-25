//! The Mods tab drawn: the loader's rows ([`TabSnapshot`]) made one tree of the mods' UI elements (a batch of
//! `longshot/ui` ops), and what each input node does when the player uses it. Its texts are the old drawing's
//! (`gpu/vk/vk_menu.cpp` `draw_mods`) and the loader's own (a row's detail, note, state, warning and changes).
//!
//! Pure: the snapshot and what is shown come in, a test gives its own.
//!
//! **Pages.** The list (the tab's own lines, the mods, the lines across mods), a mod's page, its Permissions, and the
//! pages across mods (Keybinds, Commands, HUD layout). Another page joins as an [`Extra`] (the modtool's Get mods): a
//! line on the list that opens it, and its own tree builder and actions, without a change here.

use std::collections::BTreeMap;
use std::fmt::Write as _;

use api::json::string as js;
use api::loader::{Edit, PageStatus, TabRow, TabSnapshot};
use api::manifest::SettingType;
use api::services::shared::{HudPlace, REGION_NAMES};
use api::settings::SettingRow;
use api::settings::service::DEBUG_KEY;

/// The slot of the Settings mod's tree the tab is drawn in (its Mods tab's body).
pub const SLOT: &str = "mods";
/// The mod whose tree holds [`SLOT`].
pub const SLOT_OWNER: &str = "system/settings";
/// The most options a `Choice` takes (the UI channel's cap).
const CHOICES: usize = 64;

/// A page of the tab.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub enum Page {
    /// The list of mods.
    #[default]
    List,
    /// A mod's page, by its row's id.
    Mod(String),
    /// A mod's Permissions, by its row's id.
    Permissions(String),
    /// Every running mod's keys.
    Keybinds,
    /// The command palette's commands.
    Commands,
    /// The mods' HUD roots.
    Hud,
    /// An [`Extra`] page, by its id.
    Extra(String),
}

/// What is shown, and the tab's own state between frames.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct View {
    /// The page.
    pub page: Page,
    /// A mod picked up to move in the list (its row's id).
    pub grab: Option<String>,
    /// A mod whose Off was asked once (its dependents named): Off again within the time turns it off.
    pub off_asked: Option<String>,
    /// The line focused first on the page shown (its focus key): the one a Back came up to.
    pub focus: Option<String>,
}

/// Node ids an [`Extra`] page's own nodes start from (the tab's are below).
pub const EXTRA_FIRST_ID: u32 = 1_000_000;

/// A page another part of the game adds to the tab (the modtool's Get mods): a line on the list that opens it, and
/// its tree. Its nodes' ids are its own from [`EXTRA_FIRST_ID`] ([`Tree::node_with_id`]); [`Extra::event`] hears the
/// events of those.
pub trait Extra: Send {
    /// Its id ([`Page::Extra`]).
    fn id(&self) -> &str;
    /// Its line on the list, and its page's title.
    fn label(&self) -> &str;
    /// Its line's value (a count, a state), `""` none.
    fn value(&self) -> String {
        String::new()
    }
    /// Its page's lines, under its title and a Back button, as ops on `tree` under `parent`.
    fn build(&self, tree: &mut Tree, parent: u32);
    /// An event on one of its nodes: what the tab does then.
    fn event(&mut self, node: u32, kind: u8, value: Option<f64>, text: Option<&str>) -> Vec<Effect>;
}

/// What an input node does.
#[derive(Debug, Clone, PartialEq)]
pub enum Action {
    /// Open a page.
    Open(Page),
    /// Back up a page.
    Back,
    /// A mod's switch on the list (a toggle's change): on or off, asked first when it is needed by running mods.
    Switch(String),
    /// A mod's code accepted (its warning read): it turns on.
    Accept(String),
    /// Start again.
    Restart(String),
    /// Pick a mod up to move it (its page's Move in the list).
    Grab(String),
    /// Move the mod picked up a place (up, else down).
    Move(bool),
    /// Put it down.
    PutDown,
    /// An optional permission switched.
    Permission(String, String),
    /// A setting set from a toggle, a choice, a slider or a number (by its kind), a text or a keybind.
    Setting(String, String, SettingType),
    /// A command of the palette run with its arguments' defaults.
    Command(String, String),
    /// A HUD root moved: the option's index, 0 its own place, then the regions, then hidden.
    Hud(String, String),
    /// Reload the map.
    ReloadMap,
    /// Restart now.
    RestartNow,
}

/// What an action does outside the tab.
#[derive(Debug, Clone, PartialEq)]
pub enum Effect {
    /// An edit for the loader.
    Edit(Edit),
    /// The map reloaded.
    ReloadMap,
    /// The game started again now, everything saved.
    RestartNow,
    /// A page opened.
    Open(Page),
}

/// A tree being built: ops, ids, actions.
#[derive(Debug, Default)]
pub struct Tree {
    ops: Vec<String>,
    next: u32,
    /// Added to every id: a batch's ids are never the last batch's ([`NODE_BASES`]).
    base: u32,
    actions: BTreeMap<u32, Action>,
    lines: Vec<String>,
}

impl Tree {
    /// A node made under `parent` (0: a root), its props the JSON object's members.
    pub fn node(&mut self, parent: u32, ty: &str, props: &str) -> u32 {
        self.next = self.next.saturating_add(1);
        let id = self.base + self.next;
        self.add(parent, id, ty, props);
        id
    }

    /// A node of the caller's own id (an extra page's, from [`EXTRA_FIRST_ID`]).
    pub fn node_with_id(&mut self, parent: u32, id: u32, ty: &str, props: &str) -> u32 {
        let id = self.base + id;
        self.add(parent, id, ty, props);
        id
    }

    fn add(&mut self, parent: u32, id: u32, ty: &str, props: &str) {
        self.ops.push(format!("[\"create\",{id},\"{ty}\",{{{props}}}]"));
        if parent != 0 {
            self.ops.push(format!("[\"insert\",{parent},{id},0]"));
        }
    }

    /// A Text of `text` under `parent`.
    pub fn text(&mut self, parent: u32, text: &str, props: &str) -> u32 {
        let id = self.node(parent, "Text", props);
        self.ops.push(format!("[\"text\",{id},{}]", js(text)));
        id
    }

    /// A button: its focus key, its label, its help, its action.
    fn button(&mut self, parent: u32, focus: &str, label: &str, help: &str, a: Action) -> u32 {
        let id = self.node(parent, "Button", &format!("{},\"onPress\":true", input(focus, help, false)));
        self.text(id, label, "");
        self.lines.push(focus.to_owned());
        self.actions.insert(id, a);
        id
    }

    fn act(&mut self, id: u32, focus: &str, a: Action) {
        self.lines.push(focus.to_owned());
        self.actions.insert(id, a);
    }
}

/// A tree built.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Built {
    /// Its batch: the tree made again whole and mounted in the Settings mod's [`SLOT`].
    pub ops: String,
    /// Each input node's action, by its id.
    pub actions: BTreeMap<u32, Action>,
    /// The lines the player can choose, by their focus keys, in order.
    pub lines: Vec<String>,
}

/// An input's common props: its focus key, its help, disabled.
fn input(focus: &str, help: &str, disabled: bool) -> String {
    let mut p = format!("\"focusKey\":{}", js(focus));
    if !help.is_empty() {
        let _ = write!(p, ",\"help\":{}", js(help));
    }
    if disabled {
        p.push_str(",\"disabled\":true");
    }
    p
}

/// A row's name: its page's, else its folder under the mods folder.
#[must_use]
pub fn mod_name(r: &TabRow) -> &str {
    match &r.page {
        Some(p) if !p.name.is_empty() => &p.name,
        _ => r.id.strip_prefix("local/").unwrap_or(&r.id),
    }
}

/// What a mod's switch line says: on or off, waiting for permissions, not loaded, faulted.
#[must_use]
pub fn status_text(r: &TabRow) -> &'static str {
    if !r.enabled {
        return "Off";
    }
    match r.page.as_ref().map(|p| p.status) {
        Some(PageStatus::Waiting) => "On, waits for permissions",
        Some(PageStatus::Stopped) => "On, stopped",
        Some(PageStatus::Failed) => "On, its start failed",
        Some(PageStatus::NotLoaded | PageStatus::Cannot) => "On, not loaded",
        _ => "On",
    }
}

/// A mod's help on the list and its page's switch: what it is, by whom, and what its keys do (`on_page`: its switch).
#[must_use]
pub fn mod_help(snap: &TabSnapshot, r: &TabRow, view: &View, on_page: bool) -> String {
    let mut help = r.detail.clone();
    if let Some(p) = r.page.as_ref().filter(|p| !p.author.is_empty()) {
        let _ = write!(help, " By {}.", p.author);
    }
    let mut hint = if r.note.is_empty() { String::new() } else { format!("{} ", r.note) };
    if view.off_asked.as_deref() == Some(r.id.as_str()) {
        hint = format!(
            "Turning it off stops {} too: they need it. Off again turns them all off. ",
            r.dependents.join(", ")
        );
    } else if r.asks && !r.warning.is_empty() {
        let _ = write!(
            hint,
            "{} {} ",
            r.warning,
            if on_page { "Accept turns it on." } else { "Its page's Accept accepts it." }
        );
    } else if r.build {
        hint.push_str("It waits for a build of the game (Longshot Builder). ");
    }
    if on_page {
        hint.push_str(if r.live {
            "On and Off take effect at once, while you play."
        } else {
            "Its switch takes effect at the next start."
        });
    } else if r.system {
        hint.push_str("A mod of Longshot's own: it stays first. Its name opens its page.");
    } else if !r.cheats_folder.is_empty() {
        hint.push_str("Its switch turns it on or off; its name opens its page: its switch and its cheats.");
    } else {
        hint.push_str("Its switch turns it on or off; its name opens its page: its switch, permissions and settings.");
    }
    if snap.list_bad && !r.note.contains("mods.json") {
        hint = format!("mods.json is not a list of mods, so every mod is on (the log says why). {hint}");
    }
    [help.trim(), hint.trim()].iter().filter(|t| !t.is_empty()).copied().collect::<Vec<_>>().join("\n\n")
}

/// The list's Reload the map line: its value and its help; `None` while none is offered or said.
fn reload_line(snap: &TabSnapshot) -> Option<(&'static str, String, bool)> {
    let o = &snap.reload;
    if o.paths == 0 && !o.busy && o.why.is_empty() {
        return None;
    }
    let offered = o.paths > 0 && !o.busy;
    let value = if o.busy {
        "Reloading..."
    } else if offered {
        "Reload"
    } else {
        "Not reloaded"
    };
    let mut help = if o.paths > 0 {
        format!(
            "{}{} loaded by the map you are in: the game keeps the old bytes until it loads them again.",
            o.paths,
            if o.paths == 1 { " changed file was" } else { " changed files were" }
        )
    } else {
        String::new()
    };
    if !o.why.is_empty() {
        let _ = write!(help, "{}The last reload: {}.", if help.is_empty() { "" } else { " " }, o.why);
    }
    let hint = if o.busy {
        "The map is being reloaded."
    } else if o.paths > 0 {
        "Enter takes Link back into this map through the game's own map change, then puts him back where he stood."
    } else {
        "The change shows when you next enter the map."
    };
    Some((value, join(&help, hint), offered))
}

/// The list's Restart now line: its value and its help (`builder`: the game holds a channel to the builder).
fn restart_line(snap: &TabSnapshot, builder: bool) -> (&'static str, String) {
    let n = snap.rebuild.len();
    let mut help = "The mods' order or switches changed: they apply at the next start.".to_owned();
    if n > 0 {
        let _ = write!(
            help,
            " {n}{}{}",
            if n == 1 { " mod has" } else { " mods have" },
            if builder {
                " code that waits for a build: Longshot Builder builds the game first, then starts it again."
            } else {
                " code that waits for a build, and only Longshot Builder can build it: this game was not started by it, so \
                 the code applies once you start the game from Longshot Builder."
            }
        );
    }
    let value = if n > 0 && builder { "Build, then start" } else { "To apply" };
    (
        value,
        join(&help, "Enter saves the settings and starts the game again now. Progress since your last save is lost."),
    )
}

/// The list's Safe start line: its label, its value and its help (the old drawing's). It has nothing to press: a safe
/// start is the builder's (`LONGSHOT_SAFE_START=1`, [`crate::safe_start`]) or the game's (`HOS_NO_MODS`). `safe`: 0
/// none, 1 set for the game, 2 the builder's for this start.
fn safe_line(safe: u8) -> (&'static str, &'static str, String) {
    match safe {
        1 => (
            "Started without mods (safe start)",
            "Set for this game",
            join(
                "This game was started with Safe start (HOS_NO_MODS, the launcher's Safe start): no mods but Longshot's own.",
                "Start the game without it to have your mods again.",
            ),
        ),
        2 => (
            "Started without mods (safe start)",
            "From the builder",
            join(
                "Started without mods (safe start): Longshot Builder started this game with no mods but Longshot's own, and \
                 the list is kept as it was.",
                "Start the game again from Longshot Builder or the launcher to have your mods again.",
            ),
        ),
        _ => (
            "Safe start",
            "From the builder",
            "A start with no mods but Longshot's own, for a mod that keeps the game from starting or playing: the \
             launcher's Safe start, or Longshot.exe play --safe-start. The list and your mods are kept."
                .to_owned(),
        ),
    }
}

fn join(a: &str, b: &str) -> String {
    [a, b].iter().filter(|t| !t.is_empty()).copied().collect::<Vec<_>>().join("\n\n")
}

/// What the tree is built from beside the snapshot.
#[derive(Debug, Clone, Copy, Default)]
pub struct Context {
    /// The game holds a channel to the builder.
    pub builder: bool,
    /// The Safe start: 0 none, 1 set for the game, 2 the tab's for this start.
    pub safe_start: u8,
}

/// A line of the list's own: its name, a value button, its help.
fn action_line(t: &mut Tree, parent: u32, focus: &str, name: &str, value: &str, help: &str, a: Option<Action>) {
    let line = t.node(parent, "Row", "\"align\":\"center\"");
    t.text(line, name, "\"grow\":true");
    match a {
        Some(a) => {
            t.button(line, focus, value, help, a);
        }
        None => {
            t.text(line, value, "\"color\":\"muted\"");
        }
    }
}

fn list(t: &mut Tree, root: u32, snap: &TabSnapshot, view: &View, cx: Context, extras: &[&dyn Extra]) {
    if let Some((value, help, offered)) = reload_line(snap) {
        let a = offered.then_some(Action::ReloadMap);
        action_line(t, root, "@reload", "Reload the map to see the change", value, &help, a);
    }
    if snap.changed != 0 {
        let (value, help) = restart_line(snap, cx.builder);
        action_line(t, root, "@restart", "Restart now", value, &help, Some(Action::RestartNow));
    }
    let mods = t.node(root, "Section", &format!("\"title\":{}", js("Mods")));
    for (i, r) in snap.rows.iter().enumerate() {
        let line = t.node(mods, "Row", "\"align\":\"center\"");
        let help = mod_help(snap, r, view, false);
        let name = format!("{} >", mod_name(r));
        if view.grab.as_deref() == Some(r.id.as_str()) {
            // (picked up: Up and Down buttons move it, Put down ends; never above a system mod)
            t.text(line, mod_name(r), "\"grow\":true");
            let above_system = i == 0 || snap.rows.get(i - 1).is_some_and(|p| p.system);
            let up = t.node(
                line,
                "Button",
                &format!("{},\"onPress\":true", input(&format!("{}:up", r.id), "", above_system)),
            );
            t.text(up, "Move up", "");
            t.act(up, &format!("{}:up", r.id), Action::Move(true));
            let last = i + 1 == snap.rows.len();
            let down =
                t.node(line, "Button", &format!("{},\"onPress\":true", input(&format!("{}:down", r.id), "", last)));
            t.text(down, "Move down", "");
            t.act(down, &format!("{}:down", r.id), Action::Move(false));
            t.button(
                line,
                &format!("{}:put", r.id),
                "Put down",
                "Its place applies at the next start.",
                Action::PutDown,
            );
            continue;
        }
        let open = t.button(line, &r.id, &name, &help, Action::Open(Page::Mod(r.id.clone())));
        if danger(r) {
            t.text(open, "!", "\"color\":\"danger\"");
        }
        let sw = t.node(
            line,
            "Toggle",
            &format!(
                "\"label\":{},{},\"value\":{},\"onChange\":true",
                js(mod_name(r)),
                input(&format!("{}:on", r.id), &help, r.required && r.enabled),
                r.enabled
            ),
        );
        t.act(sw, &format!("{}:on", r.id), Action::Switch(r.id.clone()));
    }
    let shared = &snap.shared;
    if !shared.keybinds.is_empty() || !shared.commands.is_empty() || !shared.hud.is_empty() || !extras.is_empty() {
        let across = t.node(root, "Section", &format!("\"title\":{}", js("Across mods")));
        if !shared.keybinds.is_empty() {
            let clashes = shared.keybinds.iter().filter(|k| !k.clashes.is_empty()).count();
            let v =
                if clashes > 0 { format!("{clashes} share a key") } else { format!("{} keys", shared.keybinds.len()) };
            open_line(t, across, "@keybinds", "Keybinds", &v, Page::Keybinds);
        }
        if !shared.commands.is_empty() {
            let n = shared.commands.len();
            let v = format!("{n} {}", if n == 1 { "command" } else { "commands" });
            open_line(t, across, "@commands", "Commands", &v, Page::Commands);
        }
        if !shared.hud.is_empty() {
            let n = shared.hud.len();
            let v = format!("{n} {}", if n == 1 { "root" } else { "roots" });
            open_line(t, across, "@hud", "HUD layout", &v, Page::Hud);
        }
        for e in extras {
            let focus = format!("@extra:{}", e.id());
            open_line(t, across, &focus, e.label(), &e.value(), Page::Extra(e.id().to_owned()));
        }
    }
    let (label, value, help) = safe_line(cx.safe_start);
    // (nothing to press: a line the keys reach for its help)
    let line = t.node(root, "Row", "\"align\":\"center\"");
    t.text(line, label, "\"grow\":true");
    let id = t.node(line, "Button", &format!("{},\"disabled\":true", input("@safe", &help, false)));
    t.text(id, value, "\"color\":\"muted\"");
}

fn open_line(t: &mut Tree, parent: u32, focus: &str, name: &str, value: &str, page: Page) {
    let line = t.node(parent, "Row", "\"align\":\"center\"");
    t.button(line, focus, &format!("{name} >"), "", Action::Open(page));
    if !value.is_empty() {
        t.text(line, value, "\"color\":\"muted\"");
    }
}

/// A mod's state on the list: a fault, or an unsafe permission it holds or needs.
#[must_use]
pub fn danger(r: &TabRow) -> bool {
    let Some(p) = &r.page else { return false };
    p.can_restart
        || matches!(p.status, PageStatus::Stopped | PageStatus::Failed)
        || p.permissions.iter().any(|q| q.risk == "unsafe" && (q.granted || !q.optional))
}

/// A page's title and its Back button (focused first).
fn head(t: &mut Tree, root: u32, title: &str) -> u32 {
    let back = t.node(root, "Button", "\"focusKey\":\"@back\",\"onPress\":true,\"autoFocus\":true");
    t.text(back, "< Back", "");
    t.act(back, "@back", Action::Back);
    t.node(root, "Section", &format!("\"title\":{}", js(title)))
}

/// The page's "About" lines: label and text, each said only when it has something.
#[must_use]
pub fn about(r: &TabRow) -> Vec<(&'static str, String)> {
    let mut out = Vec::new();
    if let Some(p) = &r.page {
        if !p.version.is_empty() {
            let by = if p.author.is_empty() { String::new() } else { format!(", by {}", p.author) };
            out.push(("Version", format!("{}{by}", p.version)));
        }
        if !p.state.is_empty() {
            out.push(("State", p.state.clone()));
        }
        // (the Changes line: what a stop undid of its writes to the game's state)
        if !p.changes.is_empty() {
            out.push(("Changes", p.changes.clone()));
        }
    }
    out.push(("Has", if r.detail.is_empty() { "Nothing Longshot uses.".to_owned() } else { r.detail.clone() }));
    if !r.modules.is_empty() {
        out.push(("Code modules", r.modules.clone()));
    }
    if !r.note.is_empty() {
        out.push(("Notes", r.note.clone()));
    }
    out
}

fn mod_page(t: &mut Tree, root: u32, snap: &TabSnapshot, r: &TabRow, view: &View) {
    let sec = head(t, root, mod_name(r));
    if mod_name(r) != r.id {
        t.text(sec, &r.id, "\"color\":\"muted\",\"size\":\"small\"");
    }
    let help = mod_help(snap, r, view, true);
    let sw = t.node(
        sec,
        "Toggle",
        &format!(
            "\"label\":{},{},\"value\":{},\"onChange\":true",
            js(status_text(r)),
            input("@switch", &help, r.required && r.enabled),
            r.enabled
        ),
    );
    t.act(sw, "@switch", Action::Switch(r.id.clone()));
    if r.asks && !r.warning.is_empty() {
        // (its code asks first: the loader's warning, and Accept, which turns it on; a game that cannot keep a yes (the
        // confined one) says where to accept it instead, and has no Accept)
        t.text(sec, &r.warning, "\"color\":\"danger\"");
        if !r.warning.ends_with(api::loader::ACCEPT_ELSEWHERE) {
            t.button(sec, "@accept", "Accept", &r.warning, Action::Accept(r.id.clone()));
        }
    }
    let Some(page) = &r.page else {
        about_section(t, root, r);
        move_line(t, root, r);
        return;
    };
    if !page.permissions.is_empty() {
        let granted = page.permissions.iter().filter(|p| p.granted).count();
        let optional = page.permissions.iter().filter(|p| p.optional).count();
        let line = t.node(sec, "Row", "\"align\":\"center\"");
        let what = format!(
            "What {} may do: what it needs, granted when it was turned on, and what it may ask for while it runs ({optional} \
             optional).\n\nEnter shows them, with their risks; the optional ones are switched there.",
            mod_name(r)
        );
        t.button(line, "@permissions", "Permissions >", &what, Action::Open(Page::Permissions(r.id.clone())));
        t.text(line, &format!("{granted} of {} granted", page.permissions.len()), "\"color\":\"muted\"");
    }
    if !page.settings.is_empty() || page.debug_key.is_some() {
        let s = t.node(root, "Section", &format!("\"title\":{}", js("Settings")));
        for row in &page.settings {
            setting(t, s, &r.id, row, &row.spec.id);
        }
        if let Some(row) = &page.debug_key {
            setting(t, s, &r.id, row, DEBUG_KEY);
        }
    }
    about_section(t, root, r);
    if page.can_restart {
        let help = join(
            &page.state,
            "Enter starts it again at the next frame, its script afresh. Its storage and settings are kept.",
        );
        t.button(root, "@restart-mod", &format!("Start {} again", mod_name(r)), &help, Action::Restart(r.id.clone()));
    }
    move_line(t, root, r);
}

fn about_section(t: &mut Tree, root: u32, r: &TabRow) {
    let a = t.node(root, "Section", &format!("\"title\":{}", js("About")));
    for (label, text) in about(r) {
        let line = t.node(a, "Row", "");
        t.text(line, label, "\"width\":260,\"color\":\"muted\"");
        t.text(line, &text, "\"grow\":true");
    }
}

fn move_line(t: &mut Tree, root: u32, r: &TabRow) {
    if !r.system {
        let help = "Its place in the load order: a mod lower in the list wins a file two mods have.\n\nEnter takes you to the \
                    list with it picked up: Move up or Move down moves it, Put down ends. Its place applies at the next start.";
        t.button(root, "@move", "Move in the list", help, Action::Grab(r.id.clone()));
    }
}

/// A mod's setting as its input: a toggle, a choice, a slider, a number or a text (a color's too), a keybind.
fn setting(t: &mut Tree, parent: u32, mod_id: &str, row: &SettingRow, key: &str) {
    let s = &row.spec;
    let focus = format!("@setting:{key}");
    let help = s.help.clone().unwrap_or_default();
    let base = format!("\"label\":{},{}", js(&s.label), input(&focus, &help, !row.editable));
    let v: serde_json::Value = serde_json::from_str(&row.value).unwrap_or(serde_json::Value::Null);
    let (ty, props) = match &s.kind {
        SettingType::Toggle => {
            ("Toggle", format!("{base},\"value\":{},\"onChange\":true", v.as_bool().unwrap_or(false)))
        }
        SettingType::Choice { options } => {
            let o = options.iter().take(CHOICES).map(|o| js(o)).collect::<Vec<_>>().join(",");
            ("Choice", format!("{base},\"options\":[{o}],\"value\":{},\"onChange\":true", v.as_u64().unwrap_or(0)))
        }
        SettingType::Slider { min, max, step, unit } => {
            let unit = unit.as_ref().map(|u| format!(",\"unit\":{}", js(u))).unwrap_or_default();
            let now = v.as_f64().unwrap_or(*min);
            (
                "Slider",
                format!("{base},\"value\":{now},\"min\":{min},\"max\":{max},\"step\":{step}{unit},\"onChange\":true"),
            )
        }
        SettingType::Number { .. } | SettingType::Color => {
            let text = match &v {
                serde_json::Value::String(t) => t.clone(),
                serde_json::Value::Null => String::new(),
                other => other.to_string(),
            };
            ("TextInput", format!("{base},\"value\":{},\"onSubmit\":true", js(&text)))
        }
        SettingType::Text { max_length, secret } => {
            let text = if *secret { String::new() } else { v.as_str().unwrap_or_default().to_owned() };
            let most = (*max_length).clamp(1, 4096);
            ("TextInput", format!("{base},\"value\":{},\"maxLength\":{most},\"onSubmit\":true", js(&text)))
        }
        SettingType::Keybind => {
            let key = v.get("key").and_then(serde_json::Value::as_str).unwrap_or_default();
            ("Keybind", format!("{base},\"value\":{},\"onChange\":true", js(key)))
        }
        SettingType::Button => return,
    };
    let id = t.node(parent, ty, &props);
    t.act(id, &focus, Action::Setting(mod_id.to_owned(), key.to_owned(), s.kind.clone()));
}

fn permissions(t: &mut Tree, root: u32, r: &TabRow) {
    let sec = head(t, root, &format!("{}: Permissions", mod_name(r)));
    let Some(page) = &r.page else { return };
    for (k, p) in page.permissions.iter().enumerate() {
        let told = if p.told.is_empty() { p.name.as_str() } else { p.told };
        let risk = match p.risk {
            "unsafe" => ": unsafe, only for mods you trust",
            "high" => ": high",
            "medium" => ": medium",
            _ => "",
        };
        let help = format!("{}{risk}", p.name);
        let focus = format!("@perm:{k}");
        if p.switchable {
            let id = t.node(
                sec,
                "Toggle",
                &format!(
                    "\"label\":{},{},\"value\":{},\"onChange\":true",
                    js(told),
                    input(&focus, &help, false),
                    p.granted
                ),
            );
            t.act(id, &focus, Action::Permission(r.id.clone(), p.name.clone()));
        } else {
            let line = t.node(sec, "Row", "");
            t.text(line, told, "\"grow\":true");
            let v = match (p.optional, p.granted) {
                (true, true) => "Granted",
                (true, false) => "Not granted",
                (false, true) => "Required, granted",
                (false, false) => "Required, not granted",
            };
            t.text(line, v, &format!("\"color\":{}", js(if risk.is_empty() { "muted" } else { "danger" })));
        }
    }
}

fn keybinds(t: &mut Tree, root: u32, snap: &TabSnapshot) {
    let sec = head(t, root, "Keybinds");
    for k in &snap.shared.keybinds {
        let line = t.node(sec, "Row", "");
        t.text(line, &format!("{}: {}", name_of(snap, &k.mod_id), k.label), "\"grow\":true");
        let keys = [k.key.as_deref(), k.pad.as_deref()].iter().flatten().copied().collect::<Vec<_>>().join(", ");
        let shown = if keys.is_empty() { "None".to_owned() } else { keys };
        t.text(line, &shown, if k.clashes.is_empty() { "\"color\":\"muted\"" } else { "\"color\":\"danger\"" });
    }
}

/// A mod's name by its manifest id (its row's, else the id).
fn name_of<'a>(snap: &'a TabSnapshot, id: &'a str) -> &'a str {
    snap.rows.iter().find(|r| r.page.as_ref().is_some_and(|p| p.id == id)).map_or(id, mod_name)
}

fn commands(t: &mut Tree, root: u32, snap: &TabSnapshot) {
    let sec = head(t, root, "Commands");
    for (k, c) in snap.shared.commands.iter().enumerate() {
        t.button(sec, &format!("@command:{k}"), &c.label, &c.help, Action::Command(c.mod_id.clone(), c.id.clone()));
    }
}

/// The HUD page's options for a root: its own place, each region, hidden.
#[must_use]
pub fn hud_options() -> Vec<String> {
    let mut o = vec!["Its own place".to_owned()];
    o.extend(REGION_NAMES.iter().map(|r| (*r).to_owned()));
    o.push("Hidden".to_owned());
    o
}

/// A HUD place as the option's index of [`hud_options`], and back.
#[must_use]
pub fn hud_index(p: HudPlace) -> usize {
    if p.hidden { REGION_NAMES.len() + 1 } else { p.region.map_or(0, |r| usize::from(r) + 1) }
}

/// The place an option's index of [`hud_options`] is.
#[must_use]
pub fn hud_place(i: usize) -> Option<HudPlace> {
    match i {
        0 => Some(HudPlace { region: None, hidden: false }),
        i if i <= REGION_NAMES.len() => Some(HudPlace { region: u8::try_from(i - 1).ok(), hidden: false }),
        i if i == REGION_NAMES.len() + 1 => Some(HudPlace { region: None, hidden: true }),
        _ => None,
    }
}

fn hud(t: &mut Tree, root: u32, snap: &TabSnapshot) {
    let sec = head(t, root, "HUD layout");
    let o = hud_options().iter().map(|o| js(o)).collect::<Vec<_>>().join(",");
    for (k, h) in snap.shared.hud.iter().enumerate() {
        let focus = format!("@hud:{k}");
        let id = t.node(
            sec,
            "Choice",
            &format!(
                "\"label\":{},{},\"options\":[{o}],\"value\":{},\"onChange\":true",
                js(&format!("{}: {}", h.mod_id, h.label)),
                input(&focus, "", false),
                hud_index(h.place)
            ),
        );
        t.act(id, &focus, Action::Hud(h.mod_id.clone(), h.key.clone()));
    }
}

/// The tree for `view`: the page shown, mounted in the Settings mod's [`SLOT`].
#[must_use]
pub fn build(snap: &TabSnapshot, view: &View, cx: Context, extras: &[&dyn Extra]) -> Built {
    build_from(snap, view, cx, extras, 0)
}

/// The two id ranges batches take in turn: a batch's `reset` removes the last batch's nodes, and `longshot/ui` takes an
/// id again only after the commit that removed it, so the next batch's nodes take the other range. An extra page's ids
/// ([`EXTRA_FIRST_ID`] up) move with them ([`ModsTab::node_base`](super::ModsTab::node_base)).
pub const NODE_BASES: [u32; 2] = [0, 1 << 29];

/// [`build`] with every id `base` up ([`NODE_BASES`]).
#[must_use]
pub fn build_from(snap: &TabSnapshot, view: &View, cx: Context, extras: &[&dyn Extra], base: u32) -> Built {
    let mut t = Tree { ops: vec!["[\"reset\"]".to_owned()], base, ..Tree::default() };
    let root = t.node(0, "Column", "");
    let row = |id: &str| snap.rows.iter().find(|r| r.id == id);
    let extra = |id: &str| extras.iter().find(|e| e.id() == id).copied();
    match &view.page {
        Page::Mod(id) => match row(id) {
            Some(r) => mod_page(&mut t, root, snap, r, view),
            None => list(&mut t, root, snap, view, cx, extras), // (its mod went: the list)
        },
        Page::Permissions(id) => match row(id) {
            Some(r) => permissions(&mut t, root, r),
            None => list(&mut t, root, snap, view, cx, extras),
        },
        Page::Keybinds => keybinds(&mut t, root, snap),
        Page::Commands => commands(&mut t, root, snap),
        Page::Hud => hud(&mut t, root, snap),
        Page::Extra(id) => match extra(id) {
            Some(e) => {
                let sec = head(&mut t, root, e.label());
                e.build(&mut t, sec);
            }
            None => list(&mut t, root, snap, view, cx, extras),
        },
        Page::List => list(&mut t, root, snap, view, cx, extras),
    }
    if let Some(k) = &view.focus {
        // (the line a Back came up to, focused first: its input's focusKey, the first of it)
        let key = format!("\"focusKey\":{}", js(k));
        if let Some(op) = t.ops.iter_mut().find(|o| o.contains(&key)) {
            *op = op.replacen(&key, &format!("{key},\"autoFocus\":true"), 1);
        }
    }
    t.ops.push(format!("[\"mount\",{root},\"slot\",{{\"mod\":{},\"name\":{}}}]", js(SLOT_OWNER), js(SLOT)));
    Built { ops: format!("[{}]", t.ops.join(",")), actions: t.actions, lines: t.lines }
}

/// The page Back goes up to from `page`, and the line there that opened it (its focus key); `None` from the list (the
/// menu closes).
#[must_use]
pub fn up(page: &Page) -> Option<(Page, String)> {
    match page {
        Page::List => None,
        Page::Permissions(id) => Some((Page::Mod(id.clone()), "@permissions".to_owned())),
        Page::Mod(id) => Some((Page::List, id.clone())),
        Page::Keybinds => Some((Page::List, "@keybinds".to_owned())),
        Page::Commands => Some((Page::List, "@commands".to_owned())),
        Page::Hud => Some((Page::List, "@hud".to_owned())),
        Page::Extra(id) => Some((Page::List, format!("@extra:{id}"))),
    }
}
