//! A mod's content in a map of its own against the map's ground, as its collision is made: entrances with nothing under them,
//! exits, people and doors that cannot be walked to, and places Link walks off the map. Lines for the log, nothing refused:
//! the walk is an estimate ([`crate::collision::walk`]).

use super::outputs::numbers;
use super::{Content, Decl, Kind, str_field};
use crate::collision::walk::Ground;
use crate::collision::{Shape, V3};
use crate::json::Json;

/// How high over its ground an entrance may be, in metres.
const DROP: f32 = 1.5;
/// How near a floor he reaches is to what is reached: on the plan, and up or down.
const NEAR: f32 = 1.5;
const LEVEL: f32 = 2.5;
/// Lines of one kind a map is given, at most.
const LINES: usize = 4;

fn at(e: &Decl, key: &str) -> V3 {
    numbers(e.json.get(key), 1.0, 0.0).map(|v| v as f32)
}

/// Whether something is walked up to: people, and doors.
fn visited(c: &Content, e: &Decl) -> bool {
    let actor = str_field(&e.json, "actor").unwrap_or_default();
    let from = c.decls.iter().find(|d| d.kind.is_actor() && d.name == actor);
    let of = from.and_then(|d| str_field(&d.json, "from")).unwrap_or(actor);
    of.starts_with("Npc_") || of.contains("Door")
}

impl Content {
    /// What is wrong on the ground of the mod's map of a name.
    #[must_use]
    pub fn ground_notes(&self, map: &str, shape: &Shape) -> Vec<String> {
        let Some(m) = self.decls.iter().find(|e| e.kind == Kind::Map && e.name == map) else { return Vec::new() };
        let here = |e: &&Decl| str_field(&e.json, "map") == Some(map);
        let what = format!("content.map {}", m.id);
        let Some(g) = Ground::new(shape) else {
            return vec![format!("{what}: its ground is too large for the checks of it")];
        };
        let mut out = Vec::new();
        let mut starts = Vec::new();
        for e in self.decls.iter().filter(|e| e.kind == Kind::Entrance).filter(here) {
            match g.under(at(e, "position")) {
                None => out.push(format!("{what}: there is no ground under the entrance {}: Link would fall", e.id)),
                Some((floor, down)) => {
                    starts.push(floor);
                    if down > DROP {
                        out.push(format!("{what}: the entrance {} is {down:.1} m over its ground", e.id));
                    }
                }
            }
        }
        if starts.is_empty() {
            return out;
        }
        let (walked, off) = g.walked(&starts);
        let places: Vec<V3> = walked.iter().map(|f| g.place(*f)).collect();
        for (exit, e) in self.exits().zip(self.decls.iter().filter(|e| e.kind == Kind::Exit)) {
            let inside = |p: &V3| [0.1, 0.9].iter().any(|up| exit.holds([p[0], p[1] + up, p[2]].map(f64::from)));
            if here(&e) && !places.iter().any(inside) {
                out.push(format!("{what}: the exit {} cannot be walked to from its entrances", e.id));
            }
        }
        let far = |e: &&Decl| {
            let p = at(e, "position");
            !places.iter().any(|q| (q[0] - p[0]).hypot(q[2] - p[2]) <= NEAR && (q[1] - p[1]).abs() <= LEVEL)
        };
        let placed = self.decls.iter().filter(|e| e.kind == Kind::Place).filter(here);
        for e in placed.filter(|e| visited(self, e)).filter(far).take(LINES) {
            out.push(format!("{what}: {} cannot be walked to from its entrances", e.id));
        }
        // (an exit at an edge is what is meant there)
        let exits: Vec<_> = self.exits().zip(self.decls.iter().filter(|e| e.kind == Kind::Exit)).collect();
        let meant = |p: &V3| {
            exits.iter().filter(|(_, e)| here(e)).any(|(x, _)| {
                let reach = x.half.iter().fold(0.0f64, |r, h| r.max(*h)) + 4.0;
                (0..3).map(|k| (f64::from(p[k]) - x.center[k]).powi(2)).sum::<f64>().sqrt() <= reach
            })
        };
        let off: Vec<V3> = off.into_iter().filter(|p| !meant(p)).collect();
        if let Some(first) = off.first() {
            out.push(format!(
                "{what}: Link can walk off its ground at {} places, with nothing below (the first at {:.0}, {:.0}, {:.0})",
                off.len(),
                first[0],
                first[1],
                first[2]
            ));
        }
        out
    }
}

/// The map a collision's recipe is of, by what it says.
#[must_use]
pub fn map_of(spec: &Json) -> &str {
    str_field(spec, "map").unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::collision::mesh::Mesh;

    /// Two grounds of 20 m, 30 m apart.
    fn shape() -> Shape {
        let mut mesh = Mesh::default();
        for x in [0.0, 50.0] {
            let k = mesh.vertices.len() as u32;
            mesh.vertices.extend([[x, 0.0, 0.0], [x, 0.0, 20.0], [x + 20.0, 0.0, 20.0], [x + 20.0, 0.0, 0.0]]);
            mesh.triangles.extend([[k, k + 1, k + 2], [k, k + 2, k + 3]]);
            mesh.materials.extend([0, 0]);
        }
        Shape { mesh, grounds: vec![0], water: Vec::new() }
    }

    #[test]
    fn what_is_wrong_on_the_ground_is_said() {
        let mut c = Content::new("a/b", "");
        let map = c.declare("map", br#"{"id": "Cave", "like": "M", "collision": "a.glb"}"#).unwrap();
        let mut add = |kind: &str, def: String| c.declare(kind, def.replace("MAP", &map).as_bytes()).unwrap();
        let gate = add("entrance", r#"{"id": "Gate", "map": "MAP", "age": "none", "position": [5, 0, 5]}"#.to_owned());
        add("entrance", r#"{"id": "High", "map": "MAP", "age": "none", "position": [5, 9, 9]}"#.to_owned());
        add("entrance", r#"{"id": "Off", "map": "MAP", "age": "none", "position": [35, 0, 5]}"#.to_owned());
        let exit = |id: &str, x: u32| {
            format!(
                r#"{{"id": "{id}", "map": "MAP", "age": "none", "center": [{x}, 1, 10], "size": [2, 3, 2], "to": "{gate}"}}"#
            )
        };
        add("exit", exit("Near", 15));
        add("exit", exit("Far", 60));
        let place = |id: &str, actor: &str, x: u32| {
            format!(r#"{{"id": "{id}", "map": "MAP", "age": "none", "actor": "{actor}", "position": [{x}, 0, 10]}}"#)
        };
        add("place", place("Elder", "Npc_Elder", 10));
        add("place", place("Hermit", "Npc_Hermit", 60));
        add("place", place("Pot", "Obj_Pot", 60));
        let said = c.ground_notes(&map, &shape());
        assert_eq!(said.len(), 5, "{said:#?}");
        assert_eq!(said[0], "content.map Cave: the entrance High is 9.0 m over its ground");
        assert_eq!(said[1], "content.map Cave: there is no ground under the entrance Off: Link would fall");
        assert_eq!(said[2], "content.map Cave: the exit Far cannot be walked to from its entrances");
        assert_eq!(said[3], "content.map Cave: Hermit cannot be walked to from its entrances");
        assert!(said[4].starts_with("content.map Cave: Link can walk off its ground at "), "{}", said[4]);
        assert!(c.ground_notes("Other", &shape()).is_empty());
    }
}
