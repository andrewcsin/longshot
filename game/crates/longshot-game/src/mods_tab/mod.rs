//! The Mods tab on the mods' UI, a native system mod (`system/mods-tab`): the loader's rows drawn with the generic
//! elements ([`view::build`]) in the Settings mod's tree, its Mods tab's body (the slot [`view::SLOT`]), and the
//! player's changes made as the old drawing makes them (`gpu/vk/vk_menu.cpp` `mods_tick`): the loader's edits by id, the
//! reload of the map, a Safe start, Restart now.
//!
//! **Where it is drawn.** In the Settings mod's settings page, which the Insert menu hosts as its body while the Menu
//! row "Menu drawn by mods" is on (`gpu/vk/menu/mod_ui_menu.cpp`, `docs/dev/reference/settings-declarations.md`); with
//! it off the menu draws its own Mods tab, and this tree shows only in the Settings mod's own page. Both stay until the
//! old drawing goes.

pub mod view;

use std::borrow::Cow;
use std::time::{Duration, Instant};

use api::loader::{Edit, TabSnapshot};
use api::manifest::SettingType;
use api::mods::{Enabled, Manifest, Mod, ModCx, ModError};
use api::services::ui::UiEvent;
use api::services::ui::snapshot::{event, value};

use view::{Action, Built, Context, Effect, Extra, Page, View};

/// The mod's id.
pub const ID: &str = "system/mods-tab";

/// The renderer's option that says the Insert menu is open (`MkwVkRenderer.option` 1).
const MENU_OPEN: i32 = 1;
/// An Off asked once (the mod is needed by running mods) turns it off when asked again within this.
const OFF_ASKED: Duration = Duration::from_secs(5);

const PERMISSIONS: &[&str] = &["ui.settings"];

/// Its manifest: no setting of its own, a tree in the Settings mod's slot.
#[must_use]
pub fn manifest() -> Manifest {
    Manifest {
        id: Cow::Borrowed(ID),
        name: Cow::Borrowed("Mods tab"),
        version: Cow::Borrowed("1.0.0"),
        permissions: Cow::Borrowed(PERMISSIONS),
        sites: Cow::Borrowed(&[]),
        settings: Cow::Borrowed(&[]),
        enabled: Enabled::Always,
        required: false,
        legacy_switch: None,
    }
}

/// What the tab acts on: the game, or a test's stand-in.
pub trait Host: Send {
    /// The newest snapshot of the tab (read while the menu is open).
    fn snapshot(&self) -> std::sync::Arc<TabSnapshot>;
    /// What the tree is built from beside it.
    fn context(&self) -> Context;
    /// An effect made.
    fn effect(&self, e: Effect);
}

/// The game.
struct Game;

impl Host for Game {
    fn snapshot(&self) -> std::sync::Arc<TabSnapshot> {
        crate::mods_page::latest(true)
    }

    fn context(&self) -> Context {
        let snap = crate::mods_page::latest(false);
        Context { builder: host_sys::builder::has_channel(), safe_start: crate::mods_page::safe_start_of(&snap) }
    }

    fn effect(&self, e: Effect) {
        match e {
            Effect::Edit(e) => crate::mods_page::queue(e),
            Effect::ReloadMap => {
                if api::services::reload::RELOAD.now() {
                    host_sys::log::info("mods: the Mods tab reloads the map");
                }
            }
            // (the menu's Restart: everything saved, the window closed, the game started again)
            Effect::RestartNow => {
                host_sys::log::info("menu: restart now, from the Mods tab");
                host_sys::renderer_settings::press("restart");
            }
            Effect::Open(_) => {}
        }
    }
}

/// The Mods tab.
pub struct ModsTab {
    manifest: Manifest,
    view: View,
    built: Built,
    /// The last batch drawn with its ids from 0 ([`view::build`]): what a redraw is compared with.
    canon: String,
    /// The id range of the batch drawn last ([`view::NODE_BASES`]).
    base: u32,
    extras: Vec<Box<dyn Extra>>,
    off_asked_at: Option<Instant>,
    host: Box<dyn Host>,
    told: bool,
}

