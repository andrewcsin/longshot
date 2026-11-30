//! `content.adventure`: a new game of the mod's own. A save begun with it on goes to the mod's entrance in place of the game's
//! opening, and stays in the mod's maps. It is the host's to do (`api::services::adventure`): nothing is made of it.

use super::declare::{clock, game_name_ok};
use super::{Content, Kind, cut, str_field};
use crate::json::Json;

type R<T = ()> = Result<T, String>;

macro_rules! bail {
    ($($t:tt)*) => { return Err(format!($($t)*)) };
}

/// Maps of the game's an adventure names, at most.
const ALSO: usize = 64;
/// The events of the game's opening.
pub const OPENING: [&str; 2] = ["Opening_Introduction", "Opening_LoadingKokiriForest"];

/// A mod's adventure.
#[derive(Debug, Clone, PartialEq)]
pub struct Adventure {
    /// The entrance a new game begins at, by its id (`":Gate"`).
    pub start: String,
    /// The game's opening is skipped.
    pub skip_opening: bool,
    /// The time of day it begins at, in hours.
    pub time: Option<f64>,
    /// Whether Link is kept in its maps.
    pub stays: bool,
    /// The maps it is in, by the game's names.
    pub maps: Vec<String>,
}

impl Adventure {
    /// Whether a map is one of its own.
    #[must_use]
    pub fn has(&self, map: &str) -> bool {
        self.maps.iter().any(|m| m == map)
    }
}

/// A time of day, in hours.
fn hour_of(v: &Json) -> Option<f64> {
    clock(v).map(|(h, m)| f64::from(h) + f64::from(m) / 60.0)
}

/// An adventure (`{ id, start, opening, time, stays, also }`): its name.
pub(super) fn adventure_ok(c: &Content, d: &Json) -> R<String> {
    for (k, _) in d.as_object().unwrap_or_default() {
        if !["id", "start", "opening", "time", "stays", "also"].contains(&k.as_str()) {
            bail!("an adventure has \"{}\", which is not one of id, start, opening, time, stays, also", cut(k, 40));
        }
    }
    if c.decls.iter().any(|e| e.kind == Kind::Adventure) {
        bail!("a mod has one adventure, and this one has its");
    }
    let start = str_field(d, "start").unwrap_or_default();
    if !c.decls.iter().any(|e| e.kind == Kind::Entrance && e.name == start) {
        bail!("an adventure's \"start\" is where a new game begins: entrance()'s result");
    }
    if d.get("opening").is_some() && !matches!(str_field(d, "opening"), Some("skip" | "play")) {
        bail!("an adventure's \"opening\" is \"skip\" (the game's opening is not played, when left out) or \"play\"");
    }
    if d.get("time").is_some_and(|t| hour_of(t).is_none()) {
        bail!("an adventure's \"time\" is the time of day it begins at (\"8:30\", or a whole hour)");
    }
    if d.get("stays").is_some_and(|s| s.as_bool().is_none()) {
        bail!("an adventure's \"stays\" is true (Link is kept in its maps, when left out) or false");
    }
    if d.get("also").is_some_and(|a| {
        a.as_array().is_none_or(|a| a.len() > ALSO || !a.iter().all(|m| m.as_str().is_some_and(game_name_ok)))
    }) {
        bail!(
            "an adventure's \"also\" is a list of at most {ALSO} of the game's maps Link may be in (KakarikoVillage_Child)"
        );
    }
    Ok(format!("{}_{}", c.word, str_field(d, "id").unwrap_or_default()))
}

impl Content {
    /// The mod's adventure, if it has one.
    #[must_use]
    pub fn adventure(&self) -> Option<Adventure> {
        let d = &self.decls.iter().find(|e| e.kind == Kind::Adventure)?.json;
        let start = str_field(d, "start")?;
        let gate = self.decls.iter().find(|e| e.kind == Kind::Entrance && e.name == start)?;
        // (its maps: those it made, and those it has an entrance or an exit in)
        let own = self.decls.iter().filter(|e| e.kind == Kind::Map).map(|e| e.name.clone());
        let mut maps: Vec<String> = own.collect();
        maps.extend(self.arrivals().flat_map(|a| a.maps.into_iter().flatten()));
        maps.extend(self.exits().flat_map(|e| e.maps.into_iter().flatten()));
        let also = d.get("also").and_then(Json::as_array).unwrap_or_default();
        maps.extend(also.iter().filter_map(|m| m.as_str().map(str::to_owned)));
        maps.sort();
        maps.dedup();
        Some(Adventure {
            start: format!(":{}", gate.id),
            skip_opening: str_field(d, "opening") != Some("play"),
            time: d.get("time").and_then(hour_of),
            stays: d.get("stays").and_then(Json::as_bool) != Some(false),
            maps,
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_adventure_is_its_start_and_its_maps() {
        let mut c = Content::new("a/b", "");
        assert_eq!(c.adventure(), None);
        let map = c.declare("map", br#"{"id": "Isle", "like": "M", "collision": "i.glb"}"#).unwrap();
        let def = format!(r#"{{"id": "Shore", "map": "{map}", "age": "none", "position": [0, 0, 0]}}"#);
        let shore = c.declare("entrance", def.as_bytes()).unwrap();
        c.declare("entrance", br#"{"id": "Back", "map": "SomeVillage", "age": "child", "position": [0, 0, 0]}"#)
            .unwrap();
        for (def, why) in [
            (r#"{"id": "A"}"#, "\"start\" is where"),
            (r#"{"id": "A", "start": "S", "opening": "no"}"#, "\"opening\" is"),
            (r#"{"id": "A", "start": "S", "time": 30}"#, "\"time\" is"),
            (r#"{"id": "A", "start": "S", "also": ["a b"]}"#, "\"also\" is"),
            (r#"{"id": "A", "start": "S", "extra": 1}"#, "\"extra\""),
        ] {
            let said = c.declare("adventure", def.replace("\"S\"", &format!("\"{shore}\"")).as_bytes());
            let said = said.unwrap_err().to_string();
            assert!(said.contains(why), "{def}: {said}");
        }
        let def = format!(r#"{{"id": "A", "start": "{shore}", "time": "8:30", "also": ["LakeHylia_Child"]}}"#);
        c.declare("adventure", def.as_bytes()).unwrap();
        assert!(c.declare("adventure", def.replace("\"A\"", "\"B\"").as_bytes()).is_err(), "one a mod");
        let a = c.adventure().unwrap();
        assert_eq!((a.start.as_str(), a.skip_opening, a.time, a.stays), (":Shore", true, Some(8.5), true));
        let mut maps = vec![map, "SomeVillage_Child".to_owned(), "LakeHylia_Child".to_owned()];
        maps.sort();
        assert_eq!(a.maps, maps);
        assert!(a.has("LakeHylia_Child") && !a.has("LakeHylia_Adult"));
    }
}
