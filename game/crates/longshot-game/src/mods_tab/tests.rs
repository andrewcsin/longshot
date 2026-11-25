//! Game-free: the Mods tab's tree from a snapshot, its old texts, and the player's events made into the loader's edits
//! and the tab's own actions.

use std::sync::{Arc, Mutex};

use api::loader::tab::Page as ModPage;
use api::loader::{Edit, PageStatus, TabRow, TabSnapshot};
use api::manifest::{SettingScope, SettingSpec, SettingType};
use api::perms::PermissionRow;
use api::services::reload::Offer;
use api::services::ui::UiEvent;
use api::services::ui::snapshot::{event, value};
use api::settings::SettingRow;

use super::view::{self, Action, Context, Effect, Extra, Page, Tree};
use super::{Host, ModsTab};

#[derive(Clone, Default)]
struct Fake {
    snap: Arc<Mutex<Arc<TabSnapshot>>>,
    cx: Arc<Mutex<Context>>,
    got: Arc<Mutex<Vec<Effect>>>,
}

impl Host for Fake {
    fn snapshot(&self) -> Arc<TabSnapshot> {
        Arc::clone(&self.snap.lock().unwrap())
    }
    fn context(&self) -> Context {
        *self.cx.lock().unwrap()
    }
    fn effect(&self, e: Effect) {
        self.got.lock().unwrap().push(e);
    }
}

fn row(id: &str, name: &str) -> TabRow {
    TabRow {
        id: id.into(),
        detail: "What it is.".into(),
        note: String::new(),
        enabled: true,
        live: true,
        system: false,
        required: false,
        asks: false,
        warning: String::new(),
        build: false,
        dependents: Vec::new(),
        page: Some(ModPage {
            id: id.into(),
            name: name.into(),
            version: "1.0.0".into(),
            author: "Mooki".into(),
            state: "Running.".into(),
            status: PageStatus::Running,
            live: true,
            can_restart: false,
            settings: Vec::new(),
            debug_key: None,
            permissions: Vec::new(),
            changes: String::new(),
        }),
        modules: String::new(),
        cheats_folder: String::new(),
    }
}

fn snapshot(n: usize) -> TabSnapshot {
    TabSnapshot {
        rows: (0..n).map(|i| row(&format!("a/m{i}"), &format!("Mod {i}"))).collect(),
        ..TabSnapshot::default()
    }
}

fn tab(snap: TabSnapshot) -> (ModsTab, Fake) {
    let f = Fake::default();
    *f.snap.lock().unwrap() = Arc::new(snap);
    let mut t = ModsTab::new(Box::new(f.clone()));
    t.redraw();
    (t, f)
}

/// The node of the action `a` in the tree drawn last.
fn node_of(t: &ModsTab, a: &Action) -> u32 {
    *t.built().actions.iter().find(|(_, x)| *x == a).unwrap_or_else(|| panic!("no {a:?} in {:?}", t.built().actions)).0
}

fn press(t: &mut ModsTab, a: &Action) {
    let node = node_of(t, a);
    t.apply(&UiEvent { mod_serial: 1, node, kind: event::PRESS, value_kind: 0, a: 0.0, b: 0.0, text: None });
    t.redraw();
}

fn change(t: &mut ModsTab, a: &Action, v: f64) {
    let node = node_of(t, a);
    t.apply(&UiEvent { mod_serial: 1, node, kind: event::CHANGE, value_kind: value::NUMBER, a: v, b: 0.0, text: None });
    t.redraw();
}

