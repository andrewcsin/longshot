use std::borrow::Cow;
use std::sync::Arc;

use super::*;
use crate::disk::MemDisk;
use crate::mods::{Manifest, ModCx, ModError};
use crate::script::StartError;
use crate::settings::options::MemOptions;
use crate::value::Value;

#[derive(Default)]
struct Scripts {
    started: Vec<String>,
    stopped: Vec<String>,
    fired: Vec<(u16, Option<String>)>,
    reap: Vec<(ModId, String)>,
    fail: Option<String>,
    /// What the loader asked, in order: `fire <path> <to>`, `take <id>`, `stop <id>`, `start <id>`.
    calls: Vec<String>,
    /// What `take_kept` gives.
    kept: Vec<(String, Result<crate::value::Json, String>)>,
    /// A mod whose `dev.reloading` listener faults it out.
    faults_on_reloading: Option<String>,
    /// Mods stopped by their faults, waiting for the reap.
    faulted: Vec<String>,
}

impl ScriptHost for Scripts {
    fn start(&mut self, _: &MainThread, _: &mut Services, m: &ScriptMod) -> Result<(), StartError> {
        if self.fail.as_deref() == Some(m.id.as_str()) {
            return Err(StartError("its entry threw".into()));
        }
        self.started.push(m.id.to_string());
        self.calls.push(format!("start {}", m.id));
        self.faulted.retain(|f| f != m.id.as_str());
        Ok(())
    }
    fn frame_begin(&mut self, _: &MainThread, _: u64) {}
    fn fire(&mut self, _: &MainThread, _: &mut Services, event: u16, _: &Value, to: Option<&ModId>) {
        self.fired.push((event, to.map(ToString::to_string)));
        let path = crate::bindings::EVENTS[usize::from(event)].path;
        if matches!(path, "dev.reloading" | "lifecycle.stopping") {
            let to = to.map_or("all", ModId::as_str);
            self.calls.push(format!("fire {path} {to}"));
            if path == "dev.reloading" && self.faults_on_reloading.as_deref() == Some(to) {
                self.faulted.push(to.to_owned());
                self.reap.push((ModId::new(to), "its listener threw 3 times".to_owned()));
            }
        }
    }
    fn settle(&mut self, _: &MainThread, _: &mut Services) {}
    fn frame_end(&mut self, _: &MainThread) {}
    fn stop(&mut self, _: &MainThread, id: &ModId, why: &str) {
        self.stopped.push(id.to_string());
        self.calls.push(format!("stop {id}"));
        self.reap.push((id.clone(), why.to_owned()));
    }
    fn reap(&mut self, _: &MainThread) -> Vec<(ModId, String)> {
        std::mem::take(&mut self.reap)
    }
    fn take_kept(&mut self, id: &ModId) -> Vec<(String, Result<crate::value::Json, String>)> {
        self.calls.push(format!("take {id}"));
        std::mem::take(&mut self.kept)
    }
    fn stopped(&self, id: &ModId) -> bool {
        self.faulted.iter().any(|f| f == id.as_str())
    }
}

fn no_switch(_: &str) -> Option<String> {
    None
}

fn confined() -> bool {
    true
}

fn config(disk: &Arc<MemDisk>, native: Vec<ModCtor>) -> LoaderConfig {
    LoaderConfig {
        disk: Arc::clone(disk) as Arc<dyn Disk>,
        packages: Arc::new(NoPackages),
        options: Arc::new(MemOptions::default()),
        game_dir: "/g".into(),
        mods_dir: "/g/mods".into(),
        list_path: "/u/mods.json".into(),
        cache_dir: "/g/modcache".into(),
        longshot: Some(Version::new(0, 9, 0)),
        api: (0, 3),
        game_build: None,
        features: Vec::new(),
        system_table: SystemTable::default(),
        native,
        safe_start: false,
        own_list: false,
        switch: no_switch,
        confined,
    }
}

fn script_mod(id: &str, perms: &str) -> String {
    format!(
        "{{\"id\":\"{id}\",\"name\":\"{id}\",\"version\":\"1.0.0\",\"api\":\"0.3\",\"runtime\":\"js\",\"entry\":\"main.js\",\
         \"permissions\":[{perms}]}}"
    )
}

