//! `content.plants`: the game's own grass, moss, stones and undergrowth, placed by the mod: its foliage system's, which the
//! renderer draws in numbers, sways in the wind and parts for Link.
//!
//! A map's parameters name its foliage scene (`FoliageScene`: the settings of each kind), and each kind's plants are a file,
//! `Foliage/Placement/Scene/<folder>/<map>.<scene>.<kind>.flnt` ([`crate::foliage`]). The plants of a map of the game's are
//! put into its own file; a map of the mod's gets a scene and files of its own, after those of the map it is like.

use super::declare::{map_name_ok, number_list};
use super::outputs::{Game, GameFiles, OutputError, OutputFile};
use super::{Content, Decl, Kind, cut, fnv32, str_field};
use crate::byml::{Dict, Document, Node};
use crate::foliage::Foliage;
use crate::json::Json;

type R<T = ()> = Result<T, String>;

macro_rules! bail {
    ($($t:tt)*) => { return Err(format!($($t)*)) };
}

/// Points of one declaration, at most.
const POINTS: usize = 4096;

/// The kinds: the mod's word for each, the game's, and its cells' last byte (the undergrowth's commonest; its meaning is
/// not known).
const KINDS: [(&str, &str, u8); 5] = [
    ("turf", "Turf", 0),
    ("moss", "Moss", 0),
    ("stone", "Stone", 0),
    ("undergrowth4", "Undergrowth4", 255),
    ("undergrowth8", "Undergrowth8", 255),
];

/// The map of the mod's a declaration is in.
fn own_map<'c>(c: &'c Content, d: &Json) -> Option<&'c Decl> {
    let map = str_field(d, "map")?;
    c.decls.iter().find(|e| e.kind == Kind::Map && e.name == map)
}

/// Plants (`{ id, map, age, kind, plant, points }`): their name, the mod's word and their id.
pub(super) fn plants_ok(c: &Content, d: &Json) -> R<String> {
    for (k, _) in d.as_object().unwrap_or_default() {
        if !["id", "map", "age", "kind", "plant", "points"].contains(&k.as_str()) {
            bail!("plants have \"{}\", which is not one of id, map, age, kind, plant, points", cut(k, 40));
        }
    }
    let age = str_field(d, "age");
    if !matches!(age, Some("child" | "adult" | "none")) {
        bail!(
            "plants' \"age\" is \"child\" or \"adult\", or \"none\" (a map of no age): the two maps' plants are two files"
        );
    }
    if !str_field(d, "map").is_some_and(|m| map_name_ok(m, age)) {
        bail!("plants' \"map\" is a map's name");
    }
    if !str_field(d, "kind").is_some_and(|k| KINDS.iter().any(|(n, _, _)| *n == k)) {
        let names: Vec<&str> = KINDS.iter().map(|k| k.0).collect();
        bail!("plants' \"kind\" is one of {}", names.join(", "));
    }
    if !d.get("plant").and_then(Json::as_f64).is_some_and(|n| n.fract() == 0.0 && (0.0..256.0).contains(&n)) {
        bail!(
            "plants' \"plant\" is which of the kind's list they are: a whole number from 0 (0 is turf's and moss's commonest)"
        );
    }
    let points = d.get("points").and_then(Json::as_array).unwrap_or_default();
    if points.is_empty() || points.len() > POINTS || points.iter().any(|p| !number_list(Some(p), 3)) {
        bail!("plants' \"points\" is a list of 1 to {POINTS} places, each [x, y, z]");
    }
    Ok(format!("{}_{}", c.word, str_field(d, "id").unwrap_or_default()))
}

/// A map's parameter of a name, its parents' where it has none of its own (`$parent`).
fn param(f: &dyn GameFiles, map: &str, key: &str) -> Option<Node> {
    let mut at = map.to_owned();
    for _ in 0..8 {
        let doc = Document::read(&f.file(&format!("Banc/GameBancParam/{at}.game__banc__GameBancParam.bgyml"))?).ok()?;
        let root = doc.root?;
        if let Some(v) = root.get(key) {
            return Some(v.clone());
        }
        let parent = root.get("$parent").and_then(Node::text)?;
        at = parent.rsplit('/').next()?.split('.').next()?.to_owned();
    }
    None
}

/// A foliage scene's name, as a map's parameters give it.
fn scene_of(f: &dyn GameFiles, map: &str) -> Option<String> {
    let v = param(f, map, "FoliageScene")?;
    let name = v.text()?.rsplit('/').next()?.split('.').next()?.to_owned();
    (!name.is_empty()).then_some(name)
}

