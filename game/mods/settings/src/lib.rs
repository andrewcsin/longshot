//! Settings, a system mod: the Insert menu's settings, as the renderer declares them, drawn with the mods' UI
//! (`docs/dev/reference/settings-declarations.md`).
//!
//! The renderer publishes every row of its menu as a declaration (`host_sys::renderer_settings`: its key, kind, label,
//! help, range, choices, page and section, in the menu's order) and keeps each row's effect. This mod reads them when
//! their generation moves on, reads the rows of the page shown while the Insert menu is open, and draws them as one
//! tree of the generic elements ([`view::build`]): the tab strip, a section a heading, and a `Toggle`, `Choice`,
//! `Slider`, `Button`, `TextInput` or `Text` a row (a binding a line of `Choice`s, `Keybind`s, a `Toggle` and a
//! Reset), each input's `focusKey` its row's key. A row with a question (`confirm`) asks it in a dialog first. The
//! player's changes go back to the renderer by key ([`Settings::apply`]): a value set as the menu's arrows set it, a
//! press, a text.
//!
//! **Where it is drawn.** As its own settings page (the `settings` surface: its page in the Mods tab), beside the
//! Insert menu that still draws the same rows itself, so the two can be compared in the game; the menu hosting this
//! tree as its body is the next step (the page above).

pub mod view;

use std::sync::LazyLock;

use api::manifest::native;

use api::mods::{Manifest, Mod, ModCx, ModError};
use api::services::ui::UiEvent;
use api::services::ui::snapshot::{event, value};
use host_sys::renderer_settings::{self as rs, Decl, State, bind};

use view::{Action, Asking, Built, Source, Then, View};

/// The mod's id.
pub const ID: &str = "system/settings";

/// The renderer's option that says the Insert menu is open (`MkwVkRenderer.option` 1).
const MENU_OPEN: i32 = 1;

/// The mod's manifest: its `mod.json`, read once.
static MANIFEST: LazyLock<Manifest> = LazyLock::new(|| {
    native::parse(include_str!("../mod.json"))
        .expect("game/mods/settings/mod.json is a built-in mod's manifest")
        .manifest
});

/// The mod's manifest.
#[must_use]
pub fn manifest() -> Manifest {
    MANIFEST.clone()
}

/// The renderer, as the tree is built from it.
struct Renderer;

impl Source for Renderer {
    fn state(&self, key: &str) -> Option<State> {
        rs::state(key)
    }

    fn text(&self, key: &str, value: i32) -> String {
        rs::text(key, value)
    }
}

/// The Settings mod.
pub struct Settings {
    manifest: Manifest,
    generation: u64,
    decls: Vec<Decl>,
    view: View,
    built: Built,
    /// The tree could not be drawn (said once).
    told: bool,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(Settings::new())
}

impl Default for Settings {
    fn default() -> Self {
        Self::new()
    }
}

impl Settings {
    /// Nothing read yet.
    #[must_use]
    pub fn new() -> Self {
        Self {
            manifest: manifest(),
            generation: 0,
            decls: Vec::new(),
            view: View::default(),
            built: Built::default(),
            told: false,
        }
    }

    /// The declarations read again when their generation moved on: whether they changed.
    pub fn refresh(&mut self) -> bool {
        let g = rs::generation();
        if g == self.generation && !self.decls.is_empty() {
            return false;
        }
        let (g, decls) = rs::list();
        self.generation = g;
        self.decls = decls;
        true
    }

    /// The tree for what is shown now; `Some(batch)` when it differs from the last one drawn.
    pub fn redraw(&mut self, src: &dyn Source) -> Option<String> {
        let b = view::build(&self.decls, &self.view, src);
        if b.ops == self.built.ops {
            return None;
        }
        self.built = b;
        Some(self.built.ops.clone())
    }

    /// The tree drawn last.
    #[must_use]
    pub fn built(&self) -> &Built {
        &self.built
    }

    /// The declarations read last.
    #[must_use]
    pub fn decls(&self) -> &[Decl] {
        &self.decls
    }

    /// What is shown.
    #[must_use]
    pub fn view(&self) -> &View {
        &self.view
    }

    /// A binding's input set, asked first when another control uses it ("F7 is used by Jump."): Swap, the default,
    /// gives that control this slot's old input; Cancel changes nothing. An input is never taken silently.
    fn bind(&mut self, key: &str, value: i32) {
        let question = rs::text(key, value | bind::ASK);
        if question.is_empty() {
            rs::set(key, value);
            return;
        }
        let title = self.decls.iter().find(|d| d.key == key).map(|d| d.label.clone()).unwrap_or_default();
        let then = Then::Set(value | bind::SWAP);
        let yes = "Swap".to_owned();
        self.view.asking = Some(Asking { key: key.to_owned(), title, question, yes, yes_default: true, then });
    }

