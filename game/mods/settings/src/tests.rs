//! Game-free: the tree built from declarations (the stand-in renderer's), the player's events back to the renderer,
//! and the parity of the menu's rows (tests/menu_rows.tsv, made by `tests/test_settings_decls.py` from the C++ menu as
//! built) with what the mod draws.

use std::collections::HashMap;

use api::services::ui::UiEvent;
use api::services::ui::snapshot::{event, value};
use host_sys::renderer_settings::{Decl, Kind, State, bind};

use super::Settings;
use super::view::{self, Action, Asking, Source, Then, View};

/// The menu's rows as declared, from the C++ menu as built (`tests/test_settings_decls.py --write`).
const MENU_ROWS: &str = include_str!("../tests/menu_rows.tsv");

#[derive(Default)]
struct Fake {
    states: HashMap<String, State>,
    texts: HashMap<(String, i32), String>,
}

impl Source for Fake {
    fn state(&self, key: &str) -> Option<State> {
        self.states.get(key).cloned()
    }

    fn text(&self, key: &str, value: i32) -> String {
        self.texts.get(&(key.to_owned(), value)).cloned().unwrap_or_else(|| value.to_string())
    }
}

fn decl(page: &str, kind: Kind, key: &str, label: &str) -> Decl {
    Decl {
        key: key.into(),
        page: page.into(),
        kind: Some(kind),
        label: label.into(),
        hi: 1,
        step: 1,
        ..Decl::default()
    }
}

fn shown(value: i32) -> State {
    State { value, shown: true, ..State::default() }
}

/// A small menu: two tabs, a page, a section, one row of each kind.
fn small() -> (Vec<Decl>, Fake) {
    let mut decls = vec![
        decl("", Kind::Tab, "graphics", "Graphics"),
        decl("", Kind::Tab, "controls", "Controls"),
        decl("", Kind::Page, "motion", "Motion"),
        decl("graphics", Kind::Toggle, "fullscreen", "Fullscreen"),
        decl("graphics", Kind::Heading, "hdr", "HDR"),
        Decl { lo: 0, hi: 2, ..decl("graphics", Kind::Choice, "hdr", "HDR") },
        Decl { lo: 100, hi: 400, step: 100, ..decl("graphics", Kind::Slider, "hdr_white", "Paper white") },
        Decl { lo: 0, hi: 2, ..decl("graphics", Kind::Slider, "sharpness", "Sharpness") },
        decl("graphics", Kind::Toggle, "hidden_row", "Hidden"),
        decl("graphics", Kind::Text, "@Custom output size", "Custom output size"),
        Decl { opens: "motion".into(), ..decl("controls", Kind::Link, "motion_page", "Motion") },
        Decl { confirm: "Restart now?".into(), ..decl("controls", Kind::Button, "@Restart", "Restart") },
        decl("controls", Kind::Button, "@Bug report", "Bug report"),
        decl("motion", Kind::Toggle, "gyro", "Motion controls"),
    ];
    decls[5].choices = vec!["Off".into(), "On".into(), "Native".into()];
    let mut f = Fake::default();
    for k in ["fullscreen", "gyro", "@Custom output size"] {
        f.states.insert(k.into(), shown(1));
    }
    f.states.insert("hdr".into(), State { hint: "The picture stays SDR.".into(), ..shown(2) });
    f.states.insert("hdr_white".into(), State { locked: "HDR is off.".into(), ..shown(200) });
    f.states.insert("sharpness".into(), shown(1));
    f.states.insert("hidden_row".into(), State { shown: false, ..State::default() });
    for (v, t) in [(100, "100 nits"), (200, "200 nits"), (400, "400 nits")] {
        f.texts.insert(("hdr_white".into(), v), t.into());
    }
    for (v, t) in [(0, "Off"), (1, "Low"), (2, "High")] {
        f.texts.insert(("sharpness".into(), v), t.into());
    }
    (decls, f)
}