fn scene_file(name: &str) -> String {
    format!("Foliage/ResFoliageScene/{name}.game__foliage__ResFoliageScene.bgyml")
}

/// The folder of a game map's files: its layout's.
fn folder_of(f: &dyn GameFiles, map: &str) -> Option<String> {
    let banc = param(f, map, "Banc")?;
    let main = banc.get("Main")?.text()?.to_owned();
    main.rsplit('/').nth(1).map(str::to_owned)
}

/// The size of a scene's cells, in metres: 4 where it says none.
fn grid_of(scene: &Document) -> f64 {
    match scene.root.as_ref().and_then(|r| r.get("GridSize")) {
        Some(Node::Float(v)) => f64::from(*v),
        Some(Node::Int(v)) => f64::from(*v),
        _ => 4.0,
    }
}

/// One map's plants: where they come from and where they go.
struct Site {
    /// The map they are in.
    map: String,
    /// The game's map whose settings and plants they are like (itself, for a map of the game's).
    like: String,
    /// A map of the mod's.
    own: bool,
}

fn site(c: &Content, e: &Decl) -> Site {
    if let Some(m) = own_map(c, &e.json) {
        return Site {
            map: m.name.clone(),
            like: str_field(&m.json, "like").unwrap_or_default().to_owned(),
            own: true,
        };
    }
    let map = str_field(&e.json, "map").unwrap_or_default();
    let name = match str_field(&e.json, "age") {
        Some("child") => format!("{map}_Child"),
        Some("adult") => format!("{map}_Adult"),
        _ => map.rsplit('/').next().unwrap_or(map).to_owned(),
    };
    Site { map: name.clone(), like: name, own: false }
}

/// The foliage scene a map of the mod's has plants by: its parameters' `FoliageScene`.
pub(super) fn scene_param(c: &Content, map: &str) -> Option<String> {
    let has = c.decls.iter().any(|e| e.kind == Kind::Plants && str_field(&e.json, "map") == Some(map));
    has.then(|| format!("Work/Foliage/ResFoliageScene/{map}.game__foliage__ResFoliageScene.gyml"))
}

