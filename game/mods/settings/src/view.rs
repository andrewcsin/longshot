//! The settings drawn: the renderer's declarations and their rows' states made one tree of the mods' UI elements (a
//! batch of `longshot/ui` ops), and what each input node does when the player uses it.
//!
//! Pure: what the renderer says comes in through [`Source`], so a test gives its own.

use std::collections::BTreeMap;
use std::fmt::Write as _;

use api::json::string as js;
use host_sys::renderer_settings::{Binding, Decl, Kind, State, bind};

/// The Mods tab's id among the renderer's tabs: its body is a slot the Mods tab mod (`system/mods-tab`) fills.
pub const MODS_TAB: &str = "mods";
/// That slot's name.
pub const MODS_SLOT: &str = "mods";

/// The most options a `Choice` takes (the UI channel's cap).
pub const CHOICES: usize = 64;

/// What the tree is built from: the rows' states and their values' texts, by key.
pub trait Source {
    /// A row as it is now.
    fn state(&self, key: &str) -> Option<State>;
    /// The text of a value of a row.
    fn text(&self, key: &str, value: i32) -> String;
}

/// What is shown: a tab of the strip, or a page a link opened (from that tab).
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct View {
    /// The tab shown (its index among the tabs).
    pub tab: usize,
    /// The page a link opened, with the link's label, on top of the tab.
    pub page: Option<(String, String)>,
    /// A row's question (its `confirm`), drawn as a dialog in the page's stead until it is answered.
    pub asking: Option<Asking>,
}

/// A row's question before it acts.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Asking {
    /// The row's key.
    pub key: String,
    /// The dialog's title: the row's label.
    pub title: String,
    /// The question.
    pub question: String,
    /// The yes button's text: the row's verb, or its label.
    pub yes: String,
    /// Yes is the answer chosen first (a binding's Swap); else Cancel is.
    pub yes_default: bool,
    /// What a yes does.
    pub then: Then,
}

/// What a question's yes does.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Then {
    /// The row's press.
    Press,
    /// The row set to the value.
    Set(i32),
}

/// What an input node does.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Action {
    /// A toggle's change sets its row to 0 or 1.
    Toggle(String),
    /// A choice's change sets its row to the value of the option's index.
    Choice(String, Vec<i32>),
    /// A slider's change sets its row to the number.
    Slider(String),
    /// A button's press (a choice's verb, a binding's reset with no question).
    Press(String),
    /// A row that asks first: its question shown (a button's press, a toggle turned on).
    Ask(Asking),
    /// A toggle that asks before it is turned on (off: set at once).
    ToggleAsks(Asking),
    /// The question answered yes.
    Yes,
    /// The question answered no.
    No,
    /// A binding's gamepad slot set to the code of the option's index (`-1` none).
    Bind(String, u16, Vec<i32>),
    /// A binding's key slot set to the key of the name the `Keybind` gives.
    BindKey(String, u16),
    /// A binding's toggle.
    BindToggle(String),
    /// A text's submit.
    Text(String),
    /// A link opens its page (its id, the link's label).
    Open(String, String),
    /// Back from a page to its tab.
    Back,
    /// The tab strip's change.
    Tabs,
}

/// A tree built.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Built {
    /// Its batch: the tree made again whole and mounted as the settings page.
    pub ops: String,
    /// Each input node's action, by its id.
    pub actions: BTreeMap<u32, Action>,
    /// The rows drawn, by key, in order (headings by their section's id).
    pub drawn: Vec<String>,
}

struct Tree {
    ops: Vec<String>,
    next: u32,
    built: Built,
}

impl Tree {
    fn node(&mut self, parent: u32, ty: &str, props: &str) -> u32 {
        self.next = self.next.saturating_add(1);
        let id = self.next;
        self.ops.push(format!("[\"create\",{id},\"{ty}\",{{{props}}}]"));
        if parent != 0 {
            self.ops.push(format!("[\"insert\",{parent},{id},0]"));
        }
        id
    }

    fn text(&mut self, parent: u32, text: &str, props: &str) -> u32 {
        let id = self.node(parent, "Text", props);
        self.ops.push(format!("[\"text\",{id},{}]", js(text)));
        id
    }

    fn act(&mut self, id: u32, a: Action) {
        self.built.actions.insert(id, a);
    }
}

/// The help shown while a row has the focus: its help, then the line about its value, then why it is locked.
#[must_use]
pub fn help_of(d: &Decl, s: &State) -> String {
    [d.help.as_str(), s.hint.as_str(), s.locked.as_str()]
        .iter()
        .filter(|t| !t.is_empty())
        .copied()
        .collect::<Vec<_>>()
        .join("\n\n")
}