#[test]
fn a_tab_is_drawn_with_its_sections_and_each_rows_element() {
    let (decls, f) = small();
    let b = view::build(&decls, &View::default(), &f);
    assert_eq!(b.drawn, ["fullscreen", "hdr", "hdr", "hdr_white", "sharpness", "@Custom output size"]);
    assert!(b.ops.starts_with("[[\"reset\"],[\"create\",1,\"SettingsPage\",{}]"));
    assert!(b.ops.ends_with("[\"mount\",1,\"settings\"]]"));
    assert!(b.ops.contains("\"Tabs\",{\"selected\":0,\"onChange\":true}"));
    assert!(b.ops.contains("\"Section\",{\"title\":\"HDR\"}"));
    // (a toggle's value; a choice's own texts and the value's index; its hint in the help)
    assert!(b.ops.contains("\"Toggle\",{\"label\":\"Fullscreen\",\"focusKey\":\"fullscreen\",\"value\":true"));
    assert!(b.ops.contains("\"options\":[\"Off\",\"On\",\"Native\"],\"value\":2"));
    assert!(b.ops.contains("\"help\":\"The picture stays SDR.\""));
    // (a slider whose texts are its numbers and a unit: a Slider with it, disabled while locked)
    assert!(b.ops.contains("\"Slider\",{\"label\":\"Paper white\",\"focusKey\":\"hdr_white\",\"help\":\"HDR is off.\",\"disabled\":true,\"value\":200,\"min\":100,\"max\":400,\"step\":100,\"unit\":\" nits\""));
    // (one with texts of its own: a Choice of them, which keeps the renderer's format)
    assert!(b.ops.contains("\"options\":[\"Off\",\"Low\",\"High\"],\"value\":1"));
    assert!(b.ops.contains("\"TextInput\""));
    assert!(!b.ops.contains("Hidden"));
    // (the other tab is a title alone until it is shown)
    assert!(!b.ops.contains("Bug report"));
}

#[test]
fn the_other_tab_and_a_page_opened_by_a_link() {
    let (decls, f) = small();
    let b = view::build(&decls, &View { tab: 1, ..View::default() }, &f);
    assert_eq!(b.drawn, ["motion_page", "@Restart", "@Bug report"]);
    assert!(b.actions.values().any(|a| *a == Action::Open("motion".into(), "Motion".into())));
    let page = view::build(&decls, &View { tab: 1, page: Some(("motion".into(), "Motion".into())), asking: None }, &f);
    assert_eq!(page.drawn, ["gyro"]);
    assert!(page.actions.values().any(|a| *a == Action::Back));
    assert!(!page.ops.contains("\"Tabs\""));
}

fn ev(node: u32, kind: u8, value_kind: u8, a: f64, text: Option<&str>) -> UiEvent {
    UiEvent { mod_serial: 1, node, kind, value_kind, a, b: 0.0, text: text.map(str::to_owned) }
}

fn node_of(s: &Settings, want: &Action) -> u32 {
    *s.built().actions.iter().find(|(_, a)| *a == want).map(|(id, _)| id).expect("the node drawn")
}