/// The mod, for the compile-time list of native system mods.
#[must_use]
pub fn ctor() -> Box<dyn Mod> {
    Box::new(ModsTab::new(Box::new(Game)))
}

impl ModsTab {
    /// The tab on `host`, its list shown.
    #[must_use]
    pub fn new(host: Box<dyn Host>) -> Self {
        Self {
            manifest: manifest(),
            view: View::default(),
            built: Built::default(),
            canon: String::new(),
            base: view::NODE_BASES[1],
            extras: Vec::new(),
            off_asked_at: None,
            host,
            told: false,
        }
    }

    /// A page added to the tab (the modtool's Get mods): a line on the list opens it.
    pub fn add_page(&mut self, page: Box<dyn Extra>) {
        self.extras.push(page);
    }

    /// What is shown.
    #[must_use]
    pub fn view(&self) -> &View {
        &self.view
    }

    /// The tree drawn last.
    #[must_use]
    pub fn built(&self) -> &Built {
        &self.built
    }

    /// The tree for what is shown now; `Some(batch)` when it differs from the last one drawn.
    pub fn redraw(&mut self) -> Option<String> {
        let snap = self.host.snapshot();
        if let Some(at) = self.off_asked_at
            && at.elapsed() > OFF_ASKED
        {
            self.view.off_asked = None;
            self.off_asked_at = None;
        }
        let extras: Vec<&dyn Extra> = self.extras.iter().map(AsRef::as_ref).collect();
        let canon = view::build(&snap, &self.view, self.host.context(), &extras).ops;
        if canon == self.canon {
            return None;
        }
        // (the other id range than the last batch's: its reset removes those, and an id is used again only after
        // the commit that removed it)
        self.base = if self.base == view::NODE_BASES[0] { view::NODE_BASES[1] } else { view::NODE_BASES[0] };
        self.canon = canon;
        self.built = view::build_from(&snap, &self.view, self.host.context(), &extras, self.base);
        Some(self.built.ops.clone())
    }

    /// Back up a page: false on the list (the menu closes).
    pub fn back(&mut self) -> bool {
        if self.view.grab.take().is_some() {
            return true;
        }
        let Some((to, focus)) = view::up(&self.view.page) else { return false };
        self.view.page = to;
        self.view.focus = Some(focus);
        true
    }

    /// The id range of the tree drawn last: an extra page's node `n` is `node_base() + n` there.
    #[must_use]
    pub fn node_base(&self) -> u32 {
        self.base
    }