/// The values of a row from `lo` to `hi` in its steps, at most `most` (`None` past that).
#[must_use]
pub fn values(d: &Decl, most: usize) -> Option<Vec<i32>> {
    let step = d.step.max(1);
    let mut out = Vec::new();
    let mut v = d.lo;
    while v <= d.hi {
        if out.len() == most {
            return None;
        }
        out.push(v);
        match v.checked_add(step) {
            Some(next) => v = next,
            None => break, // (the top of i32: no value past it)
        }
    }
    Some(out)
}

/// A slider's unit when its texts are its numbers and that unit (`"50%"`), checked at its ends and its value now;
/// `None` when they are texts of their own (`"Native"`, `"Auto"`).
#[must_use]
pub fn unit_of(d: &Decl, now: i32, src: &dyn Source) -> Option<String> {
    let mut unit = None;
    for v in [d.lo, d.hi, now] {
        let t = src.text(&d.key, v);
        let n = v.to_string();
        let rest = t.strip_prefix(&n)?.to_owned();
        if rest.starts_with(|c: char| c.is_ascii_digit()) || unit.as_ref().is_some_and(|u| *u != rest) {
            return None;
        }
        unit = Some(rest);
    }
    unit
}

fn input_props(d: &Decl, s: &State, help: &str) -> String {
    let mut p = format!("\"label\":{},\"focusKey\":{}", js(&d.label), js(&d.key));
    if !help.is_empty() {
        let _ = write!(p, ",\"help\":{}", js(help));
    }
    if s.fixed || !s.locked.is_empty() {
        p.push_str(",\"disabled\":true");
    }
    p
}

fn row(t: &mut Tree, parent: u32, d: &Decl, s: &State, src: &dyn Source) {
    let help = help_of(d, s);
    let base = input_props(d, s, &help);
    match d.kind {
        Some(Kind::Toggle) => {
            let id = t.node(parent, "Toggle", &format!("{base},\"value\":{},\"onChange\":true", s.value != 0));
            t.act(
                id,
                if d.confirm.is_empty() {
                    Action::Toggle(d.key.clone())
                } else {
                    Action::ToggleAsks(asking(d, Then::Set(1)))
                },
            );
        }
        Some(Kind::Choice) if !d.verb.is_empty() => {
            // (a choice a press acts on: the button beside it)
            let line = t.node(parent, "Row", "");
            choice(t, line, d, s, &base, src);
            let id =
                t.node(line, "Button", &format!("\"focusKey\":{},\"onPress\":true", js(&format!("{}:press", d.key))));
            t.text(id, &d.verb, "");
            t.act(id, press(d));
        }
        Some(Kind::Choice) => choice(t, parent, d, s, &base, src),
        Some(Kind::Slider) => match unit_of(d, s.value, src) {
            Some(unit) => {
                let unit = if unit.is_empty() { String::new() } else { format!(",\"unit\":{}", js(&unit)) };
                let id = t.node(
                    parent,
                    "Slider",
                    &format!(
                        "{base},\"value\":{},\"min\":{},\"max\":{},\"step\":{}{unit},\"onChange\":true",
                        s.value,
                        d.lo,
                        d.hi,
                        d.step.max(1)
                    ),
                );
                t.act(id, Action::Slider(d.key.clone()));
            }
            None => choice(t, parent, d, s, &base, src),
        },
        Some(Kind::Button | Kind::Link) => {
            let mut p = format!("\"focusKey\":{},\"onPress\":true", js(&d.key));
            if !help.is_empty() {
                let _ = write!(p, ",\"help\":{}", js(&help));
            }
            if !s.locked.is_empty() {
                p.push_str(",\"disabled\":true");
            }
            let id = t.node(parent, "Button", &p);
            let label = if d.kind == Some(Kind::Link) { format!("{} >", d.label) } else { d.label.clone() };
            t.text(id, &label, "");
            // (a button with a value's text: Switch age's Link's age now)
            if d.kind == Some(Kind::Button) && !s.text.is_empty() {
                t.text(id, &s.text, "\"color\":\"muted\"");
            }
            t.act(
                id,
                if d.kind == Some(Kind::Link) { Action::Open(d.opens.clone(), d.label.clone()) } else { press(d) },
            );
        }
        Some(Kind::Text) => {
            let id = t.node(parent, "TextInput", &format!("{base},\"value\":{},\"onSubmit\":true", js(&s.text)));
            t.act(id, Action::Text(d.key.clone()));
        }
        Some(Kind::Line) => {
            t.text(parent, &d.label, "");
        }
        Some(Kind::Binding) => binding(t, parent, d, s, src),
        Some(Kind::Tab | Kind::Page | Kind::Heading | Kind::Question) | None => return,
    }
    t.built.drawn.push(d.key.clone());
}