#[test]
fn the_players_changes_go_to_the_renderer_by_key() {
    host_sys::fake::reset();
    let (decls, f) = small();
    host_sys::fake::settings::put(decls);
    let mut s = Settings::new();
    assert!(s.refresh());
    assert!(!s.refresh());
    assert!(s.redraw(&f).is_some());
    assert!(s.redraw(&f).is_none());
    s.apply(&ev(node_of(&s, &Action::Toggle("fullscreen".into())), event::CHANGE, value::BOOL, 0.0, None));
    let hdr = node_of(&s, &Action::Choice("hdr".into(), vec![0, 1, 2]));
    s.apply(&ev(hdr, event::CHANGE, value::NUMBER, 1.0, None));
    s.apply(&ev(hdr, event::CHANGE, value::NUMBER, 7.0, None)); // (no such option: nothing)
    let sharp = node_of(&s, &Action::Choice("sharpness".into(), vec![0, 1, 2]));
    s.apply(&ev(sharp, event::CHANGE, value::NUMBER, 2.0, None));
    s.apply(&ev(
        node_of(&s, &Action::Text("@Custom output size".into())),
        event::SUBMIT,
        value::TEXT,
        0.0,
        Some("3440x1440"),
    ));
    // (the tab strip: the Controls tab, then Restart asks its question in a dialog before it presses: no, then yes)
    s.apply(&ev(node_of(&s, &Action::Tabs), event::CHANGE, value::NUMBER, 1.0, None));
    assert_eq!(s.view().tab, 1);
    assert!(s.redraw(&f).is_some());
    let ask = Asking {
        key: "@Restart".into(),
        title: "Restart".into(),
        question: "Restart now?".into(),
        yes: "Restart".into(),
        yes_default: false,
        then: Then::Press,
    };
    let restart = node_of(&s, &Action::Ask(ask.clone()));
    s.apply(&ev(restart, event::PRESS, value::NONE, 0.0, None));
    assert_eq!(s.view().asking.as_ref(), Some(&ask));
    assert!(s.redraw(&f).is_some());
    assert!(s.built().ops.contains("\"Restart now?\""));
    assert!(s.built().drawn.is_empty(), "the dialog in the page's stead");
    s.apply(&ev(node_of(&s, &Action::No), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(s.view().asking, None);
    assert!(s.redraw(&f).is_some());
    s.apply(&ev(node_of(&s, &Action::Ask(ask)), event::PRESS, value::NONE, 0.0, None));
    assert!(s.redraw(&f).is_some());
    s.apply(&ev(node_of(&s, &Action::Yes), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(s.view().asking, None);
    assert!(s.redraw(&f).is_some());
    s.apply(&ev(node_of(&s, &Action::Press("@Bug report".into())), event::PRESS, value::NONE, 0.0, None));
    s.apply(&ev(node_of(&s, &Action::Open("motion".into(), "Motion".into())), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(s.view().page.as_ref().map(|p| p.0.as_str()), Some("motion"));
    assert_eq!(
        host_sys::fake::settings::asked(),
        [
            "set fullscreen 0",
            "set hdr 1",
            "set sharpness 2",
            "text @Custom output size 3440x1440",
            "press @Restart",
            "press @Bug report"
        ]
    );
}

#[test]
fn a_slider_unit_only_when_its_texts_are_its_numbers() {
    let mut f = Fake::default();
    let d = Decl { lo: 50, hi: 150, step: 10, ..decl("p", Kind::Slider, "k", "K") };
    assert_eq!(view::unit_of(&d, 100, &f), Some(String::new()));
    for (v, t) in [(50, "50%"), (100, "100%"), (150, "150%")] {
        f.texts.insert(("k".into(), v), t.into());
    }
    assert_eq!(view::unit_of(&d, 100, &f), Some("%".into()));
    f.texts.insert(("k".into(), 100), "100% (original)".into());
    assert_eq!(view::unit_of(&d, 100, &f), None);
    f.texts.insert(("k".into(), 50), "500".into());
    assert_eq!(view::unit_of(&d, 120, &f), None);
    assert_eq!(view::values(&Decl { lo: 0, hi: 1000, step: 1, ..Decl::default() }, 64), None);
    assert_eq!(
        view::values(&Decl { lo: i32::MAX - 1, hi: i32::MAX, step: 5, ..Decl::default() }, 64),
        Some(vec![i32::MAX - 1])
    );
}

fn kind_of(name: &str) -> Option<Kind> {
    Some(match name {
        "tab" => Kind::Tab,
        "page" => Kind::Page,
        "heading" => Kind::Heading,
        "toggle" => Kind::Toggle,
        "choice" => Kind::Choice,
        "slider" => Kind::Slider,
        "button" => Kind::Button,
        "link" => Kind::Link,
        "text" => Kind::Text,
        "line" => Kind::Line,
        "binding" => Kind::Binding,
        _ => return None,
    })
}

/// The menu's rows (`menu_rows.tsv`) as declarations, every row shown.
fn menu() -> (Vec<Decl>, Fake) {
    let mut decls = Vec::new();
    let mut f = Fake::default();
    for line in MENU_ROWS.lines().filter(|l| !l.starts_with('#') && !l.is_empty()) {
        let c: Vec<&str> = line.split('\t').collect();
        let [page, kind, key, label, opens] = c[..] else { panic!("a line of five cells: {line:?}") };
        let kind = kind_of(kind).unwrap_or_else(|| panic!("a kind: {line:?}"));
        decls.push(Decl { opens: opens.into(), hi: 3, ..decl(page, kind, key, label) });
        if kind.has_value() || matches!(kind, Kind::Text | Kind::Binding) {
            f.states.insert(key.into(), shown(0));
        }
    }
    (decls, f)
}

/// The keys a page is expected to show, all shown: its rows and the headings with a row after them.
fn expected(decls: &[Decl], page: &str) -> Vec<String> {
    let rows: Vec<&Decl> = decls.iter().filter(|d| d.page == page).collect();
    let mut out = Vec::new();
    for (i, d) in rows.iter().enumerate() {
        let next_is_row = rows.get(i + 1).is_some_and(|n| n.kind != Some(Kind::Heading));
        if d.kind != Some(Kind::Heading) || next_is_row {
            out.push(d.key.clone());
        }
    }
    out
}

#[test]
fn the_mod_draws_every_row_of_the_menu_on_every_tab_and_page() {
    let (decls, f) = menu();
    let tabs = view::tab_ids(&decls);
    assert!(tabs.len() >= 7, "the strip's tabs: {tabs:?}");
    let mut drawn_all = 0;
    for (i, tab) in tabs.iter().enumerate() {
        let b = view::build(&decls, &View { tab: i, ..View::default() }, &f);
        assert_eq!(b.drawn, expected(&decls, tab), "the tab {tab}");
        drawn_all += b.drawn.len();
    }
    for page in decls.iter().filter(|d| d.kind == Some(Kind::Page)) {
        let v = View { page: Some((page.key.clone(), page.label.clone())), ..View::default() };
        let b = view::build(&decls, &v, &f);
        assert_eq!(b.drawn, expected(&decls, &page.key), "the page {}", page.key);
        drawn_all += b.drawn.len();
    }
    let rows = decls.iter().filter(|d| !matches!(d.kind, Some(Kind::Tab | Kind::Page | Kind::Heading))).count();
    assert!(drawn_all > rows, "every row, and the headings: {drawn_all} of {rows} rows");
    // (every link opens a page the menu has)
    for d in decls.iter().filter(|d| d.kind == Some(Kind::Link)) {
        assert!(decls.iter().any(|p| p.kind == Some(Kind::Page) && p.key == d.opens), "{} opens {}", d.key, d.opens);
    }
}

/// The Controls page's grid: a binding's line, and the player's inputs back as `MKWVK_BIND` values.
#[test]
fn a_binding_is_a_line_of_its_inputs_and_binds_by_slot() {
    host_sys::fake::reset();
    let decls = vec![
        decl("", Kind::Page, "controls_page", "Controls"),
        Decl { lo: -1, hi: 2, confirm: "Restore A?".into(), ..decl("controls_page", Kind::Binding, "bind_a", "A") },
        Decl { lo: -1, hi: 2, ..decl("controls_page", Kind::Binding, "bind_move_up", "Move forward") },
    ];
    host_sys::fake::settings::put(decls);
    host_sys::fake::settings::put_state(
        "bind_a",
        State { value: 0, shown: true, text: "B\tNone\tSpace\tNone\tOff".into(), ..State::default() },
    );
    host_sys::fake::settings::put_state(
        "bind_move_up",
        State { value: 1, shown: true, text: "\t\tW\tUp\t".into(), ..State::default() },
    );
    for (code, name) in [(-1, "None"), (0, "A"), (1, "B"), (2, "X")] {
        for slot in bind::PAD {
            host_sys::fake::settings::put_text_of("bind_a", bind::value(slot, u16::try_from(code).ok()), name);
        }
    }
    host_sys::fake::settings::put_text_of("bind_a", bind::value(bind::TOGGLE, Some(1)), "On");
    let mut s = Settings::new();
    s.refresh();
    let renderer = super::Renderer;
    s.view = View { page: Some(("controls_page".into(), "Controls".into())), ..View::default() };
    assert!(s.redraw(&renderer).is_some());
    let ops = s.built().ops.clone();
    assert_eq!(s.built().drawn, ["bind_a", "bind_move_up"]);
    // (A: its two gamepad inputs a choice each, B chosen; its keys; its toggle; Reset on: not its defaults)
    assert!(ops.contains("\"options\":[\"None\",\"A\",\"B\",\"X\"],\"value\":2"));
    assert!(ops.contains("\"Keybind\",{\"label\":\"A\",\"focusKey\":\"bind_a:key2\",\"value\":\"Space\""));
    assert!(ops.contains("\"focusKey\":\"bind_a:toggle\",\"value\":false"));
    assert!(ops.contains("\"focusKey\":\"bind_a:reset\",\"onPress\":true}"));
    // (Move forward: keys alone, no toggle, at its defaults: Reset off)
    assert!(!ops.contains("bind_move_up:pad"));
    assert!(!ops.contains("bind_move_up:toggle"));
    assert!(ops.contains("\"focusKey\":\"bind_move_up:reset\",\"onPress\":true,\"disabled\":true"));
    let pad1 = node_of(&s, &Action::Bind("bind_a".into(), bind::PAD[1], vec![-1, 0, 1, 2]));
    s.apply(&ev(pad1, event::CHANGE, value::NUMBER, 3.0, None));
    s.apply(&ev(pad1, event::CHANGE, value::NUMBER, 0.0, None));
    let key = node_of(&s, &Action::BindKey("bind_a".into(), bind::KEY[1]));
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("F6")));
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("NoSuchKey")));
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("")));
    s.apply(&ev(node_of(&s, &Action::BindToggle("bind_a".into())), event::CHANGE, value::BOOL, 1.0, None));
    // (Reset asks first)
    let reset =
        s.built().actions.iter().find(|(_, a)| matches!(a, Action::Ask(q) if q.key == "bind_a")).map(|(id, _)| *id);
    s.apply(&ev(reset.expect("A's Reset"), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(s.view().asking.as_ref().map(|q| q.question.as_str()), Some("Restore A?"));
    assert!(s.redraw(&renderer).is_some());
    s.apply(&ev(node_of(&s, &Action::Yes), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(
        host_sys::fake::settings::asked(),
        [
            format!("set bind_a {}", bind::value(1, Some(2))),
            format!("set bind_a {}", bind::value(1, None)),
            format!("set bind_a {}", bind::value(3, Some(0x75))),
            format!("set bind_a {}", bind::value(3, None)),
            format!("set bind_a {}", bind::value(4, Some(1))),
            "press bind_a".to_owned(),
        ]
    );
}

/// An input another control uses is never taken silently: "F7 is used by Jump.", Swap (the default) sets it with
/// SWAP, Cancel sets nothing; an input no other control uses is set at once.
#[test]
fn a_binding_asks_before_it_takes_another_controls_input() {
    host_sys::fake::reset();
    let decls = vec![
        decl("", Kind::Page, "controls_page", "Controls"),
        Decl { lo: -1, hi: 2, ..decl("controls_page", Kind::Binding, "bind_a", "A") },
    ];
    host_sys::fake::settings::put(decls);
    host_sys::fake::settings::put_state(
        "bind_a",
        State { value: 0, shown: true, text: "A\tNone\tSpace\tNone\t".into(), ..State::default() },
    );
    let f7 = bind::value(bind::KEY[0], Some(0x76));
    host_sys::fake::settings::put_text_of("bind_a", f7 | bind::ASK, "F7 is used by Jump.");
    let mut s = Settings::new();
    s.refresh();
    let renderer = super::Renderer;
    s.view = View { page: Some(("controls_page".into(), "Controls".into())), ..View::default() };
    assert!(s.redraw(&renderer).is_some());
    let key = node_of(&s, &Action::BindKey("bind_a".into(), bind::KEY[0]));
    // (F6: nobody's; F7: Jump's, asked)
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("F6")));
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("F7")));
    let ask = s.view().asking.clone().expect("the question");
    assert_eq!((ask.title.as_str(), ask.question.as_str(), ask.yes.as_str()), ("A", "F7 is used by Jump.", "Swap"));
    assert_eq!((ask.then, ask.yes_default), (Then::Set(f7 | bind::SWAP), true));
    assert!(s.redraw(&renderer).is_some());
    let ops = s.built().ops.clone();
    assert!(ops.contains("F7 is used by Jump."));
    assert!(ops.contains("\"focusKey\":\"@yes\",\"onPress\":true,\"autoFocus\":true"));
    // (Cancel: nothing set; asked again, Swap)
    s.apply(&ev(node_of(&s, &Action::No), event::PRESS, value::NONE, 0.0, None));
    assert!(s.view().asking.is_none());
    assert!(s.redraw(&renderer).is_some());
    let key = node_of(&s, &Action::BindKey("bind_a".into(), bind::KEY[0]));
    s.apply(&ev(key, event::CHANGE, value::TEXT, 0.0, Some("F7")));
    assert!(s.redraw(&renderer).is_some());
    s.apply(&ev(node_of(&s, &Action::Yes), event::PRESS, value::NONE, 0.0, None));
    assert_eq!(
        host_sys::fake::settings::asked(),
        [format!("set bind_a {}", bind::value(bind::KEY[0], Some(0x75))), format!("set bind_a {}", f7 | bind::SWAP),]
    );
}