    /// One of the player's events on the tree drawn last, made.
    pub fn apply(&mut self, e: &UiEvent) {
        let own = e.node.checked_sub(self.base);
        if let Some(node) = own.filter(|&n| n >= view::EXTRA_FIRST_ID) {
            let n = (e.value_kind == value::NUMBER || e.value_kind == value::BOOL).then_some(e.a);
            let effects: Vec<Effect> = match &self.view.page {
                Page::Extra(id) => self
                    .extras
                    .iter_mut()
                    .find(|x| x.id() == id)
                    .map(|x| x.event(node, e.kind, n, e.text.as_deref()))
                    .unwrap_or_default(),
                _ => Vec::new(),
            };
            for f in effects {
                self.effect(f);
            }
            return;
        }
        let Some(a) = self.built.actions.get(&e.node).cloned() else { return };
        let number = (e.value_kind == value::NUMBER || e.value_kind == value::BOOL).then_some(e.a);
        let snap = self.host.snapshot();
        let row = |id: &str| snap.rows.iter().find(|r| r.id == id);
        match (a, e.kind) {
            (Action::Open(p), event::PRESS) => self.effect(Effect::Open(p)),
            (Action::Back, event::PRESS) => {
                self.back();
            }
            (Action::Switch(id), event::CHANGE) => {
                let Some(r) = row(&id) else { return };
                let on = number.is_some_and(|v| v != 0.0);
                if on && !r.enabled {
                    self.edit(Edit::Switch { id, on: true });
                } else if !on && r.enabled && !r.required {
                    // (Off for a mod that running mods need: asked once, its help names them; Off again turns it off)
                    let asked = self.view.off_asked.as_deref() == Some(id.as_str());
                    if !r.dependents.is_empty() && r.live && !asked {
                        self.view.off_asked = Some(id);
                        self.off_asked_at = Some(Instant::now());
                    } else {
                        self.view.off_asked = None;
                        self.edit(Edit::Switch { id, on: false });
                    }
                }
            }
            (Action::Accept(id), event::PRESS) => self.edit(Edit::Accept { id }),
            (Action::Restart(id), event::PRESS) => self.edit(Edit::Restart { id }),
            (Action::Grab(id), event::PRESS) => {
                self.view.focus = Some(format!("{id}:put"));
                self.view.grab = Some(id);
                self.view.page = Page::List;
            }
            (Action::Move(up), event::PRESS) => {
                if let Some(id) = self.view.grab.clone() {
                    self.edit(Edit::Move { id, up });
                }
            }
            (Action::PutDown, event::PRESS) => {
                self.view.focus = self.view.grab.take();
            }
            (Action::Permission(id, name), event::CHANGE) => {
                self.edit(Edit::Permission { id, name, on: number.is_some_and(|v| v != 0.0) });
            }
            (Action::Setting(id, key, kind), event::CHANGE | event::SUBMIT) => {
                if let Some(json) = setting_json(&kind, number, e.text.as_deref()) {
                    self.edit(Edit::Setting { id, key, json: Some(json) });
                }
            }
            (Action::Command(id, command), event::PRESS) => {
                self.edit(Edit::Command { id, command, args: "null".to_owned() });
            }
            (Action::Hud(id, key), event::CHANGE) => {
                let place = number.and_then(index_of).and_then(view::hud_place);
                if let Some(place) = place {
                    self.edit(Edit::Hud { id, key, place });
                }
            }
            (Action::ReloadMap, event::PRESS) => self.effect(Effect::ReloadMap),
            (Action::RestartNow, event::PRESS) => self.effect(Effect::RestartNow),
            _ => {}
        }
    }

    fn edit(&self, e: Edit) {
        self.host.effect(Effect::Edit(e));
    }

    fn effect(&mut self, e: Effect) {
        match e {
            Effect::Open(p) => {
                self.view.page = p;
                self.view.focus = None;
            }
            e => self.host.effect(e),
        }
    }
}

/// A setting's new value as JSON from an input's event: a toggle's bool, a choice's index, a slider's number, a typed
/// number or text (a color's `#rrggbb`), a keybind's key with no button; `None` when the event is not one.
#[must_use]
pub fn setting_json(kind: &SettingType, number: Option<f64>, text: Option<&str>) -> Option<String> {
    match kind {
        SettingType::Toggle => number.map(|v| (v != 0.0).to_string()),
        SettingType::Choice { .. } => number.and_then(index_of).map(|i| i.to_string()),
        SettingType::Slider { .. } => number.filter(|v| v.is_finite()).map(|v| serde_json::json!(v).to_string()),
        SettingType::Number { .. } => {
            text?.trim().parse::<f64>().ok().filter(|v| v.is_finite()).map(|v| serde_json::json!(v).to_string())
        }
        SettingType::Text { .. } | SettingType::Color => text.map(api::json::string),
        SettingType::Keybind => {
            let key = text?;
            Some(if key.is_empty() {
                "{\"key\":null,\"pad\":null}".to_owned()
            } else {
                format!("{{\"key\":{},\"pad\":null}}", api::json::string(key))
            })
        }
        SettingType::Button => None,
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

impl Mod for ModsTab {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }

    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        self.view = View::default();
        self.built = Built::default();
        self.canon.clear();
        Ok(())
    }

    fn frame(&mut self, cx: &mut ModCx<'_>) {
        for e in cx.api.ui_take_events() {
            self.apply(&e);
        }
        // (built again only while the menu is open: the tab is drawn nowhere else)
        if host_sys::options::renderer(MENU_OPEN, 0) == 0 && !self.built.ops.is_empty() {
            return;
        }
        if let Some(ops) = self.redraw()
            && let Err(e) = cx.api.ui_commit(&ops)
            && !self.told
        {
            self.told = true;
            cx.api.log(api::services::LogLevel::Warn, &format!("the Mods tab could not be drawn: {}", e.message));
        }
    }
}

#[cfg(test)]
mod tests;