/// The services as they are with the Mods tab drawing the permission prompt.
fn prompting(services: &Services) {
    use crate::services::host::{Drawn, Hosts};
    services.set_hosts(Hosts { drawn: Drawn { prompts: true, ..Drawn::default() }, ..Hosts::default() });
}

#[test]
fn rows_follow_the_list_and_scripts_start_one_a_frame() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", "\"storage\""));
    disk.put("/g/mods/a/lib/mod.json", script_mod("a/lib", ""));
    disk.put("/g/mods/grass/romfs/x.bin", "x");
    disk.put("/g/mods/elsewhere/mod.json", script_mod("b/other", "")); // (directly in mods/: any id)
    disk.put("/g/mods/c/wrong/mod.json", script_mod("c/right", "")); // (misplaced)
    disk.put(
        "/u/mods.json",
        "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true,\"granted\":[\"storage\"]},{\"id\":\"a/lib\",\"enabled\":true}],\"later\":1}",
    );
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    let ids: Vec<&str> = l.rows().iter().map(|r| r.id.as_str()).collect();
    assert_eq!(ids, ["a/hud", "a/lib", "b/other", "local/c/wrong", "local/grass"]);
    let state = |l: &Loader, id: &str| l.rows()[l.row(id).unwrap()].state;
    assert_eq!(state(&l, "a/hud"), State::Pending);
    assert_eq!(state(&l, "b/other"), State::Off, "a manifest mod the list does not name is off");
    assert_eq!(state(&l, "local/c/wrong"), State::Broken);
    assert!(l.loads("local/grass"));
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.started, ["a/hud", "a/lib"], "in load order, one a frame");
    assert_eq!(state(&l, "a/hud"), State::Running);
    let snap = l.tab().snapshot(false);
    assert_eq!(snap.rows.len(), 5);
    assert_eq!(snap.rows[0].note, "Running.");
}

#[test]
fn a_mod_without_its_grant_waits_and_the_prompt_asks() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", "\"storage\""));
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true}]}");
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    prompting(&services);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    let r = &l.rows()[0];
    assert_eq!(r.state, State::Waits);
    assert!(r.why.starts_with("it waits for the player to grant: storage."), "{}", r.why);
    let prompt = l.tab().snapshot(false).prompt.clone().expect("the game asks");
    assert_eq!(prompt.mod_id, "a/hud");
    services.perms.borrow().answer(prompt.serial, true);
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.started, ["a/hud"]);
    let written = disk.text("/u/mods.json").unwrap();
    assert!(written.contains("\"granted\": [\"storage\"]"), "{written}");
}

/// The renderer in this build draws no permission prompt: a mod that lacks a grant waits, saying where to grant it,
/// and no prompt waits for an answer that cannot come.
#[test]
fn with_no_prompt_drawn_a_mod_without_its_grant_says_where_to_grant_it() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", "\"storage\""));
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true}]}");
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    let r = &l.rows()[0];
    assert_eq!(r.state, State::Waits);
    assert!(r.why.contains("cannot ask"), "{}", r.why);
    assert!(r.why.contains("\"granted\": [\"storage\"]"), "{}", r.why);
    assert!(l.tab().snapshot(false).prompt.is_none(), "no prompt waits for an answer that cannot come");
}

#[test]
fn a_switch_in_the_tab_keeps_what_the_file_holds() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/grass/romfs/x.bin", "x");
    disk.put("/g/mods/trees/romfs/y.bin", "y");
    disk.put(
        "/u/mods.json",
        "{\"mods\":[{\"id\":\"gone/away\",\"x\":[1]},{\"id\":\"local/trees\",\"enabled\":true}],\"keep\":true}",
    );
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    l.tab().edit(Edit::Switch { id: "local/trees".into(), on: false });
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    let text = disk.text("/u/mods.json").unwrap();
    assert_eq!(
        text,
        "{\n  \"mods\": [\n    { \"id\": \"gone/away\", \"enabled\": true, \"x\": [1] },\n    { \"id\": \"local/trees\", \
         \"enabled\": false },\n    { \"id\": \"local/grass\", \"enabled\": true }\n  ],\n  \"keep\": true\n}\n"
    );
    assert_eq!(l.tab().snapshot(false).edits, 1);
}

