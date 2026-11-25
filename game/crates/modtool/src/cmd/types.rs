//! `mod types [folder] [--game]`: the API's types in the mod's folder written again (`types/longshot.d.ts`, the test
//! API's `types/longshot-testing.d.ts`, and the mod's own of them, `types/longshot-env.d.ts`: [`crate::apitypes`]),
//! after a Longshot update or a change of `mod.json`'s `requires` or `settings`. A file that already says the same is
//! left as it is.
//!
//! `--game`: also the types made from the player's own game ([`crate::components`]: its actor components and its
//! behaviour trees' node classes), beside `mod.json`, read where the builder has the game's files (`mod data`'s
//! way). They are the player's alone: never committed or packed.
//!
//! The result (`--output json`): `{"api": "<API version>", "files": [{"file", "written"}]}`, with `--game` also
//! `"game": {"actors", "types", "trees"}`.

use std::ffi::OsString;

use serde_json::json;

use crate::args::Args;
use crate::cx::BuilderCx;
use crate::error::{Error, Result};
use crate::moddir::{self, ModDir};
use crate::out::Out;
use crate::{apitypes, components};

/// Runs `mod types`.
pub(crate) fn run(args: &[OsString], cx: &BuilderCx<'_>, out: &mut Out) -> Result<()> {
    let a = Args::parse("types", args, &["--game"], &[])?;
    let dir = moddir::folder(a.at_most("types", 1)?);
    let m = ModDir::open(&dir)?;
    let mut written = apitypes::write(&dir, m.manifest.as_ref().ok())?;
    for (rel, w) in &written {
        out.line(if *w { format!("wrote {rel}") } else { format!("{rel}: up to date") });
    }
    let mut result = json!({"api": api::bindings::API_VERSION});
    if a.has("--game") {
        let game = game_types(&dir, cx, out, &mut written);
        result["game"] = game?;
    }
    result["files"] = written.iter().map(|(f, w)| json!({"file": f, "written": w})).collect();
    out.result(result);
    match &m.manifest {
        Ok(_) => Ok(()),
        Err(e) => Err(Error::Failed(format!(
            "{}: {e}: {} not written (mod check says more)",
            moddir::MANIFEST,
            apitypes::ENV_FILE
        ))),
    }
}

