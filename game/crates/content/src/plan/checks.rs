//! What a mod's content would do wrong in the game, said as its outputs are made (the log's `content:` lines, kept beside them
//! in `notes.txt`): nothing here stops it. What would be no content at all (a placement the map's file does not have, a map
//! the game does not have) is an error of the outputs' own ([`super::outputs::OutputError`]).

use super::declare::{map_files, own_actor, path_knots, routine_door};
use super::outputs::{GameFiles, numbers};
use super::{Content, Decl, Kind, str_field};
use crate::byml::{Document, Node};
use crate::json::Json;

/// How far a walker may be placed from its path, in the map's units, before it is said: the game's own are within it.
const PATH_FAR: f64 = 80.0;
/// Entrances always there that may be near each other (the game holds about five of them, its own counted).
const ALWAYS: usize = 4;
/// How near that is, in the map's units.
const NEAR: f64 = 60.0;

fn far(a: [f64; 3], b: [f64; 3]) -> f64 {
    (0..3).map(|k| (a[k] - b[k]).powi(2)).sum::<f64>().sqrt()
}

/// Where a declaration of a position is.
fn at(e: &Decl) -> [f64; 3] {
    numbers(e.json.get("position"), 1.0, 0.0)
}

/// The notes, in the order their parts are made.
pub(super) fn notes(c: &Content, files: &dyn GameFiles) -> Vec<String> {
    let mut out = Vec::new();
    actors(c, files, &mut out);
    doors(c, files, &mut out);
    walkers(c, &mut out);
    ways(c, &mut out);
    out
}

/// Placements of an actor the game does not have.
fn actors(c: &Content, files: &dyn GameFiles, out: &mut Vec<String>) {
    let mut said: Vec<&str> = Vec::new();
    for e in c.decls.iter().filter(|e| matches!(e.kind, Kind::Place | Kind::Change)) {
        let Some(actor) = str_field(&e.json, "actor") else { continue };
        if said.contains(&actor) || own_actor(c, actor).is_some() || files.has(&format!("Pack/Actor/{actor}.pack.zs")) {
            continue;
        }
        said.push(actor);
        out.push(format!("content.{}: the game has no actor {actor}: nothing is there", e.kind.name()));
    }
}

/// The doors schedules go home by that are not in the walker's map file.
fn doors(c: &Content, files: &dyn GameFiles, out: &mut Vec<String>) {
    for e in c.decls.iter().filter(|e| e.kind == Kind::Schedule) {
        let Some(door) = routine_door(&e.json) else { continue };
        if c.decls.iter().any(|p| p.kind == Kind::Place && p.name == format!("0x{door:016x}")) {
            continue;
        }
        let map = str_field(&e.json, "map").unwrap_or_default();
        let file = map_files(map, str_field(&e.json, "age"), Some("static")).swap_remove(0);
        let Some(doc) = files.file(&file).and_then(|b| Document::read(&b).ok()) else { continue };
        let placed = doc.root.as_ref().and_then(|r| r.get("Actors")).and_then(Node::as_array);
        let found = placed.into_iter().flatten().any(|a| match a.get("Hash") {
            Some(&Node::UInt64(h)) => h == door,
            Some(&Node::Int64(h)) => h as u64 == door,
            _ => false,
        });
        if !found {
            out.push(format!(
                "content.schedule of {}: its home's door 0x{door:016x} is not in {file}: it goes home without one",
                e.name
            ));
        }
    }
}

/// The mod's own walkers placed far from their path.
fn walkers(c: &Content, out: &mut Vec<String>) {
    for e in c.decls.iter().filter(|e| e.kind.is_routine()) {
        let Some(place) = c.decls.iter().find(|p| p.kind == Kind::Place && p.name == e.name) else { continue };
        let walks = |j: &Json| str_field(j, "walk").or_else(|| str_field(j, "path")).map(str::to_owned);
        let actions = e.json.get("actions").and_then(Json::as_array).unwrap_or_default();
        let path = walks(&e.json).or_else(|| actions.iter().find_map(walks));
        let Some(path) = path.and_then(|p| c.decls.iter().find(|d| d.kind == Kind::Path && d.name == p)) else {
            continue;
        };
        let from = at(place);
        let nearest = path_knots(&path.json).iter().map(|k| far(k.at, from)).fold(f64::INFINITY, f64::min);
        if nearest > PATH_FAR {
            out.push(format!(
                "the placement {} is {nearest:.0} from its path {}: the walk to it may be too long to be made",
                place.id, path.id
            ));
        }
    }
}

