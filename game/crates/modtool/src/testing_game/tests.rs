//! `mod test` on made-up mods: the harness (a test passing and failing, the filter, a throw, a mod that faults, a mod
//! that does not start, the JSON), the fake game's setup (a map, Link, flags, settings, permissions) and the mod's UI
//! as the test reads it; and every example mod's own tests.

use std::path::PathBuf;

use super::*;
use crate::cx::OutputMode;
use crate::testing::{FakeBuilder, Scratch};

const MANIFEST: &str = r#"{ "id": "local/t", "name": "T", "version": "0.1.0", "api": "0.1", "runtime": "js",
  "entry": "src/main.js", "permissions": ["state.read", "ui.hud"],
  "settings": [{ "id": "warn_at", "type": "slider", "label": "Warn at", "min": 1, "max": 10, "step": 1, "default": 1 }] }"#;

/// A mod made of `main` (src/main.js) and one test file (test/t.test.js).
fn a_mod(name: &str, main: &str, tests: &str) -> Scratch {
    let s = Scratch::new(name);
    s.write("mod.json", MANIFEST);
    s.write("src/main.js", main);
    s.write("test/t.test.js", tests);
    s
}

fn run_dir(s: &Scratch, filter: Option<&str>) -> Run {
    run(s.path(), filter, false, &mut |_| {}).expect("a run")
}

fn status_of<'a>(r: &'a Run, name: &str) -> &'a TestResult {
    r.tests.iter().find(|t| t.name == name).unwrap_or_else(|| panic!("no test {name}: {r:#?}"))
}

const HEARTS: &str = r#"
import { update } from "longshot/game";
import player from "longshot/player";
import log from "longshot/log";
let last = null;
update.on(() => {
  const p = player.state();
  if (!p) { last = null; return; }
  if (p.life !== last) { log.info(`hearts: ${p.life / 4} / ${p.maxLife / 4}`); last = p.life; }
});
"#;

#[test]
fn a_passing_and_a_failing_test_each_in_a_game_of_its_own() {
    let s = a_mod(
        "pass-fail",
        HEARTS,
        r#"export default {
  "logs the hearts": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 12, maxLife: 12 });
    await game.frames(3);
    game.setPlayer({ life: 10 });
    await game.frames(3);
    assert.deepEqual(game.logs.map((l) => l.text), ["hearts: 3 / 3", "hearts: 2.5 / 3"]);
  },
  "fails": async (game, assert) => {
    await game.frames(1);
    assert.equal(game.logs.length, 1, "nothing logged on the title screen");
  },
  "a fresh game": async (game, assert) => {
    assert.equal(game.started, false);
    await game.frames(2);
    assert.deepEqual(game.logs, []);
    assert.equal(game.player(), null);
    assert.equal(game.state().mode, "title");
  },
};"#,
    );
    let r = run_dir(&s, None);
    assert_eq!(r.id, "local/t");
    assert_eq!(r.tests.len(), 3, "{r:#?}");
    assert_eq!(status_of(&r, "logs the hearts").status, Status::Passed, "{r:#?}");
    let f = status_of(&r, "fails");
    assert_eq!(f.status, Status::Failed);
    assert!(f.message.contains("nothing logged on the title screen"), "{f:?}");
    assert_eq!(status_of(&r, "a fresh game").status, Status::Passed, "{r:#?}");
    assert_eq!(r.counts(), (2, 1, 0));
}

#[test]
fn the_filter_keeps_the_tests_whose_name_holds_it() {
    let s = a_mod(
        "filter",
        "",
        r#"export default { "one a": (game, assert) => {}, "two": (game, assert) => {}, "one b": () => {} };"#,
    );
    let r = run_dir(&s, Some("one"));
    let names: Vec<&str> = r.tests.iter().map(|t| t.name.as_str()).collect();
    assert_eq!(names, ["one a", "one b"]);
    assert!(run_dir(&s, Some("nothing")).tests.is_empty());
}

#[test]
fn a_test_that_throws_and_one_skipped() {
    let s = a_mod(
        "throws",
        "",
        r#"export default {
  "throws": async () => { throw new TypeError("no such thing"); },
  "skipped": { skip: "not today", run: () => {} },
  "real game only": { game: true, run: () => { throw new Error("ran"); } },
  "says why": (game) => game.skip("the build lacks it"),
};"#,
    );
    let r = run_dir(&s, None);
    let t = status_of(&r, "throws");
    assert_eq!(t.status, Status::Error);
    assert!(t.message.starts_with("TypeError: no such thing"), "{t:?}");
    assert_eq!(status_of(&r, "skipped").status, Status::Skipped);
    assert_eq!(status_of(&r, "skipped").message, "not today");
    assert_eq!(status_of(&r, "real game only").status, Status::Skipped);
    assert_eq!(status_of(&r, "says why").message, "the build lacks it");
}