struct Clock {
    manifest: Manifest,
}

impl Mod for Clock {
    fn manifest(&self) -> &Manifest {
        &self.manifest
    }
    fn start(&mut self, _cx: &mut ModCx<'_>) -> Result<(), ModError> {
        Ok(())
    }
}

fn clock() -> Box<dyn Mod> {
    Box::new(Clock {
        manifest: Manifest {
            id: Cow::Borrowed("system/clock"),
            name: Cow::Borrowed("Clock"),
            version: Cow::Borrowed("1.0.0"),
            permissions: Cow::Borrowed(&["state.read"]),
            sites: Cow::Borrowed(&[]),
            settings: Cow::Borrowed(&[]),
            enabled: Enabled::Always,
            required: false,
            legacy_switch: Some(Cow::Borrowed("clock_on")),
        },
    })
}

#[test]
fn native_system_mods_come_first_and_their_legacy_switch_carries_over_once() {
    let disk = Arc::new(MemDisk::new());
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    disk.make_dirs(Path::new("/u"));
    let mut cfg = config(&disk, vec![clock as ModCtor]);
    cfg.options = Arc::new(MemOptions::with(&[("clock_on", "0")]));
    let mut l = Loader::new(cfg);
    l.start(&main, &mut services);
    assert_eq!(l.rows()[0].id, "system/clock");
    assert!(!l.rows()[0].enabled, "the options line said off");
    let text = disk.text("/u/mods.json").unwrap();
    assert!(text.contains("{ \"id\": \"system/clock\", \"enabled\": false }"), "{text}");
}

#[test]
fn a_native_system_mod_starts_at_the_first_frame() {
    let disk = Arc::new(MemDisk::new());
    disk.make_dirs(Path::new("/u"));
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, vec![clock as ModCtor]));
    l.start(&main, &mut services);
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.rows()[0].state, State::Running);
    assert!(s.started.is_empty(), "never through the script host");
    l.tab().edit(Edit::Switch { id: "system/clock".into(), on: false });
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.rows()[0].state, State::Off, "a system mod's switch takes effect at once");
}

#[test]
fn folders_and_their_ids() {
    assert!(folder_matches("hd-grass", "mooki/hd-grass"));
    assert!(folder_matches("mooki/hd-grass", "mooki/hd-grass"));
    assert!(folder_matches("contents/x/mooki/hd-grass", "mooki/hd-grass"));
    assert!(!folder_matches("other/hd-grass", "mooki/hd-grass"));
    assert!(!folder_matches("xmooki/hd-grass", "mooki/hd-grass"));
    assert_eq!(list_path(Path::new("/g"), Some(Path::new("/u/longshot_options.ini")), None), Path::new("/u/mods.json"));
    assert_eq!(list_path(Path::new("/g"), None, Some("/l/inst.json")), Path::new("/l/inst.json"));
}

fn files_mod(disk: &MemDisk, name: &str) {
    disk.put(format!("/g/mods/{name}/romfs/x.bin"), "x");
}

#[test]
fn the_scan_needs_no_services_and_the_start_prepares_what_it_chose() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", "\"storage\""));
    files_mod(&disk, "grass");
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true,\"granted\":[\"storage\"]}]}");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let snap = l.tab().snapshot(false);
    assert_eq!(snap.rows.len(), 2, "the tab has rows before the first frame");
    assert_eq!(snap.rows[0].id, "a/hud");
    assert_eq!(snap.changed, 0);
    assert!(snap.rows[0].page.as_ref().is_some_and(|p| p.permissions.is_empty()), "no service yet: no permission rows");
    assert_eq!(l.rows()[0].state, State::Pending);
    assert!(l.loads("local/grass"));
    l.scan(); // (once: a second call does nothing)
    assert_eq!(l.rows().len(), 2);
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    l.start(&main, &mut services);
    assert_eq!(l.rows()[0].state, State::Pending, "granted: it starts at the next frames");
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.started, ["a/hud"]);
}

