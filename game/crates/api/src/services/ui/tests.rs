//! The channel's checker, caps and snapshot, game-free.

use std::sync::{Arc, Mutex};

use game_sites::MainThread;

use super::*;
use crate::disk::MemDisk;
use crate::manifest::{Reader, parse};
use crate::perms::Grants;
use crate::services::host::{Hosts, UiSink};

fn setup(perms: &[&str]) -> (MainThread, Services, ModId) {
    host_sys::fake::reset();
    let main = MainThread::for_tests();
    let mut s = Services::for_tests(Arc::new(MemDisk::new()));
    let id = ModId::new("system/uitest");
    let list: Vec<String> = perms.iter().map(|p| format!("\"{p}\"")).collect();
    let json =
        format!(r#"{{"id":"system/uitest","name":"UI test","version":"1.0.0","permissions":[{}]}}"#, list.join(","));
    let m = Arc::new(parse(json.as_bytes(), Reader::System).unwrap());
    s.mod_starting(&main, &id, &m, &Grants::from_names(perms.iter().copied()), false);
    (main, s, id)
}

fn all() -> UiGrants {
    UiGrants { hud: true, window: true, settings: true, world: true }
}

fn commit(s: &Services, main: &MainThread, id: &ModId, text: &str) -> Result<usize, String> {
    s.ui_commit_text(main, id, all(), text)
}

#[test]
fn a_batch_is_applied_whole_or_not_at_all() {
    let (main, s, id) = setup(&["ui.hud"]);
    assert_eq!(
        commit(
            &s,
            &main,
            &id,
            r#"[["create",1,"Hud",null],["create",2,"Text",null],["text",2,"hi"],["insert",1,2,0],["mount",1,"hud",{"region":"top"}]]"#
        ),
        Ok(5)
    );
    assert_eq!(s.ui_numbers(&id).0, 2);
    // (the third op is refused: the first two are rolled back)
    let e = commit(&s, &main, &id, r#"[["create",3,"Text",null],["insert",1,3,0],["insert",3,1,0]]"#).unwrap_err();
    assert_eq!(e, "op 2 (insert): a Text takes no children");
    let g = s.ui.borrow();
    let u = g.mod_ui(&id).unwrap();
    assert_eq!(u.live, 2);
    assert!(u.find(3).is_none(), "node 3's create rolled back");
    let root = u.find(1).unwrap();
    assert_eq!(u.children(root).len(), 1);
}

#[test]
fn ops_are_checked_with_the_cs_words() {
    let (main, s, id) = setup(&["ui.hud"]);
    let cases = [
        (r#"[["create",0,"Text",null]]"#, "op 0 (create): its id is a node id, a whole number from 1 to 2^31 - 1"),
        (
            r#"[["create",1,"Blink",null]]"#,
            "op 0 (create): \"Blink\" is not an element (docs/modding/ui-channel.md lists them)",
        ),
        (
            r#"[["frob"]]"#,
            "op 0 (?): \"frob\" is no op: create, set, text, insert, remove, reset, mount, unmount, slot, draw",
        ),
        (r#"[["text",9,"x"]]"#, "op 0 (text): its id 9 is no node of the mod's"),
        (r#"[["create",1,"Row",null],["create",1,"Row",null]]"#, "op 1 (create): node 1 already exists"),
        (
            r#"[["create",1,"Row",null],["remove",1],["create",1,"Row",null]]"#,
            "op 2 (create): node 1 was removed by this batch: an id is used again only after the commit that removed it",
        ),
        (r#"[["create",1,"Text",null],["mount",1,"hud"]]"#, ""),
        (r#"{"ops":[]}"#, "a batch is an array of ops"),
        (r#"[1,"#, ""),
    ];
    for (batch, want) in cases {
        let got = commit(&s, &main, &id, batch);
        if want.is_empty() {
            continue;
        }
        assert_eq!(got.unwrap_err(), want, "{batch}");
    }
    assert!(commit(&s, &main, &id, "[1,").unwrap_err().starts_with("the batch is not JSON the game takes"));
    assert!(commit(&s, &main, &id, r#"[["create",1,"Row",{"gap":1,"gap":2}]]"#).is_err(), "a key twice");
}

#[test]
fn a_mount_needs_its_surfaces_permission() {
    let (main, s, id) = setup(&[]);
    let e = s
        .ui_commit_text(&main, &id, UiGrants::default(), r#"[["create",1,"Hud",null],["mount",1,"hud"]]"#)
        .unwrap_err();
    assert_eq!(
        e,
        "op 1 (mount): mounting on \"hud\" needs the permission ui.hud (mod.json's \"permissions\", granted by the player)"
    );
    let e = s.ui_commit_text(
        &main,
        &id,
        UiGrants { hud: true, ..UiGrants::default() },
        r#"[["create",1,"Window",{"id":"w"}],["mount",1,"window"]]"#,
    );
    assert!(e.unwrap_err().contains("needs the permission ui.window"));
}

/// A World root is drawn in the scene by the world layer, tested against its depth: `gfx.world`'s (spec 10.2), not the
/// HUD's.
#[test]
fn a_world_root_needs_gfx_world_not_ui_hud() {
    let (main, s, id) = setup(&[]);
    let world = r#"[["create",1,"World",{"at":{"x":1,"y":2,"z":3}}],["mount",1,"world"]]"#;
    let e = s.ui_commit_text(&main, &id, UiGrants { hud: true, ..UiGrants::default() }, world).unwrap_err();
    assert!(e.contains("needs the permission gfx.world"), "{e}");
    s.ui_commit_text(&main, &id, UiGrants { world: true, ..UiGrants::default() }, world).expect("gfx.world mounts it");
}

#[test]
fn the_caps_hold() {
    let (main, s, id) = setup(&[]);
    // nodes
    let ops: Vec<String> = (1..=NODES + 1).map(|i| format!("[\"create\",{i},\"Spacer\",null]")).collect();
    assert_eq!(
        commit(&s, &main, &id, &format!("[{}]", ops.join(","))).unwrap_err(),
        "op 2000 (create): a mod may have 2000 nodes"
    );
    // windows
    let mut ops = Vec::new();
    for i in 1..=WINDOWS + 1 {
        ops.push(format!("[\"create\",{i},\"Window\",{{\"id\":\"w{i}\"}}]"));
        ops.push(format!("[\"mount\",{i},\"window\"]"));
    }
    assert_eq!(
        commit(&s, &main, &id, &format!("[{}]", ops.join(","))).unwrap_err(),
        "op 9 (mount): a mod may have 4 windows"
    );
    // HUD roots
    let mut ops = Vec::new();
    for i in 1..=HUD_ROOTS + 1 {
        ops.push(format!("[\"create\",{i},\"Hud\",null]"));
        ops.push(format!("[\"mount\",{i},\"hud\"]"));
    }
    assert_eq!(
        commit(&s, &main, &id, &format!("[{}]", ops.join(","))).unwrap_err(),
        "op 17 (mount): a mod may have 8 HUD roots"
    );
    // the depth
    let mut ops = vec!["[\"create\",1,\"Column\",null]".to_owned()];
    for i in 2..=DEPTH + 1 {
        ops.push(format!("[\"create\",{i},\"Column\",null]"));
        ops.push(format!("[\"insert\",{},{i},0]", i - 1));
    }
    assert_eq!(commit(&s, &main, &id, &format!("[{}]", ops.join(","))).unwrap_err(), "node 1's tree is deeper than 64");
    // a text
    let long = "x".repeat(TEXT_BYTES + 1);
    let e = commit(&s, &main, &id, &format!(r#"[["create",1,"Text",null],["text",1,"{long}"]]"#)).unwrap_err();
    assert_eq!(e, "op 1 (text): a Text's text is at most 4096 bytes (it has 4097)");
    // a batch's bytes
    let big = format!("[\"{}\"]", "x".repeat(BATCH_BYTES));
    assert!(commit(&s, &main, &id, &big).unwrap_err().ends_with("over the 1048576 a batch may be"));
    // the settings page, one a mod
    let e = commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"SettingsPage",null],["mount",1,"settings"],["create",2,"SettingsPage",null],["mount",2,"settings"]]"#,
    );
    assert_eq!(e.unwrap_err(), "op 3 (mount): the mod's settings page is mounted already");
    // nothing of the refused batches stayed
    assert_eq!(s.ui_numbers(&id).0, 0);
}

#[test]
fn reset_and_remove_free_the_ids_for_the_next_batch() {
    let (main, s, id) = setup(&[]);
    commit(&s, &main, &id, r#"[["create",1,"Hud",null],["create",2,"Text",null],["insert",1,2,0],["mount",1,"hud"]]"#)
        .unwrap();
    commit(&s, &main, &id, r#"[["reset"]]"#).unwrap();
    assert_eq!(s.ui_numbers(&id).0, 0);
    let g = s.ui.borrow();
    assert!(g.mod_ui(&id).unwrap().mounts.iter().all(Option::is_none), "its mount went with it");
    drop(g);
    commit(&s, &main, &id, r#"[["create",1,"Hud",null],["create",2,"Text",null]]"#).unwrap();
    assert_eq!(s.ui_numbers(&id).0, 2);
}

#[derive(Default)]
struct Sink {
    got: Mutex<Vec<Arc<Snapshot>>>,
    events: Mutex<Vec<UiEvent>>,
}

impl UiSink for Sink {
    fn publish(&self, s: Arc<Snapshot>) {
        self.got.lock().unwrap().push(s);
    }
    fn take_events(&self) -> Vec<UiEvent> {
        std::mem::take(&mut *self.events.lock().unwrap())
    }
}

#[test]
fn the_snapshot_composes_the_mounts_and_slots() {
    let (main, mut s, id) = setup(&["ui.hud", "ui.window"]);
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"Hud",{"region":"top","anchor":"center"}],["create",2,"Row",null],["insert",1,2,0],["slot",2,"extra"],
            ["create",3,"Text",{"size":"large"}],["text",3,"Kokiri Forest"],["insert",2,3,0],["mount",1,"hud"],
            ["create",10,"Badge",null],["mount",10,"slot",{"mod":"system/uitest","name":"extra"}],
            ["create",20,"Window",{"id":"w","title":"Hello"}],["mount",20,"window"]]"#,
    )
    .unwrap();
    s.ui_frame_end(&main);
    let snaps = sink.got.lock().unwrap().clone();
    assert_eq!(snaps.len(), 1);
    let snap = &snaps[0];
    assert_eq!(snap.mods.len(), 1);
    assert_eq!(&*snap.mods[0].name, "UI test");
    assert_eq!(snap.surfaces.len(), 2);
    assert_eq!(snap.surfaces[0].kind, snapshot::surface::HUD);
    assert_eq!(snap.surfaces[0].region, 1);
    assert_eq!(snap.surfaces[0].anchor, snapshot::align::CENTER);
    assert_eq!(snap.surfaces[1].kind, snapshot::surface::WINDOW);
    assert_eq!(snap.surfaces[1].title.as_deref(), Some("Hello"));
    // the HUD's tree: Hud > Row(slot) > [Text, Badge (the slot's fill)]
    let hud = &snap.nodes[snap.surfaces[0].root as usize];
    let row = &snap.nodes[hud.first as usize];
    assert_ne!(row.look.flags & flag::SLOT, 0);
    let text = &snap.nodes[row.first as usize];
    assert_eq!(text.text.as_deref(), Some("Kokiri Forest"));
    let badge = &snap.nodes[text.next as usize];
    assert_eq!(badge.id, 10);
    assert_eq!(badge.next, -1);
    // nothing changed: no new snapshot
    s.ui_frame_end(&main);
    assert_eq!(sink.got.lock().unwrap().len(), 1);
    // the mod stops: an empty one
    s.mod_stopped(&main, &id);
    s.ui_frame_end(&main);
    let got = sink.got.lock().unwrap();
    assert_eq!(got.len(), 2);
    assert!(got[1].nodes.is_empty() && got[1].mods.is_empty());
    assert!(got[1].serial > got[0].serial && got[1].layout > got[0].layout);
}

#[test]
fn a_slot_fill_left_out_of_the_drawing_is_told_hidden() {
    let (main, mut s, id) = setup(&["ui.hud"]);
    // (nothing drawn yet: it cannot be told)
    assert!(!s.ui_slot_hidden(&id));
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    // a fill of the mod's own slot "extra", while its HUD holds no such slot (the menu on another tab)
    commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"Hud",{"region":"top"}],["create",2,"Row",null],["insert",1,2,0],["mount",1,"hud"],
            ["create",10,"Badge",null],["mount",10,"slot",{"mod":"system/uitest","name":"extra"}]]"#,
    )
    .unwrap();
    s.ui_frame_end(&main);
    assert!(s.ui_slot_hidden(&id));
    // the slot shown (its tab chosen): the fill is drawn
    commit(&s, &main, &id, r#"[["slot",2,"extra"]]"#).unwrap();
    s.ui_frame_end(&main);
    assert!(!s.ui_slot_hidden(&id));
}

#[test]
fn a_closed_window_is_hidden_and_its_events_dropped() {
    let (main, mut s, id) = setup(&["ui.window"]);
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    commit(&s, &main, &id, r#"[["create",1,"Window",{"id":"w","onClose":true}],["create",2,"Button",{"onPress":true}],["insert",1,2,0],["mount",1,"window"]]"#).unwrap();
    s.ui_frame_end(&main);
    let serial = s.ui.borrow().mod_ui(&id).unwrap().serial;
    let ev = |node, kind| UiEvent { mod_serial: serial, node, kind, value_kind: 0, a: 0.0, b: 0.0, text: None };
    *sink.events.lock().unwrap() = vec![ev(1, event::CLOSE), ev(2, event::PRESS), ev(1, event::CLOSE)];
    struct NoScripts;
    impl ScriptHost for NoScripts {
        fn start(
            &mut self,
            _: &MainThread,
            _: &mut Services,
            _: &crate::script::ScriptMod,
        ) -> Result<(), crate::script::StartError> {
            Ok(())
        }
        fn frame_begin(&mut self, _: &MainThread, _: u64) {}
        fn fire(&mut self, _: &MainThread, _: &mut Services, _: u16, _: &Value, _: Option<&ModId>) {}
        fn settle(&mut self, _: &MainThread, _: &mut Services) {}
        fn frame_end(&mut self, _: &MainThread) {}
        fn stop(&mut self, _: &MainThread, _: &ModId, _: &str) {}
        fn reap(&mut self, _: &MainThread) -> Vec<(ModId, String)> {
            Vec::new()
        }
    }
    s.ui_frame_begin(&main, &mut NoScripts);
    s.ui_frame_end(&main);
    let got = sink.got.lock().unwrap();
    assert_eq!(got.len(), 2);
    assert!(got[1].surfaces.is_empty(), "closed: not in the snapshot");
    assert!(!s.ui_window_open(&id));
    // mounting it again opens it again
    drop(got);
    commit(&s, &main, &id, r#"[["mount",1,"window"]]"#).unwrap();
    assert!(s.ui_window_open(&id));
}

#[test]
fn event_values_are_the_reconcilers() {
    let e =
        UiEvent { mod_serial: 1, node: 7, kind: event::RESIZE, value_kind: value::SIZE, a: 3.0, b: 4.0, text: None };
    assert_eq!(
        event_value(&e),
        Value::List(vec![
            Value::Int(7),
            Value::String("resize".into()),
            Value::Record(vec![("width".into(), Value::Number(3.0)), ("height".into(), Value::Number(4.0))])
        ])
    );
    assert_eq!(event_name(event::OPEN), "open");
    assert_eq!(event_name(99), "");
}

#[test]
fn the_player_moves_and_hides_a_mods_hud_roots_by_their_keys() {
    use crate::services::shared::HudPlace;
    let (main, mut s, id) = setup(&["ui.hud"]);
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"Hud",{"id":"tracker","title":"Item tracker","region":"top"}],["mount",1,"hud"],
            ["create",2,"Text",null],["mount",2,"hud",{"region":"left"}]]"#,
    )
    .unwrap();
    // (a root's key: its <Hud id>, else its place among the mod's HUD roots)
    assert_eq!(
        s.ui_hud_roots(&id),
        vec![("tracker".to_owned(), Some("Item tracker".to_owned()), 1), ("#2".to_owned(), None, 3)]
    );
    s.ui_frame_end(&main);
    assert!(s.hud_place_set(id.as_str(), "tracker", HudPlace { region: Some(8), hidden: false }));
    assert!(s.hud_place_set(id.as_str(), "#2", HudPlace { region: None, hidden: true }));
    s.ui_frame_end(&main);
    let snaps = sink.got.lock().unwrap().clone();
    assert_eq!(snaps.len(), 2, "a new snapshot for the player's change");
    assert_eq!(snaps[0].surfaces.iter().map(|x| x.region).collect::<Vec<_>>(), vec![1, 3]);
    assert_eq!(snaps[1].surfaces.iter().map(|x| x.region).collect::<Vec<_>>(), vec![8], "moved, and the other hidden");
    let view = s.shared_view();
    assert_eq!(view.hud.len(), 2);
    assert_eq!(view.hud[0].label, "Item tracker");
    assert_eq!(view.hud[0].place, HudPlace { region: Some(8), hidden: false });
    assert_eq!(view.hud[1].label, "HUD");
    // (kept in the mod's store: read from it again)
    s.shared.borrow_mut().hud.clear();
    assert_eq!(s.hud_layout(&id).get("#2"), Some(&HudPlace { region: None, hidden: true }));
    // (back to the mod's own place)
    assert!(s.hud_place_set(id.as_str(), "#2", HudPlace::default()));
    assert!(s.hud_layout(&id).get("#2").is_none());
}

#[test]
fn an_icon_of_an_item_is_an_image_of_the_games_and_its_name_is_checked() {
    let (main, mut s, id) = setup(&["ui.hud"]);
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    assert!(
        commit(&s, &main, &id, r#"[["create",1,"Icon",{"item":"Item Bomb"}]]"#)
            .unwrap_err()
            .contains("is not an item's name")
    );
    assert!(commit(&s, &main, &id, r#"[["create",1,"Text",{"item":"Item_Bomb"}]]"#).is_err(), "an Icon's alone");
    commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"Hud",null],["create",2,"Icon",{"item":"Item_Bomb"}],["insert",1,2,0],["mount",1,"hud"]]"#,
    )
    .unwrap();
    s.ui_frame_end(&main);
    let snap = sink.got.lock().unwrap().last().cloned().unwrap();
    let icon = &snap.nodes[snap.nodes[snap.surfaces[0].root as usize].first as usize];
    assert!(icon.image >= 0, "drawn from an image of the snapshot's");
    // (no reader of the game's icons in this host: it fails, and is shown failed)
    assert_eq!(snap.images.len(), 1);
}

#[test]
fn a_scroll_takes_the_child_it_keeps_in_view() {
    let (main, mut s, id) = setup(&["ui.window"]);
    let sink = Arc::new(Sink::default());
    s.set_hosts(Hosts { ui: Some(sink.clone() as Arc<dyn UiSink>), ..Hosts::default() });
    commit(
        &s,
        &main,
        &id,
        r#"[["create",1,"Window",{"id":"w"}],["create",2,"Scroll",{"selected":3,"height":120}],["insert",1,2,0],
            ["mount",1,"window"]]"#,
    )
    .unwrap();
    s.ui_frame_end(&main);
    let snaps = sink.got.lock().unwrap().clone();
    let scroll = snaps[0].nodes.iter().find(|n| n.id == 2).unwrap();
    assert_eq!(scroll.look.selected, 3);
    assert_ne!(scroll.look.flags & flag::HAS_SELECTED, 0);
    // (a Column keeps nothing in view: refused by name)
    let e = commit(&s, &main, &id, r#"[["create",5,"Column",{"selected":1}]]"#).unwrap_err();
    assert!(e.contains("selected"), "{e}");
}
