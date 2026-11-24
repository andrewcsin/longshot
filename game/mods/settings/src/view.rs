//! The settings drawn: the renderer's declarations and their rows' states made one tree of the mods' UI elements (a
//! batch of `longshot/ui` ops), and what each input node does when the player uses it.
//!
//! Pure: what the renderer says comes in through [`Source`], so a test gives its own.

use std::collections::BTreeMap;
use std::fmt::Write as _;

use api::json::string as js;
use host_sys::renderer_settings::{Decl, Kind, State, flag};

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
    /// A button that asks for a second press, pressed once.
    pub armed: Option<String>,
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
    /// A button's press.
    Press(String),
    /// A button that asks again: its first press arms it, the second presses.
    Confirm(String),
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

fn row(t: &mut Tree, parent: u32, d: &Decl, s: &State, view: &View, src: &dyn Source) {
    let help = help_of(d, s);
    let base = input_props(d, s, &help);
    match d.kind {
        Some(Kind::Toggle) => {
            let id = t.node(parent, "Toggle", &format!("{base},\"value\":{},\"onChange\":true", s.value != 0));
            t.act(id, Action::Toggle(d.key.clone()));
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
            let armed = view.armed.as_deref() == Some(d.key.as_str());
            let colour = if armed { "\"color\":\"danger\"" } else { "" };
            let label = if d.kind == Some(Kind::Link) { format!("{} >", d.label) } else { d.label.clone() };
            t.text(id, &label, colour);
            t.act(
                id,
                if d.kind == Some(Kind::Link) {
                    Action::Open(d.opens.clone(), d.label.clone())
                } else if d.has(flag::CONFIRM) {
                    Action::Confirm(d.key.clone())
                } else {
                    Action::Press(d.key.clone())
                },
            );
        }
        Some(Kind::Text) => {
            let id = t.node(parent, "TextInput", &format!("{base},\"value\":{},\"onSubmit\":true", js(&s.text)));
            t.act(id, Action::Text(d.key.clone()));
        }
        Some(Kind::Line) => {
            t.text(parent, &d.label, "");
        }
        // (a custom row's drawing is still the Insert menu's own: its label, muted, stands for it)
        Some(Kind::Custom) => {
            t.text(parent, &d.label, "\"color\":\"muted\"");
        }
        Some(Kind::Tab | Kind::Page | Kind::Heading) | None => return,
    }
    t.built.drawn.push(d.key.clone());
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
fn page_rows(t: &mut Tree, parent: u32, decls: &[Decl], page: &str, view: &View, src: &dyn Source) {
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
        row(t, section, d, &s, view, src);
    }
}

/// A row's state: the renderer's for a row it answers, and shown for one it has no state for (a button, a link).
fn row_state(d: &Decl, src: &dyn Source) -> Option<State> {
    match src.state(&d.key) {
        Some(s) => Some(s),
        None if matches!(d.kind, Some(Kind::Button | Kind::Link | Kind::Line | Kind::Custom)) => {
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
    if let Some((page, label)) = &view.page {
        let col = t.node(root, "Column", "");
        let back = t.node(col, "Button", "\"focusKey\":\"@back\",\"onPress\":true,\"autoFocus\":true");
        t.text(back, &format!("< {label}"), "");
        t.act(back, Action::Back);
        let title =
            decls.iter().find(|d| d.kind == Some(Kind::Page) && d.key == *page).map_or(label.as_str(), |d| &d.label);
        let sec = t.node(col, "Section", &format!("\"title\":{}", js(title)));
        page_rows(&mut t, sec, decls, page, view, src);
    } else {
        let tabs: Vec<&Decl> = decls.iter().filter(|d| d.kind == Some(Kind::Tab)).collect();
        let shown = view.tab.min(tabs.len().saturating_sub(1));
        let strip = t.node(root, "Tabs", &format!("\"selected\":{shown},\"onChange\":true"));
        t.act(strip, Action::Tabs);
        for (i, tab) in tabs.iter().enumerate() {
            let id = t.node(strip, "Tab", &format!("\"title\":{}", js(&tab.label)));
            if i == shown {
                page_rows(&mut t, id, decls, &tab.key, view, src);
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