#[test]
fn the_game_folders_list_is_carried_into_the_user_folder_once() {
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "grass");
    disk.make_dirs(Path::new("/u"));
    let text = "{\"mods\":[{\"id\":\"local/grass\",\"enabled\":false}]}";
    disk.put("/g/mods.json", text);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    assert_eq!(disk.text("/u/mods.json").as_deref(), Some(text));
    assert_eq!(disk.text("/g/mods.json").as_deref(), Some(text), "the game folder's copy is left as it is");
    assert!(!l.rows()[0].enabled, "and its switches are read");
    // (the note tells a build where the list is now)
    assert_eq!(disk.text("/g/modcache/mods_json.txt").as_deref(), Some("/u/mods.json\n"));
}

#[test]
fn a_list_of_the_runs_own_carries_nothing_and_leaves_the_note() {
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "grass");
    disk.make_dirs(Path::new("/u"));
    disk.put("/g/mods.json", "{\"mods\":[]}");
    disk.put("/g/modcache/mods_json.txt", "/elsewhere/mods.json\n");
    let mut cfg = config(&disk, Vec::new());
    cfg.own_list = true;
    let mut l = Loader::new(cfg);
    l.scan();
    assert!(disk.get("/u/mods.json").is_none());
    assert_eq!(disk.text("/g/modcache/mods_json.txt").as_deref(), Some("/elsewhere/mods.json\n"));
}

#[test]
fn a_game_folder_that_is_not_a_list_is_not_carried() {
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "grass");
    disk.make_dirs(Path::new("/u"));
    disk.put("/g/mods.json", "not json");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    assert!(disk.get("/u/mods.json").is_none());
}

#[test]
fn the_note_goes_when_the_list_is_the_game_folders_or_not_there() {
    let disk = Arc::new(MemDisk::new());
    disk.make_dirs(Path::new("/g/mods"));
    disk.put("/g/modcache/mods_json.txt", "/u/mods.json\n");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    assert!(disk.get("/g/modcache/mods_json.txt").is_none(), "no list yet: nothing to name");
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "grass");
    disk.put("/g/mods.json", "{\"mods\":[]}");
    disk.put("/g/modcache/mods_json.txt", "/u/mods.json\n");
    let mut cfg = config(&disk, Vec::new());
    cfg.list_path = "/g/mods.json".into();
    let mut l = Loader::new(cfg);
    l.scan();
    assert!(disk.get("/g/modcache/mods_json.txt").is_none(), "the list is beside the game");
}

#[test]
fn the_old_list_is_never_read() {
    // (mods.json is the only list: longshot_mods.txt, the list of builds before it, is read by neither the game nor the
    // build, and left as it is)
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "a");
    disk.make_dirs(Path::new("/u"));
    disk.put("/g/longshot_mods.txt", "off a\n");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    assert!(l.rows()[0].enabled);
    assert!(disk.get("/u/mods.json").is_none());
    assert!(disk.get("/g/longshot_mods.txt").is_some());
}

#[test]
fn a_change_of_the_order_or_a_switch_asks_for_a_restart_until_it_is_undone() {
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "a");
    files_mod(&disk, "b");
    disk.make_dirs(Path::new("/u"));
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    let mut s = Scripts::default();
    assert_eq!(l.changed(), 0);
    l.tab().edit(Edit::Switch { id: "local/a".into(), on: false });
    l.frame(&main, &mut services, &mut s);
    assert_ne!(l.tab().snapshot(false).changed, 0);
    l.tab().edit(Edit::Switch { id: "local/a".into(), on: true });
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.tab().snapshot(false).changed, 0);
    l.tab().edit(Edit::Move { id: "local/b".into(), up: true });
    l.frame(&main, &mut services, &mut s);
    assert_ne!(l.changed(), 0);
}

#[test]
fn no_mods_folder_publishes_an_empty_tab() {
    let disk = Arc::new(MemDisk::new());
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let snap = l.tab().snapshot(false);
    assert!(snap.rows.is_empty());
    assert_eq!(snap.changed, 0);
    assert!(disk.get("/g/modcache/mods_json.txt").is_none(), "nothing written into the game folder");
}