#[test]
fn the_list_has_the_tabs_lines_with_todays_texts() {
    let mut s = snapshot(2);
    s.reload = Offer { paths: 2, busy: false, why: String::new() };
    s.changed = 3;
    s.rebuild = vec!["a/m0".into()];
    let (mut t, f) = tab(s);
    let ops = t.built().ops.clone();
    for text in [
        "Reload the map to see the change",
        "2 changed files were loaded by the map you are in",
        "Restart now",
        "To apply",
        "1 mod has code that waits for a build, and only Longshot Builder can build it",
        "Safe start",
        "the launcher's Safe start, or Longshot.exe play --safe-start",
        "Mod 0 >",
        "Mod 1 >",
    ] {
        assert!(ops.contains(text), "{text:?} not in {ops}");
    }
    // (mounted in the Settings mod's Mods tab)
    assert!(ops.ends_with(r#"["mount",1,"slot",{"mod":"system/settings","name":"mods"}]]"#), "{ops}");
    // (with the builder's channel: it builds first)
    *f.cx.lock().unwrap() = Context { builder: true, safe_start: 0 };
    t.redraw();
    assert!(t.built().ops.contains("Build, then start"));
}

#[test]
fn the_tabs_own_lines_act_and_safe_start_is_the_builders() {
    let mut s = snapshot(1);
    s.reload = Offer { paths: 1, busy: false, why: String::new() };
    s.changed = 1;
    let (mut t, f) = tab(s);
    press(&mut t, &Action::ReloadMap);
    press(&mut t, &Action::RestartNow);
    assert_eq!(*f.got.lock().unwrap(), vec![Effect::ReloadMap, Effect::RestartNow]);
    assert!(t.built().ops.contains("Longshot.exe play --safe-start"));
    // (the builder's safe start, this start: said; nothing to press on any of them)
    *f.cx.lock().unwrap() = Context { builder: false, safe_start: 2 };
    t.redraw();
    assert!(t.built().ops.contains("Started without mods (safe start)"));
    *f.cx.lock().unwrap() = Context { builder: false, safe_start: 1 };
    t.redraw();
    assert!(t.built().ops.contains("Set for this game"));
}

#[test]
fn a_code_mod_the_confined_game_cannot_accept_has_no_accept() {
    let mut s = snapshot(1);
    s.rows[0].asks = true;
    s.rows[0].warning = format!("Mod 0 brings code of its own. {}", api::loader::ACCEPT_ELSEWHERE);
    let (mut t, _) = tab(s);
    press(&mut t, &Action::Open(Page::Mod("a/m0".into())));
    assert!(t.built().ops.contains("Accept this mod's code in the launcher"));
    assert!(!t.built().actions.values().any(|a| matches!(a, Action::Accept(_))));
}

#[test]
fn every_mod_is_a_line_the_keys_reach_and_back_returns_to_it() {
    // (thirty mods: more than the area shows. Each is a focusable line, in order, so the keys reach the twentieth and
    // the settings page keeps it in view (vk_modui.cpp, tests/test_modui_scroll.py); Back from its page focuses it again)
    let (mut t, _) = tab(snapshot(30));
    let mods: Vec<&String> = t.built().lines.iter().filter(|l| l.starts_with("a/m") && !l.ends_with(":on")).collect();
    assert_eq!(mods.len(), 30);
    assert_eq!(mods[20], "a/m20");
    press(&mut t, &Action::Open(Page::Mod("a/m20".into())));
    assert_eq!(t.view().page, Page::Mod("a/m20".into()));
    assert!(t.built().ops.contains(r#""focusKey":"@back","onPress":true,"autoFocus":true"#));
    press(&mut t, &Action::Back);
    assert_eq!(t.view().page, Page::List);
    assert!(t.built().ops.contains(r#""focusKey":"a/m20","autoFocus":true"#), "{}", t.built().ops);
    assert!(!t.back(), "Back on the list closes the menu");
}

#[test]
fn a_mods_page_has_its_switch_its_code_warning_and_its_changes_line() {
    let mut s = snapshot(1);
    let r = &mut s.rows[0];
    r.enabled = false;
    r.asks = true;
    r.warning = "Its code runs as the game, with no sandbox.".into();
    if let Some(p) = r.page.as_mut() {
        p.changes = "Turned off: 2 changes undone.".into();
        p.permissions = vec![PermissionRow {
            name: "net".into(),
            optional: true,
            told: "talks to the internet",
            risk: "high",
            granted: false,
            switchable: true,
        }];
        p.settings = vec![SettingRow {
            spec: SettingSpec {
                id: "speed".into(),
                label: "Speed".into(),
                help: None,
                kind: SettingType::Slider { min: 1.0, max: 5.0, step: 1.0, unit: Some("x".into()) },
                scope: SettingScope::Profile,
                restart: false,
                default: serde_json::Value::Null,
                legacy_option: None,
                place: None,
            },
            value: "3".into(),
            is_default: false,
            editable: true,
        }];
    }
    let (mut t, f) = tab(s);
    press(&mut t, &Action::Open(Page::Mod("a/m0".into())));
    let ops = t.built().ops.clone();
    for text in [
        "Off",
        "Its code runs as the game, with no sandbox.",
        "Accept",
        "Permissions >",
        "0 of 1 granted",
        "Changes",
        "Turned off: 2 changes undone.",
        "Version",
        "1.0.0, by Mooki",
        "Move in the list",
        "Accept turns it on.",
    ] {
        assert!(ops.contains(text), "{text:?} not in {ops}");
    }
    press(&mut t, &Action::Accept("a/m0".into()));
    let setting = Action::Setting(
        "a/m0".into(),
        "speed".into(),
        SettingType::Slider { min: 1.0, max: 5.0, step: 1.0, unit: Some("x".into()) },
    );
    change(&mut t, &setting, 4.0);
    press(&mut t, &Action::Open(Page::Permissions("a/m0".into())));
    assert!(t.built().ops.contains("talks to the internet"));
    change(&mut t, &Action::Permission("a/m0".into(), "net".into()), 1.0);
    assert_eq!(
        *f.got.lock().unwrap(),
        vec![
            Effect::Edit(Edit::Accept { id: "a/m0".into() }),
            Effect::Edit(Edit::Setting { id: "a/m0".into(), key: "speed".into(), json: Some("4.0".into()) }),
            Effect::Edit(Edit::Permission { id: "a/m0".into(), name: "net".into(), on: true }),
        ]
    );
    // (Back from the Permissions: the mod's page, on its Permissions line)
    press(&mut t, &Action::Back);
    assert_eq!(t.view().page, Page::Mod("a/m0".into()));
    assert!(t.built().ops.contains(r#""focusKey":"@permissions","autoFocus":true"#));
}

#[test]
fn off_for_a_mod_others_need_is_asked_once_first() {
    let mut s = snapshot(1);
    s.rows[0].dependents = vec!["Map".into()];
    let (mut t, f) = tab(s);
    change(&mut t, &Action::Switch("a/m0".into()), 0.0);
    assert!(f.got.lock().unwrap().is_empty());
    assert!(t.built().ops.contains("Turning it off stops Map too: they need it."));
    change(&mut t, &Action::Switch("a/m0".into()), 0.0);
    assert_eq!(*f.got.lock().unwrap(), vec![Effect::Edit(Edit::Switch { id: "a/m0".into(), on: false })]);
}

#[test]
fn a_mod_is_moved_in_the_list_from_its_page() {
    let (mut t, f) = tab(snapshot(3));
    press(&mut t, &Action::Open(Page::Mod("a/m1".into())));
    press(&mut t, &Action::Grab("a/m1".into()));
    assert_eq!(t.view().page, Page::List);
    assert!(t.built().ops.contains("Put down"));
    press(&mut t, &Action::Move(true));
    press(&mut t, &Action::PutDown);
    assert_eq!(*f.got.lock().unwrap(), vec![Effect::Edit(Edit::Move { id: "a/m1".into(), up: true })]);
    assert_eq!(t.view().grab, None);
}

struct GetMods;

impl Extra for GetMods {
    fn id(&self) -> &str {
        "get-mods"
    }
    fn label(&self) -> &str {
        "Get mods"
    }
    fn build(&self, tree: &mut Tree, parent: u32) {
        let b = tree.node_with_id(parent, view::EXTRA_FIRST_ID, "Button", "\"onPress\":true");
        tree.text(b, "Install", "");
    }
    fn event(&mut self, node: u32, kind: u8, _: Option<f64>, _: Option<&str>) -> Vec<Effect> {
        if node == view::EXTRA_FIRST_ID && kind == event::PRESS { vec![Effect::RestartNow] } else { Vec::new() }
    }
}

#[test]
fn another_page_joins_the_tab_as_a_line_on_the_list() {
    let (mut t, f) = tab(snapshot(1));
    t.add_page(Box::new(GetMods));
    t.redraw();
    assert!(t.built().ops.contains("Get mods >"));
    press(&mut t, &Action::Open(Page::Extra("get-mods".into())));
    assert!(t.built().ops.contains("Install"));
    t.apply(&UiEvent {
        mod_serial: 1,
        node: t.node_base() + view::EXTRA_FIRST_ID,
        kind: event::PRESS,
        value_kind: 0,
        a: 0.0,
        b: 0.0,
        text: None,
    });
    assert_eq!(*f.got.lock().unwrap(), vec![Effect::RestartNow]);
    press(&mut t, &Action::Back);
    assert!(t.built().ops.contains(r#""focusKey":"@extra:get-mods","autoFocus":true"#));
}

#[test]
fn a_settings_value_is_the_json_its_kind_takes() {
    use super::setting_json;
    assert_eq!(setting_json(&SettingType::Toggle, Some(1.0), None).as_deref(), Some("true"));
    assert_eq!(setting_json(&SettingType::Choice { options: vec![] }, Some(2.0), None).as_deref(), Some("2"));
    assert_eq!(setting_json(&SettingType::Choice { options: vec![] }, Some(1.5), None), None);
    let number = SettingType::Number { min: None, max: None, step: 0.0, unit: None };
    assert_eq!(setting_json(&number, None, Some(" 2.5 ")).as_deref(), Some("2.5"));
    assert_eq!(setting_json(&number, None, Some("x")), None);
    assert_eq!(setting_json(&SettingType::Color, None, Some("#ff0000")).as_deref(), Some("\"#ff0000\""));
    assert_eq!(setting_json(&SettingType::Keybind, None, Some("F6")).as_deref(), Some(r#"{"key":"F6","pad":null}"#));
    assert_eq!(setting_json(&SettingType::Keybind, None, Some("")).as_deref(), Some(r#"{"key":null,"pad":null}"#));
}

/// The ids a batch makes: each `["create",id,...]`.
fn created(ops: &str) -> std::collections::BTreeSet<u32> {
    ops.split("[\"create\",").skip(1).filter_map(|r| r.split(',').next()?.parse().ok()).collect()
}

/// A batch never makes a node of an id the batch before it made: its reset removes those, and `longshot/ui` refuses an
/// id used again in the batch that removed it ("node 1 was removed by this batch").
#[test]
fn a_new_batch_never_takes_the_last_batchs_ids() {
    let (mut t, _) = tab(snapshot(2));
    t.redraw();
    let one = created(&t.built().ops);
    press(&mut t, &Action::Open(Page::Mod("a/m0".into())));
    let two = created(&t.built().ops);
    assert!(!one.is_empty() && !two.is_empty());
    assert!(one.is_disjoint(&two), "{one:?} {two:?}");
    assert!(t.redraw().is_none(), "nothing changed: no batch, the ids drawn kept");
    press(&mut t, &Action::Back);
    assert!(created(&t.built().ops).is_disjoint(&two));
}