#[test]
fn a_mod_that_faults_and_one_that_does_not_start() {
    let s = a_mod(
        "faults",
        r#"import { update } from "longshot/game";
update.on(() => { throw new RangeError("out of range"); });"#,
        r#"export default {
  "its faults are seen": async (game, assert) => {
    await assert.rejects(game.frames(2), /the mod threw in game\.update at frame 1: RangeError: out of range/);
    assert.equal(game.faults.length, 1, JSON.stringify(game.faults));
    assert.equal(game.faults[0].name, "RangeError");
    assert.match(game.faults[0].message, /out of range/);
  },
  "a start refused": async (game, assert) => {
    game.revoke("state.read");
    await assert.rejects(game.start(), /PermissionError/);
  },
};"#,
    );
    let r = run_dir(&s, None);
    assert_eq!(status_of(&r, "its faults are seen").status, Status::Passed, "{r:#?}");
    assert_eq!(status_of(&r, "a start refused").status, Status::Passed, "{r:#?}");
}

#[test]
fn flags_settings_and_the_ui_as_the_mod_wrote_it() {
    let s = a_mod(
        "ui",
        r#"import { update } from "longshot/game";
import player from "longshot/player";
import { Text, mount, styles, useGame, useSetting } from "longshot/ui";
import { jsx } from "longshot/ui/jsx-runtime";
const s = styles({ ok: { color: "$ink" }, low: { color: "$danger" } });
function Hearts() {
  const life = useGame(() => player.state()?.life ?? null);
  const [warnAt] = useSetting("warn_at");
  if (life === null) return null;
  return jsx(Text, { style: life <= warnAt * 4 ? s.low : s.ok, children: `${life / 4} hearts` });
}
mount(jsx(Hearts, {}), { surface: "hud", region: "top-left" });"#,
        r#"export default {
  "the HUD": async (game, assert) => {
    game.enterMap("test-field").setPlayer({ life: 8, maxLife: 12 });
    await game.frames(1);
    assert.equal(game.ui2.text(), "2 hearts");
    assert.deepEqual(game.ui2.look("2 hearts").color, game.ui2.color("$ink"));
    game.setSetting("warn_at", 2);
    await game.frames(2);
    assert.deepEqual(game.ui2.look("2 hearts").color, game.ui2.color("$danger"));
  },
  "flags": async (game, assert) => {
    game.setFlag("Test.Bool", true).setFlag("Test.Int", 7).setFlag("Test.Text", "hello");
    assert.equal(game.flag("Test.Int"), 7);
    assert.equal(game.flag("Test.Text"), "hello");
    assert.equal(game.flag("Test.None"), undefined);
  },
};"#,
    );
    let r = run_dir(&s, None);
    assert_eq!(status_of(&r, "the HUD").status, Status::Passed, "{r:#?}");
    assert_eq!(status_of(&r, "flags").status, Status::Passed, "{r:#?}");
}

#[test]
fn a_test_file_that_does_not_load_is_one_error() {
    let s = a_mod("no-load", "", "export default { oops: () => {} ");
    let r = run_dir(&s, None);
    assert_eq!(r.tests.len(), 1, "{r:#?}");
    assert_eq!(r.tests[0].status, Status::Error);
}