/// The builder writes `exefs_patches.txt` (game-files' `list_text`); the loader reads that writer's own lines as the
/// hand-made list above.
#[test]
fn exefs_patches_from_the_builders_own_writer() {
    use game_files::patches::{Kind, PatchFile, fnv32 as builder_fnv, list_text};
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/fps/exefs/a.ips", "AAAA");
    disk.put("/g/mods/fps/exefs/b.pchtxt", "BBBB");
    disk.put("/g/mods/fps/exefs/c.IPS", "CCCC");
    let file = |m: &str, f: &str, data: &str, kind, note: &str| PatchFile {
        mod_name: m.into(),
        file: f.into(),
        hash: format!("{:08x}", builder_fnv(data.as_bytes())),
        kind,
        note: note.into(),
        on: true,
        writes: Vec::new(),
    };
    let files = [
        file("fps", "a.ips", "AAAA", Kind::Code, ""),
        file("fps", "b.pchtxt", "BBBB", Kind::Unsupported, "a write falls outside main"),
    ];
    disk.put("/g/exefs_patches.txt", list_text(&files));
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let fps = &l.rows()[l.row("local/fps").unwrap()];
    assert_eq!(
        fps.exefs,
        Some(Exefs { files: 3, built: 1, waiting: 1, other: 0, bad: 1, note: "a write falls outside main".into() })
    );
}

/// The builder orders the mods it builds in by mods.json (game-files' `parse_list`) and the game reads the same file
/// (`ModsList::parse`): one rule, so a list one takes the other takes, with the same ids and switches.
#[test]
fn the_builder_and_the_game_read_mods_json_by_one_rule() {
    let cases: [&[u8]; 16] = [
        br#"{"mods":[{"id":"a"},{"id":"b","enabled":false}]}"#,
        br#"{"mods":[],"cheats":{}}"#,
        br#"{}"#,
        br#"[]"#,
        br#"{"mods":{}}"#,
        br#"{"mods":[1]}"#,
        br#"{"mods":[{"enabled":true}]}"#,
        br#"{"mods":[{"id":"a","id":"b"}]}"#,
        br#"{"mods":[{"id":"a","enabled":1}]}"#,
        br#"{"mods":[{"id":"a","enabled":true,"enabled":false}]}"#,
        br#"{"mods":[],"mods":[]}"#,
        br#"{"cheats":[]}"#,
        br#"{"cheats":{},"cheats":{}}"#,
        br#"{"mods":[{"id":7}]}"#,
        b"{\"mods\":[{\"id\":\"\xff\"}]}",
        br#"{"mods":[{"id":"a","x":[[[]]]}],"other":1} "#,
    ];
    for raw in cases {
        let builder = game_files::patches::parse_list(raw);
        let game = super::list::ModsList::parse(raw)
            .map(|l| l.mods.into_iter().map(|m| (m.id, m.enabled)).collect::<Vec<_>>());
        assert_eq!(builder.is_ok(), game.is_ok(), "{}: {builder:?} / {game:?}", String::from_utf8_lossy(raw));
        if let (Ok(b), Ok(g)) = (builder, game) {
            assert_eq!(b, g, "{}", String::from_utf8_lossy(raw));
        }
    }
}