/// Exits that would take Link again as he arrives, and entrances too many to be there at once.
fn ways(c: &Content, out: &mut Vec<String>) {
    let entrances: Vec<&Decl> = c.decls.iter().filter(|e| e.kind == Kind::Entrance).collect();
    for (exit, e) in c.exits().zip(c.decls.iter().filter(|e| e.kind == Kind::Exit)) {
        for x in &entrances {
            let there = c
                .arrival(&x.id)
                .is_some_and(|a| exit.maps.iter().flatten().any(|m| a.maps.iter().flatten().any(|n| n == m)));
            if there && exit.holds(at(x)) {
                out.push(format!(
                    "content.exit {}: the entrance {} is inside its box: Link would be taken on as he arrives",
                    e.id, x.id
                ));
            }
        }
    }
    let always: Vec<&&Decl> = entrances.iter().filter(|e| e.json.get("always") == Some(&Json::Bool(true))).collect();
    for e in &always {
        let map = str_field(&e.json, "map");
        let near = always.iter().filter(|x| str_field(&x.json, "map") == map && far(at(x), at(e)) <= NEAR).count();
        if near > ALWAYS {
            out.push(format!(
                "content.entrance {}: {near} entrances that are always there are within {NEAR:.0} of it: the game holds \
                 about five, its own counted, and an arrival at a later one never starts",
                e.id
            ));
            break;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::plan::{GameModel, GameSchedule};

    /// A game of one actor and no map.
    struct Small;

    impl GameFiles for Small {
        fn model_of(&self, _: &str) -> Result<GameModel, String> {
            Err(String::new())
        }
        fn file(&self, _: &str) -> Option<Vec<u8>> {
            None
        }
        fn schedule_of(&self, a: &str) -> Result<GameSchedule, String> {
            Ok(GameSchedule::named(a))
        }
        fn has(&self, path: &str) -> bool {
            path == "Pack/Actor/Obj_Pot.pack.zs"
        }
        fn animations_of(&self, _: &str) -> Result<Vec<String>, String> {
            Ok(Vec::new())
        }
        fn plays(&self, _: &[String], _: &[&str]) -> bool {
            true
        }
    }

    #[test]
    fn what_would_go_wrong_is_said() {
        let mut c = Content::new("a/b", "");
        let mut add = |kind: &str, def: &str| c.declare(kind, def.as_bytes()).unwrap();
        add("place", r#"{"id": "A", "map": "M", "age": "child", "actor": "Obj_Pot", "position": [0, 0, 0]}"#);
        add("place", r#"{"id": "B", "map": "M", "age": "child", "actor": "Obj_Pto", "position": [0, 0, 0]}"#);
        add("place", r#"{"id": "C", "map": "M", "age": "child", "actor": "Obj_Pto", "position": [1, 0, 0]}"#);
        let walker = add("actor", r#"{"id": "Walker", "from": "Npc_V"}"#);
        let place = add(
            "place",
            &format!(
                r#"{{"id": "W", "map": "M", "age": "child", "layer": "static", "actor": "{walker}", "position": [300, 0, 0]}}"#
            ),
        );
        let path = add("path", r#"{"id": "P", "map": "M", "age": "child", "points": [[0, 0, 0], [9, 0, 0]]}"#);
        add("patrol", &format!(r#"{{"path": "{path}", "actor": "{walker}", "placement": "{place}"}}"#));
        let gate = add("entrance", r#"{"id": "Gate", "map": "M", "age": "child", "position": [5, 1, 0]}"#);
        add(
            "exit",
            &format!(
                r#"{{"id": "Out", "map": "M", "age": "child", "center": [5, 1, 0], "size": [4, 4, 4], "to": "{gate}"}}"#
            ),
        );
        for n in 0..5 {
            add(
                "entrance",
                &format!(r#"{{"id": "E{n}", "map": "M", "age": "adult", "position": [{n}, 0, 0], "always": true}}"#),
            );
        }
        let said = notes(&c, &Small);
        assert_eq!(said.len(), 4, "{said:#?}");
        assert_eq!(said[0], "content.place: the game has no actor Obj_Pto: nothing is there");
        assert!(said[1].starts_with("the placement W is 291 from its path P"), "{}", said[1]);
        assert!(said[2].contains("the entrance Gate is inside its box"), "{}", said[2]);
        assert!(said[3].contains("5 entrances that are always there"), "{}", said[3]);
    }
}
