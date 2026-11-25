use serde_json::{Value, json};

use super::*;
use crate::input::nav as navb;
use crate::shadow::{Grants, Shadow};

const ALL: Grants = Grants { hud: true, window: true, settings: true };

struct Ui {
    core: Core,
    shadow: Shadow,
}

impl Ui {
    fn new() -> Self {
        Self { core: Core::new(), shadow: Shadow::default() }
    }

    fn commit(&mut self, b: Value) {
        let changes = self.shadow.commit(&b, ALL, &|_| Ok(())).expect("a batch the main thread keeps");
        self.core.apply(Msg::Batch { mod_serial: 1, name: Arc::from("Test"), changes });
    }

    fn tick(&mut self, i: &Input) -> Option<Frame> {
        self.core.tick(i, 1920, 1080)
    }
}

#[test]
fn an_idle_tree_makes_no_frame_and_paints_nothing() {
    let mut u = Ui::new();
    u.commit(json!([["style", 1, {"padding": 8, "background": "$surface", "borderRadius": 6}],
        ["create", 1, "Box", {"style": 1}], ["create", 2, "Text", null], ["insert", 1, 2, 0], ["text", 2, "Hello"],
        ["mount", 1, "hud", {"region": "top-left"}]]));
    let idle = Input::default();
    let f = u.tick(&idle).expect("the first frame");
    assert!(!f.list.quads.is_empty(), "a box and glyphs");
    let painted = u.core.work.paints;
    for _ in 0..100 {
        assert!(u.tick(&idle).is_none());
    }
    assert_eq!(u.core.work.paints, painted, "nothing painted again");
    assert_eq!(u.core.work.idle, 100);
    u.commit(json!([["text", 2, "Hello again"]]));
    assert!(u.tick(&idle).is_some());
    assert_eq!(u.core.work.paints, painted + 1, "the one root painted again");
}

#[test]
fn a_box_is_laid_out_by_its_style() {
    let mut u = Ui::new();
    u.commit(json!([["style", 1, {"size": {"width": 300, "height": 100}, "padding": 10}],
        ["style", 2, {"flexGrow": 1}], ["create", 1, "Box", {"style": 1}], ["create", 2, "Box", {"style": 2}],
        ["insert", 1, 2, 0], ["mount", 1, "hud", null]]));
    u.tick(&Input::default());
    let r = u.core.layout_of(1, 1).unwrap();
    assert_eq!((r[2], r[3]), (300.0, 100.0));
    let c = u.core.layout_of(1, 2).unwrap();
    assert_eq!((c[0] - r[0], c[1] - r[1]), (10.0, 10.0));
    assert_eq!(c[2], 280.0);
}

#[test]
fn rtl_mirrors_a_row_and_its_inline_padding() {
    let mut u = Ui::new();
    u.commit(
        json!([["style", 1, {"size": {"width": 400}, "flexDirection": "row", "padding": {"right": 20}, "direction": "rtl"}],
        ["style", 2, {"size": {"width": 50, "height": 10}}],
        ["create", 1, "Box", {"style": 1}], ["create", 2, "Box", {"style": 2}], ["create", 3, "Box", {"style": 2}],
        ["insert", 1, 2, 0], ["insert", 1, 3, 0], ["mount", 1, "hud", null]]),
    );
    u.tick(&Input::default());
    let root = u.core.layout_of(1, 1).unwrap();
    let first = u.core.layout_of(1, 2).unwrap();
    let second = u.core.layout_of(1, 3).unwrap();
    assert_eq!(first[0] - root[0], 400.0 - 20.0 - 50.0, "the first child at the right, inside the right padding");
    assert!(second[0] < first[0]);
}

fn window(u: &mut Ui) {
    u.commit(json!([["create", 1, "Window", {"title": "W", "onClose": true}],
        ["create", 2, "Pressable", {"onPress": true, "onFocus": true}], ["create", 3, "Pressable", {"onPress": true}],
        ["create", 4, "Slider", {"min": 0, "max": 10, "step": 1, "value": 5, "onChange": true}],
        ["style", 1, {"size": {"height": 60}}], ["set", 2, {"style": 1}], ["set", 3, {"style": 1}],
        ["insert", 1, 2, 0], ["insert", 1, 3, 0], ["insert", 1, 4, 0], ["mount", 1, "window", {"focus": true}]]));
}