#[test]
fn exefs_patches_against_the_builds_list() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/fps/exefs/a.ips", "AAAA");
    disk.put("/g/mods/fps/exefs/b.pchtxt", "BBBB");
    disk.put("/g/mods/fps/exefs/c.IPS", "CCCC");
    disk.put("/g/mods/fps/exefs/readme.txt", "not a patch");
    disk.put("/g/mods/old/exefs/x.ips", "XXXX");
    let line = |m: &str, f: &str, data: &str, kind: &str, note: &str| {
        format!("{m}\t{f}\t{:08x}\t{kind}\t{note}\n", fnv32(data.as_bytes()))
    };
    let list = format!(
        "# The mods' ExeFS patch files this game was built with\n{}{}{}{}",
        line("fps", "a.ips", "AAAA", "code", ""),
        line("fps", "b.pchtxt", "BBBB", "unsupported", "a write falls outside main"),
        line("old", "x.ips", "XXXX", "data", ""),
        line("gone", "y.ips", "YYYY", "code", ""),
    );
    disk.put("/g/exefs_patches.txt", list);
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"local/old\",\"enabled\":false}]}");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let fps = &l.rows()[l.row("local/fps").unwrap()];
    assert_eq!(
        fps.exefs,
        Some(Exefs { files: 3, built: 1, waiting: 1, other: 0, bad: 1, note: "a write falls outside main".into() })
    );
    let services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let (detail, note) = l.texts(l.row("local/fps").unwrap(), Some(&services));
    assert_eq!(detail, "A mod of the emulators' layout: ExeFS: 3 patch files, some built into the game.");
    assert_eq!(
        note,
        "1 ExeFS patch file is not in the game yet: build the game again (Longshot Builder) to apply it. ExeFS: a write falls outside main."
    );
    let (_, note) = l.texts(l.row("local/old").unwrap(), None);
    assert_eq!(note, "Its ExeFS patches stay in the game until it is built again.");
}

#[test]
fn exefs_notes() {
    let e = Exefs { files: 2, built: 0, waiting: 2, other: 0, bad: 0, note: String::new() };
    assert_eq!(exefs_note(&e, false), "Its ExeFS patches are not applied while it is off. ");
    assert!(exefs_note(&e, true).starts_with("2 ExeFS patch files are not in the game yet"));
    let e = Exefs { files: 3, built: 0, waiting: 0, other: 3, bad: 0, note: String::new() };
    assert_eq!(exefs_note(&e, true), "3 ExeFS patch files are for another game version. ");
    assert_eq!(fnv32(b""), 0x811C_9DC5);
}

#[test]
fn a_mods_own_sites_wait_for_the_players_yes_then_for_a_build() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hook/mod.json", script_mod("a/hook", ""));
    disk.put("/g/mods/a/hook/sites.toml", "[sites.one]\n");
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"a/hook\",\"enabled\":true}]}");
    let hash = format!("sha256:{}", crate::system::hex(&crate::system::sha256(b"[sites.one]\n")));
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    assert_eq!(l.rows()[0].state, State::Held);
    assert!(!l.rows()[0].live, "its code is the start's");
    let row = l.tab().snapshot(false).rows[0].clone();
    assert!(row.asks && !row.build);
    assert!(row.warning.contains("a/hook brings code of its own"), "{}", row.warning);
    l.tab().edit(Edit::Accept { id: "a/hook".into() });
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    let trust = disk.text("/u/mods-trust.json").expect("the yes is kept");
    assert!(trust.contains(&hash), "{trust}");
    let row = l.tab().snapshot(false).rows[0].clone();
    assert!(!row.asks && row.build && row.warning.is_empty());
    assert!(s.started.is_empty(), "held until the game is built with its sites");
    // (the next start, after a build that took its sites as they are)
    disk.put(
        "/g/mod_sites.txt",
        format!("# mod_sites.txt 2: test\na/hook\t{hash}\tone\t3\tworker\tevent\tafter\t0\t-\t-\t-\t\n"),
    );
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    assert_eq!(l.rows()[0].state, State::Pending);
    let row = l.tab().snapshot(false).rows[0].clone();
    assert!(!row.asks && !row.build);
}

#[test]
fn the_prompts_answer_is_an_edit_made_at_the_next_frame() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", "\"storage\""));
    disk.put("/u/mods.json", "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true}]}");
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    prompting(&services);
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.start(&main, &mut services);
    let serial = l.tab().snapshot(false).prompt.clone().expect("the game asks").serial;
    l.tab().edit(Edit::Answer { serial: serial + 1, allow: true }); // (not the one waiting: ignored)
    l.tab().edit(Edit::Answer { serial, allow: true });
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.started, ["a/hud"]);
}