/// The Debug tab's rows as generic kinds: a toggle that asks before it is turned on, a choice a press acts on.
#[test]
fn a_toggle_asks_before_it_turns_on_and_a_choice_has_its_verb() {
    host_sys::fake::reset();
    let decls = vec![
        decl("", Kind::Tab, "debug", "Debug"),
        Decl {
            confirm: "Debug tools can change your progress.".into(),
            ..decl("debug", Kind::Toggle, "debug_tools", "Debug tools")
        },
        Decl { lo: 0, hi: 2, verb: "Set".into(), ..decl("debug", Kind::Choice, "@Set time", "Set time") },
    ];
    host_sys::fake::settings::put(decls);
    let mut s = Settings::new();
    s.refresh();
    let renderer = super::Renderer;
    assert!(s.redraw(&renderer).is_some());
    let tools = s
        .built()
        .actions
        .iter()
        .find(|(_, a)| matches!(a, Action::ToggleAsks(q) if q.key == "debug_tools" && q.then == Then::Set(1)))
        .map(|(id, _)| *id)
        .expect("the toggle");
    s.apply(&ev(tools, event::CHANGE, value::BOOL, 1.0, None));
    assert!(s.view().asking.is_some());
    assert!(s.redraw(&renderer).is_some());
    s.apply(&ev(node_of(&s, &Action::Yes), event::PRESS, value::NONE, 0.0, None));
    assert!(s.redraw(&renderer).is_some());
    let tools = s.built().actions.iter().find(|(_, a)| matches!(a, Action::ToggleAsks(_))).map(|(id, _)| *id);
    s.apply(&ev(tools.expect("the toggle"), event::CHANGE, value::BOOL, 0.0, None));
    let time = node_of(&s, &Action::Choice("@Set time".into(), vec![0, 1, 2]));
    s.apply(&ev(time, event::CHANGE, value::NUMBER, 2.0, None));
    s.apply(&ev(node_of(&s, &Action::Press("@Set time".into())), event::PRESS, value::NONE, 0.0, None));
    assert!(s.built().ops.contains("\"focusKey\":\"@Set time:press\""));
    assert_eq!(
        host_sys::fake::settings::asked(),
        ["set debug_tools 1", "set debug_tools 0", "set @Set time 2", "press @Set time"]
    );
}

#[test]
fn the_mods_tab_is_a_slot_the_mods_tab_mod_fills() {
    let (mut decls, f) = small();
    decls.insert(2, decl("", Kind::Tab, view::MODS_TAB, "Mods"));
    let b = view::build(&decls, &View { tab: 2, ..View::default() }, &f);
    assert!(b.ops.contains(&format!(",\"{}\"]", view::MODS_SLOT)), "{}", b.ops);
    assert!(b.ops.contains("[\"slot\","), "the Mods tab's body is a slot: {}", b.ops);
    // (another tab: no slot)
    let b = view::build(&decls, &View { tab: 0, ..View::default() }, &f);
    assert!(!b.ops.contains("[\"slot\","));
}