#[test]
fn the_command_prints_each_test_and_its_json_has_each_result() {
    let s = a_mod("json", "", r#"export default { "passes": () => {}, "fails": (g, assert) => assert.equal(1, 2) };"#);
    let dir = s.path().to_string_lossy().into_owned();
    let b = FakeBuilder::new("test-text");
    let (r, text) = b.run(&["test", &dir]);
    assert!(r.is_err(), "a failure fails the command");
    assert!(text.contains("ok - test/t.test.js: passes"), "{text}");
    assert!(text.contains("not ok - test/t.test.js: fails"), "{text}");
    assert!(text.contains("1 passed, 1 failed"), "{text}");
    let mut b = FakeBuilder::new("test-json");
    b.output = OutputMode::Json;
    let (_, text) = b.run(&["test", &dir, "--filter", "pass"]);
    let doc: serde_json::Value = serde_json::from_str(text.trim()).expect("one JSON document");
    assert_eq!(doc["ok"], true, "{doc}");
    let t = &doc["result"]["tests"][0];
    assert_eq!(
        (t["name"].as_str(), t["file"].as_str(), t["ok"].as_bool()),
        (Some("passes"), Some("test/t.test.js"), Some(true))
    );
    assert!(t["error"].is_null() && t["ms"].is_u64());
    assert_eq!(doc["result"]["passed"], 1);
}

#[test]
fn tests_are_found_in_test_tests_and_beside_the_sources() {
    let s = Scratch::new("find");
    for f in ["test/a.test.ts", "test/deep/b.test.js", "tests/c.test.mjs", "src/d.test.ts", "src/main.ts", "test/x.ts"]
    {
        s.write(f, "");
    }
    s.write("test/.hidden/e.test.ts", "");
    s.write("node_modules/f.test.ts", "");
    assert_eq!(find_tests(s.path()), ["src/d.test.ts", "test/a.test.ts", "test/deep/b.test.js", "tests/c.test.mjs"]);
}

#[test]
fn a_write_to_an_actor_is_made_at_its_next_update() {
    let s = Scratch::new("writes");
    s.write(
        "mod.json",
        r#"{ "id": "local/w", "name": "W", "version": "0.1.0", "api": "0.1", "runtime": "js",
  "entry": "src/main.js", "permissions": ["state.read", "actors.read", "actors.write"] }"#,
    );
    s.write("src/main.js", r#"import actors from "longshot/actors";
import log from "longshot/log";
actors.spawned.on((a) => { log.info("spawned " + a.type); try { log.info("set " + a.actor.setLife(3)); } catch (e) { log.info("threw " + e); } });"#);
    s.write(
        "test/t.test.js",
        r#"export default {
  "the write": async (game, assert) => {
    game.enterMap("f").setActor("a", { type: "Enemy_Octorok", life: 8, maxLife: 8 });
    await game.frames(4);
    assert.ok(game.logs.some((l) => l.text === "set true"), JSON.stringify(game.logs));
    assert.deepEqual(game.actorWrites, [{ key: "a", life: 3 }]);
  },
};"#,
    );
    let r = run_dir(&s, None);
    assert_eq!(status_of(&r, "the write").status, Status::Passed, "{r:#?}");
}

/// One example's tests with its log, for a diagnosis: `MT_EXAMPLE=<name> cargo test -p modtool one_example -- --ignored
/// --nocapture`.
#[test]
#[ignore = "a diagnosis: names its example in MT_EXAMPLE"]
fn one_example() {
    let Some(name) = std::env::var_os("MT_EXAMPLE") else { return };
    let r = run(&examples().join(name), None, true, &mut |l| eprintln!("{l}")).expect("a run");
    for t in &r.tests {
        eprintln!("{}", line(t));
    }
}

/// The examples' folder.
fn examples() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../../docs/modding/examples")
}

/// Every example mod's own tests, on the fake game: each must pass.
#[test]
fn every_example_passes_its_tests() {
    let mut failed = Vec::new();
    let mut dirs: Vec<PathBuf> = std::fs::read_dir(examples())
        .expect("the examples")
        .flatten()
        .map(|e| e.path())
        .filter(|p| p.join("mod.json").is_file() && p.join("test").is_dir())
        .collect();
    dirs.sort();
    assert!(dirs.len() >= 30, "the examples: {dirs:?}");
    let mut passed = 0;
    for d in &dirs {
        let name = d.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        match run(d, None, false, &mut |_| {}) {
            Ok(r) => {
                for t in r.tests.iter().filter(|t| t.status.failed()) {
                    failed.push(format!(
                        "{name}: {}: {}: {}",
                        t.file,
                        t.name,
                        t.message.lines().take(8).collect::<Vec<_>>().join(" | ")
                    ));
                }
                passed += r.counts().0;
            }
            Err(e) => failed.push(format!("{name}: {e}")),
        }
    }
    assert!(failed.is_empty(), "{passed} passed, {} failed:\n{}", failed.len(), failed.join("\n"));
}

/// The Insert menu's system mods (TypeScript, `game/mods/menu` and `game/mods/mods-tab`) pass their own tests on the fake
/// game: the menu's parity with the C++ menu's every row, the Mods tab's lines and edits; and the system mods that were
/// Rust (the CRT filter, Colour vision, Area names) theirs: the effects, rows and options lines the Rust mods made.
#[test]
fn the_typescript_system_mods_pass_their_tests() {
    let mods = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../mods");
    for name in ["menu", "mods-tab", "crt", "colour-vision", "area-names"] {
        let r = run(&mods.join(name), None, false, &mut |_| {}).expect("a run");
        let failed: Vec<String> = r
            .tests
            .iter()
            .filter(|t| t.status.failed())
            .map(|t| format!("{name}: {}: {}", t.name, t.message.lines().take(12).collect::<Vec<_>>().join(" | ")))
            .collect();
        assert!(failed.is_empty(), "{}", failed.join("\n"));
        assert!(r.counts().0 >= 5, "{name}: its tests ran: {:?}", r.counts());
    }
}