#[test]
fn the_starts_layers_follow_the_list_and_leave_out_links() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/a/romfs/UI/x.bin", "a's");
    disk.put("/g/mods/a/romfs/UI/only_a.bin", "a");
    disk.put("/g/mods/b/romfs/UI/x.bin", "b's");
    disk.put_link("/g/mods/b/romfs/up");
    disk.put("/g/mods/off/romfs/UI/x.bin", "off");
    disk.put(
        "/u/mods.json",
        "{\"mods\":[{\"id\":\"local/b\"},{\"id\":\"local/a\"},{\"id\":\"local/off\",\"enabled\":false}]}",
    );
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let layers = content::layers::Layers::new();
    assert_eq!(l.publish_layers(&layers, None), 3, "a's two and b's one; not the link, not the mod that is off");
    let table = layers.live();
    let x = table.find(&content::layers::key("UI/x.bin")).unwrap();
    assert_eq!(x.served(), Some(Path::new("/g/mods/a/romfs/UI/x.bin")), "the mod lower in the list wins");
    assert_eq!(x.copies().len(), 2);
    assert_eq!(x.top().unwrap().size, 3);
    assert!(table.find("up").is_none());
    assert!(table.find("ui").unwrap().is_dir());
}

#[test]
fn no_romfs_publishes_nothing() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/fps/exefs/a.ips", "AAAA");
    let mut l = Loader::new(config(&disk, Vec::new()));
    l.scan();
    let layers = content::layers::Layers::new();
    assert_eq!(l.publish_layers(&layers, None), 0);
    assert!(layers.live().is_empty());
}

#[test]
fn safe_start_finds_no_players_mod_and_writes_nothing() {
    let disk = Arc::new(MemDisk::new());
    files_mod(&disk, "grass");
    disk.make_dirs(Path::new("/u"));
    let mut cfg = config(&disk, vec![clock as ModCtor]);
    cfg.options = Arc::new(MemOptions::with(&[("clock_on", "0")]));
    cfg.safe_start = true;
    let mut l = Loader::new(cfg);
    l.scan();
    let ids: Vec<&str> = l.rows().iter().map(|r| r.id.as_str()).collect();
    assert_eq!(ids, ["system/clock"], "an always system mod alone");
    assert!(!l.rows()[0].enabled, "its legacy switch read");
    assert!(disk.get("/u/mods.json").is_none(), "read again at the next start, never written");
}

fn one_mod_tested(name: &str) -> Option<String> {
    match name {
        "HOS_MOD_TESTS" => Some("/g/mods/hud".into()),
        "HOS_MOD_TESTS_ONLY" => Some("hud".into()),
        _ => None,
    }
}

#[test]
fn a_test_run_of_one_mod_tests_its_folder_alone_on_and_granted() {
    let disk = Arc::new(MemDisk::new());
    disk.put("/g/mods/hud/mod.json", script_mod("a/hud", "\"storage\""));
    disk.put("/g/mods/other/mod.json", script_mod("b/other", ""));
    disk.put("/u/mods.json", "{\"mods\":[]}");
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(&disk) as Arc<dyn Disk>);
    let mut l = Loader::new(LoaderConfig { switch: one_mod_tested, ..config(&disk, Vec::new()) });
    assert!(l.tests_on());
    l.start(&main, &mut services);
    let ids: Vec<&str> = l.rows().iter().map(|r| r.id.as_str()).collect();
    assert_eq!(ids, ["a/hud"], "only the folder tested is looked at");
    assert_eq!(l.test_row(0), TestRow::Starting, "on, though the list does not name it, and granted storage");
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.test_row(0), TestRow::Started { id: "a/hud".into(), root: "/g/mods/hud".into() });
    assert_eq!(l.test_row(1), TestRow::End);
}

// ---- hot reload