/// `--game`'s files, from the player's own game: their facts for the result; each file written added to `written`.
fn game_types(
    dir: &std::path::Path,
    cx: &BuilderCx<'_>,
    out: &mut Out,
    written: &mut Vec<(&'static str, bool)>,
) -> Result<serde_json::Value> {
    let romfs = super::data::open_romfs(cx)?;
    let scan = components::scan(romfs.as_ref())?;
    for (rel, text) in
        [(components::DTS_FILE, components::declarations(&scan)), (components::JSON_FILE, components::data(&scan))]
    {
        written.push((rel, apitypes::write_if_changed(dir, rel, &text)?));
    }
    out.line(format!(
        "wrote {} and {}: {} component types of {} actors (your own game's files: never commit or ship them)",
        components::DTS_FILE,
        components::JSON_FILE,
        scan.types.len(),
        scan.actors
    ));
    let (schema, trees) = components::tree_schema(romfs.as_ref())?;
    written.push((components::SCHEMA_FILE, apitypes::write_if_changed(dir, components::SCHEMA_FILE, &schema)?));
    out.line(format!(
        "wrote {}: the node classes a tree's new nodes may be, of {trees} trees (your own game's files: never commit \
         or ship it)",
        components::SCHEMA_FILE
    ));
    Ok(json!({"actors": scan.actors, "types": scan.types.len(), "trees": trees}))
}

#[cfg(test)]
mod tests {
    use content::byml::{Dict, Document, Node};

    use crate::testing::{FakeBuilder, Scratch};

    fn dict(e: Vec<(&str, Node)>) -> Node {
        Node::Dict(Dict::from_entries(e.into_iter().map(|(k, v)| (k.as_bytes().to_vec(), v)).collect()).expect("dict"))
    }

    fn byml(root: Node) -> Vec<u8> {
        Document { big_endian: false, version: 7, root: Some(root) }.write().expect("a document")
    }

    fn s(t: &str) -> Node {
        Node::String(t.as_bytes().to_vec())
    }

    /// A made-up game: one actor pack whose component leads through a work file, and a tree file (not one the tree
    /// model reads: the schema is made of no trees).
    fn fake_game(v: &Scratch) {
        let comp = "Component/LifeParam/Fake.game__component__LifeParam.bgyml";
        let actor = byml(dict(vec![("Components", dict(vec![("LifeRef", s(&format!("?{comp}")))]))]));
        let life = byml(dict(vec![
            ("MaxLife", Node::Int(3)),
            ("Parts", Node::Array(vec![dict(vec![("Name", s("Fake"))])])),
            ("Work", s("Work/Sub/Speed.gyml")),
        ]));
        let speed = byml(dict(vec![("Speed", Node::Float(1.5))]));
        let pack = content::sarc::build(&[
            ("Actor/Fake.engine__actor__ActorParam.bgyml", actor.as_slice()),
            (comp, life.as_slice()),
            ("Sub/Speed.bgyml", speed.as_slice()),
        ])
        .expect("an archive");
        v.write("romfs/Pack/Actor/Fake.pack.zs", build_assets::zs::compress(&pack));
        v.write("romfs/AI/Fake.ainb", "not a tree");
    }

    #[test]
    fn the_game_types_are_made_from_the_players_game() {
        let v = Scratch::new("types-game");
        fake_game(&v);
        v.write(
            "mod/mod.json",
            r#"{"id": "me/t", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "src/main.ts",
                "game": {"builds": ["*"]}}"#,
        );
        let dir = v.path().join("mod").to_string_lossy().into_owned();
        let mut b = FakeBuilder::new("types-game");
        b.version_dir = Some(v.path().to_path_buf());
        let (r, text) = b.run(&["types", &dir, "--game"]);
        assert!(r.is_ok(), "{text}");
        assert!(text.contains("1 component types of 1 actors"), "{text}");
        let d = std::fs::read_to_string(v.path().join("mod/longshot-components.d.ts")).expect("written");
        assert!(d.contains("  readonly \"MaxLife\"?: number | ContentRelative;\n"), "{d}");
        assert!(d.contains("  readonly [path: `Parts/${number}/Name`]: string;\n"), "{d}");
        assert!(d.contains("  readonly \"Work/Speed\"?: number | ContentRelative;\n"), "{d}");
        assert!(d.contains("    readonly LifeRef?: LifeParamPaths;\n    readonly Life?: LifeParamPaths;\n"), "{d}");
        let j: serde_json::Value =
            serde_json::from_slice(&std::fs::read(v.path().join("mod/longshot-components.json")).expect("written"))
                .expect("JSON");
        assert_eq!(j["refs"]["LifeRef"], serde_json::json!(["LifeParam"]));
        let schema = std::fs::read_to_string(v.path().join("mod/longshot-ainb-schema.txt")).expect("written");
        assert!(schema.starts_with("longshot ainb schema 1\nkey -\n"), "{schema}");
        for f in ["longshot-components.d.ts", "longshot-components.json", "longshot-ainb-schema.txt"] {
            assert!(!crate::files::ships(f), "{f} never ships");
        }
        let (r, _) = FakeBuilder::new("types-game-none").run(&["types", &dir, "--game"]);
        assert!(r.is_err(), "no game's files: a failure");
    }

    #[test]
    fn the_types_are_written_and_a_second_run_changes_nothing() {
        let s = Scratch::new("types");
        s.write(
            "mod.json",
            r#"{"id": "me/t", "name": "T", "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "src/main.ts",
                "game": {"builds": ["*"]}, "settings": [{"id": "on", "type": "toggle", "label": "On"}]}"#,
        );
        let dir = s.path().to_string_lossy().into_owned();
        let b = FakeBuilder::new("types");
        let (r, text) = b.run(&["types", &dir]);
        assert!(r.is_ok(), "{text}");
        assert!(text.contains("wrote types/longshot.d.ts") && text.contains("wrote types/longshot-env.d.ts"), "{text}");
        let env = std::fs::read_to_string(s.path().join("types/longshot-env.d.ts")).expect("written");
        assert!(env.contains("\"on\": boolean;"), "{env}");
        let (r, text) = b.run(&["types", &dir]);
        assert!(r.is_ok());
        assert!(text.contains("types/longshot.d.ts: up to date"), "{text}");
    }

    #[test]
    fn a_refused_manifest_still_gets_the_api_types() {
        let s = Scratch::new("types-bad");
        s.write("mod.json", r#"{"id": "Not An Id"}"#);
        let dir = s.path().to_string_lossy().into_owned();
        let (r, _) = FakeBuilder::new("types-bad").run(&["types", &dir]);
        assert!(matches!(r, Err(crate::Error::Failed(_))));
        assert!(s.path().join("types/longshot.d.ts").is_file());
        assert!(!s.path().join("types/longshot-env.d.ts").exists());
    }
}