/// A row's question, its yes doing `then`.
fn asking(d: &Decl, then: Then) -> Asking {
    Asking {
        key: d.key.clone(),
        title: d.label.clone(),
        question: d.confirm.clone(),
        yes: if d.verb.is_empty() { d.label.clone() } else { d.verb.clone() },
        yes_default: false,
        then,
    }
}

/// A press of the row: asked first when it has a question.
fn press(d: &Decl) -> Action {
    if d.confirm.is_empty() { Action::Press(d.key.clone()) } else { Action::Ask(asking(d, Then::Press)) }
}

/// A control's inputs on a line: its name, its gamepad's two as choices of the renderer's inputs (`lo ..= hi`, `-1`
/// none), its two keys as `Keybind`s, its toggle, and Reset (its defaults back, asked first), off while they are.
fn binding(t: &mut Tree, parent: u32, d: &Decl, s: &State, src: &dyn Source) {
    let b = Binding::parse(&s.text);
    let line = t.node(parent, "Row", "");
    t.text(line, &d.label, "");
    let disabled = if s.fixed || !s.locked.is_empty() { ",\"disabled\":true" } else { "" };
    if let Some(pad) = &b.pad {
        let codes: Vec<i32> = (d.lo..=d.hi).take(CHOICES).collect();
        for (slot, now) in bind::PAD.iter().zip(pad) {
            let names: Vec<String> =
                codes.iter().map(|&c| src.text(&d.key, bind::value(*slot, u16::try_from(c).ok()))).collect();
            let index = names.iter().position(|n| n == now).unwrap_or(0);
            let options = names.iter().map(|o| js(o)).collect::<Vec<_>>().join(",");
            let id = t.node(
                line,
                "Choice",
                &format!(
                    "\"label\":{},\"focusKey\":{},\"options\":[{options}],\"value\":{index}{disabled},\"onChange\":true",
                    js(&d.label),
                    js(&format!("{}:pad{slot}", d.key))
                ),
            );
            t.act(id, Action::Bind(d.key.clone(), *slot, codes.clone()));
        }
    }
    for (slot, now) in bind::KEY.iter().zip(&b.keys) {
        let id = t.node(
            line,
            "Keybind",
            &format!(
                "\"label\":{},\"focusKey\":{},\"value\":{}{disabled},\"onChange\":true",
                js(&d.label),
                js(&format!("{}:key{slot}", d.key)),
                js(now)
            ),
        );
        t.act(id, Action::BindKey(d.key.clone(), *slot));
    }
    if let Some(toggle) = &b.toggle {
        let on = src.text(&d.key, bind::value(bind::TOGGLE, Some(1)));
        let id = t.node(
            line,
            "Toggle",
            &format!(
                "\"label\":{},\"focusKey\":{},\"value\":{}{disabled},\"onChange\":true",
                js(&d.label),
                js(&format!("{}:toggle", d.key)),
                *toggle == on
            ),
        );
        t.act(id, Action::BindToggle(d.key.clone()));
    }
    let default = if s.value != 0 { ",\"disabled\":true" } else { "" };
    let id =
        t.node(line, "Button", &format!("\"focusKey\":{},\"onPress\":true{default}", js(&format!("{}:reset", d.key))));
    t.text(id, if d.verb.is_empty() { "Reset" } else { &d.verb }, "");
    t.act(id, press(d));
}

fn choice(t: &mut Tree, parent: u32, d: &Decl, s: &State, base: &str, src: &dyn Source) {
    let Some(vals) = values(d, CHOICES) else {
        // (more values than a Choice holds: a plain slider)
        let id = t.node(
            parent,
            "Slider",
            &format!(
                "{base},\"value\":{},\"min\":{},\"max\":{},\"step\":{},\"onChange\":true",
                s.value,
                d.lo,
                d.hi,
                d.step.max(1)
            ),
        );
        t.act(id, Action::Slider(d.key.clone()));
        return;
    };
    let texts: Vec<String> = vals
        .iter()
        .enumerate()
        .map(|(i, &v)| d.choices.get(i).cloned().unwrap_or_else(|| src.text(&d.key, v)))
        .collect();
    let options = texts.iter().map(|o| js(o)).collect::<Vec<_>>().join(",");
    let index = vals.iter().position(|&v| v == s.value).unwrap_or(0);
    let id = t.node(parent, "Choice", &format!("{base},\"options\":[{options}],\"value\":{index},\"onChange\":true"));
    t.act(id, Action::Choice(d.key.clone(), vals));
}