/// A folder script mod `a/hud` running after two frames, with the services and the script host.
fn running_hud(disk: &Arc<MemDisk>) -> (MainThread, Services, Loader, Scripts) {
    disk.put("/g/mods/a/hud/mod.json", script_mod("a/hud", ""));
    disk.put("/g/mods/grass/romfs/x.bin", "x");
    disk.put(
        "/u/mods.json",
        "{\"mods\":[{\"id\":\"a/hud\",\"enabled\":true},{\"id\":\"local/grass\",\"enabled\":true}]}",
    );
    let main = MainThread::for_tests();
    let mut services = Services::for_tests(Arc::clone(disk) as Arc<dyn Disk>);
    let mut l = Loader::new(config(disk, Vec::new()));
    l.start(&main, &mut services);
    let mut s = Scripts::default();
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.rows()[l.row("a/hud").unwrap()].state, State::Running);
    s.calls.clear();
    (main, services, l, s)
}

#[test]
fn a_reload_tells_the_mod_takes_its_values_stops_it_and_starts_it_next_frame() {
    host_sys::fake::reset();
    let disk = Arc::new(MemDisk::new());
    let (main, mut services, mut l, mut s) = running_hud(&disk);
    s.kept = vec![
        ("count".into(), Ok(crate::value::Json::parse("{\"n\":3}").unwrap())),
        ("socket".into(), Err("the value.s is a function".into())),
    ];
    assert_eq!(l.watch().request("a/hud"), Ok(()));
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.calls, ["fire dev.reloading a/hud", "take a/hud", "stop a/hud"], "no lifecycle.stopping at a reload");
    let i = l.row("a/hud").unwrap();
    assert_eq!(l.rows()[i].state, State::Pending, "the reap of the old instance is not a stop");
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.calls.last().map(String::as_str), Some("start a/hud"), "a new instance at the next frame");
    assert_eq!(l.rows()[i].state, State::Running);
    assert_eq!(s.started, ["a/hud", "a/hud"]);
    let lines: Vec<String> = host_sys::fake::log_lines().into_iter().map(|(_, t)| t).collect();
    assert!(lines.iter().any(|t| t == "script runtime: a/hud: reloading (asked for)"), "{lines:?}");
    assert!(lines.iter().any(|t| t.contains("dev.keep(\"socket\") is not kept across the reload")), "{lines:?}");
}

#[test]
fn a_mod_that_faults_in_its_reloading_listener_stays_stopped_until_asked_again() {
    let disk = Arc::new(MemDisk::new());
    let (main, mut services, mut l, mut s) = running_hud(&disk);
    s.faults_on_reloading = Some("a/hud".into());
    l.watch().request("a/hud").unwrap();
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.calls, ["fire dev.reloading a/hud"], "neither its values taken nor stopped again");
    let i = l.row("a/hud").unwrap();
    assert_eq!(l.rows()[i].state, State::Stopped);
    // (its folder is still watched: the next reload starts it again)
    s.faults_on_reloading = None;
    l.watch().request("a/hud").unwrap();
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.rows()[i].state, State::Running);
    assert_eq!(s.started, ["a/hud", "a/hud"]);
}

#[test]
fn only_a_folder_script_mod_can_be_reloaded() {
    let disk = Arc::new(MemDisk::new());
    let (_main, _services, l, _s) = running_hud(&disk);
    let w = l.watch();
    assert!(w.has("a/hud"));
    assert_eq!(w.request("local/grass"), Err(crate::watch::RequestError::NotWatched("local/grass".into())));
    assert!(w.request("no/such").is_err());
}

#[test]
fn a_mod_turned_off_is_watched_no_more() {
    let disk = Arc::new(MemDisk::new());
    let (main, mut services, mut l, mut s) = running_hud(&disk);
    l.tab().edit(Edit::Switch { id: "a/hud".into(), on: false });
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(l.rows()[l.row("a/hud").unwrap()].state, State::Off);
    assert!(!l.watch().has("a/hud"));
}

#[test]
fn shift_f8_reloads_every_watched_folder_mod_once_a_press() {
    host_sys::fake::reset();
    let disk = Arc::new(MemDisk::new());
    let (main, mut services, mut l, mut s) = running_hud(&disk);
    host_sys::fake::set_key("F8", true);
    host_sys::fake::set_key("Shift", true);
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    l.frame(&main, &mut services, &mut s);
    assert_eq!(s.calls.iter().filter(|c| *c == "stop a/hud").count(), 1, "held down: one press");
    assert_eq!(s.started, ["a/hud", "a/hud"]);
}