#[test]
fn a_window_mounted_with_the_focus_walks_by_the_controller() {
    let mut u = Ui::new();
    window(&mut u);
    u.tick(&Input::default());
    assert_eq!(u.core.focused(), (Some((1, 1)), Some((1, 2))), "its first control");
    assert!(u.core.output().flags & out::FOCUS != 0);
    let evs = u.core.take_events();
    assert!(evs.iter().any(|e| e.node == 2 && e.kind == Ev::Focus));
    u.tick(&Input { nav: navb::DOWN, ..Input::default() });
    assert_eq!(u.core.focused().1, Some((1, 3)));
    u.tick(&Input { nav: navb::CONFIRM, ..Input::default() });
    assert!(u.core.take_events().iter().any(|e| e.node == 3 && e.kind == Ev::Press));
    u.tick(&Input { nav: navb::DOWN, ..Input::default() });
    u.tick(&Input { nav: navb::RIGHT, ..Input::default() });
    let e = u.core.take_events();
    assert!(e.iter().any(|e| e.node == 4 && e.payload == Payload::Number(6.0)), "{e:?}");
    u.tick(&Input { nav: navb::BACK, ..Input::default() });
    assert!(u.core.take_events().iter().any(|e| e.node == 1 && e.kind == Ev::Close));
    assert_eq!(u.core.focused().0, None, "the game has the input back");
}

#[test]
fn a_click_presses_and_a_click_outside_gives_the_input_back() {
    let mut u = Ui::new();
    window(&mut u);
    u.tick(&Input::default());
    let r = u.core.hit((1, 3)).unwrap().rect;
    let p = [(r[0] + r[2]) * 0.5, (r[1] + r[3]) * 0.5];
    u.tick(&Input {
        pointer: p,
        pressed: button::LEFT,
        buttons: button::LEFT,
        flags: flag::POINTER_IN,
        ..Input::default()
    });
    u.tick(&Input { pointer: p, released: button::LEFT, flags: flag::POINTER_IN, ..Input::default() });
    assert!(u.core.take_events().iter().any(|e| e.node == 3 && e.kind == Ev::Press));
    u.tick(&Input { pointer: [5.0, 5.0], pressed: button::LEFT, flags: flag::POINTER_IN, ..Input::default() });
    assert_eq!(u.core.focused().0, None);
}

#[test]
fn a_virtualised_list_asks_for_the_items_that_show() {
    let mut u = Ui::new();
    u.commit(json!([["create", 1, "Window", null], ["style", 1, {"size": {"height": 400}}],
        ["create", 2, "List", {"count": 10000, "itemSize": 40, "style": 1, "onRange": true, "onChange": true}],
        ["insert", 1, 2, 0], ["mount", 1, "window", {"focus": true}]]));
    u.tick(&Input::default());
    let e = u.core.take_events();
    assert!(e.iter().any(|e| e.node == 2 && e.payload == Payload::Range(0, 14)), "{e:?}");
    u.tick(&Input::default());
    // (the focus is on the list, the window's first control: Down walks its selection past its view, and far enough
    //  that the rows asked for, four to spare each side, no longer start at 0)
    for _ in 0..20 {
        u.tick(&Input { nav: navb::DOWN, ..Input::default() });
    }
    u.tick(&Input::default());
    let e = u.core.take_events();
    assert!(e.iter().any(|e| e.kind == Ev::Change && e.payload == Payload::Number(0.0)), "the first Down: row 0 {e:?}");
    assert!(e.iter().any(|e| e.kind == Ev::Change && e.payload == Payload::Number(19.0)), "{e:?}");
    assert!(e.iter().any(|e| e.kind == Ev::Range && matches!(e.payload, Payload::Range(f, _) if f > 0)), "{e:?}");
}

#[test]
fn layout_events_say_a_nodes_size_once() {
    let mut u = Ui::new();
    u.commit(
        json!([["style", 1, {"size": {"width": 120, "height": 30}}], ["create", 1, "Box", {"style": 1, "onLayout": true}],
        ["mount", 1, "hud", null]]),
    );
    u.tick(&Input::default());
    let e = u.core.take_events();
    assert_eq!(e.iter().filter(|e| e.kind == Ev::Layout).count(), 1);
    assert!(e.iter().any(|e| e.payload == Payload::Size(120.0, 30.0)));
    u.commit(json!([["set", 1, {"style": 1}]]));
    u.tick(&Input::default());
    assert!(u.core.take_events().is_empty(), "the same size: no event");
}

#[test]
fn a_hud_root_hides_with_the_games_hud_unless_alone() {
    let mut u = Ui::new();
    u.commit(json!([["style", 1, {"size": {"width": 10, "height": 10}, "background": "#ff0000"}],
        ["create", 1, "Box", {"style": 1}], ["create", 2, "Box", {"style": 1}],
        ["mount", 1, "hud", null], ["mount", 2, "hud", {"hideWithGame": false}]]));
    let f = u.tick(&Input::default()).unwrap();
    assert_eq!(f.list.quads.len(), 2);
    u.core.apply(Msg::HudHidden(true));
    let f = u.tick(&Input::default()).unwrap();
    assert_eq!(f.list.quads.len(), 1);
}

#[test]
fn the_screen_is_1080_high_and_wider_on_a_wide_one() {
    let (s, v) = screen_for(3840, 2160);
    assert_eq!((s, v), (2.0, [1920.0, 1080.0]));
    let (s, v) = screen_for(3440, 1440);
    assert!((s - 1440.0 / 1080.0).abs() < 1e-5);
    assert!(v[0] > 1920.0);
}