/// A page's rows (its headings made sections), each shown one; a section with no row shown is left out.
fn page_rows(t: &mut Tree, parent: u32, decls: &[Decl], page: &str, src: &dyn Source) {
    let mut section = parent;
    let mut pending: Option<&Decl> = None;
    for d in decls.iter().filter(|d| d.page == page) {
        if d.kind == Some(Kind::Heading) {
            pending = Some(d);
            section = parent;
            continue;
        }
        let Some(s) = row_state(d, src) else { continue };
        if !s.shown {
            continue;
        }
        if let Some(h) = pending.take() {
            section = t.node(parent, "Section", &format!("\"title\":{}", js(&h.label)));
            t.built.drawn.push(h.key.clone());
        }
        row(t, section, d, &s, src);
    }
}

/// A row's state: the renderer's for a row it answers, and shown for one it has no state for (a button, a link).
fn row_state(d: &Decl, src: &dyn Source) -> Option<State> {
    match src.state(&d.key) {
        Some(s) => Some(s),
        None if matches!(d.kind, Some(Kind::Button | Kind::Link | Kind::Line)) => {
            Some(State { shown: true, ..State::default() })
        }
        None => None,
    }
}

/// The tree for `view`: the tab strip with the tab shown filled in, or the page a link opened under a Back button.
#[must_use]
pub fn build(decls: &[Decl], view: &View, src: &dyn Source) -> Built {
    let mut t = Tree { ops: vec!["[\"reset\"]".to_owned()], next: 0, built: Built::default() };
    let root = t.node(0, "SettingsPage", "");
    if let Some(ask) = &view.asking {
        // (a row's question: the dialog in the page's stead, its yes and Cancel)
        let sec = t.node(root, "Section", &format!("\"title\":{}", js(&ask.title)));
        t.text(sec, &ask.question, "");
        let line = t.node(sec, "Row", "");
        let (yes_focus, no_focus) =
            if ask.yes_default { (",\"autoFocus\":true", "") } else { ("", ",\"autoFocus\":true") };
        let yes = t.node(line, "Button", &format!("\"focusKey\":\"@yes\",\"onPress\":true{yes_focus}"));
        t.text(yes, &ask.yes, if ask.yes_default { "" } else { "\"color\":\"danger\"" });
        t.act(yes, Action::Yes);
        let no = t.node(line, "Button", &format!("\"focusKey\":\"@no\",\"onPress\":true{no_focus}"));
        t.text(no, "Cancel", "");
        t.act(no, Action::No);
    } else if let Some((page, label)) = &view.page {
        let col = t.node(root, "Column", "");
        let back = t.node(col, "Button", "\"focusKey\":\"@back\",\"onPress\":true,\"autoFocus\":true");
        t.text(back, &format!("< {label}"), "");
        t.act(back, Action::Back);
        let title =
            decls.iter().find(|d| d.kind == Some(Kind::Page) && d.key == *page).map_or(label.as_str(), |d| &d.label);
        let sec = t.node(col, "Section", &format!("\"title\":{}", js(title)));
        page_rows(&mut t, sec, decls, page, src);
    } else {
        let tabs: Vec<&Decl> = decls.iter().filter(|d| d.kind == Some(Kind::Tab)).collect();
        let shown = view.tab.min(tabs.len().saturating_sub(1));
        let strip = t.node(root, "Tabs", &format!("\"selected\":{shown},\"onChange\":true"));
        t.act(strip, Action::Tabs);
        for (i, tab) in tabs.iter().enumerate() {
            let id = t.node(strip, "Tab", &format!("\"title\":{}", js(&tab.label)));
            if i == shown && tab.key == MODS_TAB {
                // (the Mods tab's body: the Mods tab mod's tree, in this slot)
                let body = t.node(id, "Column", "");
                t.ops.push(format!("[\"slot\",{body},{}]", js(MODS_SLOT)));
            } else if i == shown {
                page_rows(&mut t, id, decls, &tab.key, src);
            }
        }
    }
    t.ops.push(format!("[\"mount\",{root},\"settings\"]"));
    t.built.ops = format!("[{}]", t.ops.join(","));
    t.built
}

/// The tabs' ids, in order.
#[must_use]
pub fn tab_ids(decls: &[Decl]) -> Vec<&str> {
    decls.iter().filter(|d| d.kind == Some(Kind::Tab)).map(|d| d.key.as_str()).collect()
}