    /// One of the player's events on the tree drawn last, made: a value set, a press, a text, a page opened, a
    /// question asked or answered.
    pub fn apply(&mut self, e: &UiEvent) {
        let Some(a) = self.built.actions.get(&e.node).cloned() else { return };
        let number = || (e.value_kind == value::NUMBER || e.value_kind == value::BOOL).then_some(e.a);
        match (a, e.kind) {
            (Action::Toggle(key), event::CHANGE) => {
                if let Some(v) = number() {
                    rs::set(&key, i32::from(v != 0.0));
                }
            }
            (Action::ToggleAsks(ask), event::CHANGE) => match number() {
                Some(v) if v != 0.0 => self.view.asking = Some(ask),
                Some(_) => {
                    rs::set(&ask.key, 0);
                }
                None => {}
            },
            (Action::Choice(key, vals), event::CHANGE) => {
                if let Some(v) = number().and_then(index_of).and_then(|i| vals.get(i).copied()) {
                    rs::set(&key, v);
                }
            }
            (Action::Slider(key), event::CHANGE) => {
                if let Some(v) = number().and_then(int_of) {
                    rs::set(&key, v);
                }
            }
            (Action::Press(key), event::PRESS) => {
                rs::press(&key);
            }
            (Action::Ask(ask), event::PRESS) => self.view.asking = Some(ask),
            (Action::Yes, event::PRESS) => {
                if let Some(ask) = self.view.asking.take() {
                    match ask.then {
                        Then::Press => {
                            rs::press(&ask.key);
                        }
                        Then::Set(v) => {
                            rs::set(&ask.key, v);
                        }
                    }
                }
            }
            (Action::No, event::PRESS) => self.view.asking = None,
            (Action::Bind(key, slot, codes), event::CHANGE) => {
                if let Some(&code) = number().and_then(index_of).and_then(|i| codes.get(i)) {
                    self.bind(&key, bind::value(slot, u16::try_from(code).ok()));
                }
            }
            (Action::BindKey(key, slot), event::CHANGE) => {
                // (a key's name as the Keybind gives it; an empty one clears the slot)
                let name = e.text.as_deref().unwrap_or_default();
                let code = host_sys::input::key_vk(name).and_then(|vk| u16::try_from(vk).ok());
                if code.is_some() || name.is_empty() {
                    self.bind(&key, bind::value(slot, code));
                }
            }
            (Action::BindToggle(key), event::CHANGE) => {
                if let Some(v) = number() {
                    rs::set(&key, bind::value(bind::TOGGLE, Some(u16::from(v != 0.0))));
                }
            }
            (Action::Text(key), event::SUBMIT) => {
                if let Some(t) = e.text.as_deref() {
                    rs::put_text(&key, t);
                }
            }
            (Action::Open(page, label), event::PRESS) => self.view.page = Some((page, label)),
            (Action::Back, event::PRESS) => self.view.page = None,
            (Action::Tabs, event::CHANGE) => {
                if let Some(i) = number().and_then(index_of) {
                    self.view.tab = i;
                    self.view.page = None;
                }
            }
            _ => {}
        }
    }

    fn commit(&mut self, cx: &mut ModCx<'_>, ops: &str) {
        if let Err(e) = cx.api.ui_commit(ops)
            && !self.told
        {
            self.told = true;
            cx.api.log(api::services::LogLevel::Warn, &format!("the settings could not be drawn: {}", e.message));
        }
    }
}

/// An index from an event's number (`None` for one that is not a whole number at or above 0).
fn index_of(v: f64) -> Option<usize> {
    (v.is_finite() && v >= 0.0 && v.fract() == 0.0 && v <= 1e6).then(|| {
        #[allow(clippy::cast_possible_truncation, clippy::cast_sign_loss)]
        let i = v as usize;
        i
    })
}

/// A whole number from an event's number, within `i32`.
fn int_of(v: f64) -> Option<i32> {
    (v.is_finite() && v.abs() <= f64::from(i32::MAX)).then(|| {
        #[allow(clippy::cast_possible_truncation)]
        let i = v.round() as i32;
        i
    })
}

impl Mod for Settings {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.generation = 0;
        self.decls.clear();
        self.view = View::default();
        self.built = Built::default();
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        for e in cx.api.ui_take_events() {
            self.apply(&e);
        }
        // (the rows are read only while the menu is open: its settings page is drawn nowhere else)
        if host_sys::options::renderer(MENU_OPEN, 0) == 0 && !self.built.ops.is_empty() {
            return;
        }
        self.refresh();
        if self.decls.is_empty() {
            return;
        }
        if let Some(ops) = self.redraw(&Renderer) {
            self.commit(cx, &ops);
        }
    }
}

#[cfg(test)]
mod tests;

#[cfg(test)]
mod manifest_tests {
    use super::*;

    #[test]
    fn its_mod_json_parses_and_its_keys_are_the_codes() {
        let n = native::parse(include_str!("../mod.json")).unwrap();
        assert_eq!(n.rust, env!("CARGO_PKG_NAME"));
        assert_eq!(n.manifest.id, ID);
        let keys: [&str; 0] = [];
        assert_eq!(native::keys(&n.manifest), keys);
    }
}