/// The files of the plants: each one's path in the stage's folder, and what it holds.
pub(super) fn files(c: &Content, g: &Game<'_>) -> Result<Vec<(String, OutputFile)>, OutputError> {
    let mut out: Vec<(String, OutputFile)> = Vec::new();
    let Some(f) = g.files.filter(|f| f.reads_files()) else { return Ok(out) };
    // (each file once: a map's kind, with every declaration of it, in their order)
    let mut groups: Vec<(Site, &str, Vec<&Decl>)> = Vec::new();
    for e in c.decls.iter().filter(|e| e.kind == Kind::Plants) {
        let (s, kind) = (site(c, e), str_field(&e.json, "kind").unwrap_or_default());
        match groups.iter_mut().find(|(x, k, _)| x.map == s.map && *k == kind) {
            Some((_, _, list)) => list.push(e),
            None => groups.push((s, kind, vec![e])),
        }
    }
    let mut scenes: Vec<(String, Vec<&str>)> = Vec::new();
    for (s, kind, list) in &groups {
        let fail = |why: String| OutputError::Plants { plants: list[0].name.clone(), why };
        let (_, game_kind, last) = KINDS.iter().find(|(n, _, _)| n == kind).copied().unwrap_or(KINDS[0]);
        let scene = scene_of(f, &s.like).ok_or_else(|| fail(format!("the game's map {} has no foliage", s.like)))?;
        let folder = folder_of(f, &s.like).ok_or_else(|| fail(format!("the game's map {} has no layout", s.like)))?;
        let settings = f
            .file(&scene_file(&scene))
            .and_then(|b| Document::read(&b).ok())
            .ok_or_else(|| fail(format!("the game's {} cannot be read", scene_file(&scene))))?;
        let grid = grid_of(&settings);
        let source_path = format!("Foliage/Placement/Scene/{folder}/{}.{scene}.{game_kind}.flnt.zs", s.like);
        let source = f
            .file(&source_path)
            .and_then(|b| Foliage::read(&b))
            .ok_or_else(|| fail(format!("the game's map {} has no {kind} ({source_path})", s.like)))?;
        let mut made = if s.own { Foliage { ranges: source.ranges, ..Foliage::default() } } else { source.clone() };
        for e in list {
            let fail = |why: String| OutputError::Plants { plants: e.name.clone(), why };
            let plant = e.json.get("plant").and_then(Json::as_f64).unwrap_or(0.0) as u8;
            let likes = source.records_of(plant);
            if likes.is_empty() {
                let mut has: Vec<u8> = source.cells.values().flatten().map(|r| r[5]).collect();
                has.sort_unstable();
                has.dedup();
                return Err(fail(format!("the game's map {} has no {kind} of plant {plant}: it has {has:?}", s.like)));
            }
            for (n, p) in e.json.get("points").and_then(Json::as_array).unwrap_or_default().iter().enumerate() {
                let v = p.as_array().unwrap_or_default();
                let at: [f64; 3] = std::array::from_fn(|k| v.get(k).and_then(Json::as_f64).unwrap_or(0.0));
                // (which of the game's it is like: spread over them, the same at every start)
                let pick = fnv32(format!("{}@{n}", e.name).as_bytes()) as usize % likes.len();
                if !made.put(at, grid, &likes[pick], last) {
                    return Err(fail(format!("the point {} is farther out than the map's plants can be", n + 1)));
                }
            }
        }
        let path =
            if s.own { format!("Foliage/Placement/Scene/{0}/{0}.{0}.{game_kind}.flnt.zs", s.map) } else { source_path };
        out.push((format!("romfs/{path}"), OutputFile::Bytes(made.write())));
        if s.own {
            match scenes.iter_mut().find(|(m, _)| *m == s.map) {
                Some((_, kinds)) => kinds.push(game_kind),
                None => scenes.push((s.map.clone(), vec![game_kind])),
            }
        }
    }
    // (the scene of a map of the mod's: the settings of the map it is like, with the kinds that are there)
    for (map, kinds) in scenes {
        let Some((s, _, list)) = groups.iter().find(|(s, _, _)| s.map == map) else { continue };
        let Some(scene) = scene_of(f, &s.like) else { continue };
        let Some(mut doc) = f.file(&scene_file(&scene)).and_then(|b| Document::read(&b).ok()) else { continue };
        let grid = grid_of(&doc);
        let mut root = match doc.root.take() {
            Some(Node::Dict(d)) => d,
            _ => Dict::new(),
        };
        for (_, kind, _) in KINDS {
            root.set(format!("IsEnable{kind}"), Node::Bool(kinds.contains(&kind)));
        }
        for kind in ["Forest", "Frost"] {
            root.set(format!("IsEnable{kind}"), Node::Bool(false));
        }
        // (no height map under them: their own heights hold; and the cells' size said, not a parent's)
        root.set("DisableLieError", Node::Bool(true));
        root.set("GridSize", Node::Float(grid as f32));
        doc.root = Some(Node::Dict(root));
        let bytes = doc.write().map_err(|_| OutputError::Plants {
            plants: list[0].name.clone(),
            why: "their settings are too large".to_owned(),
        })?;
        out.push((format!("romfs/{}", scene_file(&map)), OutputFile::Bytes(bytes)));
    }
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn what_plants_refuse() {
        let mut c = Content::new("a/b", "");
        let cases = [
            (r#""kind": "turf", "plant": 0, "points": [[0, 0, 0]]"#, "\"age\" is"),
            (r#""age": "child", "kind": "tree", "plant": 0, "points": [[0, 0, 0]]"#, "\"kind\" is one of"),
            (r#""age": "child", "kind": "turf", "plant": 0.5, "points": [[0, 0, 0]]"#, "\"plant\" is which"),
            (r#""age": "child", "kind": "turf", "plant": 0, "points": []"#, "a list of 1 to 4096"),
            (r#""age": "child", "kind": "turf", "plant": 0, "points": [[0, 0]]"#, "each [x, y, z]"),
        ];
        for (def, why) in cases {
            let def = format!(r#"{{"id": "Lawn", "map": "Village", {def}}}"#);
            let said = c.declare("plants", def.as_bytes()).unwrap_err().to_string();
            assert!(said.contains(why), "{def}: {said}");
        }
        let fine =
            r#"{"id": "Lawn", "map": "Village", "age": "child", "kind": "turf", "plant": 0, "points": [[0, 1, 2]]}"#;
        c.declare("plants", fine.as_bytes()).unwrap();
        assert!(files(&c, &Game::default()).unwrap().is_empty(), "no game to read: nothing made");
    }
}
